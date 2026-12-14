// rivr - SSA optimizer shared state and pass declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "fold.h"
#include "scev.h"
#include "simplify.h"

#ifndef RIVR_NOINLINE
#if defined(__GNUC__) && !defined(__clang__)
#define RIVR_NOINLINE __attribute__((noinline, noclone))
#elif defined(__GNUC__)
#define RIVR_NOINLINE __attribute__((noinline))
#else
#define RIVR_NOINLINE
#endif
#endif

// Per-function epoch and scalar state reset by Opt::resetEpochs() in getOpt().
struct OptEpochs {
  u64 wEpoch = 0, zeroEpoch = 0;
  u64 narrowEpoch = 0, narrowCfgEpoch = 0, sroaEpoch = 0;
  u64 simpEpoch = 0, simpCfgEpoch = 0;
  u64 cseEpoch = 0, cseCfgEpoch = 0, promoteEpoch = 0, deadSlotsEpoch = 0;
  u64 domCondEpoch = 0, domCondCfgEpoch = 0;
  u64 domEpoch = 0, loopHeadersEpoch = 0;
  u64 escEpoch = 0, escCfgEpoch = 0;
  u64 aoEpoch = 0;
  u64 memOpsEpoch = 0;
  u64 blkMemEpoch = 0, blkMemCfgEpoch = 0;
  u64 loadsEpoch = 0, loadsCfgEpoch = 0;
  bool changed = false;
  bool postVec = false;
  bool expanded = false;
  bool stale = false;  // unrollLoops: the CFG changed since its analyses
  bool wKeep = false;  // inside simplify(): value-preserving rules keep widths sound
  bool simpActive = false;
  i32 threadBudget = 0;  // copied operations for decisions by known ranges, -1: not yet counted
  Block* evalP = nullptr;
  const Vec<Block*>* evalLoop = nullptr;
  i8 mainCalled = -1;
  u32 globalEscGen = 0;
  u32 slotReachW = 0;
  bool loadsStable = false;
  bool loadOutValid = false;
};

struct Opt : OptEpochs {
  IRModule& M;
  IRFunc* f;

  Opt(IRModule& m, IRFunc* fn);
  ~Opt();
  void resetEpochs() {
    static_cast<OptEpochs&>(*this) = {};
    rpo = {};
    order = {};
    idom = {};
  }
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

  // --- known bits / value bounds ---
  struct ValBounds {
    u8 u, s;  // unsigned bit width (0..W), signed bit width (1..W; 0 unvisited)
    bool isBool() const { return u <= 1; }
    bool nonNeg(u32 w) const { return u < w; }
    bool fitsU(u32 b) const { return u <= b; }
    bool fitsS(u32 b) const { return s <= b; }
    bool fits(u32 b, bool sign) const { return sign ? s <= b : u <= b; }
    u64 uMask() const { return u >= 64 ? ~0ull : (1ull << u) - 1; }
  };
  // upper bounds on the unsigned and signed bit widths of word x from its
  // operands' bounds (argFn(operand, ctx), or {W, W} if argFn is null)
  ValBounds boundsOf(Inst* x, ValBounds (*argFn)(Inst*, void*), void* ctx);
  // known unsigned and signed widths of the words of f, cached by irEpoch
  // (single optimistic fixpoint over RPO)
  Vec<ValBounds> btab;
  u32 inductionWidth(Inst* p);
  void computeBounds();
  ValBounds bounds(Inst* x);
  RIVR_NOINLINE ValBounds boundsTo(Inst* x, u32 depth);
  u32 width(Inst* x) { return bounds(x).u; }
  u32 signWidth(Inst* x) { return bounds(x).s; }
  static u64 lowMask(u32 bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }
  bool foldMaskedCmp(Inst* i);
  bool foldRemZero(Inst* i);
  bool knownBits(Inst* i);
  bool foldUAddSat(Inst* i);
  bool foldAbsMinMax(Inst* i);
  bool foldBitToggle(Inst* i);
  bool foldSelectArms(Inst* i);
  bool simplifyInst(Inst* i);
  Vec<Inst*> simpWl;
  Vec<u8> simpIn;
  void simpPush(Inst* x);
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
  bool factor(Op out, Vec<Inst*>& ls, Block* b, u32& j, const Loc& loc);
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

