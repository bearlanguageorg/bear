// rivr - loop vectorization for the target's vector unit
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// An element-wise loop, `while i < n { ... c[i] = f(a[i], b[i]) ...; i += 1 }`
// becomes a vector loop over the lanes of the target's vector unit (VecUnit).
// A body of several blocks without cycles is predicated (Allen, Kennedy,
// Porterfield and Warren, "Conversion of control dependence to data
// dependence", POPL 1983; block predicates as in Park and Schlansker, "On
// predicated execution", HP Labs 1991; LLVM's VPlan predication today): each
// block runs for all lanes, under the lane mask of the paths reaching it, its
// phis become selects by the masks of their edges.
// - with partial vectors (RVV, SVE), strip-mined, the last step takes fewer
//   lanes and no scalar remainder is left:
//     while i < n { vl = VLen(n - i); vector body; i += vl }
// - with fixed width vectors (SSE, AVX, NEON, AltiVec, MMX), full vectors
//   while they fit, then the original loop for the remainder:
//     while i + lanes <= n { vector body; i += lanes }  scalar loop
// A check before the loop runs the scalar loop instead when arrays may
// overlap so that a store reaches a later element's load, or when the unit
// needs aligned accesses and the arrays are not congruent modulo the
// alignment (a CPU model that only prefers it: unaligned vector loops);
// congruent ones run scalar steps up to it first. Search loops that
// leave on lane conditions get a vector loop ahead of them (EarlyExit).
#include "fold.h"
#include "scev.h"

#ifndef RIVR_NOINLINE
#if defined(__GNUC__) && !defined(__clang__)
#define RIVR_NOINLINE __attribute__((noinline, noclone))
#elif defined(__GNUC__)
#define RIVR_NOINLINE __attribute__((noinline))
#else
#define RIVR_NOINLINE
#endif
#endif

namespace {

constexpr u32 ELEM_SIZES = 4;  // element sizes of 1, 2, 4 and 8 bytes, by log2

// A scalar cast truncates to a machine word before narrowing. On a wider
// machine prove a clamp (and optional bias) fits the packed conversion.
bool fitsI32(Inst* x) {
  auto constant = [](Inst* c, float& v) {
    if (c->op == Op::VSplat)
      c = c->args[0];
    if (c->op != Op::Const || c->ty != IT_F32)
      return false;
    v = (float)decodeFloat(IT_F32, c->imm);
    return true;
  };
  auto bound = [&](float& v) {
    for (u32 k = 0; k < 2; k++)
      if (constant(x->args[k], v)) {
        x = x->args[1 - k];
        return true;
      }
    return false;
  };
  float bias = 0, lo, hi;
  if (x->op == Op::FAdd && !bound(bias))
    return false;
  bool min = x->op == Op::FMin;
  if ((!min && x->op != Op::FMax) || !bound(min ? hi : lo) ||
      x->op != (min ? Op::FMax : Op::FMin) || !bound(min ? lo : hi))
    return false;
  return lo <= hi && lo + bias > -0x1p31f && hi + bias < 0x1p31f;
}

// (s < 0 ? s - 1 : s) is s + (s >> 31) in signed 32-bit lanes.
bool decrementNegative(Inst* x) {
  if (x->op != Op::Select)
    return false;
  Inst *c = x->args[0], *t = x->args[1], *s = x->args[2];
  if (c->op != Op::LtS || c->args[1]->op != Op::Const || c->args[1]->imm || s->op != Op::FToI ||
      t->op != Op::Add || t->args[0] != s || t->args[1]->op != Op::Const || t->args[1]->imm != -1)
    return false;
  Inst* a = c->args[0];
  return (a == s && c->imm == 32) || (a->op == Op::SExt && a->imm == 32 && a->args[0] == s);
}

// whether p is in a loop without h (one before h's loop, not one around it):
// code placed in p for h's loop would run in that loop. Natural loops of
// the back edges t -> d (d dominates t): d and what reaches t avoiding d
bool otherLoop(IRFunc* f, Block* p, Block* h) {
  Vec<Block*> rpo;
  Vec<i32> order, idom;
  dominatorTree(f, rpo, order, idom);
  Vec<u8> in;
  for (Block* d : rpo)
    for (Block* t : d->preds) {
      if (!irDominates(idom, d, t) || !irDominates(idom, d, p))
        continue;
      irLoopBody(f, d, t, in);
      if (in[p->id] && !in[h->id])
        return true;
    }
  return false;
}

// shared IR builder and lowering helpers for Vectorizer and EarlyExit
struct VecBase {
  IRModule& M;
  IRFunc* f;
  const VecUnit& U;
  Block *H = nullptr, *L = nullptr, *P = nullptr, *preB = nullptr;
  Inst *iv = nullptr, *inc = nullptr;
  u8 lane = IT_VOID;  // vector type of the loop
  u32 S = 0;          // lane bytes
  Vec<u8> role;
  Vec<Inst*> vmap, splats;
  Inst* signSplat = nullptr;
  Loc loc{};

  VecBase(IRModule& m, IRFunc* fn) : M(m), f(fn), U(m.vec) {}
  virtual ~VecBase() = default;

  static bool isC(Inst* x) { return x->op == Op::Const; }
  static bool constLike(Inst* x) { return x->op == Op::Const || x->op == Op::Slot || x->op == Op::Global; }
  static u32 lg(u32 sz) { return sz == 1 ? 0 : sz == 2 ? 1
                                           : sz == 4   ? 2
                                                       : 3; }
  [[gnu::noinline]] static void edge(Block* a, Block* b) {
    a->succs.push(b);
    b->preds.push(a);
  }
  u32 caps() const { return U.caps[lane - IT_V8]; }

  virtual bool inLoop(Inst* x) = 0;
  virtual Inst* vec(Inst* x) = 0;
  virtual bool isRemat(Inst*) const { return false; }
  virtual bool fitsVal(Inst* x, u32 bits, bool sign) { return fitsBits(x, bits, sign); }

  // whether word x is known to fit in b bits (signed or unsigned)
  [[gnu::noinline]] static bool fitsBits(Inst* x, u32 b, bool sign) {
    if (b >= 64)
      return true;
    if (x->op == Op::Const)
      return sign ? x->imm >= -(1ll << (b - 1)) && x->imm < (1ll << (b - 1)) : x->imm >= 0 && (u64)x->imm < (1ull << b);
    if (x->op == Op::Load || x->op == Op::Arg) {
      u32 w = x->size * 8u;
      return w && (w < b ? (!x->sign || sign) : w == b && x->sign == sign);
    }
    if (x->op == Op::SExt || x->op == Op::ZExt) {
      u32 w = (u32)x->imm;
      return w < b ? (x->op == Op::ZExt || sign) : w == b && (x->op == Op::SExt) == sign;
    }
    if (x->op == Op::And && !sign)
      for (Inst* a : x->args)
        if (a->op == Op::Const && a->imm >= 0 && (u64)a->imm < (1ull << b))
          return true;
    return false;
  }
  // a compare's operands as the lanes hold them: a 32-bit compare (imm 32)
  // of values that fit in 32 bits is the word compare
  [[gnu::noinline]] bool cmpFits(Inst* x) {
    if (x->args[0]->ty != IT_W || x->args[1]->ty != IT_W)
      return false;
    bool uns = x->op == Op::LtU || x->op == Op::LeU, eq = x->op == Op::Eq || x->op == Op::Ne;
    auto both = [&](u32 bits, bool sign) { return fitsVal(x->args[0], bits, sign) && fitsVal(x->args[1], bits, sign); };
    if (x->imm == 32 && !(eq ? both(32, false) || both(32, true) : both(32, !uns)))
      return false;
    u32 bits = 8 * S;
    return eq ? both(bits, false) || both(bits, true) : both(bits, !uns);
  }
  RIVR_NOINLINE void stripDisp(Inst*& a, i64& disp) {
    while (a->op == Op::Add && isC(a->args[1]) && inLoop(a)) {
      disp = (i64)((u64)disp + (u64)a->args[1]->imm);
      role[a->id] = 2;
      a = a->args[0];
    }
  }
  RIVR_NOINLINE Inst* make(Block* b, Op op, u8 ty) {
    Inst* i = f->newInst(op, ty, b, loc);
    if (b == preB)
      b->insts.insert(b->insts.n - 1, i);
    else
      b->insts.push(i);
    return i;
  }
  RIVR_NOINLINE Inst* make(Block* b, Op op, u8 ty, Inst* a) {
    Inst* i = make(b, op, ty);
    if (a)
      addArg(i, a);
    return i;
  }
  RIVR_NOINLINE Inst* make(Block* b, Op op, u8 ty, Inst* a, Inst* c) {
    Inst* i = make(b, op, ty, a);
    if (c)
      addArg(i, c);
    return i;
  }
  RIVR_NOINLINE Inst* make(Block* b, Op op, u8 ty, Inst* a, Inst* c, Inst* d) {
    Inst* i = make(b, op, ty, a, c);
    if (d)
      addArg(i, d);
    return i;
  }
  RIVR_NOINLINE Inst* mkW(Block* b, Op op) { return make(b, op, IT_W); }
  RIVR_NOINLINE Inst* mkW(Block* b, Op op, Inst* a) { return make(b, op, IT_W, a); }
  RIVR_NOINLINE Inst* mkW(Block* b, Op op, Inst* a, Inst* c) { return make(b, op, IT_W, a, c); }
  RIVR_NOINLINE Inst* mkV(Block* b, Op op) { return make(b, op, lane); }
  RIVR_NOINLINE Inst* mkV(Block* b, Op op, Inst* a) { return make(b, op, lane, a); }
  RIVR_NOINLINE Inst* mkV(Block* b, Op op, Inst* a, Inst* c) { return make(b, op, lane, a, c); }
  RIVR_NOINLINE Inst* k(Block* b, i64 v) {
    Inst* c = make(b, Op::Const, IT_W);
    c->imm = canonW(v, M.wordBits);
    return c;
  }
  RIVR_NOINLINE void br(Block* a, Block* t) {
    Inst* x = make(a, Op::Br, IT_VOID);
    x->tgt[0] = t;
    edge(a, t);
  }
  RIVR_NOINLINE void condbr(Block* a, Inst* c, Block* t, Block* e) {
    Inst* x = make(a, Op::CondBr, IT_VOID, c);
    x->tgt[0] = t;
    x->tgt[1] = e;
    edge(a, t);
    edge(a, e);
  }
  RIVR_NOINLINE Inst* scaled(Block* b, Inst* idx, u32 sz) { return sz == 1 ? idx : mkW(b, Op::Shl, idx, k(b, lg(sz))); }
  RIVR_NOINLINE Inst* splatKAt(Block* b, Inst*& s, i64 v) {
    if (!s)
      s = mkV(b, Op::VSplat, k(b, v));
    return s;
  }
  RIVR_NOINLINE Inst* notMask(Block* b, Inst* m) { return m->op == Op::Not && m->bb == b ? m->args[0] : mkV(b, Op::Not, m); }
  // integer compare as a lane mask (Eq/Ne/LtS/LeS/LtU/LeU); unsigned without
  // VC_LTU flips the sign bits unless both operands fit below them
  RIVR_NOINLINE Inst* emitIntCmpMask(Block* b, Block* hoistB, Inst* x, bool hoistXor) {
    Inst *a = x->args[0], *c = x->args[1];
    if (x->op == Op::Eq || x->op == Op::Ne) {
      Inst* e = mkV(b, Op::Eq, vec(a), vec(c));
      return x->op == Op::Ne ? mkV(b, Op::Not, e) : e;
    }
    u32 bits = 8 * S;
    u64 half = 1ull << (bits - 1);
    i64 smin = bits == 64 ? INT64_MIN : -(i64)half, smax = (i64)(half - 1);
    u64 umax = bits == 64 ? ~0ull : (1ull << bits) - 1;
    auto splatAdj = [&](Inst* orig, i64 v) RIVR_NOINLINE {
      if (isRemat(orig))
        return mkV(b, Op::VSplat, k(b, v));
      if (!splats[x->id])
        splats[x->id] = mkV(hoistB, Op::VSplat, k(hoistB, v));
      return splats[x->id];
    };
    if (x->op == Op::LeS) {
      if (a->op == Op::Const && a->imm > smin)
        return mkV(b, Op::LtS, splatAdj(a, a->imm - 1), vec(c));
      if (c->op == Op::Const && c->imm < smax)
        return mkV(b, Op::LtS, vec(a), splatAdj(c, c->imm + 1));
    }
    if (x->op == Op::LtU || x->op == Op::LeU) {
      bool le = x->op == Op::LeU;
      if (caps() & VC_LTU) {
        if (le && a->op == Op::Const && (u64)a->imm > 0)
          return mkV(b, Op::LtU, splatAdj(a, (i64)((u64)a->imm - 1)), vec(c));
        if (le && c->op == Op::Const && (u64)c->imm < umax)
          return mkV(b, Op::LtU, vec(a), splatAdj(c, (i64)((u64)c->imm + 1)));
        Inst *p = vec(a), *q = vec(c);
        Inst* m = le ? mkV(b, Op::LtU, q, p) : mkV(b, Op::LtU, p, q);
        return le ? mkV(b, Op::Not, m) : m;
      }
      // unsigned compare at the sign bit boundary: x <u half is x >=s 0, x >=u half is x <s 0
      if (c->op == Op::Const && (u64)c->imm == (le ? half - 1 : half))
        return mkV(b, Op::LtS, splatAdj(c, -1), vec(a));
      if (a->op == Op::Const && (u64)a->imm == (le ? half : half - 1))
        return mkV(b, Op::LtS, vec(c), splatAdj(a, 0));
      bool flip = !(fitsVal(a, bits - 1, false) && fitsVal(c, bits - 1, false));
      auto xored = [&](Inst* v) RIVR_NOINLINE {
        if (!flip)
          return v;
        return mkV(hoistXor && v->bb == hoistB ? hoistB : b, Op::Xor, v, splatKAt(hoistB, signSplat, (i64)half));
      };
      auto adjC = [&](Inst* orig, u64 v) RIVR_NOINLINE { return splatAdj(orig, (i64)(flip ? (v ^ half) : v)); };
      if (le && a->op == Op::Const && (u64)a->imm > 0)
        return mkV(b, Op::LtS, adjC(a, (u64)a->imm - 1), xored(vec(c)));
      if (le && c->op == Op::Const && (u64)c->imm < umax)
        return mkV(b, Op::LtS, xored(vec(a)), adjC(c, (u64)c->imm + 1));
      Inst* p = a->op == Op::Const ? adjC(a, (u64)a->imm) : xored(vec(a));
      Inst* q = c->op == Op::Const ? adjC(c, (u64)c->imm) : xored(vec(c));
      Inst* m = le ? mkV(b, Op::LtS, q, p) : mkV(b, Op::LtS, p, q);
      return le ? mkV(b, Op::Not, m) : m;
    }
    bool le = x->op == Op::LeS;
    Inst *p = vec(a), *q = vec(c);
    Inst* m = le ? mkV(b, Op::LtS, q, p) : mkV(b, Op::LtS, p, q);
    return le ? mkV(b, Op::Not, m) : m;
  }
};

struct Vectorizer : VecBase {
  Block *E = nullptr, *X = nullptr;
  Vec<Inst*> headerHoist;  // invariant header ops deferred until transform()
  // the body: blocks from E to the latch L in reverse postorder, by block id
  // their index (~0u outside), on every path from E to L (no lane mask),
  // the first instruction of each in seq and of its edges in emask, the
  // body's instructions in order
  Vec<Block*> R;
  Vec<u32> ri, bstart, eoff;
  Vec<u8> every;
  Vec<Inst*> seq;
  bool masked = false;  // a block runs under a lane mask
  // by mem index: the last store of a location stored in conditional blocks
  // (~0u none), one store of the values the lanes' paths stored last
  Vec<u32> slast;
  // in the body being emitted: masks of the blocks and of their branches'
  // edges by successor (null: all lanes), the merged stores' values
  Vec<Inst*> bmask, emask, sval;
  Vec<u32> chain;  // by id: the reduction of a chain node (role 5)
  Inst *step = nullptr, *n = nullptr, *i0 = nullptr, *cmp = nullptr;
  // the counter (and its step iv + 1, then also the counter) as lane values:
  // lane j of a vector of elements idx.. holds idx + j
  bool ivLane = false, stepLane = false, ivOut = false;
  u8 flane = IT_VOID;   // float loops: the lane type of their accesses
  bool f16Max = false;  // f16 max(x, k >= 0) lowered to signed i16 SMax lanes
  // float loops with integer accesses of the float lanes' width (VC_CVT):
  // integer values in integer lanes beside them, no masks
  bool mixed = false, ints = false;
  u32 regNeed = 0;
  bool deferStores = false;
  Vec<Inst*> deferredStores;
  // sz: element bytes; ix: an invariant index term, element base + ix + iv;
  // st: elements per step (strided addresses, which have no ix)
  struct Mem {
    Inst* op;
    Inst* base;
    i64 disp;
    u32 sz;
    Inst* ix;
    u32 st = 1;
    bool rev = false;  // base + (ix - iv) * sz + disp
  };
  Vec<Mem> mem;  // loads and stores in body order
  bool reverse = false;
  Vec<Inst*> inG;         // by original id
  Vec<Inst*> masks;       // by original id: the lane masks of compares
  Block* curB = nullptr;  // the body being emitted
  Inst *zeroSplat = nullptr, *oneSplat = nullptr;
  // reductions r = phi(init, root), root r op x1 op x2 ... on each path by
  // operations of one kind (op: Add, Sub, Xor, Or or And), phis and selects,
  // maybe extended (ext); acc their accumulator in the loops being emitted,
  // wide the word that flushed narrow lanes added up to; dep (~0u: none) a
  // dependent running sum b += a_next (pre false) or b += a (pre true)
  struct Red {
    Inst* phi;
    Inst* op;
    Inst* ext;
    Inst* root;
    Inst* acc;
    Inst* wide = nullptr;
    u32 dep = ~0u;
    bool pre = false;
  };
  Vec<Red> reds;
  bool isDepBase(u32 id) const {
    for (const Red& r : reds)
      if (r.dep == id)
        return true;
    return false;
  }
  RIVR_NOINLINE bool hasDep() const {
    for (const Red& r : reds)
      if (r.dep != ~0u)
        return true;
    return false;
  }
  // sums in lanes narrower than their result: the vector steps each
  // accumulator takes before its lanes are added to the word (0: no flushes)
  u32 flushAt = 0;
  // a VLen of all the lanes: AVL >= 2 * VLMAX gives VLMAX (RVV 1.0 6.3,
  // VLMAX <= 65536), SVE's at most 256 lanes
  static const i64 WHOLE = 1 << 17;
  u32 nchecks = 0, nsplats = 0;  // runtime overlap checks, invariants' splats
  u32 pb = 0;                    // the header's predecessor index of the latch
  Block* G = nullptr;            // the guard: checks and splats
  // the scaled index and the addresses of the body being emitted, one per
  // array and displacement
  Block* bodyB = nullptr;
  Inst *bodyIdx = nullptr, *bodyScaled[ELEM_SIZES] = {};  // by log2 element bytes
  Vec<Mem> bodyAddr;
  Vec<Mem> derived;  // the arrays with index terms (arr)
  // fixed width: lane values affine in the counter (aff 1, coefficient
  // coef), those that others use (aff 2) as induction variables: their
  // vector in the body being emitted and the splat they step by
  Vec<u8> aff;
  Vec<i64> coef;
  struct Ind {
    Inst* x;
    Inst* cur;
    Inst* step;
  };
  Vec<Ind> inds;
  Inst *curIdx = nullptr, *curVl = nullptr;  // the body's index and lanes
  // interleaved groups (Nuzman, Rosen and Zaks, "Auto-vectorization of
  // interleaved data for SIMD", PLDI 2006): accesses base + iv * st * sz +
  // start + pos * sz, a structure per lane; seg: the unit's structure loads
  // and stores, else the structure packed in each lane, its fields by shifts,
  // or (perm) blocks of structures permuted, their sources psrc[src ..]
  struct Group {
    static constexpr bool relocatable = true;
    Inst* base;
    i64 start;
    u32 sz, st, used;
    bool store, seg, sign;
    Inst *first, *last, *v;
    bool perm = false, dotb = false, dotBias = false;
    u32 src = 0;
    u8 dotC[4] = {};
    i64 dotOff = 0;
    Inst *dotRoot = nullptr, *dotVec = nullptr, *dotOffVec = nullptr;
  };
  Vec<Group> groups;
  Vec<u32> grp;                                  // by mem index: its group, ~0u none
  Vec<u8> dotDead;                               // by id: consumed by a dotb group
  Inst* dotSign = nullptr;                       // preheader splat of 0x80 for biased VDotB
  u32 tail = 0;                                  // elements past each vector a group's loads read
  Inst* fieldMask[ELEM_SIZES][ELEM_SIZES] = {};  // by log2 lane bytes, log2 field bytes
  Vec<Inst*> psrc;                               // permuted groups' source vectors in the body being emitted
  // permute controls: their bytes (perm each), vectors in G (null: not yet)
  Vec<u8> ctlBytes;
  Vec<Inst*> ctlInst;
  Vec<u8> remat;  // by id: an invariant splat at each use, not before the loop
  // the copies of a step interleave by this factor (LLVM's interleave
  // count, by the registers): accumulators each, inductions as cur + j * step
  u32 inter = 1;
  u32 rolled = 1;  // the copies of a step of a loop re-rolled (comp/reroll.cc)
  bool nested = false;
  u32 peel = ~0u;     // the access the scalar loop steps to an aligned address, ~0u none
  u32 nov = 0;        // the overlap checks, before the alignment checks
  bool unal = false;  // the vector loops of non-congruent arrays (alignOpt): unaligned accesses
  // realignment (units with realign): the loads of arrays not congruent to the
  // peeled one read the aligned vectors around each (Eichenberger, Wu and
  // O'Brien, PLDI 2004), a step's last that of the next (s.prev, carried)
  // unpacked streams (units with unpack) read whole vectors of narrower
  // elements (ty), parts lanes each, used where a step has whole vectors
  struct Stream {
    Mem m;
    Inst *ctl, *prev, *phi, *init, *at, *v;
    u8 ty;
    u32 parts;
    bool carry;
    bool live = true;
  };
  Vec<Stream> streams;
  u32 curCopies = 0;  // the vectors per step of the loop being emitted
  bool inVecLoop = false;
  Inst* repeatTail = nullptr;  // a full vector fits and its inputs are disjoint from the output
  Block* cleanup = nullptr;    // tail checks reached only when the unrolled loop leaves work
  bool noAliasPair = false;    // distinct bases in guarded vector loop are disjoint across unrolled copies
  Vec<Inst*> whole;            // by mem index: the unpacked load's whole vector of this step
  u32 nld = 0;                 // the alignment checks of loads that may realign, from here on
  bool ral = false;            // the vector loops being emitted realign them
  bool ralOk = false;          // registers for their streams
  // realigned loads need no congruence (until registers for them lack); the
  // first ncarry streams carry their vector, the others load both each step
  bool ralFree = true;
  u32 ncarry = 0;

  Vectorizer(IRModule& m, IRFunc* fn) : VecBase(m, fn) {}

  RIVR_NOINLINE bool isHoisted(Inst* x) const {
    for (Inst* h : headerHoist)
      if (h == x)
        return true;
    return false;
  }
  bool inBody(Inst* x) { return x->bb->id < ri.n && ri[x->bb->id] != ~0u; }
  bool inLoop(Inst* x) override { return x->bb == H || inBody(x); }
  bool isRemat(Inst* x) const override { return x->id < remat.n && remat[x->id]; }
  RIVR_NOINLINE bool fitsVal(Inst* x, u32 bits, bool sign) override { return fits(range(x), bits, sign); }
  bool always(Block* b) { return every[ri[b->id]]; }
  bool invariant(Inst* x) { return !inLoop(x) || constLike(x) || isHoisted(x); }
  static bool dbg(Inst* x) { return x->op == Op::DbgValue; }
  // the vector type of x's lanes: the loop's, integers of mixed loops in
  // integer lanes of its width
  u8 vty(Inst* x) const { return mixed && !isFloatTy(x->ty) ? laneType(S) : lane; }
  u32 vbytes() const { return !mixed && isVecFloat(lane) && U.fpBytes ? (u32)U.fpBytes : U.bytes; }
  static bool anyCmp(Op o) { return isCmp(o) || isFCmp(o); }
  // float lanes of a unit with dot products only (VC_DOT): float sums of
  // lane products or lanes, each vector's VDot added to a scalar
  bool dotOnly() const { return isVecFloat(lane) && (caps() & VC_DOT) && !(caps() & (VC_FADD | VC_FMUL)); }
  // a product that only sum reductions add
  RIVR_NOINLINE bool dotTerm(Inst* x) {
    for (Inst* u : x->users)
      if (!dbg(u) && (role[u->id] != 5 || u->op != Op::FAdd))
        return false;
    return true;
  }

  // --- recognition ---

  static bool invCb(Inst* x, void* ctx) { return static_cast<Vectorizer*>(ctx)->invariant(x); }
  // the index term of an address: (+/-iv + c + ix) << log2 sz, c constants
  // that add c * sz to disp
  RIVR_NOINLINE bool index(Inst* t, i32 sign, Mem& m) {
    Inst* s = nullptr;
    if (m.sz > 1) {
      if (t->op != Op::Shl || !inLoop(t) || t->args[1]->op != Op::Const || (u64)t->args[1]->imm >= 64 || (1ull << t->args[1]->imm) != m.sz)
        return false;
      s = t;
      t = t->args[0];
    }
    Affine af;
    if (!decomposeUnitIndex(t, iv, sign, invCb, this, af, &role, 4) || !af.scale)
      return false;
    if (s)
      role[s->id] = 2;
    m.ix = af.base;
    m.rev = af.scale < 0;
    m.disp = (i64)((u64)m.disp + (u64)af.offset * m.sz);
    return true;
  }
  // address = base + ((ix +/- iv) << log2 sz) + disp, with an invariant base
  RIVR_NOINLINE bool address(Inst* a, Mem& m) {
    stripDisp(a, m.disp);
    if ((a->op != Op::Add && a->op != Op::Sub) || !inLoop(a))
      return false;
    for (u32 k = a->op == Op::Sub; k < 2; k++) {
      Inst *t = a->args[k], *b = a->args[1 - k];
      // A row of a multidimensional array can add its offset before the index.
      bool row = !invariant(b) && b->op == Op::Add && b->args[1]->op == Op::Const && invariant(b->args[0]);
      if ((!row && !invariant(b)) || !index(t, a->op == Op::Sub ? -1 : 1, m))
        continue;
      if (row) {
        m.disp = (i64)((u64)m.disp + (u64)b->args[1]->imm);
        role[b->id] = 2;
        b = b->args[0];
      }
      role[a->id] = 2;
      m.base = b;
      return true;
    }
    return false;
  }
  static bool inLoopCb(Inst* x, void* ctx) { return static_cast<Vectorizer*>(ctx)->inLoop(x); }
  // address = base + iv * st * sz + disp, st from 1 to 8 elements
  RIVR_NOINLINE bool strided(Inst* a, u32 sz, Inst*& base, i64& disp, u32& st) {
    disp = 0;
    stripDisp(a, disp);
    if (a->op != Op::Add || !inLoop(a))
      return false;
    for (u32 k = 0; k < 2; k++) {
      Inst *t = a->args[k], *b = a->args[1 - k];
      Affine af;
      if (!invariant(b) || !decomposeStridedIndex(t, iv, inLoopCb, this, af, &role) ||
          (u64)af.scale % sz || (u64)af.scale / sz < 1 || (u64)af.scale / sz > 8)
        continue;
      role[a->id] = 2;
      base = b;
      disp += af.offset;
      st = (u32)((u64)af.scale / sz);
      return true;
    }
    return false;
  }
  static bool sameBase(const Mem& a, const Mem& b) { return a.base == b.base && a.ix == b.ix; }
  static bool same(const Mem& a, const Mem& b) { return sameBase(a, b) && a.rev == b.rev; }

  // --- value ranges ---
  // lanes of L bits compute words modulo 2^L: sums, products, logic and
  // left shifts are exact there, right shifts need operands that fit in L
  // bits; the interval of word x as a signed value, ok false if unknown
  struct Range {
    i64 lo = 0, hi = 0;
    bool ok = false;
  };
  Vec<Range> ranges;
  Vec<u8> ranged;
  RIVR_NOINLINE Range range(Inst* x, u32 depth = 6) {
    bool memo = inLoop(x) && x->id < ranged.n;
    if (memo && ranged[x->id])
      return ranges[x->id];
    Range r = rangeOf(x, depth);
    if (memo) {
      ranged[x->id] = 1;
      ranges[x->id] = r;
    }
    return r;
  }
  RIVR_NOINLINE Range initRange(u32 depth) {
    if (i0)
      return range(i0, depth);
    Range r;
    bool first = true;
    for (u32 k = 0; k < iv->args.n; k++) {
      if (k == pb)
        continue;
      Range a = range(iv->args[k], depth);
      if (!a.ok)
        return Range();
      if (first) {
        r = a;
        first = false;
      } else {
        r.lo = a.lo < r.lo ? a.lo : r.lo;
        r.hi = a.hi > r.hi ? a.hi : r.hi;
      }
    }
    return r;
  }
  RIVR_NOINLINE bool upperBound(Inst* x, u32 depth, i64& hi) {
    Range r = range(x, depth);
    if (r.ok) {
      hi = r.hi;
      return true;
    }
    if (!depth)
      return false;
    if (x->op == Op::SMin) {
      for (u32 k = 0; k < 2; k++)
        if (x->args[k]->op == Op::Const) {
          hi = x->args[k]->imm;
          return true;
        }
    }
    if (x->op == Op::Select) {
      Inst *c = x->args[0], *t = x->args[1], *f = x->args[2];
      if ((c->op == Op::LtS || c->op == Op::LeS) && !c->imm) {
        if (c->args[0] == t && c->args[1] == f && f->op == Op::Const) {
          hi = f->imm;
          return true;
        }
        if (c->args[0] == f && c->args[1] == t && t->op == Op::Const) {
          hi = t->imm;
          return true;
        }
      }
    }
    return false;
  }
  RIVR_NOINLINE Range rangeOf(Inst* x, u32 depth) {
    u32 W = M.wordBits;
    i64 wmin = W >= 64 ? INT64_MIN : -(1ll << (W - 1)), wmax = W >= 64 ? INT64_MAX : (1ll << (W - 1)) - 1;
    // an empty interval (a loop that never runs: i0 >= n) is unknown, as the rules below take lo <= hi
    auto mk = [&](i64 lo, i64 hi) { Range r; r.lo = lo; r.hi = hi; r.ok = lo <= hi && lo >= wmin && hi <= wmax; return r; };
    auto bitsR = [&](u32 b, bool sign) {
      if (b >= W || b >= 63)
        return Range();
      return sign ? mk(-(1ll << (b - 1)), (1ll << (b - 1)) - 1) : mk(0, (1ll << b) - 1);
    };
    if (x->ty != IT_W || !depth)
      return Range();
    auto arg = [&](u32 k) { return range(x->args[k], depth - 1); };
    auto cnt = [&]() { Inst* c = x->args[1]; return c->op == Op::Const && c->imm >= 0 && c->imm < (i64)W ? (i32)c->imm : -1; };
    // the counter in the body steps by 1 from i0 while below n: i0 <= iv < n
    // (unsigned compares: below an n known to be nonnegative)
    if (x == iv) {
      Range a = initRange(depth - 1), b = range(n, depth - 1);
      if (cmp->imm || (b.ok && b.hi <= wmin))
        return Range();
      if (cmp->op == Op::LtS)
        return mk(a.ok ? a.lo : wmin, b.ok ? b.hi - 1 : wmax - 1);
      return b.ok && b.lo >= 0 ? mk(a.ok && a.lo >= 0 ? a.lo : 0, b.hi - 1) : Range();
    }
    switch (x->op) {
    case Op::Const: return mk(x->imm, x->imm);
    case Op::Load:
    case Op::Arg: return x->size ? bitsR(x->size * 8u, x->sign) : Range();
    case Op::ZExt:
    case Op::SExt: {
      Range a = arg(0), e = bitsR((u32)x->imm, x->op == Op::SExt);
      return a.ok && e.ok && a.lo >= e.lo && a.hi <= e.hi ? a : e;
    }
    case Op::Add:
    case Op::Sub:
    case Op::Mul: {
      // n - iv inside a loop with i0 <= iv < n: 1 <= n - iv <= hi(n) - i0
      if (x->op == Op::Sub && x->args[0] == n && x->args[1] == iv && cmp->op == Op::LtS && !cmp->imm) {
        Range a = initRange(depth - 1);
        i64 hi = 0;
        if (a.ok && a.lo >= 0 && upperBound(n, depth - 1, hi) && hi >= a.lo + 1)
          return mk(1, hi - a.lo);
      }
      // a - ((a + t) & -2^k), a remainder's expansion: ((a + t) mod 2^k) - t
      Inst* m = x->args[1];
      if (x->op == Op::Sub && m->op == Op::And && m->args[1]->op == Op::Const) {
        u64 low = ~(u64)m->args[1]->imm & (W >= 64 ? ~0ull : (1ull << W) - 1);
        Inst *a = x->args[0], *b = m->args[0];
        Range t = b == a ? mk(0, 0) : Range();
        if (b->op == Op::Add && (b->args[0] == a || b->args[1] == a))
          t = range(b->args[b->args[0] == a ? 1 : 0], depth - 1);
        if (!(low & (low + 1)) && low < (1ull << 62) && t.ok && t.lo >= 0)
          return mk(-t.hi, (i64)low - t.lo);
      }
      // a * x + (C - a) * y with 0 <= a <= C: linear in a, monotone in x and y
      if (x->op == Op::Add && x->args[0]->op == Op::Mul && x->args[1]->op == Op::Mul) {
        Inst *p0 = x->args[0], *p1 = x->args[1];
        for (u32 s = 0; s < 2; s++) {
          Inst *ma = s ? p1 : p0, *mc = s ? p0 : p1;
          for (u32 j = 0; j < 2; j++) {
            Inst* sub = mc->args[j];
            i64 C = 0;
            Inst* a = nullptr;
            if (sub->op == Op::Sub && sub->args[0]->op == Op::Const && sub->args[0]->imm > 0) {
              C = sub->args[0]->imm;
              a = sub->args[1];
            } else if (sub->op == Op::Xor && sub->args[1]->op == Op::Const && sub->args[1]->imm > 0 &&
                       ((u64)sub->args[1]->imm & ((u64)sub->args[1]->imm + 1)) == 0) {
              C = sub->args[1]->imm;
              a = sub->args[0];
            } else {
              continue;
            }
            Inst* y = mc->args[1 - j];
            if (ma->args[0] != a && ma->args[1] != a)
              continue;
            Inst* xv = ma->args[ma->args[0] == a ? 1 : 0];
            Range ra = range(a, depth - 1), rx = range(xv, depth - 1), ry = range(y, depth - 1);
            if (!ra.ok || !rx.ok || !ry.ok || ra.lo < 0 || ra.hi > C)
              continue;
            auto eval = [&](i64 av, i64 x0, i64 y0, i64& out) {
              i64 t0, t1;
              return !__builtin_mul_overflow(av, x0, &t0) && !__builtin_mul_overflow(C - av, y0, &t1) &&
                     !__builtin_add_overflow(t0, t1, &out);
            };
            i64 l0, l1, h0, h1;
            if (eval(ra.lo, rx.lo, ry.lo, l0) && eval(ra.hi, rx.lo, ry.lo, l1) &&
                eval(ra.lo, rx.hi, ry.hi, h0) && eval(ra.hi, rx.hi, ry.hi, h1))
              return mk(l0 < l1 ? l0 : l1, h0 > h1 ? h0 : h1);
          }
        }
      }
      Range a = arg(0), b = arg(1);
      if (!a.ok || !b.ok)
        return Range();
      i64 v[4];
      bool of = false;
      if (x->op == Op::Mul) {
        of |= __builtin_mul_overflow(a.lo, b.lo, &v[0]) | __builtin_mul_overflow(a.lo, b.hi, &v[1]);
        of |= __builtin_mul_overflow(a.hi, b.lo, &v[2]) | __builtin_mul_overflow(a.hi, b.hi, &v[3]);
      } else if (x->op == Op::Add) {
        of |= __builtin_add_overflow(a.lo, b.lo, &v[0]) | __builtin_add_overflow(a.hi, b.hi, &v[1]);
        v[2] = v[0], v[3] = v[1];
      } else {
        of |= __builtin_sub_overflow(a.lo, b.hi, &v[0]) | __builtin_sub_overflow(a.hi, b.lo, &v[1]);
        v[2] = v[0], v[3] = v[1];
      }
      if (of)
        return Range();
      i64 lo = v[0], hi = v[0];
      for (i64 t : v) {
        lo = t < lo ? t : lo;
        hi = t > hi ? t : hi;
      }
      return mk(lo, hi);
    }
    // remainders by constants: below the divisor's magnitude, signed by a's
    case Op::RemS:
    case Op::RemU: {
      Inst* d = x->args[1];
      if (d->op != Op::Const || !d->imm || d->imm == INT64_MIN || x->imm)
        return Range();
      i64 r = (d->imm < 0 ? -d->imm : d->imm) - 1;
      if (x->op == Op::RemU)
        return d->imm > 0 ? mk(0, r) : Range();
      Range a = arg(0);
      if (!a.ok)
        return mk(-r, r);
      i64 lo = a.lo < 0 ? a.lo : 0, hi = a.hi > 0 ? a.hi : 0;
      return mk(lo > -r ? lo : -r, hi < r ? hi : r);
    }
    case Op::Neg: {
      Range a = arg(0);
      return a.ok && a.lo > INT64_MIN ? mk(-a.hi, -a.lo) : Range();
    }
    case Op::Not: {
      Range a = arg(0);
      return a.ok ? mk(-a.hi - 1, -a.lo - 1) : Range();
    }
    case Op::And: {
      Range a = arg(0), b = arg(1);
      if (a.ok && b.ok && a.lo >= 0 && b.lo >= 0)
        return mk(0, a.hi < b.hi ? a.hi : b.hi);
      if (a.ok && a.lo >= 0)
        return mk(0, a.hi);
      return b.ok && b.lo >= 0 ? mk(0, b.hi) : Range();
    }
    case Op::Or:
    case Op::Xor: {
      Range a = arg(0), b = arg(1);
      if (!a.ok || !b.ok || a.lo < 0 || b.lo < 0)
        return Range();
      u64 m = (u64)(a.hi > b.hi ? a.hi : b.hi), p = 1;
      while (p <= m)
        p <<= 1;
      return mk(0, (i64)(p - 1));
    }
    case Op::Shl: {
      Range a = arg(0);
      i32 c = cnt();
      if (!a.ok || c < 0 || c >= 62)
        return Range();
      i64 lo, hi;
      if (__builtin_mul_overflow(a.lo, 1ll << c, &lo) || __builtin_mul_overflow(a.hi, 1ll << c, &hi))
        return Range();
      return mk(lo, hi);
    }
    case Op::ShrL: {
      Range a = arg(0);
      i32 c = cnt();
      if (c < 0)
        return Range();
      if (a.ok && a.lo >= 0)
        return mk(a.lo >> c, a.hi >> c);
      return c ? bitsR(W - (u32)c, false) : Range();
    }
    case Op::ShrA: {
      Range a = arg(0);
      i32 c = cnt();
      if (c < 0)
        return Range();
      return a.ok ? mk(a.lo >> c, a.hi >> c) : c ? bitsR(W - (u32)c, true)
                                                 : Range();
    }
    case Op::UAddSat: {
      u32 b = (u32)x->imm;
      if (b >= W || b >= 63)
        return Range();
      i64 m = (1ll << b) - 1;
      Range a = arg(0), c = arg(1);
      if (a.ok && c.ok && a.lo >= 0 && c.lo >= 0 && a.hi <= m && c.hi <= m) {
        i64 lo = a.lo + c.lo, hi = a.hi + c.hi;
        return mk(lo > m ? m : lo, hi > m ? m : hi);
      }
      return mk(0, m);
    }
    case Op::Abs: {
      Range a = arg(0);
      if (!a.ok)
        return Range();
      if (a.lo >= 0)
        return a;
      if (a.lo <= wmin)
        return Range();
      if (a.hi <= 0)
        return mk(-a.hi, -a.lo);
      return mk(0, -a.lo > a.hi ? -a.lo : a.hi);
    }
    case Op::SMin: {
      Range a = arg(0), c = arg(1);
      return a.ok && c.ok ? mk(a.lo < c.lo ? a.lo : c.lo, a.hi < c.hi ? a.hi : c.hi) : Range();
    }
    case Op::SMax: {
      Range a = arg(0), c = arg(1);
      return a.ok && c.ok ? mk(a.lo > c.lo ? a.lo : c.lo, a.hi > c.hi ? a.hi : c.hi) : Range();
    }
    case Op::UMin: {
      Range a = arg(0), c = arg(1);
      if (a.ok && c.ok && a.lo >= 0 && c.lo >= 0)
        return mk(a.lo < c.lo ? a.lo : c.lo, a.hi < c.hi ? a.hi : c.hi);
      if (a.ok && a.lo >= 0)
        return mk(0, a.hi);
      return c.ok && c.lo >= 0 ? mk(0, c.hi) : Range();
    }
    case Op::UMax: {
      Range a = arg(0), c = arg(1);
      return a.ok && c.ok && a.lo >= 0 && c.lo >= 0 ? mk(a.lo > c.lo ? a.lo : c.lo, a.hi > c.hi ? a.hi : c.hi) : Range();
    }
    case Op::Select: {
      Range a = arg(1), b = arg(2);
      return a.ok && b.ok ? mk(a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi) : Range();
    }
    // a join's phi: its operands' union (header phis are reductions)
    case Op::Phi: {
      if (x->bb == H)
        return Range();
      Range u = arg(0);
      for (u32 k = 1; k < x->args.n && u.ok; k++) {
        Range a = arg(k);
        u = a.ok ? mk(a.lo < u.lo ? a.lo : u.lo, a.hi > u.hi ? a.hi : u.hi) : Range();
      }
      return u;
    }
    default: return anyCmp(x->op) ? mk(0, 1) : Range();
    }
  }
  RIVR_NOINLINE static bool fits(const Range& r, u32 bits, bool sign) {
    if (bits >= 64)
      return true;
    if (!r.ok || !bits)
      return false;
    if (sign) {
      i64 lim = (i64)(1ull << (bits - 1));
      return r.lo >= -lim && r.hi < lim;
    }
    return r.lo >= 0 && (u64)r.hi < (1ull << bits);
  }
  // x as the lanes compute it: whole words, or a value that fits
  bool exact(Inst* x, bool sign) { return 8 * S >= M.wordBits || fits(range(x), 8 * S, sign); }

