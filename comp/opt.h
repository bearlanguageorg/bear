// rivr - SSA optimizer shared state and pass declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "fold.h"
#include "simplify.h"

struct Opt {
  IRModule& M;
  IRFunc* f;
  bool changed = false;
  bool expanded = false;

  Opt(IRModule& m, IRFunc* fn) : M(m), f(fn) {}
  bool stale = false;  // unrollLoops: the CFG changed since its analyses
  // -Os and -O1: no transformations that copy code
  bool lean() const { return M.size || M.level < 2; }

  static bool isC(Inst* i) { return i->op == Op::Const; }
  static bool isK(Inst* i, i64 v) { return isC(i) && !isFloatTy(i->ty) && i->imm == v; }
  void kill(Inst* i);
  void replace(Inst* i, Inst* by);
  void toConst(Inst* i, i64 v, u8 ty);
  Inst* constBefore(Inst* at, i64 v, u8 ty);
  static void setArg(Inst* i, u32 n, Inst* v);
  static bool binary(Op o);
  static bool unary(Op o);
  static bool invert(Inst* c);
  bool rodata(u32 g, i64 off, u32 n, u64& v);
  bool foldLoad(Inst* i);

  // --- known bits ---
  // an upper bound on the significant low bits of word x as an unsigned
  // value from its operands' (arg(k)), W if unknown
  template <class Arg>
  u32 widthOf(Inst* x, Arg arg) {
    u32 W = M.wordBits;
    auto bitsOf = [](u64 v) { return v ? 64u - (u32)__builtin_clzll(v) : 0u; };
    auto cap = [&](u32 n) { return n < W ? n : W; };
    switch (x->op) {
    case Op::Const: return x->imm >= 0 ? bitsOf((u64)x->imm) : W;
    case Op::ZExt: {
      u32 a = arg(0);
      return a < x->imm ? a : (u32)x->imm;
    }
    case Op::SExt: {
      u32 a = arg(0);
      return a < x->imm ? a : W;
    }
    case Op::And: {
      u32 a = arg(0), b = arg(1);
      return a < b ? a : b;
    }
    case Op::Or:
    case Op::Xor:
    case Op::Select: {
      u32 a = arg(x->op == Op::Select ? 1 : 0), b = arg(x->op == Op::Select ? 2 : 1);
      return a > b ? a : b;
    }
    case Op::Add: {
      u32 a = arg(0), b = arg(1);
      return cap((a > b ? a : b) + 1);
    }
    case Op::Sub: {  // c - x of an x at most c is at most c
      u32 b = arg(1);
      Inst* c = x->args[0];
      return isC(c) && c->imm >= 0 && b < W && (u64)c->imm >= lowMask(b) ? bitsOf((u64)c->imm) : W;
    }
    case Op::UAddSat: {
      u32 a = arg(0), b = arg(1), n = (a > b ? a : b) + 1;
      return cap(n < (u32)x->imm ? n : (u32)x->imm);
    }
    case Op::Abs: return arg(0);
    case Op::Bswap:
    case Op::BitRev:
    case Op::Clmul:
    case Op::ClmulH: return (u32)x->imm < W ? (u32)x->imm : W;
    case Op::RotL:
    case Op::RotR: return (u32)x->imm && (u32)x->imm < W ? (u32)x->imm : W;
    case Op::Clz:
    case Op::Ctz:
    case Op::Popcnt: return bitsOf((u64)x->imm);
    case Op::Crc32: return 32;
    case Op::UMin: {
      u32 a = arg(0), b = arg(1);
      return a < b ? a : b;
    }
    case Op::UMax: {
      u32 a = arg(0), b = arg(1);
      return a > b ? a : b;
    }
    case Op::SMin:
    case Op::SMax: {
      u32 a = arg(0), b = arg(1);
      if (a >= W || b >= W)
        return W;
      return x->op == Op::SMin ? (a < b ? a : b) : (a > b ? a : b);
    }
    case Op::Mul: return cap(arg(0) + arg(1));
    case Op::ShrL:
      if (isC(x->args[1]) && (u64)x->args[1]->imm < W) {
        u32 a = arg(0), c = (u32)x->args[1]->imm;
        return a > c ? a - c : 0;
      }
      return W;
    case Op::ShrA:
      if (arg(0) < W && isC(x->args[1]) && (u64)x->args[1]->imm < W) {
        u32 a = arg(0), c = (u32)x->args[1]->imm;
        return a > c ? a - c : 0;
      }
      return W;
    case Op::Shl:
      if (isC(x->args[1]) && (u64)x->args[1]->imm < W)
        return cap(arg(0) + (u32)x->args[1]->imm);
      return W;
    case Op::DivU: return x->imm && arg(0) > x->imm ? (u32)x->imm : arg(0);
    case Op::RemU: {
      u32 r = x->imm ? (u32)x->imm : W, a = arg(0), b = arg(1);
      if (isC(x->args[1])) {
        u32 w = x->imm ? (u32)x->imm : W;
        u64 dv = (u64)x->args[1]->imm & (w >= 64 ? ~0ull : (1ull << w) - 1);
        if (dv > 0) {
          u64 m = dv - 1;
          u32 bw = m ? 64u - (u32)__builtin_clzll(m) : 0u;
          if (bw < r)
            r = bw;
        }
      }
      if (a < r)
        r = a;
      if (b < r)
        r = b;
      return r;
    }
    case Op::Bitcast: {
      u8 st = x->args[0]->ty;
      return st == IT_F32 ? (32 < W ? 32 : W) : st == IT_F16 ? (16 < W ? 16 : W)
                                                             : W;
    }
    case Op::Load:
    case Op::Arg: return !x->sign && x->size && x->size * 8u < W ? x->size * 8u : W;
    case Op::Phi: {
      u32 n = 0;
      for (u32 k = 0; k < x->args.n; k++)
        if (x->args[k] != x) {
          u32 w = arg(k);
          if (w > n)
            n = w;
        }
      return n;
    }
    default: return isCmp(x->op) || isFCmp(x->op) ? 1 : W;
    }
  }
  // an upper bound on the signed bit width of word x (bits [n-1, W-1] equal
  // bit n-1) from its operands' (arg(k)) and unsigned width u
  template <class Arg>
  u32 signWidthOf(Inst* x, Arg arg, u32 u) {
    u32 W = M.wordBits;
    auto max = [](u32 a, u32 b) { return a > b ? a : b; };
    u32 n = W;
    switch (x->op) {
    case Op::Const: {
      u64 v = x->imm < 0 ? ~(u64)x->imm : (u64)x->imm;
      n = v ? 65u - (u32)__builtin_clzll(v) : 1u;
      break;
    }
    case Op::SExt: {
      u32 a = arg(0);
      n = a < x->imm ? a : (u32)x->imm;
      break;
    }
    case Op::Load:
    case Op::Arg:
      if (x->size && x->size * 8u < W)
        n = x->size * 8u + !x->sign;
      break;
    case Op::Add:
    case Op::Sub: n = max(arg(0), arg(1)) + 1; break;
    case Op::Neg:
    case Op::Abs: n = arg(0) + 1; break;
    case Op::Not: n = arg(0); break;
    case Op::Mul: n = arg(0) + arg(1); break;
    case Op::DivS:
    case Op::RemS:
      if (x->imm == 32)
        n = 32;
      break;
    case Op::And:
    case Op::Or:
    case Op::Xor:
    case Op::SMin:
    case Op::SMax:
    case Op::UMin:
    case Op::UMax: n = max(arg(0), arg(1)); break;
    case Op::Shl:
      if (isC(x->args[1]) && (u64)x->args[1]->imm < W)
        n = arg(0) + (u32)x->args[1]->imm;
      break;
    case Op::ShrA:
      if (isC(x->args[1]) && (u64)x->args[1]->imm < W) {
        u32 a = arg(0), sh = (u32)x->args[1]->imm;
        n = a > sh ? a - sh : 1;
      }
      break;
    case Op::Select: n = max(arg(1), arg(2)); break;
    case Op::Phi:
      n = 0;
      for (u32 k = 0; k < x->args.n; k++)
        if (x->args[k] != x)
          n = max(n, arg(k));
      break;
    default: break;
    }
    if (u < W && u + 1 < n)
      n = u + 1;
    return n < W ? n : W;
  }
  // known unsigned and signed widths of the words of f, cached by irEpoch
  // (optimistic fixpoint over RPO for wtab and stab)
  Vec<u8> wtab, stab;
  u64 wEpoch = 0, sEpoch = 0, zeroEpoch = 0;
  u64 narrowEpoch = 0, narrowCfgEpoch = 0, sroaEpoch = 0;
  u64 cseEpoch = 0, cseCfgEpoch = 0, promoteEpoch = 0, deadSlotsEpoch = 0;
  bool wKeep = false;  // inside simplify(): value-preserving rules keep widths sound
  u32 inductionWidth(Inst* p);
  void knownWidths();
  void signWidths();
  u32 width(Inst* x);
  u32 widthTo(Inst* x, u32 depth);
  static u64 lowMask(u32 bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }
  u32 signWidth(Inst* x);
  u32 signWidthTo(Inst* x, u32 depth);
  bool foldMaskedCmp(Inst* i);
  bool foldRemZero(Inst* i);
  bool knownBits(Inst* i);
  bool foldUAddSat(Inst* i);
  bool foldAbsMinMax(Inst* i);
  bool simplifyInst(Inst* i);
  void simplify();