  Slice<Block*> rpo;
  Vec<Block*> loopHeaders;     // natural loop headers in rpo order
  Slice<i32> order, idom;      // by block id
  Vec<i32> firstKid, nextSib;  // dominator tree children as intrusive sibling lists
  Vec<u32> domIn, domOut;      // Euler-tour timestamps on the dominator tree
  void dominators();
  void ensureLoopHeaders();
  bool hasLoops() {
    ensureLoopHeaders();
    return loopHeaders.n != 0;
  }

  // chained hash table, scopes undo their insertions in LIFO order
  struct Entry {
    u64 h;
    Inst* i;
    i32 next;
    u32 callGen;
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
    void reset(u8 t);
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
    Inst* atEntry(Block* b);
    // the uses of v outside the defining blocks and the blocks in skip
    void rewrite(Inst* v, const Vec<u8>* skip = nullptr);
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
  void thread();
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
  bool dfaThread();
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
    static constexpr bool zeroInit = true;
    u8 k = 0;
    bool slot = false;
    bool data = false;
    u32 g = 0;
    i64 v = 0;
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
    static constexpr bool zeroInit = true;
    bool slot;
    u32 obj;
    bool ok;
    Vec<i16> bytes;
  };
  Vec<KnownMem> knownMem;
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
  bool recognizeMemLoops();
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
  Vec<u64> slotReachBits;  // [b->id * slotReachW + (bit >> 6)]
  Vec<i32> slotBit;        // by slot: bit index in slotReachBits, -1 if none
  Vec<Inst*> aoVal;
  Vec<u32> aoSeen;
  u32 aoGen = 0;
  Inst* addrObjSlow(Inst* a);
  Inst* addrObj(Inst* a) {
    Op op = a->op;
    if (op == Op::Slot || op == Op::Global)
      return a;
    if (op == Op::Add && a->args[1]->op == Op::Const &&
        (a->args[0]->op == Op::Slot || a->args[0]->op == Op::Global))
      return a->args[0];
    if (op != Op::Add && op != Op::Sub && op != Op::Phi)
      return nullptr;
    return addrObjSlow(a);
  }
  void slotEscapeAnalysis();
  bool slotPrivateAt(u32 s, Block* b);
  bool privateObject(Inst* obj);
  bool globalPrivate(u32 g) {
    return globalEscGen && g < M.escapes.n && !M.escapes[g] && g < globalEscapes.n && globalEscapes[g] != globalEscGen;
  }
  bool readOnly(Inst* obj) { return readOnlyObject(M, obj); }
  bool mayAlias(Inst* s, u32 n, Inst* l, u32 m, Block* at = nullptr, u8 cs = TC_ANY, u8 cl = TC_ANY);
  static u32 accessBytes(Inst* i) {
    if (i->op == Op::Load || i->op == Op::Store)
      return i->size;
    if (i->op == Op::VLoad && !i->imm && (i->aux == 0 || i->aux == 2) && i->args.n >= 2 &&
        i->args[1]->op == Op::Const && i->args[1]->imm > 0 && i->args[1]->imm <= 64)
      return (u32)i->args[1]->imm * (i->size ? i->size : laneBytes(i->ty));
    if (i->op == Op::VStore && !i->imm && (i->aux == 0 || i->aux == 2) && i->args.n >= 3 &&
        i->args[2]->op == Op::Const && i->args[2]->imm > 0 && i->args[2]->imm <= 64)
      return (u32)i->args[2]->imm * (i->size ? i->size : laneBytes(i->args[1]->ty));
    return 0;
  }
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
  // per-block memory-effect summary, lazily computed and cached by irEpoch/cfgEpoch
  enum : u8 {
    BM_LOAD = 1 << 0,
    BM_STORE = 1 << 1,
    BM_CALL = 1 << 2,
    BM_VOL = 1 << 3,
    BM_RET = 1 << 4,
    BM_NONVOL_STORE = 1 << 5,
  };
  struct BlkMemSum {
    u8 flags;
    u32 storeObj;  // ~0u: none, ~1u: multiple/unknown, else key (imm*2 + isGlobal)
    u64 loadMask;  // bitmask of loaded object keys (< 64); ~0ull if unknown or >= 64
  };
  Vec<BlkMemSum> blkMem;
  u8 fnMemFlags = 0;
  void ensureBlkMem();
  Vec<MemOp> scrMemOps;
  Vec<u32> memOpIdx;
  void transferLoads(Block* b, const MemOp* ops, u32 nops, Vec<Inst*>& av, bool apply);
  bool loads(bool keepOut = false);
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
  Inst* insertAt(Block* b, u32 at, Op op, u8 ty, const Loc& loc,
                 Inst* a = nullptr, Inst* c = nullptr, Inst* d = nullptr);
  static bool clobbers(Inst* i) { return i->op == Op::Store || i->op == Op::VStore || isMemWrite(i->op) || isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || i->vol; }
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
  Inst* make(Op op, Inst* a, Inst* b, Block* bb, const Loc& loc);
  static void putAt(Block* b, u32 j, Inst* x) { b->insts.insert(j, x); }
  static u32 indexOf(Block* b, Inst* x);
  static bool addressOnly(Inst* a, bool fp = false, bool vec = false);
  Inst* addK(Inst* x, i64 k, Block* b, u32& j, const Loc& loc);
  Inst* op2(Op op, Inst* x, Inst* y, Block* b, u32& j, const Loc& loc);
  static u32 realUsers(Inst* x);
  void sumLeaves(Inst* x, Vec<Inst*>& out, u32& depth, u32 d = 1);
  bool balanceSums();
  Inst* scaleK(Inst* x, i64 m, Block* b, u32& j, const Loc& loc);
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
  bool hoistInvariants(bool pureOnly = false);
  bool countable(const Loop& L);
  static Inst* ivStep(const Loop& L, Inst* iv);
  static Inst* ivStepReg(const Loop& L, Inst* iv);
  static bool invOp(const Loop& L, Inst* s);
  Inst* invCopy(const Loop& L, Inst* s, Block* P, u32& j);
  using Sym = SymTerm;
  Inst* exitTest(const Loop& L, Inst* x, Inst*& n, bool& down, Block*& T, bool multi = false);
  Inst* loopTest(const Loop& L, Block* b, bool allowNe = false);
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
    static constexpr bool zeroInit = true;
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
  static bool fixedAddr(Inst* v) { return ::fixedAddr(v); }
  static bool invariant(const Loop& L, Inst* v) { return fixedAddr(v) || !L.in[v->bb->id]; }
  static bool sameAddr(Inst* a, Inst* b) { return ::sameAddr(a, b); }
  Inst* fixedCopy(Inst* v, Block* b, u32& j);
  Inst* affineOp(Op o, Inst* p, Inst* q, Inst* x, bool emit, Block* G, u32& j);
  void promoteIn(const Vec<Block*>& bs, Block* pre, Inst* X, u32 sz, u8 ty, u8 tc, u8 aux = 0, const Vec<u8>* flush = nullptr,
                 bool packed = false);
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
    static constexpr bool zeroInit = true;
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
  static bool sameBase(Inst* a, Inst* b) { return ::sameBase(a, b); }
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
  Vec<u32> availSeen;
  u32 availGen = 0;
  Vec<EVal> unrollEnv;
  Vec<i32> unrollSlotOf;
  Vec<Inst*> unrollMap;

  void trimScratch();
  void run();
};

template <class T>
static inline void trimScratchVec(Vec<T>& v, u32 maxBytes = 16384) {
  static_assert(std::is_trivially_destructible<T>::value, "trimScratchVec requires POD T");
  trimVecRaw(v.raw(), sizeof(T), maxBytes);
}

template <class T>
static inline void trimNestedVec(Vec<Vec<T>>& v, u32 maxOuter = 64, u32 maxInnerBytes = 4096) {
  static_assert(std::is_trivially_destructible<T>::value, "trimNestedVec requires POD T");
  trimNestedVecRaw(v.raw(), sizeof(T), maxOuter, maxInnerBytes);
}