  // a lane operation the unit has (rotates also as shifts and or) that
  // computes the scalar code's bits in lanes of S bytes
  RIVR_NOINLINE bool laneOp(Inst* x) {
    u8 lt = vty(x);
    bool fl = isVecFloat(lt), ft = fl && x->ty == laneTy(lane);
    u32 bits = 8 * S, c = U.caps[lt - IT_V8], fc = caps();
    bool cnt = x->args.n > 1 && x->args[1]->op == Op::Const && (u64)x->args[1]->imm < bits;
    switch (x->op) {
    case Op::Add:
    case Op::Sub:
    case Op::Neg: return !fl && x->ty == IT_W && (c & VC_ADD);
    case Op::UAddSat:
      if (fl || x->ty != IT_W)
        return false;
      if (x->imm == bits)
        return (c & VC_USAT) != 0;
      return x->imm < bits && (c & VC_ADD) && (c & VC_LT) && (c & VC_LOGIC) &&
             fits(range(x->args[0]), (u32)x->imm, false) && fits(range(x->args[1]), (u32)x->imm, false);
    case Op::Abs:
      return !fl && x->ty == IT_W && exact(x->args[0], true) &&
             ((c & VC_ABS) || ((c & VC_SMIN) && (c & VC_ADD)) ||
              ((c & VC_SHRA) && (c & VC_LOGIC) && (c & VC_ADD)) ||
              ((c & VC_LT) && (c & VC_LOGIC) && (c & VC_ADD)));
    case Op::SMin:
    case Op::SMax:
      if (fl || x->ty != IT_W || !exact(x->args[0], true) || !exact(x->args[1], true))
        return false;
      if (c & VC_SMIN)
        return true;
      if ((c & VC_UMIN) && fits(range(x->args[0]), bits - 1, false) && fits(range(x->args[1]), bits - 1, false))
        return true;
      return (c & VC_LT) && (c & VC_LOGIC);
    case Op::UMin:
    case Op::UMax:
      if (fl || x->ty != IT_W || !exact(x->args[0], false) || !exact(x->args[1], false))
        return false;
      if (c & VC_UMIN)
        return true;
      if ((c & VC_SMIN) && fits(range(x->args[0]), bits - 1, false) && fits(range(x->args[1]), bits - 1, false))
        return true;
      return (c & VC_LT) && (c & VC_LOGIC);
    case Op::Mul: return !fl && x->ty == IT_W && (c & (mulShift(x) >= 0 ? VC_SHL : VC_MUL));
    case Op::And:
    case Op::Or:
    case Op::Xor:
    case Op::Not: return !fl && x->ty == IT_W && (c & VC_LOGIC);
    // constant counts below the lane width, as the scalar code defines them
    case Op::Shl: return !fl && x->ty == IT_W && cnt && (c & VC_SHL);
    case Op::ShrL: return !fl && x->ty == IT_W && cnt && (c & VC_SHRL) && exact(x->args[0], false);
    case Op::ShrA: return !fl && x->ty == IT_W && cnt && (c & VC_SHRA) && exact(x->args[0], true);
    case Op::RotL:
    case Op::RotR:
      return !fl && x->ty == IT_W && x->imm == bits && x->args[1]->op == Op::Const &&
             ((c & VC_ROT) || (c & (VC_SHL | VC_SHRL | VC_LOGIC)) == (VC_SHL | VC_SHRL | VC_LOGIC));
    // extensions at least to the lane width, or of values that fit, are the
    // lanes themselves; narrower ones a mask or two shifts
    case Op::SExt:
    case Op::ZExt:
      if (fl)
        return false;
      if (x->imm >= bits || extIsLane(x))
        return true;
      return x->op == Op::ZExt ? (c & VC_LOGIC) != 0 : (c & (VC_SHL | VC_SHRA)) == (VC_SHL | VC_SHRA);
    // compares as lane masks (VC_CMP equality, VC_LT signed less than; the
    // others through not, swapped operands and the sign bit flipped)
    case Op::Eq:
    case Op::Ne:
      return !fl && !mixed && cmpFits(x) && (c & VC_CMP) && (c & VC_LOGIC) && (c & VC_ADD);
    case Op::LtS:
      if (mixed && bits == 32 && (fc & VC_FTOI) && (c & VC_SHRA)) {
        bool used = false;
        for (Inst* u : x->users) {
          if (dbg(u))
            continue;
          if (!decrementNegative(u) || !laneValue(u->args[2]))
            return false;
          used = true;
        }
        return used;
      }
      [[fallthrough]];
    case Op::LeS:
    case Op::LtU:
    case Op::LeU:
      return !fl && !mixed && cmpFits(x) && (c & VC_LT) && (c & VC_LOGIC) && (c & VC_ADD);
    // float compares as masks of the float lanes, for branches only (no
    // integer lanes beside them)
    case Op::FEq:
    case Op::FNe:
    case Op::FLt:
    case Op::FLe:
      if (f16Max)
        return x->args[0]->ty == IT_F16 && x->args[1]->ty == IT_F16 && branchesOnly(x);
      return fl && !mixed &&
             (x->args[0]->ty == laneTy(lane) || (x->args[0]->ty == IT_F16 && lane == IT_VF32 && (c & VC_HALF))) &&
             (c & VC_LOGIC) && (c & (x->op == Op::FEq || x->op == Op::FNe ? VC_CMP : VC_LT)) && branchesOnly(x);
    // selects by their condition's mask, phis of joins by their edges'
    case Op::Select: return !fl && x->ty == IT_W && cond(x->args[0]) &&
                            (!mixed || (bits == 32 && (fc & VC_FTOI) && (c & VC_ADD) && decrementNegative(x)));
    case Op::Phi: return !mixed && (f16Max ? x->ty == IT_F16 : fl ? ft || (x->ty == IT_F16 && lane == IT_VF32 && (c & VC_HALF))
                                                                  : x->ty == IT_W) &&
                         (c & VC_LOGIC);
    case Op::FAdd:
    case Op::FSub:
    case Op::FNeg:
    case Op::FAbs: return ft && (c & VC_FADD);
    case Op::FMul: return ft && ((c & VC_FMUL) || (dotOnly() && dotTerm(x)));
    // refined estimates only with -ffast-math, exact square root with VC_FSQRT
    case Op::FDiv: return ft && ((c & VC_FDIV) || (M.fast && (c & VC_FAPPROX)));
    case Op::FSqrt: return ft && ((c & VC_FSQRT) || (M.fast && (c & VC_FAPPROX)));
    case Op::FMin: return ft && (c & VC_FMIN);
    case Op::FMax: return f16Max ? (x->ty == IT_F16 && (c & VC_SMIN)) : (ft && (c & VC_FMIN));
    // Signed conversions between lanes of equal width.
    case Op::IToF: {
      Inst* a = x->args[0];
      u32 w = U.cvtBits ? U.cvtBits : bits;
      return ft && mixed && (c & VC_CVT) && x->args.n == 1 && a->ty == IT_W && laneValue(a) &&
             ((x->sign && w == bits && M.wordBits == bits) || fits(range(a), w, true));
    }
    case Op::FToI:
      return mixed && x->ty == IT_W && x->sign && !x->imm && x->args[0]->ty == laneTy(lane) &&
             (M.wordBits == bits ? (fc & (VC_CVT | VC_FTOI)) : (fc & VC_FTOI) && fitsI32(x->args[0]));
    // f16 to and from f32 lanes: the accesses convert
    case Op::FConv:
      return lane == IT_VF32 && (c & VC_HALF) &&
             ((x->ty == IT_F32 && x->args[0]->ty == IT_F16) ||
              (x->ty == IT_F16 && x->args[0]->ty == IT_F32 && halfStoreOnly(x)));
    default: return false;
    }
  }
  RIVR_NOINLINE static bool halfStoreOnly(Inst* x) {
    for (Inst* u : x->users)
      if (!dbg(u) && !(u->op == Op::Store && u->size == 2 && u->args[1] == x && u->args[0] != x))
        return false;
    return true;
  }
  // a float compare that only branches use (no 0 or 1 in float lanes)
  RIVR_NOINLINE static bool branchesOnly(Inst* x) {
    for (Inst* u : x->users)
      if (!dbg(u) && u->op != Op::CondBr)
        return false;
    return true;
  }
  // a select's or branch's condition as a lane mask: a compare's, or the
  // nonzero lanes of a value that fits them
  RIVR_NOINLINE bool cond(Inst* x) {
    u32 c = caps(), bits = 8 * S;
    bool mask = anyCmp(x->op) && laneValue(x);
    if (isVecFloat(lane))
      return (c & VC_LOGIC) && mask;
    return (c & VC_LOGIC) && (mask || ((c & VC_CMP) && (fits(range(x), bits, false) || fits(range(x), bits, true))));
  }
  bool laneValue(Inst* x) {
    return inLoop(x) && (role[x->id] == 1 || x->op == Op::Load || (x == iv && ivLane) || (x == step && stepLane));
  }
  bool operand(Inst* x) { return laneValue(x) || (invariant(x) && !role[x->id] && x != iv); }
  // a product by a power of two below the lane width, the constant on either
  // side: its shift count, -1 else (a shift needs no splat)
  RIVR_NOINLINE i32 mulShift(Inst* x) {
    if (x->op != Op::Mul)
      return -1;
    for (Inst* c : x->args)
      if (c->op == Op::Const && c->imm > 0 && !(c->imm & (c->imm - 1)) && (u64)c->imm < (1ull << (8 * S - 1)))
        return __builtin_ctzll((u64)c->imm);
    return -1;
  }
  bool extIsLane(Inst* x) { return x->imm >= 8 * S || fits(range(x->args[0]), (u32)x->imm, x->op == Op::SExt); }

  RIVR_NOINLINE bool access(Inst* m) {
    bool st = m->op == Op::Store;
    Inst* v = st ? m->args[1] : m;
    u8 ty = v->ty;
    if (ty != IT_W && ty != IT_F16 && ty != IT_F32 && ty != IT_F64)
      return false;
    if (isFloatTy(ty) && m->size != floatBits(ty) / 8)
      return false;
    // float loops access their lane type (f16 elements converted in f32
    // lanes), integers beside them make them mixed; integer loops choose
    // their lanes from their accesses and values (chooseLane)
    if (isFloatTy(ty)) {
      u8 fl = ty == IT_F64 ? (u8)IT_VF64 : (u8)IT_VF32;
      if (isVecFloat(flane) && fl != flane)
        return false;
      flane = fl;
    } else {
      ints = true;
      if (!isVecFloat(flane))
        flane = IT_V8;
    }
    mixed = ints && isVecFloat(flane);
    if (m->size > M.wordBits / 8 && !isFloatTy(ty))
      return false;
    Mem a{m, nullptr, 0, m->size, nullptr};
    if (!address(m->args[0], a)) {
      a.ix = nullptr;
      if (ty == IT_F16 || !strided(m->args[0], m->size, a.base, a.disp, a.st))
        return false;
    }
    if (a.rev) {
      if (!U.bytes || !U.reverse || (U.align && !U.alignOpt))
        return false;
      reverse = true;
    }
    mem.push(a);
    return true;
  }
  static u8 laneType(u32 bytes) { return bytes == 1 ? (u8)IT_V8 : bytes == 2 ? (u8)IT_V16
                                                              : bytes == 4   ? (u8)IT_V32
                                                                             : (u8)IT_V64; }
  bool lanesFit(u32 bytes) { return vbytes() == 0 || vbytes() >= 2 * bytes; }
  // the lane ops of the body under lane type lane
  RIVR_NOINLINE bool opsFit() {
    if (!U.caps[lane - IT_V8])
      return false;
    if (!redsFit() || !groupsFit() || (dotOnly() && !reds.n))
      return false;
    // counter lanes: a vector of i0 + j stepped by adds (fixed width), or VIota
    if (ivLane && (isVecFloat(lane) || !(caps() & VC_ADD) || (!U.bytes && !(caps() & VC_IOTA))))
      return false;
    for (u32 j = 0; j < mem.n; j++) {
      if (mem[j].rev && mem[j].sz != S)
        return false;
      if (mem[j].sz != S && !isVecFloat(lane) && !(caps() & VC_WIDEN) && (grp[j] == ~0u || groups[grp[j]].seg))
        return false;
      if (mixed) {
        const Mem& m = mem[j];
        bool narrow = m.op->op == Op::Store && m.op->args[1]->ty == IT_W && m.sz < S &&
                      (caps() & VC_FTOI) && (U.caps[laneType(S) - IT_V8] & VC_WIDEN);
        bool widen = m.op->op == Op::Load && m.op->ty == IT_W && m.sz < S &&
                     (caps() & VC_CVT) && (U.caps[laneType(S) - IT_V8] & VC_WIDEN);
        if (m.st != 1 || (m.sz != S && !narrow && !widen))
          return false;
      } else if (mem[j].sz != S && isVecFloat(lane) && !(caps() & VC_HALF))
        return false;
    }
    // Mixed loops use full-width or widening integer loads and may truncate integer stores.
    if (mixed && (!(caps() & (VC_CVT | VC_FTOI)) || masked || ivLane || groups.n || U.realign))
      return false;
    // lane masks: the logic of the lanes
    if (masked && !(caps() & VC_LOGIC))
      return false;
    for (Inst* x : seq) {
      bool sel = (x->op == Op::CondBr || x->op == Op::Select) && role[x->id] != 1;
      if ((role[x->id] == 1 && !laneOp(x)) || (sel && !cond(x->args[0])))
        return false;
      // a switch's cases as equality masks of the value and the constants
      for (u32 k = 1; x->op == Op::Switch && k < x->args.n; k++) {
        Range a = range(x->args[0]), c = range(x->args[k]);
        u32 bits = 8 * S;
        if (!(caps() & VC_CMP) || x->args[k]->op != Op::Const ||
            !((fits(a, bits, false) && fits(c, bits, false)) || (fits(a, bits, true) && fits(c, bits, true))))
          return false;
      }
    }
    return true;
  }
  static bool isNonNegF16(Inst* k) { return k->op == Op::Const && k->ty == IT_F16 && (u64)k->imm <= 0x7c00u; }
  // f16 loops whose only float ops are max(x, k) with non-negative finite f16 k
  // (0x0000..0x7c00): signed 16-bit integer SMax matches IEEE f16 order
  RIVR_NOINLINE bool isF16MaxLoop() {
    if (flane != IT_VF32 || U.caps[IT_VF16 - IT_V8] || mixed || reds.n || groups.n || !mem.n ||
        !(U.caps[IT_V16 - IT_V8] & VC_SMIN))
      return false;
    auto okF16 = [&](Inst* v) { return laneValue(v) || v->op == Op::Const; };
    for (const Mem& m : mem) {
      u8 ty = m.op->op == Op::Store ? m.op->args[1]->ty : m.op->ty;
      if (m.sz != 2 || ty != IT_F16)
        return false;
      if (m.op->op == Op::Store && (!every[ri[m.op->bb->id]] || !okF16(m.op->args[1])))
        return false;
    }
    auto edgeFrom = [](Block* p, Block* join, Block*& brB, bool& isTrue) {
      if (p->term() && p->term()->op == Op::CondBr && p->term()->tgt[0] != p->term()->tgt[1] &&
          (p->term()->tgt[0] == join || p->term()->tgt[1] == join)) {
        brB = p;
        isTrue = p->term()->tgt[0] == join;
        return true;
      }
      if (p->preds.n == 1 && p->preds[0]->term() && p->preds[0]->term()->op == Op::CondBr &&
          p->preds[0]->term()->tgt[0] != p->preds[0]->term()->tgt[1] &&
          (p->preds[0]->term()->tgt[0] == p || p->preds[0]->term()->tgt[1] == p)) {
        brB = p->preds[0];
        isTrue = brB->term()->tgt[0] == p;
        return true;
      }
      return false;
    };
    bool hasMax = false;
    for (Inst* x : seq) {
      if (x->op == Op::Switch || x->op == Op::Select)
        return false;
      if (role[x->id] != 1)
        continue;
      if (x->op == Op::FMax) {
        if (x->ty != IT_F16 || !okF16(x->args[0]) || !okF16(x->args[1]) ||
            (!isNonNegF16(x->args[0]) && !isNonNegF16(x->args[1])))
          return false;
        hasMax = true;
      } else if (x->op == Op::FLt || x->op == Op::FLe) {
        if (x->args[0]->ty != IT_F16 || x->args[1]->ty != IT_F16 || !branchesOnly(x) || !okF16(x->args[0]) ||
            !okF16(x->args[1]) || (!isNonNegF16(x->args[0]) && !isNonNegF16(x->args[1])))
          return false;
        hasMax = true;
      } else if (x->op == Op::Phi) {
        if (x->ty != IT_F16 || x->args.n != 2 || !okF16(x->args[0]) || !okF16(x->args[1]))
          return false;
        Block *b0 = nullptr, *b1 = nullptr;
        bool t0 = false, t1 = false;
        if (!edgeFrom(x->bb->preds[0], x->bb, b0, t0) || !edgeFrom(x->bb->preds[1], x->bb, b1, t1) || b0 != b1 ||
            t0 == t1 || !every[ri[b0->id]])
          return false;
        Inst* c = b0->term()->args[0];
        if ((c->op != Op::FLt && c->op != Op::FLe) || (!isNonNegF16(c->args[0]) && !isNonNegF16(c->args[1])))
          return false;
        Inst *tv = t0 ? x->args[0] : x->args[1], *fv = t0 ? x->args[1] : x->args[0];
        if (tv != c->args[1] || fv != c->args[0])
          return false;
      } else {
        return false;
      }
    }
    return hasMax;
  }
  // floats: their accesses' lanes; integers: the narrowest lanes, at least
  // the widest access, that compute every value as the scalar code
  RIVR_NOINLINE bool chooseLane() {
    if (flane != IT_V8) {
      // f16 arithmetic in f16 lanes where the unit has them, else f32 lanes
      // of converted f16 elements
      bool half = flane == IT_VF32 && U.caps[IT_VF16 - IT_V8] && !mixed;
      for (const Mem& m : mem)
        half &= m.sz == 2;
      lane = IT_VF16;
      S = 2;
      if (half && lanesFit(S) && opsFit())
        return true;
      f16Max = isF16MaxLoop();
      if (f16Max) {
        lane = IT_V16;
        S = 2;
        if (lanesFit(S) && opsFit())
          return true;
        f16Max = false;
      }
      lane = flane;
      S = flane == IT_VF32 ? 4 : 8;
      return lanesFit(S) && opsFit();
    }
    u32 widest = 0;
    for (const Mem& m : mem)
      widest = m.sz > widest ? m.sz : widest;
    for (S = widest; S <= M.wordBits / 8; S *= 2) {
      lane = laneType(S);
      if (lanesFit(S) && opsFit())
        return true;
    }
    return false;
  }

  // strided accesses of an array, stride and kind form groups from their
  // lowest offset on, within a structure of st elements; stores write every
  // field once. Loads that read a gap at the end leave one element more.
  RIVR_NOINLINE bool interleave() {
    grp.assign(mem.n, ~0u);
    auto like = [&](const Mem& a, const Mem& b) {
      return a.base == b.base && a.st == b.st && a.sz == b.sz && (a.op->op == Op::Store) == (b.op->op == Op::Store);
    };
    for (u32 i = 0; i < mem.n; i++) {
      while (mem[i].st > 1 && grp[i] == ~0u) {
        u32 lo = i;
        for (u32 j = 0; j < mem.n; j++)
          if (grp[j] == ~0u && like(mem[i], mem[j]) && mem[j].disp < mem[lo].disp)
            lo = j;
        const Mem& s = mem[lo];
        Group g{s.base, s.disp, s.sz, s.st, 0, s.op->op == Op::Store, U.seg >= s.st, false, nullptr, nullptr, nullptr};
        for (u32 j = 0; j < mem.n; j++) {
          i64 d = mem[j].disp - g.start;
          if (grp[j] != ~0u || !like(s, mem[j]) || d >= (i64)(g.st * g.sz) || d % g.sz)
            continue;
          u32 bit = 1u << (d / g.sz);
          if (g.store && (g.used & bit))
            return false;
          g.used |= bit;
          g.sign |= mem[j].op->sign;
          if (!g.first)
            g.first = mem[j].op;
          g.last = mem[j].op;
          grp[j] = groups.n;
        }
        if (g.store && g.used != (1u << g.st) - 1)
          return false;
        if (!g.store && !(g.seg && U.segUsed) && !(g.used >> (g.st - 1)))
          tail = 1;
        g.src = psrc.n;
        psrc.resize(psrc.n + g.st);
        groups.push(g);
      }
    }
    return true;
  }
  // packed structures: a power of two of bytes in each lane, fields taken
  // apart by shifts and masks, or put together by masks, shifts and or;
  // else permuted where the unit has byte permutes, or loaded at the
  // structure width and narrowed into lanes (VC_NARROW)
  bool packedNarrow(const Group& g) const { return !g.seg && !g.perm && !g.dotb && !g.store && g.st * g.sz > S; }
  RIVR_NOINLINE bool narrowFits(const Group& g) {
    u32 w = g.st * g.sz;
    if (g.store || isVecFloat(lane) || !U.bytes || (w & (w - 1)) || w <= S || w > M.wordBits / 8 || !lanesFit(w))
      return false;
    u32 cw = U.caps[laneType(w) - IT_V8];
    u32 need = g.sz == S ? (u32)VC_SHRL : (u32)(VC_SHRL | VC_LOGIC | (g.sign ? VC_SHL | VC_SHRA : 0u));
    if ((cw & need) != need)
      return false;
    for (u32 s = S; s < w; s *= 2)
      if (!(U.caps[laneType(s) - IT_V8] & VC_NARROW))
        return false;
    return true;
  }
  // stride-2 or stride-4 unsigned byte group consumed solely by a constant-
  // weighted linear combination in i16 lanes whose pairwise products cannot
  // saturate vpmaddubsw (either signed i8 coeffs directly, or unsigned u8
  // coeffs with pixels biased by -128 via xor 0x80)
  RIVR_NOINLINE bool dotbFits(Group& g, u32 gi) {
    if (g.store || g.sz != 1 || (g.st != 2 && g.st != 4) || g.sign)
      return false;
    if (S != 2 || isVecFloat(lane) || !U.bytes || U.bytes < 16 || !(caps() & VC_DOTB) || mixed)
      return false;
    Block* bb = g.first->bb;
    Vec<Inst*> loads;
    for (u32 j = 0; j < mem.n; j++) {
      if (grp[j] != gi)
        continue;
      if (mem[j].op->bb != bb)
        return false;
      loads.push(mem[j].op);
    }
    auto isLin = [&](Inst* u) {
      if (u->bb != bb || (aff.n && aff[u->id]))
        return false;
      if (u->op == Op::Add || u->op == Op::Sub || u->op == Op::Neg)
        return true;
      if (u->op == Op::Mul)
        return u->args[0]->op == Op::Const || u->args[1]->op == Op::Const;
      if (u->op == Op::Shl)
        return u->args[1]->op == Op::Const && u->args[1]->imm >= 0 && u->args[1]->imm < 16;
      return false;
    };
    // find a maximal linear root in bb whose DAG consumes every load of g;
    // stop if any store or memory-modifying op appears after g.first so
    // emitting VLoads at g.dotRoot never reorders a load past a store
    Vec<u8> inTree;
    Vec<Inst*> nodes;
    bool seenFirst = false;
    for (Inst* cand : bb->insts) {
      if (cand == g.first)
        seenFirst = true;
      if (cand->dead || !seenFirst)
        continue;
      if (cand->op == Op::Store || cand->op == Op::VStore || isCall(cand->op) || cand->op == Op::Syscall ||
          cand->op == Op::Asm || isMemOp(cand->op) || cand->vol)
        break;
      if (!isLin(cand))
        continue;
      bool maximal = false;
      for (Inst* u : cand->users)
        if (!dbg(u) && !isLin(u)) {
          maximal = true;
          break;
        }
      if (!maximal)
        continue;
      inTree.clear();
      inTree.resize(f->nextId);
      nodes.clear();
      i64 coeff[4] = {}, constOff = 0;
      u32 seenLoads = 0, steps = 0;
      auto parse = [&](auto& self, Inst* x, i64 scale) -> bool {
        if (++steps > 64)
          return false;
        if (x->op == Op::Const) {
          constOff += scale * x->imm;
          return true;
        }
        if (x->op == Op::Load) {
          u32 mi = memIdx(x);
          if (mi == ~0u || grp[mi] != gi)
            return false;
          if (!inTree[x->id]) {
            inTree[x->id] = 1;
            nodes.push(x);
            seenLoads++;
          }
          u32 pos = (u32)(mem[mi].disp - g.start);
          coeff[pos] += scale;
          return true;
        }
        if (!isLin(x))
          return false;
        if (!inTree[x->id]) {
          inTree[x->id] = 1;
          nodes.push(x);
        }
        if (x->op == Op::Add)
          return self(self, x->args[0], scale) && self(self, x->args[1], scale);
        if (x->op == Op::Sub)
          return self(self, x->args[0], scale) && self(self, x->args[1], -scale);
        if (x->op == Op::Neg)
          return self(self, x->args[0], -scale);
        if (x->op == Op::Mul) {
          bool c0 = x->args[0]->op == Op::Const;
          return self(self, x->args[c0 ? 1 : 0], scale * x->args[c0 ? 0 : 1]->imm);
        }
        return self(self, x->args[0], scale * (1ll << x->args[1]->imm));
      };
      if (!parse(parse, cand, 1) || seenLoads != loads.n)
        continue;
      bool ok = true;
      for (Inst* n : nodes) {
        if (n == cand)
          continue;
        for (Inst* u : n->users)
          if (!dbg(u) && !inTree[u->id]) {
            ok = false;
            break;
          }
        if (!ok)
          break;
      }
      if (!ok)
        continue;
      u32 nonzero = 0;
      for (u32 p = 0; p < g.st; p++)
        if (coeff[p])
          nonzero++;
      if (nonzero < 2)
        continue;
      // check unbiased (signed i8 coeffs) then biased (unsigned u8 coeffs, pixels ^ 0x80)
      bool unb = true, bia = true;
      for (u32 p = 0; p < g.st; p++) {
        if (coeff[p] < -128 || coeff[p] > 127)
          unb = false;
        if (coeff[p] < 0 || coeff[p] > 255)
          bia = false;
      }
      for (u32 j = 0; j < g.st; j += 2) {
        i64 a = coeff[j], b = coeff[j + 1];
        i64 hi = 255 * (a > 0 ? a : 0) + 255 * (b > 0 ? b : 0);
        i64 lo = 255 * (a < 0 ? a : 0) + 255 * (b < 0 ? b : 0);
        if (hi > 32767 || lo < -32768)
          unb = false;
        if (a + b > 256)
          bia = false;
      }
      if (!unb && !bia)
        continue;
      g.dotBias = !unb;
      i64 sumC = 0;
      for (u32 p = 0; p < 4; p++) {
        i64 c = p < g.st ? coeff[p] : 0;
        g.dotC[p] = (u8)c;
        sumC += c;
      }
      g.dotOff = (constOff + (g.dotBias ? 128 * sumC : 0)) & 0xffff;
      g.dotRoot = cand;
      g.dotVec = g.dotOffVec = nullptr;
      for (Inst* n : nodes)
        dotDead[n->id] = 1;
      return true;
    }
    return false;
  }
  RIVR_NOINLINE bool groupsFit() {
    u32 c = caps();
    dotDead.clear();
    dotDead.resize(f->nextId);
    dotSign = nullptr;
    for (u32 gi = 0; gi < groups.n; gi++) {
      Group& g = groups[gi];
      u32 w = g.st * g.sz, need = g.store ? VC_SHL | VC_LOGIC : VC_SHRL | VC_LOGIC | (g.sign ? VC_SHL | VC_SHRA : 0u);
      g.perm = g.dotb = false;
      g.dotRoot = g.dotVec = g.dotOffVec = nullptr;
      if (dotbFits(g, gi)) {
        g.dotb = true;
        continue;
      }
      if (g.seg || (!isVecFloat(lane) && !(w & (w - 1)) && w <= S && (w == S || (c & VC_WIDEN)) && (c & need) == need))
        continue;
      if (permFits(g)) {
        g.perm = true;
        continue;
      }
      if (!narrowFits(g))
        return false;
    }
    return true;
  }
  // fields of sz bytes into lanes of S: floats as they are, integers extended
  // (signed ones placed at the lanes' top and shifted back) or truncated
  RIVR_NOINLINE bool permFits(const Group& g) {
    if (!U.perm || !U.bytes || S > U.perm || g.sz > S || mixed || (isVecFloat(lane) && U.fpBytes))
      return false;
    if (g.store && window(g) < U.perm && !U.permPart)
      return false;
    if (isVecFloat(lane))
      return g.sz == S;
    return g.store || !g.sign || g.sz == S || (caps() & VC_SHRA);
  }