  // --- reassociation by rank (Briggs and Cooper, "Effective partial
  // redundancy elimination", PLDI 1994; LLVM's Reassociate) ---
  Vec<u64> rank;           // by id: the block's order in RPO, then the depth in it
  Vec<u32> fedAt, seenAt;  // stamps: the phis a root feeds within an iteration
  Vec<u32> treeAt;         // stamps: the operations of the current tree
  Vec<u64> height;         // by id: of the current tree's operations
  Vec<u64> fedMemo;        // by id: tree stamp, the depths found unfed from and fed up to
  Vec<i32> outerLoop;      // by block id: the outermost loop's header, -1 none
  u32 stamp = 0, tree = 0;
  u64 rankOf(Inst* x);
  Inst* emit(Op op, Inst* x, Inst* y, Block* b, u32& j, Loc loc);
  void ranks();
  void outerLoops();
  void feeds(Inst* r, Vec<Inst*>& wl);
  // x is an inner node of r's tree: of its operation, its one user in the tree
  static bool innerOf(Inst* x, Inst* r) { return x->op == r->op && x->ty == r->ty && x->bb == r->bb && realUsers(x) == 1; }
  bool factor(Op out, Vec<Inst*>& ls, Block* b, u32& j, Loc loc);
  void place(Block* b, u32 lo, u32 from, u32 to);
  u32 liveLeaves(const Vec<Inst*>& xs, Block* b, u32 lo, u32 k, bool chain);
  bool reassociateByRank();
  void foldBranches();
  void foldSwitch(Block* b, Inst* t);

  // --- if-conversion ---

  // A branch to two sides that join in J (a diamond, or a triangle with
  // one side J itself), where J merges a word per side in its phis, becomes
  // the sides' operations in the branch's block and a Select per phi (Allen
  // et al., "Conversion of control dependence to data dependence", 1983).
  // Each side has at most IFC_MAX operations that are pure, read no memory
  // and cannot trap: the path not taken adds at most IFC_MAX operations,
  // less than a branch that may be mispredicted.
  static const u32 IFC_MAX = 3;
  bool side(Block* s, Block* B, Block* J, u32& cost);
  void hoist(Block* s, Block* B);
  void ifConvert();

  // --- merged conditions ---

  // A branch on a compare of x with a constant to O or to B, where B only
  // branches on another such compare of x to O or to F: x reaches O for
  // the union of both sets (LLVM's FoldBranchToCommonDest, then InstCombine
  // merging the compares' constant ranges). Sets are wrapped intervals of
  // W-bit words, so the union, or its complement, becomes one compare: an
  // interval [lo, lo + len] (x - lo) <=u len, two values d apart for a
  // power of two d ((x - lo) & ~d) == 0 (c >= '0' && c <= '9', c == 'E' || c == 'e').
  struct Ival {
    u64 lo, len;
  };  // len + 1 values from lo, modulo 2^W
  u64 wmask() { return lowMask(M.wordBits); }
  bool condSet(Inst* c, Inst*& x, Ival& s);
  Ival complement(Ival s);
  bool unite(Ival a, Ival b, Ival& u);
  Inst* inSet(Block* A, Inst* x, Ival s);
  // a set of words as sorted intervals [lo, hi], disjoint and not adjacent
  struct Range {
    u64 lo, hi;
  };
  void toRanges(Ival s, Vec<Range>& r);
  void uniteRanges(Vec<Range>& a, const Vec<Range>& b);
  void complementRanges(const Vec<Range>& a, Vec<Range>& c);
  bool asIval(const Vec<Range>& r, Ival& s);
  Inst* opBeforeTerm(Block* A, Op o, Inst* a, Inst* b);
  Inst* kBefore(Block* A, u64 v) { return constBefore(A->term(), canonW((i64)(v & wmask()), M.wordBits), IT_W); }
  // a test of one compare: an interval, or the values lo and lo + d (a
  // power of two)
  struct Test {
    Ival iv;
    u64 d;
  };
  void testsOf(const Vec<Range>& r, Vec<Test>& t);
  Inst* emitTest(Block* A, Inst* x, const Test& te);
  void mergeConditions();
  void mergeBlocks();
  void forward(const Vec<u8>* only = nullptr);
  bool collapsePhiBlocks();

  // --- dominator based common subexpression elimination ---

  Vec<Block*> rpo;
  Vec<Block*> loopHeaders;     // natural loop headers in rpo order
  Vec<i32> order, idom;        // by block id
  Vec<i32> firstKid, nextSib;  // dominator tree children as intrusive sibling lists
  Vec<u32> domIn, domOut;      // Euler-tour timestamps on the dominator tree
  u64 domEpoch = 0;
  void dominators();

  // chained hash table, scopes undo their insertions in LIFO order
  struct Entry {
    u64 h;
    Inst* i;
    i32 next;
  };
  Vec<Entry> ents;
  Vec<i32> heads;
  static bool samePhi(Inst* x, Inst* y);
  void cseBlock(Block* b);
  void cse();

  bool dominates(Block* a, Block* b) {
    return a == b || (domIn[a->id] <= domIn[b->id] && domIn[b->id] < domOut[a->id]);
  }

