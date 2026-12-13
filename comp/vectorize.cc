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

// shared IR builder helpers for Vectorizer and EarlyExit
struct VecBase {
  IRModule& M;
  IRFunc* f;
  const VecUnit& U;

  VecBase(IRModule& m, IRFunc* fn) : M(m), f(fn), U(m.vec) {}

  static bool isC(Inst* x) { return x->op == Op::Const; }
  static bool constLike(Inst* x) { return x->op == Op::Const || x->op == Op::Slot || x->op == Op::Global; }
  static void edge(Block* a, Block* b) {
    a->succs.push(b);
    b->preds.push(a);
  }
  Inst* makeAt(Block* b, bool beforeTerm, Op op, u8 ty, Loc loc, Inst* a = nullptr, Inst* c = nullptr, Inst* d = nullptr) {
    Inst* i = f->A.make<Inst>();
    i->op = op;
    i->ty = ty;
    i->id = f->nextId++;
    i->bb = b;
    i->loc = loc;
    for (Inst* x : {a, c, d})
      if (x)
        addArg(i, x);
    if (beforeTerm)
      b->insts.insert(b->insts.n - 1, i);
    else
      b->insts.push(i);
    return i;
  }
  Inst* makeConst(Block* b, bool beforeTerm, i64 v, Loc loc) {
    Inst* c = makeAt(b, beforeTerm, Op::Const, IT_W, loc);
    c->imm = canonW(v, M.wordBits);
    return c;
  }
  void emitBr(Block* a, Block* t, Loc loc) {
    Inst* x = makeAt(a, false, Op::Br, IT_VOID, loc);
    x->tgt[0] = t;
    edge(a, t);
  }
  void emitCondBr(Block* a, Inst* c, Block* t, Block* e, Loc loc) {
    Inst* x = makeAt(a, false, Op::CondBr, IT_VOID, loc, c);
    x->tgt[0] = t;
    x->tgt[1] = e;
    edge(a, t);
    edge(a, e);
  }
};