  // permuted groups (Nuzman, Rosen and Zaks; the 128-bit inserts and in-lane
  // shuffles of AoS to SoA in Intel's optimization manual): block j of perm
  // bytes holds lanes j * B .. j * B + B - 1, B = perm / S, whose structures
  // are a window of w = B * st * sz bytes; the sources are its blocks of perm
  // bytes (the last one ending at the window's end), read for every block of
  // the vector (VLoad aux 4) and permuted into fields, or stored from pieces
  // permuted from the fields (VStore aux 4)
  u32 window(const Group& g) const { return U.perm / S * g.st * g.sz; }
  u32 pieces(const Group& g) const { return (window(g) + U.perm - 1) / U.perm; }
  RIVR_NOINLINE u32 srcOff(const Group& g, u32 q) const {
    u32 w = window(g);
    return w > U.perm && q + 1 == pieces(g) ? w - U.perm : q * U.perm;
  }
  // the control of source q for field pos of a load (top: the field at the
  // lanes' top), or of piece q from field pos for a store, the window's
  // bytes from their first source; false if it has no byte
  RIVR_NOINLINE bool permCtl(const Group& g, u32 pos, bool top, u32 q, Vec<u8>& c) {
    u32 PB = U.perm, sz = g.sz, ss = g.st * sz, w = window(g), lo = top ? S - sz : 0;
    bool be = M.bigEndian, any = false;
    c.resize(PB);
    for (u32 k = 0; k < PB; k++) {
      c[k] = (u8)(0x80 + PB);
      if (g.store) {
        u32 wi = srcOff(g, q) + k, r = wi % ss;
        if (wi >= w || r / sz != pos)
          continue;
        u32 es = be ? sz - 1 - r % sz : r % sz;
        c[k] = (u8)(wi / ss * S + (be ? S - 1 - es : es));
        any = true;
        continue;
      }
      u32 e = k % S, sg = be ? S - 1 - e : e;
      if (sg < lo || sg >= lo + sz)
        continue;
      u32 es = sg - lo, wi = k / S * ss + pos * sz + (be ? sz - 1 - es : es), o = 0;
      while (wi >= srcOff(g, o) + PB)
        o++;
      if (o != q)
        continue;
      c[k] = (u8)(wi - srcOff(g, q));
      any = true;
    }
    return any;
  }
  // the permutes of field pos of a load
  RIVR_NOINLINE u32 permOps(const Group& g, u32 pos, bool top) {
    Vec<u8> c;
    u32 n = 0;
    for (u32 q = 0; q < pieces(g); q++)
      n += permCtl(g, pos, top, q, c);
    return n;
  }
  bool top(const Group& g, Inst* x) const { return x->sign && S > g.sz; }
  // the loads of permuted groups read past their last field: elements left
  // to the scalar loop
  RIVR_NOINLINE void permTail() {
    for (const Group& g : groups) {
      if (g.dotb) {
        if (!(g.used >> (g.st - 1) & 1) && tail < 1)
          tail = 1;
        continue;
      }
      if (!g.perm || g.store)
        continue;
      u32 hi = 0, w = window(g), ss = g.st * g.sz;
      for (u32 p = 0; p < g.st; p++)
        hi = g.used >> p & 1 ? p : hi;
      u32 over = (g.st - 1 - hi) * g.sz + (w < U.perm ? U.perm - w : 0), t = (over + ss - 1) / ss;
      tail = t > tail ? t : tail;
    }
  }
  // the index of control c among the loop's (added if new)
  RIVR_NOINLINE u32 ctlIndex(const Vec<u8>& c) {
    u32 PB = U.perm, n = ctlBytes.n / PB;
    for (u32 j = 0; j < n; j++) {
      bool eq = true;
      for (u32 k = 0; k < PB && eq; k++)
        eq = ctlBytes[j * PB + k] == c[k];
      if (eq)
        return j;
    }
    for (u8 x : c)
      ctlBytes.push(x);
    ctlInst.push(nullptr);
    return n;
  }
  // the controls of the permuted groups
  RIVR_NOINLINE u32 permCtls() {
    ctlBytes.clear();
    ctlInst.clear();
    Vec<u8> c;
    for (u32 j = 0; j < mem.n; j++) {
      if (grp[j] == ~0u || !groups[grp[j]].perm)
        continue;
      const Group& g = groups[grp[j]];
      u32 pos = (u32)((mem[j].disp - g.start) / g.sz);
      for (u32 q = 0; q < pieces(g); q++)
        if (permCtl(g, pos, !g.store && top(g, mem[j].op), q, c))
          ctlIndex(c);
    }
    return ctlInst.n;
  }
  bool anyPerm() const {
    for (const Group& g : groups)
      if (g.perm || g.dotb)
        return true;
    return false;
  }
  // a read-only vector constant in .rodata, deduplicated by prefix and bytes
  RIVR_NOINLINE Inst* rodataVec(Vec<u8>&& data, u8 ty, u32 sz, u32 lanes, std::string_view pfx, Block* at = nullptr) {
    if (!at)
      at = G;
    u32 gi = 0, align = U.align > U.bytes ? U.align : U.bytes;
    for (; gi < M.globals.n; gi++) {
      const Global& o = M.globals[gi];
      bool eq = o.sect == Global::RODATA && o.align >= align && o.data.n == data.n &&
                svSub(::S(o.name), 0, pfx.size()) == pfx;
      for (u32 k = 0; k < data.n && eq; k++)
        eq = o.data[k] == data[k];
      if (eq)
        break;
    }
    if (gi == M.globals.n) {
      Global& o = M.globals.add();
      o.name = strtab.internf("%.*s%u", (int)pfx.size(), pfx.data(), gi);
      o.align = align;
      o.size = data.n;
      o.data = std::move(data);
      if (M.escapes.n)
        M.escapes.push((u8)0);
    }
    Inst* a = mkW(at, Op::Global);
    a->imm = gi;
    Inst* v = make(at, Op::VLoad, ty, a, k(at, lanes));
    v->size = (u8)sz;
    v->aux = 2;
    return v;
  }
  // the control vector of bytes c (repeated in each block), a constant of
  // the module, in G
  RIVR_NOINLINE Inst* ctl(const Vec<u8>& c) {
    u32 j = ctlIndex(c);
    if (ctlInst[j])
      return ctlInst[j];
    Vec<u8> data;
    for (u32 r = 0; r < U.bytes / U.perm; r++)
      for (u8 x : c)
        data.push(x);
    return ctlInst[j] = rodataVec(std::move(data), IT_V8, 1, U.bytes, ".Lvperm");
  }

  // r = phi(init, root): r's users in the loop and theirs up to root (its
  // chain) are operations r op x of one kind (Sub: r the minuend), phis of
  // the body's joins and selects (r unchanged on some paths or lanes) and
  // extensions of one kind (ext, applied after the loop: on every path from
  // an operation to root, and init extended unless root is one); only root
  // feeds r, r may be used after the loop
  bool isChain(Inst* y, Inst* r, u32 id) { return y == r || (role[y->id] == 5 && chain[y->id] == id); }
  Inst* redX(Inst* o) { return role[o->args[0]->id] == 4 || role[o->args[0]->id] == 5 ? o->args[1] : o->args[0]; }
  static bool isExt(Inst* x) { return x->op == Op::SExt || x->op == Op::ZExt; }
  static bool isFloat(const Red& r) { return isFloatTy(r.phi->ty); }
  static Op comb(const Red& r) { return r.op->op == Op::Sub ? Op::Add : r.op->op == Op::FSub ? Op::FAdd
                                                                                             : r.op->op; }
  // the accumulator's identity in lanes: all ones for And, else zero
  // (+0.0 for float sums: reassociation ignores the sign of zero, as GCC's)
  RIVR_NOINLINE Inst* ident(const Red& r) {
    if (!isFloat(r))
      return mkV(G, Op::VSplat, k(G, r.op->op == Op::And ? -1 : 0));
    Inst* z = make(G, Op::Const, r.phi->ty);
    z->imm = 0;
    return dotOnly() ? z : mkV(G, Op::VSplat, z);
  }
  struct DepCand {
    Inst* b;
    Inst* a;
    Inst* add;
    Inst* ext;
    Inst* src;
    bool pre;
  };
  // float sums (FAdd, FSub): partial sums in lanes when associative, or
  // ordered IEEE-754 sum onto a scalar accumulator when the unit has VC_OREDF
  RIVR_NOINLINE bool reduction(Inst* r, const Vec<DepCand>& deps) {
    bool fl = (r->ty == IT_F32 || r->ty == IT_F64) &&
              (M.assoc || (U.caps[(r->ty == IT_F32 ? IT_VF32 : IT_VF64) - IT_V8] & VC_OREDF));
    if (r->ty != IT_W && !fl)
      return false;
    auto isDepUse = [&](Inst* v, Inst* y) {
      for (const DepCand& d : deps)
        if (d.a == r && d.src == v && d.add == y)
          return true;
      return false;
    };
    Inst* u = r->args[pb];
    u32 id = reds.n;
    Red red{r, nullptr, nullptr, u, nullptr};
    role[r->id] = 4;
    Vec<Inst*> work;
    work.push(r);
    while (work.n) {
      Inst* v = work.back();
      work.pop();
      for (Inst* y : v->users) {
        if (dbg(y) || isDepUse(v, y))
          continue;
        if (!inLoop(y)) {
          if (v == r)
            continue;
          return false;
        }
        if (y == r) {
          if (v != u)
            return false;
          continue;
        }
        if (v == u || (role[y->id] == 5 && chain[y->id] != id))
          return false;
        if (role[y->id] == 5)
          continue;
        if (role[y->id] || !inBody(y))
          return false;
        if (fl && (isExt(y) || y->op == Op::Phi || y->op == Op::Select))
          return false;
        if (isExt(y)) {
          if (red.ext && (red.ext->op != y->op || red.ext->imm != y->imm))
            return false;
          if (!red.ext)
            red.ext = y;
        } else if (y->op != Op::Phi && y->op != Op::Select) {
          bool ok = fl ? y->op == Op::FAdd || y->op == Op::FSub
                       : y->op == Op::Add || y->op == Op::Sub || y->op == Op::Xor || y->op == Op::Or || y->op == Op::And;
          if (!ok || (red.op && red.op->op != y->op))
            return false;
          if (!red.op)
            red.op = y;
        }
        role[y->id] = 5;
        chain[y->id] = id;
        work.push(y);
      }
    }
    if (!red.op || role[u->id] != 5)
      return false;
    // ordered IEEE-754 float sum: a single op directly on the phi (no reassociation)
    if (fl && !M.assoc && (u != red.op || (u->args[0] != r && u->args[1] != r)))
      return false;
    // phis and selects of chain nodes only (not a select's condition);
    // operations of one chain operand (Sub: the minuend) and an x outside
    // it; in reverse order, whether every path to root passes an extension
    Vec<u8> extd;
    extd.resize(f->nextId);
    for (u32 j = seq.n; j-- > 0;) {
      Inst* x = seq[j];
      if (role[x->id] != 5 || chain[x->id] != id)
        continue;
      bool sel = x->op == Op::Select, all = x != u;
      for (Inst* y : x->users)
        all &= dbg(y) || isDepUse(x, y) || (role[y->id] == 5 && extd[y->id]);
      extd[x->id] = isExt(x) || all;
      if (x->op == Op::Phi || sel) {
        for (u32 k = 0; k < x->args.n; k++)
          if (isChain(x->args[k], r, id) != (!sel || k > 0))
            return false;
      } else if (!isExt(x) && (isChain(x->args[1], r, id) == isChain(x->args[0], r, id) ||
                               ((x->op == Op::Sub || x->op == Op::FSub) && !isChain(x->args[0], r, id)) ||
                               (red.ext && !extd[x->id]))) {
        return false;
      }
    }
    if (red.ext && !isExt(u) && !fits(range(r->args[1 - pb]), (u32)red.ext->imm, red.ext->op == Op::SExt))
      return false;
    reds.push(red);
    return true;
  }
  // reductions in lanes of S bytes: sums need whole words or at least their
  // extension's bits or the low bits their users read (the scalar result is
  // modulo those), logic operations values that fit, and an and its initial
  // value too (lanes without updates keep the identity, ones of the lane's
  // width only); units with partial vectors reduce per vector (VC_RED), or
  // narrow sums of whole vectors in lanes (sums only)
  // reduction q on a dot product unit: a sum of adds only, in loops that
  // store nothing (copies gain nothing)
  RIVR_NOINLINE bool dotSum(u32 q) {
    if (!dotOnly() || !U.bytes)
      return false;
    for (const Mem& m : mem)
      if (m.op->op == Op::Store || m.st > 1)
        return false;
    for (Inst* x : seq)
      if (role[x->id] == 5 && chain[x->id] == q && x->op != Op::FAdd)
        return false;
    return true;
  }
  RIVR_NOINLINE bool redsFit() {
    flushAt = 0;
    for (u32 q = 0; q < reds.n; q++) {
      const Red& r = reds[q];
      u32 c = caps(), bits = 8 * S;
      bool add = r.op->op == Op::Add || r.op->op == Op::Sub;
      if (isFloat(r)) {
        if (!isVecFloat(lane) || laneTy(lane) != r.phi->ty)
          return false;
        if (!M.assoc) {
          if (U.bytes || !(c & VC_OREDF))
            return false;
          continue;
        }
        if ((!(c & VC_FADD) && !dotSum(q)) || (!U.bytes && !(c & VC_RED)))
          return false;
        continue;
      }
      if (isVecFloat(lane) || !(c & (add ? VC_ADD : VC_LOGIC)) || (!U.bytes && !(c & VC_RED)))
        return false;
      if (r.dep != ~0u && !U.bytes && (!(c & VC_MUL) || !(c & VC_IOTA)))
        return false;
      if (bits >= M.wordBits)
        continue;
      // lowBits: the optimizer's demanded bits (Opt::narrow) of r and its users
      u32 low = r.phi->lowBits;
      if (r.ext && (!low || r.ext->imm < low))
        low = (u32)r.ext->imm;
      if (add && (!low || low > bits)) {
        if (r.dep != ~0u || isDepBase(q))
          return false;
        u32 at = narrowSteps(q, bits);
        if (!at)
          return false;
        flushAt = flushAt && flushAt < at ? flushAt : at;
        continue;
      }
      if (r.op->op == Op::And && (!low || low > bits) && !fits(range(r.phi->args[1 - pb]), bits, false))
        return false;
    }
    for (u32 q = 0; flushAt && !U.bytes && q < reds.n; q++)
      if (reds[q].op->op != Op::Add)
        return false;
    for (Inst* x : seq)
      if (role[x->id] == 5 && x->op != Op::Phi && x->op != Op::Select && !isExt(x) && x->op != Op::Add && x->op != Op::Sub &&
          !isVecFloat(lane) && 8 * S < M.wordBits && !fits(range(redX(x)), 8 * S, false))
        return false;
    return true;
  }

  // a sum of nonnegative bounded terms in lanes of bits (LLVM's
  // narrowest-type VF with the accumulator split off): exact for the vector
  // steps until a lane could wrap, at least the four copies' step
  RIVR_NOINLINE u32 narrowSteps(u32 id, u32 bits) {
    if (reds[id].op->op != Op::Add)
      return 0;
    u64 per = 0;
    for (Inst* x : seq) {
      if (role[x->id] != 5 || chain[x->id] != id || x->op != Op::Add)
        continue;
      Range a = range(redX(x));
      if (!a.ok || a.lo < 0 || a.hi >= (1ll << bits))
        return 0;
      per += (u64)a.hi;
    }
    u64 at = per ? ((1ull << bits) - 1) / per : ~0u;
    return at >= 4 ? (u32)(at < ~0u ? at : ~0u - 1) : 0;
  }

  // the body from E: the blocks reached without passing H, at most MAXB, no
  // cycles, entered only from H, left only by the latch's branch back to H
  static const u32 MAXB = 16;
  RIVR_NOINLINE bool region() {
    for (u32 k = 0; k < f->blocks.n; k++)
      f->blocks[k]->id = k;
    Vec<u8> st;  // 1 on the search path, 2 done
    st.assign(f->blocks.n, 0);
    Vec<Block*> path, post;
    Vec<u32> next;
    path.push(E);
    next.push(0);
    st[E->id] = 1;
    u32 count = 1;
    while (path.n) {
      Block* b = path.back();
      if (next.back() == b->succs.n) {
        st[b->id] = 2;
        post.push(b);
        path.pop();
        next.pop();
        continue;
      }
      Block* s = b->succs[next.back()++];
      if (s == H || st[s->id] == 2)
        continue;
      if (st[s->id] == 1 || ++count > MAXB)
        return false;
      st[s->id] = 1;
      path.push(s);
      next.push(0);
    }
    ri.assign(f->blocks.n, ~0u);
    for (u32 j = post.n; j-- > 0;) {
      ri[post[j]->id] = R.n;
      R.push(post[j]);
    }
    L = R.back();
    if (L->succs.n != 1 || L->succs[0] != H || E->preds.n != 1)
      return false;
    for (Block* b : R) {
      Inst* t = b->term();
      if (!t || (t->op != Op::Br && t->op != Op::CondBr && t->op != Op::Switch))
        return false;
      eoff.push(eoff.n ? eoff.back() + R[eoff.n - 1]->succs.n : 0);
      for (Block* s : b->succs)
        if (s == H && b != L)
          return false;
      for (Block* p : b->preds)
        if (b == E ? p != H : ri[p->id] == ~0u)
          return false;
    }
    eoff.push(eoff.back() + L->succs.n);
    // the blocks every path passes, which run for all lanes
    Vec<u8> one;
    one.resize(R.n);
    every.resize(R.n);
    for (u32 j = 0; j < R.n; j++) {
      one.fill(0);
      one[j] = 1;
      every[j] = cuts(one);
      masked |= !every[j];
    }
    return true;
  }
  // whether every path from E to L passes a block of blocked (by R index):
  // in topological order, the blocks reached avoiding them
  RIVR_NOINLINE bool cuts(const Vec<u8>& blocked) {
    Vec<u8> seen;
    seen.resize(R.n);
    for (u32 j = 0; j < R.n; j++) {
      bool reach = !j;
      for (Block* p : R[j]->preds)
        reach |= j && seen[ri[p->id]];
      seen[j] = reach && !blocked[j];
    }
    return !seen[R.n - 1];
  }

  // accesses of conditional blocks run for all lanes: loads of a location
  // that every path accesses (masked loads: not yet); a location stored in
  // them needs a store on every path and no load of it, the lanes' last
  // values are stored once, at its last store (masked stores: not yet)
  RIVR_NOINLINE bool predicated() {
    slast.assign(mem.n, ~0u);
    if (!masked)
      return true;
    Vec<u8> blk;
    blk.resize(R.n);
    auto loc = [&](u32 j, u32 k) {
      if (grp[j] != ~0u || grp[k] != ~0u)
        return grp[j] == grp[k];
      return same(mem[j], mem[k]) && mem[j].disp == mem[k].disp && mem[j].sz == mem[k].sz;
    };
    for (u32 j = 0; j < mem.n; j++) {
      bool st = mem[j].op->op == Op::Store;
      if (always(mem[j].op->bb) || slast[j] != ~0u)
        continue;
      if (st && grp[j] != ~0u)
        return false;
      blk.fill(0);
      u32 last = j;
      for (u32 k = 0; k < mem.n; k++) {
        if (!loc(j, k))
          continue;
        if (st && mem[k].op->op == Op::Load)
          return false;
        blk[ri[mem[k].op->bb->id]] = 1;
        last = k;
      }
      if (!cuts(blk))
        return false;
      if (st)
        for (u32 k = 0; k < mem.n; k++)
          if (loc(j, k))
            slast[k] = last;
    }
    return true;
  }

  // one preheader (LoopSimplify) for several edges into the header from
  // outside, or for a P that runs in a loop before, so code before H runs once
  void preheader() {
    if (H->preds.n == 2 && (P->succs.n == 1 || !otherLoop(f, P, H)))
      return;
    Vec<u32> ks;
    for (u32 k = 0; k < H->preds.n; k++)
      if (H->preds[k] != L)
        ks.push(k);
    P = splitEdges(M, f, H, ks, nullptr, H->term()->loc);
  }

  RIVR_NOINLINE bool analyze(Block* h) {
    CountedLoop cl;
    if (!irMatchHeaderTest(h, cl, true))
      return false;
    H = cl.H;
    Inst* t = H->term();
    cmp = cl.cmp;
    E = t->tgt[0];
    X = cl.X;
    if (E == H || X == E || X == H || !region())
      return false;
    cl.L = L;
    if (!irFindLatchEdge(cl))
      return false;
    u32 pb = cl.lk;
    P = cl.P;
    // record invariant header ops to hoist into P if transformation proceeds
    headerHoist.clear();
    for (Inst* x : H->insts) {
      bool pure = x->op == Op::Add || x->op == Op::Sub || x->op == Op::Mul || x->op == Op::And || x->op == Op::Or ||
                  x->op == Op::Xor || x->op == Op::Shl || x->op == Op::ShrL || x->op == Op::ShrA || x->op == Op::SExt ||
                  x->op == Op::ZExt;
      bool inv = !x->dead && (constLike(x) || (pure && x != cmp));
      for (Inst* a : x->args)
        inv &= !inLoop(a) || isHoisted(a);
      if (inv)
        headerHoist.push(x);
    }
    // the counter, compared, and reductions
    Vec<Inst*> phis;
    for (Inst* x : H->insts) {
      if (x->dead || dbg(x) || x == cmp || x == t || x->op == Op::Const || isHoisted(x))
        continue;
      if (x->op != Op::Phi)
        return false;
      if (x != cl.iv)
        phis.push(x);
    }
    this->pb = pb;
    iv = cl.iv;
    n = cl.bound;
    if (!invariant(n))
      return false;
    i0 = cl.init;
    inc = cl.inc;
    // a 32-bit counter of a 64-bit target is extended after its increment;
    // the vector loop stays below n, so it never needs that when n fits 32 bits
    step = inc;
    if ((inc->op == Op::SExt || inc->op == Op::ZExt) && inc->imm == 32 && M.wordBits == 64) {
      bool s = inc->op == Op::SExt;
      Range rn = range(n, 4), ri = initRange(4);
      bool fits32 = (cmp->imm == 32 ||
                     (rn.ok && rn.lo >= (s ? INT32_MIN : 0ll) && rn.hi <= (s ? (i64)INT32_MAX : (i64)UINT32_MAX)) ||
                     (n->zeroAbove && n->zeroAbove <= (s ? 31 : 32))) &&
                    ri.ok && ri.lo >= (s ? INT32_MIN : 0ll) && ri.hi <= (s ? (i64)INT32_MAX : (i64)UINT32_MAX);
      if (fits32)
        step = inc->args[0];
    }
    i64 stride = 0;
    if (!inBody(step) || !always(step->bb) || !irMatchConstStep(step, iv, stride) || stride != 1)
      return false;
    for (Block* b : R) {
      bstart.push(seq.n);
      for (Inst* x : b->insts)
        if (!x->dead)
          seq.push(x);
    }
    bstart.push(seq.n);
    role.assign(f->nextId, 0);
    chain.resize(f->nextId);
    role[inc->id] = role[step->id] = 3;
    // detect dependent running sums b += a_next (or b += a) before tracing base reductions
    Vec<DepCand> deps;
    auto isDepPhi = [&](Inst* p) {
      for (const DepCand& d : deps)
        if (d.b == p)
          return true;
      return false;
    };
    for (Inst* b : phis) {
      if (b->ty != IT_W)
        continue;
      Inst *u = b->args[pb], *ext = nullptr, *add = u;
      if (!inBody(u) || !always(u->bb))
        continue;
      if (isExt(u)) {
        bool ok = true;
        for (Inst* y : u->users)
          ok &= dbg(y) || y == b;
        if (!ok)
          continue;
        ext = u;
        add = u->args[0];
        if (!inBody(add) || !always(add->bb))
          continue;
      }
      if (add->op != Op::Add || add->ty != IT_W)
        continue;
      bool bOk = true, addOk = true;
      for (Inst* y : b->users)
        if (!dbg(y) && inLoop(y) && y != add)
          bOk = false;
      for (Inst* y : add->users)
        if (!dbg(y) && y != (ext ? ext : b))
          addOk = false;
      if (!bOk || !addOk)
        continue;
      Inst* src = add->args[0] == b ? add->args[1] : add->args[1] == b ? add->args[0]
                                                                       : nullptr;
      if (!src || src == b)
        continue;
      for (Inst* a : phis) {
        if (a == b || a->ty != IT_W)
          continue;
        Inst* au = a->args[pb];
        if (src == a) {
          deps.push(DepCand{b, a, add, ext, src, true});
          break;
        }
        if (src == au || (isExt(au) && src == au->args[0])) {
          deps.push(DepCand{b, a, add, ext, src, false});
          break;
        }
      }
    }
    for (const DepCand& d : deps)
      if (isDepPhi(d.a))
        return false;
    for (Inst* r : phis)
      if (!isDepPhi(r) && !reduction(r, deps))
        return false;
    for (const DepCand& d : deps) {
      u32 aid = ~0u;
      for (u32 q = 0; q < reds.n; q++)
        if (reds[q].phi == d.a)
          aid = q;
      if (aid == ~0u || isFloat(reds[aid]) || reds[aid].op->op != Op::Add)
        return false;
      // base truncation narrower than b's demanded width breaks the modular identity
      if (reds[aid].ext) {
        u32 bLow = d.ext ? (u32)d.ext->imm : d.b->lowBits;
        if (!bLow || bLow > (u32)reds[aid].ext->imm)
          return false;
      }
      u32 bid = reds.n;
      Red red{d.b, d.add, d.ext, d.b->args[pb], nullptr};
      red.dep = aid;
      red.pre = d.pre;
      role[d.b->id] = 4;
      role[d.add->id] = 5;
      chain[d.add->id] = bid;
      if (d.ext) {
        role[d.ext->id] = 5;
        chain[d.ext->id] = bid;
      }
      reds.push(red);
    }
    // memory accesses first, they fix the lane type and the address nodes
    for (Inst* x : seq) {
      if (isCall(x->op) || x->op == Op::Syscall || x->op == Op::Asm || isMemOp(x->op))
        return false;
      if ((x->op == Op::Load || x->op == Op::Store) && (x->vol || !access(x)))
        return false;
    }
    if (!mem.n)
      return false;
    for (Inst* x : seq)
      if (!(dbg(x) || constLike(x) || role[x->id] || x->op == Op::Load || x->op == Op::Store || x->op == Op::Br ||
            x->op == Op::CondBr || x->op == Op::Switch))
        role[x->id] = 1;
    // operands and users stay within their roles, nothing escapes the loop
    auto laneUse = [&](Inst* u, Inst* x) {
      return role[u->id] == 1 || role[u->id] == 5 || (u->op == Op::Store && u->args[1] == x && u->args[0] != x) ||
             ((u->op == Op::CondBr && u->bb != H) || (u->op == Op::Switch && u->args[0] == x));
    };
    for (u32 j = 0; j < H->insts.n + seq.n; j++) {
      Inst* x = j < H->insts.n ? H->insts[j] : seq[j - H->insts.n];
      if (x->dead || dbg(x) || isHoisted(x))
        continue;
      if (role[x->id] >= 4)
        continue;  // reductions, checked already
      for (Inst* u : x->users) {
        if (dbg(u))
          continue;
        if (!inLoop(u) && !constLike(x)) {
          if (x == iv) {
            ivOut = true;
            continue;
          }
          return false;
        }
        if (x == iv) {
          if (u == cmp || role[u->id] == 3 || role[u->id] == 2)
            continue;
          if (!laneUse(u, x))
            return false;
          ivLane = true;
          continue;
        }
        if (role[x->id] == 3) {
          if (u == iv || u == inc || role[u->id] == 2)
            continue;
          if (x != step || !laneUse(u, x))
            return false;
          stepLane = ivLane = true;
          continue;
        }
        if (role[x->id] == 2) {
          bool addr = (u->op == Op::Load || u->op == Op::Store) && u->args[0] == x && (u->op == Op::Load || u->args[1] != x);
          if (!addr && role[u->id] != 2)
            return false;
        }
      }
      // lane values feed lane operations, stored values and branches only
      if (role[x->id] == 1 || x->op == Op::Load)
        for (Inst* u : x->users)
          if (!dbg(u) && !laneUse(u, x))
            return false;
      if (role[x->id] == 1) {
        bool count = x->op == Op::Shl || x->op == Op::ShrL || x->op == Op::ShrA || x->op == Op::RotL || x->op == Op::RotR;
        for (u32 k = 0; k < (count ? 1u : x->args.n); k++)
          if (!operand(x->args[k]))
            return false;
      }
      bool br = (x->op == Op::CondBr && x->bb != H) || x->op == Op::Switch;
      if ((x->op == Op::Store || br) && !operand(x->args[x->op == Op::Store]))
        return false;
    }
    for (Inst* x : seq)
      if (role[x->id] == 5 && reds[chain[x->id]].dep == ~0u && x->op != Op::Phi && !isExt(x) &&
          !operand(x->op == Op::Select ? x->args[0] : redX(x)))
        return false;
    ranges.resize(f->nextId);
    ranged.assign(f->nextId, 0);
    // in body order: each value's operands are known already, only values
    // outside the loop are depth limited
    for (Inst* x : seq)
      range(x);
    return interleave() && predicated() && chooseLane();
  }

  // the cost model, as LLVM LoopVectorize's (VectorCost(VF) / VF against
  // the scalar cost; the runtime checks against a known small trip count):
  // operations cost one, widening accesses one per halving of the lanes,
  // compares and selects their mask operations; setup: the guards of both
  // fixed width loops, six per overlap check, the splats
  RIVR_NOINLINE u32 vcost(Inst* x) {
    if (dotDead.n && dotDead[x->id]) {
      for (const Group& g : groups)
        if (g.dotb && g.dotRoot == x)
          return g.st == 4 ? 6 : 2;
      return 0;
    }
    u32 c = 1;
    if (role[x->id] == 5 && reds[chain[x->id]].dep != ~0u)
      return isExt(x) ? 0 : U.bytes ? 1
                                    : 3;
    u32 g = x->op == Op::Load || x->op == Op::Store ? grp[memIdx(x)] : ~0u;
    if (g != ~0u && groups[g].perm)
      return permCost(groups[g], x);
    if (g != ~0u && packedNarrow(groups[g]))
      return narrowCost(groups[g], x);
    if (x->op == Op::Load || x->op == Op::Store) {
      c += find(x)->rev;
      u32 sz = x->size;
      for (u32 w = sz; w && w < S && (!isVecFloat(lane) || mixed); w *= 2)
        c += U.widenCost;
    } else if (x->op == Op::FToI && M.wordBits > 8 * S) {
      c += U.cmpCost + 1;
    } else if (anyCmp(x->op)) {
      c = U.cmpCost;
    } else if (x->op == Op::Select || (x->op == Op::Phi && x->bb != H)) {
      c = 2;
    } else if (isExt(x) && !extIsLane(x)) {
      c = 2;
    }
    return c;
  }
  // a packed-narrow group's member: w / S source vectors at the first load,
  // field extraction in each, and w / S - 1 narrowing packs
  RIVR_NOINLINE u32 narrowCost(const Group& g, Inst* x) {
    u32 w = g.st * g.sz, ratio = w / S, pos = (u32)((find(x)->disp - g.start) / g.sz);
    u32 fw = 8 * g.sz, wbits = 8 * w, sh = fw * (M.bigEndian ? g.st - 1 - pos : pos);
    u32 ext = g.sz == S ? (u32)(sh != 0) : x->sign ? (u32)(wbits - sh - fw != 0) + 1
                                                   : (u32)(sh != 0) + (sh + fw < wbits);
    return (x == g.first ? ratio : 0) + ratio * ext + (ratio - 1);
  }
  // a permuted group's member: its permutes (and the shift back of a field
  // at the lanes' top), the sources' or pieces' blocks of each vector at the
  // first load or the last store (a piece of the window's tail by pieces of
  // 8, 4, 2 and 1 bytes)
  RIVR_NOINLINE u32 permCost(const Group& g, Inst* x) {
    u32 blocks = U.bytes / U.perm, n = 0;
    if (x->op == Op::Load) {
      u32 pos = (u32)((find(x)->disp - g.start) / g.sz);
      return permOps(g, pos, top(g, x)) + top(g, x) + (x == g.first ? pieces(g) * blocks : 0);
    }
    if (x != g.last)
      return 0;
    for (u32 q = 0; q < pieces(g); q++) {
      u32 w = window(g) - srcOff(g, q);
      n += g.st + blocks * (w < U.perm ? __builtin_popcount(w) : 1);
    }
    return n;
  }
  RIVR_NOINLINE bool profitable() {
    u64 sc = 2, vc = 2, L = (vbytes() ? vbytes() : 16) / S, K = rolled;
    for (Inst* x : seq) {
      if (dbg(x) || x->op == Op::Const || x->op == Op::Br || (x->op == Op::Phi && x->bb == H) || x == inc || x == cmp ||
          x->op == Op::CondBr)
        continue;
      sc++;
      vc += role[x->id] == 2 || role[x->id] == 3 ? 1 : vcost(x);
    }
    // scalable: the VLen of each step, a reduction per vector of reductions
    // not in lanes (VRed, the move to a word, the add)
    if (!U.bytes)
      vc += 1 + (flushAt ? 0 : 3 * (u64)reds.n);
    // the largest trip count a range bounds: the checks before the loop count
    Range a = initRange(16), b = range(n);
    i64 t;
    if (a.ok && b.ok && !__builtin_sub_overflow(b.hi, a.lo, &t) && t < (i64)(64 * L)) {
      if (t < 0)
        return false;
      u64 setup = 4 + 6 * (u64)nchecks + nsplats, steps = (u64)t / L;
      return setup + steps * vc + ((u64)t - steps * L) * sc < (u64)t * sc;
    }
    // a re-rolled loop against the original's step of K copies
    return vc * K < L * (sc * K - 2 * (K - 1));
  }

  // --- transformation ---