  // --- code hoisting ---

  // An operation both successors of a branch compute, each with the branch's
  // block as its only predecessor, runs once at that block's end (code
  // hoisting of very busy expressions: Muchnick, "Advanced Compiler Design
  // and Implementation", 1997, 13.5). Loads and divisions only from before
  // any side effect of their blocks; constants and addresses go along.
  struct HEnt {
    u64 h;
    Inst* i;
    i32 next;
  };
  static bool leaf(Inst* i) { return !i->args.n && numberable(i); }
  static bool ordered(Inst* i);
  static bool effect(Inst* i) { return !i->dead && !isPure(i) && i->op != Op::DbgValue; }
  static bool hoistable(Inst* i, Block* s);
  static u64 hoistKey(Inst* i);
  static bool sameOperand(Inst* a, Inst* b) { return a == b || (leaf(a) && leaf(b) && valueEqual(a, b)); }
  static bool sameOp(Inst* x, Inst* y);
  static void moveToEnd(Inst* i, Block* B);
  void hoistCommon();
  void sinkCommon();

  // --- SSA repair ---

  // A value defined in several blocks (a copy of its instruction, or a
  // value standing in for it): every use outside them reads the
  // definition that reaches it, with new phis where definitions meet
  // (Braun et al., "Simple and Efficient Construction of SSA Form").
  struct Repair {
    Opt& o;
    u8 ty = 0;
    Vec<Inst*> end, phi;  // by block id: value at the end, phi at the entry
    Vec<u32> endGen, phiGen, defGen;
    Vec<Inst*> us;
    Vec<u32> seen;
    Vec<Block*> chain;
    u32 gen = 0, seenGen = 0;
    bool numbered = false;
    Inst* none = nullptr;  // the value before any definition, if there is one
    Inst* dead = nullptr;  // the value in blocks left unreachable, if any
    explicit Repair(Opt& op) : o(op) {}
    Repair(Opt& op, u8 t) : o(op) { reset(t); }
    void reset(u8 t) {
      ty = t;
      none = nullptr;
      dead = nullptr;
      u32 n = o.f->blocks.n;
      if (!numbered) {
        for (u32 k = 0; k < n; k++)
          o.f->blocks[k]->id = k;
        numbered = true;
      }
      if (end.n < n) {
        end.resize(n);
        phi.resize(n);
        endGen.resize(n);
        phiGen.resize(n);
        defGen.resize(n);
      }
      if (!++gen) {
        endGen.fill(0);
        phiGen.fill(0);
        defGen.fill(0);
        gen = 1;
      }
    }
    Inst* getEnd(u32 id) const { return endGen[id] == gen ? end[id] : nullptr; }
    Inst* getPhi(u32 id) const { return phiGen[id] == gen ? phi[id] : nullptr; }
    bool isDef(u32 id) const { return defGen[id] == gen; }
    void setEnd(u32 id, Inst* v) {
      end[id] = v;
      endGen[id] = gen;
    }
    void setPhi(u32 id, Inst* v) {
      phi[id] = v;
      phiGen[id] = gen;
    }
    void define(Block* b, Inst* v) {
      setEnd(b->id, v);
      defGen[b->id] = gen;
    }
    void subst(Inst* old, Inst* nw) {
      for (u32 k = 0; k < end.n; k++)
        if (endGen[k] == gen && end[k] == old)
          end[k] = nw;
    }
    Inst* atEnd(Block* b) {
      Inst* v = getEnd(b->id);
      return v ? v : atEntry(b);
    }
    Inst* atEntry(Block* b) {
      u32 base = chain.n;
      Inst* v = nullptr;
      Block* at = b;
      while (at->preds.n == 1) {
        Block* p = at->preds[0];
        if (Inst* e = getEnd(p->id)) {
          v = e;
          break;
        }
        if (p == b || chain.n - base >= o.f->blocks.n) {
          if (dead)
            v = dead;
          else if (!none)
            fatal("internal: SSA repair without a reaching definition");
          else
            v = none;
          break;
        }
        chain.push(p);
        at = p;
      }
      if (!v && !at->preds.n) {
        if (dead && at != o.f->blocks[0])
          v = dead;
        else if (!none)
          fatal("internal: SSA repair without a reaching definition");
        else
          v = none;
      }
      if (!v) {
        Inst* ph = getPhi(at->id);
        if (!ph) {
          Inst* x = o.f->A.make<Inst>();
          x->op = Op::Phi;
          x->ty = ty;
          x->id = o.f->nextId++;
          x->bb = at;
          x->loc = at->insts.n ? at->insts[0]->loc : Loc();
          at->insts.insert(0, x);
          setPhi(at->id, x);
          if (!isDef(at->id))
            setEnd(at->id, x);
          for (Block* p : at->preds)
            addArg(x, atEnd(p));
          ph = x;
        }
        v = ph;
      }
      for (u32 k = base; k < chain.n; k++)
        setEnd(chain[k]->id, v);
      chain.n = base;
      if (at != b && !isDef(b->id) && b->preds.n == 1)
        setEnd(b->id, v);
      return v;
    }
    // the uses of v outside the defining blocks and the blocks in skip
    void rewrite(Inst* v, const Vec<u8>* skip = nullptr) {
      us.clear();
      if (seen.n < o.f->nextId)
        seen.resize(o.f->nextId);
      if (!++seenGen) {
        seen.fill(0);
        seenGen = 1;
      }
      for (Inst* u : v->users)
        if ((!skip || u->bb->id >= skip->n || !(*skip)[u->bb->id]) && seen[u->id] != seenGen) {
          seen[u->id] = seenGen;
          us.push(u);
        }
      if (v->op == Op::Const) {
        if (v->bb == o.f->blocks[0])
          return;
        Inst* c = nullptr;
        auto entryConst = [&]() -> Inst* {
          if (!c) {
            Block* e = o.f->blocks[0];
            u32 at = 0;
            while (at < e->insts.n && (e->insts[at]->op == Op::Arg || e->insts[at]->op == Op::Slot))
              at++;
            c = o.insertAt(e, at, Op::Const, v->ty, v->loc);
            c->imm = v->imm;
          }
          return c;
        };
        for (Inst* u : us) {
          if (u->dead)
            continue;
          if (u->op == Op::Phi) {
            for (u32 k = 0; k < u->args.n; k++)
              if (u->args[k] == v)
                o.setArg(u, k, entryConst());
          } else if (!isDef(u->bb->id)) {
            o.swapArg(u, v, entryConst());
          }
        }
        return;
      }
      for (Inst* u : us) {
        if (u->dead || u->op == Op::Phi)
          continue;
        if (isDef(u->bb->id))
          continue;
        Inst* r = atEntry(u->bb);
        if (r != v)
          o.swapArg(u, v, r);
      }
      for (Inst* u : us) {
        if (u->dead || u->op != Op::Phi || getPhi(u->bb->id) == u)
          continue;
        for (u32 k = 0; k < u->args.n; k++) {
          if (u->args[k] != v)
            continue;
          Inst* r = atEnd(u->bb->preds[k]);
          if (r != v)
            o.setArg(u, k, r);
        }
      }
    }
  };
  void swapArg(Inst* u, Inst* v, Inst* r);
  bool edgeValue(Block* T, u32 k, Inst* x, i64& v, bool& exact, u32 depth);