struct Vectorizer : VecBase {
  Block *H = nullptr, *E = nullptr, *L = nullptr, *P = nullptr, *X = nullptr;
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
  Inst *iv = nullptr, *inc = nullptr, *step = nullptr, *n = nullptr, *i0 = nullptr, *cmp = nullptr;
  // the counter (and its step iv + 1, then also the counter) as lane values:
  // lane j of a vector of elements idx.. holds idx + j
  bool ivLane = false, stepLane = false, ivOut = false;
  u8 lane = IT_VOID;    // vector type of the loop
  u32 S = 0;            // lane bytes
  u8 flane = IT_VOID;   // float loops: the lane type of their accesses
  bool f16Max = false;  // f16 max(x, k >= 0) lowered to signed i16 SMax lanes
  // float loops with integer accesses of the float lanes' width (VC_CVT):
  // integer values in integer lanes beside them, no masks
  bool mixed = false, ints = false;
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
  // by id: 1 lane value, 2 address, 3 increment, 4 reduction, 5 its chain
  Vec<u8> role;
  Vec<Inst*> vmap, splats, inG;  // by original id
  Vec<Inst*> masks;              // by original id: the lane masks of compares
  Block* curB = nullptr;         // the body being emitted
  Inst *signSplat = nullptr, *zeroSplat = nullptr, *oneSplat = nullptr;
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
  bool hasDep() const {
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
  Loc loc;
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
  bool noAliasPair = false;  // distinct bases in guarded vector loop are disjoint across unrolled copies
  Vec<Inst*> whole;          // by mem index: the unpacked load's whole vector of this step
  u32 nld = 0;               // the alignment checks of loads that may realign, from here on
  bool ral = false;          // the vector loops being emitted realign them
  bool ralOk = false;        // registers for their streams
  // realigned loads need no congruence (until registers for them lack); the
  // first ncarry streams carry their vector, the others load both each step
  bool ralFree = true;
  u32 ncarry = 0;

  Vectorizer(IRModule& m, IRFunc* fn) : VecBase(m, fn) {}

  bool isHoisted(Inst* x) const {
    for (Inst* h : headerHoist)
      if (h == x)
        return true;
    return false;
  }
  bool inBody(Inst* x) { return x->bb->id < ri.n && ri[x->bb->id] != ~0u; }
  bool inLoop(Inst* x) { return x->bb == H || inBody(x); }
  bool always(Block* b) { return every[ri[b->id]]; }
  bool invariant(Inst* x) { return !inLoop(x) || constLike(x) || isHoisted(x); }
  static bool dbg(Inst* x) { return x->op == Op::DbgValue; }
  u32 caps() const { return U.caps[lane - IT_V8]; }
  // the vector type of x's lanes: the loop's, integers of mixed loops in
  // integer lanes of its width
  u8 vty(Inst* x) const { return mixed && !isFloatTy(x->ty) ? laneType(S) : lane; }
  static bool anyCmp(Op o) { return isCmp(o) || isFCmp(o); }
  // float lanes of a unit with dot products only (VC_DOT): float sums of
  // lane products or lanes, each vector's VDot added to a scalar
  bool dotOnly() const { return isVecFloat(lane) && (caps() & VC_DOT) && !(caps() & (VC_FADD | VC_FMUL)); }
  // a product that only sum reductions add
  bool dotTerm(Inst* x) {
    for (Inst* u : x->users)
      if (!dbg(u) && (role[u->id] != 5 || u->op != Op::FAdd))
        return false;
    return true;
  }

  // --- recognition ---

  // an index: sums and differences with +/-iv once, constants (into c) and at most
  // one invariant term ix, in any association
  bool terms(Inst* t, i32 sign, i32& dir, i64& c, Inst*& ix, u32 depth) {
    if (t == iv) {
      bool ok = !dir;
      dir = sign;
      return ok;
    }
    if (t->op == Op::Const) {
      c = (i64)((u64)c + (u64)sign * (u64)t->imm);
      return true;
    }
    if (invariant(t)) {
      bool ok = !ix && sign > 0;
      ix = t;
      return ok;
    }
    if (!depth || (t->op != Op::Add && t->op != Op::Sub && t->op != Op::Neg) ||
        !terms(t->args[0], t->op == Op::Neg ? -sign : sign, dir, c, ix, depth - 1) ||
        (t->op != Op::Neg && !terms(t->args[1], t->op == Op::Sub ? -sign : sign, dir, c, ix, depth - 1)))
      return false;
    if (role[t->id] != 3)
      role[t->id] = 2;
    return true;
  }
  // the index term of an address: (+/-iv + c + ix) << log2 sz, c constants
  // that add c * sz to disp
  bool index(Inst* t, i32 sign, Mem& m) {
    Inst* s = nullptr;
    if (m.sz > 1) {
      if (t->op != Op::Shl || !inLoop(t) || t->args[1]->op != Op::Const || (u64)t->args[1]->imm >= 64 || (1ull << t->args[1]->imm) != m.sz)
        return false;
      s = t;
      t = t->args[0];
    }
    i64 c = 0;
    i32 dir = 0;
    m.ix = nullptr;
    if (!terms(t, sign, dir, c, m.ix, 4) || !dir)
      return false;
    if (s)
      role[s->id] = 2;
    m.rev = dir < 0;
    m.disp = (i64)((u64)m.disp + (u64)c * m.sz);
    return true;
  }
  // address = base + ((ix +/- iv) << log2 sz) + disp, with an invariant base
  bool address(Inst* a, Mem& m) {
    while (a->op == Op::Add && a->args[1]->op == Op::Const && inLoop(a)) {
      m.disp = (i64)((u64)m.disp + (u64)a->args[1]->imm);
      role[a->id] = 2;
      a = a->args[0];
    }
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
  // the index t of a strided address as m * iv + c: sums, differences,
  // constant products and shifts of the counter
  bool stridedIndex(Inst* t, u64& m, u64& c, u32 depth = 8) {
    if (t == iv) {
      m = 1;
      c = 0;
      return true;
    }
    if (t->op == Op::Const) {
      m = 0;
      c = (u64)t->imm;
      return true;
    }
    if (!depth || !inLoop(t) || t->ty != IT_W)
      return false;
    u64 m0, c0, m1, c1;
    if (t->op == Op::Shl) {
      if (t->args[1]->op != Op::Const || (u64)t->args[1]->imm > 8 || !stridedIndex(t->args[0], m0, c0, depth - 1))
        return false;
      m = m0 << t->args[1]->imm;
      c = c0 << t->args[1]->imm;
    } else if (t->op == Op::Add || t->op == Op::Sub || t->op == Op::Mul) {
      if (!stridedIndex(t->args[0], m0, c0, depth - 1) || !stridedIndex(t->args[1], m1, c1, depth - 1))
        return false;
      if (t->op == Op::Mul && m0 && m1)
        return false;
      m = t->op == Op::Mul ? m0 * c1 + m1 * c0 : t->op == Op::Add ? m0 + m1
                                                                  : m0 - m1;
      c = t->op == Op::Mul ? c0 * c1 : t->op == Op::Add ? c0 + c1
                                                        : c0 - c1;
    } else {
      return false;
    }
    if (role[t->id] != 3)
      role[t->id] = 2;
    return true;
  }
  // address = base + iv * st * sz + disp, st from 1 to 8 elements
  bool strided(Inst* a, u32 sz, Inst*& base, i64& disp, u32& st) {
    disp = 0;
    while (a->op == Op::Add && a->args[1]->op == Op::Const && inLoop(a)) {
      disp += a->args[1]->imm;
      role[a->id] = 2;
      a = a->args[0];
    }
    if (a->op != Op::Add || !inLoop(a))
      return false;
    for (u32 k = 0; k < 2; k++) {
      Inst *t = a->args[k], *b = a->args[1 - k];
      u64 m, c;
      if (!invariant(b) || !stridedIndex(t, m, c) || m % sz || m / sz < 1 || m / sz > 8)
        continue;
      role[a->id] = 2;
      base = b;
      disp += (i64)c;
      st = (u32)(m / sz);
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
  Range range(Inst* x, u32 depth = 6) {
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
  Range initRange(u32 depth) {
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
  bool upperBound(Inst* x, u32 depth, i64& hi) {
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
  Range rangeOf(Inst* x, u32 depth) {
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
            if (sub->op != Op::Sub || sub->args[0]->op != Op::Const || sub->args[0]->imm <= 0)
              continue;
            i64 C = sub->args[0]->imm;
            Inst *a = sub->args[1], *y = mc->args[1 - j];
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
  static bool fits(const Range& r, u32 bits, bool sign) {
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
  bool laneOp(Inst* x) {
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
  static bool halfStoreOnly(Inst* x) {
    for (Inst* u : x->users)
      if (!dbg(u) && !(u->op == Op::Store && u->size == 2 && u->args[1] == x && u->args[0] != x))
        return false;
    return true;
  }
  // a float compare that only branches use (no 0 or 1 in float lanes)
  static bool branchesOnly(Inst* x) {
    for (Inst* u : x->users)
      if (!dbg(u) && u->op != Op::CondBr)
        return false;
    return true;
  }
  // a compare's operands as the lanes hold them: a 32-bit compare (imm 32)
  // of values that fit in 32 bits is the word compare
  bool cmpFits(Inst* x) {
    if (x->args[0]->ty != IT_W || x->args[1]->ty != IT_W)
      return false;
    Range a = range(x->args[0]), b = range(x->args[1]);
    bool uns = x->op == Op::LtU || x->op == Op::LeU, eq = x->op == Op::Eq || x->op == Op::Ne;
    auto both = [&](u32 bits, bool sign) { return fits(a, bits, sign) && fits(b, bits, sign); };
    if (x->imm == 32 && !(eq ? both(32, false) || both(32, true) : both(32, !uns)))
      return false;
    u32 bits = 8 * S;
    return eq ? both(bits, false) || both(bits, true) : both(bits, !uns);
  }
  // a select's or branch's condition as a lane mask: a compare's, or the
  // nonzero lanes of a value that fits them
  bool cond(Inst* x) {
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
  i32 mulShift(Inst* x) {
    if (x->op != Op::Mul)
      return -1;
    for (Inst* c : x->args)
      if (c->op == Op::Const && c->imm > 0 && !(c->imm & (c->imm - 1)) && (u64)c->imm < (1ull << (8 * S - 1)))
        return __builtin_ctzll((u64)c->imm);
    return -1;
  }
  bool extIsLane(Inst* x) { return x->imm >= 8 * S || fits(range(x->args[0]), (u32)x->imm, x->op == Op::SExt); }

  bool access(Inst* m) {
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
  bool lanesFit(u32 bytes) { return U.bytes == 0 || U.bytes >= 2 * bytes; }
  // the lane ops of the body under lane type lane
  bool opsFit() {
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
        if (m.st != 1 || (m.sz != S && !narrow))
          return false;
      } else if (mem[j].sz != S && isVecFloat(lane) && !(caps() & VC_HALF))
        return false;
    }
    // Mixed loops use full-width loads and may truncate integer stores.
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
  bool isF16MaxLoop() {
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
  bool chooseLane() {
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
  bool interleave() {
    grp.resize(mem.n);
    grp.fill(~0u);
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
  bool narrowFits(const Group& g) {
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
  bool dotbFits(Group& g, u32 gi) {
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
          cand->op == Op::Asm || cand->vol)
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
  bool groupsFit() {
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
  bool permFits(const Group& g) {
    if (!U.perm || !U.bytes || S > U.perm || g.sz > S || mixed)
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
  u32 srcOff(const Group& g, u32 q) const {
    u32 w = window(g);
    return w > U.perm && q + 1 == pieces(g) ? w - U.perm : q * U.perm;
  }
  // the control of source q for field pos of a load (top: the field at the
  // lanes' top), or of piece q from field pos for a store, the window's
  // bytes from their first source; false if it has no byte
  bool permCtl(const Group& g, u32 pos, bool top, u32 q, Vec<u8>& c) {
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
  u32 permOps(const Group& g, u32 pos, bool top) {
    Vec<u8> c;
    u32 n = 0;
    for (u32 q = 0; q < pieces(g); q++)
      n += permCtl(g, pos, top, q, c);
    return n;
  }
  bool top(const Group& g, Inst* x) const { return x->sign && S > g.sz; }
  // the loads of permuted groups read past their last field: elements left
  // to the scalar loop
  void permTail() {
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
  u32 ctlIndex(const Vec<u8>& c) {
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
  u32 permCtls() {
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
  Inst* rodataVec(Vec<u8>&& data, u8 ty, u32 sz, u32 lanes, std::string_view pfx, Block* at = nullptr) {
    if (!at)
      at = G;
    u32 gi = 0, align = U.align > U.bytes ? U.align : U.bytes;
    for (; gi < M.globals.n; gi++) {
      const Global& o = M.globals[gi];
      bool eq = o.sect == Global::RODATA && o.align >= align && o.data.n == data.n &&
                std::string_view(::S(o.name)).substr(0, pfx.size()) == pfx;
      for (u32 k = 0; k < data.n && eq; k++)
        eq = o.data[k] == data[k];
      if (eq)
        break;
    }
    if (gi == M.globals.n) {
      Global& o = M.globals.add();
      o.name = strtab.intern(std::string(pfx) + std::to_string(gi));
      o.align = align;
      o.size = data.n;
      o.data = std::move(data);
      if (M.escapes.n)
        M.escapes.push((u8)0);
    }
    Inst* a = make(at, Op::Global, IT_W);
    a->imm = gi;
    Inst* v = make(at, Op::VLoad, ty, a, k(at, lanes));
    v->size = (u8)sz;
    v->aux = 2;
    return v;
  }
  // the control vector of bytes c (repeated in each block), a constant of
  // the module, in G
  Inst* ctl(const Vec<u8>& c) {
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
  Inst* ident(const Red& r) {
    if (!isFloat(r))
      return make(G, Op::VSplat, lane, k(G, r.op->op == Op::And ? -1 : 0));
    Inst* z = make(G, Op::Const, r.phi->ty);
    z->imm = 0;
    return dotOnly() ? z : make(G, Op::VSplat, lane, z);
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
  bool reduction(Inst* r, const Vec<DepCand>& deps) {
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
  bool dotSum(u32 q) {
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
  bool redsFit() {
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
  u32 narrowSteps(u32 id, u32 bits) {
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
  bool region() {
    for (u32 k = 0; k < f->blocks.n; k++)
      f->blocks[k]->id = k;
    Vec<u8> st;  // 1 on the search path, 2 done
    st.resize(f->blocks.n);
    st.fill(0);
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
    ri.resize(f->blocks.n);
    ri.fill(~0u);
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
  bool cuts(const Vec<u8>& blocked) {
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
  bool predicated() {
    slast.resize(mem.n);
    slast.fill(~0u);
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

  bool analyze(Block* h) {
    H = h;
    Inst* t = H->term();
    if (!t || t->op != Op::CondBr || H->preds.n < 2)
      return false;
    cmp = t->args[0];
    if ((cmp->op != Op::LtS && cmp->op != Op::LtU) || cmp->bb != H)
      return false;
    E = t->tgt[0];
    X = t->tgt[1];
    if (E == H || X == E || X == H || !region())
      return false;
    u32 pb = 0;
    while (pb < H->preds.n && H->preds[pb] != L)
      pb++;
    if (pb == H->preds.n)
      return false;
    P = H->preds.n == 2 ? H->preds[1 - pb] : nullptr;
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
      if (x == cmp->args[0])
        iv = x;
      else
        phis.push(x);
    }
    this->pb = pb;
    if (!iv || iv->ty != IT_W || !invariant(cmp->args[1]))
      return false;
    n = cmp->args[1];
    i0 = H->preds.n == 2 ? iv->args[1 - pb] : nullptr;
    inc = iv->args[pb];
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
    if (step->op != Op::Add || !inBody(step) || !always(step->bb) || step->args[0] != iv || step->args[1]->op != Op::Const ||
        step->args[1]->imm != 1)
      return false;
    for (Block* b : R) {
      bstart.push(seq.n);
      for (Inst* x : b->insts)
        if (!x->dead)
          seq.push(x);
    }
    bstart.push(seq.n);
    role.resize(f->nextId);
    role.fill(0);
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
      if (isCall(x->op) || x->op == Op::Syscall || x->op == Op::Asm)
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
    ranged.resize(f->nextId);
    ranged.fill(0);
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
  u32 vcost(Inst* x) {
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
  u32 narrowCost(const Group& g, Inst* x) {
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
  u32 permCost(const Group& g, Inst* x) {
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
  bool profitable() {
    u64 sc = 2, vc = 2, L = (U.bytes ? U.bytes : 16) / S, K = rolled;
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

  Inst* make(Block* b, Op op, u8 ty, Inst* a = nullptr, Inst* c = nullptr, Inst* d = nullptr) {
    return makeAt(b, false, op, ty, loc, a, c, d);
  }
  Inst* k(Block* b, i64 v) { return makeConst(b, false, v, loc); }
  Block* block() {
    Block* b = f->A.make<Block>();
    b->id = f->blocks.n;
    b->sealed = b->reachable = true;
    f->blocks.push(b);
    f->cfgEpoch++;
    return b;
  }
  void br(Block* a, Block* t) { emitBr(a, t, loc); }
  void condbr(Block* a, Inst* c, Block* t, Block* e) { emitCondBr(a, c, t, e, loc); }
  // an invariant value in block b: constants, slots and globals of the loop are copied
  Inst* use(Inst* x, Block* b) {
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
  Inst* splat(Inst* x) {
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
  Inst* vec(Inst* x) {
    if (!laneValue(x))
      return splat(x);
    if (isCmp(x->op) && !vmap[x->id])
      vmap[x->id] = make(curB, Op::Neg, lane, masks[x->id]);
    if (x == iv && !vmap[x->id])
      vmap[x->id] = make(curB, Op::VIota, lane, curIdx, curVl);
    return vmap[x->id];
  }
  Inst* splatK(Inst*& s, i64 v) {
    if (!s)
      s = make(G, Op::VSplat, lane, k(G, v));
    return s;
  }
  static u32 lg(u32 sz) { return sz == 1 ? 0 : sz == 2 ? 1
                                           : sz == 4   ? 2
                                                       : 3; }
  Inst* scaled(Block* b, Inst* idx, u32 sz) { return sz == 1 ? idx : make(b, Op::Shl, IT_W, idx, k(b, lg(sz))); }
  // m's array in block b: its base, with an index term base + (ix << log2
  // sz) computed once in G
  Inst* arr(Block* b, const Mem& m) {
    if (!m.ix)
      return use(m.base, b);
    for (const Mem& d : derived)
      if (sameBase(d, m) && d.sz == m.sz)
        return d.op;
    Inst* a = make(G, Op::Add, IT_W, use(m.base, G), scaled(G, use(m.ix, G), m.sz));
    derived.push(Mem{a, m.base, 0, m.sz, m.ix});
    return a;
  }
  // the address of m's element idx + off; in a body once per array
  Inst* addr(Block* b, const Mem& m, Inst* idx, i64 off = 0) {
    if (m.st > 1 && idx)
      return saddr(b, m.base, m.st * m.sz, m.disp, idx, off);
    i64 disp = (i64)((u64)m.disp + (u64)(m.rev ? -off : off) * m.sz);
    if (!idx) {
      Inst* a = arr(b, m);
      return disp ? make(b, Op::Add, IT_W, a, k(b, disp)) : a;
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
    Inst* a = make(b, m.rev ? Op::Sub : Op::Add, IT_W, arr(b, m), sc);
    if (disp)
      a = make(b, Op::Add, IT_W, a, k(b, disp));
    bodyAddr.push(Mem{a, m.base, disp, m.sz, m.ix, 1, m.rev});
    return a;
  }
  // The last iteration of a descending vector touches its lowest address.
  Inst* vectorAddr(Block* b, const Mem& m, Inst* idx, i64 off) {
    return addr(b, m, idx, m.rev ? off + U.bytes / S - 1 : off);
  }
  const Mem* find(Inst* x) {
    for (const Mem& m : mem)
      if (m.op == x)
        return &m;
    fatal("internal: vectorizer access missing");
  }
  // base + (idx + off) * bytes + disp, elements of bytes bytes apart
  Inst* saddr(Block* b, Inst* base, u32 bytes, i64 disp, Inst* idx, i64 off) {
    Inst* a = make(b, Op::Add, IT_W, use(base, b), make(b, Op::Mul, IT_W, idx, k(b, bytes)));
    disp += off * (i64)bytes;
    return disp ? make(b, Op::Add, IT_W, a, k(b, disp)) : a;
  }
  // the bytes of cnt elements of m
  Inst* extent(Block* b, Inst* cnt, const Mem& m) { return m.st > 1 ? make(b, Op::Mul, IT_W, cnt, k(b, m.st * m.sz)) : scaled(b, cnt, m.sz); }
  u32 memIdx(Inst* x) { return (u32)(find(x) - &mem[0]); }
  // where the vector body accesses mem[j]: a group's loads at its first
  // member, its stores at its last; merged stores at their last
  u32 vpos(u32 j) {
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
  bool sameArray(u32 s, u32 o) {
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
  bool checks(bool emit, Vec<Inst*>& unsafe) {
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
        // local slots and globals are disjoint from each other, and a local
        // slot cannot alias any caller-passed parameter (or arithmetic on one)
        auto noSlot = [](Inst* x) {
          Vec<Inst*> work, seen;
          work.push(x);
          while (work.n) {
            Inst* v = work.back();
            work.pop();
            if (v->op == Op::Slot || v->op == Op::Load || v->op == Op::VLoad || isCall(v->op) ||
                v->op == Op::CallRes || v->op == Op::Asm)
              return false;
            if (v->op == Op::Const || v->op == Op::Arg || v->op == Op::Global || v->op == Op::Func)
              continue;
            bool dup = false;
            for (Inst* s2 : seen)
              dup |= s2 == v;
            if (dup)
              continue;
            if (seen.n >= 64)
              return false;
            seen.push(v);
            for (Inst* a : v->args)
              work.push(a);
          }
          return true;
        };
        auto fromArg = [&](auto& self, Inst* a, u32 d) -> bool {
          if (d >= 16)
            return false;
          if (a->op == Op::Arg)
            return true;
          // The enclosing loop can advance a caller's pointer by a constant.
          if (a->op == Op::Phi && a->args.n == 2)
            for (u32 k = 0; k < 2; k++) {
              Inst* step = a->args[k];
              if (step->op == Op::Add && step->args[0] == a && step->args[1]->op == Op::Const)
                return self(self, a->args[1 - k], d + 1);
            }
          if (a->op == Op::Sub)
            return noSlot(a->args[1]) && self(self, a->args[0], d + 1);
          if (a->op == Op::Add && a->args[0] != a->args[1])
            return (noSlot(a->args[1]) && self(self, a->args[0], d + 1)) ||
                   (noSlot(a->args[0]) && self(self, a->args[1], d + 1));
          return false;
        };
        Inst *oq = addrObject(q.base), *op = addrObject(p.base);
        if (!st && readOnlyObject(M, op))
          continue;
        if (oq && op && (oq->op != op->op || oq->imm != op->imm))
          continue;
        if ((oq && oq->op == Op::Slot && fromArg(fromArg, p.base, 0)) ||
            (op && op->op == Op::Slot && fromArg(fromArg, q.base, 0)))
          continue;
        if (!emit) {
          nchecks++;
          continue;
        }
        Inst* cnt = make(G, Op::Sub, IT_W, use(n, G), use(i0, G));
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
            ep = make(G, Op::Add, IT_W, ep, k(G, pExtra));
          Inst* d = make(G, Op::Add, IT_W, make(G, Op::Sub, IT_W, qa, pa), make(G, Op::Sub, IT_W, eq, k(G, 1)));
          unsafe.push(make(G, Op::LtU, IT_W, d, make(G, Op::Sub, IT_W, make(G, Op::Add, IT_W, eq, ep), k(G, 1))));
          continue;
        }
        // unsafe if 0 < q - p < span, both ways for two stores and for an
        // access after the store (it would read what a later element stored)
        if (st || cls(o))
          noAliasPair = false;
        Inst*& span = spans[lg(q.sz)];
        if (!span)
          span = make(G, Op::Sub, IT_W, scaled(G, cnt, q.sz), k(G, 1));
        Mem gp = p;
        gp.disp = pLo;
        Inst* sp = pExtra ? make(G, Op::Add, IT_W, span, k(G, pExtra)) : span;
        Inst *qa = addr(G, q, nullptr), *pa = addr(G, gp, nullptr);
        for (u32 dir = 0; dir < (st || cls(o) ? 2u : 1u); dir++) {
          Inst* d = dir ? make(G, Op::Sub, IT_W, pa, qa) : make(G, Op::Sub, IT_W, qa, pa);
          unsafe.push(make(G, Op::LtU, IT_W, make(G, Op::Sub, IT_W, d, k(G, 1)), sp));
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
          a = make(G, Op::Sub, IT_W, a, addr(G, mem[peel], use(i0, G)));
        unsafe.push(make(G, Op::Ne, IT_W, make(G, Op::And, IT_W, a, k(G, U.align - 1)), k(G, 0)));
      }
    }
    return true;
  }

  // fixed width: lane values a * iv + b (a constant, b invariant), of the
  // counter by sums, differences, negations, constant products, left shifts
  // and extensions that are the lanes; those with other users become vector
  // induction variables stepped by a * lanes (strength reduction, Allen,
  // Cocke and Kennedy, "Reduction of operator strength", 1981)
  void affine() {
    aff.resize(f->nextId);
    aff.fill(0);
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
      case Op::Mul: {
        Inst* c = x->args[1]->op == Op::Const ? x->args[1] : x->args[0]->op == Op::Const ? x->args[0]
                                                                                         : nullptr;
        ok = c && term(x, c == x->args[1] ? 0 : 1, a);
        if (ok)
          a *= (u64)c->imm;
        break;
      }
      case Op::Shl: a <<= x->args[1]->imm; break;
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

  bool feasible() {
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
    last.resize(f->nextId);
    last.fill(~0u);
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
    if (need <= U.regs)
      return true;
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
      if (base + peak <= U.regs)
        return true;
    }
    return false;
  }

  // the vector form of lane operation x in block b
  Inst* laneInst(Block* b, Inst* x) {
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
      a = make(b, Op::And, lane, make(b, Op::FEq, lane, a, a), a);
    if (x->op == Op::UAddSat && x->imm < 8 * S) {
      Inst* s = make(b, Op::Add, t, a, vec(x->args[1]));
      Inst*& m = splats[x->id];
      if (!m)
        m = make(G, Op::VSplat, t, k(G, (i64)((1ull << x->imm) - 1)));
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
  Inst* ext(Block* b, Inst* x) {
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
  Inst* cmpMask(Block* b, Inst* x) {
    Inst *a = x->args[0], *c = x->args[1];
    if (mixed)
      return make(b, Op::ShrA, vty(x), vec(a), k(b, 8 * S - 1));
    // floats: a != b (true unordered) as not a == b (ordered)
    if (isFCmp(x->op)) {
      Inst *p = vec(a), *q = vec(c);
      if (f16Max)
        return make(b, Op::LtS, lane, p, q);
      Inst* m = make(b, x->op == Op::FNe ? Op::FEq : x->op, lane, p, q);
      return x->op == Op::FNe ? make(b, Op::Not, lane, m) : m;
    }
    if (x->op == Op::Eq || x->op == Op::Ne) {
      Inst* e = make(b, Op::Eq, lane, vec(a), vec(c));
      return x->op == Op::Ne ? make(b, Op::Not, lane, e) : e;
    }
    u32 bits = 8 * S;
    u64 half = 1ull << (bits - 1);
    i64 smin = bits == 64 ? INT64_MIN : -(i64)half, smax = (i64)(half - 1);
    u64 umax = bits == 64 ? ~0ull : (1ull << bits) - 1;
    auto splatAdj = [&](Inst* orig, i64 v) {
      if (orig->id < remat.n && remat[orig->id])
        return make(b, Op::VSplat, lane, k(b, v));
      if (!splats[x->id])
        splats[x->id] = make(G, Op::VSplat, lane, k(G, v));
      return splats[x->id];
    };
    if (x->op == Op::LeS) {
      if (a->op == Op::Const && a->imm > smin)
        return make(b, Op::LtS, lane, splatAdj(a, a->imm - 1), vec(c));
      if (c->op == Op::Const && c->imm < smax)
        return make(b, Op::LtS, lane, vec(a), splatAdj(c, c->imm + 1));
    }
    if (x->op == Op::LtU || x->op == Op::LeU) {
      bool le = x->op == Op::LeU;
      if (caps() & VC_LTU) {
        if (le && a->op == Op::Const && (u64)a->imm > 0)
          return make(b, Op::LtU, lane, splatAdj(a, (i64)((u64)a->imm - 1)), vec(c));
        if (le && c->op == Op::Const && (u64)c->imm < umax)
          return make(b, Op::LtU, lane, vec(a), splatAdj(c, (i64)((u64)c->imm + 1)));
        Inst *p = vec(a), *q = vec(c);
        Inst* m = le ? make(b, Op::LtU, lane, q, p) : make(b, Op::LtU, lane, p, q);
        return le ? make(b, Op::Not, lane, m) : m;
      }
      // unsigned compare at the sign bit boundary: x <u half is x >=s 0, x >=u half is x <s 0
      if (c->op == Op::Const && (u64)c->imm == (le ? half - 1 : half))
        return make(b, Op::LtS, lane, splatAdj(c, -1), vec(a));
      if (a->op == Op::Const && (u64)a->imm == (le ? half : half - 1))
        return make(b, Op::LtS, lane, vec(c), splatAdj(a, 0));
      bool flip = !(fits(range(a), bits - 1, false) && fits(range(c), bits - 1, false));
      auto xored = [&](Inst* v) { return flip ? make(v->bb == G ? G : b, Op::Xor, lane, v, splatK(signSplat, (i64)half)) : v; };
      auto adjC = [&](Inst* orig, u64 v) { return splatAdj(orig, (i64)(flip ? (v ^ half) : v)); };
      if (le && a->op == Op::Const && (u64)a->imm > 0)
        return make(b, Op::LtS, lane, adjC(a, (u64)a->imm - 1), xored(vec(c)));
      if (le && c->op == Op::Const && (u64)c->imm < umax)
        return make(b, Op::LtS, lane, xored(vec(a)), adjC(c, (u64)c->imm + 1));
      Inst* p = a->op == Op::Const ? adjC(a, (u64)a->imm) : xored(vec(a));
      Inst* q = c->op == Op::Const ? adjC(c, (u64)c->imm) : xored(vec(c));
      Inst* m = le ? make(b, Op::LtS, lane, q, p) : make(b, Op::LtS, lane, p, q);
      return le ? make(b, Op::Not, lane, m) : m;
    }
    bool le = x->op == Op::LeS;
    Inst *p = vec(a), *q = vec(c);
    Inst* m = le ? make(b, Op::LtS, lane, q, p) : make(b, Op::LtS, lane, p, q);
    return le ? make(b, Op::Not, lane, m) : m;
  }
  // the lane mask of condition c: a compare's, or a value's nonzero lanes
  Inst* condMask(Block* b, Inst* c) {
    if (anyCmp(c->op) && laneValue(c))
      return masks[c->id];
    return make(b, Op::Not, lane, make(b, Op::Eq, lane, vec(c), splatK(zeroSplat, 0)));
  }
  Inst* notMask(Block* b, Inst* m) { return m->op == Op::Not && m->bb == b ? m->args[0] : make(b, Op::Not, lane, m); }
  // t where mask m is set, else e (or the vector ev): e ^ ((t ^ e) & m), an
  // and when one side is 0, the mask itself for all ones and 0
  Inst* blend(Block* b, Inst* m, Inst* t, Inst* e, Inst* ev = nullptr) {
    u64 ones = S >= 8 ? ~0ull : (1ull << (8 * S)) - 1;
    // p < q ? p : q is FMin(p, q), p < q ? q : p FMax(q, p) (their definitions)
    bool neg = m->op == Op::Not && m->bb == b;
    Inst* c = neg ? m->args[0] : m;
    if (f16Max && c->op == Op::LtS && (caps() & VC_SMIN)) {
      Inst *tv = vec(t), *fv = ev ? ev : vec(e);
      if (neg)
        std::swap(tv, fv);
      if (tv == c->args[1] && fv == c->args[0])
        return make(b, Op::SMax, lane, tv, fv);
    }
    if (c->op == Op::FLt && (caps() & VC_FMIN)) {
      Inst *tv = vec(t), *fv = ev ? ev : vec(e);
      if (neg)
        std::swap(tv, fv);
      if ((tv == c->args[0] && fv == c->args[1]) || (tv == c->args[1] && fv == c->args[0]))
        return make(b, tv == c->args[0] ? Op::FMin : Op::FMax, lane, tv, fv);
    }
    if (!ev && e->op == Op::Const && e->imm == 0) {
      if (t->op == Op::Const && ((u64)t->imm & ones) == ones)
        return m;
      return make(b, Op::And, lane, m, vec(t));
    }
    if (t->op == Op::Const && t->imm == 0)
      return make(b, Op::And, lane, notMask(b, m), ev ? ev : vec(e));
    Inst* tv = vec(t);
    if (!ev)
      ev = vec(e);
    // by a negated mask: e where it is clear
    if (m->op == Op::Not && m->bb == b) {
      m = m->args[0];
      std::swap(tv, ev);
    }
    return make(b, Op::Xor, lane, ev, make(b, Op::And, lane, make(b, Op::Xor, lane, tv, ev), m));
  }
  Inst* select(Block* b, Inst* x) {
    Inst* m = condMask(b, x->args[0]);
    return mixed ? make(b, Op::Add, vty(x), vec(x->args[2]), m) : blend(b, m, x->args[1], x->args[2]);
  }

  // the mask of the edges from p to s in the body being emitted
  Inst* edgeMask(Block* p, Block* s) {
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
        emask[eoff[r] + j] = make(b, Op::Or, lane, emask[eoff[r] + j], e);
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
  Inst* phiSel(Block* b, Inst* x) {
    u32 n = x->args.n;
    Inst* v = nullptr;
    for (u32 k = n - 1; k-- > 0;)
      if (!repeated(x, k))
        v = blend(b, edgeMask(x->bb->preds[k], x->bb), x->args[k], v ? nullptr : x->args[n - 1], v);
    return v ? v : vec(x->args[n - 1]);
  }
  // the sum of the lanes of term t (a product: of its operands' lanes)
  Inst* dot(Block* b, Inst* t) {
    if (t->op == Op::FMul && role[t->id] == 1)
      return make(b, Op::VDot, t->ty, vec(t->args[0]), vec(t->args[1]));
    if (!oneSplat) {
      Inst* one = make(G, Op::Const, t->ty);
      one->imm = encodeFloat(t->ty, 1.0);
      oneSplat = make(G, Op::VSplat, lane, one);
    }
    return make(b, Op::VDot, t->ty, vec(t), oneSplat);
  }
  // a reduction's chain node: what the operations on each lane's path
  // combined (null: nothing, the identity); the root's goes to the accumulator
  void delta(Block* b, Inst* x) {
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
        return op == Op::And ? make(b, Op::Or, lane, notMask(b, m), t) : make(b, Op::And, lane, m, t);
      if (!t)
        return op == Op::And ? make(b, Op::Or, lane, m, v) : make(b, Op::And, lane, notMask(b, m), v);
      return make(b, Op::Xor, lane, v, make(b, Op::And, lane, make(b, Op::Xor, lane, t, v), m));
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
      v = c ? make(b, comb(r), lane, c, y) : y;
    }
    vmap[x->id] = v;
    if (x != r.root || !v)
      return;
    // the accumulator: lanes, or a word and the vector's reduction
    // a compare's 0 or 1 is its negated mask: subtracted instead
    if (isVecTy(r.acc->ty)) {
      for (Red& d : reds)
        if (d.dep == id)
          d.acc = make(b, Op::Add, lane, d.acc, r.acc);
      bool neg = op == Op::Add && v->op == Op::Neg && v->bb == b;
      r.acc = make(b, neg ? Op::Sub : op, lane, r.acc, neg ? v->args[0] : v);
      return;
    }
    for (Red& d : reds) {
      if (d.dep != id)
        continue;
      Inst* w0 = d.pre ? make(b, Op::Sub, IT_W, curVl, k(b, 1)) : curVl;
      Inst* w = make(b, Op::Sub, lane, make(b, Op::VSplat, lane, w0), make(b, Op::VIota, lane, k(b, 0), curVl));
      Inst* wt = make(b, Op::VRed, IT_W, make(b, Op::Mul, lane, v, w), curVl);
      wt->imm = (i64)Op::Add;
      d.acc = make(b, Op::Add, IT_W, make(b, Op::Add, IT_W, d.acc, make(b, Op::Mul, IT_W, curVl, r.acc)), wt);
    }
    u8 ty = isFloat(r) ? r.phi->ty : (u8)IT_W;
    if (isFloat(r) && !M.assoc) {
      if (op == Op::FSub)
        v = make(b, Op::FNeg, lane, v);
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
      s = make(b, Op::And, IT_W, s, k(b, (i64)((1ull << (8 * S)) - 1)));
    r.acc = make(b, op, ty, r.acc, s);
  }

  // VLoad and VStore aux 2: an access aligned by the checks (narrower elements
  // to their bytes, where the unit needs it)
  u32 aligned(const Mem& m) { return U.align >= U.bytes && !unal && m.st == 1 && (m.sz == S || !U.alignOpt) ? 2 : 0; }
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
  bool loadAfterStore(u32 j) {
    u32 pj = vpos(j);
    const Mem& p = mem[j];
    for (u32 s = 0; s < mem.n; s++) {
      if (mem[s].op->op != Op::Store || vpos(s) >= pj)
        continue;
      const Mem& q = mem[s];
      if (same(q, p))
        return true;
      Inst *oq = addrObject(q.base), *op = addrObject(p.base);
      if (oq && op && (oq->op != op->op || oq->imm != op->imm))
        continue;
      if (q.sz == p.sz && q.st == 1 && p.st == 1)
        return true;
    }
    return false;
  }
  // a load of narrower elements that unpacks whole vectors: their parts
  u32 parts(u32 j) {
    const Mem& m = mem[j];
    return U.unpack && m.op->op == Op::Load && grp[j] == ~0u && m.st == 1 && m.sz < S && !loadAfterStore(j) ? S / m.sz : 1;
  }
  // a load that realigns: whole vectors, one per step (unpacked: per parts vectors)
  bool realignable(u32 j) {
    if (!U.realign || mem[j].op->op != Op::Load || loadAfterStore(j))
      return false;
    if (grp[j] == ~0u)
      return mem[j].st == 1 && (mem[j].sz == S || parts(j) > 1);
    const Group& g = groups[grp[j]];
    return !g.seg && g.st * g.sz == S;
  }
  // the streams of the vector loops from index i: those of loads not at the
  // peeled array, their permute controls (the address modulo the vector)
  void openStreams(Inst* i) {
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
  u8 groupTc(u32 gi) {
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
  Inst* vload(Block* b, const Mem& m, Inst* a, Inst* vl, u8 ty, u8 tc = TC_ANY, bool noStream = false) {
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
    Inst* hi = make(b, Op::VLoad, ty, make(b, Op::Add, IT_W, a, k(b, U.bytes - 1)), vl);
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
  Inst* sum(Block* b, Inst* acc, Inst* vl) {
    Inst* s = make(b, Op::VRed, IT_W, acc, vl);
    s->imm = (i64)Op::Add;
    s->aux = 1;
    return s;
  }
  // whole vectors of a scalable unit: a VLen of more than twice its lanes
  Inst* vlen(Block* b) {
    Inst* v = make(b, Op::VLen, IT_W, k(b, WHOLE));
    v->imm = S;
    return v;
  }
  // a fixed width accumulator's lanes combined: VRed in registers (VC_RED) or
  // stored to a stack slot and loaded back one by one
  Inst* lanes(Block* b, const Red& r) {
    if (isFloat(r) && (caps() & VC_RED)) {
      Inst* s = make(b, Op::VRed, r.phi->ty, r.acc, k(b, U.bytes / S));
      s->imm = (i64)Op::FAdd;
      return s;
    }
    return lanes(b, r.acc, comb(r), false);
  }
  Inst* lanes(Block* b, Inst* acc, Op comb, bool exact = true) {
    if (!isVecFloat(lane) && comb == Op::Add && (caps() & VC_RED)) {
      Inst* s = make(b, Op::VRed, IT_W, acc, k(b, U.bytes / S));
      s->imm = (i64)Op::Add;
      s->aux = exact ? 1 : 0;
      return s;
    }
    u32 n = U.bytes / S;
    Inst* s = make(b, Op::Slot, IT_W);
    s->imm = f->slots.n;
    f->slots.push(Slot{U.bytes, U.align > 16 ? U.align : 16});
    Inst* st = make(b, Op::VStore, IT_VOID, s, acc, k(b, n));
    st->size = (u8)S;
    Inst* v = nullptr;
    u32 W = M.wordBits / 8;
    if (!isVecFloat(lane) && (comb == Op::Or || comb == Op::Xor || comb == Op::And) && S < W && U.bytes % W == 0) {
      for (u32 j = 0; j < U.bytes / W; j++) {
        Inst* l = make(b, Op::Load, IT_W, j ? make(b, Op::Add, IT_W, s, k(b, j * W)) : s);
        l->size = (u8)W;
        v = v ? make(b, comb, IT_W, v, l) : l;
      }
      for (u32 sh = M.wordBits / 2; sh >= 8 * S; sh /= 2)
        v = make(b, comb, IT_W, v, make(b, Op::ShrL, IT_W, v, k(b, sh)));
      return make(b, Op::And, IT_W, v, k(b, (i64)((1ull << (8 * S)) - 1)));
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
  void member(Block* b, Inst* x, Inst* idx, i64 off, Inst* vl) {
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
          Inst* aq = q ? make(b, Op::Add, IT_W, a0, k(b, (i64)q * U.bytes)) : a0;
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
        u32 part = (u32)(off / (U.bytes / S)) % np;
        if (!part) {
          if (x == g.first) {
            g.v = make(b, Op::VLoad, laneType(g.sz), saddr(b, g.base, g.st * g.sz, g.start, idx, off), k(b, U.bytes / g.sz));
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
        Inst* u = make(b, Op::VUnpack, lane, this->whole[mi]);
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
        v = make(b, Op::VField, lane, g.v);
        v->imm = pos;
        v->size = (u8)g.sz;
        v->sign = x->sign;
      } else if (x->sign) {
        // up to the lane's top, arithmetically back
        u32 up = bits - at(pos) - w;
        if (up)
          v = make(b, Op::Shl, lane, v, k(b, up));
        if (bits > w)
          v = make(b, Op::ShrA, lane, v, k(b, bits - w));
      } else {
        // down, masked unless the top of the structure
        if (at(pos))
          v = make(b, Op::ShrL, lane, v, k(b, at(pos)));
        if (at(pos) + w < whole)
          v = make(b, Op::And, lane, v, mask(S));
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
        y = make(b, Op::And, lane, y, mask(S));
      if (at(pos))
        y = make(b, Op::Shl, lane, y, k(b, at(pos)));
      v = v ? make(b, Op::Or, lane, v, y) : y;
    }
    Inst* st = make(b, Op::VStore, IT_VOID, a, v, vl);
    st->size = (u8)(g.st * g.sz);
    st->tc = gtc;
  }

  // a member of a permuted group: the sources loaded at the first, a field
  // permuted from them; the pieces permuted from the fields and stored at the last
  void permMember(Block* b, const Group& g, Inst* x, u32 mi, Inst* idx, i64 off) {
    u8 gtc = groupTc(grp[mi]);
    Inst* a = x == (x->op == Op::Load ? g.first : g.last) ? saddr(b, g.base, g.st * g.sz, g.start, idx, off) : nullptr;
    auto at = [&](u32 q) { return srcOff(g, q) ? make(b, Op::Add, IT_W, a, k(b, srcOff(g, q))) : a; };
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
      vmap[x->id] = tp ? make(b, Op::ShrA, lane, v, k(b, 8 * (S - g.sz))) : v;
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
  Inst* weightedLanes(Block* b, Inst* acc, bool pre) {
    u32 n = U.bytes / S;
    if (caps() & VC_MUL) {
      Vec<u8> data;
      data.reserve(U.bytes);
      for (u32 j = 0; j < n; j++) {
        u64 val = pre ? (u64)(n - 1 - j) : (u64)(n - j);
        for (u32 k = 0; k < S; k++)
          data.push((u8)(val >> (8 * (M.bigEndian ? S - 1 - k : k))));
      }
      Inst* w = rodataVec(std::move(data), lane, S, n, ".Lvwt", b);
      return lanes(b, make(b, Op::Mul, lane, acc, w), Op::Add, false);
    }
    Inst* s = make(b, Op::Slot, IT_W);
    s->imm = f->slots.n;
    f->slots.push(Slot{U.bytes, U.align > 16 ? U.align : 16});
    Inst* st = make(b, Op::VStore, IT_VOID, s, acc, k(b, n));
    st->size = (u8)S;
    Inst* v = nullptr;
    for (u32 j = 0; j < n; j++) {
      u64 wt = pre ? (u64)(n - 1 - j) : (u64)(n - j);
      if (!wt)
        continue;
      Inst* l = make(b, Op::Load, IT_W, j ? make(b, Op::Add, IT_W, s, k(b, j * S)) : s);
      l->size = (u8)S;
      Inst* term = wt == 1 ? l : make(b, Op::Mul, IT_W, l, k(b, (i64)wt));
      v = v ? make(b, Op::Add, IT_W, v, term) : term;
    }
    return v ? v : k(b, 0);
  }
  // fixed width: the induction variables' first vectors from the counter's
  // i0 + j: constants j (i0 + j for a constant i0) loaded from .rodata,
  // plus i0 (with peeling the counter a); their steps a * lanes
  void inductions(Inst* a) {
    u32 L = U.bytes / S;
    i64 c = a->op == Op::Const ? a->imm : 0;
    Vec<u8> data;
    data.reserve(U.bytes);
    for (u32 j = 0; j < L; j++) {
      u64 val = (u64)c + j;
      for (u32 b = 0; b < S; b++)
        data.push((u8)(val >> (8 * (M.bigEndian ? S - 1 - b : b))));
    }
    Inst* v = rodataVec(std::move(data), lane, S, L, ".Lvind");
    vmap[iv->id] = a->op == Op::Const ? v : make(G, Op::Add, lane, v, a == iv ? make(G, Op::VSplat, lane, a) : splat(i0));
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
        d.step = make(G, Op::VSplat, lane, k(G, (i64)((u64)coef[d.x->id] * L)));
    }
  }
  // the vector of lane value x in block b
  Inst* lane1(Block* b, Inst* x) {
    if (x == step)
      return make(b, Op::Add, lane, vec(iv), splat(x->args[1]));
    if (x->op == Op::Phi)
      return phiSel(b, x);
    return x->op == Op::SExt || x->op == Op::ZExt ? ext(b, x) : x->op == Op::Select ? select(b, x)
                                                                                    : laneInst(b, x);
  }

  // one vector of the body for elements idx + off of vl lanes: the blocks in
  // order, each under the OR of its incoming edges' masks unless every path
  // passes it, an edge's mask its block's AND its branch's condition
  void body(Block* b, Inst* idx, i64 off, Inst* vl) {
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
          bm = bm ? make(b, Op::Or, lane, bm, e) : e;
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
            u32 part = (u32)(off / (U.bytes / S)) % np;
            if (!part) {
              Inst* w = vload(b, m, addr(b, m, idx, off), k(b, U.bytes / m.sz), laneType(m.sz));
              if (w->op == Op::VLoad) {
                w->size = (u8)m.sz;
                w->aux = aligned(m);
                if (inVecLoop && curCopies >= 2 && noAliasPair)
                  w->ptr = true;
              }
              whole[j] = w;
            }
            Inst* u = make(b, Op::VUnpack, lane, whole[j]);
            u->imm = part;
            u->size = (u8)m.sz;
            u->sign = x->sign;
            vmap[x->id] = u;
            continue;
          }
          Inst* v = np > 1 ? make(b, Op::VLoad, lane, addr(b, m, idx, off), vl)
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
          vmap[x->id] = m.rev ? make(b, Op::VReverse, v->ty, v) : v;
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
          if (mem[j].rev)
            v = make(b, Op::VReverse, v->ty, v);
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
        } else if (x->op == Op::Br || (x->op == Op::CondBr && x->tgt[0] == x->tgt[1])) {
          for (u32 k = 0; k < R[r]->succs.n; k++)
            emask[eoff[r] + k] = bm;
        } else if (x->op == Op::CondBr) {
          Inst *c = condMask(b, x->args[0]), *t = bm ? make(b, Op::And, lane, bm, c) : c;
          Inst* e = bm ? make(b, Op::Xor, lane, bm, t) : notMask(b, c);
          edges(b, r, [&](u32 k) { return R[r]->succs[k] == x->tgt[0] ? t : e; });
        } else if (x->op == Op::Switch) {
          // the cases' equality masks, the default's where none holds
          Vec<Inst*> eq;
          Inst *v = vec(x->args[0]), *any = nullptr;
          eq.push(nullptr);
          for (u32 k = 1; k < x->args.n; k++) {
            eq.push(make(b, Op::Eq, lane, v, vec(x->args[k])));
            any = any ? make(b, Op::Or, lane, any, eq.back()) : eq.back();
          }
          edges(b, r, [&](u32 k) {
            Inst* m = k ? eq[k] : any ? notMask(b, any)
                                      : nullptr;
            return !m ? bm : bm ? make(b, Op::And, lane, bm, m)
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
  Inst* fits(Block* b, Inst* i, u32 count, bool ordered = false) {
    if (tail)
      count += count ? tail : tail + 1;
    if (!count)
      return make(b, cmp->op, IT_W, i, use(n, b));
    Inst* nv = use(n, b);
    Inst* rem = make(b, Op::Sub, IT_W, nv, i);
    Inst* ge = make(b, Op::LeU, IT_W, k(b, count), rem);
    return ordered ? ge : make(b, Op::And, IT_W, make(b, cmp->op, IT_W, i, nv), ge);
  }
  // the same for a count in a word
  Inst* fitsV(Block* b, Inst* i, Inst* count, bool ordered = false) {
    Inst* c = tail ? make(b, Op::Add, IT_W, count, k(b, tail)) : count;
    Inst* nv = use(n, b);
    Inst* rem = make(b, Op::Sub, IT_W, nv, i);
    Inst* ge = make(b, Op::LeU, IT_W, c, rem);
    return ordered ? ge : make(b, Op::And, IT_W, make(b, cmp->op, IT_W, i, nv), ge);
  }

  // a rotated loop of copies full vectors per step, or of one partial vector
  // per step (copies 0): cur tests the first step; afterwards cur is the
  // exit and i the index there. Scalable units: one whole vector (copies 1)
  // of VLen(WHOLE) lanes for narrow sums, whose lanes stay defined
  void loop(Block*& cur, Inst*& i, u32 copies, Inst* start) {
    u32 lanes = U.bytes / S;
    bool whole = copies && !U.bytes;
    u32 step = copies * lanes;
    bool fixed = copies && U.bytes && !(step & (step - 1)) && step >= 2;
    bool counted = fixed && (M.features & FT_CLOOP);
    Inst* lv = whole ? vlen(cur) : nullptr;
    // with exact lengths the step is a whole vector: the index does not
    // wait for the length of the previous step (with a tail the scalar loop
    // continues from the last index)
    Inst* adv = nullptr;
    if (!copies && U.exact && !tail) {
      adv = make(cur, Op::VLanes, IT_W);
      adv->imm = S;
    }
    // realigned loads: the first aligned vector before the loop, only where it runs
    Block *b = block(), *exit = block(), *pre = streams.n || fixed ? block() : b;

    // With no lookahead the rounded end holds even for zero trips. Round
    // both full-vector loops from the same start so their bounds are invariant.
    bool exactEnd = fixed && !tail && !counted;
    Block* limit = exactEnd ? cur : pre;
    Inst* base = exactEnd ? start : i;
    Inst *trips = nullptr, *zero = nullptr, *ki = nullptr, *ki1 = nullptr, *end = nullptr;
    if (fixed) {
      Inst* rem = make(limit, Op::Sub, IT_W, use(n, limit), base);
      if (tail)
        rem = make(pre, Op::Sub, IT_W, rem, k(pre, tail));
      if (counted) {
        trips = make(pre, Op::ShrL, IT_W, rem, k(pre, __builtin_ctz(step)));
        zero = k(pre, 0);
        ki = make(b, Op::Phi, IT_W);
      } else {
        end = make(limit, Op::Add, IT_W, base, make(limit, Op::And, IT_W, rem, k(limit, -(i64)step)));
      }
    }
    Inst* run = exactEnd ? make(cur, Op::Ne, IT_W, i, end) : whole ? fitsV(cur, i, lv, true)
                                                                   : fits(cur, i, step, true);
    condbr(cur, run, pre, exit);
    Inst* vi = make(b, Op::Phi, IT_W);
    curCopies = copies;
    inVecLoop = true;
    for (Stream& s : streams) {
      s.live = s.parts == 1 || (copies >= s.parts && copies % s.parts == 0);
      s.at = nullptr;
      if (!s.live || !s.carry)
        continue;
      s.prev = s.phi = make(b, Op::Phi, s.ty);
      s.init = make(pre, Op::VLoad, s.ty, addr(pre, s.m, i), k(pre, U.bytes / laneBytes(s.ty)));
      s.init->size = (u8)laneBytes(s.ty);
      s.init->aux = 3;
      if (s.m.op)
        s.init->tc = s.m.op->tc;
    }
    if (pre != b)
      br(pre, b);
    Inst* vl;
    // the accumulators through the loop and its exit, c per reduction:
    // copy j adds to accumulator j % c, those after the first start from
    // the identity
    u32 c = copies >= inter ? inter : 1;
    Vec<Inst*> in, ph, acc;
    for (Red& r : reds) {
      for (u32 j = 0; j < c; j++) {
        in.push(j ? ident(r) : r.acc);
        ph.push(make(b, Op::Phi, isVecTy(r.acc->ty) ? lane : r.acc->ty));
        acc.push(ph.back());
      }
    }
    // fixed width: the induction variables for each copy, copy j < c at j
    // steps from the start, the others c steps after copy j - c
    Vec<Inst*> din, dph, mul, val;
    for (Ind& d : inds) {
      din.push(d.cur);
      dph.push(make(b, Op::Phi, lane));
      mul.push(nullptr);
      mul.push(d.step);
      for (u32 j = 2; j <= c; j++)
        mul.push(make(G, Op::VSplat, lane, k(G, (i64)((u64)coef[d.x->id] * (lanes * j)))));
    }
    // narrow sums: the steps left until the lanes go to the words
    bool fl = flushAt && copies;
    Inst* cnt = nullptr;
    u32 steps = fl ? flushAt / ((copies + c - 1) / c) : 0;
    Vec<Inst*> wph;
    if (fl) {
      cnt = make(b, Op::Phi, IT_W);
      for (u32 q = 0; q < reds.n; q++)
        wph.push(make(b, Op::Phi, IT_W));
    }
    if (copies) {
      vl = whole ? vlen(b) : k(b, lanes);
      for (u32 j = 0; j < copies; j++) {
        for (u32 q = 0; q < inds.n; q++) {
          Inst* v = !j ? dph[q] : j < c ? make(b, Op::Add, lane, dph[q], mul[q * (c + 1) + j])
                                        : make(b, Op::Add, lane, val[(j - c) * inds.n + q], mul[q * (c + 1) + c]);
          val.push(v);
          vmap[inds[q].x->id] = v;
        }
        for (u32 q = 0; q < reds.n; q++)
          reds[q].acc = acc[q * c + j % c];
        body(b, vi, (i64)j * lanes, vl);
        for (u32 q = 0; q < reds.n; q++)
          acc[q * c + j % c] = reds[q].acc;
      }
      for (u32 q = 0; q < inds.n; q++)
        inds[q].cur = make(b, Op::Add, lane, val[(copies - c) * inds.n + q], mul[q * (c + 1) + c]);
    } else {
      for (u32 q = 0; q < reds.n; q++)
        reds[q].acc = acc[q];
      for (u32 q = 0; q < inds.n; q++)
        inds[q].cur = dph[q];
      Inst* end = tail ? make(b, Op::Sub, IT_W, use(n, b), k(b, tail)) : use(n, b);
      vl = make(b, Op::VLen, IT_W, make(b, Op::Sub, IT_W, end, vi));
      vl->imm = S;
      body(b, vi, 0, vl);
      for (u32 q = 0; q < reds.n; q++)
        acc[q] = reds[q].acc;
    }
    Inst* vi1 = make(b, Op::Add, IT_W, vi, whole ? vl : copies ? k(b, step)
                                                    : adv      ? adv
                                                               : vl);
    if (counted)
      ki1 = make(b, Op::Add, IT_W, ki, k(b, 1));
    // flushes: each accumulator's lanes added to its word, then the identity
    Block* latch = b;
    Vec<Inst*> wend;
    if (fl) {
      Block *F = block(), *J = block();
      Inst* c1 = make(b, Op::Sub, IT_W, cnt, k(b, 1));
      condbr(b, make(b, Op::Eq, IT_W, c1, k(b, 0)), F, J);
      Inst* zero = splatK(zeroSplat, 0);
      Vec<Inst*> wf;
      for (u32 q = 0; q < reds.n; q++) {
        Inst* w = wph[q];
        for (u32 j = 0; j < c; j++)
          w = make(F, Op::Add, IT_W, w, whole ? sum(F, acc[q * c + j], vl) : this->lanes(F, acc[q * c + j], Op::Add));
        wf.push(w);
      }
      br(F, J);
      for (u32 q = 0; q < reds.n; q++) {
        for (u32 j = 0; j < c; j++)
          acc[q * c + j] = make(J, Op::Phi, lane, acc[q * c + j], zero);
        wend.push(make(J, Op::Phi, IT_W, wph[q], wf[q]));
        addArg(wph[q], reds[q].wide);
        addArg(wph[q], wend[q]);
      }
      addArg(cnt, k(G, steps));
      addArg(cnt, make(J, Op::Phi, IT_W, c1, k(G, steps)));
      latch = J;
    }
    bool wred = whole && !fl && hasDep();
    Block* lxit = (fl || wred) ? block() : exit;
    if (counted) {
      condbr(latch, make(latch, Op::LtU, IT_W, ki1, trips), b, lxit);
      addArg(ki, zero);
      addArg(ki, ki1);
    } else if (end)
      condbr(latch, make(latch, Op::Ne, IT_W, vi1, end), b, lxit);
    else
      condbr(latch, whole ? fitsV(latch, vi1, vl, true) : fits(latch, vi1, step, true), b, lxit);
    addArg(vi, i);
    addArg(vi, vi1);
    for (Stream& s : streams)
      if (s.live && s.carry) {
        addArg(s.phi, s.init);
        addArg(s.phi, s.prev);
      }
    // flushed sums: reduce the accumulators on the loop-exit edge only
    Vec<Inst*> wout;
    if (fl) {
      for (u32 q = 0; q < reds.n; q++) {
        Inst* w = wend[q];
        for (u32 j = 0; j < c; j++)
          w = make(lxit, Op::Add, IT_W, w, whole ? sum(lxit, acc[q * c + j], lv) : this->lanes(lxit, acc[q * c + j], Op::Add));
        wout.push(w);
      }
      br(lxit, exit);
    } else if (wred) {
      wout.resize(reds.n);
      Inst* total = make(lxit, Op::Sub, IT_W, vi1, i);
      for (u32 q = 0; q < reds.n; q++) {
        Red& r = reds[q];
        if (r.dep == ~0u)
          continue;
        Inst* sp = make(lxit, Op::VRed, IT_W, acc[q], lv);
        sp->imm = (i64)Op::Add;
        Inst* w0 = r.pre ? make(lxit, Op::Sub, IT_W, lv, k(lxit, 1)) : lv;
        Inst* w = make(lxit, Op::Sub, lane, make(lxit, Op::VSplat, lane, w0), make(lxit, Op::VIota, lane, k(lxit, 0), lv));
        Inst* sw = make(lxit, Op::VRed, IT_W, make(lxit, Op::Mul, lane, acc[r.dep], w), lv);
        sw->imm = (i64)Op::Add;
        Inst* ta = make(lxit, Op::Mul, IT_W, total, reds[r.dep].wide);
        Inst* tp = make(lxit, Op::Mul, IT_W, sp, lv);
        wout[q] = make(lxit, Op::Add, IT_W, make(lxit, Op::Add, IT_W, r.wide, ta), make(lxit, Op::Add, IT_W, tp, sw));
      }
      for (u32 q = 0; q < reds.n; q++) {
        Red& r = reds[q];
        if (r.dep != ~0u)
          continue;
        u8 ty = isFloat(r) ? r.phi->ty : (u8)IT_W;
        Inst* s = make(lxit, Op::VRed, ty, acc[q], lv);
        s->imm = (i64)comb(r);
        if (r.op->op != Op::Add && r.op->op != Op::Sub && !isFloat(r) && 8 * S < M.wordBits)
          s = make(lxit, Op::And, IT_W, s, k(lxit, (i64)((1ull << (8 * S)) - 1)));
        wout[q] = make(lxit, comb(r), ty, r.wide, s);
      }
      br(lxit, exit);
    }
    Inst* e = exactEnd ? end : make(exit, Op::Phi, IT_W, i, vi1);
    for (u32 j = 0; j < inds.n; j++) {
      addArg(dph[j], din[j]);
      addArg(dph[j], inds[j].cur);
      inds[j].cur = make(exit, Op::Phi, lane, din[j], inds[j].cur);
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
  // masked 64-byte ZMM stores stall on short tails; keep masked partial tail
  // for read-only / scalable loops
  bool usePartial() const {
    return !reverse && U.partial && (!U.bytes || (!reds.n && !(U.bytes >= 64 && hasStores() && S >= 4))) && !anyPerm();
  }
  // single half-width (256-bit YMM) epilogue step for wide AVX-512 store loops
  bool useHalf() const {
    if (!(U.bytes >= 64 && !reverse && !usePartial() && hasStores() && S >= 4 && !reds.n && !anyPerm() && !streams.n && !inds.n && !tail))
      return false;
    if (U.bytes / S < 4)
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
  Inst* vectors(Block*& cur, bool pl, Block* after, Vec<Inst*>& result) {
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
      u32 lanes = U.bytes / S;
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
                inds[q].cur = make(cur, Op::Add, lane, inds[q].cur, inds[q].step);
            }
            for (u32 q = 0; q < reds.n; q++) {
              for (u32 w = 1; w < c; w *= 2)
                for (u32 j = 0; j + w < c; j += 2 * w)
                  acc[q * c + j] = make(cur, comb(reds[q]), acc[q * c + j]->ty, acc[q * c + j], acc[q * c + j + w]);
              reds[q].acc = acc[q * c];
            }
            i = make(cur, Op::Add, IT_W, i, k(cur, step));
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
        Inst* ni = make(t, Op::Add, IT_W, i, k(t, step));
        br(t, exit);
        Inst* e = make(exit, Op::Phi, IT_W);
        addArg(e, i);
        addArg(e, ni);
        i = e;
        cur = exit;
      };
      u32 unroll = U.bytes >= 64 && !reds.n && S >= 4 ? 2 : 4;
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
          Inst* half = make(cur, Op::Eq, IT_W, make(cur, Op::And, IT_W, a, k(cur, U.bytes - 1)), k(cur, U.bytes / 2));
          Inst* cond = make(cur, Op::And, IT_W, fits(cur, i, lanes / 2, true), half);
          condbr(cur, cond, t, exit);
          curCopies = 0;
          body(t, i, 0, k(t, lanes / 2));
          Inst* ni = make(t, Op::Add, IT_W, i, k(t, lanes / 2));
          br(t, exit);
          Inst* e = make(exit, Op::Phi, IT_W);
          addArg(e, i);
          addArg(e, ni);
          i = e;
          cur = exit;
          peeled = true;
        }
      }
      emitStep(unroll);
      if (!knownTrips && unroll == 2 && !reds.n && !streams.n && !inds.n && !tail)
        once(lanes);
      else
        emitStep(1);
      if (usePartial()) {
        if (!knownTrips || remTrips) {
          Block *t = block(), *exit = block();
          condbr(cur, fits(cur, i, 0), t, exit);
          Inst* end = tail ? make(t, Op::Sub, IT_W, use(n, t), k(t, tail)) : use(n, t);
          Inst* vl = make(t, Op::VLen, IT_W, make(t, Op::Sub, IT_W, end, i));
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
            Inst* e = make(exit, Op::Phi, IT_W);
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
            total = make(cur, Op::Sub, IT_W, i, iStart);
          Inst* sp = lanes(cur, r.acc, Op::Add, false);
          Inst* sw = weightedLanes(cur, reds[r.dep].acc, r.pre);
          Inst* ta = make(cur, Op::Mul, IT_W, total, reds[r.dep].wide);
          Inst* tp = make(cur, Op::Mul, IT_W, sp, k(cur, U.bytes / S));
          v = make(cur, Op::Add, IT_W, make(cur, Op::Add, IT_W, r.wide, ta), make(cur, Op::Add, IT_W, tp, sw));
        } else if (flushAt) {
          v = r.wide;
        } else {
          v = dotOnly() ? r.acc : lanes(cur, r);
          if (!isFloat(r) || r.wide->op != Op::Const || r.wide->imm)
            v = make(cur, comb(r), isFloat(r) ? r.phi->ty : (u8)IT_W, r.wide, v);
        }
      }
      if (r.ext) {
        v = make(cur, r.ext->op, IT_W, v);
        v->imm = r.ext->imm;
      }
      result.push(v);
    }
    br(cur, after);
    return i;
  }

  void transform() {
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
    // partial vectors (or exact-multiple half-width tails) leave directly to X
    bool halfExact = !tail && useHalf() && rolled % (U.bytes / S / 2) == 0;
    bool phis = false;
    for (Inst* x : X->insts)
      phis |= !x->dead && x->op == Op::Phi;
    if ((usePartial() || halfExact) && (X->preds.n != 1 || phis)) {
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
      a = a ? make(GC, Op::Or, IT_W, a, unsafe[j]) : unsafe[j];
    }
    if (pl) {
      // peeling for alignment (Bik, Girkar, Grey and Tian, IJPP 2002; GCC,
      // LLVM): H enters the vector loops at an aligned mem[peel], never after a failed check
      Inst* want = any ? make(GC, Op::Mul, IT_W, any, k(GC, U.align)) : k(GC, 0);
      // not congruent but free of overlap (alt): the unaligned vector loops
      Inst *ov = nullptr, *na = nullptr;
      for (u32 j = 0; alt && !ra && j < unsafe.n; j++) {
        Inst*& a = j < nov ? ov : na;
        a = a ? make(GC, Op::Or, IT_W, a, unsafe[j]) : unsafe[j];
      }
      if (ov)
        na = make(GC, Op::And, IT_W, na, make(GC, Op::Xor, IT_W, ov, k(GC, 1)));
      if (na && !known)
        na = make(GC, Op::And, IT_W, na, make(GC, cmp->op, IT_W, use(i0, GC), use(n, GC)));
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
      Inst* m = make(H, Op::And, IT_W, addr(H, mem[peel], iv), k(H, U.align - 1));
      condbr(H, make(H, Op::Eq, IT_W, m, want), D, H2);
      Block* Q = ra ? block() : G;
      condbr(D, fits(D, iv, U.bytes / S), Q, H2);
      if (ra)
        condbr(Q, soft, GU, G);
    } else if (!ordered) {
      Inst* lt = make(GC, cmp->op, IT_W, use(i0, GC), use(n, GC));
      if (any) {
        any = make(GC, Op::Or, IT_W, any, make(GC, Op::Xor, IT_W, lt, k(GC, 1)));
        Inst* gb = make(GC, Op::CondBr, IT_VOID, any);
        gb->tgt[0] = H;
        gb->tgt[1] = G;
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
  Block *H = nullptr, *L = nullptr, *P = nullptr;
  Vec<Block*> chain;
  Vec<u8> in;
  Inst *iv = nullptr, *inc = nullptr, *bound = nullptr;
  u32 S = 0;
  u8 lane = IT_VOID;
  Vec<u8> role;  // 1 lane value, 2 address, 3 increment, 4 bound compare
  struct Mem {
    Inst* op;
    Inst* base;
    i64 disp;
  };
  Vec<Mem> mem;
  Vec<Inst*> vmap, splats, inP;
  Inst* signSplat = nullptr;
  static const u32 PAGE = 4096;  // the smallest page of every target

  bool ff;  // first-faulting loads: lane 0 safe is enough
  EarlyExit(IRModule& m, IRFunc* fn) : VecBase(m, fn), ff(m.vec.partial && m.vec.ff) {}

  bool inLoop(Inst* x) { return x->bb->id < in.n && in[x->bb->id]; }
  bool invariant(Inst* x) { return !inLoop(x) || constLike(x); }
  u32 caps() const { return U.caps[lane - IT_V8]; }

  bool address(Inst* a, Inst*& base, i64& disp) {
    disp = 0;
    while (a->op == Op::Add && isC(a->args[1]) && inLoop(a)) {
      disp = (i64)((u64)disp + (u64)a->args[1]->imm);
      role[a->id] = 2;
      a = a->args[0];
    }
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

  // whether word x is known to fit in b bits (signed or unsigned)
  bool fitsBits(Inst* x, u32 b, bool sign) {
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
  bool cmpFits(Inst* x) {
    if (x->args[0]->ty != IT_W || x->args[1]->ty != IT_W)
      return false;
    bool uns = x->op == Op::LtU || x->op == Op::LeU, eq = x->op == Op::Eq || x->op == Op::Ne;
    auto both = [&](u32 bits, bool sign) { return fitsBits(x->args[0], bits, sign) && fitsBits(x->args[1], bits, sign); };
    if (x->imm == 32 && !(eq ? both(32, false) || both(32, true) : both(32, !uns)))
      return false;
    u32 bits = 8 * S;
    return eq ? both(bits, false) || both(bits, true) : both(bits, !uns);
  }
  bool laneOp(Inst* x) {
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

  bool analyze(Block* h, const Vec<i32>& domOrder, const Vec<i32>& domIdom) {
    H = h;
    if (H->preds.n < 2 || (U.align && !U.alignOpt) || (!ff && !U.bytes))
      return false;
    // the loop: blocks reaching the latch without passing H, the other
    // predecessors enter it (through a preheader made by transform)
    for (Block* p : H->preds)
      if (p != H && p->id < domOrder.n && domOrder[p->id] >= 0 && irDominates(domIdom, H, p)) {
        L = p;
        break;
      }
    if (!L)
      return false;
    in.resize(f->blocks.n);
    in.fill(0);
    in[H->id] = 1;
    in[L->id] = 1;
    u32 nloop = 2;
    Vec<Block*> work;
    work.push(L);
    while (work.n) {
      Block* b = work.back();
      work.pop();
      for (Block* q : b->preds)
        if (!in[q->id]) {
          in[q->id] = 1;
          if (++nloop > 9)
            return false;
          work.push(q);
        }
    }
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
    if (nloop != chain.n)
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
    u32 pl = 0;
    while (H->preds[pl] != L)
      pl++;
    inc = iv->args[pl];
    if (inc->op != Op::Add || inc->args[0] != iv || !isC(inc->args[1]) || inc->args[1]->imm != 1 || !inLoop(inc))
      return false;
    role.resize(f->nextId);
    role.fill(0);
    role[inc->id] = 3;
    // loads fix the lane size
    for (Block* b : chain)
      for (Inst* x : b->insts) {
        if (x->dead)
          continue;
        if (x->op == Op::Phi && x != iv)
          return false;
        if (x->op == Op::Store || isCall(x->op) || x->op == Op::Syscall || x->op == Op::Asm || x->op == Op::VLoad || x->op == Op::VStore)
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
  static Inst* root(Inst* a, bool& object) {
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
  bool recentlyStored() {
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

  Inst* make(Block* b, Op op, u8 ty, Inst* a = nullptr, Inst* c = nullptr) {
    return makeAt(b, b == P, op, ty, H->term()->loc, a, c);
  }
  Inst* k(Block* b, i64 v) { return makeConst(b, b == P, v, H->term()->loc); }
  // ski rental (Karlin, Manasse, Rudolph and Sleator, "Competitive snoopy
  // caching", 1988): scalar steps until they cost what a vector attempt
  // does (made's blocks but skip0..skip1), its words from lanes at the unit's xfer
  u32 rent(u32 skip0, u32 skip1) {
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
  Block* blockAfter(Block* after) {
    Block* b = f->A.make<Block>();
    made.push(b);
    b->sealed = b->reachable = true;
    u32 at = 0;
    while (f->blocks[at] != after)
      at++;
    f->blocks.insert(at + 1, b);
    f->cfgEpoch++;
    return b;
  }
  void condbr(Block* a, Inst* c, Block* t, Block* e) { emitCondBr(a, c, t, e, H->term()->loc); }
  // an invariant in P: constants, slots and globals of the loop are copied
  Inst* inv(Inst* x) {
    if (!inLoop(x))
      return x;
    if (inP[x->id])
      return inP[x->id];
    Inst* y = make(P, x->op, x->ty);
    y->imm = x->imm;
    return inP[x->id] = y;
  }
  Inst* vec(Inst* x) {
    if (laneValue(x))
      return vmap[x->id];
    if (!splats[x->id])
      splats[x->id] = make(P, Op::VSplat, lane, inv(x));
    return splats[x->id];
  }
  Inst* elem(Block* b, const Mem& m, Inst* idx) {
    Inst* s = S == 1 ? idx : make(b, Op::Shl, IT_W, idx, k(b, S == 2 ? 1 : S == 4 ? 2
                                                                                  : 3));
    Inst* a = make(b, Op::Add, IT_W, inv(m.base), s);
    return m.disp ? make(b, Op::Add, IT_W, a, k(b, m.disp)) : a;
  }

  void transform() {
    // first-faulting units check one lane, the vector holds the lanes all loads read
    u32 lanes = ff ? 1 : U.bytes / S;
    // a preheader for the splats as the Vectorizer's
    Vec<u32> ks;
    for (u32 k = 0; k < H->preds.n; k++)
      if (H->preds[k] != L)
        ks.push(k);
    P = H->preds[ks[0]];
    if (ks.n > 1 || (P->succs.n != 1 && otherLoop(f, P, H)))
      P = splitEdges(M, f, H, ks, nullptr, H->term()->loc);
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
    Inst* ei = make(E, Op::Phi, IT_W);
    addArg(ei, inc);
    auto misalign = [&](Block* b, Inst* i) { return make(b, Op::And, IT_W, elem(b, mem[(u32)al], i), k(b, U.bytes - 1)); };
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
          Inst* le = make(cur, c->op == Op::LtS ? Op::LeS : Op::LeU, IT_W, vi, (*lims)[bi++]);
          le->imm = c->imm;
          check(le);
          continue;
        }
        Inst* nv = inv(c->args[1]);
        Inst* lt = make(cur, c->op, IT_W, vi, nv);
        lt->imm = c->imm;
        check(lt);
        Inst* rem = make(cur, Op::Sub, IT_W, nv, vi);
        Inst* ge = make(cur, Op::LeU, IT_W, k(cur, step), rem);
        ge->imm = c->imm;
        check(ge);
      }
      for (u32 j = 0; j < mem.n; j++) {
        // the first lane of a load in H is what the scalar loop loads next
        if (ff && mem[j].op->bb == H)
          continue;
        const Mem& a = mem[aligned ? (u32)al : j];
        bool seen = aligned && unroll == 1 && a.base == mem[j].base && mem[j].disp == a.disp;
        for (u32 e = 0; e < j; e++)
          seen |= mem[e].base == mem[j].base && mem[e].disp == mem[j].disp;
        if (seen)
          continue;
        Inst* prev = make(cur, Op::Sub, IT_W, vi, k(cur, 1));
        Inst* low = make(cur, Op::And, IT_W, elem(cur, mem[j], prev), k(cur, PAGE - 1));
        check(make(cur, Op::LeU, IT_W, low, k(cur, (i64)PAGE - (i64)(step + 1) * S)));
      }
      // the body continues in the last check's block
      Block* VB = cur;
      Inst* got = nullptr;
      Inst* all = body(VB, vi, got);
      if (unroll == 4) {
        Inst* a1 = body(VB, make(VB, Op::Add, IT_W, vi, k(VB, lanes)), got);
        Inst* a2 = body(VB, make(VB, Op::Add, IT_W, vi, k(VB, 2 * lanes)), got);
        Inst* a3 = body(VB, make(VB, Op::Add, IT_W, vi, k(VB, 3 * lanes)), got);
        all = make(VB, Op::And, all->ty, make(VB, Op::And, all->ty, all, a1), make(VB, Op::And, all->ty, a2, a3));
      }
      Inst* go = make(VB, Op::VAll, IT_W, all);
      // down to the aligned index (at least one element on) only when continuing;
      // in an aligned loop, a continuation block lets vn coalesce into vi
      Block* VC = al >= 0 ? blockAfter(VB) : nullptr;
      Block* VNext = VC ? VC : VB;
      Inst* vn = make(VNext, Op::Add, IT_W, vi, got ? got : k(VNext, step));
      if (VC) {
        if (!aligned) {
          Inst* m = misalign(VC, vn);
          vn = make(VC, Op::Sub, IT_W, vn, S == 1 ? m : make(VC, Op::ShrL, IT_W, m, k(VC, S == 2 ? 1 : S == 4 ? 2
                                                                                                              : 3)));
        }
        Inst* j = make(VC, Op::Br, IT_VOID);
        j->tgt[0] = back;
        edge(VC, back);
      }
      addArg(x, vn);
      // a lane that stops: the scalar step at its index leaves the loop, as
      // every lane before it continues on all conditions (no stores)
      Block* VX = blockAfter(VC ? VC : VB);
      condbr(VB, go, VC ? VC : back, VX);
      if (unroll > 1) {
        Block* curX = VX;
        for (u32 u = 0; u < unroll; u++) {
          Inst* base = u ? make(curX, Op::Add, IT_W, vi, k(curX, u * lanes)) : vi;
          Inst* m = body(curX, base, got);
          Block* hit = u + 1 < unroll ? blockAfter(curX) : curX;
          Block* nxt = u + 1 < unroll ? blockAfter(hit) : nullptr;
          if (nxt)
            condbr(curX, make(curX, Op::VAll, IT_W, m), nxt, hit);
          Inst* at = make(hit, Op::Add, IT_W, base, make(hit, Op::VFirst, IT_W, m));
          Inst* j = make(hit, Op::Br, IT_VOID);
          j->tgt[0] = H;
          edge(hit, H);
          addArg(iv, at);
          curX = nxt;
        }
      } else {
        Inst* at = make(VX, Op::Add, IT_W, vi, make(VX, Op::VFirst, IT_W, ff || U.partial ? body(VX, vi, got) : all));
        Inst* j = make(VX, Op::Br, IT_VOID);
        j->tgt[0] = H;
        edge(VX, H);
        addArg(iv, at);
      }
    };
    if (al < 0) {
      loop(E, ei, false, E, ei);
      probe(E, ei, ff || U.xfer ? rent(0, 0) : 0);
      return;
    }
    Block *VAP = blockAfter(E), *VU = blockAfter(VAP);
    condbr(E, make(E, Op::Eq, IT_W, misalign(E, ei), k(E, 0)), VAP, VU);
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
      Inst* lt = make(cur, c->op, IT_W, ei, nv);
      lt->imm = c->imm;
      Block* next = blockAfter(cur);
      condbr(cur, lt, next, H);
      addArg(iv, ei);
      cur = next;
      Inst* rem = make(cur, Op::Sub, IT_W, nv, ei);
      Inst* ge = make(cur, Op::LeU, IT_W, k(cur, stepA), rem);
      ge->imm = c->imm;
      Block* next2 = blockAfter(cur);
      condbr(cur, ge, next2, H);
      addArg(iv, ei);
      cur = next2;
      lims.push(make(cur, Op::Sub, IT_W, nv, k(cur, stepA)));
    }
    Block* VA = cur;
    Inst* vi = make(VA, Op::Phi, IT_W);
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
  void probe(Block* E, Inst* ei, u32 kc) {
    u32 pk = 0;
    while (H->preds[pk] != P)
      pk++;
    Inst* j0 = iv->args[pk];
    if (!kc)
      return;
    Inst* lim = make(P, Op::Add, IT_W, j0, k(P, kc));
    Vec<Block*> copy;
    for (u32 c = 0; c <= chain.n; c++) {
      Block* b = f->A.make<Block>();
      b->sealed = b->reachable = true;
      f->blocks.push(b);
      copy.push(b);
    }
    // X: where the copy would leave, the original step at the same index
    Block* X = copy.back();
    moveEdge(f, P, H, copy[0]);
    Inst* j = make(copy[0], Op::Phi, IT_W, j0);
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
        y->size = x->size;
        y->sign = x->sign;
        y->aux = x->aux;
        y->vol = x->vol;
        y->ptr = x->ptr;
        y->tc = x->tc;
        y->loc = x->loc;
        for (Inst* a : x->args)
          addArg(y, mapped(a));
        map.resize(f->nextId);
        map[x->id] = y;
      }
      if (b == L) {
        Inst* jn = mapped(inc);
        condbr(d, make(d, Op::LtS, IT_W, jn, lim), copy[0], E);
        addArg(j, jn);
        addArg(ei, jn);
        break;
      }
      Inst* t = b->term();
      bool on = in[t->tgt[0]->id];
      condbr(d, mapped(t->args[0]), on ? copy[c + 1] : X, on ? X : copy[c + 1]);
    }
    Inst* x = make(X, Op::Br, IT_VOID);
    x->tgt[0] = H;
    edge(X, H);
    addArg(iv, j);
  }

  // the vector body in block b for elements idx..: loads, lane operations,
  // and the and of the conditions' continue masks. First-faulting units load first
  // (first-faulting, the lanes below the bound), then work on the lanes all
  // loads read: their number is got
  Inst* body(Block* VB, Inst* vi, Inst*& got) {
    bool part = ff;
    Inst* vl;
    if (part) {
      Inst* rem = bound ? make(VB, Op::Sub, IT_W, inv(bound->args[1]), vi) : k(VB, (i64)1 << 30);
      vl = make(VB, Op::VLen, IT_W, rem);
      vl->imm = S;
    } else {
      vl = k(VB, U.bytes / S);
    }
    Inst* all = nullptr;
    for (u32 pass = part ? 0 : 1; pass < 2; pass++) {
      if (part && pass == 1) {
        Inst* n = make(VB, Op::VLoaded, IT_W, vl);
        n->imm = S;
        got = make(VB, Op::VLen, IT_W, n);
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
                Inst* v = make(VB, Op::VLoad, lane, elem(VB, m, vi), vl);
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
            if (x->op == Op::Eq || x->op == Op::Ne) {
              Inst* e = make(VB, Op::Eq, lane, vec(x->args[0]), vec(x->args[1]));
              vmap[x->id] = x->op == Op::Ne ? make(VB, Op::Not, lane, e) : e;
              continue;
            }
            if (x->op == Op::LtS || x->op == Op::LeS || x->op == Op::LtU || x->op == Op::LeU) {
              Inst *a = x->args[0], *c = x->args[1];
              u32 bits = 8 * S;
              u64 half = 1ull << (bits - 1);
              i64 smin = bits == 64 ? INT64_MIN : -(i64)half, smax = (i64)(half - 1);
              u64 umax = bits == 64 ? ~0ull : (1ull << bits) - 1;
              auto splatAdj = [&](i64 v) {
                if (!splats[x->id])
                  splats[x->id] = make(P, Op::VSplat, lane, k(P, v));
                return splats[x->id];
              };
              if (x->op == Op::LeS && a->op == Op::Const && a->imm > smin) {
                vmap[x->id] = make(VB, Op::LtS, lane, splatAdj(a->imm - 1), vec(c));
              } else if (x->op == Op::LeS && c->op == Op::Const && c->imm < smax) {
                vmap[x->id] = make(VB, Op::LtS, lane, vec(a), splatAdj(c->imm + 1));
              } else if (x->op == Op::LtU || x->op == Op::LeU) {
                bool le = x->op == Op::LeU;
                if (caps() & VC_LTU) {
                  if (le && a->op == Op::Const && (u64)a->imm > 0)
                    vmap[x->id] = make(VB, Op::LtU, lane, splatAdj((i64)((u64)a->imm - 1)), vec(c));
                  else if (le && c->op == Op::Const && (u64)c->imm < umax)
                    vmap[x->id] = make(VB, Op::LtU, lane, vec(a), splatAdj((i64)((u64)c->imm + 1)));
                  else {
                    Inst *p = vec(a), *q = vec(c);
                    Inst* m = le ? make(VB, Op::LtU, lane, q, p) : make(VB, Op::LtU, lane, p, q);
                    vmap[x->id] = le ? make(VB, Op::Not, lane, m) : m;
                  }
                } else if (c->op == Op::Const && (u64)c->imm == (le ? half - 1 : half)) {
                  vmap[x->id] = make(VB, Op::LtS, lane, splatAdj(-1), vec(a));
                } else if (a->op == Op::Const && (u64)a->imm == (le ? half : half - 1)) {
                  vmap[x->id] = make(VB, Op::LtS, lane, vec(c), splatAdj(0));
                } else {
                  bool flip = !(fitsBits(a, bits - 1, false) && fitsBits(c, bits - 1, false));
                  auto xored = [&](Inst* v) {
                    if (!flip)
                      return v;
                    if (!signSplat)
                      signSplat = make(P, Op::VSplat, lane, k(P, (i64)half));
                    return make(VB, Op::Xor, lane, v, signSplat);
                  };
                  auto adjC = [&](u64 v) { return splatAdj((i64)(flip ? (v ^ half) : v)); };
                  if (le && a->op == Op::Const && (u64)a->imm > 0) {
                    vmap[x->id] = make(VB, Op::LtS, lane, adjC((u64)a->imm - 1), xored(vec(c)));
                  } else if (le && c->op == Op::Const && (u64)c->imm < umax) {
                    vmap[x->id] = make(VB, Op::LtS, lane, xored(vec(a)), adjC((u64)c->imm + 1));
                  } else {
                    Inst* p = a->op == Op::Const ? adjC((u64)a->imm) : xored(vec(a));
                    Inst* q = c->op == Op::Const ? adjC((u64)c->imm) : xored(vec(c));
                    Inst* m = le ? make(VB, Op::LtS, lane, q, p) : make(VB, Op::LtS, lane, p, q);
                    vmap[x->id] = le ? make(VB, Op::Not, lane, m) : m;
                  }
                }
              } else {
                Inst *p = vec(a), *q = vec(c);
                bool le = x->op == Op::LeS;
                Inst* m = le ? make(VB, Op::LtS, lane, q, p) : make(VB, Op::LtS, lane, p, q);
                vmap[x->id] = le ? make(VB, Op::Not, lane, m) : m;
              }
              continue;
            }
            vmap[x->id] = make(VB, x->op, lane, vec(x->args[0]), x->args.n > 1 ? vec(x->args[1]) : nullptr);
          } else if (x->op == Op::CondBr) {
            Inst* c = x->args[0];
            bool onTrue = in[x->tgt[0]->id];
            if (role[c->id] == 4)
              continue;
            Inst* vm = vmap[c->id];
            Inst* m = onTrue ? vm : vm->op == Op::Not && vm->bb == VB ? vm->args[0]
                                                                      : make(VB, Op::Not, lane, vm);
            all = all ? make(VB, Op::And, lane, all, m) : m;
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
  Vec<Block*> heads;
  auto hasBackEdge = [&](Block* h) {
    if (h->preds.n < 2)
      return false;
    ensureDominators(f);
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
  Vec<u32> vis;
  Vec<Block*> stk;
  u32 visGen = 0;
  auto isNested = [&](Block* h) {
    ensureDominators(f);
    if (h->id >= f->domOrder.n || f->domOrder[h->id] < 0)
      return false;
    if (vis.n < f->blocks.n) {
      u32 old = vis.n;
      vis.resize(f->blocks.n);
      for (u32 i = old; i < vis.n; i++)
        vis[i] = 0;
    }
    for (Block* o : heads) {
      if (o == h || o->id >= f->domOrder.n || f->domOrder[o->id] < 0 || !irDominates(f->domIdom, o, h))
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
        if (x == h)
          return true;
        for (Block* p : x->preds)
          if (p->id < vis.n && vis[p->id] != gen) {
            vis[p->id] = gen;
            stk.push(p);
          }
      }
    }
    return false;
  };
  bool any = false;
  for (Block* h : heads) {
    if (any && !hasBackEdge(h))
      continue;
    bool nest = isNested(h);
    Vectorizer v(m, f);
    v.nested = nest;
    if (v.analyze(h) && v.feasible() && v.profitable()) {
      v.transform();
      any = true;
      continue;
    }
    // a loop unrolled by hand, rolled up again for the vector loop
    Rerolled r;
    if (!reroll(m, f, h, r))
      continue;
    any = true;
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
      heads.clear();
      for (Block* b : f->blocks)
        if (hasBackEdge(b))
          heads.push(b);
    }
    bool earlyAny = false;
    for (Block* h : heads) {
      if (earlyAny && !hasBackEdge(h))
        continue;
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
  Vec<u32> pos;

  struct Addr {
    Inst* base = nullptr;
    Inst* idx = nullptr;
    u32 sh = 0;
    i64 off = 0;
  };

  struct Pair {
    Inst* v0;
    Inst* v1;
    Inst* vec;
  };
  Vec<Pair> pairMap;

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
    Inst* v0;
    Inst* v1;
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
  static bool sameObj(Inst* a, Inst* b) {
    return a == b || (a && b && a->op == b->op && (a->op == Op::Slot || a->op == Op::Global) && a->imm == b->imm);
  }
  static bool isObj(Inst* x) { return x && (x->op == Op::Slot || x->op == Op::Global); }

  void reindex() {
    pos.resize(f->nextId);
    for (u32 k = 0; k < B->insts.n; k++)
      pos[B->insts[k]->id] = k;
  }

  static Inst* peelConst(Inst* x, i64& off) {
    for (u32 d = 0; d < 8 && x->op == Op::Add; d++)
      if (isC(x->args[1])) {
        off += x->args[1]->imm;
        x = x->args[0];
      } else if (isC(x->args[0])) {
        off += x->args[0]->imm;
        x = x->args[1];
      } else
        break;
    return x;
  }

  static Addr decomp(Inst* a) {
    Addr r;
    a = peelConst(a, r.off);
    if (a->op == Op::Add) {
      u32 s = a->args[0]->op == Op::Shl && a->args[1]->op != Op::Shl ? 1 : 0;
      Inst *b = a->args[s], *ix = a->args[1 - s];
      u32 sh = 0;
      i64 extra = 0;
      for (u32 d = 0; d < 4; d++)
        if (ix->op == Op::Shl && isC(ix->args[1]) && ix->args[1]->imm >= 0 && sh + ix->args[1]->imm <= 8) {
          sh += (u32)ix->args[1]->imm;
          i64 c = 0;
          ix = peelConst(ix->args[0], c);
          extra += c << sh;
        } else
          break;
      if (sh) {
        r.base = b;
        r.idx = ix;
        r.sh = sh;
        r.off += extra;
        return r;
      }
    }
    r.base = a;
    return r;
  }

  static bool adjacent(const Addr& a, const Addr& b) {
    return sameObj(a.base, b.base) && a.idx == b.idx && a.sh == b.sh && b.off - a.off == 8;
  }

  // largest power-of-2 factor (up to 64) known to divide x
  static u64 pow2Align(Inst* x, u32 depth = 4) {
    if (!depth)
      return 1;
    if (isC(x)) {
      u64 v = (u64)x->imm;
      return v ? (v & -v) : 64;
    }
    if (x->op == Op::Shl && isC(x->args[1]) && x->args[1]->imm >= 0 && x->args[1]->imm < 64) {
      u64 s = (u32)x->args[1]->imm >= 6 ? 64 : (1ull << (u32)x->args[1]->imm);
      u64 sub = pow2Align(x->args[0], depth - 1);
      u64 p = s * sub;
      return p > 64 ? 64 : p;
    }
    if (x->op == Op::Mul) {
      u64 p = pow2Align(x->args[0], depth - 1) * pow2Align(x->args[1], depth - 1);
      return p > 64 ? 64 : p;
    }
    if (x->op == Op::Add || x->op == Op::Sub) {
      u64 a = pow2Align(x->args[0], depth - 1), b = pow2Align(x->args[1], depth - 1);
      return a < b ? a : b;
    }
    return 1;
  }

  // decompose p = root + align * K + modOff (mod align) for GCD non-aliasing
  void modInfo(Inst* p, Inst*& root, i64& modOff, u64& align, u32 depth = 6) const {
    if (!depth) {
      root = p;
      return;
    }
    p = peelConst(p, modOff);
    if (p->op == Op::Add) {
      u64 a0 = pow2Align(p->args[0]), a1 = pow2Align(p->args[1]);
      if (a1 >= 16) {
        if (a1 < align)
          align = a1;
        modInfo(p->args[0], root, modOff, align, depth - 1);
        return;
      }
      if (a0 >= 16) {
        if (a0 < align)
          align = a0;
        modInfo(p->args[1], root, modOff, align, depth - 1);
        return;
      }
      // handle Add(base, Shl(Add(x, c), k)) where total alignment is >= 16
      Addr ad = decomp(p);
      if (ad.sh && ad.idx) {
        u64 g = (1ull << ad.sh) * pow2Align(ad.idx);
        if (g >= 16) {
          if (g < align)
            align = g;
          modOff += ad.off;
          modInfo(ad.base, root, modOff, align, depth - 1);
          return;
        }
      }
    }
    if (p->op == Op::Phi && p->bb == B && p->args.n == 2) {
      for (u32 k = 0; k < 2; k++) {
        Inst* arg = p->args[k];
        if (arg->op == Op::Add && (arg->args[0] == p || arg->args[1] == p)) {
          Inst* st = arg->args[0] == p ? arg->args[1] : arg->args[0];
          u64 g = pow2Align(st);
          if (g >= 16) {
            if (g < align)
              align = g;
            modInfo(p->args[1 - k], root, modOff, align, depth - 1);
            return;
          }
        }
      }
    }
    root = p;
  }

  bool mayAlias(Inst* a, u32 szA, u8 tcA, Inst* b, u32 szB, u8 tcB) const {
    Addr da = decomp(a), db = decomp(b);
    if (sameObj(da.base, db.base) && da.idx == db.idx && da.sh == db.sh)
      return !szA || !szB || (da.off < db.off + (i64)szB && db.off < da.off + (i64)szA);
    Inst *ra = nullptr, *rb = nullptr;
    i64 oa = 0, ob = 0;
    u64 ga = 64, gb = 64;
    modInfo(a, ra, oa, ga);
    modInfo(b, rb, ob, gb);
    if (isObj(ra) && isObj(rb) && !sameObj(ra, rb))
      return false;
    u64 g = ga < gb ? ga : gb;
    if (sameObj(ra, rb) && szA && szB && g >= (u64)szA + szB) {
      u64 d = (u64)(oa - ob) & (g - 1);
      if (d >= szB && d <= g - szA)
        return false;
    }
    if (M.strictAlias && tcA && tcB && tcA != tcB)
      return false;
    return true;
  }

  static u32 accessBytes(Inst* m) {
    if (m->op == Op::Load || m->op == Op::Store)
      return m->size;
    if (m->op == Op::VLoad)
      return isC(m->args[1]) ? (u32)m->args[1]->imm * laneBytes(m->ty) : 0;
    if (m->op == Op::VStore)
      return isC(m->args[2]) ? (u32)m->args[2]->imm * laneBytes(m->args[1]->ty) : 0;
    return 0;
  }

  // whether any instruction strictly between lo and hi blocks moving acc across it
  bool memBlocked(u32 lo, u32 hi, Inst* acc, bool accIsStore) const {
    for (u32 k = lo + 1; k < hi; k++) {
      Inst* m = B->insts[k];
      if (m->dead)
        continue;
      if (isCall(m->op) || m->op == Op::Syscall || m->op == Op::Asm || m->vol)
        return true;
      bool isSt = m->op == Op::Store || m->op == Op::VStore;
      bool isLd = m->op == Op::Load || m->op == Op::VLoad;
      if (isSt || (accIsStore && isLd)) {
        u32 msz = accessBytes(m);
        if (!msz || mayAlias(acc->args[0], acc->size, acc->tc, m->args[0], msz, m->tc))
          return true;
      }
    }
    return false;
  }

  bool canPairLoads(Inst* l0, Inst* l1) const {
    if (l0 == l1 || l0->op != Op::Load || l1->op != Op::Load || l0->dead || l1->dead || l0->vol || l1->vol ||
        l0->ty != IT_F64 || l1->ty != IT_F64 || l0->size != 8 || l1->size != 8 || l0->bb != B || l1->bb != B)
      return false;
    if (!adjacent(decomp(l0->args[0]), decomp(l1->args[0])))
      return false;
    u32 p0 = pos[l0->id], p1 = pos[l1->id];
    if (p0 < p1)
      return !memBlocked(p0, p1, l1, false);
    if (l0->args[0]->bb == B && pos[l0->args[0]->id] >= p1)
      return false;
    return !memBlocked(p1, p0, l0, false);
  }

  bool canPairStores(Inst* s0, Inst* s1) const {
    if (s0 == s1 || s0->op != Op::Store || s1->op != Op::Store || s0->dead || s1->dead || s0->vol || s1->vol ||
        s0->size != 8 || s1->size != 8 || s0->args[1]->ty != IT_F64 || s1->args[1]->ty != IT_F64)
      return false;
    if (!adjacent(decomp(s0->args[0]), decomp(s1->args[0])))
      return false;
    u32 p0 = pos[s0->id], p1 = pos[s1->id];
    return !memBlocked(p0 < p1 ? p0 : p1, p0 < p1 ? p1 : p0, p0 < p1 ? s0 : s1, true);
  }

  Inst* findPair(Inst* v0, Inst* v1) const {
    for (const Pair& p : pairMap)
      if (p.v0 == v0 && p.v1 == v1)
        return p.vec;
    return nullptr;
  }

  bool pairableOp(Op o) const {
    return o == Op::FAdd || o == Op::FSub || o == Op::FMul || o == Op::FNeg || o == Op::FAbs ||
           (o == Op::FSqrt && (M.vec.caps[5] & VC_FSQRT));
  }

  i32 build(Inst* v0, Inst* v1, u32 depth, i32& sc, i32& vc) {
    if (Inst* r = findPair(v0, v1)) {
      Node n{N_REUSE, v0, v1};
      n.reused = r;
      nodes.push(n);
      return (i32)nodes.n - 1;
    }
    if (Inst* r = findPair(v1, v0)) {
      Node n{N_REUSE_SWAP, v0, v1};
      n.reused = r;
      vc += 1;
      nodes.push(n);
      return (i32)nodes.n - 1;
    }
    for (u32 k = 0; k < nodes.n; k++)
      if (nodes[k].v0 == v0 && nodes[k].v1 == v1)
        return (i32)k;
    if (v0 == v1) {
      vc += v0->bb == B ? 1 : 0;
      nodes.push(Node{N_SPLAT, v0, v1});
      return (i32)nodes.n - 1;
    }
    if (canPairLoads(v0, v1)) {
      sc += 2;
      vc += 1;
      nodes.push(Node{N_LOAD, v0, v1});
      return (i32)nodes.n - 1;
    }
    if (canPairLoads(v1, v0)) {
      i32 ld = build(v1, v0, depth, sc, vc);
      Node n{N_LOAD_SWAP, v0, v1};
      n.left = ld;
      vc += 1;
      nodes.push(n);
      return (i32)nodes.n - 1;
    }
    if (depth && v0->bb == B && v1->bb == B) {
      if (v0->op == v1->op && pairableOp(v0->op)) {
        if (v0->op == Op::FNeg || v0->op == Op::FAbs || v0->op == Op::FSqrt) {
          i32 l = build(v0->args[0], v1->args[0], depth - 1, sc, vc);
          sc += 2;
          vc += 1;
          Node n{N_OP, v0, v1, v0->op, l, -1};
          nodes.push(n);
          return (i32)nodes.n - 1;
        }
        Inst *a0 = v0->args[0], *b0 = v0->args[1];
        Inst *a1 = v1->args[0], *b1 = v1->args[1];
        if (v0->op == Op::FAdd || v0->op == Op::FMul) {
          auto score = [&](Inst* x0, Inst* x1, Inst* y0, Inst* y1) {
            i32 s = 0;
            s += (x0 == x1) * 3 + (y0 == y1) * 3;
            s += (canPairLoads(x0, x1) || canPairLoads(x1, x0)) * 2;
            s += (canPairLoads(y0, y1) || canPairLoads(y1, y0)) * 2;
            return s;
          };
          if (score(a0, b1, b0, a1) > score(a0, a1, b0, b1))
            std::swap(a1, b1);
        }
        i32 l = build(a0, a1, depth - 1, sc, vc);
        i32 r = build(b0, b1, depth - 1, sc, vc);
        sc += 2;
        vc += 1;
        Node n{N_OP, v0, v1, v0->op, l, r};
        nodes.push(n);
        return (i32)nodes.n - 1;
      }
      // opposite-sign FAdd/FSub over FMul with a shared factor (complex multiply)
      if ((v0->op == Op::FSub && v1->op == Op::FAdd) || (v0->op == Op::FAdd && v1->op == Op::FSub)) {
        bool sub0 = v0->op == Op::FSub;
        Inst *a0 = v0->args[0], *b0 = v0->args[1];
        Inst *a1 = v1->args[0], *b1 = v1->args[1];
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
              i32 l = build(a0, a1, depth - 1, sc, vc);
              i32 r = build(z0, z1, depth - 1, sc, vc);
              sc += 4;
              vc += 2 + (c->bb == B ? 2 : 0);
              Node n{N_ADDSUB, v0, v1, Op::FAdd, l, r};
              n.negSrc = c;
              n.sub0 = sub0;
              nodes.push(n);
              return (i32)nodes.n - 1;
            }
          }
        }
      }
    }
    vc += (v0->bb == B || v1->bb == B) ? 1 : 0;
    nodes.push(Node{N_PACK, v0, v1});
    return (i32)nodes.n - 1;
  }

  u32 indexOf(Inst* x) const {
    for (u32 k = 0; k < B->insts.n; k++)
      if (B->insts[k] == x)
        return k;
    return 0;
  }

  Inst* newInst(Op op, u8 ty, Loc loc, Inst* a = nullptr, Inst* b = nullptr, Inst* c = nullptr) {
    Inst* i = f->A.make<Inst>();
    i->op = op;
    i->ty = ty;
    i->id = f->nextId++;
    i->bb = B;
    i->loc = loc;
    for (Inst* x : {a, b, c})
      if (x)
        addArg(i, x);
    return i;
  }

  void insertAfter(Inst* after, Inst* x) {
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

  Inst* latest(Inst* a, Inst* b) const {
    bool inA = a && a->bb == B, inB = b && b->bb == B;
    if (!inA)
      return inB ? b : nullptr;
    if (!inB)
      return a;
    return indexOf(a) >= indexOf(b) ? a : b;
  }

  Inst* emit(i32 idx) {
    Node& n = nodes[(u32)idx];
    if (n.emitted)
      return n.emitted;
    Loc loc = n.v0->loc;
    Inst* res = nullptr;
    switch (n.k) {
    case N_REUSE: res = n.reused; break;
    case N_REUSE_SWAP:
      res = newInst(Op::VSwap, IT_VF64, loc, n.reused);
      insertAfter(n.reused, res);
      break;
    case N_SPLAT:
      res = newInst(Op::VSplat, IT_VF64, loc, n.v0);
      insertAfter(n.v0->bb == B ? n.v0 : nullptr, res);
      break;
    case N_LOAD: {
      Inst* first = indexOf(n.v0) < indexOf(n.v1) ? n.v0 : n.v1;
      Inst* c2 = newInst(Op::Const, IT_W, loc);
      c2->imm = 2;
      res = newInst(Op::VLoad, IT_VF64, loc, n.v0->args[0], c2);
      res->size = 8;
      res->tc = n.v0->tc == n.v1->tc ? n.v0->tc : (u8)TC_ANY;
      insertBefore(first, c2);
      insertBefore(first, res);
      break;
    }
    case N_LOAD_SWAP: {
      Inst* ld = emit(n.left);
      res = newInst(Op::VSwap, IT_VF64, loc, ld);
      insertAfter(ld, res);
      break;
    }
    case N_OP: {
      Inst* l = emit(n.left);
      Inst* r = n.right >= 0 ? emit(n.right) : nullptr;
      res = newInst(n.op, IT_VF64, loc, l, r);
      insertAfter(latest(l, r), res);
      break;
    }
    case N_ADDSUB: {
      Inst* l = emit(n.left);
      Inst* r = emit(n.right);
      Inst* negC = newInst(Op::FNeg, IT_F64, loc, n.negSrc);
      insertAfter(n.negSrc->bb == B ? n.negSrc : nullptr, negC);
      Inst* vc = newInst(Op::VPack, IT_VF64, loc, n.sub0 ? negC : n.negSrc, n.sub0 ? n.negSrc : negC);
      insertAfter(negC, vc);
      Inst* prod = newInst(Op::FMul, IT_VF64, loc, vc, r);
      insertAfter(latest(vc, r), prod);
      res = newInst(Op::FAdd, IT_VF64, loc, l, prod);
      insertAfter(latest(l, prod), res);
      break;
    }
    case N_PACK:
      res = newInst(Op::VPack, IT_VF64, loc, n.v0, n.v1);
      insertAfter(latest(n.v0, n.v1), res);
      break;
    }
    nodes[(u32)idx].emitted = res;
    if (!findPair(n.v0, n.v1))
      pairMap.push(Pair{n.v0, n.v1, res});
    return res;
  }

  static Inst* singleUse(Inst* x) {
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
  bool convertSlot(Inst* st) {
    Inst *slot = st->args[0], *v = st->args[1], *vl = st->args.back();
    if (st->imm || st->vol || st->size != 4 || !isC(vl) || vl->imm != M.vec.bytes / 4 ||
        f->slots[slot->imm].size != M.vec.bytes || !fitsI32(v))
      return false;
    Vec<Inst*> loads, results;
    loads.resize((u32)vl->imm);
    loads.fill(nullptr);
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
      if (isCall(op) || op == Op::Syscall || op == Op::Asm)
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
    refs.resize(f->slots.n);
    refs.fill(0);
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

  bool runBlock(Block* b) {
    Vec<Inst*> stores;
    for (Inst* a : b->insts)
      if (!a->dead && a->op == Op::Store && !a->vol && a->size == 8 && a->args[1]->ty == IT_F64)
        stores.push(a);
    if (stores.n < 2)
      return false;
    B = b;
    pairMap.clear();
    bool any = false;
    for (;;) {
      reindex();
      bool progress = false;
      for (u32 i = 0; i < stores.n && !progress; i++) {
        Inst* a = stores[i];
        if (a->dead)
          continue;
        for (u32 j = i + 1; j < stores.n; j++) {
          Inst* c = stores[j];
          if (c->dead)
            continue;
          Inst *s0 = nullptr, *s1 = nullptr;
          if (canPairStores(a, c)) {
            s0 = a;
            s1 = c;
          } else if (canPairStores(c, a)) {
            s0 = c;
            s1 = a;
          }
          if (!s0)
            continue;
          nodes.clear();
          i32 sc = 2, vc = 1;  // 2 scalar stores -> 1 vector store
          i32 root = build(s0->args[1], s1->args[1], 12, sc, vc);
          if (vc >= sc)
            continue;
          Inst* v = emit(root);
          Inst* last = indexOf(s0) > indexOf(s1) ? s0 : s1;
          Inst* c2 = newInst(Op::Const, IT_W, s0->loc);
          c2->imm = 2;
          Inst* vst = newInst(Op::VStore, IT_VOID, s0->loc, s0->args[0], v, c2);
          vst->size = 8;
          vst->tc = s0->tc == s1->tc ? s0->tc : (u8)TC_ANY;
          insertBefore(last, c2);
          insertBefore(last, vst);
          for (Inst* s : {s0, s1}) {
            for (Inst* arg : s->args)
              removeUser(arg, s);
            s->args.clear();
            s->dead = true;
          }
          any = progress = true;
          break;
        }
      }
      if (!progress)
        break;
    }
    return any;
  }
};

}  // namespace

bool slpVectorize(IRModule& m, IRFunc* f) {
  if (!(m.features & FT_VEC))
    return false;
  SLP slp(m, f);
  bool any = slp.convertSlots();
  if (!m.vec.slp || (m.vec.caps[IT_VF64 - IT_V8] & (VC_FADD | VC_FMUL)) != (VC_FADD | VC_FMUL))
    return any;
  for (Block* b : f->blocks)
    any |= slp.runBlock(b);
  return any;
}