  RIVR_NOINLINE Block* block() {
    Block* b = f->newBlock();
    f->cfgEpoch++;
    return b;
  }
  // an invariant value in block b: constants, slots and globals of the loop are copied
  RIVR_NOINLINE Inst* use(Inst* x, Block* b) {
    if (!inLoop(x))
      return x;
    if (b == G && inG[x->id])
      return inG[x->id];
    Inst* y = make(b, x->op, x->ty);
    y->imm = x->imm;
    if (b == G)
      inG[x->id] = y;
    return y;
  }
  RIVR_NOINLINE Inst* splat(Inst* x) {
    u8 vt = vty(x);
    auto widen = [&](Block* b) {
      if (f16Max && x->ty == IT_F16 && x->op == Op::Const)
        return k(b, (i16)x->imm);
      if (x->ty == IT_F16 && vt == IT_VF32) {
        if (x->op == Op::Const) {
          Inst* v = make(b, Op::Const, IT_F32);
          v->imm = encodeFloat(IT_F32, decodeFloat(IT_F16, x->imm));
          return v;
        }
        return make(b, Op::FConv, IT_F32, use(x, b));
      }
      return use(x, b);
    };
    if (x->id < remat.n && remat[x->id])
      return make(curB, Op::VSplat, vt, widen(curB));
    if (!splats[x->id])
      splats[x->id] = make(G, Op::VSplat, vt, widen(G));
    return splats[x->id];
  }
  // a compare's value is 0 or 1: the negated mask; the counter of a scalable
  // unit is VIota of the body's index; both made where first used
  RIVR_NOINLINE Inst* vec(Inst* x) override {
    if (!laneValue(x))
      return splat(x);
    if (isCmp(x->op) && !vmap[x->id])
      vmap[x->id] = mkV(curB, Op::Neg, masks[x->id]);
    if (x == iv && !vmap[x->id])
      vmap[x->id] = mkV(curB, Op::VIota, curIdx, curVl);
    return vmap[x->id];
  }
  Inst* splatK(Inst*& s, i64 v) { return splatKAt(G, s, v); }
  // m's array in block b: its base, with an index term base + (ix << log2
  // sz) computed once in G
  RIVR_NOINLINE Inst* arr(Block* b, const Mem& m) {
    if (!m.ix)
      return use(m.base, b);
    for (const Mem& d : derived)
      if (sameBase(d, m) && d.sz == m.sz)
        return d.op;
    Inst* a = mkW(G, Op::Add, use(m.base, G), scaled(G, use(m.ix, G), m.sz));
    derived.push(Mem{a, m.base, 0, m.sz, m.ix});
    return a;
  }
  // the address of m's element idx + off; in a body once per array
  RIVR_NOINLINE Inst* addr(Block* b, const Mem& m, Inst* idx, i64 off = 0) {
    if (m.st > 1 && idx)
      return saddr(b, m.base, m.st * m.sz, m.disp, idx, off);
    i64 disp = (i64)((u64)m.disp + (u64)(m.rev ? -off : off) * m.sz);
    if (!idx) {
      Inst* a = arr(b, m);
      return disp ? mkW(b, Op::Add, a, k(b, disp)) : a;
    }
    if (b != bodyB || idx != bodyIdx) {
      bodyB = b;
      bodyIdx = idx;
      for (Inst*& s : bodyScaled)
        s = nullptr;
      bodyAddr.clear();
    }
    for (const Mem& c : bodyAddr)
      if (same(c, m) && c.disp == disp && c.sz == m.sz)
        return c.op;
    Inst*& sc = bodyScaled[lg(m.sz)];
    if (!sc)
      sc = scaled(b, idx, m.sz);
    Inst* a = mkW(b, m.rev ? Op::Sub : Op::Add, arr(b, m), sc);
    if (disp)
      a = mkW(b, Op::Add, a, k(b, disp));
    bodyAddr.push(Mem{a, m.base, disp, m.sz, m.ix, 1, m.rev});
    return a;
  }
  // The last iteration of a descending vector touches its lowest address.
  RIVR_NOINLINE Inst* vectorAddr(Block* b, const Mem& m, Inst* idx, i64 off) {
    return addr(b, m, idx, m.rev ? off + vbytes() / S - 1 : off);
  }
  const Mem* find(Inst* x) {
    for (const Mem& m : mem)
      if (m.op == x)
        return &m;
    fatal("internal: vectorizer access missing");
  }
  // base + (idx + off) * bytes + disp, elements of bytes bytes apart
  RIVR_NOINLINE Inst* saddr(Block* b, Inst* base, u32 bytes, i64 disp, Inst* idx, i64 off) {
    Inst* a = mkW(b, Op::Add, use(base, b), make(b, Op::Mul, IT_W, idx, k(b, bytes)));
    disp += off * (i64)bytes;
    return disp ? mkW(b, Op::Add, a, k(b, disp)) : a;
  }
  // the bytes of cnt elements of m
  Inst* extent(Block* b, Inst* cnt, const Mem& m) { return m.st > 1 ? mkW(b, Op::Mul, cnt, k(b, m.st * m.sz)) : scaled(b, cnt, m.sz); }
  u32 memIdx(Inst* x) { return (u32)(find(x) - &mem[0]); }
  // where the vector body accesses mem[j]: a group's loads at its first
  // member, its stores at its last; merged stores at their last
  RIVR_NOINLINE u32 vpos(u32 j) {
    if (grp[j] == ~0u)
      return slast[j] != ~0u ? slast[j] : j;
    const Group& g = groups[grp[j]];
    return memIdx(g.store ? g.last : g.first);
  }
  static i64 floorDiv(i64 a, i64 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
  // store s and access o of one array, both B bytes per iteration: o of
  // iteration i + d overlaps s of iteration i for d * B in (ds - do - szo,
  // ds - do + szs); vectors keep that order for d < 0 only with o first,
  // the body's order for d = 0, no order for d > 0 or of two stores
  RIVR_NOINLINE bool sameArray(u32 s, u32 o) {
    const Mem &q = mem[s], &p = mem[o];
    i64 B = (i64)(q.st * q.sz);
    if (B != (i64)(p.st * p.sz) || ((q.rev || p.rev) && q.st != p.st))
      return false;
    // Same-base rows cannot overlap if even the nearest displacement in
    // the target address space spans the entire range of iterations.
    if (q.st == 1 && p.st == 1 && (q.disp != p.disp || q.rev != p.rev)) {
      Range r = range(iv);
      auto low = [&](const Mem& m) { return (u64)m.disp + (m.rev ? -(u64)r.hi : (u64)r.lo) * m.sz; };
      i64 d = canonW((i64)(low(q) - low(p)), M.wordBits);
      u64 gap = d < 0 ? -(u64)d : (u64)d;
      if (r.ok && (u64)r.hi - (u64)r.lo < gap / q.sz)
        return true;
      if (q.rev || p.rev)
        return false;
    }
    i64 lo = floorDiv(q.disp - p.disp - (i64)p.sz, B) + 1, hi = -floorDiv(p.disp - q.disp - (i64)q.sz, B) - 1;
    if (lo > hi)
      return true;
    bool before = vpos(o) < vpos(s);
    if (p.op->op == Op::Store)
      return lo == 0 && hi == 0 && !before;
    return hi <= 0 && (lo == 0 || before) && (hi < 0 || before == (o < s));
  }

  // store and access pairs: false if a dependence makes vectorizing wrong;
  // with emit, the runtime checks of overlaps and alignment
  RIVR_NOINLINE bool checks(bool emit, Vec<Inst*>& unsafe) {
    if (emit)
      noAliasPair = true;
    Inst* spans[ELEM_SIZES] = {};
    for (u32 s = 0; s < mem.n; s++) {
      if (mem[s].op->op != Op::Store)
        continue;
      u32 lo = s;
      for (u32 k = 0; k < s && slast[s] != ~0u && lo == s; k++)
        if (slast[k] == slast[s])
          lo = k;
      // the order of access a and store s in the vector body: 1 a after s, 2
      // a between the stores of a merged s (the scalar order of the path)
      auto cls = [&](u32 a) -> u32 { return slast[s] != ~0u && a > lo && a < slast[s] ? 2 : vpos(a) > vpos(s); };
      for (u32 o = 0; o < mem.n; o++) {
        const Mem &q = mem[s], &p = mem[o];
        bool st = p.op->op == Op::Store, seen = false;
        if (o == s || (st && o < s))
          continue;
        // a store reaching another iteration's access of the same array
        if (sameBase(q, p)) {
          if (!sameArray(s, o))
            return false;
          continue;
        }
        // one check per pair of distinct arrays, a group's members as one;
        // same-base unit-stride stencil accesses coalesce into [pLo, pHi]
        auto once = [&](u32 a, u32 b) {
          if (grp[a] != ~0u || grp[b] != ~0u)
            return grp[a] == grp[b];
          return same(mem[a], mem[b]) && mem[a].disp == mem[b].disp && mem[a].sz == mem[b].sz;
        };
        auto sameStencil = [&](u32 a, u32 b) {
          return grp[a] == ~0u && grp[b] == ~0u && mem[a].st == 1 && mem[b].st == 1 &&
                 same(mem[a], mem[b]) && mem[a].sz == mem[b].sz;
        };
        for (u32 e = 0; e < o && !seen; e++)
          seen = e != s && (mem[e].op->op == Op::Store) == st && cls(e) == cls(o) &&
                 (once(e, o) || ((!st || e > s) && sameStencil(e, o)));
        for (u32 e = 0; e < s && !seen; e++)
          seen = mem[e].op->op == Op::Store && once(e, s);
        if (seen)
          continue;
        if (!mayAliasBase(M, q.base, p.base, !st))
          continue;
        if (!emit) {
          nchecks++;
          continue;
        }
        Inst* cnt = mkW(G, Op::Sub, use(n, G), use(i0, G));
        i64 pLo = p.disp, pHi = p.disp;
        if (grp[o] == ~0u && p.st == 1) {
          for (u32 e = o + 1; e < mem.n; e++)
            if (e != s && (mem[e].op->op == Op::Store) == st && cls(e) == cls(o) && sameStencil(e, o)) {
              if (mem[e].disp < pLo)
                pLo = mem[e].disp;
              if (mem[e].disp > pHi)
                pHi = mem[e].disp;
            }
        }
        i64 pExtra = pHi - pLo;
        if (q.rev || p.rev || q.sz != p.sz || q.st > 1 || p.st > 1 || cls(o) == 2 || (pExtra && (st || cls(o)))) {
          // elements of other sizes or strides (groups from their start), an
          // order of the path: the bytes from i0 on do not overlap, qa < pa +
          // ep and pa < qa + eq, as qa - pa + eq - 1 <u eq + ep - 1
          if (st || cls(o))
            noAliasPair = false;
          Mem gq = q, gp = p;
          if (grp[s] != ~0u)
            gq.disp = groups[grp[s]].start;
          if (grp[o] != ~0u)
            gp.disp = groups[grp[o]].start;
          else
            gp.disp = pLo;
          auto low = [&](const Mem& m) { return m.rev ? addr(G, m, use(n, G), -1) : addr(G, m, use(i0, G)); };
          Inst *qa = low(gq), *pa = low(gp);
          Inst *eq = extent(G, cnt, q), *ep = extent(G, cnt, p);
          if (pExtra)
            ep = mkW(G, Op::Add, ep, k(G, pExtra));
          Inst* d = mkW(G, Op::Add, make(G, Op::Sub, IT_W, qa, pa), make(G, Op::Sub, IT_W, eq, k(G, 1)));
          unsafe.push(mkW(G, Op::LtU, d, make(G, Op::Sub, IT_W, make(G, Op::Add, IT_W, eq, ep), k(G, 1))));
          continue;
        }
        // unsafe if 0 < q - p < span, both ways for two stores and for an
        // access after the store (it would read what a later element stored)
        if (st || cls(o))
          noAliasPair = false;
        Inst*& span = spans[lg(q.sz)];
        if (!span)
          span = mkW(G, Op::Sub, scaled(G, cnt, q.sz), k(G, 1));
        Mem gp = p;
        gp.disp = pLo;
        Inst* sp = pExtra ? mkW(G, Op::Add, span, k(G, pExtra)) : span;
        Inst *qa = addr(G, q, nullptr), *pa = addr(G, gp, nullptr);
        // The forward guard allows in-place and backward overlap. Repeating
        // lanes also needs the start of the load range outside the store range.
        if (repeatTail) {
          Block* b = cleanup ? cleanup : G;
          Inst* apart = mkW(b, Op::LtU, span, mkW(b, Op::Sub, pa, qa));
          repeatTail = mkW(b, Op::And, repeatTail, apart);
        }
        for (u32 dir = 0; dir < (st || cls(o) ? 2u : 1u); dir++) {
          Inst* d = dir ? mkW(G, Op::Sub, pa, qa) : mkW(G, Op::Sub, qa, pa);
          unsafe.push(mkW(G, Op::LtU, make(G, Op::Sub, IT_W, d, k(G, 1)), sp));
        }
      }
    }
    // the first vector of every array aligned; full vectors keep it so. With equal steps,
    // arrays congruent modulo align (Larsen, Witchel and Amarasinghe, PACT 2002) peel to it;
    // two checked accesses of one array apart by no multiple of it never pass
    auto checked = [&](u32 j) { return (grp[j] == ~0u || mem[j].disp == groups[grp[j]].start) && !(ralFree && realignable(j)); };
    for (u32 j = 0; U.align && !U.alignOpt && j < mem.n; j++)
      for (u32 k = 0; k < j; k++)
        if (checked(j) && checked(k) && same(mem[j], mem[k]) && mem[j].st == mem[k].st && (mem[j].disp - mem[k].disp) % (i64)U.align)
          return false;
    if (reverse && U.alignOpt)
      unal = true;
    if (!emit || !U.align || reverse)
      return true;
    Vec<u32> al;
    bool even = true;
    for (u32 j = 0; j < mem.n; j++)
      if (grp[j] == ~0u || mem[j].disp == groups[grp[j]].start) {
        al.push(j);
        even &= mem[j].st * mem[j].sz == mem[al[0]].st * mem[al[0]].sz;
      }
    // alignOpt (CPU model): peeled only where an access gains, else unaligned
    unal = false;
    bool gain = !U.alignOpt;
    for (u32 j : al)
      gain |= aligned(mem[j]) != 0;
    peel = al.n && even && gain && U.bytes ? al[0] : ~0u;
    // realignment: a store peeled where there is one, the loads' checks last
    for (u32 j : al)
      if (U.realign && peel != ~0u && mem[j].op->op == Op::Store && mem[peel].op->op != Op::Store)
        peel = j;
    nov = unsafe.n;
    unal = peel == ~0u && U.alignOpt;
    if (unal)
      return true;
    for (u32 pass = 0; pass < 2; pass++) {
      nld = unsafe.n;
      for (u32 j : al) {
        if (realignable(j) != (pass == 1))
          continue;
        Inst* a = addr(G, mem[j], use(i0, G));
        if (peel != ~0u && j == peel)
          continue;
        if (peel != ~0u)
          a = mkW(G, Op::Sub, a, addr(G, mem[peel], use(i0, G)));
        unsafe.push(mkW(G, Op::Ne, make(G, Op::And, IT_W, a, k(G, U.align - 1)), k(G, 0)));
      }
    }
    return true;
  }

  // fixed width: lane values a * iv + b (a constant, b invariant), of the
  // counter by sums, differences, negations, constant products, left shifts
  // and extensions that are the lanes; those with other users become vector
  // induction variables stepped by a * lanes (strength reduction, Allen,
  // Cocke and Kennedy, "Reduction of operator strength", 1981)
  RIVR_NOINLINE void affine() {
    aff.assign(f->nextId, 0);
    coef.resize(f->nextId);
    inds.clear();
    if (!U.bytes || !ivLane)
      return;
    aff[iv->id] = 1;
    coef[iv->id] = 1;
    // the coefficient of operand k, 0 for an invariant one
    auto term = [&](Inst* x, u32 k, u64& c) {
      Inst* y = x->args[k];
      c = laneValue(y) && aff[y->id] ? (u64)coef[y->id] : 0;
      return !laneValue(y) || aff[y->id];
    };
    for (Inst* x : seq) {
      if (x->dead || !laneValue(x) || x->op == Op::Load || anyCmp(x->op))
        continue;
      u64 a = 0, b = 0;
      bool ok = term(x, 0, a);
      switch (x->op) {
      case Op::Add:
        ok &= term(x, 1, b);
        a += b;
        break;
      case Op::Sub:
        ok &= term(x, 1, b);
        a -= b;
        break;
      case Op::Neg:
      case Op::Not: a = 0 - a; break;
      case Op::Mul:
      case Op::Shl: {
        Inst* inner;
        i64 fac;
        ok = constScale(x, inner, fac, 64, true) && term(x, inner == x->args[0] ? 0 : 1, a);
        if (ok)
          a *= (u64)fac;
        break;
      }
      case Op::SExt:
      case Op::ZExt: ok &= extIsLane(x); break;
      default: ok = false;
      }
      if (!ok || !a)
        continue;
      aff[x->id] = 1;
      coef[x->id] = (i64)a;
    }
    // the affine values that other lane values, stores or reductions use
    for (Inst* x : seq)
      for (Inst* y : x->args)
        if (!x->dead && !dbg(x) && laneValue(y) && aff[y->id] && !(laneValue(x) && aff[x->id]) && aff[y->id] == 1 &&
            (role[x->id] == 1 || role[x->id] == 5 || x->op == Op::Store || x->op == Op::CondBr || x->op == Op::Switch)) {
          aff[y->id] = 2;
          inds.push(Ind{y, nullptr, nullptr});
        }
  }

  RIVR_NOINLINE bool feasible() {
    Vec<Inst*> none;
    nchecks = 0;
    if (!checks(false, none))
      return false;
    permTail();
    // vector registers: the peak of lane values live in the body, the splats
    // live throughout, two for temporaries of the selected instructions;
    // groups load their fields at the first member (packed structures live
    // to the last), store them at the last
    u32 nb = seq.n;
    Vec<u32> last, at, born, dies, liveAt;
    last.assign(f->nextId, ~0u);
    at.resize(f->nextId);
    for (u32 j = 0; j < nb; j++)
      at[seq[j]->id] = j;
    born.resize(nb + 1);
    dies.resize(nb + 2);
    liveAt.resize(nb);
    auto span = [&](u32 a, u32 b, u32 n = 1) {
      born[a] += n;
      dies[b <= a ? a + 1 : b] += n;
    };
    Vec<u32> inv;  // uses of invariant operands
    Vec<Inst*> invs;
    inv.resize(f->nextId);
    u32 splatsNeeded = 0, peak = 0, live = 0;
    bool zero = false;  // conditions of values: their compare with 0
    affine();
    // chain nodes of reductions are lane values (what their paths add)
    auto lv = [&](Inst* y) { return laneValue(y) || (inLoop(y) && role[y->id] == 5); };
    for (u32 j = 0; j < nb; j++) {
      Inst* x = seq[j];
      bool br = x->op == Op::CondBr || x->op == Op::Switch;
      if (!(role[x->id] == 1 || role[x->id] == 5 || x->op == Op::Store || br) || aff[x->id] ||
          (role[x->id] == 5 && reds[chain[x->id]].dep != ~0u))
        continue;
      if ((x->op == Op::ZExt && !extIsLane(x)) || (x->op == Op::UAddSat && x->imm < 8 * S))
        splatsNeeded++;
      if (x->op == Op::Abs && !(caps() & (VC_ABS | VC_SMIN | VC_SHRA)))
        zero = true;
      Inst* c = x->op == Op::CondBr || x->op == Op::Select ? x->args[0] : nullptr;
      if (c && !(anyCmp(c->op) && laneValue(c)))
        zero = true;
      bool count = x->op == Op::Shl || x->op == Op::ShrL || x->op == Op::ShrA || x->op == Op::RotL || x->op == Op::RotR ||
                   x->op == Op::SExt || x->op == Op::ZExt || x->op == Op::CondBr;
      u32 first = x->op == Op::Store ? 1 : 0, end = count ? 1 : x->args.n, p = j;
      if (x->op == Op::Store && grp[memIdx(x)] != ~0u)
        p = at[groups[grp[memIdx(x)]].last->id];
      for (u32 a = first; a < end; a++) {
        Inst* y = x->args[a];
        if ((mulShift(x) >= 0 && y->op == Op::Const) || role[y->id] == 4)
          continue;
        if (lv(y))
          last[y->id] = last[y->id] == ~0u || p > last[y->id] ? p : last[y->id];
        else if (!inv[y->id]++) {
          invs.push(y);
          splatsNeeded++;
        }
      }
    }
    splatsNeeded += zero;
    // fixed width: the induction variables and their steps throughout;
    // scalable: the counter's lanes and the step's 1
    u32 steps = 0;
    if (U.bytes) {
      live = inds.n;
      for (u32 j = 0; j < inds.n; j++) {
        bool seen = false;
        for (u32 e = 0; e < j; e++)
          seen |= coef[inds[e].x->id] == coef[inds[j].x->id];
        steps += !seen;
      }
      splatsNeeded += steps;
    } else if (ivLane) {
      live = 1;
      if (stepLane && !inv[step->args[1]->id]) {
        inv[step->args[1]->id] = 1;
        splatsNeeded++;
      }
    }
    for (const Red& r : reds)
      last[r.root->id] = at[r.root->id];
    auto later = [](u32 a, u32 b) { return a == ~0u || (b != ~0u && b > a) ? b : a; };
    // chain extensions and first operations r op x are the vector of their
    // operand (x): it lives as long as they do
    Vec<u8> alias;
    alias.resize(f->nextId);
    for (u32 j = nb; j-- > 0;) {
      Inst* x = seq[j];
      if (role[x->id] != 5 || reds[chain[x->id]].dep != ~0u || x->op == Op::Phi || x->op == Op::Select)
        continue;
      Inst* a = isExt(x) ? x->args[0] : role[x->args[0]->id] == 4 || role[x->args[1]->id] == 4 ? redX(x)
                                                                                               : nullptr;
      if (!a || !lv(a))
        continue;
      last[a->id] = later(last[a->id], last[x->id]);
      alias[x->id] = 1;
    }
    // dot products: their terms and sums are no vectors, sums of lanes take
    // a splat of 1
    bool ones = false;
    for (u32 j = 0; j < nb; j++) {
      Inst* x = seq[j];
      if (dotOnly() && role[x->id] == 5 && redX(x)->op != Op::FMul)
        ones = true;
      if (!lv(x) || role[x->id] == 2 || aff[x->id] || alias[x->id] || (role[x->id] == 5 && reds[chain[x->id]].dep != ~0u) ||
          (dotOnly() && (x->op == Op::FMul || role[x->id] == 5)))
        continue;
      u32 g = x->op == Op::Load ? grp[memIdx(x)] : ~0u;
      span(g != ~0u && groups[g].seg ? at[groups[g].first->id] : j, last[x->id] == ~0u ? nb : last[x->id]);
    }
    // permuted groups: the sources of loads to the last member, the controls throughout
    for (const Group& g : groups)
      if (g.dotb) {
        splatsNeeded += g.dotBias ? 2 : 1;
      } else if (g.perm && !g.store) {
        span(at[g.first->id], at[g.last->id], pieces(g));
      } else if (!g.seg && !g.perm) {
        if (g.sz < S || g.store)
          splatsNeeded++;
        if (!g.store)
          span(at[g.first->id], at[g.last->id], packedNarrow(g) ? g.st * g.sz / S : 1);
      }
    // in registers unless the unit reads them from memory
    u32 nctl = permCtls();
    splatsNeeded += U.permMem ? 0 : nctl;
    // masks from their making to their last user: the mask of p's edge to s
    // the OR of a masked s and the selects of s's phis (but by the last edge)
    auto user = [&](Block* p, Block* s) {
      if (s == H)
        return ~0u;
      u32 r = ri[s->id], u = every[r] ? ~0u : bstart[r];
      bool sel = false;
      for (u32 k = 0; k + 1 < s->preds.n; k++)
        sel |= s->preds[k] == p;
      for (u32 j = bstart[r]; sel && j < bstart[r + 1] && seq[j]->op == Op::Phi; j++)
        u = j;
      return u;
    };
    for (u32 r = 0; r < R.n; r++) {
      Inst* t = R[r]->term();
      u32 end = bstart[r + 1] - 1;
      // a block's: by its branch, merged stores and its unconditional edge
      if (!every[r]) {
        u32 me = t->op != Op::Br ? end : user(R[r], t->tgt[0]);
        for (u32 j = 0; j < mem.n; j++)
          if (slast[j] != ~0u && mem[j].op->bb == R[r])
            me = later(me, at[mem[j].op->id]);
        if (me != ~0u)
          span(bstart[r], me);
      }
      for (u32 k = 0; k < R[r]->succs.n && t->op != Op::Br; k++)
        if (user(R[r], R[r]->succs[k]) != ~0u)
          span(end, user(R[r], R[r]->succs[k]));
    }
    for (u32 j = 0; j < mem.n; j++) {
      bool head = slast[j] != ~0u;
      for (u32 k = 0; k < j && head; k++)
        head = slast[k] != slast[j];
      if (head)
        span(at[mem[j].op->id], at[mem[slast[j]].op->id]);
    }
    for (u32 j = 0; j < nb; j++) {
      u32 before = live;
      live -= dies[j];
      live += born[j];
      liveAt[j] = live > before ? live : before;
      if (live > peak)
        peak = live;
    }
    // flushed sums: their zero lanes
    nsplats = splatsNeeded;
    // two for temporaries, an accumulator per reduction; units of dot
    // products only take the operands that die at VDot, accumulators are scalars
    u32 need = dotOnly() ? peak + splatsNeeded + ones : peak + splatsNeeded + 2 + reds.n + (flushAt ? 1 : 0);
    // realignment: per stream its control, unpacked ones their whole vector,
    // as many as fit their carried vector (Stream)
    u32 ns = 0, nreg = 0;
    for (u32 j = 0; j < mem.n; j++) {
      bool first = realignable(j);
      for (u32 e = 0; e < j && first; e++)
        first = !realignable(e) || !sameAt(streamOf(e), streamOf(j));
      ns += first;
      nreg += first ? (parts(j) > 1 ? 2 : 1) : 0;
    }
    ralOk = ns && need + nreg <= U.regs;
    if (ralOk) {
      ncarry = U.regs - need - nreg < ns ? U.regs - need - nreg : ns;
      need += nreg + ncarry;
    } else if (ns) {
      // the loads then need congruence
      ralFree = false;
      if (!checks(false, none))
        return false;
    }
    // interleaving c of the four copies: c - 1 more accumulators per
    // reduction and splats per step; of the inductions c copies live below
    // four, at four the first one through the body (the next step's base)
    for (inter = U.bytes && !hasDep() ? 4 : 1; inter > 1; inter /= 2)
      if (need + (inter - 1) * reds.n + steps * (inter - 1 + (inter < 4 ? inter - 1 : 1)) <= U.regs)
        break;
    if (need <= U.regs) {
      regNeed = need;
      return true;
    }
    // vector values do not spill: splats of the invariants used least are
    // made again at each use (rematerialized), a register only there
    if (!U.splatLocal || !invs.n)
      return false;
    msort(invs, [&](Inst* a, Inst* b) { return inv[a->id] < inv[b->id]; });
    remat.resize(f->nextId);
    u32 base = need - peak;
    for (Inst* y : invs) {
      u32 newPeak = peak;
      for (u32 j = 0; j < nb; j++) {
        Inst* x = seq[j];
        bool br = x->op == Op::CondBr || x->op == Op::Switch;
        if (!(role[x->id] == 1 || role[x->id] == 5 || x->op == Op::Store || br) || aff[x->id] ||
            (role[x->id] == 5 && reds[chain[x->id]].dep != ~0u))
          continue;
        bool count = x->op == Op::Shl || x->op == Op::ShrL || x->op == Op::ShrA || x->op == Op::RotL ||
                     x->op == Op::RotR || x->op == Op::SExt || x->op == Op::ZExt || x->op == Op::CondBr;
        u32 first = x->op == Op::Store ? 1 : 0, end = count ? 1 : x->args.n;
        bool used = false;
        for (u32 a = first; a < end; a++)
          if (x->args[a] == y && !(mulShift(x) >= 0 && y->op == Op::Const) && role[y->id] != 4)
            used = true;
        if (used && ++liveAt[j] > newPeak)
          newPeak = liveAt[j];
      }
      remat[y->id] = 1;
      peak = newPeak;
      base--;
      if (base + peak <= U.regs) {
        regNeed = base + peak;
        return true;
      }
    }
    return false;
  }

  // the vector form of lane operation x in block b
  RIVR_NOINLINE Inst* laneInst(Block* b, Inst* x) {
    if (x->op == Op::FConv)
      return vec(x->args[0]);
    bool count = x->op == Op::Shl || x->op == Op::ShrL || x->op == Op::ShrA || x->op == Op::RotL || x->op == Op::RotR;
    i32 sh = mulShift(x);
    u8 t = vty(x);
    if (sh >= 0) {
      Inst* y = x->args[x->args[0]->op == Op::Const && x->args[0]->imm == (1ll << sh) ? 1 : 0];
      return sh ? make(b, Op::Shl, t, vec(y), k(b, sh)) : vec(y);
    }
    Inst* a = vec(x->args[0]);
    // A NaN converted to a signed 64-bit word has zero low bits on these units.
    if (x->op == Op::FToI && M.wordBits > 8 * S)
      a = mkV(b, Op::And, make(b, Op::FEq, lane, a, a), a);
    if (x->op == Op::UAddSat && x->imm < 8 * S) {
      Inst* s = make(b, Op::Add, t, a, vec(x->args[1]));
      Inst*& m = splats[x->id];
      if (!m)
        m = make(G, Op::VSplat, t, k(G, (i64)((1ull << x->imm) - 1)));
      u32 c = U.caps[t - IT_V8];
      if (c & VC_UMIN)
        return make(b, Op::UMin, t, s, m);
      if (c & VC_SMIN)
        return make(b, Op::SMin, t, m, s);
      Inst* ov = make(b, Op::LtS, t, m, s);
      return make(b, Op::Xor, t, s, make(b, Op::And, t, make(b, Op::Xor, t, m, s), ov));
    }
    if (x->op == Op::Abs) {
      u32 c = U.caps[t - IT_V8], bits = 8 * S;
      if (c & VC_ABS)
        return make(b, Op::Abs, t, a);
      if ((c & VC_SMIN) && (c & VC_ADD))
        return make(b, Op::SMax, t, a, make(b, Op::Neg, t, a));
      if ((c & VC_SHRA) && (c & VC_LOGIC) && (c & VC_ADD)) {
        Inst* s = make(b, Op::ShrA, t, a, k(b, bits - 1));
        return make(b, Op::Sub, t, make(b, Op::Xor, t, a, s), s);
      }
      Inst *m = make(b, Op::LtS, t, a, splatK(zeroSplat, 0)), *na = make(b, Op::Neg, t, a);
      return make(b, Op::Xor, t, a, make(b, Op::And, t, make(b, Op::Xor, t, na, a), m));
    }
    if (f16Max && x->op == Op::FMax)
      return make(b, Op::SMax, t, a, vec(x->args[1]));
    if (x->op == Op::SMin || x->op == Op::SMax || x->op == Op::UMin || x->op == Op::UMax) {
      u32 c = U.caps[t - IT_V8], bits = 8 * S;
      bool sg = x->op == Op::SMin || x->op == Op::SMax, mn = x->op == Op::SMin || x->op == Op::UMin;
      Inst* vb = vec(x->args[1]);
      if (sg && (c & VC_UMIN) && fits(range(x->args[0]), bits - 1, false) && fits(range(x->args[1]), bits - 1, false))
        return make(b, mn ? Op::UMin : Op::UMax, t, a, vb);
      if (c & (sg ? VC_SMIN : VC_UMIN))
        return make(b, x->op, t, a, vb);
      if (!sg && (c & VC_SMIN) && fits(range(x->args[0]), bits - 1, false) && fits(range(x->args[1]), bits - 1, false))
        return make(b, mn ? Op::SMin : Op::SMax, t, a, vb);
      Inst *p = a, *q = vb;
      if (!sg && !(fits(range(x->args[0]), bits - 1, false) && fits(range(x->args[1]), bits - 1, false))) {
        Inst* h = splatK(signSplat, (i64)(1ull << (bits - 1)));
        p = make(b, Op::Xor, t, a, h);
        q = make(b, Op::Xor, t, vb, h);
      }
      Inst* m = make(b, Op::LtS, t, p, q);
      Inst *tv = mn ? a : vb, *fv = mn ? vb : a;
      return make(b, Op::Xor, t, fv, make(b, Op::And, t, make(b, Op::Xor, t, tv, fv), m));
    }
    if ((x->op == Op::RotL || x->op == Op::RotR) && !(caps() & VC_ROT)) {
      // x << l | x >> (bits - l), the generic rotate
      u32 bits = 8 * S, l = (u32)x->args[1]->imm & (bits - 1);
      if (x->op == Op::RotR)
        l = (bits - l) & (bits - 1);
      if (!l)
        return a;
      Inst* hi = make(b, Op::Shl, t, a, k(b, l));
      Inst* lo = make(b, Op::ShrL, t, a, k(b, bits - l));
      return make(b, Op::Or, t, hi, lo);
    }
    Inst* c = x->args.n < 2 ? nullptr : count ? use(x->args[1], b)
                                              : vec(x->args[1]);
    Inst* v = make(b, x->op, t, a, c);
    v->imm = x->imm;
    if (x->op == Op::IToF || x->op == Op::FToI)
      v->sign = x->sign;
    // 32-bit lane product where one operand fits in u15 and the other in s16
    if (x->op == Op::Mul && t == IT_V32) {
      Range r0 = range(x->args[0]), r1 = range(x->args[1]);
      if ((fits(r0, 15, false) && fits(r1, 16, true)) || (fits(r1, 15, false) && fits(r0, 16, true)))
        v->aux |= 1;
    }
    return v;
  }

  // an extension narrower than the lanes: the low imm bits masked, or
  // shifted up and arithmetically back
  RIVR_NOINLINE Inst* ext(Block* b, Inst* x) {
    Inst* a = vec(x->args[0]);
    if (extIsLane(x))
      return a;
    u32 from = (u32)x->imm, up = 8 * S - from;
    u8 t = vty(x);
    if (x->op == Op::ZExt) {
      Inst*& m = splats[x->id];
      if (!m)
        m = make(G, Op::VSplat, t, k(G, (i64)((1ull << from) - 1)));
      return make(b, Op::And, t, a, m);
    }
    return make(b, Op::ShrA, t, make(b, Op::Shl, t, a, k(b, up)), k(b, up));
  }

  // the lane mask of compare x: a < b signed; constant bounds of <= folded to
  // <; unsigned against the sign bit as signed against 0/-1; other unsigned
  // with the sign bits flipped unless both fit below them
  RIVR_NOINLINE Inst* cmpMask(Block* b, Inst* x) {
    Inst *a = x->args[0], *c = x->args[1];
    if (mixed)
      return make(b, Op::ShrA, vty(x), vec(a), k(b, 8 * S - 1));
    // floats: a != b (true unordered) as not a == b (ordered)
    if (isFCmp(x->op)) {
      Inst *p = vec(a), *q = vec(c);
      if (f16Max)
        return mkV(b, Op::LtS, p, q);
      Inst* m = mkV(b, x->op == Op::FNe ? Op::FEq : x->op, p, q);
      return x->op == Op::FNe ? mkV(b, Op::Not, m) : m;
    }
    return emitIntCmpMask(b, G, x, true);
  }
  // the lane mask of condition c: a compare's, or a value's nonzero lanes
  RIVR_NOINLINE Inst* condMask(Block* b, Inst* c) {
    if (anyCmp(c->op) && laneValue(c))
      return masks[c->id];
    return mkV(b, Op::Not, make(b, Op::Eq, lane, vec(c), splatK(zeroSplat, 0)));
  }
  // t where mask m is set, else e (or the vector ev): e ^ ((t ^ e) & m), an
  // and when one side is 0, the mask itself for all ones and 0
  RIVR_NOINLINE Inst* blend(Block* b, Inst* m, Inst* t, Inst* e, Inst* ev = nullptr) {
    u64 ones = S >= 8 ? ~0ull : (1ull << (8 * S)) - 1;
    // p < q ? p : q is FMin(p, q), p < q ? q : p FMax(q, p) (their definitions)
    bool neg = m->op == Op::Not && m->bb == b;
    Inst* c = neg ? m->args[0] : m;
    if (f16Max && c->op == Op::LtS && (caps() & VC_SMIN)) {
      Inst *tv = vec(t), *fv = ev ? ev : vec(e);
      if (neg)
        std::swap(tv, fv);
      if (tv == c->args[1] && fv == c->args[0])
        return mkV(b, Op::SMax, tv, fv);
    }
    if (c->op == Op::FLt && (caps() & VC_FMIN)) {
      Inst *tv = vec(t), *fv = ev ? ev : vec(e);
      if (neg)
        std::swap(tv, fv);
      if ((tv == c->args[0] && fv == c->args[1]) || (tv == c->args[1] && fv == c->args[0]))
        return mkV(b, tv == c->args[0] ? Op::FMin : Op::FMax, tv, fv);
    }
    if (!ev && e->op == Op::Const && e->imm == 0) {
      if (t->op == Op::Const && ((u64)t->imm & ones) == ones)
        return m;
      return mkV(b, Op::And, m, vec(t));
    }
    if (t->op == Op::Const && t->imm == 0)
      return mkV(b, Op::And, notMask(b, m), ev ? ev : vec(e));
    Inst* tv = vec(t);
    if (!ev)
      ev = vec(e);
    // by a negated mask: e where it is clear
    if (m->op == Op::Not && m->bb == b) {
      m = m->args[0];
      std::swap(tv, ev);
    }
    return mkV(b, Op::Xor, ev, make(b, Op::And, lane, make(b, Op::Xor, lane, tv, ev), m));
  }
  RIVR_NOINLINE Inst* select(Block* b, Inst* x) {
    Inst* m = condMask(b, x->args[0]);
    return mixed ? make(b, Op::Add, vty(x), vec(x->args[2]), m) : blend(b, m, x->args[1], x->args[2]);
  }

  // the mask of the edges from p to s in the body being emitted
  RIVR_NOINLINE Inst* edgeMask(Block* p, Block* s) {
    u32 k = 0;
    while (p->succs[k] != s)
      k++;
    return emask[eoff[ri[p->id]] + k];
  }
  // the masks of block r's edges by successor: m(k) of each, ORed where
  // successors repeat (a switch's cases of one target)
  template <class F>
  void edges(Block* b, u32 r, F m) {
    Block* p = R[r];
    for (u32 k = 0; k < p->succs.n; k++) {
      Inst* e = m(k);
      u32 j = 0;
      while (p->succs[j] != p->succs[k])
        j++;
      emask[eoff[r] + k] = e;
      if (j < k)
        emask[eoff[r] + j] = mkV(b, Op::Or, emask[eoff[r] + j], e);
    }
  }
  // phi operand k comes by an edge that a later operand repeats
  static bool repeated(Inst* x, u32 k) {
    for (u32 j = k + 1; j < x->args.n; j++)
      if (x->bb->preds[j] == x->bb->preds[k])
        return true;
    return false;
  }
  // a join's phi: its operands chosen by the masks of their edges
  RIVR_NOINLINE Inst* phiSel(Block* b, Inst* x) {
    u32 n = x->args.n;
    Inst* v = nullptr;
    for (u32 k = n - 1; k-- > 0;)
      if (!repeated(x, k))
        v = blend(b, edgeMask(x->bb->preds[k], x->bb), x->args[k], v ? nullptr : x->args[n - 1], v);
    return v ? v : vec(x->args[n - 1]);
  }
  // the sum of the lanes of term t (a product: of its operands' lanes)
  RIVR_NOINLINE Inst* dot(Block* b, Inst* t) {
    if (t->op == Op::FMul && role[t->id] == 1)
      return make(b, Op::VDot, t->ty, vec(t->args[0]), vec(t->args[1]));
    if (!oneSplat) {
      Inst* one = make(G, Op::Const, t->ty);
      one->imm = encodeFloat(t->ty, 1.0);
      oneSplat = mkV(G, Op::VSplat, one);
    }
    return make(b, Op::VDot, t->ty, vec(t), oneSplat);
  }
  // a reduction's chain node: what the operations on each lane's path
  // combined (null: nothing, the identity); the root's goes to the accumulator
  RIVR_NOINLINE void delta(Block* b, Inst* x) {
    u32 id = chain[x->id];
    Red& r = reds[id];
    if (r.dep != ~0u)
      return;
    Op op = r.op->op;
    auto d = [&](Inst* y) { return role[y->id] == 4 ? nullptr : vmap[y->id]; };
    // t on the lanes of mask m, else v; null the identity: 0, all ones for And
    auto pick = [&](Inst* m, Inst* t, Inst* v) -> Inst* {
      if (t == v)
        return v;
      if (!v)
        return op == Op::And ? mkV(b, Op::Or, notMask(b, m), t) : mkV(b, Op::And, m, t);
      if (!t)
        return op == Op::And ? mkV(b, Op::Or, m, v) : mkV(b, Op::And, notMask(b, m), v);
      return mkV(b, Op::Xor, v, make(b, Op::And, lane, make(b, Op::Xor, lane, t, v), m));
    };
    Inst* v;
    if (x->op == Op::Phi) {
      v = d(x->args[x->args.n - 1]);
      for (u32 k = x->args.n - 1; k-- > 0;)
        if (!repeated(x, k))
          v = pick(edgeMask(x->bb->preds[k], x->bb), d(x->args[k]), v);
    } else if (isExt(x)) {
      v = d(x->args[0]);
    } else if (x->op == Op::Select) {
      v = pick(condMask(b, x->args[0]), d(x->args[1]), d(x->args[2]));
    } else if (dotOnly()) {
      // each term's VDot onto the scalar accumulator (dotSum: adds only)
      r.acc = make(b, Op::FAdd, r.phi->ty, r.acc, dot(b, redX(x)));
      vmap[x->id] = r.acc;
      return;
    } else {
      Inst *c = d(role[x->args[0]->id] >= 4 ? x->args[0] : x->args[1]), *y = vec(redX(x));
      v = c ? mkV(b, comb(r), c, y) : y;
    }
    vmap[x->id] = v;
    if (x != r.root || !v)
      return;
    // the accumulator: lanes, or a word and the vector's reduction
    // a compare's 0 or 1 is its negated mask: subtracted instead
    if (isVecTy(r.acc->ty)) {
      for (Red& d : reds)
        if (d.dep == id)
          d.acc = mkV(b, Op::Add, d.acc, r.acc);
      bool neg = op == Op::Add && v->op == Op::Neg && v->bb == b;
      r.acc = mkV(b, neg ? Op::Sub : op, r.acc, neg ? v->args[0] : v);
      return;
    }
    for (Red& d : reds) {
      if (d.dep != id)
        continue;
      Inst* w0 = d.pre ? mkW(b, Op::Sub, curVl, k(b, 1)) : curVl;
      Inst* w = mkV(b, Op::Sub, make(b, Op::VSplat, lane, w0), make(b, Op::VIota, lane, k(b, 0), curVl));
      Inst* wt = mkW(b, Op::VRed, make(b, Op::Mul, lane, v, w), curVl);
      wt->imm = (i64)Op::Add;
      d.acc = mkW(b, Op::Add, make(b, Op::Add, IT_W, d.acc, make(b, Op::Mul, IT_W, curVl, r.acc)), wt);
    }
    u8 ty = isFloat(r) ? r.phi->ty : (u8)IT_W;
    if (isFloat(r) && !M.assoc) {
      if (op == Op::FSub)
        v = mkV(b, Op::FNeg, v);
      Inst* s = make(b, Op::VRed, ty, v, curVl, r.acc);
      s->imm = (i64)Op::FAdd;
      s->aux = 2;
      r.acc = s;
      return;
    }
    Inst* s = make(b, Op::VRed, ty, v, curVl);
    s->imm = (i64)comb(r);
    s->aux = flushAt ? 1 : 0;
    // VRed is modulo the lanes' width: logic operations clear the bits above
    if (op != Op::Add && op != Op::Sub && !isFloat(r) && 8 * S < M.wordBits)
      s = mkW(b, Op::And, s, k(b, (i64)((1ull << (8 * S)) - 1)));
    r.acc = make(b, op, ty, r.acc, s);
  }

  // VLoad and VStore aux 2: an access aligned by the checks (narrower elements
  // to their bytes, where the unit needs it)
  u32 aligned(const Mem& m) { return U.align >= vbytes() && !unal && m.st == 1 && (m.sz == S || !U.alignOpt) ? 2 : 0; }
  // the access of a load's vector: its own, a group's structures
  Mem streamOf(u32 j) {
    if (grp[j] == ~0u)
      return mem[j];
    const Group& g = groups[grp[j]];
    return Mem{nullptr, g.base, g.start, g.sz, nullptr, g.st};
  }
  static bool sameAt(const Mem& a, const Mem& b) { return same(a, b) && a.disp == b.disp && a.sz == b.sz && a.st == b.st; }
  // a load after an aliasing store in the vector body: cannot pre-load ahead
  // of later copies (VUnpack) or carry a previous aligned vector (VRealign)
  RIVR_NOINLINE bool loadAfterStore(u32 j) {
    u32 pj = vpos(j);
    const Mem& p = mem[j];
    for (u32 s = 0; s < mem.n; s++) {
      if (mem[s].op->op != Op::Store || vpos(s) >= pj)
        continue;
      const Mem& q = mem[s];
      if (same(q, p))
        return true;
      if (!mayAliasBase(M, q.base, p.base, true))
        continue;
      if (q.sz == p.sz && q.st == 1 && p.st == 1)
        return true;
    }
    return false;
  }
  // a load of narrower elements that unpacks whole vectors: their parts
  RIVR_NOINLINE u32 parts(u32 j) {
    const Mem& m = mem[j];
    return U.unpack && m.op->op == Op::Load && grp[j] == ~0u && m.st == 1 && m.sz < S && !loadAfterStore(j) ? S / m.sz : 1;
  }
  // a load that realigns: whole vectors, one per step (unpacked: per parts vectors)
  RIVR_NOINLINE bool realignable(u32 j) {
    if (!U.realign || mem[j].op->op != Op::Load || loadAfterStore(j))
      return false;
    if (grp[j] == ~0u)
      return mem[j].st == 1 && (mem[j].sz == S || parts(j) > 1);
    const Group& g = groups[grp[j]];
    return !g.seg && g.st * g.sz == S;
  }
  // the streams of the vector loops from index i: those of loads not at the
  // peeled array, their permute controls (the address modulo the vector)
  RIVR_NOINLINE void openStreams(Inst* i) {
    streams.clear();
    for (u32 j = 0; ral && j < mem.n; j++) {
      Mem m = streamOf(j);
      bool dup = !realignable(j) || sameAt(m, streamOf(peel));
      for (const Stream& s : streams)
        dup |= sameAt(s.m, m);
      if (!dup)
        streams.push(Stream{m, make(G, Op::VAlignCtl, IT_V8, addr(G, m, i)), nullptr, nullptr, nullptr, nullptr, nullptr,
                            parts(j) > 1 ? laneType(m.sz) : lane, parts(j), streams.n < ncarry});
    }
  }
  RIVR_NOINLINE u8 groupTc(u32 gi) {
    u8 tc = TC_ANY;
    bool first = true;
    for (u32 j = 0; j < mem.n; j++)
      if (grp[j] == gi) {
        if (first) {
          tc = mem[j].op->tc;
          first = false;
        } else if (mem[j].op->tc != tc)
          return TC_ANY;
      }
    return tc;
  }
  // the vector at a of a load: aligned, or realigned by its stream from the
  // previous aligned vector and the one of its last byte (never a later one)
  RIVR_NOINLINE Inst* vload(Block* b, const Mem& m, Inst* a, Inst* vl, u8 ty, u8 tc = TC_ANY, bool noStream = false) {
    if (tc == TC_ANY && m.op)
      tc = m.op->tc;
    Stream* s = nullptr;
    if (!noStream)
      for (Stream& t : streams)
        if (sameAt(t.m, m) && t.live)
          s = &t;
    if (!s) {
      Inst* v = make(b, Op::VLoad, ty, a, vl);
      v->tc = tc;
      return v;
    }
    if (s->at == a)
      return s->v;
    Inst* hi = make(b, Op::VLoad, ty, make(b, Op::Add, IT_W, a, k(b, vbytes() - 1)), vl);
    hi->size = (u8)laneBytes(ty);
    hi->aux = 3;
    hi->tc = tc;
    Inst* lo = s->prev;
    if (!s->carry) {
      lo = make(b, Op::VLoad, ty, a, vl);
      lo->size = hi->size;
      lo->aux = 3;
      lo->tc = tc;
    }
    s->at = a;
    s->v = make(b, Op::VRealign, ty, lo, hi, s->ctl);
    s->prev = hi;
    return s->v;
  }
  // a scalable accumulator's vl lanes summed exactly into a word
  RIVR_NOINLINE Inst* sum(Block* b, Inst* acc, Inst* vl) {
    Inst* s = mkW(b, Op::VRed, acc, vl);
    s->imm = (i64)Op::Add;
    s->aux = 1;
    return s;
  }
  // whole vectors of a scalable unit: a VLen of more than twice its lanes
  RIVR_NOINLINE Inst* vlen(Block* b) {
    Inst* v = mkW(b, Op::VLen, k(b, WHOLE));
    v->imm = S;
    return v;
  }
  // a fixed width accumulator's lanes combined: VRed in registers (VC_RED) or
  // stored to a stack slot and loaded back one by one
  RIVR_NOINLINE Inst* lanes(Block* b, const Red& r) {
    if (isFloat(r) && (caps() & VC_RED)) {
      Inst* s = make(b, Op::VRed, r.phi->ty, r.acc, k(b, vbytes() / S));
      s->imm = (i64)Op::FAdd;
      return s;
    }
    return lanes(b, r.acc, comb(r), false);
  }
  RIVR_NOINLINE Inst* lanes(Block* b, Inst* acc, Op comb, bool exact = true) {
    if (!isVecFloat(lane) && comb == Op::Add && (caps() & VC_RED)) {
      Inst* s = mkW(b, Op::VRed, acc, k(b, vbytes() / S));
      s->imm = (i64)Op::Add;
      s->aux = exact ? 1 : 0;
      return s;
    }
    u32 n = vbytes() / S;
    Inst* s = mkW(b, Op::Slot);
    s->imm = f->slots.n;
    f->slots.push(Slot{vbytes(), U.align > 16 ? U.align : 16});
    Inst* st = make(b, Op::VStore, IT_VOID, s, acc, k(b, n));
    st->size = (u8)S;
    Inst* v = nullptr;
    u32 W = M.wordBits / 8;
    if (!isVecFloat(lane) && (comb == Op::Or || comb == Op::Xor || comb == Op::And) && S < W && U.bytes % W == 0) {
      for (u32 j = 0; j < U.bytes / W; j++) {
        Inst* l = mkW(b, Op::Load, j ? make(b, Op::Add, IT_W, s, k(b, j * W)) : s);
        l->size = (u8)W;
        v = v ? mkW(b, comb, v, l) : l;
      }
      for (u32 sh = M.wordBits / 2; sh >= 8 * S; sh /= 2)
        v = mkW(b, comb, v, make(b, Op::ShrL, IT_W, v, k(b, sh)));
      return mkW(b, Op::And, v, k(b, (i64)((1ull << (8 * S)) - 1)));
    }
    for (u32 j = 0; j < n; j++) {
      u8 ty = isVecFloat(lane) ? laneTy(lane) : (u8)IT_W;
      Inst* l = make(b, Op::Load, ty, j ? make(b, Op::Add, IT_W, s, k(b, j * S)) : s);
      l->size = (u8)S;
      v = v ? make(b, comb, ty, v, l) : l;
    }
    return v;
  }

  // a group member of the body: the structures loaded at the first, a field
  // from them; stored at the last member
  RIVR_NOINLINE void member(Block* b, Inst* x, Inst* idx, i64 off, Inst* vl) {
    u32 mi = memIdx(x);
    Group& g = groups[grp[mi]];
    u32 w = 8 * g.sz, whole = g.st * w, bits = 8 * S;
    auto at = [&](u32 pos) { return w * (M.bigEndian ? g.st - 1 - pos : pos); };
    auto mask = [&](u32 lb) -> Inst* {
      Inst*& m = fieldMask[lg(lb)][lg(g.sz)];
      if (!m)
        m = make(G, Op::VSplat, laneType(lb), k(G, (i64)((1ull << w) - 1)));
      return m;
    };
    if (g.perm) {
      permMember(b, g, x, mi, idx, off);
      return;
    }
    if (packedNarrow(g)) {
      u8 gtc = groupTc(grp[mi]);
      u32 wb = g.st * g.sz, ratio = wb / S, wbits = 8 * wb;
      u8 wty = laneType(wb);
      if (x == g.first) {
        Inst* a0 = saddr(b, g.base, wb, g.start, idx, off);
        for (u32 q = 0; q < ratio; q++) {
          Inst* aq = q ? mkW(b, Op::Add, a0, k(b, (i64)q * U.bytes)) : a0;
          Inst* v = make(b, Op::VLoad, wty, aq, k(b, U.bytes / wb));
          v->size = (u8)wb;
          v->aux = U.align >= U.bytes && !unal ? 2 : 0;
          v->tc = gtc;
          psrc[g.src + q] = v;
        }
      }
      u32 pos = (u32)((mem[mi].disp - g.start) / g.sz), sh = at(pos);
      Vec<Inst*> vs;
      for (u32 q = 0; q < ratio; q++) {
        Inst* v = psrc[g.src + q];
        if (g.sz == S) {
          if (sh)
            v = make(b, Op::ShrL, wty, v, k(b, sh));
        } else if (x->sign) {
          u32 up = wbits - sh - w;
          if (up)
            v = make(b, Op::Shl, wty, v, k(b, up));
          v = make(b, Op::ShrA, wty, v, k(b, wbits - w));
        } else {
          if (sh)
            v = make(b, Op::ShrL, wty, v, k(b, sh));
          if (sh + w < wbits)
            v = make(b, Op::And, wty, v, mask(wb));
        }
        vs.push(v);
      }
      bool fitSign = g.sz < S;
      for (u32 cur = wb / 2; cur >= S; cur /= 2) {
        u8 nty = laneType(cur);
        u32 n = vs.n / 2;
        for (u32 q = 0; q < n; q++) {
          Inst* nv = make(b, Op::VNarrow, nty, vs[2 * q], vs[2 * q + 1]);
          nv->aux = fitSign ? 1 : 0;
          vs[q] = nv;
        }
        vs.resize(n);
      }
      vmap[x->id] = vs[0];
      return;
    }
    if (x->op == Op::Load) {
      u32 pos = (u32)((mem[mi].disp - g.start) / g.sz);
      u32 np = U.unpack && g.seg && g.sz < S && !isVecFloat(lane) && !loadAfterStore(mi) ? S / g.sz : 1;
      if (np > 1 && curCopies >= np && curCopies % np == 0) {
        u32 part = (u32)(off / (vbytes() / S)) % np;
        if (!part) {
          if (x == g.first) {
            g.v = make(b, Op::VLoad, laneType(g.sz), saddr(b, g.base, g.st * g.sz, g.start, idx, off), k(b, vbytes() / g.sz));
            g.v->size = (u8)g.sz;
            g.v->imm = g.st;
            g.v->tc = groupTc(grp[mi]);
          }
          Inst* f = make(b, Op::VField, laneType(g.sz), g.v);
          f->imm = pos;
          f->size = (u8)g.sz;
          f->sign = x->sign;
          this->whole[mi] = f;
        }
        Inst* u = mkV(b, Op::VUnpack, this->whole[mi]);
        u->imm = part;
        u->size = (u8)g.sz;
        u->sign = x->sign;
        vmap[x->id] = u;
        return;
      }
      if (x == g.first) {
        g.v = vload(b, streamOf(mi), saddr(b, g.base, g.st * g.sz, g.start, idx, off), vl, lane, groupTc(grp[mi]),
                    loadAfterStore(mi));
        if (g.v->op == Op::VLoad) {
          g.v->size = (u8)(g.seg ? g.sz : g.st * g.sz);
          g.v->imm = g.seg ? g.st : 0;
        }
      }
      Inst* v = g.v;
      if (g.seg) {
        v = mkV(b, Op::VField, g.v);
        v->imm = pos;
        v->size = (u8)g.sz;
        v->sign = x->sign;
      } else if (x->sign) {
        // up to the lane's top, arithmetically back
        u32 up = bits - at(pos) - w;
        if (up)
          v = mkV(b, Op::Shl, v, k(b, up));
        if (bits > w)
          v = mkV(b, Op::ShrA, v, k(b, bits - w));
      } else {
        // down, masked unless the top of the structure
        if (at(pos))
          v = mkV(b, Op::ShrL, v, k(b, at(pos)));
        if (at(pos) + w < whole)
          v = mkV(b, Op::And, v, mask(S));
      }
      vmap[x->id] = v;
      return;
    }
    if (x != g.last)
      return;
    Vec<Inst*> fs;
    fs.resize(g.st);
    for (u32 j = 0; j < mem.n; j++)
      if (grp[j] == grp[mi])
        fs[(u32)((mem[j].disp - g.start) / g.sz)] = vec(mem[j].op->args[1]);
    Inst *a = saddr(b, g.base, g.st * g.sz, g.start, idx, off), *v = nullptr;
    u8 gtc = groupTc(grp[mi]);
    if (g.seg) {
      Inst* st = make(b, Op::VStore, IT_VOID, a);
      for (Inst* y : fs)
        addArg(st, y);
      addArg(st, vl);
      st->imm = g.st;
      st->size = (u8)g.sz;
      st->tc = gtc;
      return;
    }
    // the fields masked (the top one truncated or shifted out), shifted and or'ed
    for (u32 pos = 0; pos < g.st; pos++) {
      Inst* y = fs[pos];
      if (at(pos) + w < whole)
        y = mkV(b, Op::And, y, mask(S));
      if (at(pos))
        y = mkV(b, Op::Shl, y, k(b, at(pos)));
      v = v ? mkV(b, Op::Or, v, y) : y;
    }
    Inst* st = make(b, Op::VStore, IT_VOID, a, v, vl);
    st->size = (u8)(g.st * g.sz);
    st->tc = gtc;
  }

  // a member of a permuted group: the sources loaded at the first, a field
  // permuted from them; the pieces permuted from the fields and stored at the last
  RIVR_NOINLINE void permMember(Block* b, const Group& g, Inst* x, u32 mi, Inst* idx, i64 off) {
    u8 gtc = groupTc(grp[mi]);
    Inst* a = x == (x->op == Op::Load ? g.first : g.last) ? saddr(b, g.base, g.st * g.sz, g.start, idx, off) : nullptr;
    auto at = [&](u32 q) { return srcOff(g, q) ? mkW(b, Op::Add, a, k(b, srcOff(g, q))) : a; };
    Vec<u8> c;
    if (x->op == Op::Load) {
      for (u32 q = 0; x == g.first && q < pieces(g); q++) {
        Inst* v = make(b, Op::VLoad, IT_V8, at(q), k(b, U.bytes));
        v->size = 1;
        v->aux = 4;
        v->imm = window(g);
        v->tc = gtc;
        psrc[g.src + q] = v;
      }
      u32 pos = (u32)((mem[mi].disp - g.start) / g.sz);
      bool tp = top(g, x);
      Inst* v = nullptr;
      for (u32 q = 0; q < pieces(g); q++)
        if (permCtl(g, pos, tp, q, c))
          v = make(b, Op::VPerm, lane, psrc[g.src + q], ctl(c), v);
      vmap[x->id] = tp ? mkV(b, Op::ShrA, v, k(b, 8 * (S - g.sz))) : v;
      return;
    }
    if (x != g.last)
      return;
    Vec<Inst*> fs;
    fs.resize(g.st);
    for (u32 j = 0; j < mem.n; j++)
      if (grp[j] == grp[mi])
        fs[(u32)((mem[j].disp - g.start) / g.sz)] = vec(mem[j].op->args[1]);
    for (u32 q = 0; q < pieces(g); q++) {
      Inst* v = nullptr;
      for (u32 p = 0; p < g.st; p++)
        if (permCtl(g, p, false, q, c))
          v = make(b, Op::VPerm, IT_V8, fs[p], ctl(c), v);
      Inst* st = make(b, Op::VStore, IT_VOID, at(q), v, k(b, U.bytes));
      u32 w = window(g) - srcOff(g, q);
      st->size = (u8)(w < U.perm ? w : U.perm);
      st->aux = 4;
      st->imm = window(g);
      st->tc = gtc;
    }
  }

  // weighted horizontal sum of fixed-width accumulator acc: sum_j w[j] * acc[j]
  // where w[j] = L - j (post-update) or L - 1 - j (pre-update)
  RIVR_NOINLINE Inst* weightedLanes(Block* b, Inst* acc, bool pre) {
    u32 n = vbytes() / S;
    if (caps() & VC_MUL) {
      Vec<u8> data;
      data.reserve(vbytes());
      for (u32 j = 0; j < n; j++) {
        u64 val = pre ? (u64)(n - 1 - j) : (u64)(n - j);
        for (u32 k = 0; k < S; k++)
          data.push((u8)(val >> (8 * (M.bigEndian ? S - 1 - k : k))));
      }
      Inst* w = rodataVec(std::move(data), lane, S, n, ".Lvwt", b);
      return lanes(b, mkV(b, Op::Mul, acc, w), Op::Add, false);
    }
    Inst* s = mkW(b, Op::Slot);
    s->imm = f->slots.n;
    f->slots.push(Slot{vbytes(), U.align > 16 ? U.align : 16});
    Inst* st = make(b, Op::VStore, IT_VOID, s, acc, k(b, n));
    st->size = (u8)S;
    Inst* v = nullptr;
    for (u32 j = 0; j < n; j++) {
      u64 wt = pre ? (u64)(n - 1 - j) : (u64)(n - j);
      if (!wt)
        continue;
      Inst* l = mkW(b, Op::Load, j ? make(b, Op::Add, IT_W, s, k(b, j * S)) : s);
      l->size = (u8)S;
      Inst* term = wt == 1 ? l : mkW(b, Op::Mul, l, k(b, (i64)wt));
      v = v ? mkW(b, Op::Add, v, term) : term;
    }
    return v ? v : k(b, 0);
  }
  // fixed width: the induction variables' first vectors from the counter's
  // i0 + j: constants j (i0 + j for a constant i0) loaded from .rodata,
  // plus i0 (with peeling the counter a); their steps a * lanes
  RIVR_NOINLINE void inductions(Inst* a) {
    u32 L = vbytes() / S;
    i64 c = a->op == Op::Const ? a->imm : 0;
    Vec<u8> data;
    data.reserve(vbytes());
    for (u32 j = 0; j < L; j++) {
      u64 val = (u64)c + j;
      for (u32 b = 0; b < S; b++)
        data.push((u8)(val >> (8 * (M.bigEndian ? S - 1 - b : b))));
    }
    Inst* v = rodataVec(std::move(data), lane, S, L, ".Lvind");
    vmap[iv->id] = a->op == Op::Const ? v : mkV(G, Op::Add, v, a == iv ? make(G, Op::VSplat, lane, a) : splat(i0));
    curB = G;
    for (Inst* x : seq)
      if (!x->dead && x != iv && laneValue(x) && aff[x->id])
        vmap[x->id] = lane1(G, x);
    for (Ind& d : inds) {
      d.cur = vmap[d.x->id];
      for (const Ind& e : inds)
        if (e.step && coef[e.x->id] == coef[d.x->id])
          d.step = e.step;
      if (!d.step)
        d.step = mkV(G, Op::VSplat, k(G, (i64)((u64)coef[d.x->id] * L)));
    }
  }
  // the vector of lane value x in block b
  RIVR_NOINLINE Inst* lane1(Block* b, Inst* x) {
    if (x == step)
      return mkV(b, Op::Add, vec(iv), splat(x->args[1]));
    if (x->op == Op::Phi)
      return phiSel(b, x);
    return x->op == Op::SExt || x->op == Op::ZExt ? ext(b, x) : x->op == Op::Select ? select(b, x)
                                                                                    : laneInst(b, x);
  }

  // one vector of the body for elements idx + off of vl lanes: the blocks in
  // order, each under the OR of its incoming edges' masks unless every path
  // passes it, an edge's mask its block's AND its branch's condition
  RIVR_NOINLINE void body(Block* b, Inst* idx, i64 off, Inst* vl) {
    curB = b;
    curIdx = idx;
    curVl = vl;
    if (!U.bytes)
      vmap[iv->id] = nullptr;
    sval.fill(nullptr);
    for (u32 r = 0; r < R.n; r++) {
      Inst* bm = nullptr;
      for (u32 k = 0; k < R[r]->preds.n && !every[r]; k++) {
        Inst* e = edgeMask(R[r]->preds[k], R[r]);
        u32 j = 0;
        while (R[r]->preds[j] != R[r]->preds[k])
          j++;
        if (j == k)
          bm = bm ? mkV(b, Op::Or, bm, e) : e;
      }
      bmask[r] = bm;
      for (Inst* x : R[r]->insts) {
        if (x->dead || aff[x->id])
          continue;
        if (dotDead.n && dotDead[x->id]) {
          for (Group& g : groups) {
            if (!g.dotb || g.dotRoot != x)
              continue;
            if (!g.dotVec) {
              Vec<u8> cb;
              cb.resize(U.bytes);
              for (u32 p = 0; p < U.bytes; p++)
                cb[p] = g.dotC[p % g.st];
              g.dotVec = rodataVec(std::move(cb), IT_V8, 1, U.bytes, ".Lvdot");
            }
            if (g.dotBias && !dotSign)
              dotSign = make(G, Op::VSplat, IT_V8, k(G, 0x80));
            if (g.dotOff && !g.dotOffVec)
              g.dotOffVec = make(G, Op::VSplat, IT_V16, k(G, g.dotOff));
            Inst* a0 = saddr(b, g.base, g.st, g.start, idx, off);
            Inst* v0 = make(b, Op::VLoad, IT_V8, a0, k(b, U.bytes));
            v0->size = 1;
            if (g.dotBias)
              v0 = make(b, Op::Xor, IT_V8, dotSign, v0);
            Inst* d;
            if (g.st == 4) {
              Inst* v1 = make(b, Op::VLoad, IT_V8, make(b, Op::Add, IT_W, a0, k(b, U.bytes)), k(b, U.bytes));
              v1->size = 1;
              if (g.dotBias)
                v1 = make(b, Op::Xor, IT_V8, dotSign, v1);
              d = make(b, Op::VDotB, IT_V16, v0, v1, g.dotVec);
            } else {
              d = make(b, Op::VDotB, IT_V16, v0, g.dotVec);
            }
            d->imm = g.st;
            d->aux = g.dotBias ? 1 : 0;
            if (g.dotOff)
              d = make(b, Op::Add, IT_V16, d, g.dotOffVec);
            vmap[x->id] = d;
            break;
          }
          continue;
        }
        if (x == step && stepLane) {
          vmap[x->id] = lane1(b, x);
        } else if ((x->op == Op::Load || x->op == Op::Store) && grp[memIdx(x)] != ~0u) {
          member(b, x, idx, off, vl);
        } else if (x->op == Op::Load) {
          u32 j = memIdx(x), np = parts(j);
          const Mem& m = mem[j];
          if (np > 1 && curCopies >= np && curCopies % np == 0) {
            // unpacked: a whole vector at the first of np vectors, a part each
            u32 part = (u32)(off / (vbytes() / S)) % np;
            if (!part) {
              Inst* w = vload(b, m, addr(b, m, idx, off), k(b, vbytes() / m.sz), laneType(m.sz));
              if (w->op == Op::VLoad) {
                w->size = (u8)m.sz;
                w->aux = aligned(m);
                if (inVecLoop && curCopies >= 2 && noAliasPair)
                  w->ptr = true;
              }
              whole[j] = w;
            }
            Inst* u = make(b, Op::VUnpack, vty(x), whole[j]);
            u->imm = part;
            u->size = (u8)m.sz;
            u->sign = x->sign;
            vmap[x->id] = u;
            continue;
          }
          Inst* v = np > 1 ? make(b, Op::VLoad, vty(x), addr(b, m, idx, off), vl)
                           : vload(b, m, vectorAddr(b, m, idx, off), vl, vty(x), TC_ANY, loadAfterStore(j));
          if (v->op == Op::VLoad) {
            v->size = (u8)m.sz;
            v->sign = x->sign;
            v->tc = x->tc;
            // a narrow load the realigning loops do not stream: misaligned
            v->aux = ral && np > 1 && !sameAt(m, streamOf(peel)) ? 0 : aligned(m);
            if (inVecLoop && curCopies >= 2 && noAliasPair)
              v->ptr = true;
          }
          if (m.rev) {
            Inst* r = make(b, Op::VReverse, v->ty, v);
            r->size = (u8)vbytes();
            vmap[x->id] = r;
          } else {
            vmap[x->id] = v;
          }
        } else if (x->op == Op::Store) {
          u32 j = memIdx(x);
          Inst* v;
          // merged: the value of the last store on each lane's path
          if (slast[j] != ~0u) {
            Inst*& s = sval[slast[j]];
            s = s && bm ? blend(b, bm, x->args[1], nullptr, s) : vec(x->args[1]);
            if (j != slast[j])
              continue;
            v = s;
          } else {
            v = vec(x->args[1]);
          }
          if (mem[j].rev) {
            v = make(b, Op::VReverse, v->ty, v);
            v->size = (u8)vbytes();
          }
          Inst* st = make(b, Op::VStore, IT_VOID, vectorAddr(b, mem[j], idx, off), v, vl);
          st->size = (u8)mem[j].sz;
          st->aux = aligned(mem[j]);
          u8 stc = x->tc;
          if (slast[j] != ~0u)
            for (u32 k = 0; k < mem.n; k++)
              if (slast[k] == slast[j] && mem[k].op->tc != stc)
                stc = TC_ANY;
          st->tc = stc;
          if (inVecLoop && curCopies >= 2 && noAliasPair)
            st->ptr = true;
          if (mem[j].sz < S && !isVecFloat(lane)) {
            bool ufit = true;
            if (slast[j] != ~0u) {
              for (u32 k = 0; k < mem.n && ufit; k++)
                if (slast[k] == slast[j])
                  ufit = fits(range(mem[k].op->args[1]), 8 * mem[j].sz, false);
            } else {
              ufit = fits(range(x->args[1]), 8 * mem[j].sz, false);
            }
            st->sign = ufit;
          }
          if (deferStores) {
            b->insts.pop();
            deferredStores.push(st);
          }
        } else if (x->op == Op::Br || (x->op == Op::CondBr && x->tgt[0] == x->tgt[1])) {
          for (u32 k = 0; k < R[r]->succs.n; k++)
            emask[eoff[r] + k] = bm;
        } else if (x->op == Op::CondBr) {
          Inst *c = condMask(b, x->args[0]), *t = bm ? mkV(b, Op::And, bm, c) : c;
          Inst* e = bm ? mkV(b, Op::Xor, bm, t) : notMask(b, c);
          edges(b, r, [&](u32 k) { return R[r]->succs[k] == x->tgt[0] ? t : e; });
        } else if (x->op == Op::Switch) {
          // the cases' equality masks, the default's where none holds
          Vec<Inst*> eq;
          Inst *v = vec(x->args[0]), *any = nullptr;
          eq.push(nullptr);
          for (u32 k = 1; k < x->args.n; k++) {
            eq.push(mkV(b, Op::Eq, v, vec(x->args[k])));
            any = any ? mkV(b, Op::Or, any, eq.back()) : eq.back();
          }
          edges(b, r, [&](u32 k) {
            Inst* m = k ? eq[k] : any ? notMask(b, any)
                                      : nullptr;
            return !m ? bm : bm ? mkV(b, Op::And, bm, m)
                                : m;
          });
        } else if (role[x->id] == 5) {
          delta(b, x);
        } else if (role[x->id] == 1 && anyCmp(x->op)) {
          masks[x->id] = cmpMask(b, x);
          vmap[x->id] = nullptr;
        } else if (role[x->id] == 1) {
          vmap[x->id] = dotOnly() && x->op == Op::FMul ? nullptr : lane1(b, x);
        }
      }
    }
  }

  // whether elements i .. i + count - 1 exist, as the scalar loop counts, and
  // the tail's elements after them (at least one: count 0); ordered: i <= n known
  RIVR_NOINLINE Inst* fits(Block* b, Inst* i, u32 count, bool ordered = false) {
    if (tail)
      count += count ? tail : tail + 1;
    if (!count)
      return mkW(b, cmp->op, i, use(n, b));
    Inst* nv = use(n, b);
    Inst* rem = mkW(b, Op::Sub, nv, i);
    Inst* ge = mkW(b, Op::LeU, k(b, count), rem);
    return ordered ? ge : mkW(b, Op::And, make(b, cmp->op, IT_W, i, nv), ge);
  }
  // the same for a count in a word
  RIVR_NOINLINE Inst* fitsV(Block* b, Inst* i, Inst* count, bool ordered = false) {
    Inst* c = tail ? mkW(b, Op::Add, count, k(b, tail)) : count;
    Inst* nv = use(n, b);
    Inst* rem = mkW(b, Op::Sub, nv, i);
    Inst* ge = mkW(b, Op::LeU, c, rem);
    return ordered ? ge : mkW(b, Op::And, make(b, cmp->op, IT_W, i, nv), ge);
  }

  // a rotated loop of copies full vectors per step, or of one partial vector
  // per step (copies 0): cur tests the first step; afterwards cur is the
  // exit and i the index there. Scalable units: one whole vector (copies 1)
  // of VLen(WHOLE) lanes for narrow sums, whose lanes stay defined
  RIVR_NOINLINE void loop(Block*& cur, Inst*& i, u32 copies, Inst* start) {
    u32 lanes = vbytes() / S;
    bool whole = copies && !U.bytes;
    u32 step = copies * lanes;
    bool fixed = copies && U.bytes && !(step & (step - 1)) && step >= 2;
    bool counted = fixed && (M.features & FT_CLOOP);
    bool fl = flushAt && copies;
    Inst* lv = whole ? vlen(cur) : nullptr;
    // A scalar tail or live-out counter needs the actual number of active lanes.
    Inst* adv = nullptr;
    if (!copies && U.exact && !tail && !ivOut) {
      adv = mkW(cur, Op::VLanes);
      adv->imm = S;
    }
    // realigned loads: the first aligned vector before the loop, only where it runs
    Block *b = block(), *exit = block(), *pre = streams.n || fixed || whole || fl ? block() : b;
    Block* outer = fl ? block() : nullptr;

    // With no lookahead the rounded end holds even for zero trips. Round
    // both full-vector loops from the same start so their bounds are invariant.
    bool exactEnd = fixed && !tail && !counted;
    Block* limit = exactEnd ? cur : pre;
    Inst* base = exactEnd ? start : i;
    Inst *trips = nullptr, *zero = nullptr, *ki = nullptr, *ki1 = nullptr, *end = nullptr;
    if (fixed) {
      Inst* rem = mkW(limit, Op::Sub, use(n, limit), base);
      if (tail)
        rem = mkW(pre, Op::Sub, rem, k(pre, tail));
      if (counted) {
        trips = mkW(pre, Op::ShrL, rem, k(pre, __builtin_ctz(step)));
        zero = k(pre, 0);
        ki = mkW(b, Op::Phi);
      } else {
        end = mkW(limit, Op::Add, base, make(limit, Op::And, IT_W, rem, k(limit, -(i64)step)));
      }
    }
    // Share the single-vector cleanup loop. Clamp its last start to end - step.
    Inst* last = nullptr;
    if (repeatTail && exactEnd && copies == 1) {
      end = make(cur, Op::Select, IT_W, repeatTail, use(n, cur), end);
      last = mkW(cur, Op::Sub, end, k(cur, step));
    }
    Inst* run = exactEnd ? mkW(cur, Op::Ne, i, end) : whole ? fitsV(cur, i, lv, true)
                                                            : fits(cur, i, step, true);
    condbr(cur, run, pre, exit);
    Inst* wend = nullptr;
    if (whole) {
      Inst* cl = tail ? mkW(pre, Op::Add, lv, k(pre, tail)) : lv;
      wend = mkW(pre, Op::Sub, use(n, pre), mkW(pre, Op::Sub, cl, k(pre, 1)));
    } else if (fl && !counted && !end) {
      wend = mkW(pre, Op::Sub, use(n, pre), k(pre, step + tail - 1));
    }
    u32 c = copies >= inter ? inter : 1;
    u32 flPer = fl ? (copies + c - 1) / c : 0;
    bool flCombine = fl && c > 1 && flushAt >= 1024 && flushAt >= c * flPer * 16;
    u32 steps = fl ? flushAt / (flCombine ? c * flPer : flPer) : 0;
    if (fl && !steps)
      steps = 1;
    Inst* ovi = fl ? mkW(outer, Op::Phi) : nullptr;
    Inst* oki = (fl && counted) ? mkW(outer, Op::Phi) : nullptr;
    Vec<Inst*> owph, osphi, odph;
    if (fl) {
      for (u32 q = 0; q < reds.n; q++)
        owph.push(mkW(outer, Op::Phi));
      for (u32 q = 0; q < inds.n; q++)
        odph.push(mkV(outer, Op::Phi));
    }
    Inst* vi = mkW(b, Op::Phi);
    Inst* idx = last ? make(b, Op::Select, IT_W, mkW(b, cmp->op, vi, last), vi, last) : vi;
    curCopies = copies;
    inVecLoop = true;
    for (Stream& s : streams) {
      s.live = s.parts == 1 || (copies >= s.parts && copies % s.parts == 0);
      s.at = nullptr;
      if (!s.live || !s.carry)
        continue;
      if (fl)
        osphi.push(make(outer, Op::Phi, s.ty));
      s.prev = s.phi = make(b, Op::Phi, s.ty);
      s.init = make(pre, Op::VLoad, s.ty, addr(pre, s.m, i), k(pre, vbytes() / laneBytes(s.ty)));
      s.init->size = (u8)laneBytes(s.ty);
      s.init->aux = 3;
      if (s.m.op)
        s.init->tc = s.m.op->tc;
    }
    Inst *ktrips = nullptr, *chunkK = nullptr, *chunkEnd = nullptr;
    if (fl) {
      Inst* chunkSpan = nullptr;
      if (end)
        chunkSpan = k(pre, (i64)((u64)steps * step));
      else if (wend)
        chunkSpan = mkW(pre, Op::Mul, whole ? lv : k(pre, step), k(pre, steps));
      br(pre, outer);
      if (counted) {
        Inst* krem = mkW(outer, Op::Sub, trips, oki);
        ktrips = make(outer, Op::Select, IT_W, mkW(outer, Op::LtU, krem, k(outer, steps)), krem, k(outer, steps));
        chunkK = mkW(outer, Op::Add, oki, ktrips);
      } else {
        Inst* lim = end ? end : wend;
        Inst* remE = mkW(outer, Op::Sub, lim, ovi);
        Inst* take = make(outer, Op::Select, IT_W, mkW(outer, Op::LtU, remE, chunkSpan), remE, chunkSpan);
        chunkEnd = mkW(outer, Op::Add, ovi, take);
      }
      br(outer, b);
    } else if (pre != b) {
      br(pre, b);
    }
    Inst* vl;
    // the accumulators through the loop and its exit, c per reduction:
    // copy j adds to accumulator j % c, those after the first start from
    // the identity
    Inst* zeroVec = fl ? splatK(zeroSplat, 0) : nullptr;
    Vec<Inst*> in, ph, acc;
    for (Red& r : reds) {
      for (u32 j = 0; j < c; j++) {
        in.push(fl ? zeroVec : j ? ident(r)
                                 : r.acc);
        ph.push(make(b, Op::Phi, isVecTy(r.acc->ty) ? lane : r.acc->ty));
        acc.push(ph.back());
      }
    }
    // fixed width: the induction variables for each copy, copy j < c at j
    // steps from the start, the others c steps after copy j - c
    Vec<Inst*> din, dph, mul, val;
    for (Ind& d : inds) {
      din.push(d.cur);
      dph.push(mkV(b, Op::Phi));
      mul.push(nullptr);
      mul.push(d.step);
      for (u32 j = 2; j <= c; j++)
        mul.push(mkV(G, Op::VSplat, k(G, (i64)((u64)coef[d.x->id] * (lanes * j)))));
    }
    if (copies) {
      vl = whole ? vlen(b) : k(b, lanes);
      u32 nstores = 0, batch = copies;
      bool canDefer = copies > 1 && !hasDep() && !groups.n && !ralOk;
      if (canDefer) {
        for (u32 j = 0; j < mem.n && canDefer; j++) {
          if (mem[j].op->op == Op::Store) {
            if (slast[j] == ~0u || slast[j] == j)
              nstores++;
            for (u32 q = 0; q < mem.n && canDefer; q++)
              if (mem[q].op->op == Op::Load && same(mem[j], mem[q]) && mem[j].disp != mem[q].disp)
                canDefer = false;
          } else if (loadAfterStore(j)) {
            canDefer = false;
          }
        }
        // Keep adjacent stores together even if holding every copy would spill.
        while (batch > 1 && regNeed + nstores * batch + 2 > U.regs)
          batch /= 2;
        canDefer = canDefer && nstores && batch > 1;
      }
      deferStores = canDefer;
      deferredStores.clear();
      for (u32 j = 0; j < copies; j++) {
        for (u32 q = 0; q < inds.n; q++) {
          Inst* v = !j ? dph[q] : j < c ? mkV(b, Op::Add, dph[q], mul[q * (c + 1) + j])
                                        : mkV(b, Op::Add, val[(j - c) * inds.n + q], mul[q * (c + 1) + c]);
          val.push(v);
          vmap[inds[q].x->id] = v;
        }
        for (u32 q = 0; q < reds.n; q++)
          reds[q].acc = acc[q * c + j % c];
        body(b, idx, (i64)j * lanes, vl);
        if (deferStores && (j + 1) % batch == 0) {
          for (Inst* st : deferredStores)
            b->insts.push(st);
          deferredStores.clear();
        }
        for (u32 q = 0; q < reds.n; q++)
          acc[q * c + j % c] = reds[q].acc;
      }
      deferStores = false;
      for (u32 q = 0; q < inds.n; q++)
        inds[q].cur = mkV(b, Op::Add, val[(copies - c) * inds.n + q], mul[q * (c + 1) + c]);
    } else {
      for (u32 q = 0; q < reds.n; q++)
        reds[q].acc = acc[q];
      for (u32 q = 0; q < inds.n; q++)
        inds[q].cur = dph[q];
      Inst* end = tail ? mkW(b, Op::Sub, use(n, b), k(b, tail)) : use(n, b);
      vl = mkW(b, Op::VLen, make(b, Op::Sub, IT_W, end, vi));
      vl->imm = S;
      body(b, vi, 0, vl);
      for (u32 q = 0; q < reds.n; q++)
        acc[q] = reds[q].acc;
    }
    Inst* vi1 = mkW(b, Op::Add, idx, whole ? lv : copies ? k(b, step)
                                              : adv      ? adv
                                                         : vl);
    if (counted)
      ki1 = mkW(b, Op::Add, ki, k(b, 1));
    // Strip-mined narrow sums: single-branch inner loop, flush once per outer chunk.
    Vec<Inst*> wout;
    bool wred = whole && !fl && hasDep();
    if (fl) {
      Block* F = block();
      if (counted) {
        condbr(b, mkW(b, Op::LtU, ki1, ktrips), b, F);
        addArg(ki, zero);
        addArg(ki, ki1);
      } else if (end)
        condbr(b, mkW(b, Op::Ne, vi1, chunkEnd), b, F);
      else
        condbr(b, mkW(b, cmp->op, vi1, chunkEnd), b, F);
      auto flushAcc = [&](Block* fb, Inst* w, u32 q, Inst* vlen) {
        if (flCombine) {
          Vec<Inst*> ts;
          for (u32 j = 0; j < c; j++)
            ts.push(acc[q * c + j]);
          for (u32 w2 = 1; w2 < c; w2 *= 2)
            for (u32 j = 0; j + w2 < c; j += 2 * w2)
              ts[j] = mkV(fb, Op::Add, ts[j], ts[j + w2]);
          return mkW(fb, Op::Add, w, whole ? sum(fb, ts[0], vlen) : this->lanes(fb, ts[0], Op::Add));
        }
        Vec<Inst*> rs;
        for (u32 j = 0; j < c; j++)
          rs.push(whole ? sum(fb, acc[q * c + j], vlen) : this->lanes(fb, acc[q * c + j], Op::Add));
        for (u32 w2 = 1; w2 < c; w2 *= 2)
          for (u32 j = 0; j + w2 < c; j += 2 * w2)
            rs[j] = mkW(fb, Op::Add, rs[j], rs[j + w2]);
        return mkW(fb, Op::Add, w, rs[0]);
      };
      for (u32 q = 0; q < reds.n; q++) {
        Inst* wf = flushAcc(F, owph[q], q, whole ? lv : vl);
        wout.push(wf);
        addArg(owph[q], reds[q].wide);
        addArg(owph[q], wf);
      }
      if (counted) {
        condbr(F, mkW(F, Op::LtU, chunkK, trips), outer, exit);
        addArg(oki, zero);
        addArg(oki, chunkK);
      } else if (end)
        condbr(F, mkW(F, Op::Ne, vi1, end), outer, exit);
      else
        condbr(F, mkW(F, cmp->op, vi1, wend), outer, exit);
      addArg(ovi, i);
      addArg(ovi, vi1);
      addArg(vi, ovi);
      addArg(vi, vi1);
      u32 si = 0;
      for (Stream& s : streams)
        if (s.live && s.carry) {
          addArg(osphi[si], s.init);
          addArg(osphi[si], s.prev);
          addArg(s.phi, osphi[si]);
          addArg(s.phi, s.prev);
          si++;
        }
    } else {
      Block* lxit = wred ? block() : exit;
      if (counted) {
        condbr(b, mkW(b, Op::LtU, ki1, trips), b, lxit);
        addArg(ki, zero);
        addArg(ki, ki1);
      } else if (end)
        condbr(b, mkW(b, Op::Ne, vi1, end), b, lxit);
      else if (wend)
        condbr(b, mkW(b, cmp->op, vi1, wend), b, lxit);
      else
        condbr(b, fits(b, vi1, step, true), b, lxit);
      addArg(vi, i);
      addArg(vi, vi1);
      for (Stream& s : streams)
        if (s.live && s.carry) {
          addArg(s.phi, s.init);
          addArg(s.phi, s.prev);
        }
      if (wred) {
        wout.resize(reds.n);
        Inst* total = mkW(lxit, Op::Sub, vi1, i);
        for (u32 q = 0; q < reds.n; q++) {
          Red& r = reds[q];
          if (r.dep == ~0u)
            continue;
          Inst* sp = mkW(lxit, Op::VRed, acc[q], lv);
          sp->imm = (i64)Op::Add;
          Inst* w0 = r.pre ? mkW(lxit, Op::Sub, lv, k(lxit, 1)) : lv;
          Inst* w = mkV(lxit, Op::Sub, make(lxit, Op::VSplat, lane, w0), make(lxit, Op::VIota, lane, k(lxit, 0), lv));
          Inst* sw = mkW(lxit, Op::VRed, make(lxit, Op::Mul, lane, acc[r.dep], w), lv);
          sw->imm = (i64)Op::Add;
          Inst* ta = mkW(lxit, Op::Mul, total, reds[r.dep].wide);
          Inst* tp = mkW(lxit, Op::Mul, sp, lv);
          wout[q] = mkW(lxit, Op::Add, make(lxit, Op::Add, IT_W, r.wide, ta), make(lxit, Op::Add, IT_W, tp, sw));
        }
        for (u32 q = 0; q < reds.n; q++) {
          Red& r = reds[q];
          if (r.dep != ~0u)
            continue;
          u8 ty = isFloat(r) ? r.phi->ty : (u8)IT_W;
          Inst* s = make(lxit, Op::VRed, ty, acc[q], lv);
          s->imm = (i64)comb(r);
          if (r.op->op != Op::Add && r.op->op != Op::Sub && !isFloat(r) && 8 * S < M.wordBits)
            s = mkW(lxit, Op::And, s, k(lxit, (i64)((1ull << (8 * S)) - 1)));
          wout[q] = make(lxit, comb(r), ty, r.wide, s);
        }
        br(lxit, exit);
      }
    }
    Inst* e = exactEnd ? end : mkW(exit, Op::Phi, i, vi1);
    for (u32 j = 0; j < inds.n; j++) {
      if (fl) {
        addArg(odph[j], din[j]);
        addArg(odph[j], inds[j].cur);
        addArg(dph[j], odph[j]);
        addArg(dph[j], inds[j].cur);
      } else {
        addArg(dph[j], din[j]);
        addArg(dph[j], inds[j].cur);
      }
      inds[j].cur = mkV(exit, Op::Phi, din[j], inds[j].cur);
    }
    // interleaved accumulators combined after the loop (its phis first), pairwise
    Vec<Inst*> xs;
    for (u32 q = 0; q < reds.n; q++)
      for (u32 j = 0; j < c; j++) {
        Inst* o = acc[q * c + j];
        addArg(ph[q * c + j], in[q * c + j]);
        addArg(ph[q * c + j], o);
        if (!fl && !wred) {
          Inst* x = make(exit, Op::Phi, ph[q * c + j]->ty);
          addArg(x, in[q * c + j]);
          addArg(x, o);
          xs.push(x);
        }
      }
    for (u32 q = 0; (fl || wred) && q < reds.n; q++) {
      u8 ty = isFloat(reds[q]) ? reds[q].phi->ty : (u8)IT_W;
      reds[q].wide = make(exit, Op::Phi, ty, reds[q].wide, wout[q]);
      // the partial vectors after it reduce per vector onto the word
      reds[q].acc = whole ? reds[q].wide : splatK(zeroSplat, 0);
    }
    for (u32 q = 0; !fl && !wred && q < reds.n; q++) {
      Red& r = reds[q];
      for (u32 w = 1; w < c; w *= 2)
        for (u32 j = 0; j + w < c; j += 2 * w)
          xs[q * c + j] = make(exit, comb(r), xs[q * c + j]->ty, xs[q * c + j], xs[q * c + j + w]);
      r.acc = xs[q * c];
      // scalable float sums: the whole vectors' lanes onto the sum, the
      // partial vectors after it reduce per vector
      if (whole && isFloat(r)) {
        Inst* s = make(exit, Op::VRed, r.phi->ty, r.acc, lv);
        s->imm = (i64)Op::FAdd;
        r.acc = r.wide = make(exit, Op::FAdd, r.phi->ty, r.wide, s);
      }
    }
    inVecLoop = false;
    cur = exit;
    i = e;
  }

  bool hasStores() const {
    for (const Mem& m : mem)
      if (m.op->op == Op::Store)
        return true;
    return false;
  }
  // A single independent stream of outputs can overwrite its last lanes
  // with the same values. Dynamic alias checks refine this in checks().
  bool canRepeatTail() const {
    if (!U.bytes || U.align || U.partial || U.unpack || reverse || tail || groups.n || inds.n || reds.n || ivLane ||
        ralOk || mixed || isVecFloat(lane) || M.size || (M.features & FT_CLOOP) ||
        (i0->op == Op::Const && n->op == Op::Const))
      return false;
    const Mem* store = nullptr;
    for (const Mem& m : mem) {
      if (m.st != 1 || m.rev)
        return false;
      if (m.op->op == Op::Store) {
        if (store)
          return false;
        store = &m;
      }
    }
    // Avoid the extra guards and index selection for plain fills and copies.
    if (!store || mem.n == 1 || store->op->args[1]->op == Op::Load)
      return false;
    for (const Mem& m : mem)
      if (m.op->op == Op::Load && sameBase(*store, m))
        return false;
    return true;
  }
  // masked 64-byte ZMM stores stall on short tails; keep masked partial tail
  // for read-only / scalable loops
  bool usePartial() const {
    return !reverse && U.partial && (!vbytes() || (!reds.n && !(vbytes() >= 64 && hasStores() && S >= 4))) && !anyPerm();
  }
  // single half-width (256-bit YMM) epilogue step for wide AVX-512 store loops
  RIVR_NOINLINE bool useHalf() const {
    if (!(vbytes() >= 64 && !reverse && !usePartial() && hasStores() && S >= 4 && !reds.n && !anyPerm() && !streams.n && !inds.n && !tail))
      return false;
    if (vbytes() / S < 4)
      return false;
    for (const Mem& m : mem) {
      Inst* v = m.op->op == Op::Store ? m.op->args[1] : m.op;
      if (m.st != 1 || m.sz != S || laneBytes(vty(v)) != S)
        return false;
    }
    return true;
  }

  // the vector loops from G and cur (peeled: from H's counter), ending in a
  // branch to after; returns the index there, result the reductions
  RIVR_NOINLINE Inst* vectors(Block*& cur, bool pl, Block* after, Vec<Inst*>& result) {
    Inst *i = pl ? iv : use(i0, G), *iStart = i;
    openStreams(i);
    // accumulators: lanes from the identity (fixed width, narrow sums), or
    // the initial word (scalable units, which reduce each vector)
    bool dep = hasDep();
    for (Red& r : reds) {
      r.acc = U.bytes || flushAt || (isFloat(r) && M.assoc) || dep ? ident(r) : use(r.phi->args[1 - pb], G);
      r.wide = pl ? r.phi : use(r.phi->args[1 - pb], cur);
    }
    if (inds.n)
      inductions(i);
    // scalable: partial vectors per step; fixed width: two (64B) or four
    // vectors per step, then one, then a partial vector or the scalar loop
    bool fsum = false;
    for (Red& r : reds)
      fsum |= isFloat(r) && M.assoc;
    if (!U.bytes) {
      if (flushAt || fsum || dep)
        loop(cur, i, 1, i);
      loop(cur, i, 0, i);
    } else {
      bool knownTrips = false;
      u64 remTrips = 0;
      if (!pl && i0->op == Op::Const && n->op == Op::Const) {
        bool w32 = cmp->imm == 32 || M.wordBits == 32;
        if (cmp->op == Op::LtS) {
          i64 a = w32 ? (i32)i0->imm : i0->imm, b = w32 ? (i32)n->imm : n->imm;
          if (a <= b) {
            knownTrips = true;
            u64 tr = (u64)b - (u64)a;
            remTrips = tr > tail ? tr - tail : 0;
          }
        } else {
          u64 a = w32 ? (u32)i0->imm : (u64)i0->imm, b = w32 ? (u32)n->imm : (u64)n->imm;
          if (a <= b) {
            knownTrips = true;
            u64 tr = b - a;
            remTrips = tr > tail ? tr - tail : 0;
          }
        }
      }
      u32 lanes = vbytes() / S;
      bool peeled = false;
      auto emitStep = [&](u32 copies) {
        u32 step = copies * lanes;
        if (knownTrips && !streams.n && !flushAt) {
          if (remTrips < step)
            return;
          if (remTrips < 2 * (u64)step) {
            curCopies = copies;
            u32 c = copies >= inter ? inter : 1;
            Vec<Inst*> acc;
            for (Red& r : reds)
              for (u32 j = 0; j < c; j++)
                acc.push(j ? ident(r) : r.acc);
            Inst* vl = k(cur, lanes);
            for (u32 j = 0; j < copies; j++) {
              for (u32 q = 0; q < inds.n; q++)
                vmap[inds[q].x->id] = inds[q].cur;
              for (u32 q = 0; q < reds.n; q++)
                reds[q].acc = acc[q * c + j % c];
              body(cur, i, (i64)j * lanes, vl);
              for (u32 q = 0; q < reds.n; q++)
                acc[q * c + j % c] = reds[q].acc;
              for (u32 q = 0; q < inds.n; q++)
                inds[q].cur = mkV(cur, Op::Add, inds[q].cur, inds[q].step);
            }
            for (u32 q = 0; q < reds.n; q++) {
              for (u32 w = 1; w < c; w *= 2)
                for (u32 j = 0; j + w < c; j += 2 * w)
                  acc[q * c + j] = make(cur, comb(reds[q]), acc[q * c + j]->ty, acc[q * c + j], acc[q * c + j + w]);
              reds[q].acc = acc[q * c];
            }
            i = mkW(cur, Op::Add, i, k(cur, step));
            remTrips -= step;
            return;
          }
          remTrips %= step;
        }
        loop(cur, i, copies, peeled ? i : iStart);
      };
      auto once = [&](u32 step) {
        Block *t = block(), *exit = block();
        condbr(cur, fits(cur, i, step, true), t, exit);
        curCopies = 0;
        body(t, i, 0, k(t, step));
        Inst* ni = mkW(t, Op::Add, i, k(t, step));
        br(t, exit);
        Inst* e = mkW(exit, Op::Phi);
        addArg(e, i);
        addArg(e, ni);
        i = e;
        cur = exit;
      };
      u32 unroll = vbytes() >= 64 && !reds.n ? 2 : 4;
      if (useHalf() && !nested && !pl && !knownTrips) {
        u32 sm = ~0u;
        for (u32 j = 0; j < mem.n; j++)
          if (mem[j].op->op == Op::Store) {
            sm = j;
            break;
          }
        if (sm != ~0u) {
          Block *t = block(), *exit = block();
          Inst* a = addr(cur, mem[sm], i);
          Inst* half = mkW(cur, Op::Eq, make(cur, Op::And, IT_W, a, k(cur, vbytes() - 1)), k(cur, vbytes() / 2));
          Inst* cond = mkW(cur, Op::And, fits(cur, i, lanes / 2, true), half);
          condbr(cur, cond, t, exit);
          curCopies = 0;
          body(t, i, 0, k(t, lanes / 2));
          Inst* ni = mkW(t, Op::Add, i, k(t, lanes / 2));
          br(t, exit);
          Inst* e = mkW(exit, Op::Phi);
          addArg(e, i);
          addArg(e, ni);
          i = e;
          cur = exit;
          peeled = true;
        }
      }
      emitStep(unroll);
      if (cleanup) {
        condbr(cur, mkW(cur, Op::Ne, i, use(n, cur)), cleanup, X);
        cur = cleanup;
      }
      if (!knownTrips && unroll == 2 && !reds.n && !streams.n && !inds.n && !tail)
        once(lanes);
      else
        emitStep(1);
      if (usePartial()) {
        if (!knownTrips || remTrips) {
          Block *t = block(), *exit = block();
          condbr(cur, fits(cur, i, 0), t, exit);
          Inst* end = tail ? mkW(t, Op::Sub, use(n, t), k(t, tail)) : use(n, t);
          Inst* vl = mkW(t, Op::VLen, make(t, Op::Sub, IT_W, end, i));
          vl->imm = S;
          vl->aux = 1;  // rem < lanes guaranteed after the 1x loop
          for (Ind& d : inds)
            vmap[d.x->id] = d.cur;
          curCopies = 0;
          body(t, i, 0, vl);
          br(t, exit);
          cur = exit;
          // with a tail or live-out counter, track the end index past the partial vector
          if (tail || ivOut) {
            Inst* e = mkW(exit, Op::Phi);
            addArg(e, i);
            addArg(e, end);
            i = e;
          }
        }
      } else if (useHalf()) {
        if (!knownTrips || remTrips >= lanes / 2)
          once(lanes / 2);
      }
    }
    // reductions combine the lanes and the initial value there
    Inst* total = nullptr;
    for (Red& r : reds) {
      Inst* v = r.acc;
      if (U.bytes) {
        if (r.dep != ~0u) {
          if (!total)
            total = mkW(cur, Op::Sub, i, iStart);
          Inst* sp = lanes(cur, r.acc, Op::Add, false);
          Inst* sw = weightedLanes(cur, reds[r.dep].acc, r.pre);
          Inst* ta = mkW(cur, Op::Mul, total, reds[r.dep].wide);
          Inst* tp = mkW(cur, Op::Mul, sp, k(cur, vbytes() / S));
          v = mkW(cur, Op::Add, make(cur, Op::Add, IT_W, r.wide, ta), make(cur, Op::Add, IT_W, tp, sw));
        } else if (flushAt) {
          v = r.wide;
        } else {
          v = dotOnly() ? r.acc : lanes(cur, r);
          if (!isFloat(r) || r.wide->op != Op::Const || r.wide->imm)
            v = make(cur, comb(r), isFloat(r) ? r.phi->ty : (u8)IT_W, r.wide, v);
        }
      }
      if (r.ext) {
        v = mkW(cur, r.ext->op, v);
        v->imm = r.ext->imm;
      }
      result.push(v);
    }
    br(cur, after);
    return i;
  }

  RIVR_NOINLINE void transform() {
    loc = H->term()->loc;
    preheader();
    pb = H->preds[0] == L ? 0 : 1;
    P = H->preds[1 - pb];
    i0 = iv->args[1 - pb];
    if (headerHoist.n) {
      for (u32 j = 0; j < H->insts.n;) {
        Inst* x = H->insts[j];
        if (!isHoisted(x)) {
          j++;
          continue;
        }
        H->insts.erase(j);
        P->insts.insert(P->insts.n - 1, x);
        x->bb = P;
      }
      headerHoist.clear();
    }
    vmap.resize(f->nextId);
    whole.resize(mem.n);
    splats.resize(f->nextId);
    masks.resize(f->nextId);
    inG.resize(f->nextId);
    bmask.resize(R.n);
    emask.resize(eoff.back());
    sval.resize(mem.n);
    // Keep a shared exit when there are no runtime alias checks to bypass.
    bool repeat = canRepeatTail();
    if (repeat && nchecks && !ivOut)
      cleanup = block();
    bool halfExact = !tail && useHalf() && rolled % (vbytes() / S / 2) == 0;
    bool phis = false;
    for (Inst* x : X->insts)
      phis |= !x->dead && x->op == Op::Phi;
    if ((cleanup || usePartial() || halfExact) && (X->preds.n != 1 || phis)) {
      Vec<u32> ks;
      for (u32 k = 0; k < X->preds.n; k++)
        if (X->preds[k] == H)
          ks.push(k);
      X = splitEdges(M, f, X, ks, nullptr, loc);
    }
    // constants of the loop used after it: the vector loops may leave past
    // H, so they move to the preheader, which dominates every exit
    for (u32 q = 0; q <= R.n; q++) {
      Block* b = q ? R[q - 1] : H;
      for (u32 j = 0; j < b->insts.n;) {
        Inst* x = b->insts[j];
        bool out = false;
        if (!x->dead && constLike(x))
          for (Inst* u : x->users)
            out |= !dbg(u) && !inLoop(u);
        if (!out) {
          j++;
          continue;
        }
        b->insts.erase(j);
        P->insts.insert(P->insts.n - 1, x);
        x->bb = P;
      }
    }
    G = block();
    Vec<Inst*> unsafe;
    Inst* minEnd = nullptr;
    if (repeat) {
      // Test the first vector's last index in the entry guard when it cannot wrap.
      u32 lanes = vbytes() / S;
      i64 max = INT64_MAX >> (64 - M.wordBits);
      if (nchecks && cmp->op == Op::LtS && !cmp->imm && i0->op == Op::Const && i0->imm <= max - (lanes - 1))
        minEnd = k(G, i0->imm + (lanes - 1));
      Block* b = cleanup ? cleanup : G;
      repeatTail = minEnd ? k(b, 1) : fits(b, use(i0, b), lanes, true);
    }
    checks(true, unsafe);
    Block *cur = block(), *start = cur, *GC = G;
    // peeling: the vector loops start where H's counter reached an aligned
    // address, their splats in a block of their own, not live in H's loop;
    // when i0 <= n is not yet known, GC checks it before entering G's splats
    bool pl = peel != ~0u;
    bool known = i0->op == Op::Const && i0->imm == 0 && cmp->op == Op::LtU;
    bool ordered = pl || known;
    if (pl || !ordered)
      G = block();
    // the scalar loop finishes fixed width loops, partial vectors / exact tails the others
    Block* after = (usePartial() && !tail) || (halfExact && !pl) ? X : H;
    Vec<Inst*> result;
    Inst* i = vectors(cur, pl, after, result);
    // alignOpt: arrays not congruent run unaligned vector loops (from GU)
    // instead of the scalar loop; they need the scalar loop after them.
    // Realignment: peeled vector loops that realign the loads (ra)
    Block* GU = nullptr;
    Inst* ui = nullptr;
    Vec<Inst*> uresult;
    bool ra = pl && ralOk && unsafe.n > nld && after == H;
    bool alt = ra || (pl && U.alignOpt && unsafe.n > nov && after == H);
    if (alt) {
      Block *GA = G, *us = block(), *uc = us;
      vmap.fill(nullptr);
      splats.fill(nullptr);
      inG.fill(nullptr);
      signSplat = zeroSplat = oneSplat = nullptr;
      dotSign = nullptr;
      for (Group& g : groups)
        g.dotVec = g.dotOffVec = nullptr;
      for (auto& row : fieldMask)
        for (Inst*& m : row)
          m = nullptr;
      ctlInst.fill(nullptr);
      for (Ind& d : inds)
        d.step = nullptr;
      unal = !ra;
      ral = ra;
      G = GU = block();
      ui = vectors(uc, ra, after, uresult);
      unal = ral = false;
      streams.clear();
      br(GU, us);
      G = GA;
    }

    // the guard enters the vector loops, or the scalar one if a check fails
    Inst* pt = P->term();
    for (u32 j = 0; j < countof(pt->tgt); j++)
      if (pt->tgt[j] == H)
        pt->tgt[j] = GC;
    for (Block*& s : P->succs)
      if (s == H)
        s = GC;
    GC->preds.push(P);
    for (Block*& p : H->preds)
      if (p == P)
        p = GC;
    GC->succs.push(H);
    // ra: the loads' alignment checks (soft) choose between the peeled loops
    Inst *any = nullptr, *soft = nullptr;
    for (u32 j = 0; j < unsafe.n; j++) {
      Inst*& a = ra && j >= nld ? soft : any;
      a = a ? mkW(GC, Op::Or, a, unsafe[j]) : unsafe[j];
    }
    if (pl) {
      // peeling for alignment (Bik, Girkar, Grey and Tian, IJPP 2002; GCC,
      // LLVM): H enters the vector loops at an aligned mem[peel], never after a failed check
      Inst* want = any ? mkW(GC, Op::Mul, any, k(GC, U.align)) : k(GC, 0);
      // not congruent but free of overlap (alt): the unaligned vector loops
      Inst *ov = nullptr, *na = nullptr;
      for (u32 j = 0; alt && !ra && j < unsafe.n; j++) {
        Inst*& a = j < nov ? ov : na;
        a = a ? mkW(GC, Op::Or, a, unsafe[j]) : unsafe[j];
      }
      if (ov)
        na = mkW(GC, Op::And, na, make(GC, Op::Xor, IT_W, ov, k(GC, 1)));
      if (na && !known)
        na = mkW(GC, Op::And, na, make(GC, cmp->op, IT_W, use(i0, GC), use(n, GC)));
      Inst* gb = make(GC, na ? Op::CondBr : Op::Br, IT_VOID, na);
      gb->tgt[0] = na ? GU : H;
      if (na) {
        gb->tgt[1] = H;
        GC->succs.insert(0, GU);
        GU->preds.push(GC);
      }
      br(G, start);
      Block *H2 = block(), *D = block();
      u32 p = 0;
      while (p < H->insts.n && H->insts[p]->op == Op::Phi)
        p++;
      for (u32 j = p; j < H->insts.n; j++) {
        H->insts[j]->bb = H2;
        H2->insts.push(H->insts[j]);
      }
      while (H->insts.n > p)
        H->insts.pop();
      for (Block* s : H->succs) {
        H2->succs.push(s);
        for (Block*& q : s->preds)
          if (q == H)
            q = H2;
      }
      H->succs.clear();
      Inst* m = mkW(H, Op::And, addr(H, mem[peel], iv), k(H, U.align - 1));
      condbr(H, mkW(H, Op::Eq, m, want), D, H2);
      Block* Q = ra ? block() : G;
      condbr(D, fits(D, iv, vbytes() / S), Q, H2);
      if (ra)
        condbr(Q, soft, GU, G);
    } else if (!ordered) {
      Inst* lt = mkW(GC, cmp->op, minEnd ? minEnd : use(i0, GC), use(n, GC));
      if (any) {
        any = mkW(GC, Op::Or, any, make(GC, Op::Xor, IT_W, lt, k(GC, 1)));
        Inst* gb = make(GC, Op::CondBr, IT_VOID, any);
        gb->tgt[0] = H;
        gb->tgt[1] = G;
        gb->aux = 1 + 50;
        GC->succs.push(G);
      } else {
        Inst* gb = make(GC, Op::CondBr, IT_VOID, lt);
        gb->tgt[0] = G;
        gb->tgt[1] = H;
        GC->succs.insert(0, G);
      }
      G->preds.push(GC);
      br(G, start);
    } else if (any) {
      Inst* gb = make(G, Op::CondBr, IT_VOID, any);
      gb->tgt[0] = H;
      gb->tgt[1] = start;
      gb->aux = 1 + 50;
      G->succs.push(start);
      start->preds.push(G);
    } else {
      removeEdge(f, G, H);
      br(G, start);
    }
    // the scalar remainder continues from the vector loops' index and
    // reductions; past the loop, a reduction's users take it from both ways
    if (after == H) {
      H->rem = true;
      for (Block* b : R)
        b->rem = true;
      addArg(iv, i);
      for (u32 j = 0; j < reds.n; j++)
        addArg(reds[j].phi, result[j]);
      if (alt) {
        addArg(iv, ui);
        for (u32 j = 0; j < reds.n; j++)
          addArg(reds[j].phi, uresult[j]);
      }
      return;
    }
    auto wireOut = [&](Inst* r, Inst* val) {
      Vec<Inst*> out;
      bool realOut = false;
      for (Inst* u : r->users)
        if (!inLoop(u)) {
          realOut |= u->op != Op::DbgValue;
          out.push(u);
        }
      if (!realOut) {
        for (Inst* u : out)
          clearDbg(u);
        return;
      }
      Inst* p = make(X, Op::Phi, r->ty);
      X->insts.pop();
      X->insts.insert(0, p);
      for (Block* q : X->preds)
        addArg(p, q == cur ? val : r);
      for (Inst* u : out)
        for (Inst*& a : u->args)
          if (a == r) {
            a = p;
            removeUser(r, u);
            p->users.push(u);
          }
    };
    for (u32 j = 0; j < reds.n; j++)
      wireOut(reds[j].phi, result[j]);
    if (ivOut)
      wireOut(iv, i);
  }
};

// A search loop whose iterations leave on conditions, like
//   while a[i] != 0 && a[i] == b[i] { i += 1 }
// a chain of blocks that each exit on a condition, with loads of base +
// i * S, lane operations, equality compares and bounds i < n: a vector loop
// goes ahead of it while every lane of every condition continues; at a
// lane that stops, the original loop runs from that lane's index and
// leaves; where a vector is not safe it runs one iteration and returns.
// The original loop also runs the first iteration, so all loads of the
// previous index happened (or were read by a vector): vector loads within
// the page of that element cannot fault where the scalar loop does not.
// Lanes past the exit only read memory of a page already read. Partial
// units with first-faulting loads (SVE ldff1, RVV vle*ff) need that only
// for the first lane; the vector covers the lanes all loads read. Their
// vector attempts cost more (words from lanes): scalar steps first (rent).
struct EarlyExit : VecBase {
  Vec<Block*> chain;
  Vec<u8> in;
  Inst* bound = nullptr;
  struct Mem {
    Inst* op;
    Inst* base;
    i64 disp;
  };
  Vec<Mem> mem;
  Vec<Inst*> inP;
  static const u32 PAGE = 4096;  // the smallest page of every target