  // Value ranges known on an edge (LLVM's JumpThreading with
  // LazyValueInfo): the conditions of the branches that lead to it.
  struct Known {
    i64 slo, shi;  // signed, of the compare's width
    u64 ulo, uhi;
    i64 ne[18];
    u32 nNe = 0;
  };
  struct Fact {
    Inst* c;
    bool v;
  };
  void edgeFacts(Block* T, u32 k, Vec<Fact>& fs);
  void factsAt(Block* b, Vec<Fact>& fs);
  static bool cmpConst(Op op, Inst* a0, Inst* a1, Inst*& x, i64& c, bool& swapped);
  static bool holds(Op op, bool swapped, i64 v, i64 c);
  bool edgeDecides(Block* T, u32 k, Inst* q, i64& out);
  bool decides(const Fact* fp, u32 nf, Op op, Inst* a0, Inst* a1, u32 imm, i64& out, bool rev = false);
  bool decides(const Vec<Fact>& fs, Op op, Inst* a0, Inst* a1, u32 imm, i64& out) {
    return decides(fs.p, fs.n, op, a0, a1, imm, out, false);
  }
  void dominatingConditions();

  // A block of phis and a few pure operations that ends in a branch its
  // predecessor p already decides: p goes to the known target through a
  // copy of the block, which folds to a jump. Loop headers stay, their
  // shape is the vectorizer's and loop rotation's.
  i32 threadBudget = 0;  // copied operations for decisions by known ranges, -1: not yet counted
  void thread() {
    if (threadBudget < 0) {
      threadBudget = 0;
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          threadBudget += !i->dead && i->op != Op::DbgValue;
      threadBudget = 16 + threadBudget / 8;
    }
    bool domDirty = true;
    auto needDom = [&]() {
      if (domDirty) {
        dominators();
        domDirty = false;
      }
    };
    struct ThreadPlan {
      Block *T, *p, *S;
    };
    Vec<ThreadPlan> plans;
    for (u32 bi = 0; bi < f->blocks.n; bi++) {
      Block* T = f->blocks[bi];
      Inst* t = T->term();
      if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1] || T == f->blocks[0])
        continue;
      bool ok = true;
      u32 ops = 0, maxOps = M.size >= 2 ? 0 : M.size ? 1
                                                     : 4;
      for (Inst* i : T->insts) {
        if (i->dead || i == t || i->op == Op::Phi || i->op == Op::DbgValue)
          continue;
        if (!numberable(i) || ++ops > maxOps) {
          ok = false;
          break;
        }
      }
      if (!ok)
        continue;
      bool headerChecked = false;
      auto isHeader = [&]() {
        if (!headerChecked) {
          needDom();
          headerChecked = true;
          for (Block* p : T->preds)
            if (order[p->id] >= 0 && dominates(T, p))
              return true;
        }
        return false;
      };
      for (u32 k = T->preds.n; k-- > 0;) {
        Block* p = T->preds[k];
        Inst* pt = p->term();
        if (!pt || pt->tgt[0] == pt->tgt[1] || p == T)
          continue;
        i64 v;
        bool exact;
        if (!edgeValue(T, k, t->args[0], v, exact, 0)) {
          if (threadBudget < (i32)ops || t->args[0]->args.n != 2)
            continue;
          if (isHeader())
            break;
          needDom();
          if (!edgeDecides(T, k, t->args[0], v))
            continue;
          threadBudget -= (i32)ops + 1;
        } else if (isHeader())
          break;
        plans.push(ThreadPlan{T, p, t->tgt[v ? 0 : 1]});
      }
    }
    bool threaded = false;
    for (ThreadPlan& pl : plans) {
      Block *T = pl.T, *p = pl.p, *S = pl.S;
      u32 k = UINT32_MAX;
      for (u32 i = 0; i < T->preds.n; i++)
        if (T->preds[i] == p) {
          k = i;
          break;
        }
      if (k == UINT32_MAX)
        continue;
      Inst* pt = p->term();
      if (!pt || pt->tgt[0] == pt->tgt[1] || p == T)
        continue;
      bool hasTS = false;
      for (Block* sp : S->preds)
        if (sp == T) {
          hasTS = true;
          break;
        }
      if (!hasTS)
        continue;
      threadEdge(T, k, S);
      threaded = true;
      changed = true;
    }
    if (threaded)
      domDirty = true;
  }
  void threadEdge(Block* T, u32 k, Block* S);

  // --- increments that cannot wrap ---

  // x is a b-bit value extended to the word as SExt (sign) or ZExt would:
  // by its operation, as a phi or select of such values, or as an increment
  // that fits (depth bounds the walk; the dominators must be current); a
  // phi already on the walk's path is assumed so (a cycle adds no values)
  struct ExtStep {
    Inst* x;
    u32 b;
    bool sign;
  };
  Vec<ExtStep> extPath;
  bool extendedFrom(Inst* x, u32 b, bool sign, u32 depth = 4);
  bool below(Inst* c, bool truth, Inst* v, u32 b, bool sign);
  bool guardedBelow(Inst* x, Inst* p, u32 b, bool sign);
  bool edgeBelow(Block* blk, u32 k, Inst* v, u32 b, bool sign);
  bool fitsIncrement(Inst* x, u32 b, bool sign, u32 depth);
  void boundedIncrements();

  // --- operator strength reduction ---

  // A product t * v of a loop invariant v and t = p or p + c, p an
  // induction variable (a phi of a loop header whose operands from the loop
  // are p or p + s, s a constant or an invariant) and c a constant, becomes
  // q + c * v of one new induction variable q per (p, v): init * v on entry,
  // plus s * v per step (Allen, Cocke and Kennedy 1981; on SSA, Cooper,
  // Simpson and Vick 2001; t as p + c as SCEV's {c, +, s} * v). Unrolled
  // copies' (p + c) * v share q. Word arithmetic wraps alike, so the values
  // are the same. Runs after the loop passes, which analyze the products.
  struct SrUse {
    Inst* u;
    Inst* v;
    i64 c;
  };
  Inst* mulAt(Block* D, Inst* v, Inst* s, i64 c);
  bool strengthReduce();

  // --- DFA jump threading ---

  // A switch on a state that phis carry around a loop, set to constants on
  // the edges into them, dispatches on every transition. For each such
  // edge, a path from it to the switch along which the switch is decided
  // gets a copy of its blocks that ends in a jump to the case; the path's
  // other branches stay as exits of the copy (LLVM's DFAJumpThreading,
  // after jump threading by path duplication, Mueller and Whalley 1995).
  // The copies may make loops irreducible, so this runs after the loop
  // passes. Budgets: blocks and operations per path, and copies of at most
  // as many operations as the function has (it at most doubles; the gain
  // of the copies levels off before).
  static const u32 DFA_PATH = 16, DFA_INSTS = 48;
  struct DfaPath {
    Vec<Block*> blocks;
    Vec<u8> on;  // by block id
    Vec<i64> val;
    Vec<u8> known;       // by instruction id
    Vec<Inst*> setVals;  // values made known along the path (mark-rolled back)
    Vec<u32> canReachX;  // generation-stamped backward reachability to X
    Vec<Inst*> map;      // scratch clone map (kept null between calls)
    Repair repair;       // reused across dfaClone calls
    u32 reachGen = 0;
    u32 insts = 0;
    Block* target = nullptr;
    Inst* state = nullptr;  // from a case edge: the switch's value, case
    i64 stateV = 0;
    bool stateGone = false;  // the path entered the state's phi again, unknown
    bool self = false;       // only paths back to the case they start in
    explicit DfaPath(Opt& o) : repair(o) {}
  };
  bool dfaKnown(DfaPath& d, Inst* x, i64& v);
  void dfaSet(DfaPath& d, Inst* x, i64 v);
  bool dfaSearch(DfaPath& d, Block* from, Block* b, Block* X);
  void dfaClone(Block* P, DfaPath& d);
  Vec<u8> dfaMade;  // by block id: the copies this pass made
  bool dfaThread() {
    Vec<Block*> switches;
    for (Block* X : f->blocks) {
      Inst* t = X->term();
      if (t && t->op == Op::Switch && t->args[0]->op == Op::Phi)
        switches.push(X);
    }
    if (!switches.n)
      return false;
    u32 grown = 0, ops = 0;
    bool any = false;
    dfaMade.resize(f->blocks.n);
    dfaMade.fill(0);
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        ops += !i->dead && i->op != Op::Phi && i->op != Op::DbgValue && !isC(i);
    const u32 budget = ops * 2;
    DfaPath d(*this);
    auto clearOn = [&]() {
      for (Block* blk : d.blocks)
        d.on[blk->id] = 0;
    };
    auto clearKnown = [&]() {
      d.blocks.clear();
      for (Inst* x : d.setVals)
        d.known[x->id] = 0;
      d.setVals.clear();
      d.insts = 0;
      d.target = nullptr;
      d.state = nullptr;
      d.stateV = 0;
      d.stateGone = false;
      d.self = false;
    };
    for (bool again = true; again && grown < budget;) {
      again = false;
      for (u32 k = 0; k < f->blocks.n; k++)
        f->blocks[k]->id = k;
      if (d.on.n < f->blocks.n)
        d.on.resize(f->blocks.n);
      if (d.canReachX.n < f->blocks.n)
        d.canReachX.resize(f->blocks.n);
      if (d.val.n < f->nextId)
        d.val.resize(f->nextId);
      if (d.known.n < f->nextId)
        d.known.resize(f->nextId);
      for (u32 si = 0; si < switches.n && !again; si++) {
        Block* X = switches[si];
        Inst* t = X->term();
        if (!t || t->op != Op::Switch || t->args[0]->op != Op::Phi)
          continue;
        // the state's phis, and the constants on edges into them
        Vec<Inst*> web;
        web.push(t->args[0]);
        for (u32 w = 0; w < web.n && web.n < 64; w++)
          for (Inst* a : web[w]->args)
            if (a->op == Op::Phi && a->ty == IT_W) {
              bool seen = false;
              for (Inst* x : web)
                seen |= x == a;
              if (!seen)
                web.push(a);
            }
        bool haveReach = false;
        // a case edge whose path keeps the state: the case's own loop
        for (u32 k = 1; k < t->args.n && !again; k++) {
          Block* T = X->succs[k];
          u32 edges = 0;
          for (Block* x : X->succs)
            edges += x == T;
          if (edges != 1 || T == X || dfaMade[T->id])
            continue;
          if (!haveReach) {
            // backward BFS from X to prune self-loops that cannot reach X
            if (!++d.reachGen) {
              d.canReachX.fill(0);
              d.reachGen = 1;
            }
            Vec<Block*>& bfs = scrBlocks;
            bfs.clear();
            d.canReachX[X->id] = d.reachGen;
            bfs.push(X);
            for (u32 q = 0; q < bfs.n; q++)
              for (Block* p : bfs[q]->preds)
                if (d.canReachX[p->id] != d.reachGen) {
                  d.canReachX[p->id] = d.reachGen;
                  bfs.push(p);
                }
            haveReach = true;
          }
          d.state = t->args[0];
          d.stateV = t->args[k]->imm;
          d.self = true;
          bool found = dfaSearch(d, X, T, X);
          clearOn();
          if (found && grown + d.insts <= budget) {
            grown += d.insts;
            dfaClone(X, d);
            again = any = changed = true;
          }
          clearKnown();
        }
        for (u32 w = 0; w < web.n && !again; w++) {
          Inst* phi = web[w];
          Block* B = phi->bb;
          for (u32 k = 0; k < phi->args.n && !again; k++) {
            if (!isC(phi->args[k]))
              continue;
            Block* P = B->preds[k];
            Inst* pt = P->term();
            if (P == B || !pt || (pt->op == Op::CondBr && pt->tgt[0] == pt->tgt[1]) || pt->op == Op::Switch)
              continue;
            d.on[P->id] = 1;
            bool found = dfaSearch(d, P, B, X);
            d.on[P->id] = 0;
            clearOn();
            if (found && grown + d.insts <= budget) {
              grown += d.insts;
              dfaClone(P, d);
              again = any = changed = true;
            }
            clearKnown();
          }
        }
      }
    }
    return any;
  }
  void sroa();
  void promote();
  void deadSlots();
  static bool loadExtends(Inst* e);
  void narrowLoads();
  bool factorAddShifts();
  Inst* clone(Inst* i, Block* b);
  Block* blockAfter(Block* after);
  Block* funnel(Block* H, const Vec<Block*>& ps);

  // --- complete unrolling by evaluation ---

  // A value while a loop is evaluated: unknown, a constant, or the address
  // of a global plus an offset.
  // the address of a global, or of a slot with slot set; data: computed
  // from what a load of constant memory gave
  struct EVal {
    u8 k = 0;
    bool slot = false;
    u32 g = 0;
    i64 v = 0;
    bool data = false;
  };
  enum : u8 { EV_NONE,
              EV_CONST,
              EV_ADDR };
  EVal evalOf(Inst* x, const Vec<u32>& inMark, u32 inGen, const Vec<EVal>& env, u32 depth = 0);
  EVal add(EVal a, EVal b);
  EVal evalInst(Inst* i, const Vec<u32>& inMark, u32 inGen, const Vec<EVal>& env);

  // --- memory known at a loop's entry ---

  // The bytes of a private slot or global the loop does not write, as they
  // are at the end of its preheader: a forward dataflow to its fixpoint,
  // one byte map per block (-1 unknown; the meet keeps equal bytes).
  // Constant stores into it set bytes, other stores into it end them,
  // calls end a global's (callees write it by name). At the entry of main
  // globals hold their initial data, unless code calls main.
  struct KnownMem {
    static constexpr bool relocatable = true;
    bool slot;
    u32 obj;
    bool ok;
    Vec<i16> bytes;
  };
  Vec<KnownMem> knownMem;
  Block* evalP = nullptr;
  const Vec<Block*>* evalLoop = nullptr;
  i8 mainCalled = -1;
  bool isMainEntry();
  bool known(const EVal& a, u32 n, u64& v);
  bool writes(Inst* i, bool slot, u32 obj, i64& off);
  bool privateAtLoop(u32 slot);
  bool memoryAt(KnownMem& km);
  bool unroll(Block* H);
  bool unrollLoops();
  bool recognizeCrc32Bit(bool& hasCrc);
  bool widenCrc32Loops();
  bool recognizeCrc32();
  bool rotate(Block* H);
  Block* splitEdge(Block* S, u32 k);
  bool splitCritical();
  static bool passes(Inst* v, Inst* x, u32 depth = 0);
  bool separateNested(Block* H);
  bool rotateLoops();
  u32 needs(Inst* u, u32 k, u32 du);
  // signed widths cached in stab (signWidths)
  void setZeroAbove();
  void narrow(bool setZero = true);
  void splitPhis(const Vec<u8>& dem);
  bool narrowCompares();
  bool narrowDivisions();

  // --- redundant loads ---

  // by slot: its address escapes; and for escaping slots, the blocks
  // reached after an escaping use (flow sensitive: before it, no other code
  // holds the address); computed by loads() and the unrolling. By global:
  // its address escapes here now (transformations merge addresses in phis)
  Vec<u8> slotEscapes;
  static inline Vec<u32> globalEscapes;
  static inline u32 globalEscSeq = 0;
  u32 globalEscGen = 0;
  Vec<u64> slotReachBits;  // [b->id * slotReachW + (bit >> 6)]
  Vec<i32> slotBit;        // by slot: bit index in slotReachBits, -1 if none
  u32 slotReachW = 0;
  u64 escEpoch = 0, escCfgEpoch = 0;
  Vec<Inst*> aoVal;
  Vec<u32> aoSeen;
  u32 aoGen = 0;
  u64 aoEpoch = 0;
  Inst* addrObj(Inst* a);
  void slotEscapeAnalysis();
  bool slotPrivateAt(u32 s, Block* b);
  bool privateObject(Inst* obj);
  bool globalPrivate(u32 g) {
    return globalEscGen && g < M.escapes.n && !M.escapes[g] && g < globalEscapes.n && globalEscapes[g] != globalEscGen;
  }
  bool readOnly(Inst* obj) { return readOnlyObject(M, obj); }
  bool mayAlias(Inst* s, u32 n, Inst* l, u32 m, Block* at = nullptr, u8 cs = TC_ANY, u8 cl = TC_ANY);
  static u32 accessBytes(Inst* i) { return i->op == Op::Load || i->op == Op::Store ? i->size : 0; }
  // whether available access a stands for load l: what may write l's
  // bytes also ended a (a of any class or of l's)
  bool covers(Inst* a, Inst* l) { return !M.strictAlias || !a->tc || a->tc == l->tc; }
  bool forwards(Inst* l, Inst* s);
  bool forwardStore(Inst* l, Inst* s);
  void toExt(Inst* l, Inst* v);
  struct MemOp {
    Inst* i;
    Inst* obj;
    Inst* base;
    i64 off;
    u32 size;
    u8 tc;
    bool ro, priv;
  };
  Vec<MemOp> scrMemOps;
  Vec<u32> memOpIdx;
  u64 memOpsEpoch = 0;
  void transferLoads(Block* b, const MemOp* ops, u32 nops, Vec<Inst*>& av, bool apply);
  bool loads();
  bool availLoads(Vec<Vec<Inst*>>& in, Vec<Vec<Inst*>>& out);
  bool loadPRE(bool haveAvail = false);

  // --- dead stores ---

  // A store is dead when every path from it overwrites its bytes before
  // anything may read them (Muchnick, "Advanced Compiler Design and
  // Implementation", 1997, 18.10; LLVM's DeadStoreElimination): a backward
  // dataflow to its greatest fixpoint (Kildall) of the bytes of slots and
  // globals written before they are read, ranges per object intersected
  // over the successors. Loads read what they may alias; calls, system
  // calls and volatile accesses what other code may reach (a slot after its
  // address escapes, globals); a return reads globals and ends the slots.
  struct Bytes {
    u32 key;
    i64 lo, hi;
  };  // [lo, hi) of slot key / 2 or global (key odd)
  static void bytesAdd(Vec<Bytes>& v, Bytes r, Vec<Bytes>& t);
  // removes bytes [lo, hi) of the objects read(key) selects
  template <class R>
  static void bytesCut(Vec<Bytes>& v, R read, i64 lo, i64 hi, Vec<Bytes>& t) {
    t.clear();
    for (Bytes& x : v) {
      if (!read(x.key) || x.hi <= lo || x.lo >= hi) {
        t.push(x);
        continue;
      }
      if (x.lo < lo)
        t.push(Bytes{x.key, x.lo, lo});
      if (x.hi > hi)
        t.push(Bytes{x.key, hi, x.hi});
    }
    std::swap(v, t);
  }
  static void bytesMeet(Vec<Bytes>& v, const Vec<Bytes>& w, Vec<Bytes>& t);
  static bool sameBytes(const Vec<Bytes>& v, const Vec<Bytes>& w);
  struct DseOp {
    enum Kind : u8 { Call,
                     VolObj,
                     Store,
                     ReadReach,
                     LoadObj };
    Inst* i;
    u32 key;
    Kind kind;
    i64 lo, hi;
  };
  Inst* accessAt(Inst* i, u32& key, i64& off, bool& exact, u32* bytes = nullptr);
  void dseBlock(Block* b, const DseOp* ops, u32 nops, Vec<Bytes>& v, Vec<Bytes>& t, bool apply);
  static bool bytesCover(const Vec<Bytes>& v, u32 key, i64 lo, i64 hi);
  bool overwritten(Inst* s, u32 pos, Vec<u32>& mark, u32 stamp, Vec<Block*>& work);
  void deadStoresTo();
  void deadStores();
  static Inst* soleUser(Inst* i);
  Inst* insertAt(Block* b, u32 at, Op op, u8 ty, Loc loc);
  static bool clobbers(Inst* i) { return i->op == Op::Store || i->op == Op::VStore || isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || i->vol; }
  static constexpr u32 WIDE_BYTES = 8;  // of the widest word a combined access fills
  // byte offsets d[k] cover 0..n-1 once each, shifts are little (8 d) or big
  // endian (8 (n - 1 - d)); order 1 for little, 2 for big endian
  static u32 byteOrder(const i64* d, const u32* sh, u32 n) {
    u32 seen = 0, le = 1, be = 2;
    for (u32 k = 0; k < n; k++) {
      if (d[k] < 0 || d[k] >= (i64)n || (seen >> d[k] & 1))
        return 0;
      seen |= 1u << d[k];
      if (sh[k] != 8 * d[k])
        le = 0;
      if (sh[k] != 8 * (n - 1 - d[k]))
        be = 0;
    }
    return le | be;
  }
  void combineLoads(Block* b);
  void combineStores(Block* b);

  // --- block placement ---

  // Static branch probabilities by Wu and Larus ("Static branch frequency
  // and program profile analysis", MICRO 1994, Algorithm 1): a branch with
  // back edges takes them 88% (the loop branch heuristic); a two-way branch
  // combines all of Ball and Larus' heuristics ("Branch prediction for
  // free", PLDI 1993) that apply, each predicting its successor with the
  // hit rate measured there, by Dempster-Shafer; a successor that throws
  // 1/2^20. Successors are seen as the machine code branches, past blocks of
  // only a jump. Block frequencies follow in reverse postorder, a loop
  // header's times 8; an edge weighs its block's frequency times its
  // probability. Chains are formed by Pettis and
  // Hansen's bottom-up placement (1990): the heaviest edges first join the
  // tail of a chain to the head of another (not back edges, which stay the
  // branch at a loop's bottom; a loop chain from its testing header is
  // rotated, the header last); from the entry's chain on, the
  // next is the one the placed blocks reach by the heaviest edge.
  Vec<i32> innermost;        // by block id: its innermost loop, -1 none
  Vec<Vec<u32>> loopBlocks;  // per loop: its block ids
  Vec<i32> loopParent;       // per loop: enclosing loop, -1 none
  Vec<i32> loopOfHead;       // by block id: the loop it heads, -1 none
  Vec<Vec<double>> prob;
  bool inLoop(i32 l, u32 bid) const {
    if (l < 0)
      return false;
    for (i32 cur = innermost[bid]; cur >= 0; cur = loopParent[(u32)cur])
      if (cur == l)
        return true;
    return false;
  }
  bool inLoop(i32 l, Block* b) const { return inLoop(l, b->id); }
  static bool calls(Block* b);
  static bool stores(Block* b);
  static bool returns(Block* b);
  static bool throws(Block* b);
  static Block* jumpsTo(Block* b);
  Block* through(Block* b);
  // immediate postdominators (Cooper, Harvey and Kennedy, "A Simple, Fast
  // Dominance Algorithm", 2001) on the reversed graph from a virtual exit
  // (index nb) that the blocks without successors reach; -1 for blocks from
  // which no exit is reached
  Vec<i32> ipdom;
  Vec<u32> pnum;
  Vec<u32> pdomIn, pdomOut;
  void postDominators();
  bool postdominates(Block* a, Block* b) const {
    return pdomIn[a->id] < pdomIn[b->id] && pdomIn[b->id] < pdomOut[a->id];
  }
  double branchProb(Block* b);
  void branchProbs();
  double edgeProb(Block* b, u32 k) { return prob[b->id][k]; }
  void sinkFromLoops();
  void loopDepth(Vec<u32>& depth);
  void sinkCompares();
  void preheaders();
  void layout();
  Inst* make(Op op, Inst* a, Inst* b, Block* bb, Loc loc);
  static void putAt(Block* b, u32 j, Inst* x) { b->insts.insert(j, x); }
  static u32 indexOf(Block* b, Inst* x);
  static bool addressOnly(Inst* a, bool fp = false, bool vec = false);
  Inst* addK(Inst* x, i64 k, Block* b, u32& j, Loc loc);
  Inst* op2(Op op, Inst* x, Inst* y, Block* b, u32& j, Loc loc);
  static u32 realUsers(Inst* x);
  void sumLeaves(Inst* x, Vec<Inst*>& out, u32& depth, u32 d = 1);
  bool balanceSums();
  Inst* scaleK(Inst* x, i64 m, Block* b, u32& j, Loc loc);
  static u32 log2of(i64 m);

  // a loop: header H, preheader P (H's one predecessor from outside, pk
  // its index), latches and blocks
  struct Loop {
    Block *H = nullptr, *P = nullptr;
    u32 pk = 0;
    u64 cfgEpoch = 0;
    Vec<Block*> latches;
    Vec<Block*> blocks;
    Vec<u8> in;
  };
  bool loopAt(Block* H, Loop& L);
  bool invariantOp(const Loop& L, Inst* x);
  Inst* hoistExpr(const Loop& L, Inst* x, Block* P);
  bool liftable(const Loop& L, Inst* x, u32 depth = 0);
  bool hoistInvariants();
  bool countable(const Loop& L);
  static Inst* ivStep(const Loop& L, Inst* iv);
  static Inst* ivStepReg(const Loop& L, Inst* iv);
  static bool invOp(const Loop& L, Inst* s);
  Inst* invCopy(const Loop& L, Inst* s, Block* P, u32& j);
  // e as m * iv + k + the invariant terms sym (f * v; with L), linear
  // through additions, subtractions, shifts and products by constants (the
  // step x is iv plus its constant or invariant); extra: a term other than x's
  struct Sym {
    Inst* v;
    i64 f;
  };
  static bool linear(Inst* e, Inst* iv, Inst* x, i64& m, i64& k, bool& extra, const Loop* L = nullptr, Vec<Sym>* sym = nullptr,
                     u32 depth = 0);
  static bool ivTerm(Inst* e, Inst* iv, Inst* x, i64& m, i64& k, bool& plain, const Loop& L, Vec<Sym>& sym);
  Inst* exitTest(const Loop& L, Inst* x, Inst*& n, bool& down, Block*& T, bool multi = false);
  Inst* loopTest(const Loop& L, Block* b);
  bool wordTest(Inst* c, Inst* i0, Inst* n);
  bool guarded(Block* P, Inst* c, Inst* a, Inst* b, Block* to = nullptr, bool ranges = false);
  bool everyIteration(const Loop& L, Inst* p);

  // the addresses b + term of iv in a loop, by base and shift: their
  // accesses, the offsets, the costs per iteration in the index form
  // (idx: the sum b + index or a displacement apart; shift: a shift
  // instruction) and as a pointer (ptr: its step, unless an update form
  // takes it, and displacements that do not fit), reg: a pointer would
  // add a live register (the base stays live in the loop, or is none)
  struct Acc {
    Inst* m;
    i64 d;
    bool plain;  // at the register iv or x (shifted): no displacement
  };
  struct Group {
    static constexpr bool relocatable = true;
    Inst* b;
    i64 m;
    u32 s;  // log2 of m, 64 if no power of two
    Vec<Sym> sym;
    Vec<Inst*> uses;
    Vec<i64> ks;
    Vec<Acc> acc;
    i64 d0 = 0;
    u8 idx = 0, ptr = 0, reg = 0;
    bool shift = false;
    bool back = false;  // a pre form of a register step: the pointer starts a step before d0
    Block* at;          // the block of a pointer's step
  };
  static bool sameSym(const Vec<Sym>& a, const Vec<Sym>& b);
  void accessesAt(Inst* a, i64 d, bool plain, Vec<Acc>& out);
  void costs(Group& g, const Loop& L, i64 c, bool reg, Block* X, const Vec<Group>& gs, Block* T);
  bool dies(Inst* v, Inst* iv, Inst* cmp, const Vec<u8>& gone, u32 depth = 0, const Loop* L = nullptr, const Loop* X = nullptr,
            Inst* xs = nullptr);
  bool testMoves(const Loop& L, Block* T, Inst* x, i64 c, u32 mask, bool sc, const Vec<Group>& gs);

  // an address constant, materialized anywhere
  static bool symbolic(Inst* x) { return x->op == Op::Global || x->op == Op::Func; }
  bool reduceIVs();
  bool lftr();

  // --- scalar promotion of memory in loops, with loop versioning ---

  // A location at an invariant address X that an innermost loop loads and
  // stores, only at X and in one size and kind of value, lives in a register
  // in the loop: loaded in the preheader, its loads the value reaching them,
  // stored on every exit edge (Lu and Cooper, "Register promotion in C
  // programs", PLDI 1997; LLVM LICM's promoteLoopAccessesToScalars). Sound
  // as a store of X runs before every exit (its block dominates the exiting
  // blocks; rotated loops run their header once entered): the loop wrote X
  // on every path, the preheader's load reads what that store could. No
  // calls, system calls or volatile accesses in the loop. In vector loops
  // only full, private stack slots of one fixed vector type qualify.
  // Accesses that may alias X but are affine in the iteration t, a + t * s
  // with invariant a and s, in blocks of every iteration (so within one
  // object, without wrapping), in a loop left only by its counted exit test
  // (T iterations), get run-time checks that X's bytes do not overlap theirs
  // over the T iterations; the loop is copied, the copy promotes X when
  // none overlap, the original runs otherwise (LLVM's LoopVersioningLICM
  // with LoopAccessAnalysis's run-time checks).

  // v is the same in every iteration of L (constant addresses also in it)
  static bool fixedAddr(Inst* v) { return isC(v) || v->op == Op::Global || v->op == Op::Slot; }
  static bool invariant(const Loop& L, Inst* v) { return fixedAddr(v) || !L.in[v->bb->id]; }
  static bool sameAddr(Inst* a, Inst* b);
  Inst* fixedCopy(Inst* v, Block* b, u32& j);
  Inst* affineOp(Op o, Inst* p, Inst* q, Inst* x, bool emit, Block* G, u32& j);
  void promoteIn(const Vec<Block*>& bs, Block* pre, Inst* X, u32 sz, u8 ty, u8 tc, u8 aux = 0, const Vec<u8>* flush = nullptr);
  void cloneLoop(const Vec<Block*>& body, Block* H, u32 pk, Block* P2, Vec<Block*>& cb);
  void versionLoop(const Loop& L, const Vec<Block*>& body, Inst* c, Block*& P1, Block*& P2, Vec<Block*>& cb);
  bool unswitchLoops(i32& budget, bool early);

  struct Promo {
    Inst* X;
    u32 sz;
    u8 ty;
    u32 c0, cn;  // chk[c0 ..] the cn accesses that may alias X
    u8 tc;       // the TypeClass of all accesses of X, else TC_ANY
    u8 aux;      // misaligned flag OR'd across accesses of X
  };
  bool countedTest(const Loop& L, Inst*& i0, Inst*& n, bool& down);

  // The checks hold over the iterations of loops around L as well, by the
  // ranges of the whole nest (each access's lowest and highest address, as
  // Polly's run-time alias checks: Doerfert, Grosser and Hack, "Optimistic
  // loop optimization", CGO 2017): checked once before the outermost such
  // loop whose iterations each run L (counted loops, L entered on every
  // path or under a condition invariant in them), as LoopVersioningLICM's
  // one check: where it fails the original loop runs.
  struct Level {
    static constexpr bool relocatable = true;
    Loop L;
    Inst *i0, *n, *g;  // counted bounds; g: the condition entering the inner loop
    bool down;
  };
  void nest(Loop& L, Inst* i0, Inst* n, bool down, Vec<Level>& ls);
  bool affineOf(const Loop* single, const Vec<Level>* ls, u32 m, Inst* x, Inst*& a, Vec<Inst*>& s, bool emit, Block* G, u32& j, u32 depth = 0);
  bool nestAffine(const Vec<Level>& ls, u32 m, Inst* x, Inst*& a, Vec<Inst*>& s, bool emit, Block* G, u32& j, u32 depth = 0) {
    return affineOf(nullptr, &ls, m, x, a, s, emit, G, j, depth);
  }
  bool nestCheck(const Vec<Level>& ls, u32 m, const Vec<Promo>& ps, const Vec<Inst*>& chk, bool emit, Block* G, u32& j, Inst*& bad);
  bool promoteLoop(Loop& L);
  bool promoteLoops();
  bool sinkLoopStores();

  // --- scalar replacement of array references across iterations ---

  // In an innermost loop, a load at B + m * iv + k (B invariant, iv a basic
  // induction variable of constant step c) that runs every iteration reads
  // what the latest access to its bytes, d iterations before at k + d * m * c,
  // stored or loaded: that value rotates through d header phis, preloaded in
  // the preheader (Callahan, Carr and Kennedy, "Improving register allocation
  // for subscripted variables", PLDI 1990; Carr and Kennedy, TOPLAS 1994;
  // GCC's predictive commoning). No calls, volatile or vector stores in the
  // loop; no other store may write the object.
  struct Ref {
    Inst *i, *B;
    i64 m, k;
    i32 blk;
    u32 idx;
    bool before(const Ref& o) const { return blk < o.blk || (blk == o.blk && idx < o.idx); }
  };
  bool ivAffine(const Loop& L, Inst* e, Inst* iv, i64 s, Inst*& B, i64& m, i64& k, u32 depth = 0);
  static bool sameBase(Inst* a, Inst* b) { return a == b || (a && b && sameAddr(a, b)); }
  u8 accessTy(Inst* i);
  bool carryLoads(Loop& L, const Vec<Inst*>& ivs, u32 budget);
  bool replaceRefs(Loop& L, const u32* budget);
  bool replaceArrayRefs();
  bool foldOp(Inst* u, Inst* v);
  void endUses(Inst* v, Inst* stop, Vec<Inst*>& out);
  bool within(Inst* v, Block* b, u32 last);
  static bool dependsOn(Inst* v, Inst* from, u32 depth = 0);
  bool foldsRebased(Inst* u, Inst* from, i64 k);
  Inst* rebase(Inst* v, Inst* from, Inst* to, i64 k, Block* b, u32& j);
  void rebaseAccess(Inst* u, Inst* from, Inst* to, i64 k);
  void moveAfter(Block* B, Inst* x, Inst* a);
  bool placeSteps();
  i64 stride(Inst* x, Block* H, const Vec<u8>& in);
  bool prefetchLoops();
  static bool below(Inst* x, u32 b, u32 W);
  bool countedLoops();
  Block* newBlock(Block* a);
  void tidy();
  void fixpoint(bool late = false);
  void combineConstStores(Block* b);
  u32 flushConst(Block* b, Vec<Inst*>& run, Vec<i16>& bytes, u32 j);
  bool fusable(u8 ty);
  static bool single(Inst* x, Block* b);
  Inst* product(Inst* x, Block* b, bool& neg);
  Inst* negate(Inst* x, Block* b, u32& k);
  bool carried(Inst* i, Inst* c);
  void contract();
  // reusable scratch buffers across hot passes to reduce malloc/free traffic
  Vec<u8> scrDem, scrByte, scrByte2;
  Vec<u32> scrU32, scrU32b;
  Vec<i32> scrI32, scrI32b;
  Vec<i16> scrI16;
  Vec<u64> scrU64;
  Vec<Block*> scrBlocks, scrBlocks2;
  Vec<Inst*> scrInsts, scrInsts2, scrInsts3, scrAv, scrWl;
  Vec<Fact> scrFacts;
  Vec<HEnt> scrHEnts;
  Vec<Bytes> scrBytes, scrBytes2;
  Vec<Vec<Bytes>> dseIn;
  Vec<DseOp> dseOps;
  Vec<Vec<Inst*>> loadIn, loadOut;
  u64 loadsEpoch = 0, loadsCfgEpoch = 0;
  bool loadsStable = false;
  Vec<u32> availSeen;
  u32 availGen = 0;
  Vec<EVal> unrollEnv;
  Vec<i32> unrollSlotOf;
  Vec<Inst*> unrollMap;

  void run();
};