  bool ff;  // first-faulting loads: lane 0 safe is enough
  EarlyExit(IRModule& m, IRFunc* fn) : VecBase(m, fn), ff(m.vec.partial && m.vec.ff) {}

  bool inLoop(Inst* x) override { return x->bb->id < in.n && in[x->bb->id]; }
  bool invariant(Inst* x) { return !inLoop(x) || constLike(x); }

  RIVR_NOINLINE bool address(Inst* a, Inst*& base, i64& disp) {
    disp = 0;
    stripDisp(a, disp);
    if (a->op != Op::Add || !inLoop(a))
      return false;
    for (u32 k = 0; k < 2; k++) {
      Inst *t = a->args[k], *b = a->args[1 - k];
      bool idx = S == 1 ? t == iv
                        : t->op == Op::Shl && t->args[0] == iv && isC(t->args[1]) && (u64)t->args[1]->imm < 64 &&
                              (1ull << t->args[1]->imm) == S;
      if (!idx || !invariant(b))
        continue;
      role[a->id] = 2;
      if (t != iv)
        role[t->id] = 2;
      base = b;
      return true;
    }
    return false;
  }

  RIVR_NOINLINE bool laneOp(Inst* x) {
    u32 c = caps();
    switch (x->op) {
    case Op::Add:
    case Op::Sub:
    case Op::Neg: return x->ty == IT_W && (c & VC_ADD);
    case Op::And:
    case Op::Or:
    case Op::Xor:
    case Op::Not: return x->ty == IT_W && (c & VC_LOGIC);
    case Op::Eq:
    case Op::Ne: return cmpFits(x) && (c & VC_CMP) && (c & VC_LOGIC);
    case Op::LtS:
    case Op::LeS:
    case Op::LtU:
    case Op::LeU: return cmpFits(x) && (c & VC_LT) && (c & VC_LOGIC);
    case Op::SExt:
    case Op::ZExt: return x->imm >= 8 * S;
    default: return false;
    }
  }
  bool laneValue(Inst* x) { return inLoop(x) && (role[x->id] == 1 || x->op == Op::Load); }
  bool operand(Inst* x) { return laneValue(x) || (invariant(x) && !role[x->id] && x != iv); }

  RIVR_NOINLINE bool analyze(Block* h, const Vec<i32>& domOrder, const Vec<i32>& domIdom) {
    if ((U.align && !U.alignOpt) || (!ff && !U.bytes))
      return false;
    CountedLoop cl;
    if (!irMatchSingleLatch(h, domOrder, domIdom, cl, false) || cl.L == h)
      return false;
    H = cl.H;
    L = cl.L;
    Vec<Block*> loopBlocks;
    irLoopBody(f, H, L, in, &loopBlocks);
    if (loopBlocks.n > 9)
      return false;
    for (Block* p : H->preds)
      if (p != L && in[p->id])
        return false;
    // a chain from H to L, each block leaving the loop or going on
    for (Block* b = H;;) {
      if (chain.n > 8)
        return false;
      chain.push(b);
      Inst* t = b->term();
      if (!t)
        return false;
      if (b == L) {
        if (t->op != Op::Br || t->tgt[0] != H)
          return false;
        break;
      }
      if (t->op != Op::CondBr)
        return false;
      u32 k = in[t->tgt[0]->id] ? 0 : 1;
      Block* next = t->tgt[k];
      if (!in[next->id] || in[t->tgt[1 - k]->id] || next == H || next->preds.n != 1)
        return false;
      b = next;
    }
    if (loopBlocks.n != chain.n)
      return false;
    for (Inst* x : H->insts) {
      if (x->dead || x->op != Op::Phi)
        continue;
      if (iv || x->ty != IT_W)
        return false;
      iv = x;
    }
    if (!iv)
      return false;
    inc = iv->args[cl.lk];
    i64 stride = 0;
    if (!inLoop(inc) || !irMatchConstStep(inc, iv, stride) || stride != 1)
      return false;
    role.assign(f->nextId, 0);
    role[inc->id] = 3;
    // loads fix the lane size
    for (Block* b : chain)
      for (Inst* x : b->insts) {
        if (x->dead)
          continue;
        if (x->op == Op::Phi && x != iv)
          return false;
        if (x->op == Op::Store || isCall(x->op) || x->op == Op::Syscall || x->op == Op::Asm || isMemOp(x->op) || x->op == Op::VLoad || x->op == Op::VStore)
          return false;
        if (x->op != Op::Load)
          continue;
        if (x->vol)
          return false;
        if (x->ty != IT_W || x->size > M.wordBits / 8 || (S && x->size != S))
          return false;
        S = x->size;
        lane = S == 1 ? (u8)IT_V8 : S == 2 ? (u8)IT_V16
                                : S == 4   ? (u8)IT_V32
                                           : (u8)IT_V64;
        if ((U.bytes && U.bytes < 2 * S) || !(caps() & VC_CMP))
          return false;
        Mem a{x, nullptr, 0};
        if (!address(x->args[0], a.base, a.disp))
          return false;
        u64 vw = U.bytes ? U.bytes : 16u;
        if (a.base->op == Op::Global && M.globals[(u32)a.base->imm].sect == Global::RODATA && a.disp >= 0 &&
            (u64)a.disp + vw > M.globals[(u32)a.base->imm].data.n)
          return false;
        if (a.base->op == Op::Slot && a.disp >= 0 && (u64)a.disp + vw > f->slots[(u32)a.base->imm].size)
          return false;
        mem.push(a);
      }
    if (!mem.n)
      return false;
    for (Block* b : chain)
      for (Inst* x : b->insts) {
        if (x->dead || x == iv || role[x->id] || x->op == Op::DbgValue || constLike(x) || x->op == Op::Load)
          continue;
        if (x == b->term())
          continue;
        // i < n against an invariant n: a bound, checked for the whole vector
        // first-faulting units take the lanes below one bound
        if ((x->op == Op::LtS || x->op == Op::LtU) && x->args[0] == iv && invariant(x->args[1])) {
          if (ff && bound)
            return false;
          bound = x;
          role[x->id] = 4;
          continue;
        }
        if (!laneOp(x))
          return false;
        role[x->id] = 1;
      }
    // operands within roles; conditions are compares or bounds
    bool hasCond = false;
    for (Block* b : chain)
      for (Inst* x : b->insts) {
        if (x->dead || x->op == Op::DbgValue)
          continue;
        if (role[x->id] == 1)
          for (Inst* a : x->args)
            if (!operand(a))
              return false;
        for (Inst* u : x->users) {
          if (u->op == Op::DbgValue || !inLoop(u))
            continue;
          if (x == iv) {
            if (u != inc && role[u->id] != 2 && role[u->id] != 4)
              return false;
            continue;
          }
          if (role[x->id] == 2 && u->op != Op::Load && role[u->id] != 2)
            return false;
          if ((role[x->id] == 1 || x->op == Op::Load) && role[u->id] != 1 && u->op != Op::CondBr)
            return false;
          if (role[x->id] == 4 && u->op != Op::CondBr)
            return false;
        }
        if (x->op == Op::CondBr) {
          Inst* c = x->args[0];
          if (!inLoop(c) || (role[c->id] != 4 && !(isCmp(c->op) && role[c->id] == 1)))
            return false;
          if (role[c->id] == 4 && !in[x->tgt[0]->id])
            return false;
          if (role[c->id] == 1)
            hasCond = true;
        }
      }
    if (!hasCond)
      return false;
    // vector registers: the peak of lane values live in body order (the
    // loads first with first-faulting loads), the splats throughout, the continue
    // mask and two temporaries
    Vec<Inst*> order;
    for (u32 pass = ff ? 0 : 1; pass < 2; pass++)
      for (Block* b : chain)
        for (Inst* x : b->insts)
          if (!x->dead && x->op != Op::DbgValue && (!ff || (x->op == Op::Load) == !pass))
            order.push(x);
    Vec<u32> last;
    last.resize(f->nextId);
    Vec<u8> inv;
    inv.resize(f->nextId);
    u32 nsplat = 0, live = 0, peak = 0;
    bool needSign = false;
    for (u32 j = 0; j < order.n; j++) {
      Inst* x = order[j];
      if (role[x->id] == 1 && (x->op == Op::LtU || x->op == Op::LeU))
        needSign = true;
      for (Inst* y : x->args) {
        if (laneValue(y))
          last[y->id] = j;
        else if (role[x->id] == 1 && !inv[y->id]) {
          inv[y->id] = 1;
          nsplat++;
        }
      }
    }
    nsplat += needSign;
    for (u32 j = 0; j < order.n; j++) {
      Inst* x = order[j];
      if (laneValue(x))
        live++;
      if (live > peak)
        peak = live;
      for (Inst* y : x->args)
        if (laneValue(y) && last[y->id] == j) {
          live--;
          last[y->id] = ~0u;
        }
    }
    return peak + nsplat + 3 <= U.regs && !recentlyStored();
  }

  // the slot or global an address points into, else its base
  RIVR_NOINLINE static Inst* root(Inst* a, bool& object) {
    for (u32 d = 0; d < 16 && a->op == Op::Add; d++) {
      if (a->args[1]->op == Op::Slot || a->args[1]->op == Op::Global) {
        a = a->args[1];
        break;
      }
      a = a->args[0];
    }
    object = a->op == Op::Slot || a->op == Op::Global;
    return a;
  }
  // A store narrower than a vector into an array the loop reads, among the
  // instructions just before the loop (on its dominator path): its data is
  // likely still in the store buffer, and a vector load spanning several
  // such stores cannot take it from there (no store to load forwarding) but
  // waits for them, while each scalar load lies within one store.
  RIVR_NOINLINE bool recentlyStored() {
    const u32 WINDOW = 256;
    Vec<Block*> rpo;
    Vec<i32> order, idom;
    dominatorTree(f, rpo, order, idom);
    u32 seen = 0;
    for (Block* b = f->blocks[(u32)idom[H->id]];; b = f->blocks[(u32)idom[b->id]]) {
      for (u32 j = b->insts.n; j-- > 0 && seen < WINDOW;) {
        Inst* s = b->insts[j];
        if (s->dead || s->op == Op::DbgValue)
          continue;
        seen++;
        if ((s->op != Op::Store && s->op != Op::VStore) || (s->op == Op::Store && s->size >= (U.bytes ? U.bytes : 16u)))
          continue;
        bool so, mo;
        Inst* rs = root(s->args[0], so);
        for (const Mem& m : mem) {
          Inst* rm = root(m.base, mo);
          if (rs == rm || (so && mo && rs->op == rm->op && rs->imm == rm->imm))
            return true;
        }
      }
      if (seen >= WINDOW || !b->id || idom[b->id] < 0)
        return false;
    }
  }

  // --- transformation ---

  // ski rental (Karlin, Manasse, Rudolph and Sleator, "Competitive snoopy
  // caching", 1988): scalar steps until they cost what a vector attempt
  // does (made's blocks but skip0..skip1), its words from lanes at the unit's xfer
  RIVR_NOINLINE u32 rent(u32 skip0, u32 skip1) {
    u32 a = 0, s = 0;
    auto count = [&](Block* b) {
      u32 c = 0;
      for (Inst* x : b->insts) {
        bool w = x->op == Op::VAll || x->op == Op::VFirst || x->op == Op::VLoaded;
        c += x->dead || constLike(x) || x->op == Op::Phi || x->op == Op::DbgValue ? 0 : w ? 1 + U.xfer
                                                                                          : 1;
      }
      return c;
    };
    for (u32 j = 0; j < made.n; j++)
      if (j < skip0 || j >= skip1)
        a += count(made[j]);
    for (Block* b : chain)
      s += count(b);
    return s ? (a + s - 1) / s : 1;
  }
  Vec<Block*> made;  // the vector loops' blocks
  RIVR_NOINLINE Block* blockAfter(Block* after) {
    Block* b = f->newBlock(true, false);
    made.push(b);
    u32 at = 0;
    while (f->blocks[at] != after)
      at++;
    f->blocks.insert(at + 1, b);
    f->cfgEpoch++;
    return b;
  }
  // an invariant in P: constants, slots and globals of the loop are copied
  RIVR_NOINLINE Inst* inv(Inst* x) {
    if (!inLoop(x))
      return x;
    if (inP[x->id])
      return inP[x->id];
    Inst* y = make(P, x->op, x->ty);
    y->imm = x->imm;
    return inP[x->id] = y;
  }
  RIVR_NOINLINE Inst* vec(Inst* x) override {
    if (laneValue(x))
      return vmap[x->id];
    if (!splats[x->id])
      splats[x->id] = mkV(P, Op::VSplat, inv(x));
    return splats[x->id];
  }
  RIVR_NOINLINE Inst* elem(Block* b, const Mem& m, Inst* idx) {
    Inst* a = mkW(b, Op::Add, inv(m.base), scaled(b, idx, S));
    return m.disp ? mkW(b, Op::Add, a, k(b, m.disp)) : a;
  }

  RIVR_NOINLINE void transform() {
    loc = H->term()->loc;
    // first-faulting units check one lane, the vector holds the lanes all loads read
    u32 lanes = ff ? 1 : U.bytes / S;
    // a preheader for the splats as the Vectorizer's
    Vec<u32> ks;
    for (u32 k = 0; k < H->preds.n; k++)
      if (H->preds[k] != L)
        ks.push(k);
    P = H->preds[ks[0]];
    if (ks.n > 1 || (P->succs.n != 1 && otherLoop(f, P, H)))
      P = splitEdges(M, f, H, ks, nullptr, loc);
    preB = P;
    vmap.resize(f->nextId);
    splats.resize(f->nextId);
    inP.resize(f->nextId);
    // fixed units: an array the scalar loop surely loads at the next index
    // (before any lane condition) is read by aligned vectors, which stay in
    // one page, without page checks; a page-checked vector ahead of them
    // continues at an aligned index (GCC peels for alignment)
    i32 al = -1;
    if (!ff)
      for (Block* b : chain) {
        for (u32 j = 0; j < mem.n && al < 0; j++)
          if (mem[j].op->bb == b)
            al = (i32)j;
        Inst* t = b->term();
        if (al >= 0 || (t->op == Op::CondBr && role[t->args[0]->id] != 4))
          break;
      }
    Block* E = blockAfter(L);
    made.clear();
    // the latch goes to the vector loop: after a vector's exit or a failed
    // check one scalar step, from the preheader the probe's (probe())
    removeEdge(f, L, H);
    L->term()->tgt[0] = E;
    edge(L, E);
    Inst* ei = mkW(E, Op::Phi);
    addArg(ei, inc);
    auto misalign = [&](Block* b, Inst* i, u32 bytes) { return mkW(b, Op::And, elem(b, mem[(u32)al], i), k(b, bytes - 1)); };
    // amortize vector-to-core transfers and loop checks across 4 vectors
    auto unrollOf = [&](bool aligned) -> u32 {
      return (U.xfer || U.earlyUnroll) && !ff && !M.size && M.level >= 2 && (al < 0 || aligned) ? 4 : 1;
    };
    // the loop from block B at index vi, continuing to phi x of block back
    auto loop = [&](Block* B, Inst* vi, bool aligned, Block* back, Inst* x, const Vec<Inst*>* lims = nullptr) {
      u32 unroll = unrollOf(aligned);
      u32 step = unroll * lanes;
      // a branch per check: bounds i < n of all lanes, then every array's
      // vector within the page of the previous element, else the scalar step
      Block* cur = B;
      auto check = [&](Inst* ok) {
        Block* next = blockAfter(cur);
        condbr(cur, ok, next, H);
        addArg(iv, vi);
        cur = next;
      };
      u32 bi = 0;
      for (Block* b : chain) {
        Inst* t = b->term();
        if (t->op != Op::CondBr || role[t->args[0]->id] != 4)
          continue;
        Inst* c = t->args[0];
        if (!in[t->tgt[0]->id])
          fatal("internal: early exit bound on false");
        if (lims) {
          Inst* le = mkW(cur, c->op == Op::LtS ? Op::LeS : Op::LeU, vi, (*lims)[bi++]);
          le->imm = c->imm;
          check(le);
          continue;
        }
        Inst* nv = inv(c->args[1]);
        Inst* lt = mkW(cur, c->op, vi, nv);
        lt->imm = c->imm;
        check(lt);
        Inst* rem = mkW(cur, Op::Sub, nv, vi);
        Inst* ge = mkW(cur, Op::LeU, k(cur, step), rem);
        ge->imm = c->imm;
        check(ge);
      }
      for (u32 j = 0; j < mem.n; j++) {
        // the first lane of a load in H is what the scalar loop loads next
        if (ff && mem[j].op->bb == H)
          continue;
        const Mem& a = mem[aligned ? (u32)al : j];
        bool seen = aligned && a.base == mem[j].base && mem[j].disp == a.disp;
        for (u32 e = 0; e < j; e++)
          seen |= mem[e].base == mem[j].base && mem[e].disp == mem[j].disp;
        if (seen)
          continue;
        Inst* prev = mkW(cur, Op::Sub, vi, k(cur, 1));
        Inst* low = mkW(cur, Op::And, elem(cur, mem[j], prev), k(cur, PAGE - 1));
        check(mkW(cur, Op::LeU, low, k(cur, (i64)PAGE - (i64)(step + 1) * S)));
      }
      // the body continues in the last check's block
      Block* VB = cur;
      Inst* got = nullptr;
      Inst* all = body(VB, vi, got);
      if (unroll == 4) {
        Inst* a1 = body(VB, mkW(VB, Op::Add, vi, k(VB, lanes)), got);
        Inst* a2 = body(VB, mkW(VB, Op::Add, vi, k(VB, 2 * lanes)), got);
        Inst* a3 = body(VB, mkW(VB, Op::Add, vi, k(VB, 3 * lanes)), got);
        u64 half = 1ull << (8 * S - 1);
        auto nonNeg = [&](Inst* m) -> Inst* {
          if (m->op == Op::LtS && m->args[0]->op == Op::VSplat && m->args[0]->args[0]->op == Op::Const &&
              m->args[0]->args[0]->imm == -1)
            return m->args[1];
          if (m->op == Op::LtU && m->args[1]->op == Op::VSplat && m->args[1]->args[0]->op == Op::Const &&
              (u64)m->args[1]->args[0]->imm == half)
            return m->args[0];
          return nullptr;
        };
        Inst *v0 = nonNeg(all), *v1 = nonNeg(a1), *v2 = nonNeg(a2), *v3 = nonNeg(a3);
        if (v0 && v1 && v2 && v3 && !all->users.n && !a1->users.n && !a2->users.n && !a3->users.n) {
          Inst* neg1 = all->op == Op::LtS ? all->args[0] : mkV(P, Op::VSplat, k(P, -1));
          Inst* o01 = mkV(VB, Op::Or, v0, v1);
          Inst* o23 = mkV(VB, Op::Or, v2, v3);
          all = mkV(VB, Op::LtS, neg1, make(VB, Op::Or, lane, o01, o23));
        } else {
          all = make(VB, Op::And, all->ty, make(VB, Op::And, all->ty, all, a1), make(VB, Op::And, all->ty, a2, a3));
        }
      }
      Inst* go = mkW(VB, Op::VAll, all);
      // down to the aligned index (at least one element on) only when continuing;
      // in an aligned loop, a continuation block lets vn coalesce into vi
      Block* VC = al >= 0 ? blockAfter(VB) : nullptr;
      Block* VNext = VC ? VC : VB;
      Inst* vn = mkW(VNext, Op::Add, vi, got ? got : k(VNext, step));
      if (VC) {
        if (!aligned) {
          Inst* m = misalign(VC, vn, U.bytes);
          vn = mkW(VC, Op::Sub, vn, S == 1 ? m : make(VC, Op::ShrL, IT_W, m, k(VC, lg(S))));
        }
        br(VC, back);
      }
      addArg(x, vn);
      // a lane that stops: the scalar step at its index leaves the loop, as
      // every lane before it continues on all conditions (no stores)
      Block* VX = blockAfter(VC ? VC : VB);
      condbr(VB, go, VC ? VC : back, VX);
      if (unroll > 1) {
        Block* curX = VX;
        for (u32 u = 0; u < unroll; u++) {
          Inst* base = u ? mkW(curX, Op::Add, vi, k(curX, u * lanes)) : vi;
          Inst* m = body(curX, base, got);
          Block* hit = u + 1 < unroll ? blockAfter(curX) : curX;
          Block* nxt = u + 1 < unroll ? blockAfter(hit) : nullptr;
          if (nxt)
            condbr(curX, mkW(curX, Op::VAll, m), nxt, hit);
          Inst* at = mkW(hit, Op::Add, base, make(hit, Op::VFirst, IT_W, m));
          br(hit, H);
          addArg(iv, at);
          curX = nxt;
        }
      } else {
        Inst* at = mkW(VX, Op::Add, vi, make(VX, Op::VFirst, IT_W, ff || U.partial ? body(VX, vi, got) : all));
        br(VX, H);
        addArg(iv, at);
      }
    };
    if (al < 0) {
      loop(E, ei, false, E, ei);
      probe(E, ei, ff || U.xfer ? rent(0, 0) : 0);
      return;
    }
    Block *VAP = blockAfter(E), *VU = blockAfter(VAP);
    u32 alignBytes = unrollOf(true) * U.bytes;
    condbr(E, mkW(E, Op::Eq, misalign(E, ei, alignBytes), k(E, 0)), VAP, VU);
    // check i < n and n - i >= step once before the aligned loop so its header
    // only compares vi against the hoisted limit lim = n - step
    Block* cur = VAP;
    u32 stepA = unrollOf(true) * lanes;
    Vec<Inst*> lims;
    for (Block* b : chain) {
      Inst* t = b->term();
      if (t->op != Op::CondBr || role[t->args[0]->id] != 4)
        continue;
      Inst* c = t->args[0];
      Inst* nv = inv(c->args[1]);
      Inst* lt = mkW(cur, c->op, ei, nv);
      lt->imm = c->imm;
      Block* next = blockAfter(cur);
      condbr(cur, lt, next, H);
      addArg(iv, ei);
      cur = next;
      Inst* rem = mkW(cur, Op::Sub, nv, ei);
      Inst* ge = mkW(cur, Op::LeU, k(cur, stepA), rem);
      ge->imm = c->imm;
      Block* next2 = blockAfter(cur);
      condbr(cur, ge, next2, H);
      addArg(iv, ei);
      cur = next2;
      lims.push(mkW(cur, Op::Sub, nv, k(cur, stepA)));
    }
    Block* VA = cur;
    Inst* vi = mkW(VA, Op::Phi);
    addArg(vi, ei);
    // an attempt runs the unaligned loop's checks, not the aligned loop
    u32 a0 = made.n;
    loop(VA, vi, true, VA, vi, &lims);
    u32 a1 = made.n;
    loop(VU, ei, false, E, ei);
    probe(E, ei, ff || U.xfer ? rent(a0, a1) : 0);
  }

  // The preheader enters a copy of the scalar chain, a loop of its own that
  // runs at most kc steps (the rent) before the vector loop E; where the
  // copy would leave, the original step at its index does instead. Without
  // a cost for words from lanes, attempts on fixed units are cheap: none
  RIVR_NOINLINE void probe(Block* E, Inst* ei, u32 kc) {
    u32 pk = 0;
    while (H->preds[pk] != P)
      pk++;
    Inst* j0 = iv->args[pk];
    if (!kc)
      return;
    Inst* lim = mkW(P, Op::Add, j0, k(P, kc));
    Vec<Block*> copy;
    for (u32 c = 0; c <= chain.n; c++)
      copy.push(f->newBlock());
    // X: where the copy would leave, the original step at the same index
    Block* X = copy.back();
    moveEdge(f, P, H, copy[0]);
    Inst* j = mkW(copy[0], Op::Phi, j0);
    Vec<Inst*> map;
    map.resize(f->nextId);
    map[iv->id] = j;
    auto mapped = [&](Inst* a) { return a->id < map.n && map[a->id] ? map[a->id] : a; };
    for (u32 c = 0; c < chain.n; c++) {
      Block *b = chain[c], *d = copy[c];
      for (Inst* x : b->insts) {
        if (x->dead || x->op == Op::Phi || x->op == Op::DbgValue || x == b->term())
          continue;
        Inst* y = make(d, x->op, x->ty);
        y->imm = x->imm;
        irCopyMeta(y, x);
        y->loc = x->loc;
        for (Inst* a : x->args)
          addArg(y, mapped(a));
        map.resize(f->nextId);
        map[x->id] = y;
      }
      if (b == L) {
        Inst* jn = mapped(inc);
        condbr(d, mkW(d, Op::LtS, jn, lim), copy[0], E);
        addArg(j, jn);
        addArg(ei, jn);
        break;
      }
      Inst* t = b->term();
      bool on = in[t->tgt[0]->id];
      condbr(d, mapped(t->args[0]), on ? copy[c + 1] : X, on ? X : copy[c + 1]);
    }
    br(X, H);
    addArg(iv, j);
  }

  // the vector body in block b for elements idx..: loads, lane operations,
  // and the and of the conditions' continue masks. First-faulting units load first
  // (first-faulting, the lanes below the bound), then work on the lanes all
  // loads read: their number is got
  RIVR_NOINLINE Inst* body(Block* VB, Inst* vi, Inst*& got) {
    bool part = ff;
    Inst* vl;
    if (part) {
      Inst* rem = bound ? mkW(VB, Op::Sub, inv(bound->args[1]), vi) : k(VB, (i64)1 << 30);
      vl = mkW(VB, Op::VLen, rem);
      vl->imm = S;
    } else {
      vl = k(VB, U.bytes / S);
    }
    Inst* all = nullptr;
    for (u32 pass = part ? 0 : 1; pass < 2; pass++) {
      if (part && pass == 1) {
        Inst* n = mkW(VB, Op::VLoaded, vl);
        n->imm = S;
        got = mkW(VB, Op::VLen, n);
        got->imm = S;
      }
      for (Block* b : chain)
        for (Inst* x : b->insts) {
          // the transformation's own instructions (the scalar steps' counter)
          // have no role: the analysis never saw them
          if (x->dead || x->id >= role.n)
            continue;
          if (x->op == Op::Load) {
            if (part && pass)
              continue;
            bool seen = false;
            for (const Mem& m : mem)
              if (m.op == x) {
                Inst* v = mkV(VB, Op::VLoad, elem(VB, m, vi), vl);
                v->size = (u8)S;
                v->aux = part;
                v->tc = x->tc;
                vmap[x->id] = v;
                seen = true;
              }
            if (!seen)
              fatal("internal: early exit load missing");
          } else if (!pass) {
            continue;
          } else if (role[x->id] == 1) {
            if (x->op == Op::SExt || x->op == Op::ZExt) {
              vmap[x->id] = vec(x->args[0]);
              continue;
            }
            if (isCmp(x->op)) {
              vmap[x->id] = emitIntCmpMask(VB, P, x, false);
              continue;
            }
            vmap[x->id] = mkV(VB, x->op, vec(x->args[0]), x->args.n > 1 ? vec(x->args[1]) : nullptr);
          } else if (x->op == Op::CondBr) {
            Inst* c = x->args[0];
            bool onTrue = in[x->tgt[0]->id];
            if (role[c->id] == 4)
              continue;
            Inst* vm = vmap[c->id];
            Inst* m = onTrue ? vm : notMask(VB, vm);
            all = all ? mkV(VB, Op::And, all, m) : m;
          }
        }
    }
    return all;
  }
};

}  // namespace

bool vectorize(IRModule& m, IRFunc* f) {
  if (!(m.features & FT_VEC) || !m.vec.regs)
    return false;
  bool anyMultiPred = false;
  for (Block* b : f->blocks)
    if (b->preds.n >= 2) {
      anyMultiPred = true;
      break;
    }
  if (!anyMultiPred)
    return false;
  ensureDominators(f);
  Vec<Block*> heads;
  auto hasBackEdge = [&](Block* h) {
    if (h->preds.n < 2)
      return false;
    if (h->id >= f->domOrder.n || f->domOrder[h->id] < 0)
      return false;
    for (Block* p : h->preds)
      if (p->id < f->domOrder.n && f->domOrder[p->id] >= 0 && irDominates(f->domIdom, h, p))
        return true;
    return false;
  };
  for (Block* b : f->blocks)
    if (hasBackEdge(b))
      heads.push(b);
  if (!heads.n)
    return false;
  Vec<u32> vis, headIdx;
  Vec<Block*> stk;
  Vec<u8> nested;
  u32 visGen = 0;
  nested.resize(heads.n);
  auto computeNested = [&]() {
    nested.fill(0);
    if (heads.n < 2)
      return;
    if (vis.n < f->blocks.n) {
      u32 old = vis.n;
      vis.resize(f->blocks.n);
      for (u32 i = old; i < vis.n; i++)
        vis[i] = 0;
    }
    headIdx.assign(f->blocks.n, ~0u);
    for (u32 hi = 0; hi < heads.n; hi++) {
      Block* h = heads[hi];
      if (h->id < headIdx.n && h->id < f->domOrder.n && f->domOrder[h->id] >= 0)
        headIdx[h->id] = hi;
    }
    for (Block* o : heads) {
      if (o->id >= f->domOrder.n || f->domOrder[o->id] < 0)
        continue;
      u32 gen = ++visGen;
      stk.clear();
      vis[o->id] = gen;
      for (Block* p : o->preds)
        if (p->id < f->domOrder.n && f->domOrder[p->id] >= 0 && irDominates(f->domIdom, o, p) && vis[p->id] != gen) {
          vis[p->id] = gen;
          stk.push(p);
        }
      while (stk.n) {
        Block* x = stk.back();
        stk.pop();
        if (x->id < headIdx.n && headIdx[x->id] != ~0u && !nested[headIdx[x->id]] && irDominates(f->domIdom, o, x))
          nested[headIdx[x->id]] = 1;
        for (Block* p : x->preds)
          if (p->id < vis.n && vis[p->id] != gen) {
            vis[p->id] = gen;
            stk.push(p);
          }
      }
    }
  };
  computeNested();
  bool any = false, dirty = false;
  for (u32 hi = 0; hi < heads.n; hi++) {
    Block* h = heads[hi];
    if (dirty) {
      ensureDominators(f);
      computeNested();
      dirty = false;
    }
    if (any && !hasBackEdge(h))
      continue;
    bool nest = nested[hi] != 0;
    Vectorizer v(m, f);
    v.nested = nest;
    if (v.analyze(h) && v.feasible() && v.profitable()) {
      v.transform();
      any = dirty = true;
      continue;
    }
    // a loop unrolled by hand, rolled up again for the vector loop
    Rerolled r;
    if (!reroll(m, f, h, r))
      continue;
    any = dirty = true;
    Vectorizer w(m, f);
    w.rolled = r.copies;
    w.nested = nest;
    if (w.analyze(r.head) && w.feasible() && w.profitable())
      w.transform();
    else
      unreroll(f, r);
  }
  // search loops on units with integer lane compares
  bool cmp = false;
  for (u32 k = 0; k <= IT_V64 - IT_V8; k++)
    cmp |= (m.vec.caps[k] & VC_CMP) != 0;
  if (cmp) {
    if (any) {
      ensureDominators(f);
      heads.clear();
      for (Block* b : f->blocks)
        if (hasBackEdge(b))
          heads.push(b);
    }
    bool earlyAny = false;
    for (Block* h : heads) {
      if (earlyAny) {
        ensureDominators(f);
        if (!hasBackEdge(h))
          continue;
      }
      EarlyExit e(m, f);
      if (e.analyze(h, f->domOrder, f->domIdom)) {
        e.transform();
        any = earlyAny = true;
      }
    }
  }
  if (any)
    irCleanup(f);
  return any;
}

namespace {

// SLP (Larsen & Amarasinghe, PLDI 2000) extends f32 vectors to their
// integer consumers. The bottom-up 2-wide f64 vectorizer below
// seeds from adjacent f64 store pairs in a basic block, builds isomorphic
// 2-lane trees (handling splats, adjacent/swapped loads, and opposite-sign
// FAdd/FSub pairs over FMul), and emits VLoad/VStore/VSplat/VPack/VSwap
// when the cost model shows net savings.
struct SLP {
  IRModule& M;
  IRFunc* f;
  Block* B = nullptr;
  Vec<u32> pos, seg;
  Vec<Inst*> segStart;
  u32 curSeg = 0;
  bool domReady = false, loopsReady = false;
  Vec<Block*> loopHdr;
  Block* curLoopHdr = nullptr;
  Vec<u8> curLoopIn;

  void ensureLoops() {
    if (loopsReady)
      return;
    loopsReady = true;
    if (!domReady) {
      ensureDominators(f);
      domReady = true;
    }
    loopHdr.assign(f->blocks.n, nullptr);
    Vec<u8> in;
    for (Block* h : f->blocks) {
      if (h->preds.n < 2 || h->id >= f->domOrder.n || f->domOrder[h->id] < 0)
        continue;
      bool any = false;
      for (Block* p : h->preds)
        if (p->id < f->domOrder.n && f->domOrder[p->id] >= 0 && irDominates(f->domIdom, h, p)) {
          if (!any) {
            in.assign(f->blocks.n, 0);
            any = true;
          }
          Vec<u8> sub;
          irLoopBody(f, h, p, sub);
          for (u32 k = 0; k < sub.n; k++)
            in[k] |= sub[k];
        }
      if (!any)
        continue;
      for (Block* b : f->blocks)
        if (in[b->id] && (!loopHdr[b->id] || irDominates(f->domIdom, loopHdr[b->id], h)))
          loopHdr[b->id] = h;
    }
  }

  using Addr = ScaledAddr;

  struct Bundle {
    Inst* v[4];
    u8 w;
    u8 vecTy;
    Inst* vec;
  };
  Vec<Bundle> bundleMap;
  u8 curScalarTy = IT_F64, curVecTy = IT_VF64, curElemBytes = 8, curW = 2;

  enum NKind : u8 { N_REUSE,
                    N_REUSE_SWAP,
                    N_SPLAT,
                    N_LOAD,
                    N_LOAD_SWAP,
                    N_OP,
                    N_ADDSUB,
                    N_PACK };
  struct Node {
    NKind k;
    Inst* v[4];
    u8 w;
    Op op = Op::Const;
    i32 left = -1, right = -1;
    Inst* reused = nullptr;
    Inst* negSrc = nullptr;
    bool sub0 = false;
    Inst* emitted = nullptr;
  };
  Vec<Node> nodes;

  SLP(IRModule& m, IRFunc* fn) : M(m), f(fn) {}

  static bool isC(Inst* x) { return x->op == Op::Const; }

  RIVR_NOINLINE void reindex() {
    pos.resize(f->nextId);
    seg.resize(f->nextId);
    segStart.clear();
    segStart.push(nullptr);
    u32 s = 0;
    for (u32 k = 0; k < B->insts.n; k++) {
      Inst* m = B->insts[k];
      pos[m->id] = k;
      seg[m->id] = s;
      if (!m->dead && (isCall(m->op) || m->op == Op::Syscall || m->op == Op::Asm || isMemOp(m->op))) {
        s++;
        segStart.push(m);
      }
    }
  }

  static bool adjacentAt(const Addr& a, const Addr& b, i64 delta) {
    return sameObject(a.base, b.base) && a.idx == b.idx && a.sh == b.sh && b.off - a.off == delta;
  }

  bool mayAlias(Inst* a, u32 szA, u8 tcA, Inst* b, u32 szB, u8 tcB) const {
    return mayAliasBlock(M, B, a, szA, tcA, b, szB, tcB);
  }

  // whether any instruction strictly between lo and hi blocks moving acc across it
  RIVR_NOINLINE bool memBlocked(u32 lo, u32 hi, Inst* acc, bool accIsStore, Inst* const* skip = nullptr, u32 nskip = 0) const {
    for (u32 k = lo + 1; k < hi; k++) {
      Inst* m = B->insts[k];
      if (m->dead)
        continue;
      bool ignored = false;
      for (u32 s = 0; s < nskip; s++)
        if (skip[s] == m) {
          ignored = true;
          break;
        }
      if (ignored)
        continue;
      if (isCall(m->op) || m->op == Op::Syscall || m->op == Op::Asm || isMemOp(m->op) || m->vol)
        return true;
      bool isSt = m->op == Op::Store || m->op == Op::VStore;
      bool isLd = m->op == Op::Load || m->op == Op::VLoad;
      if (isSt || (accIsStore && isLd)) {
        u32 msz = irAccessBytes(m);
        if (!msz || mayAlias(acc->args[0], acc->size, acc->tc, m->args[0], msz, m->tc))
          return true;
      }
    }
    return false;
  }

  RIVR_NOINLINE bool canGroupLoads(Inst* const* ls, u32 w) const {
    for (u32 k = 0; k < w; k++) {
      Inst* l = ls[k];
      if (l->op != Op::Load || l->dead || l->vol || l->ty != curScalarTy || l->size != curElemBytes || l->bb != B ||
          seg[l->id] != curSeg)
        return false;
      for (u32 j = 0; j < k; j++)
        if (ls[j] == l)
          return false;
    }
    Addr a0 = decomposeScaledAddr(ls[0]->args[0]);
    for (u32 k = 1; k < w; k++)
      if (!adjacentAt(a0, decomposeScaledAddr(ls[k]->args[0]), (i64)(k * curElemBytes)))
        return false;
    u32 firstPos = pos[ls[0]->id];
    for (u32 k = 1; k < w; k++)
      if (pos[ls[k]->id] < firstPos)
        firstPos = pos[ls[k]->id];
    if (ls[0]->args[0]->bb == B && pos[ls[0]->args[0]->id] >= firstPos)
      return false;
    for (u32 k = 0; k < w; k++)
      if (pos[ls[k]->id] > firstPos && memBlocked(firstPos, pos[ls[k]->id], ls[k], false, ls, w))
        return false;
    return true;
  }

  RIVR_NOINLINE bool canGroupStores(Inst* const* ss, u32 w) const {
    Addr a0 = decomposeScaledAddr(ss[0]->args[0]);
    for (u32 k = 1; k < w; k++)
      if (!adjacentAt(a0, decomposeScaledAddr(ss[k]->args[0]), (i64)(k * curElemBytes)))
        return false;
    u32 lastPos = pos[ss[0]->id];
    for (u32 k = 1; k < w; k++)
      if (pos[ss[k]->id] > lastPos)
        lastPos = pos[ss[k]->id];
    if (ss[0]->args[0]->bb == B && pos[ss[0]->args[0]->id] >= lastPos)
      return false;
    for (u32 k = 0; k < w; k++)
      if (pos[ss[k]->id] < lastPos && memBlocked(pos[ss[k]->id], lastPos, ss[k], true, ss, w))
        return false;
    return true;
  }

  RIVR_NOINLINE static bool sameBundle(Inst* const* a, Inst* const* b, u32 w) {
    for (u32 k = 0; k < w; k++)
      if (a[k] != b[k])
        return false;
    return true;
  }

  RIVR_NOINLINE Inst* findBundle(Inst* const* vs, u32 w) const {
    for (const Bundle& p : bundleMap)
      if (p.w == w && p.vecTy == curVecTy && p.vec->id < seg.n && seg[p.vec->id] == curSeg && sameBundle(p.v, vs, w))
        return p.vec;
    return nullptr;
  }

  RIVR_NOINLINE bool pairableOp(Op o) const {
    u32 cap = M.vec.caps[curVecTy - IT_V8];
    if (isVecFloat(curVecTy)) {
      switch (o) {
      case Op::FAdd:
      case Op::FSub: return (cap & VC_FADD) != 0;
      case Op::FMul: return (cap & VC_FMUL) != 0;
      case Op::FDiv: return (cap & VC_FDIV) != 0;
      case Op::FNeg:
      case Op::FAbs: return (cap & VC_FLOAT) != 0;
      case Op::FSqrt: return (cap & VC_FSQRT) != 0;
      case Op::FMin:
      case Op::FMax: return (cap & VC_FMIN) != 0;
      default: return false;
      }
    }
    switch (o) {
    case Op::Add:
    case Op::Sub: return (cap & VC_ADD) != 0;
    case Op::And:
    case Op::Or:
    case Op::Xor:
    case Op::Not: return (cap & VC_LOGIC) != 0;
    case Op::Mul: return (cap & VC_MUL) != 0;
    case Op::Shl: return (cap & VC_SHL) != 0;
    case Op::ShrL: return curElemBytes == M.wordBits / 8 && (cap & VC_SHRL) != 0;
    case Op::ShrA: return curElemBytes == M.wordBits / 8 && (cap & VC_SHRA) != 0;
    default: return false;
    }
  }

  static bool isUnaryOp(Op o) {
    return o == Op::FNeg || o == Op::FAbs || o == Op::FSqrt || o == Op::Not;
  }
  static bool isShiftOp(Op o) {
    return o == Op::Shl || o == Op::ShrL || o == Op::ShrA;
  }
  static bool isCommutOp(Op o) {
    return o == Op::FAdd || o == Op::FMul || o == Op::FMin || o == Op::FMax ||
           o == Op::Add || o == Op::Mul || o == Op::And || o == Op::Or || o == Op::Xor;
  }

  RIVR_NOINLINE static Node makeNode(NKind k, Inst* const* vs, u32 w, Op op = Op::Const, i32 l = -1, i32 r = -1) {
    Node n{};
    n.k = k;
    n.w = (u8)w;
    for (u32 i = 0; i < w; i++)
      n.v[i] = vs[i];
    n.op = op;
    n.left = l;
    n.right = r;
    return n;
  }

  RIVR_NOINLINE i32 build(Inst* const* vs, u32 w, u32 depth, i32& sc, i32& vc) {
    if (Inst* r = findBundle(vs, w)) {
      Node n = makeNode(N_REUSE, vs, w);
      n.reused = r;
      nodes.push(n);
      return (i32)nodes.n - 1;
    }
    if (w == 2) {
      Inst* sw[2] = {vs[1], vs[0]};
      if (Inst* r = findBundle(sw, 2)) {
        Node n = makeNode(N_REUSE_SWAP, vs, 2);
        n.reused = r;
        vc += 1;
        nodes.push(n);
        return (i32)nodes.n - 1;
      }
    }
    for (u32 k = 0; k < nodes.n; k++)
      if (nodes[k].w == w && sameBundle(nodes[k].v, vs, w))
        return (i32)k;
    bool allSame = true;
    for (u32 k = 1; k < w; k++)
      allSame &= vs[k] == vs[0];
    if (allSame) {
      vc += vs[0]->bb == B ? 1 : 0;
      nodes.push(makeNode(N_SPLAT, vs, w));
      return (i32)nodes.n - 1;
    }
    if (canGroupLoads(vs, w)) {
      // A shared load can survive alongside the vector load for its scalar users.
      for (u32 k = 0; k < w; k++)
        sc += singleUse(vs[k]) != nullptr;
      vc += 1;
      nodes.push(makeNode(N_LOAD, vs, w));
      return (i32)nodes.n - 1;
    }
    if (w == 2) {
      Inst* sw[2] = {vs[1], vs[0]};
      if (canGroupLoads(sw, 2)) {
        i32 ld = build(sw, 2, depth, sc, vc);
        Node n = makeNode(N_LOAD_SWAP, vs, 2);
        n.left = ld;
        vc += 1;
        nodes.push(n);
        return (i32)nodes.n - 1;
      }
    }
    bool allInB = true;
    for (u32 k = 0; k < w; k++)
      allInB &= vs[k]->bb == B && seg[vs[k]->id] == curSeg;
    if (depth && allInB) {
      Op op = vs[0]->op;
      bool sameOp = pairableOp(op);
      for (u32 k = 1; k < w && sameOp; k++)
        sameOp &= vs[k]->op == op;
      if (sameOp) {
        if (isUnaryOp(op)) {
          Inst* a[4];
          for (u32 k = 0; k < w; k++)
            a[k] = vs[k]->args[0];
          i32 l = build(a, w, depth - 1, sc, vc);
          sc += (i32)w;
          vc += 1;
          nodes.push(makeNode(N_OP, vs, w, op, l, -1));
          return (i32)nodes.n - 1;
        }
        if (isShiftOp(op)) {
          Inst* sh = vs[0]->args[1];
          bool ok = isC(sh) && (u64)sh->imm < curElemBytes * 8;
          for (u32 k = 1; k < w && ok; k++) {
            Inst* sk = vs[k]->args[1];
            ok &= isC(sk) && sk->imm == sh->imm;
          }
          if (ok) {
            Inst* a[4];
            for (u32 k = 0; k < w; k++)
              a[k] = vs[k]->args[0];
            i32 l = build(a, w, depth - 1, sc, vc);
            sc += (i32)w;
            vc += 1;
            Node n = makeNode(N_OP, vs, w, op, l, -1);
            n.negSrc = sh;
            nodes.push(n);
            return (i32)nodes.n - 1;
          }
        } else {
          Inst *a[4], *b[4];
          for (u32 k = 0; k < w; k++) {
            a[k] = vs[k]->args[0];
            b[k] = vs[k]->args[1];
          }
          if (isCommutOp(op)) {
            if (w == 2) {
              auto pairLd = [&](Inst* x0, Inst* x1) {
                Inst* p[2] = {x0, x1};
                Inst* q[2] = {x1, x0};
                return canGroupLoads(p, 2) || canGroupLoads(q, 2);
              };
              auto score = [&](Inst* x0, Inst* x1, Inst* y0, Inst* y1) {
                i32 s = 0;
                s += (x0 == x1) * 3 + (y0 == y1) * 3;
                s += pairLd(x0, x1) * 2 + pairLd(y0, y1) * 2;
                return s;
              };
              if (score(a[0], b[1], b[0], a[1]) > score(a[0], a[1], b[0], b[1]))
                std::swap(a[1], b[1]);
            } else {
              Addr la0 = a[0]->op == Op::Load ? decomposeScaledAddr(a[0]->args[0]) : Addr{};
              Addr lb0 = b[0]->op == Op::Load ? decomposeScaledAddr(b[0]->args[0]) : Addr{};
              auto laneScore = [&](Inst* x, Inst* ref, const Addr& refA, u32 k) {
                i32 s = 0;
                if (x == ref)
                  s += 3;
                if (x->op == Op::Load && ref->op == Op::Load &&
                    adjacentAt(refA, decomposeScaledAddr(x->args[0]), (i64)(k * curElemBytes)))
                  s += 4;
                if (x->op == ref->op && x->bb == B)
                  s += 1;
                return s;
              };
              for (u32 k = 1; k < w; k++)
                if (laneScore(b[k], a[0], la0, k) + laneScore(a[k], b[0], lb0, k) >
                    laneScore(a[k], a[0], la0, k) + laneScore(b[k], b[0], lb0, k))
                  std::swap(a[k], b[k]);
            }
          }
          i32 l = build(a, w, depth - 1, sc, vc);
          i32 r = build(b, w, depth - 1, sc, vc);
          sc += (i32)w;
          vc += 1;
          nodes.push(makeNode(N_OP, vs, w, op, l, r));
          return (i32)nodes.n - 1;
        }
      }
      // opposite-sign FAdd/FSub over FMul with a shared factor (complex multiply)
      if (w == 2 && curVecTy == IT_VF64 &&
          ((vs[0]->op == Op::FSub && vs[1]->op == Op::FAdd) || (vs[0]->op == Op::FAdd && vs[1]->op == Op::FSub))) {
        bool sub0 = vs[0]->op == Op::FSub;
        Inst *a0 = vs[0]->args[0], *b0 = vs[0]->args[1];
        Inst *a1 = vs[1]->args[0], *b1 = vs[1]->args[1];
        // try both commutations of the FAdd lane
        for (u32 flip = 0; flip < 2; flip++) {
          if (flip) {
            if (sub0)
              std::swap(a1, b1);
            else
              std::swap(a0, b0);
          }
          if (b0->op == Op::FMul && b1->op == Op::FMul && b0->bb == B && b1->bb == B) {
            Inst *c = nullptr, *z0 = nullptr, *z1 = nullptr;
            for (u32 i = 0; i < 2 && !c; i++)
              for (u32 j = 0; j < 2 && !c; j++)
                if (b0->args[i] == b1->args[j]) {
                  c = b0->args[i];
                  z0 = b0->args[1 - i];
                  z1 = b1->args[1 - j];
                }
            if (c) {
              Inst* la[2] = {a0, a1};
              Inst* ra[2] = {z0, z1};
              i32 l = build(la, 2, depth - 1, sc, vc);
              i32 r = build(ra, 2, depth - 1, sc, vc);
              sc += 4;
              vc += 2 + (c->bb == B ? 2 : 0);
              Node n = makeNode(N_ADDSUB, vs, 2, Op::FAdd, l, r);
              n.negSrc = c;
              n.sub0 = sub0;
              nodes.push(n);
              return (i32)nodes.n - 1;
            }
          }
        }
      }
    }
    bool hoisted = curLoopHdr != nullptr;
    for (u32 k = 0; k < w && hoisted; k++)
      hoisted &= vs[k]->op == Op::Const || (vs[k]->bb->id < curLoopIn.n && !curLoopIn[vs[k]->bb->id]);
    bool isInt = curScalarTy == IT_W;
    vc += w == 4 ? (hoisted ? 2 : isInt ? 10
                                        : 6)
                 : (hoisted ? 0 : isInt ? 2
                                        : 1);
    nodes.push(makeNode(N_PACK, vs, w));
    return (i32)nodes.n - 1;
  }

  RIVR_NOINLINE u32 indexOf(Inst* x) const {
    for (u32 k = 0; k < B->insts.n; k++)
      if (B->insts[k] == x)
        return k;
    return 0;
  }

  RIVR_NOINLINE Inst* newInst(Op op, u8 ty, const Loc& loc) { return f->newInst(op, ty, B, loc); }
  RIVR_NOINLINE Inst* newInst(Op op, u8 ty, const Loc& loc, Inst* a) { return f->newInst(op, ty, B, loc, a); }
  RIVR_NOINLINE Inst* newInst(Op op, u8 ty, const Loc& loc, Inst* a, Inst* b) { return f->newInst(op, ty, B, loc, a, b); }
  RIVR_NOINLINE Inst* newInst(Op op, u8 ty, const Loc& loc, Inst* a, Inst* b, Inst* c) { return f->newInst(op, ty, B, loc, a, b, c); }

  RIVR_NOINLINE void insertAfter(Inst* after, Inst* x) {
    u32 idx = 0;
    while (idx < B->insts.n && B->insts[idx]->op == Op::Phi)
      idx++;
    if (after && after->bb == B) {
      u32 p = indexOf(after) + 1;
      if (p > idx)
        idx = p;
    }
    B->insts.insert(idx, x);
  }

  void insertBefore(Inst* before, Inst* x) { B->insts.insert(indexOf(before), x); }

  RIVR_NOINLINE Inst* latest(Inst* a, Inst* b) const {
    bool inA = a && a->bb == B, inB = b && b->bb == B;
    if (!inA)
      return inB ? b : nullptr;
    if (!inB)
      return a;
    return indexOf(a) >= indexOf(b) ? a : b;
  }

  RIVR_NOINLINE Inst* latestN(Inst* const* xs, u32 n) const {
    Inst* best = nullptr;
    for (u32 k = 0; k < n; k++)
      best = latest(best, xs[k]);
    return best;
  }

  RIVR_NOINLINE Inst* afterInSeg(Inst* x) const {
    if (x && x->bb == B && x->id < seg.n && seg[x->id] == curSeg)
      return x;
    return segStart[curSeg];
  }

  RIVR_NOINLINE Inst* emit(i32 idx) {
    Node& n = nodes[(u32)idx];
    if (n.emitted)
      return n.emitted;
    Loc loc = n.v[0]->loc;
    Inst* res = nullptr;
    switch (n.k) {
    case N_REUSE: res = n.reused; break;
    case N_REUSE_SWAP:
      res = newInst(Op::VSwap, curVecTy, loc, n.reused);
      insertAfter(n.reused, res);
      break;
    case N_SPLAT:
      res = newInst(Op::VSplat, curVecTy, loc, n.v[0]);
      insertAfter(afterInSeg(n.v[0]), res);
      break;
    case N_LOAD: {
      Inst* first = n.v[0];
      u32 fp = indexOf(first);
      u8 tc = n.v[0]->tc;
      for (u32 k = 1; k < n.w; k++) {
        u32 p = indexOf(n.v[k]);
        if (p < fp) {
          fp = p;
          first = n.v[k];
        }
        if (n.v[k]->tc != tc)
          tc = TC_ANY;
      }
      Inst* cw = newInst(Op::Const, IT_W, loc);
      cw->imm = n.w;
      res = newInst(Op::VLoad, curVecTy, loc, n.v[0]->args[0], cw);
      res->size = curElemBytes;
      res->tc = tc;
      insertBefore(first, cw);
      insertBefore(first, res);
      break;
    }
    case N_LOAD_SWAP: {
      Inst* ld = emit(n.left);
      res = newInst(Op::VSwap, curVecTy, loc, ld);
      insertAfter(ld, res);
      break;
    }
    case N_OP: {
      Inst* l = emit(n.left);
      Inst* r = isShiftOp(n.op) ? n.negSrc : (n.right >= 0 ? emit(n.right) : nullptr);
      res = newInst(n.op, curVecTy, loc, l, r);
      insertAfter(latest(l, r), res);
      break;
    }
    case N_ADDSUB: {
      Inst* l = emit(n.left);
      Inst* r = emit(n.right);
      Inst* negC = newInst(Op::FNeg, IT_F64, loc, n.negSrc);
      insertAfter(afterInSeg(n.negSrc), negC);
      Inst* vc = newInst(Op::VPack, IT_VF64, loc, n.sub0 ? negC : n.negSrc, n.sub0 ? n.negSrc : negC);
      insertAfter(negC, vc);
      Inst* prod = newInst(Op::FMul, IT_VF64, loc, vc, r);
      insertAfter(latest(vc, r), prod);
      res = newInst(Op::FAdd, IT_VF64, loc, l, prod);
      insertAfter(latest(l, prod), res);
      break;
    }
    case N_PACK: {
      res = newInst(Op::VPack, curVecTy, loc);
      for (u32 k = 0; k < n.w; k++)
        addArg(res, n.v[k]);
      insertAfter(afterInSeg(latestN(n.v, n.w)), res);
      break;
    }
    }
    if (res->id >= seg.n)
      seg.resize(f->nextId);
    seg[res->id] = curSeg;
    nodes[(u32)idx].emitted = res;
    if (!findBundle(n.v, n.w)) {
      Bundle b{};
      for (u32 k = 0; k < n.w; k++)
        b.v[k] = n.v[k];
      b.w = n.w;
      b.vecTy = curVecTy;
      b.vec = res;
      bundleMap.push(b);
    }
    return res;
  }

  RIVR_NOINLINE static Inst* singleUse(Inst* x) {
    Inst* use = nullptr;
    for (Inst* u : x->users)
      if (u->op != Op::DbgValue) {
        if (use)
          return nullptr;
        use = u;
      }
    return use;
  }

  // Extend a vector producer across a private temporary to its scalar
  // consumers. The destination stores may be in any order, even overlapping.
  RIVR_NOINLINE bool convertSlot(Inst* st) {
    Inst *slot = st->args[0], *v = st->args[1], *vl = st->args.back();
    if (st->imm || st->vol || st->size != 4 || !isC(vl) || vl->imm != M.vec.bytes / 4 ||
        f->slots[slot->imm].size != M.vec.bytes || !fitsI32(v))
      return false;
    Vec<Inst*> loads, results;
    loads.assign((u32)vl->imm, nullptr);
    auto load = [&](Inst* l, u32 k) {
      if (l->op != Op::Load || l->ty != IT_F32 || l->vol || l->size != 4 || l->bb != B ||
          pos[l->id] <= pos[st->id] || loads[k])
        return false;
      loads[k] = l;
      return true;
    };
    for (Inst* u : slot->users) {
      if (u == st || u->op == Op::DbgValue)
        continue;
      if (u->op == Op::Add && u->args[0] == slot && isC(u->args[1])) {
        u64 off = (u64)u->args[1]->imm;
        if (off >= M.vec.bytes || off % 4)
          return false;
        for (Inst* l : u->users)
          if (l->op != Op::DbgValue && !load(l, (u32)off / 4))
            return false;
      } else if (!load(u, 0))
        return false;
    }

    bool adjust = false, extract = M.vec.caps[IT_V16 - IT_V8] & VC_EXTRACT;
    for (Inst* l : loads) {
      Inst* c = l ? singleUse(l) : nullptr;
      if (!c || c->op != Op::FToI || !c->sign || c->imm || c->ty != IT_W || c->bb != B)
        return false;
      Inst* r = c;
      for (Inst* u : c->users)
        if (decrementNegative(u) && u->args[2] == c)
          r = u;
      if (r != c) {
        if (r->args[0]->args[0] != c || singleUse(r->args[0]) != r || singleUse(r->args[1]) != r)
          return false;
        for (Inst* u : c->users)
          if (u->op != Op::DbgValue && u != r && u != r->args[0] && u != r->args[1])
            return false;
      }
      if (results.n && adjust != (r != c))
        return false;
      adjust = r != c;
      Inst* dst = singleUse(r);
      if (!dst || dst->bb != B || dst->op != Op::Store || dst->size > 4 || dst->args[0] == r)
        return false;
      extract &= dst->size <= 2;
      results.push(r);
    }

    // Do not move conversions across calls or inline assembly.
    u32 end = 0;
    for (Inst* r : results)
      if (pos[r->id] > end)
        end = pos[r->id];
    for (u32 j = pos[st->id] + 1; j < end; j++) {
      Op op = B->insts[j]->op;
      if (isCall(op) || op == Op::Syscall || op == Op::Asm || isMemOp(op))
        return false;
    }
    Loc loc = results[0]->loc;
    auto emit = [&](Op op, u8 ty, Inst* a = nullptr, Inst* b = nullptr) {
      Inst* i = newInst(op, ty, loc, a, b);
      insertBefore(st, i);
      return i;
    };
    if (M.wordBits > 32)
      v = emit(Op::And, IT_VF32, emit(Op::FEq, IT_VF32, v, v), v);
    v = emit(Op::FToI, IT_V32, v);
    v->sign = true;
    if (adjust) {
      Inst* n = emit(Op::Const, IT_W);
      n->imm = 31;
      v = emit(Op::Add, IT_V32, v, emit(Op::ShrA, IT_V32, v, n));
    }
    if (extract) {
      for (u32 k = 0; k < results.n; k++) {
        Inst* e = newInst(Op::VExtract, IT_W, results[k]->loc, v);
        e->size = 2;
        e->imm = 2 * k + M.bigEndian;
        insertBefore(loads[k], e);
        Inst* dst = singleUse(results[k]);
        removeUser(results[k], dst);
        dst->args[1] = e;
        e->users.push(dst);
      }
      killInst(st);
      return true;
    }
    removeUser(st->args[1], st);
    st->args[1] = v;
    v->users.push(st);
    st->tc = TC_ANY;
    for (u32 k = 0; k < loads.n; k++) {
      Inst* l = newInst(Op::Load, IT_W, results[k]->loc, loads[k]->args[0]);
      l->size = 4;
      l->sign = true;
      insertBefore(loads[k], l);
      replaceAllUses(results[k], l);
    }
    return true;
  }

  bool convertSlots() {
    if (!f->slots.n || !(M.vec.caps[IT_VF32 - IT_V8] & VC_FTOI))
      return false;
    Vec<u32> refs;
    refs.assign(f->slots.n, 0);
    Vec<Inst*> stores;
    for (Block* b : f->blocks)
      for (Inst* i : b->insts) {
        if (i->op == Op::Slot)
          refs[i->imm]++;
        if (i->op == Op::VStore && i->args[0]->op == Op::Slot && i->args[1]->ty == IT_VF32)
          stores.push(i);
      }
    bool any = false;
    for (Inst* st : stores)
      if (refs[st->args[0]->imm] == 1) {
        B = st->bb;
        reindex();
        any |= convertSlot(st);
      }
    return any;
  }

  // A shared load can disappear if its scalar uses need the lane only
  // on a conditional path. Extract at their common dominator.
  Block* extractBlock(Inst* x, Inst* store, u32 lastPos) {
    Block* at = nullptr;
    for (Inst* u : x->users) {
      if (u->op == Op::DbgValue || (u == store && u->args[0] != x))
        continue;
      if (u->bb == B || u->op == Op::Phi || f->domOrder[u->bb->id] < 0)
        return nullptr;
      if (!at)
        at = u->bb;
      Block* p = u->bb;
      while (p != at) {
        Block*& lower = f->domOrder[p->id] > f->domOrder[at->id] ? p : at;
        lower = f->blocks[f->domIdom[lower->id]];
      }
    }
    if (!at || at == B)
      return nullptr;
    // Do not cross a call/syscall/asm between the vector def and the extract.
    for (u32 k = lastPos + 1; k < B->insts.n; k++) {
      Inst* m = B->insts[k];
      if (!m->dead && (isCall(m->op) || m->op == Op::Syscall || m->op == Op::Asm))
        return nullptr;
    }
    // Do not sink the extract into a nested loop or across calls in intermediate blocks.
    for (Block* p = at; p != B; p = p->preds[0]) {
      if (p->preds.n != 1)
        return nullptr;
      if (p != at)
        for (Inst* m : p->insts)
          if (!m->dead && (isCall(m->op) || m->op == Op::Syscall || m->op == Op::Asm))
            return nullptr;
    }
    return at;
  }

  RIVR_NOINLINE bool runConfig(Block* b, u8 scalarTy, u8 vecTy, u8 elemBytes, u8 w) {
    Vec<Inst*> stores;
    for (Inst* a : b->insts)
      if (!a->dead && a->op == Op::Store && !a->vol && a->size == elemBytes && a->args[1]->ty == scalarTy)
        stores.push(a);
    if (stores.n < w)
      return false;
    B = b;
    curScalarTy = scalarTy;
    curVecTy = vecTy;
    curElemBytes = elemBytes;
    curW = w;
    bool any = false;
    for (;;) {
      reindex();
      bool progress = false;
      for (u32 i = 0; i < stores.n && !progress; i++) {
        Inst* s0 = stores[i];
        if (s0->dead)
          continue;
        Addr a0 = decomposeScaledAddr(s0->args[0]);
        Inst* grp[4] = {s0, nullptr, nullptr, nullptr};
        for (u32 j = 0; j < stores.n; j++) {
          Inst* c = stores[j];
          if (c->dead || c == s0)
            continue;
          Addr ac = decomposeScaledAddr(c->args[0]);
          if (!sameObject(a0.base, ac.base) || ac.idx != a0.idx || ac.sh != a0.sh)
            continue;
          i64 d = ac.off - a0.off;
          if (d > 0 && d < (i64)(w * elemBytes) && d % elemBytes == 0) {
            u32 lane = (u32)(d / elemBytes);
            if (!grp[lane])
              grp[lane] = c;
          }
        }
        bool full = true;
        for (u32 k = 1; k < w; k++)
          full &= grp[k] != nullptr;
        if (!full || !canGroupStores(grp, w))
          continue;
        curSeg = seg[grp[0]->id];
        Inst* vals[4];
        for (u32 k = 0; k < w; k++)
          vals[k] = grp[k]->args[1];
        nodes.clear();
        i32 sc = (i32)w, vc = 1;  // w scalar stores -> 1 vector store
        i32 root = build(vals, w, 12, sc, vc);
        Inst* last = grp[0];
        u32 lp = indexOf(last);
        u8 tc = grp[0]->tc;
        for (u32 k = 1; k < w; k++) {
          u32 p = indexOf(grp[k]);
          if (p > lp) {
            lp = p;
            last = grp[k];
          }
          if (grp[k]->tc != tc)
            tc = TC_ANY;
        }
        Vec<Block*> extracts;
        bool extractAll = false;
        if (nodes[root].k == N_LOAD && scalarTy == IT_W && elemBytes * 8u == M.wordBits &&
            (M.vec.caps[vecTy - IT_V8] & VC_EXTRACT) && B->term()->op == Op::CondBr) {
          if (!domReady) {
            ensureDominators(f);
            domReady = true;
          }
          extractAll = true;
          for (u32 k = 0; k < w; k++) {
            extracts.push(extractBlock(vals[k], grp[k], lp));
            extractAll &= extracts.back() != nullptr;
          }
        }
        // Break a tie only if no scalar load survives the copy.
        if (vc > sc || (vc == sc && !extractAll))
          continue;
        Inst* v = emit(root);
        Inst* cw = newInst(Op::Const, IT_W, grp[0]->loc);
        cw->imm = w;
        Inst* vst = newInst(Op::VStore, IT_VOID, grp[0]->loc, grp[0]->args[0], v, cw);
        vst->size = elemBytes;
        vst->tc = tc;
        insertBefore(last, cw);
        insertBefore(last, vst);
        for (u32 k = 0; k < w; k++) {
          for (Inst* arg : grp[k]->args)
            removeUser(arg, grp[k]);
          grp[k]->args.clear();
          grp[k]->dead = true;
        }
        for (u32 k = 0; k < extracts.n; k++) {
          Block* at = extracts[k];
          if (!at)
            continue;
          Inst* x = vals[k];
          Inst* e = newInst(Op::VExtract, IT_W, x->loc, v);
          e->bb = at;
          e->size = elemBytes;
          e->imm = k;
          u32 p = 0;
          while (at->insts[p]->op == Op::Phi)
            p++;
          at->insts.insert(p, e);
          for (u32 j = x->users.n; j-- > 0;)
            if (x->users[j]->op == Op::DbgValue && !irDominates(f->domIdom, at, x->users[j]->bb))
              clearDbg(x->users[j]);
          replaceAllUses(x, e);
          killInst(x);
        }
        any = progress = true;
      }
      if (!progress)
        break;
    }
    return any;
  }

  bool runBlock(Block* b) {
    if (M.vec.bytes && M.vec.bytes < 16)
      return false;
    ensureLoops();
    curLoopHdr = b->id < loopHdr.n ? loopHdr[b->id] : nullptr;
    curLoopIn.clear();
    if (curLoopHdr) {
      curLoopIn.assign(f->blocks.n, 0);
      for (Block* p : curLoopHdr->preds)
        if (p->id < f->domOrder.n && f->domOrder[p->id] >= 0 && irDominates(f->domIdom, curLoopHdr, p)) {
          Vec<u8> sub;
          irLoopBody(f, curLoopHdr, p, sub);
          for (u32 k = 0; k < sub.n; k++)
            curLoopIn[k] |= sub[k];
        }
    }
    bundleMap.clear();
    bool any = false;
    if ((M.vec.caps[IT_VF64 - IT_V8] & (VC_FADD | VC_FMUL)) == (VC_FADD | VC_FMUL))
      any |= runConfig(b, IT_F64, IT_VF64, 8, 2);
    if ((M.vec.caps[IT_VF32 - IT_V8] & (VC_FADD | VC_FMUL)) == (VC_FADD | VC_FMUL))
      any |= runConfig(b, IT_F32, IT_VF32, 4, 4);
    if (M.vec.caps[IT_V32 - IT_V8] & VC_ADD)
      any |= runConfig(b, IT_W, IT_V32, 4, 4);
    if (M.wordBits == 64 && (M.vec.caps[IT_V64 - IT_V8] & VC_ADD))
      any |= runConfig(b, IT_W, IT_V64, 8, 2);
    return any;
  }
};

}  // namespace

bool slpVectorize(IRModule& m, IRFunc* f) {
  if (!(m.features & FT_VEC))
    return false;
  SLP slp(m, f);
  bool any = slp.convertSlots();
  if (!m.vec.slp)
    return any;
  for (Block* b : f->blocks)
    any |= slp.runBlock(b);
  return any;
}
