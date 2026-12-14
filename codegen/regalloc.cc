// rivr - target independent linear scan register allocation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Instruction i has use position 2i and def position 2i+1. Each vreg gets an
// interval of live ranges with holes, from block liveness (Wimmer and Franz:
// "Linear Scan Register Allocation on SSA Form"), without splitting: a vreg
// lives in one register or in its spill slot. Physical registers used for
// calling convention moves and clobbered by calls form fixed ranges. Copies
// make their operands prefer the same register, spill choice weighs uses by
// loop depth. Spilled vregs are accessed through reserved scratch registers;
// a vreg whose only definition loads a constant is rematerialized instead
// (Briggs, Cooper and Torczon 1992): no slot, the load again at each use,
// so it costs a quarter of its weight to spill. Targets with few registers
// allocate a class's scratch registers too: its spilled vregs are rewritten
// into short-lived temporaries and the scan runs again (spill everywhere,
// iterated: Chaitin 1982, Poletto and Sarkar 1999), the scratch registers
// reserved only if a temporary cannot get a register. They also restrict
// vregs to a subset of their class (byte registers of i386). Classes may
// share registers (x86 xmm, AArch64 v: floats and vectors); the spill hooks
// get the vreg's class, slots its size (vectors: the unit's width).
#include <cmath>
#include "codegen/cfg.h"
#include "codegen/frame.h"
#include "codegen/target.h"

namespace {

const u32 NONE = UINT32_MAX;

struct Range {
  u32 s, e;
};

static inline void insertionSortRanges(Range* p, u32 m) {
  for (u32 i = 1; i < m; i++) {
    Range key = p[i];
    u32 j = i;
    while (j && key.s < p[j - 1].s) {
      p[j] = p[j - 1];
      j--;
    }
    p[j] = key;
  }
}

static RIVR_NOINLINE void heapSortRanges(Range* p, u32 m) {
  auto sift = [&](u32 root, u32 end) {
    Range v = p[root];
    for (;;) {
      u32 c = root * 2 + 1;
      if (c >= end)
        break;
      if (c + 1 < end && p[c].s < p[c + 1].s)
        c++;
      if (!(v.s < p[c].s))
        break;
      p[root] = p[c];
      root = c;
    }
    p[root] = v;
  };
  for (u32 i = m / 2; i--;)
    sift(i, m);
  for (u32 end = m; end > 1;) {
    end--;
    Range tmp = p[0];
    p[0] = p[end];
    p[end] = tmp;
    sift(0, end);
  }
}

RIVR_NOINLINE static void introSortRanges(Range* p, u32 m, u32 depth) {
  while (m > 24) {
    if (!depth) {
      heapSortRanges(p, m);
      return;
    }
    depth--;
    u32 mid = m >> 1;
    if (p[mid].s < p[0].s)
      std::swap(p[0], p[mid]);
    if (p[m - 1].s < p[0].s)
      std::swap(p[0], p[m - 1]);
    if (p[m - 1].s < p[mid].s)
      std::swap(p[mid], p[m - 1]);
    u32 pivot = p[mid].s;
    u32 i = 0, j = m;
    for (;;) {
      do
        i++;
      while (p[i].s < pivot);
      do
        j--;
      while (pivot < p[j].s);
      if (i >= j)
        break;
      std::swap(p[i], p[j]);
    }
    u32 left = j + 1, right = m - left;
    if (left < right) {
      introSortRanges(p, left, depth);
      p += left;
      m = right;
    } else {
      introSortRanges(p + left, right, depth);
      m = left;
    }
  }
  insertionSortRanges(p, m);
}

static RIVR_NOINLINE void sortRanges(Range* p, u32 m) {
  // liveness pushes ranges in reverse block/inst order, so descending is common
  if (p[0].s > p[m - 1].s)
    for (u32 lo = 0, hi = m - 1; lo < hi; lo++, hi--)
      std::swap(p[lo], p[hi]);
  bool sorted = true;
  for (u32 i = 1; i < m; i++)
    if (p[i].s < p[i - 1].s) {
      sorted = false;
      break;
    }
  if (sorted)
    return;
  if (m <= 24) {
    insertionSortRanges(p, m);
    return;
  }
  introSortRanges(p, m, 2u * (31u - (u32)__builtin_clz(m)));
}

// sorted, disjoint ranges
struct Ranges {
  static constexpr bool relocatable = true;
  Range inl[2];
  u32 n = 0;
  Vec<Range> ext;
  const Range* data() const { return ext.n ? ext.p : inl; }
  Range* data() { return ext.n ? ext.p : inl; }
  const Range& operator[](u32 i) const { return data()[i]; }
  Range& operator[](u32 i) { return data()[i]; }
  RIVR_NOINLINE void clear() {
    n = 0;
    ext.clear();
  }
  RIVR_NOINLINE void trim(u32 maxBytes = 4096) {
    n = 0;
    if ((size_t)ext.cap * sizeof(Range) > maxBytes)
      ext.reset();
    else
      ext.clear();
  }
  [[gnu::noinline]] void push(Range x) {
    if (!ext.n) {
      if (n < 2) {
        inl[n++] = x;
        return;
      }
      ext.reserve(4);
      ext.push(inl[0]);
      ext.push(inl[1]);
    }
    ext.push(x);
    n = ext.n;
  }
  [[gnu::noinline]] void finish() {
    if (n <= 1)
      return;
    if (!ext.n) {
      if (inl[1].s < inl[0].s) {
        Range tmp = inl[0];
        inl[0] = inl[1];
        inl[1] = tmp;
      }
      if (inl[1].s <= inl[0].e + 1) {
        if (inl[1].e > inl[0].e)
          inl[0].e = inl[1].e;
        n = 1;
      }
      return;
    }
    Range* p = ext.p;
    u32 m = ext.n;
    sortRanges(p, m);
    u32 k = 0;
    for (u32 i = 0; i < m; i++) {
      if (k && p[i].s <= p[k - 1].e + 1) {
        if (p[i].e > p[k - 1].e)
          p[k - 1].e = p[i].e;
      } else
        p[k++] = p[i];
    }
    if (k <= 2) {
      for (u32 i = 0; i < k; i++)
        inl[i] = p[i];
      ext.clear();
      n = k;
    } else {
      ext.n = k;
      n = k;
    }
  }
  u32 start() const { return data()[0].s; }
  u32 end() const { return data()[n - 1].e; }
  [[gnu::noinline]] bool covers(u32 p) const {
    const Range* rp = data();
    u32 lo = 0, hi = n;
    while (lo < hi) {
      u32 mid = (lo + hi) / 2;
      if (rp[mid].e < p)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo < n && rp[lo].s <= p;
  }
  bool coversFrom(u32 p, u32& cur) const {
    const Range* rp = data();
    while (cur < n && rp[cur].e < p)
      cur++;
    return cur < n && rp[cur].s <= p;
  }
  // the end of the last range before p, 0 if none, advancing cur monotonically
  u32 endBeforeFrom(u32 p, u32& cur) const {
    const Range* rp = data();
    while (cur < n && rp[cur].e < p)
      cur++;
    return cur ? rp[cur - 1].e : 0;
  }
  // first position both cover, NONE if disjoint
  [[gnu::noinline]] u32 intersect(const Ranges& o) const {
    const Range *rp = data(), *op = o.data();
    if (!n || !o.n || rp[n - 1].e < op[0].s || op[o.n - 1].e < rp[0].s)
      return NONE;
    u32 i = 0, j = 0;
    if (o.n > 8 && op[0].e < rp[0].s) {
      u32 lo = 0, hi = o.n;
      while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (op[mid].e < rp[0].s)
          lo = mid + 1;
        else
          hi = mid;
      }
      j = lo;
    } else if (n > 8 && rp[0].e < op[0].s) {
      u32 lo = 0, hi = n;
      while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (rp[mid].e < op[0].s)
          lo = mid + 1;
        else
          hi = mid;
      }
      i = lo;
    }
    while (i < n && j < o.n) {
      const Range &a = rp[i], &b = op[j];
      if (a.e < b.s)
        i++;
      else if (b.e < a.s)
        j++;
      else
        return a.s > b.s ? a.s : b.s;
    }
    return NONE;
  }
  // first position both cover from o[cur] onward, advancing cur past ranges ending before r[0].s
  RIVR_NOINLINE u32 intersectFrom(const Ranges& o, u32& cur) const {
    u32 on = o.n;
    if (cur >= on)
      return NONE;
    const Range *rp = data(), *op = o.data();
    Range b = op[cur];
    u32 s0 = rp[0].s;
    if (b.e >= s0) {
      if (rp[n - 1].e < b.s)
        return NONE;
      if (b.s <= rp[0].e)
        return s0 > b.s ? s0 : b.s;
    }
    return intersectFromSlow(o, cur);
  }
  [[gnu::noinline]] u32 intersectFromSlow(const Ranges& o, u32& cur) const {
    const Range *rp = data(), *op = o.data();
    u32 s0 = rp[0].s, on = o.n;
    while (cur < on && op[cur].e < s0)
      cur++;
    if (cur >= on || rp[n - 1].e < op[cur].s)
      return NONE;
    if (op[cur].s <= rp[0].e)
      return s0 > op[cur].s ? s0 : op[cur].s;
    u32 i = 1, j = cur, rn = n;
    while (i < rn && j < on) {
      const Range &a = rp[i], &b = op[j];
      if (a.e < b.s)
        i++;
      else if (b.e < a.s)
        j++;
      else
        return a.s > b.s ? a.s : b.s;
    }
    return NONE;
  }
};

}  // namespace

// loopDepth is defined in codegen/cfg.cc

namespace {

// state of the iterated spill everywhere rewriting
struct Split {
  Vec<i32> home;    // by vreg: its stack slot once rewritten into temporaries
  Vec<u8> temp;     // by vreg: a temporary of spill code
  Vec<u8> isHome;   // by slot: a home slot, accessed by placeholder spill code
  Vec<i32> within;  // by vreg: the header of the loop a loop temporary holds it in, -1 none

  Vec<std::pair<u32, double>> retry;  // vreg, minimum spill weight after freeing a register in its loop header
  u32 rounds = 0;
  u8 noTemps[RC_COUNT] = {};
};

struct RegallocScratch {
  Vec<u64> gen, kill;
  Vec<u32> uses, us, ds;
  Vec<MInst> out;
  Vec<u8> over;
  Split sp;
};
static RegallocScratch rsc;

// removes instructions whose defs are all vregs no other instruction reads,
// like address arithmetic that selection folded into its loads; stores,
// calls, branches, volatile accesses and anything defining physical registers stay
bool deadDefs(MFunc& f, Target& T, Vec<u64>& gen, Vec<u64>& kill) {
  u32 nb = f.blocks.n, nv = f.nvregs - VREG0, W = (nv + 63) / 64;
  Vec<u32>& uses = rsc.uses;
  uses.assign(nv, 0);
  gen.assign(nb * W, 0);
  kill.assign(nb * W, 0);
  Vec<u32>& us = rsc.us;
  Vec<u32>& ds = rsc.ds;
  bool clob;
  for (u32 b = 0; b < nb; b++) {
    u64 *g = gen.p + b * W, *k = kill.p + b * W;
    for (MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      us.clear();
      ds.clear();
      instOperands(T, f, m, us, ds, clob);
      for (u32 u : us)
        if (isVreg(u)) {
          u32 x = u - VREG0;
          uses[x]++;
          if (!(k[x >> 6] >> (x & 63) & 1))
            g[x >> 6] |= 1ull << (x & 63);
        }
      for (u32 d : ds)
        if (isVreg(d)) {
          u32 x = d - VREG0;
          k[x >> 6] |= 1ull << (x & 63);
        }
    }
  }
  bool killed = false;
  for (bool again = true; again;) {
    again = false;
    for (u32 b = f.blocks.n; b-- > 0;) {
      Vec<MInst>& is = f.blocks[b].insts;
      u32 k = 0;
      for (u32 j = 0; j < is.n; j++) {
        MInst& m = is[j];
        bool dead = false;
        if (!(m.flags & (MF_DBG | MF_VOL | MF_SIDE)) && m.nd) {
          bool maybe = true;
          if (m.op != OP_ASM) {
            for (u32 q = 0; q < m.nd; q++) {
              u32 d = m.r[q];
              if (!isVreg(d)) {
                maybe = false;
                break;
              }
              u32 self = 0;
              u32 nops = (u32)m.nd + m.nu;
              for (u32 i = 0; i < nops; i++)
                self += m.r[i] == d;
              if (uses[d - VREG0] > self) {
                maybe = false;
                break;
              }
            }
          }
          if (maybe && T.symKind(m.op) != SYM_BLOCK) {
            us.clear();
            ds.clear();
            instOperands(T, f, m, us, ds, clob);
            dead = !clob && ds.n;
            for (u32 d : ds) {
              if (!isVreg(d)) {
                dead = false;
                break;
              }
              u32 self = 0;
              for (u32 u : us)
                self += u == d;
              if (uses[d - VREG0] != self)
                dead = false;
            }
            if (dead) {
              for (u32 u : us)
                if (isVreg(u))
                  uses[u - VREG0]--;
              again = killed = true;
            }
          }
        }
        if (!dead)
          is[k++] = m;
      }
      is.resize(k);
    }
  }
  return killed;
}

// the natural loops of f, their nesting and dedicated preheaders
struct Loops {
  Vec<Vec<u32>> body;   // the header first
  Vec<Vec<u32>> preds;  // block predecessors
  Vec<u64> in;          // body bits, W words per loop
  Vec<i32> inner;       // by block: its innermost loop, -1 none
  Vec<i32> parent;      // by loop: the loop around it, -1 none
  Vec<i32> pre;         // by loop: its preheader, -1 none
  u32 W = 0;
  bool has(u32 l, u32 b) const { return in[l * W + b / 64] >> (b % 64) & 1; }
  RIVR_NOINLINE Loops(MFunc& f, Target& T) {
    u32 nb = f.blocks.n;
    Vec<i32> idom;
    if (hasBackEdge(f)) {
      blockDominators(f, idom);
      naturalLoops(f, idom, body);
    }
    if (body.n)
      blockPreds(f, preds);
    W = (nb + 63) / 64;
    in.assign(body.n * W, 0);
    for (u32 l = 0; l < body.n; l++)
      for (u32 b : body[l])
        in[l * W + b / 64] |= 1ull << (b % 64);
    inner.assign(nb, -1);
    for (u32 l = 0; l < body.n; l++)
      for (u32 b : body[l])
        if (inner[b] < 0 || body[(u32)inner[b]].n > body[l].n)
          inner[b] = (i32)l;
    parent.resize(body.n);
    pre.resize(body.n);
    for (u32 l = 0; l < body.n; l++) {
      u32 h = body[l][0];
      parent[l] = -1;
      for (u32 o = 0; o < body.n; o++)
        if (o != l && has(o, h) && body[o].n > body[l].n && (parent[l] < 0 || body[o].n < body[(u32)parent[l]].n))
          parent[l] = (i32)o;
      // the only predecessor outside, ending in a jump to the header
      i32 P = -1;
      for (u32 q : preds[h])
        if (!has(l, q))
          P = P == -1 || P == (i32)q ? (i32)q : -2;
      pre[l] = -1;
      if (P >= 0 && f.blocks[(u32)P].succs.n == 1 && jumpAt(f, T, (u32)P, h) >= 0)
        pre[l] = P;
    }
  }
  // the index of block p's jump to h, -1 if it ends otherwise
  RIVR_NOINLINE static i32 jumpAt(MFunc& f, Target& T, u32 p, u32 h) {
    Vec<MInst>& pi = f.blocks[p].insts;
    i32 j = (i32)pi.n - 1;
    while (j >= 0 && (pi[(u32)j].flags & MF_DBG))
      j--;
    return j >= 0 && pi[(u32)j].op != OP_TABLE && pi[(u32)j].op != OP_ASM && T.symKind(pi[(u32)j].op) == SYM_BLOCK && pi[(u32)j].sym == h ? j : -1;
  }
};

// a spill load or store of vreg (or register) v of class c and slot s,
// built on a placeholder register of the class; the final rewrite builds it again
RIVR_NOINLINE void buildAccess(MInst& m, MFunc& f, Target& T, bool load, u32 v, u32 s, const MInst& at, u8 c) {
  u32 ph = !isVreg(v) ? v : f.order[c].n ? f.order[c][0]
                                         : T.ri.order[c][0];
  m = load ? T.spillLoad(ph, s, c) : T.spillStore(ph, s, c);
  for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
    if (m.r[j] == ph)
      m.r[j] = v;
  m.line = at.line;
  m.file = at.file;
  m.site = at.site;
}

RIVR_NOINLINE MInst access(MFunc& f, Target& T, bool load, u32 v, u32 s, const MInst& at, u8 c) {
  MInst m;
  buildAccess(m, f, T, load, v, s, at, c);
  return m;
}

RIVR_NOINLINE void emitAccess(Vec<MInst>& out, MFunc& f, Target& T, bool load, u32 v, u32 s, const MInst& at, u8 c) {
  buildAccess(out.add(), f, T, load, v, s, at, c);
}

RIVR_NOINLINE bool sameInst(const MInst& a, const MInst& b) {
  if (a.op != b.op || a.nd != b.nd || a.nu != b.nu || a.sym != b.sym || a.imm != b.imm || a.aux != b.aux)
    return false;
  for (u32 j = 0; j < MI_OPS; j++)
    if (a.r[j] != b.r[j])
      return false;
  return true;
}

// m is spill code built by access() on a vreg, not an instruction with a
// memory operand folded from a slot
RIVR_NOINLINE bool isAccess(MFunc& f, Target& T, const MInst& m) {
  u32 v = 0;
  for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
    if (isVreg(m.r[j])) {
      if (v && v != m.r[j])
        return false;
      v = m.r[j];
    }
  return v && sameInst(m, access(f, T, m.nd != 0, v, m.sym, m, f.vregClass(v)));
}

// one spilled use of m read from its slot by a memory operand form of the
// instruction (Appel and George 2001: spilling for CISC machines)
template <class Slot, class InArg>
void foldUse(const MFunc& f, Target& T, MInst& m, Slot slot, InArg inArg) {
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++) {
    u32 r = m.r[j];
    i32 s = slot(r);
    if (s >= 0 && T.foldSpill(f, m, j, (u32)s))
      return;
    i64 off = inArg(r);
    if (off >= 0 && (!m.nd || m.r[0] != r) && T.foldSpill(f, m, j, 0)) {
      m.flags = (m.flags & ~(u32)MF_FRAME) | MF_INARG;
      m.sym = 0;
      m.imm += off;
      return;
    }
  }
}

struct LoopExit {
  u32 b, target;
  bool atStart;
};

struct LoopTempSpec {
  static constexpr bool relocatable = true;
  u32 l = 0;
  bool rw = false, loadInPre = true;
  Vec<LoopExit> exits;
};

struct LiveThruSpec {
  static constexpr bool relocatable = true;
  u32 y = 0, l = 0;
  Vec<LoopExit> exits;
};

// Exit placement points for vreg x leaving loop l; false if any live-out exit is a critical edge.
RIVR_NOINLINE bool findLoopExits(MFunc& f, Target& T, const Loops& L, const Vec<u64>& lin, u32 W, u32 l, u32 x, Vec<LoopExit>& exits) {
  exits.clear();
  for (u32 u : L.body[l])
    for (u32 v : f.blocks[u].succs) {
      if (L.has(l, v))
        continue;
      if (!(lin[v * W + x / 64] >> (x % 64) & 1))
        continue;
      bool allIn = v != 0 && L.preds[v].n > 0;
      for (u32 p : L.preds[v])
        if (!L.has(l, p)) {
          allIn = false;
          break;
        }
      if (allIn) {
        bool seen = false;
        for (const LoopExit& e : exits)
          if (e.atStart && e.b == v) {
            seen = true;
            break;
          }
        if (!seen)
          exits.push(LoopExit{v, 0, true});
      } else if (f.blocks[u].succs.n == 1 && Loops::jumpAt(f, T, u, v) >= 0)
        exits.push(LoopExit{u, v, false});
      else
        return false;
    }
  return true;
}

RIVR_NOINLINE MInst firstRealRef(const MFunc& f, const MBlock& mb) {
  for (const MInst& m : mb.insts)
    if (!(m.flags & MF_DBG))
      return m;
  MInst ref;
  ref.line = f.line;
  ref.file = f.file;
  return ref;
}

// each use of a vreg in out reads a new temporary loaded (or rematerialized)
// before it, each def writes one stored to the vreg's home slot after it
// at: by vreg the loops whose accesses take a loop temporary
// ltSplits: live-through vregs split around loops to free registers inside them
void spillEverywhere(MFunc& f, Target& T, Split& sp, const Vec<u8>& out, const Vec<u8>& remat,
                     const Vec<i32>& rdefIdx, const Vec<MInst>& rematDefs,
                     const Vec<i32>& slot, const Loops& L, const Vec<Vec<LoopTempSpec>>& at,
                     const Vec<LiveThruSpec>& ltSplits) {
  const RegInfo& ri = T.ri;
  u32 nv = f.nvregs - VREG0;
  for (u32 x = 0; x < nv; x++)
    if (out[x] && !remat[x])
      sp.home[x] = slot[x];
  while (sp.isHome.n < f.slots.n)
    sp.isHome.push((u8)0);
  for (u32 x = 0; x < nv; x++)
    if (out[x] && !remat[x])
      sp.isHome[(u32)sp.home[x]] = 1;
  auto in = [&](u32 r) { return isVreg(r) && r - VREG0 < nv && out[r - VREG0]; };
  auto load = [&](u32 v, u32 r, const MInst& at) {
    u32 x = r - VREG0;
    if (!remat[x])
      return access(f, T, true, v, (u32)sp.home[x], at, f.vclass[x]);
    MInst m = rematDefs[(u32)rdefIdx[x]];
    m.r[0] = v;
    m.line = at.line;
    m.file = at.file;
    m.site = at.site;
    return m;
  };
  u32 nb = f.blocks.n;
  struct LoopTemp {
    u32 l, t;
    bool rw, loadInPre;
    const Vec<LoopExit>* exits;
  };
  Vec<Vec<LoopTemp>> loopTemp;  // by vreg: loop temporaries
  loopTemp.resize(nv);
  for (u32 x = 0; x < nv; x++)
    for (const LoopTempSpec& s : at[x]) {
      u32 t = f.newVreg(f.vclass[x]);
      if (x < f.vsub.n && f.vsub[x])
        f.restrict(t, f.vsub[x]);
      loopTemp[x].push(LoopTemp{s.l, t, s.rw, s.loadInPre, &s.exits});
    }
  // the temporary holding vreg r in block b, 0 if none
  auto held = [&](u32 r, u32 b, bool forDef) -> u32 {
    if (!in(r) || !loopTemp[r - VREG0].n)
      return 0;
    for (const LoopTemp& p : loopTemp[r - VREG0])
      if (L.has(p.l, b) && (!forDef || p.rw))
        return p.t;
    return 0;
  };
  auto isHomeStore = [&](const MInst& m) -> bool {
    if (m.nd || !(m.flags & MF_FRAME) || !isAccess(f, T, m))
      return false;
    for (u32 j = 0; j < m.nu; j++)
      if (in(m.r[j]) && !remat[m.r[j] - VREG0] && (i32)m.sym == sp.home[m.r[j] - VREG0])
        return true;
    return false;
  };
  Vec<std::pair<u32, u32>> tm, promoted;  // vreg, its temporary in this instruction; promoted temps (temp, home)
  Vec<MInst> post;
  Vec<u32> lastT, lastP, lastG, us, ds;
  lastT.resize(nv);
  lastP.resize(nv);
  lastG.resize(nv);
  u32 gen = 0;
  auto clearLast = [&]() {
    if (++gen == 0) {
      lastG.fill(0);
      gen = 1;
    }
  };
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    Vec<MInst> o;
    o.reserve(mb.insts.n);
    clearLast();
    u32 pos = 0;
    for (MInst m : mb.insts) {
      u32 cd, cs;
      if (m.flags & MF_DBG) {
        for (u32 p = 0; p < dbgPieces(m); p++)
          if (dbgKind(m, p) == DK_REG)
            if (u32 t = held(m.r[p], b, true))
              m.r[p] = t;
        o.push(m);
        continue;
      }
      for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
        if (u32 t = held(m.r[j], b, false))
          m.r[j] = t;
      for (u32 j = 0; j < m.nd; j++)
        if (u32 t = held(m.r[j], b, true))
          m.r[j] = t;
      if (m.nd == 1 && in(m.r[0]) && remat[m.r[0] - VREG0])
        continue;
      // a loop temporary spilled again: its load from or store to its home goes
      else if (m.nd == 1 && in(m.r[0]) && (m.flags & MF_FRAME) && (i32)m.sym == sp.home[m.r[0] - VREG0] && isAccess(f, T, m))
        continue;
      else if (isHomeStore(m))
        continue;
      else if (T.isCopy(m, cd, cs) && in(cd) && in(cs) && !remat[cs - VREG0] && sp.home[cd - VREG0] == sp.home[cs - VREG0])
        continue;
      else if (T.isCopy(m, cd, cs) && in(cd) != in(cs) && ri.classOf(f, cd) == ri.classOf(f, cs)) {
        if (in(cd)) {
          lastG[cd - VREG0] = 0;
          o.push(access(f, T, false, cs, (u32)sp.home[cd - VREG0], m, f.vregClass(cd)));
        } else if (sp.rounds == 1 && !remat[cs - VREG0] && !sp.temp[cs - VREG0] && lastG[cs - VREG0] == gen &&
                   pos - lastP[cs - VREG0] <= 16) {
          u32 t = lastT[cs - VREG0];
          sp.temp[t - VREG0] = 0;
          promoted.push(std::make_pair(t - VREG0, (u32)sp.home[cs - VREG0]));
          for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
            if (m.r[j] == cs)
              m.r[j] = t;
          o.push(m);
        } else {
          o.push(load(cd, cs, m));
        }
        pos++;
      } else {
        pos++;
        bool clob = false;
        us.clear();
        ds.clear();
        instOperands(T, f, m, us, ds, clob);
        tm.clear();
        post.clear();
        auto tempOf = [&](u32 r, bool& fresh, bool isDef) {
          for (auto& p : tm)
            if (p.first == r) {
              fresh = false;
              return p.second;
            }
          u32 x = r - VREG0;
          // reuse a recent temporary in the same block across a short gap
          // (no intervening call, not already a spill temporary, not a def)
          if (!isDef && !sp.temp[x] && lastG[x] == gen && pos - lastP[x] <= 8) {
            bool defSame = false;
            for (u32 j = 0; j < m.nd; j++)
              defSame |= m.r[j] == r;
            if (!defSame) {
              lastP[x] = pos;
              tm.push(std::make_pair(r, lastT[x]));
              fresh = false;
              return lastT[x];
            }
          }
          u32 t = f.newVreg(f.vclass[x]);
          if (x < f.vsub.n && f.vsub[x])
            f.restrict(t, f.vsub[x]);
          while (sp.temp.n <= t - VREG0)
            sp.temp.push((u8)0);
          sp.temp[t - VREG0] = 1;
          tm.push(std::make_pair(r, t));
          fresh = true;
          return t;
        };
        for (u32 j = 0; j < m.nd; j++)
          if (in(m.r[j]))
            lastG[m.r[j] - VREG0] = 0;
        foldUse(
            f, T, m, [&](u32 r) { return in(r) && !remat[r - VREG0] ? sp.home[r - VREG0] : -1; },
            [&](u32 r) -> i64 {
              return in(r) && remat[r - VREG0] && (rematDefs[(u32)rdefIdx[r - VREG0]].flags & MF_INARG) ? rematDefs[(u32)rdefIdx[r - VREG0]].imm : -1;
            });
        bool fresh;
        for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
          if (in(m.r[j])) {
            u32 r = m.r[j], t = tempOf(r, fresh, false);
            if (fresh) {
              o.push(load(t, r, m));
              if (!sp.temp[r - VREG0]) {
                lastT[r - VREG0] = t;
                lastP[r - VREG0] = pos;
                lastG[r - VREG0] = gen;
              }
            }
            m.r[j] = t;
          }
        for (u32 j = 0; j < m.nd; j++)
          if (in(m.r[j])) {
            u32 r = m.r[j], t = tempOf(r, fresh, true);
            post.push(access(f, T, false, t, (u32)sp.home[r - VREG0], m, f.vregClass(t)));
            if (!sp.temp[r - VREG0]) {
              lastT[r - VREG0] = t;
              lastP[r - VREG0] = pos;
              lastG[r - VREG0] = gen;
            }
            m.r[j] = t;
          }
        o.push(m);
        for (MInst& s : post)
          o.push(s);
        if (clob)
          clearLast();
      }
    }
    mb.insts = std::move(o);
  }
  while (sp.home.n < f.nvregs - VREG0)
    sp.home.push(-1);
  for (auto& p : promoted)
    sp.home[p.first] = (i32)p.second;
  while (sp.temp.n < f.nvregs - VREG0)
    sp.temp.push((u8)0);
  while (sp.within.n < f.nvregs - VREG0)
    sp.within.push(-1);
  // 1. Live-through stores in preheaders (before loopTemp loads so live ranges do not overlap)
  Vec<u32> ltSlot;
  ltSlot.reserve(ltSplits.n);
  for (const LiveThruSpec& ls : ltSplits) {
    u8 c = f.vclass[ls.y];
    f.slots.push(MSlot{T.spillSize(c), T.spillAlign(c), 0});
    u32 s = f.slots.n - 1;
    while (sp.isHome.n < f.slots.n)
      sp.isHome.push((u8)0);
    sp.isHome[s] = 1;
    ltSlot.push(s);
    u32 h = L.body[ls.l][0], P = (u32)L.pre[ls.l];
    Vec<MInst>& pi = f.blocks[P].insts;
    u32 jt = (u32)Loops::jumpAt(f, T, P, h);
    pi.insert(jt, access(f, T, false, VREG0 + ls.y, s, pi[jt], c));
  }
  // 2. LoopTemp loads in preheaders
  for (u32 x = 0; x < nv; x++)
    for (const LoopTemp& p : loopTemp[x]) {
      u32 h = L.body[p.l][0], P = (u32)L.pre[p.l];
      sp.home[p.t - VREG0] = sp.home[x];
      sp.within[p.t - VREG0] = (i32)h;
      if (p.loadInPre) {
        Vec<MInst>& pi = f.blocks[P].insts;
        u32 jt = (u32)Loops::jumpAt(f, T, P, h);
        pi.insert(jt, load(p.t, VREG0 + x, pi[jt]));
      }
    }
  // 3. Live-through exit reloads at block starts (prepended first so loopTemp exit stores precede them)
  for (u32 k = 0; k < ltSplits.n; k++) {
    const LiveThruSpec& ls = ltSplits[k];
    u8 c = f.vclass[ls.y];
    for (const LoopExit& ex : ls.exits)
      if (ex.atStart) {
        MBlock& eb = f.blocks[ex.b];
        eb.insts.insert(0, access(f, T, true, VREG0 + ls.y, ltSlot[k], firstRealRef(f, eb), c));
      }
  }
  // 4. LoopTemp exit stores (at block starts or before exit jumps)
  for (u32 x = 0; x < nv; x++)
    for (const LoopTemp& p : loopTemp[x])
      for (const LoopExit& ex : *p.exits) {
        MBlock& eb = f.blocks[ex.b];
        if (ex.atStart)
          eb.insts.insert(0, access(f, T, false, p.t, (u32)sp.home[x], firstRealRef(f, eb), f.vclass[x]));
        else {
          u32 jt = (u32)Loops::jumpAt(f, T, ex.b, ex.target);
          eb.insts.insert(jt, access(f, T, false, p.t, (u32)sp.home[x], eb.insts[jt], f.vclass[x]));
        }
      }
  // 5. Live-through exit reloads before exit jumps (inserted after loopTemp exit stores)
  for (u32 k = 0; k < ltSplits.n; k++) {
    const LiveThruSpec& ls = ltSplits[k];
    u8 c = f.vclass[ls.y];
    for (const LoopExit& ex : ls.exits)
      if (!ex.atStart) {
        MBlock& eb = f.blocks[ex.b];
        u32 jt = (u32)Loops::jumpAt(f, T, ex.b, ex.target);
        eb.insts.insert(jt, access(f, T, true, VREG0 + ls.y, ltSlot[k], eb.insts[jt], c));
      }
  }
}

struct CopyHint {
  u32 x, p;
  double w;
};
struct CallSite {
  u32 idx, pu, pd;
  double freq;
};
struct AllocScratch {
  Vec<u32> first, uses, defs, depth, ndefs, openEnd, opened;
  Vec<u64> lin, lout;
  Vec<double> bfreq, weight, useFreq, defFreq, raw, hintW, effWeight;
  Vec<Ranges> live;
  Vec<CopyHint> copies;
  Vec<i32> rdefIdx, assign, spill;
  Vec<MInst> rematDefs;
  Vec<u8> pinned, remat, callSplit;
  Vec<CallSite> callSites;
  Vec<u32> starts[RC_COUNT], ordS[RC_COUNT];
  Vec<u32> hintAt, hints, fill, order, restricted;
  struct Inact {
    u32 y, end, nextLo;
    u8 reg, cls;
  };
  static_assert(NPHYS <= 256, "Inact::reg width");
  Vec<u32> active, inactHit, liveCur, liveEnd;
  Vec<Inact> inactive;
};

static AllocScratch asc;
static Ranges fixedReg[NPHYS], fixedNoCallReg[NPHYS], callRanges;
static RegSet prevAllocSet;

static RIVR_NOINLINE void trimRegallocScratch() {
  static constexpr TrimSlot rSlots[] = {
      TRIM_SLOT(RegallocScratch, gen),
      TRIM_SLOT(RegallocScratch, kill),
      TRIM_SLOT(RegallocScratch, uses),
      TRIM_SLOT(RegallocScratch, us),
      TRIM_SLOT(RegallocScratch, ds),
      TRIM_SLOT(RegallocScratch, out),
      TRIM_SLOT(RegallocScratch, over),
      TRIM_SLOT(RegallocScratch, sp.home),
      TRIM_SLOT(RegallocScratch, sp.temp),
      TRIM_SLOT(RegallocScratch, sp.isHome),
      TRIM_SLOT(RegallocScratch, sp.within),
      TRIM_SLOT(RegallocScratch, sp.retry),
  };
  static constexpr TrimSlot aSlots[] = {
      TRIM_SLOT(AllocScratch, first),
      TRIM_SLOT(AllocScratch, uses),
      TRIM_SLOT(AllocScratch, defs),
      TRIM_SLOT(AllocScratch, depth),
      TRIM_SLOT(AllocScratch, ndefs),
      TRIM_SLOT(AllocScratch, openEnd),
      TRIM_SLOT(AllocScratch, opened),
      TRIM_SLOT(AllocScratch, lin),
      TRIM_SLOT(AllocScratch, lout),
      TRIM_SLOT(AllocScratch, bfreq),
      TRIM_SLOT(AllocScratch, weight),
      TRIM_SLOT(AllocScratch, useFreq),
      TRIM_SLOT(AllocScratch, defFreq),
      TRIM_SLOT(AllocScratch, raw),
      TRIM_SLOT(AllocScratch, hintW),
      TRIM_SLOT(AllocScratch, effWeight),
      TRIM_SLOT(AllocScratch, copies),
      TRIM_SLOT(AllocScratch, rdefIdx),
      TRIM_SLOT(AllocScratch, assign),
      TRIM_SLOT(AllocScratch, spill),
      TRIM_SLOT(AllocScratch, rematDefs),
      TRIM_SLOT(AllocScratch, pinned),
      TRIM_SLOT(AllocScratch, remat),
      TRIM_SLOT(AllocScratch, callSplit),
      TRIM_SLOT(AllocScratch, callSites),
      TRIM_SLOT(AllocScratch, hintAt),
      TRIM_SLOT(AllocScratch, hints),
      TRIM_SLOT(AllocScratch, fill),
      TRIM_SLOT(AllocScratch, order),
      TRIM_SLOT(AllocScratch, restricted),
      TRIM_SLOT(AllocScratch, active),
      TRIM_SLOT(AllocScratch, inactHit),
      TRIM_SLOT(AllocScratch, liveCur),
      TRIM_SLOT(AllocScratch, liveEnd),
      TRIM_SLOT(AllocScratch, inactive),
  };
  trimVecTable(&rsc, rSlots, countof(rSlots));
  trimVecTable(&asc, aSlots, countof(aSlots));
  if ((size_t)asc.live.cap * sizeof(Ranges) > 16384)
    asc.live.reset();
  else
    for (u32 i = 0; i < asc.live.n; i++)
      asc.live[i].trim();
  for (u32 c = 0; c < RC_COUNT; c++) {
    trimVecRaw(asc.starts[c].raw(), sizeof(u32));
    trimVecRaw(asc.ordS[c].raw(), sizeof(u32));
  }
  for (u32 w = 0; w < countof(prevAllocSet.w); w++)
    for (u64 m = prevAllocSet.w[w]; m; m &= m - 1) {
      u32 r = w * 64 + (u32)__builtin_ctzll(m);
      fixedReg[r].trim();
      fixedNoCallReg[r].trim();
    }
  callRanges.trim();
}

struct AddrCand {
  u32 x, b;
  MInst m;
};

struct Allocator {
  MFunc& f;
  Target& T;
  const RegInfo& ri;
  Split& sp;
  AllocScratch& sc;
  Ranges (&fixed)[NPHYS];
  Ranges (&fixedNoCall)[NPHYS];
  Ranges& calls;
  RegSet& prevAlloc;
  RegSet allocCallerSaved, callClobSet;
  u32 nb, nv, W, slots0;
  u8 withScratch[RC_COUNT] = {};
  Vec<AddrCand> addresses;
  static constexpr double bias = 25;

  Allocator(MFunc& fn, Target& t, Split& s, AllocScratch& scr, Ranges (&fx)[NPHYS], Ranges (&fxNC)[NPHYS],
            Ranges& cl, RegSet& pa)
      : f(fn), T(t), ri(t.ri), sp(s), sc(scr), fixed(fx), fixedNoCall(fxNC), calls(cl), prevAlloc(pa),
        nb(fn.blocks.n), nv(fn.nvregs - VREG0), W((nv + 63) / 64), slots0(fn.slots.n) {}

  bool shares(u32 a, u32 b) const {
    for (u32 r : ri.alias[a])
      if (r == b)
        return true;
    return false;
  }
  bool overlaps(u32 a, u32 b) const { return a == b || shares(a, b); }
  bool vecCall(u8 c, u32 r) const { return c == RC_VEC && calls.n && ri.vecClobbered.has(r); }
  const Vec<u32>& ord(u8 c) const {
    return withScratch[c] ? sc.ordS[c] : f.order[c].n ? f.order[c]
                                                      : ri.order[c];
  }
  RIVR_NOINLINE bool allowed(u32 x, u32 r) const {
    u8 k = x < f.vsub.n ? f.vsub[x] : 0;
    return !k || (k < countof(ri.sub) && ri.sub[k].has(r));
  }
  bool inSub(u32 r) const { return ri.sub[1].has(r); }
  bool spilled(u32 r) const { return isVreg(r) && sc.assign[r - VREG0] < 0; }
  u32 loc(u32 r) const { return isVreg(r) ? (u32)sc.assign[r - VREG0] : r; }
  static double pow8(u32 d) {
    double q = 1;
    for (u32 k = 0; k < d && k < 8; k++)
      q *= 8;
    return q;
  }
  RIVR_NOINLINE u32 blockOf(u32 p) const {
    u32 lo = 0, hi = nb;
    while (lo + 1 < hi) {
      u32 mid = (lo + hi) / 2;
      if (2 * sc.first[mid] <= p)
        lo = mid;
      else
        hi = mid;
    }
    return lo;
  }
  bool local(const Ranges& r) const { return blockOf(r.start()) == blockOf(r.end()); }
  [[gnu::noinline]] void spillTo(u32 x) {
    if (sc.remat[x])
      return;
    // scalable vectors have no fixed size spill slot yet
    if (f.vclass[x] == RC_VEC && !T.vecSpills())
      fatal("internal: vector register spill not supported yet in '%s'", S(f.name));
    f.slots.push(MSlot{T.spillSize(f.vclass[x]), T.spillAlign(f.vclass[x]), 0});
    sc.spill[x] = (i32)f.slots.n - 1;
  }
  [[gnu::noinline]] static void emitAt(Vec<MInst>& out, const MInst& x, const MInst& at) {
    out.push(x);
    MInst& n = out.back();
    n.line = at.line;
    n.file = at.file;
    n.site = at.site;
  }
  [[gnu::noinline]] void emitReload(Vec<MInst>& out, u32 reg, u32 r, const MInst& at) const {
    u32 x = r - VREG0;
    MInst& ld = out.add();
    ld = sc.remat[x] ? sc.rematDefs[(u32)sc.rdefIdx[x]] : T.spillLoad(reg, (u32)sc.spill[x], f.vclass[x]);
    if (sc.remat[x])
      ld.r[0] = reg;
    ld.line = at.line;
    ld.file = at.file;
    ld.site = at.site;
  }
  [[gnu::noinline]] void emitStore(Vec<MInst>& out, u32 reg, u32 slot, u8 cls, const MInst& at) const {
    emitAt(out, T.spillStore(reg, slot, cls), at);
  }
  [[gnu::noinline]] void emitLoad(Vec<MInst>& out, u32 reg, u32 slot, u8 cls, const MInst& at) const {
    emitAt(out, T.spillLoad(reg, slot, cls), at);
  }
  [[gnu::noinline]] bool mapDbg(MInst& d, const Vec<u32>* preSplits, const Vec<u32>& callSlot) const {
    bool changed = false;
    for (u32 p = 0; p < dbgPieces(d); p++) {
      if (dbgKind(d, p) != DK_REG || !isVreg(d.r[p]))
        continue;
      u32 x = d.r[p] - VREG0;
      if (preSplits) {
        bool inSplit = false;
        for (u32 sx : *preSplits)
          if (sx == x) {
            inSplit = true;
            break;
          }
        if (inSplit && !sc.remat[x]) {
          setDbgKind(d, p, DK_SPILL);
          d.r[p] = callSlot[x];
          changed = true;
          continue;
        }
      }
      if (sc.assign[x] >= 0)
        d.r[p] = (u32)sc.assign[x];
      else if (sc.spill[x] >= 0 || sp.home[x] >= 0) {
        setDbgKind(d, p, DK_SPILL);
        d.r[p] = (u32)(sc.spill[x] >= 0 ? sc.spill[x] : sp.home[x]);
      } else
        setDbgKind(d, p, DK_NONE);
    }
    return changed;
  }

  [[gnu::noinline]] void buildLiveRanges(const Vec<u64>* gen, const Vec<u64>* kill);
  [[gnu::noinline]] i32 pickSpillOrCallSplit(u32 x, u8 c, u32 pos, u32 end, bool avoid,
                                             const RegSet (&inOrd)[RC_COUNT], u32* fixedCur, u32* fixedNoCallCur,
                                             u32& callsCur, double* cost);
  [[gnu::noinline]] void linearScan();
  [[gnu::noinline]] void rewriteLoopSpills(Vec<u8>& split);
  [[gnu::noinline]] void computeSplitDbg(Vec<i32>& varMap, Vec<MInst>& dbgPool, Vec<Vec<i32>>& dbgIn, u32& nsv);
  [[gnu::noinline]] void rewriteOperands();
};

void Allocator::buildLiveRanges(const Vec<u64>* gen, const Vec<u64>* kill) {
  Vec<u32>& first = sc.first;
  first.resize(nb + 1);
  // positions count instructions, not debug markers: -g must not change
  // the intervals (nor the allocation)
  u32 ni = 0;
  for (u32 b = 0; b < nb; b++) {
    first[b] = ni;
    for (MInst& m : f.blocks[b].insts)
      ni += !(m.flags & MF_DBG);
  }
  first[nb] = ni;

  // without vregs W is 0, the sets empty (pointers, no element references)
  Vec<u64>& lin = sc.lin;
  Vec<u64>& lout = sc.lout;
  if (gen && kill)
    solveLiveness(f, W, *gen, *kill, lin, &lout);
  else
    vregLiveness(f, T, lin, &lout);
  Vec<u32>& uses = sc.uses;
  Vec<u32>& defs = sc.defs;
  bool clob;

  Vec<u32>& depth = sc.depth;
  loopDepth(f, depth);
  // block execution frequencies from static branch weights (Opt::layout),
  // falling back to 8^depth when edge weights are absent
  Vec<double>& bfreq = sc.bfreq;
  bfreq.resize(nb);
  bool hasWeight = false;
  for (u32 b = 0; b < nb; b++)
    hasWeight |= f.blocks[b].weight.n > 0;
  if (hasWeight) {
    bfreq.fill(0);
    for (u32 b = 0; b < nb; b++) {
      const MBlock& mb = f.blocks[b];
      if (mb.weight.n == mb.succs.n && mb.weight.n) {
        double s = 0;
        for (double w : mb.weight)
          s += w;
        bfreq[b] = s;
      }
    }
    for (u32 b = 0; b < nb; b++) {
      const MBlock& mb = f.blocks[b];
      if (mb.weight.n == mb.succs.n)
        for (u32 k = 0; k < mb.succs.n; k++)
          if (!f.blocks[mb.succs[k]].weight.n)
            bfreq[mb.succs[k]] += mb.weight[k];
    }
    for (u32 b = 0; b < nb; b++)
      if (bfreq[b] <= 0)
        bfreq[b] = pow8(depth[b]);
  } else {
    for (u32 b = 0; b < nb; b++)
      bfreq[b] = pow8(depth[b]);
  }

  // live ranges by a backward walk of each block; spill weights; copy hints
  Vec<Ranges>& live = sc.live;
  if (nv > live.n)
    live.resize(nv);
  for (u32 x = 0; x < nv; x++)
    live[x].clear();
  Vec<double>& weight = sc.weight;
  Vec<double>& useFreq = sc.useFreq;
  Vec<double>& defFreq = sc.defFreq;
  weight.assign(nv, 0);
  useFreq.assign(nv, 0);
  defFreq.assign(nv, 0);
  Vec<CopyHint>& copies = sc.copies;  // vreg, partner (vreg or physical), block frequency
  copies.clear();
  Vec<u32>& ndefs = sc.ndefs;
  Vec<i32>& rdefIdx = sc.rdefIdx;
  Vec<MInst>& rematDefs = sc.rematDefs;  // constant loads defining rematerializable vregs
  Vec<u8>& pinned = sc.pinned;
  ndefs.assign(nv, 0);
  rdefIdx.assign(nv, -1);
  rematDefs.clear();
  pinned.assign(nv, 0);
  Vec<CallSite>& callSites = sc.callSites;
  callSites.clear();
  RegSet allocSet = ri.allocatable;
  for (u32 c = 0; c < RC_COUNT; c++)
    for (u32 k = 0; k < countof(ri.scratch[c]); k++)
      if (ri.scratchFree[c] >> k & 1 && ri.scratch[c][0] != ri.scratch[c][1])
        allocSet.set(ri.scratch[c][k]);
  for (u32 w = 0; w < countof(allocSet.w); w++)
    for (u64 m = allocSet.w[w] | prevAlloc.w[w]; m; m &= m - 1) {
      u32 r = w * 64 + (u32)__builtin_ctzll(m);
      fixed[r].clear();
      fixedNoCall[r].clear();
    }
  prevAlloc = allocSet;
  calls.clear();
  allocCallerSaved = {};
  callClobSet = {};
  for (u32 w = 0; w < countof(allocSet.w); w++)
    allocCallerSaved.w[w] = allocSet.w[w] & ri.callerSaved.w[w];
  for (u32 r = 0; r < NPHYS; r++) {
    if (allocCallerSaved.has(r))
      callClobSet.set(r);
    else
      for (u32 a : ri.alias[r])
        if (allocCallerSaved.has(a)) {
          callClobSet.set(r);
          break;
        }
  }
  bool hasInArgStore = false;
  for (const MBlock& mb : f.blocks)
    for (const MInst& m : mb.insts)
      if (!(m.flags & MF_DBG) && (m.flags & MF_INARG) && !m.nd)
        hasInArgStore = true;
  Vec<u32>& openEnd = sc.openEnd;
  Vec<u32>& opened = sc.opened;
  openEnd.assign(nv, NONE);
  u32 fixEnd[NPHYS];
  for (u32 b = 0; b < nb; b++) {
    u32 bs = 2 * first[b], be = first[b + 1] > first[b] ? 2 * first[b + 1] - 1 : bs;
    double freq = bfreq[b];
    opened.clear();
    for (u32 w = 0; w < W; w++)
      for (u64 m = lout[b * W + w]; m; m &= m - 1) {
        u32 x = w * 64 + (u32)__builtin_ctzll(m);
        openEnd[x] = be;
        opened.push(x);
      }
    RegSet fixOpen;
    MBlock& mb = f.blocks[b];
    u32 real = first[b + 1] - first[b];
    u32 csStart = callSites.n;
    for (u32 k = mb.insts.n; k-- > 0;) {
      MInst& m = mb.insts[k];
      if (m.flags & MF_DBG)
        continue;
      u32 idx = first[b] + --real, pu = 2 * idx, pd = pu + 1;
      uses.clear();
      defs.clear();
      instOperands(T, f, m, uses, defs, clob);
      bool splitCall = clob && !m.pred && !m.nd;
      if (splitCall)
        callSites.push(CallSite{idx, pu, pd, bfreq[b]});
      u32 pv = T.earlyDef(m) ? pu : pd;
      u32 cd, cs;
      if (T.isCopy(m, cd, cs) && cd != cs) {
        if (isVreg(cd))
          copies.push(CopyHint{cd - VREG0, cs, bfreq[b]});
        if (isVreg(cs))
          copies.push(CopyHint{cs - VREG0, cd, bfreq[b]});
      }
      for (u32 d : defs) {
        if (isVreg(d)) {
          u32 x = d - VREG0;
          weight[x] += freq;
          defFreq[x] += bfreq[b];
          pinned[x] |= T.branchDef(m);
          if (!ndefs[x]++ && !(m.flags & MF_HERE) && T.remat(m) && m.r[0] == d &&
              (!(m.flags & MF_INARG) || !hasInArgStore)) {
            rdefIdx[x] = (i32)rematDefs.n;
            rematDefs.push(m);
          }
          if (m.index && m.nd == 1 && m.nu == 2 && m.r[0] == d && !m.flags && !m.pred && !clob && defs.n == 1 && uses.n == m.nu &&
              f.level >= 2 && !f.size && ndefs[x] == 1 && f.vclass[x] == RC_INT && isVreg(m.r[1]) && isVreg(m.r[2]) && T.invariant(m))
            addresses.push(AddrCand{x, b, m});
          if (openEnd[x] != NONE) {
            live[x].push(Range{pv, openEnd[x]});
            openEnd[x] = NONE;
          } else
            live[x].push(Range{pv, pd});
        } else if (allocSet.has(d)) {
          bool open = fixOpen.has(d);
          u32 fe = open ? fixEnd[d] : pd;
          fixed[d].push(Range{pd, fe});
          if (!splitCall || open)
            fixedNoCall[d].push(Range{pd, fe});
          if (open)
            fixOpen.clr(d);
        }
      }
      if (clob) {
        calls.push(Range{pd, pd});
        if (!splitCall)
          for (u32 w = 0; w < countof(allocCallerSaved.w); w++)
            for (u64 m = allocCallerSaved.w[w]; m; m &= m - 1)
              fixedNoCall[w * 64 + (u32)__builtin_ctzll(m)].push(Range{pd, pd});
      }
      for (u32 u : uses) {
        if (isVreg(u)) {
          u32 x = u - VREG0;
          weight[x] += freq;
          useFreq[x] += bfreq[b];
          if (openEnd[x] == NONE) {
            openEnd[x] = pu;
            opened.push(x);
          }
        } else if (allocSet.has(u) && !fixOpen.has(u)) {
          fixEnd[u] = pu;
          fixOpen.set(u);
        }
      }
    }
    for (u32 i = csStart, j = callSites.n; i + 1 < j; i++, j--) {
      CallSite tmp = callSites[i];
      callSites[i] = callSites[j - 1];
      callSites[j - 1] = tmp;
    }
    for (u32 x : opened)
      if (openEnd[x] != NONE) {
        live[x].push(Range{bs, openEnd[x]});
        openEnd[x] = NONE;
      }
    // physical registers are never live across blocks
    for (u32 w = 0; w < countof(fixOpen.w); w++)
      for (u64 m = fixOpen.w[w]; m; m &= m - 1) {
        u32 r = w * 64 + (u32)__builtin_ctzll(m);
        fixed[r].push(Range{bs, fixEnd[r]});
        fixedNoCall[r].push(Range{bs, fixEnd[r]});
      }
  }
  for (u32 x = 0; x < nv; x++)
    live[x].finish();
  Vec<u8>& remat = sc.remat;
  remat.resize(nv);
  for (u32 x = 0; x < nv; x++) {
    remat[x] = rdefIdx[x] >= 0 && ndefs[x] == 1;
    if (remat[x])
      weight[x] *= (rematDefs[(u32)rdefIdx[x]].flags & MF_INARG) ? 0.85 : 0.25;
  }
  // weights per instruction covered, plus 25 so short intervals count by
  // their uses (LLVM's normalizeSpillWeight; Chaitin's cost / degree)
  Vec<double>& raw = sc.raw;
  raw.resize(nv);
  for (u32 x = 0; x < nv; x++)
    raw[x] = weight[x];
  u32 maxEnd[RC_COUNT] = {};
  bool hasCls[RC_COUNT] = {};
  for (u32 x = 0; x < nv; x++)
    if (live[x].n) {
      u32 c = f.vclass[x];
      hasCls[c] = true;
      u32 e = live[x].end();
      if (e > maxEnd[c])
        maxEnd[c] = e;
    }
  Vec<u32>* starts = sc.starts;
  for (u32 c = 0; c < RC_COUNT; c++) {
    if (!hasCls[c])
      continue;
    starts[c].resize(maxEnd[c] + 1);
    memset(starts[c].p, 0, (size_t)(maxEnd[c] + 1) * sizeof(u32));
  }
  for (u32 x = 0; x < nv; x++)
    if (live[x].n)
      starts[f.vclass[x]].p[live[x].start()]++;
  for (u32 c = 0; c < RC_COUNT; c++) {
    if (!hasCls[c])
      continue;
    u32* p = starts[c].p;
    u32 n = maxEnd[c] + 1;
    for (u32 i = 1; i < n; i++)
      p[i] += p[i - 1];
  }
  for (u32 x = 0; x < nv; x++) {
    const Ranges& ix = live[x];
    if (!ix.n)
      continue;
    if (sp.temp[x] || pinned[x]) {
      weight[x] = HUGE_VAL;
      continue;
    }
    u32 size = 0;
    const Range* rp = ix.data();
    for (u32 k = 0; k < ix.n; k++)
      size += rp[k].e - rp[k].s + 1;
    weight[x] /= size / 2.0 + bias;
    // no interval of the class starts inside: spilling it frees a register
    // for nobody (Chaitin 1982: infinite cost), evict others instead
    const u32* p = starts[f.vclass[x]].p;
    if (p[ix.end()] == p[ix.start()])
      weight[x] = HUGE_VAL;
  }
  for (auto [x, w] : sp.retry)
    if (weight[x] < w)
      weight[x] = w;
  for (u32 w = 0; w < countof(allocSet.w); w++)
    for (u64 m = allocSet.w[w]; m; m &= m - 1) {
      u32 r = w * 64 + (u32)__builtin_ctzll(m);
      fixed[r].finish();
      fixedNoCall[r].finish();
    }
  calls.finish();

  // copy partners by vreg (CSR) with their block frequencies
  Vec<u32>& hintAt = sc.hintAt;
  Vec<u32>& hints = sc.hints;
  Vec<double>& hintW = sc.hintW;
  hintAt.assign(nv + 1, 0);
  for (auto& c : copies)
    hintAt[c.x + 1]++;
  for (u32 x = 0; x < nv; x++)
    hintAt[x + 1] += hintAt[x];
  hints.resize(copies.n);
  hintW.resize(copies.n);
  Vec<u32>& fill = sc.fill;
  fill.resize(nv);
  for (u32 x = 0; x < nv; x++)
    fill[x] = hintAt[x];
  for (auto& c : copies) {
    u32 at = fill[c.x]++;
    hints[at] = c.p;
    hintW[at] = c.w;
  }
}

i32 Allocator::pickSpillOrCallSplit(u32 x, u8 c, u32 pos, u32 end, bool avoid, const RegSet (&inOrd)[RC_COUNT],
                                    u32* fixedCur, u32* fixedNoCallCur, u32& callsCur, double* cost) {
  Vec<Ranges>& live = sc.live;
  Vec<u32>& active = sc.active;
  Vec<AllocScratch::Inact>& inactive = sc.inactive;
  Vec<u32>& inactHit = sc.inactHit;
  Vec<u32>& liveCur = sc.liveCur;
  Vec<i32>& assign = sc.assign;
  Vec<u8>& callSplit = sc.callSplit;
  Vec<double>& weight = sc.weight;
  Vec<double>& effWeight = sc.effWeight;
  Vec<u32>& hintAt = sc.hintAt;
  Vec<u32>& hints = sc.hints;
  Vec<CallSite>& callSites = sc.callSites;
  const Ranges& ix = live[x];

  inactHit.clear();
  for (const AllocScratch::Inact& it : inactive) {
    if (it.nextLo > end)
      continue;
    if (it.cls != c && !ri.alias[it.reg].n && !inOrd[c].has(it.reg))
      continue;
    if (ix.intersectFrom(live[it.y], liveCur[it.y]) != NONE)
      inactHit.push(it.y);
  }
  // Charge each register for all overlapping intervals it would evict.
  for (u32 r : ord(c))
    cost[r] = allowed(x, r) ? 0 : -1;
  auto charge = [&](u32 y) {
    u32 r = (u32)assign[y];
    if (f.vclass[y] == c) {
      if (cost[r] >= 0)
        cost[r] += effWeight[y];
    } else {
      if (inOrd[c].has(r))
        cost[r] = -1;
      for (u32 a : ri.alias[r])
        cost[a] = -1;
    }
  };
  for (u32 y : active)
    charge(y);
  for (u32 y : inactHit)
    charge(y);

  auto conflict = [&](u32 r, Ranges* ranges, u32* cur) {
    if (ranges[r].n && ix.intersectFrom(ranges[r], cur[r]) != NONE)
      return true;
    for (u32 a : ri.alias[r])
      if (ranges[a].n && ix.intersectFrom(ranges[a], cur[a]) != NONE)
        return true;
    return false;
  };
  bool callHit = calls.n && ix.intersectFrom(calls, callsCur) != NONE;
  i32 pick = -1;
  double budget = weight[x];
  for (u32 r : ord(c))
    if (cost[r] >= 0 && cost[r] < budget && !conflict(r, fixed, fixedCur) &&
        !(callHit && (callClobSet.has(r) || vecCall(c, r)))) {
      pick = (i32)r;
      budget = cost[r];
    }

  // A split around calls competes with both spilling x and evicting
  // the cheapest occupants of a register preserved across the calls.
  if (budget > 0 && (pick < 0 || weight[x] != HUGE_VAL)) {
    if (f.level > 0 && !sp.temp[x] && callSites.n && callHit &&
        (sc.remat[x] || c != RC_VEC || T.vecSpills())) {
      u32 lo = 0, hi = callSites.n;
      while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (callSites[mid].pd < pos)
          lo = mid + 1;
        else
          hi = mid;
      }
      double callFreq = 0;
      u32 nCrossed = 0;
      for (u32 k = lo; k < callSites.n && callSites[k].pd <= end; k++)
        if (ix.covers(callSites[k].pu) && ix.covers(callSites[k].pd)) {
          callFreq += callSites[k].freq;
          nCrossed++;
        }
      double spillCost = sc.remat[x] ? sc.useFreq[x] : sc.useFreq[x] + sc.defFreq[x];
      double callCost = sc.remat[x] ? sc.defFreq[x] + callFreq : 2.0 * callFreq;
      if (nCrossed && callCost < spillCost) {
        double saveCost = weight[x] == HUGE_VAL ? 0 : weight[x] * (callCost / spillCost);
        i32 csPick = -1, csBest = -1;
        double limit = budget - saveCost;
        RegSet freeNoCall;
        for (u32 r : ord(c)) {
          if (cost[r] < 0 || cost[r] >= limit || conflict(r, fixedNoCall, fixedNoCallCur))
            continue;
          if (cost[r] == 0)
            freeNoCall.set(r);
          if (csBest < 0 || cost[r] < cost[csBest])
            csBest = (i32)r;
        }
        // prefer copy partners so loop phis and return values coalesce
        auto tryHintNC = [&](u32 p) {
          i32 r = isVreg(p) ? assign[p - VREG0] : inOrd[c].has(p) ? (i32)p
                                                                  : -1;
          if (r >= 0 && inOrd[c].has((u32)r) && freeNoCall.has(r))
            csPick = r;
        };
        for (u32 h = hintAt[x]; h < hintAt[x + 1] && csPick < 0; h++)
          tryHintNC(hints[h]);
        for (u32 h = hintAt[x]; h < hintAt[x + 1] && csPick < 0; h++) {
          u32 p = hints[h];
          if (isVreg(p) && assign[p - VREG0] < 0) {
            u32 q = p - VREG0;
            for (u32 g = hintAt[q]; g < hintAt[q + 1] && csPick < 0; g++) {
              u32 p2 = hints[g];
              i32 r = isVreg(p2) ? assign[p2 - VREG0] : inOrd[c].has(p2) ? (i32)p2
                                                                         : -1;
              if (r >= 0 && inOrd[c].has((u32)r) && freeNoCall.has(r) && allowed(q, (u32)r) &&
                  (!fixedNoCall[r].n || live[q].intersect(fixedNoCall[r]) == NONE))
                csPick = r;
            }
          }
        }
        for (u32 pass = avoid ? 0 : 1; pass < 2 && csPick < 0; pass++)
          for (u32 r : ord(c))
            if (freeNoCall.has(r) && (pass || !inSub(r))) {
              csPick = (i32)r;
              break;
            }
        if (csPick < 0)
          csPick = csBest;
        if (csPick >= 0) {
          pick = csPick;
          callSplit[x] = 1;
          effWeight[x] = weight[x] - saveCost;
        }
      }
    }
  }
  if (pick < 0) {
    spillTo(x);
    return -1;
  }
  for (u32 k = 0; k < active.n;) {
    u32 y = active[k];
    if (assign[y] == pick) {
      assign[y] = -1;
      callSplit[y] = 0;
      spillTo(y);
      active[k] = active.back();
      active.pop();
    } else
      k++;
  }
  for (u32 k = 0; k < inactive.n;) {
    const AllocScratch::Inact& it = inactive[k];
    if (it.reg == (u32)pick && it.nextLo <= end && ix.intersectFrom(live[it.y], liveCur[it.y]) != NONE) {
      u32 y = it.y;
      assign[y] = -1;
      callSplit[y] = 0;
      spillTo(y);
      inactive[k] = inactive.back();
      inactive.pop();
    } else
      k++;
  }
  return pick;
}

void Allocator::linearScan() {
  Vec<Ranges>& live = sc.live;
  Vec<u32>& order = sc.order;
  order.clear();
  order.reserve(nv);
  Ranges* liveP = live.p;
  bool sorted = true;
  u32 prevStart = 0;
  for (u32 x = 0; x < nv; x++)
    if (liveP[x].n) {
      u32 s = liveP[x].start();
      if (order.n && s < prevStart)
        sorted = false;
      prevStart = s;
      order.push(x);
    }
  // in-place introsort (Musser 1997), tie-broken by vreg id to match stable sort
  if (!sorted && order.n > 1) {
    u32* p = order.p;
    auto key = [&](u32 a) -> u64 { return ((u64)liveP[a].start() << 32) | a; };
    auto siftDown = [&](u32 base, u32 n, u32 root) {
      u32 v = p[base + root];
      u64 kv = key(v);
      for (;;) {
        u32 c = 2 * root + 1;
        if (c >= n)
          break;
        u64 kc = key(p[base + c]);
        if (c + 1 < n) {
          u64 kr = key(p[base + c + 1]);
          if (kr > kc) {
            c++;
            kc = kr;
          }
        }
        if (kv >= kc)
          break;
        p[base + root] = p[base + c];
        root = c;
      }
      p[base + root] = v;
    };
    struct Seg {
      u32 lo, hi, depth;
    };
    Seg stk[64];
    u32 top = 0;
    stk[top++] = {0, order.n, 2 * (32 - (u32)__builtin_clz(order.n))};
    while (top) {
      Seg seg = stk[--top];
      u32 lo = seg.lo, hi = seg.hi, depth = seg.depth;
      while (hi - lo > 16) {
        if (!depth) {
          u32 n = hi - lo;
          for (u32 r = n / 2; r-- > 0;)
            siftDown(lo, n, r);
          for (u32 e = n; e-- > 1;) {
            std::swap(p[lo], p[lo + e]);
            siftDown(lo, e, 0);
          }
          lo = hi;
          break;
        }
        depth--;
        u32 mid = lo + (hi - lo) / 2;
        u64 ka = key(p[lo]), kb = key(p[mid]), kc = key(p[hi - 1]);
        u32 pivIdx = ka < kb ? (kb < kc ? mid : (ka < kc ? hi - 1 : lo))
                             : (ka < kc ? lo : (kb < kc ? hi - 1 : mid));
        u64 piv = key(p[pivIdx]);
        u32 i = lo, j = hi - 1;
        for (;;) {
          while (key(p[i]) < piv)
            i++;
          while (key(p[j]) > piv)
            j--;
          if (i >= j)
            break;
          std::swap(p[i], p[j]);
          i++;
          j--;
        }
        u32 leftN = j + 1 - lo, rightN = hi - (j + 1);
        if (leftN < rightN) {
          if (leftN > 1)
            stk[top++] = {lo, j + 1, depth};
          lo = j + 1;
        } else {
          if (rightN > 1)
            stk[top++] = {j + 1, hi, depth};
          hi = j + 1;
        }
      }
      for (u32 i = lo + 1; i < hi; i++) {
        u32 v = p[i];
        u64 kv = key(v);
        u32 j = i;
        while (j > lo && key(p[j - 1]) > kv) {
          p[j] = p[j - 1];
          j--;
        }
        p[j] = v;
      }
    }
  }
  Vec<i32>& assign = sc.assign;
  Vec<i32>& spill = sc.spill;
  Vec<u8>& callSplit = sc.callSplit;
  Vec<double>& effWeight = sc.effWeight;
  assign.resize(nv);
  spill.resize(nv);
  callSplit.resize(nv);
  effWeight.resize(nv);
  // RegInfo::scratchFree: a class's scratch registers are allocated too,
  // unless a value of the class spills, then it runs again without them;
  // caller saved ones before the first callee saved register, the others last
  Vec<u32>* ordS = sc.ordS;
  for (u32 c = 0; c < RC_COUNT; c++) {
    ordS[c].clear();
    const Vec<u32>& o = f.order[c].n ? f.order[c] : ri.order[c];
    if (!o.n || !ri.scratchFree[c] || ri.scratch[c][0] == ri.scratch[c][1] || sp.noTemps[c])
      continue;
    u32 at = 0;
    while (at < o.n && !ri.calleeSaved.has(o[at]))
      at++;
    for (u32 j = 0; j <= o.n; j++) {
      for (u32 k = 0; k < countof(ri.scratch[c]) && j == at; k++)
        if (ri.scratchFree[c] >> k & 1 && !ri.calleeSaved.has(ri.scratch[c][k]))
          ordS[c].push(ri.scratch[c][k]);
      if (j < o.n)
        ordS[c].push(o[j]);
    }
    for (u32 k = 0; k < countof(ri.scratch[c]); k++)
      if (ri.scratchFree[c] >> k & 1 && ri.calleeSaved.has(ri.scratch[c][k]))
        ordS[c].push(ri.scratch[c][k]);
    withScratch[c] = 1;
  }
  Vec<u32>& restricted = sc.restricted;
  restricted.clear();
  if (f.vsub.n)
    for (u32 x : order)
      if (x < f.vsub.n && f.vsub[x])
        restricted.push(x);
  Vec<u32>& active = sc.active;
  Vec<AllocScratch::Inact>& inactive = sc.inactive;
  Vec<u32>& liveCur = sc.liveCur;
  Vec<u32>& liveEnd = sc.liveEnd;
  Vec<u32>& hintAt = sc.hintAt;
  Vec<u32>& hints = sc.hints;
  Vec<double>& hintW = sc.hintW;
  liveCur.resize(nv);
  liveEnd.resize(nv);
  for (u32 x = 0; x < nv; x++)
    if (live[x].n)
      liveEnd[x] = live[x].end();
  u32 freeUntil[NPHYS], lastUse[NPHYS], fixedCur[NPHYS], fixedNoCallCur[NPHYS], callsCur;
  double cost[NPHYS];
  for (bool again = true; again;) {
    RegSet inOrd[RC_COUNT], used;
    bool windowUsed = false;
    for (u32 c = 0; c < RC_COUNT; c++)
      for (u32 r : ord((u8)c))
        inOrd[c].set(r);
    assign.fill(-1);
    spill.fill(-1);
    callSplit.fill(0);
    liveCur.fill(0);
    for (u32 x = 0; x < nv; x++)
      effWeight[x] = sc.weight[x];
    f.slots.resize(slots0);
    active.clear();
    inactive.clear();
    for (u32 r = 0; r < NPHYS; r++) {
      lastUse[r] = 0;
      fixedCur[r] = 0;
      fixedNoCallCur[r] = 0;
    }
    callsCur = 0;
    u32 restLo = 0;
    // the last use of y's register before pos
    auto leave = [&](u32 y, u32 pos) {
      u32 e = live[y].endBeforeFrom(pos, liveCur[y]);
      if (assign[y] >= 0 && e > lastUse[assign[y]])
        lastUse[assign[y]] = e;
    };
    for (u32 x : order) {
      const Ranges& ix = live[x];
      u32 pos = ix.start(), end = liveEnd[x];
      for (u32 k = 0; k < active.n;) {
        u32 y = active[k];
        if (liveEnd[y] < pos) {
          if (assign[y] >= 0 && liveEnd[y] > lastUse[assign[y]])
            lastUse[assign[y]] = liveEnd[y];
          active[k] = active.back();
          active.pop();
        } else if (!live[y].coversFrom(pos, liveCur[y])) {
          leave(y, pos);
          inactive.push(AllocScratch::Inact{y, liveEnd[y], live[y][liveCur[y]].s, (u8)assign[y], f.vclass[y]});
          active[k] = active.back();
          active.pop();
        } else
          k++;
      }
      for (u32 k = 0; k < inactive.n;) {
        AllocScratch::Inact& it = inactive[k];
        if (it.end < pos) {
          if (it.end > lastUse[it.reg])
            lastUse[it.reg] = it.end;
          inactive[k] = inactive.back();
          inactive.pop();
        } else if (it.nextLo <= pos) {
          u32 y = it.y;
          if (live[y].coversFrom(pos, liveCur[y])) {
            active.push(y);
            inactive[k] = inactive.back();
            inactive.pop();
          } else {
            it.nextLo = live[y][liveCur[y]].s;
            k++;
          }
        } else
          k++;
      }
      u8 c = f.vclass[x];
      for (u32 r : ord(c))
        freeUntil[r] = NONE;
      // registers of other classes block those sharing their storage: the
      // same register in both orders (x86 xmm, AArch64 v) or an alias
      auto blocks = [&](u32 y, u32 at) {
        if (f.vclass[y] == c || inOrd[c].has(assign[y])) {
          if (at < freeUntil[assign[y]])
            freeUntil[assign[y]] = at;
          if (f.vclass[y] == c)
            return;
        }
        for (u32 a : ri.alias[assign[y]])
          if (at < freeUntil[a])
            freeUntil[a] = at;
      };
      for (u32 y : active)
        blocks(y, 0);
      u32 callHit = calls.n ? ix.intersectFrom(calls, callsCur) : NONE;
      for (u32 r : ord(c)) {
        if (!freeUntil[r])
          continue;
        u32 fx = (callHit != NONE && (callClobSet.has(r) || vecCall(c, r))) ? callHit : NONE;
        if (fx > pos) {
          if (fixedCur[r] < fixed[r].n) {
            Range fr = fixed[r][fixedCur[r]];
            if (fr.e < pos || (fr.s <= end && fr.s < fx)) {
              u32 p = ix.intersectFrom(fixed[r], fixedCur[r]);
              if (p < fx)
                fx = p;
            }
          }
          for (u32 a : ri.alias[r])
            if (fixedCur[a] < fixed[a].n) {
              Range fr = fixed[a][fixedCur[a]];
              if (fr.e < pos || (fr.s <= end && fr.s < fx)) {
                u32 p = ix.intersectFrom(fixed[a], fixedCur[a]);
                if (p < fx)
                  fx = p;
              }
            }
        }
        freeUntil[r] = fx;
      }
      for (const AllocScratch::Inact& it : inactive) {
        if (it.nextLo > end)
          continue;
        if (it.cls != c && !ri.alias[it.reg].n && !inOrd[c].has(it.reg))
          continue;
        if (!ri.alias[it.reg].n && freeUntil[it.reg] <= end)
          continue;
        u32 p = ix.intersectFrom(live[it.y], liveCur[it.y]);
        if (p != NONE)
          blocks(it.y, p);
      }
      // a register free for the whole interval, the highest-frequency copy
      // partner's first; a physical partner only from the order of this pass
      i32 pick = -1;
      if (hintAt[x] < hintAt[x + 1]) {
        double best = 0;
        for (u32 h = hintAt[x]; h < hintAt[x + 1]; h++) {
          u32 p = hints[h];
          i32 r = isVreg(p) ? assign[p - VREG0] : inOrd[c].has(p) ? (i32)p
                                                                  : -1;
          if (r < 0 || !inOrd[c].has((u32)r) || freeUntil[r] <= end || !allowed(x, (u32)r))
            continue;
          double w = 0;
          for (u32 g = hintAt[x]; g < hintAt[x + 1]; g++) {
            u32 q = hints[g];
            i32 rq = isVreg(q) ? assign[q - VREG0] : inOrd[c].has(q) ? (i32)q
                                                                     : -1;
            if (rq == r)
              w += hintW[g];
          }
          if (w > best) {
            best = w;
            pick = r;
          }
        }
      }
      // one hop through an unallocated copy partner (e.g. phi copy chain)
      for (u32 h = hintAt[x]; h < hintAt[x + 1] && pick < 0; h++) {
        u32 p = hints[h];
        if (isVreg(p) && assign[p - VREG0] < 0) {
          u32 q = p - VREG0;
          for (u32 g = hintAt[q]; g < hintAt[q + 1] && pick < 0; g++) {
            u32 p2 = hints[g];
            i32 r = isVreg(p2) ? assign[p2 - VREG0] : inOrd[c].has(p2) ? (i32)p2
                                                                       : -1;
            if (r >= 0 && inOrd[c].has((u32)r) && freeUntil[r] > end && allowed(x, (u32)r) &&
                allowed(q, (u32)r) && (!fixed[r].n || live[q].intersect(fixed[r]) == NONE) &&
                (!calls.n || !allocCallerSaved.has((u32)r) || live[q].intersect(calls) == NONE))
              pick = r;
          }
        }
      }
      bool avoid = false;
      if (pick < 0) {
        // an unrestricted vreg overlapping restricted ones leaves them their
        // subset where another register is free; also leave registers held by
        // inactive copy-hinted intervals so their partners can coalesce into them
        if (!(x < f.vsub.n && f.vsub[x])) {
          while (restLo < restricted.n && liveEnd[restricted[restLo]] < pos)
            restLo++;
          for (u32 k = restLo; k < restricted.n && !avoid; k++) {
            u32 y = restricted[k];
            if (live[y].start() > end)
              break;
            if (liveEnd[y] < pos)
              continue;
            avoid = ix.intersectFrom(live[y], liveCur[y]) != NONE;
          }
        }
        RegSet inact;
        bool hasInact = false;
        for (const AllocScratch::Inact& it : inactive)
          if (it.cls == c && hintAt[it.y] < hintAt[it.y + 1]) {
            inact.set(it.reg);
            hasInact = true;
          }
        // classes of Target::spreadRegs: the least recently used of those that
        // need no save (no callee saved or scratch register not in use yet), so
        // scheduling and in-order units meet fewer anti and output dependences; copy
        // related vregs keep the first fit, which their partners may share,
        // unless float or vector ones all in one block and x first (two-address
        // copies); not the x87 stack, whose stackifier reorders by fxch instead
        bool spread = (T.spreadRegs >> c & 1) && c != RC_X87 && (hintAt[x] == hintAt[x + 1] || (c != RC_INT && local(ix)));
        for (u32 h = hintAt[x]; h < hintAt[x + 1] && spread; h++)
          spread = isVreg(hints[h]) && assign[hints[h] - VREG0] < 0 && local(live[hints[h] - VREG0]) &&
                   blockOf(live[hints[h] - VREG0].start()) == blockOf(pos);
        bool inLoop = spread && sc.depth[blockOf(pos)] > 0;
        for (u32 pass = avoid || hasInact ? 0 : 1; pass < 2 && pick < 0; pass++) {
          i32 lru = -1, lruSave = -1;
          u32 at = 0, atSave = 0;
          bool lruPref = false;
          for (u32 r : ord(c)) {
            if (freeUntil[r] > end && allowed(x, r) && (pass || ((!avoid || !inSub(r)) && !inact.has(r)))) {
              if (!spread) {
                pick = (i32)r;
                break;
              }
              if (pick < 0)
                pick = (i32)r;
              u32 fe = fixedCur[r] ? fixed[r][fixedCur[r] - 1].e : 0;
              if (callsCur && allocCallerSaved.has(r) && calls[callsCur - 1].e > fe)
                fe = calls[callsCur - 1].e;
              u32 u = fe > lastUse[r] ? fe : lastUse[r];
              // last read by the defining instruction itself: no anti dependence
              // (after the registers never used)
              if (u + 1 == pos)
                u = 1;
              bool isScr = false;
              for (u32 k = 0; k < countof(ri.scratch[c]); k++)
                isScr |= r == ri.scratch[c][k];
              bool save = ri.calleeSaved.has(r) || (f.window.has(r) && !windowUsed) || isScr;
              // RegInfo::spread first, then the least recently used
              bool p = ri.spread.has(r);
              if ((used.has(r) || !save) && (lru < 0 || p > lruPref || (p == lruPref && u < at))) {
                lru = (i32)r;
                at = u;
                lruPref = p;
              } else if (inLoop && !isScr && ri.calleeSaved.has(r) && !f.window.has(r) && (lruSave < 0 || u < atSave)) {
                lruSave = (i32)r;
                atSave = u;
              }
            }
          }
          // in a loop, break immediate anti dependences (last use within 3 insts)
          // before reusing the same register: try inactive registers in pass 1,
          // or open an unused callee-saved register once for the whole loop
          if (inLoop && lru >= 0 && at > 1 && at + 6 >= pos) {
            if (!pass && !avoid) {
              pick = -1;
              continue;
            }
            if (lruSave >= 0 && atSave < at)
              lru = lruSave;
          }
          if (lru >= 0)
            pick = lru;
        }
      }
      if (pick < 0) {
        pick = pickSpillOrCallSplit(x, c, pos, end, avoid, inOrd, fixedCur, fixedNoCallCur, callsCur, cost);
        if (pick < 0)
          continue;
      }
      assign[x] = pick;
      used.set((u32)pick);
      windowUsed |= f.window.has((u32)pick);
      active.push(x);
    }
    // a temporary without a register: the class reserves its scratch registers
    again = false;
    for (u32 x : order)
      if (assign[x] < 0 && sp.temp[x] && withScratch[f.vclass[x]]) {
        withScratch[f.vclass[x]] = 0;
        sp.noTemps[f.vclass[x]] = 1;
        again = true;
      }
    // spill code of a class takes its scratch registers (a class allocating
    // them rewrites its spilled values instead): classes sharing their
    // storage (the same registers or RegInfo::alias) leave theirs unallocated
    for (u32 x : order)
      for (u32 c = 0; c < RC_COUNT && assign[x] < 0 && !withScratch[f.vclass[x]]; c++)
        for (u32 k = 0; k < countof(ri.scratch[c]) && withScratch[c] && c != f.vclass[x]; k++)
          for (u32 j = 0; j < countof(ri.scratch[f.vclass[x]]); j++)
            if (overlaps(ri.scratch[f.vclass[x]][j], ri.scratch[c][k])) {
              withScratch[c] = 0;
              sp.noTemps[c] = 1;
              again = true;
              break;
            }
  }
  for (u32 x : order)
    if (assign[x] < 0 && sc.pinned[x])
      fatal("internal: no register for the def of a branch in '%s'", S(f.name));
}

void Allocator::rewriteLoopSpills(Vec<u8>& split) {
  Vec<Ranges>& live = sc.live;
  Vec<i32>& assign = sc.assign;
  Vec<u8>& remat = sc.remat;
  Vec<i32>& rdefIdx = sc.rdefIdx;
  Vec<MInst>& rematDefs = sc.rematDefs;
  Vec<double>& weight = sc.weight;
  Vec<double>& raw = sc.raw;
  Vec<u32>& first = sc.first;

  f.slots.resize(slots0);
  sp.rounds++;
  bool allowSplit = sp.rounds <= 16;
  // Split spilled vregs at loop boundaries into loop temporaries (read-only and
  // read-write when exits are clean), and split live-through vregs around hot
  // loops when doing so frees a register for a heavier spilled vreg inside
  // (Callahan and Koblenz, PLDI 1991).
  Loops L(f, T);
  Vec<Vec<LoopTempSpec>> at;
  Vec<Vec<u32>> defAt, useAt, defBlocks;
  at.resize(nv);
  defAt.resize(nv);
  useAt.resize(nv);
  defBlocks.resize(nv);
  Vec<u64> touched;
  if (L.body.n)
    touched.assign(L.body.n * W, 0);
  Vec<u32> us, ds, cand, chain, accBlocks;
  Vec<Vec<u32>> rebuild;  // by loop: addresses cheaper at their uses
  Vec<u8> input;
  if (addresses.n && L.body.n) {
    input.assign(nv, 0);
    rebuild.resize(L.body.n);
    u32 n = 0;
    for (const AddrCand& ac : addresses) {
      u32 x = ac.x;
      if (sc.ndefs[x] != 1 || assign[x] < 0 || sc.useFreq[x] >= sc.defFreq[x] || sp.temp[x])
        continue;
      input[ac.m.r[1] - VREG0] = input[ac.m.r[2] - VREG0] = 1;
      addresses[n++] = ac;
    }
    addresses.resize(n);
  }
  u32 pos = 1;
  bool clob;
  for (u32 b = 0; b < nb && L.body.n; b++)
    for (const MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      us.clear();
      ds.clear();
      instOperands(T, f, m, us, ds, clob);
      for (u32 d : ds)
        if (isVreg(d)) {
          u32 x = d - VREG0;
          if (split[x] || (input.n && input[x]))
            defAt[x].push(pos);
          if (split[x])
            defBlocks[x].push(b);
          for (i32 l = L.inner[b]; l >= 0; l = L.parent[(u32)l])
            touched[(u32)l * W + x / 64] |= 1ull << (x % 64);
        }
      pos += 2;
      for (u32 u : us)
        if (isVreg(u)) {
          u32 x = u - VREG0;
          if (split[x])
            useAt[x].push(b);
          for (i32 l = L.inner[b]; l >= 0; l = L.parent[(u32)l])
            touched[(u32)l * W + x / 64] |= 1ull << (x % 64);
        }
    }
  // Rebuild a cheap address at its less frequent uses if neither input
  // is spilled or redefined while the address is live (Briggs et al. 1992).
  if (input.n)
    for (u32 idx = 0; idx < addresses.n; idx++) {
      const AddrCand& ac = addresses[idx];
      u32 x = ac.x, b = ac.b;
      const MInst& m = ac.m;
      i32 l = L.inner[b];
      if (input[x] || l < 0 || L.body[l][0] != b)
        continue;
      bool safe = true;
      for (u32 j = 1; j <= m.nu; j++) {
        u32 y = m.r[j] - VREG0;
        if (assign[y] < 0)
          safe = false;
        else
          for (u32 p : defAt[y])
            if (live[x].covers(p))
              safe = false;
      }
      if (safe)
        rebuild[l].push(idx);
    }
  while (sp.within.n < nv)
    sp.within.push(-1);
  for (u32 x = 0; x < nv; x++)
    if (split[x] && (!remat[x] || (rematDefs[(u32)rdefIdx[x]].flags & MF_INARG)) && !sp.temp[x] &&
        (useAt[x].n || (allowSplit && !remat[x] && defBlocks[x].n)))
      cand.push(x);
  msort(cand, [&](u32 a, u32 b) { return weight[a] > weight[b]; });
  // per loop and register the weight of the values it holds in the loop or
  // at its preheader's jump (fixed uses and claimed ones: HUGE_VAL);
  // live-through vregs with clean exits are priced at their boundary split cost
  Vec<Vec<LiveThruSpec>> ltList;
  ltList.resize(L.body.n);
  Vec<Vec<u32>> ltDone;  // by vreg: loops it is already scheduled to split around
  ltDone.resize(nv);
  Vec<LiveThruSpec> ltSplits;
  Vec<double> held;
  Vec<u8> known, defd, callIn;
  held.resize(L.body.n * NPHYS);
  known.assign(L.body.n, 0);
  defd.resize(L.body.n);
  callIn.resize(L.body.n);
  auto add = [&](double* c, u32 r, double w) {
    c[r] += w;
    for (u32 a : ri.alias[r])
      c[a] += w;
  };
  Vec<LoopExit> ltExits, rwExits;
  auto heldIn = [&](u32 l) {
    double* c = &held[l * NPHYS];
    if (known[l])
      return c;
    known[l] = 1;
    for (u32 r = 0; r < NPHYS; r++)
      c[r] = 0;
    Ranges span;
    for (u32 b : L.body[l])
      span.push(Range{2 * first[b], first[b + 1] > first[b] ? 2 * first[b + 1] - 1 : 2 * first[b]});
    if (L.pre[l] >= 0) {
      u32 P = (u32)L.pre[l];
      if (first[P + 1] > first[P])
        span.push(Range{2 * first[P + 1] - 2, 2 * first[P + 1] - 1});
    }
    span.finish();
    callIn[l] = calls.intersect(span) != NONE;
    for (u32 r = 0; r < NPHYS; r++)
      if ((fixed[r].n && fixed[r].intersect(span) != NONE) || (callIn[l] && allocCallerSaved.has(r)))
        add(c, r, HUGE_VAL);
    u32 h = L.body[l][0];
    for (u32 y = 0; y < nv; y++) {
      if (assign[y] < 0 || split[y] || !live[y].n || live[y].intersect(span) == NONE)
        continue;
      double yw = weight[y] == HUGE_VAL ? HUGE_VAL : raw[y];
      if (allowSplit && L.pre[l] >= 0 && !sp.temp[y] && !remat[y] && !sc.pinned[y] &&
          (f.vclass[y] != RC_VEC || T.vecSpills()) && (sc.lin[h * W + y / 64] >> (y % 64) & 1) &&
          !(touched[l * W + y / 64] >> (y % 64) & 1) &&
          findLoopExits(f, T, L, sc.lin, W, l, y, ltExits) && ltExits.n) {
        double scost = pow8(sc.depth[(u32)L.pre[l]]);
        for (const LoopExit& ex : ltExits)
          scost += pow8(sc.depth[ex.b]);
        if (scost < yw) {
          add(c, (u32)assign[y], scost);
          LiveThruSpec& lc = ltList[l].add();
          lc.y = y;
          lc.l = l;
          lc.exits = std::move(ltExits);
          continue;
        }
      }
      add(c, (u32)assign[y], yw);
    }
    return c;
  };
  auto nested = [&](u32 a, u32 b) { return L.has(a, L.body[b][0]) || L.has(b, L.body[a][0]); };
  auto ltReady = [&](u32 l, u32 r, bool& hasLt) {
    hasLt = false;
    for (const LiveThruSpec& lc : ltList[l]) {
      if (!overlaps((u32)assign[lc.y], r) || split[lc.y])
        continue;
      hasLt = true;
      for (u32 o : ltDone[lc.y])
        if (o == l || nested(l, o))
          return false;
    }
    return true;
  };
  auto commitLt = [&](u32 l, u32 r) {
    for (const LiveThruSpec& lc : ltList[l]) {
      if (!overlaps((u32)assign[lc.y], r) || split[lc.y])
        continue;
      ltDone[lc.y].push(l);
      LiveThruSpec& ls = ltSplits.add();
      ls.y = lc.y;
      ls.l = l;
      for (const LoopExit& ex : lc.exits)
        ls.exits.push(ex);
    }
  };
  for (u32 x : cand) {
    defd.fill(0);
    for (u32 p : defAt[x])
      for (i32 l = L.inner[blockOf(p)]; l >= 0; l = L.parent[(u32)l])
        defd[(u32)l] = 1;
    i32 w = sp.within[x];
    accBlocks.clear();
    for (u32 b : useAt[x])
      accBlocks.push(b);
    if (allowSplit && !remat[x])
      for (u32 b : defBlocks[x])
        accBlocks.push(b);
    bool freedLocal = false;
    for (u32 b : accBlocks) {
      if (freedLocal)
        break;
      // Trade a header address for an invariant read every iteration.
      // Price one avoided reload over the header for the remaining scans.
      i32 l0 = L.inner[b];
      if (rebuild.n && l0 >= 0 && rebuild[l0].n && L.body[l0][0] == b && !defd[l0] && !at[x].n && !remat[x] && f.vclass[x] == RC_INT) {
        while (rebuild[l0].n && ltDone[addresses[rebuild[l0].back()].x].n)
          rebuild[l0].pop();
        double reload = sc.bfreq[b] / (first[b + 1] - first[b] + bias);
        if (rebuild[l0].n && reload > weight[x]) {
          const AddrCand& ac = addresses[rebuild[l0].back()];
          rebuild[l0].pop();
          u32 y = ac.x;
          rdefIdx[y] = (i32)rematDefs.n;
          rematDefs.push(ac.m);
          remat[y] = split[y] = 1;
          split[x] = 0;
          sp.retry.push(std::make_pair(x, reload));
          break;
        }
      }
      bool covered = false, inside = w < 0;
      for (const LoopTempSpec& s : at[x])
        covered |= L.has(s.l, b);
      chain.clear();
      for (i32 l = L.inner[b]; l >= 0 && !covered; l = L.parent[(u32)l]) {
        if ((i32)L.body[(u32)l][0] == w) {
          inside = true;
          break;
        }
        if (!defd[(u32)l] || (allowSplit && !remat[x]))
          chain.push((u32)l);
      }
      for (u32 k = chain.n; k-- > 0 && inside && !covered;) {
        u32 l = chain[k];
        bool clash = L.pre[l] < 0;
        for (const LoopTempSpec& o : at[x])
          clash |= nested(l, o.l);
        if (clash)
          continue;
        bool rw = defd[l] != 0;
        bool liveInH = !rw || (sc.lin[L.body[l][0] * W + x / 64] >> (x % 64) & 1) != 0;
        rwExits.clear();
        if (rw && !findLoopExits(f, T, L, sc.lin, W, l, x, rwExits))
          continue;
        bool hasOutside = !rw || liveInH || rwExits.n > 0;
        if (!hasOutside) {
          for (u32 u : useAt[x])
            if (!L.has(l, u)) {
              hasOutside = true;
              break;
            }
          for (u32 d : defBlocks[x])
            if (!L.has(l, d)) {
              hasOutside = true;
              break;
            }
        }
        double gain = 0;
        for (u32 u : useAt[x])
          gain += L.has(l, u) ? pow8(sc.depth[u]) : 0;
        if (rw)
          for (u32 d : defBlocks[x])
            gain += L.has(l, d) ? pow8(sc.depth[d]) : 0;
        if (hasOutside) {
          if (liveInH)
            gain -= pow8(sc.depth[(u32)L.pre[l]]);
          for (const LoopExit& ex : rwExits)
            gain -= pow8(sc.depth[ex.b]);
        }
        if (gain <= 0)
          continue;
        double* c = heldIn(l);
        i32 r = -1;
        bool rHasLt = false;
        for (u32 q : ord(f.vclass[x])) {
          if (!allowed(x, q) || (callIn[l] && vecCall(f.vclass[x], q)) || c[q] >= gain)
            continue;
          bool hasLt = false;
          if (!ltReady(l, q, hasLt))
            continue;
          if (!hasOutside && (!hasLt || at[x].n))
            continue;
          if (r < 0 || c[q] < c[r]) {
            r = (i32)q;
            rHasLt = hasLt;
          }
        }
        if (r < 0)
          continue;
        if (rHasLt)
          commitLt(l, (u32)r);
        for (u32 o = 0; o < L.body.n; o++)
          if (L.pre[o] >= 0 && nested(l, o))
            add(heldIn(o), (u32)r, HUGE_VAL);
        if (!hasOutside) {
          // Loop-local vreg: freeing a live-through register in l is enough; keep x intact.
          split[x] = 0;
          freedLocal = true;
          covered = true;
          break;
        }
        LoopTempSpec& spec = at[x].add();
        spec.l = l;
        spec.rw = rw;
        spec.loadInPre = liveInH;
        spec.exits = std::move(rwExits);
        covered = true;
      }
    }
  }
  // each spilled vreg its own slot, coalesced after the allocation (coalesceSlots)
  Vec<i32> slot;
  slot.assign(nv, -1);
  for (u32 x = 0; x < nv; x++)
    if (split[x] && !remat[x] && sp.home[x] >= 0)
      slot[x] = sp.home[x];
    else if (split[x] && !remat[x]) {
      f.slots.push(MSlot{T.spillSize(f.vclass[x]), T.spillAlign(f.vclass[x]), 0});
      slot[x] = (i32)f.slots.n - 1;
    }
  spillEverywhere(f, T, sp, split, remat, rdefIdx, rematDefs, slot, L, at, ltSplits);
}

static RIVR_NOINLINE i32 internDbg(Vec<MInst>& dbgPool, const MInst& dm) {
  for (u32 k = 0; k < dbgPool.n; k++) {
    const MInst& o = dbgPool[k];
    if (o.sym == dm.sym && o.aux == dm.aux && o.r[0] == dm.r[0] && o.r[1] == dm.r[1] &&
        o.imm == dm.imm && o.coff == dm.coff)
      return (i32)k;
  }
  dbgPool.push(dm);
  return (i32)dbgPool.n - 1;
}

RIVR_NOINLINE void Allocator::computeSplitDbg(Vec<i32>& varMap, Vec<MInst>& dbgPool, Vec<Vec<i32>>& dbgIn, u32& nsv) {
  u32 maxVar = 0;
  for (const MBlock& mb : f.blocks)
    for (const MInst& m : mb.insts)
      if (m.flags & MF_DBG)
        for (u32 p = 0; p < dbgPieces(m); p++)
          if (dbgKind(m, p) == DK_REG && isVreg(m.r[p]) && sc.callSplit[m.r[p] - VREG0] && sc.assign[m.r[p] - VREG0] >= 0)
            if (m.sym + 1 > maxVar)
              maxVar = m.sym + 1;
  if (!maxVar)
    return;
  varMap.assign(maxVar, -1);
  for (const MBlock& mb : f.blocks)
    for (const MInst& m : mb.insts)
      if ((m.flags & MF_DBG) && m.sym < maxVar && varMap[m.sym] < 0)
        for (u32 p = 0; p < dbgPieces(m); p++)
          if (dbgKind(m, p) == DK_REG && isVreg(m.r[p]) && sc.callSplit[m.r[p] - VREG0] && sc.assign[m.r[p] - VREG0] >= 0) {
            varMap[m.sym] = (i32)nsv++;
            break;
          }
  Vec<Vec<u32>> preds;
  blockPreds(f, preds);
  dbgIn.resize(nb);
  Vec<Vec<i32>> dbgOut;
  dbgOut.resize(nb);
  Vec<u8> done;
  done.resize(nb);
  for (u32 b = 0; b < nb; b++) {
    dbgIn[b].assign(nsv, -1);
    dbgOut[b].assign(nsv, -1);
  }
  Vec<i32> st;
  st.resize(nsv);
  for (bool changed = true; changed;) {
    changed = false;
    for (u32 b = 0; b < nb; b++) {
      st.fill(-1);
      bool first = true;
      if (b)
        for (u32 p : preds[b]) {
          if (!done[p])
            continue;
          for (u32 k = 0; k < nsv; k++)
            st[k] = first ? dbgOut[p][k] : st[k] == dbgOut[p][k] ? st[k]
                                                                 : -1;
          first = false;
        }
      if (b && first)
        continue;
      for (u32 k = 0; k < nsv; k++)
        dbgIn[b][k] = st[k];
      for (const MInst& m : f.blocks[b].insts)
        if ((m.flags & MF_DBG) && m.sym < varMap.n && varMap[m.sym] >= 0)
          st[(u32)varMap[m.sym]] = internDbg(dbgPool, m);
      bool diff = !done[b];
      for (u32 k = 0; k < nsv && !diff; k++)
        diff = dbgOut[b][k] != st[k];
      if (diff) {
        for (u32 k = 0; k < nsv; k++)
          dbgOut[b][k] = st[k];
        done[b] = 1;
        changed = true;
      }
    }
  }
}

void Allocator::rewriteOperands() {
  Vec<i32>& assign = sc.assign;
  Vec<i32>& spill = sc.spill;
  Vec<u8>& remat = sc.remat;
  Vec<i32>& rdefIdx = sc.rdefIdx;
  Vec<MInst>& rematDefs = sc.rematDefs;
  Vec<Ranges>& live = sc.live;
  Vec<CallSite>& callSites = sc.callSites;

  // rewrite operands, insert spill code; spilled operands use the scratch
  // registers of their class, a spilled def the first one like its first use
  bool anySpill = false;
  for (u32 x = 0; x < nv; x++)
    if (assign[x] >= 0)
      f.usedRegs.set((u32)assign[x]);
    else
      anySpill = true;
  Vec<i32> emergency;  // the slots of registers borrowed for spilled uses
  Vec<u32> impUses, impDefs;
  Vec<u32> splitVregs, liveSplits;
  for (u32 x = 0; x < nv; x++)
    if (sc.callSplit[x] && assign[x] >= 0)
      splitVregs.push(x);

  // Call saves live only from the store to the reload around one call.
  // Classes of equal size and alignment share a pool, sized by peak demand.
  Vec<u32> callSlot, pool[RC_COUNT];
  u8 group[RC_COUNT];
  if (splitVregs.n) {
    callSlot.resize(nv);
    for (u8 c = 0; c < RC_COUNT; c++) {
      u8 g = 0;
      while (g < c && (T.spillSize(g) != T.spillSize(c) || T.spillAlign(g) != T.spillAlign(c)))
        g++;
      group[c] = g;
    }
  }
  // track active OP_DBG markers for variables referencing callSplit vregs
  Vec<i32> varMap;
  Vec<MInst> dbgPool;
  Vec<Vec<i32>> dbgIn;
  u32 nsv = 0;
  if (splitVregs.n)
    computeSplitDbg(varMap, dbgPool, dbgIn, nsv);
  if (!anySpill && !splitVregs.n && !sp.isHome.n) {
    for (u32 b = 0; b < nb; b++) {
      MBlock& mb = f.blocks[b];
      u32 w = 0;
      for (u32 i = 0; i < mb.insts.n; i++) {
        MInst& m = mb.insts[i];
        if (m.flags & MF_DBG) {
          mapDbg(m, nullptr, callSlot);
          if (w != i)
            mb.insts[w] = m;
          w++;
          continue;
        }
        for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
          if (isVreg(m.r[j]))
            m.r[j] = (u32)assign[m.r[j] - VREG0];
        u32 d, s;
        if (!(T.isCopy(m, d, s) && d == s)) {
          if (w != i)
            mb.insts[w] = m;
          w++;
        }
      }
      mb.insts.resize(w);
    }
    return;
  }
  Vec<i32> curDbg, splitDbg;
  u32 csIdx = 0;
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    Vec<MInst> out;
    out.reserve(mb.insts.n);
    if (nsv) {
      curDbg.resize(nsv);
      for (u32 k = 0; k < nsv; k++)
        curDbg[k] = dbgIn[b][k];
    }
    u32 instIdx = sc.first[b];
    for (MInst m : mb.insts) {
      // debug markers are no uses, their vregs map to the final location
      if (m.flags & MF_DBG) {
        if (nsv && m.sym < varMap.n && varMap[m.sym] >= 0)
          curDbg[(u32)varMap[m.sym]] = internDbg(dbgPool, m);
        mapDbg(m, nullptr, callSlot);
        out.push(m);
        continue;
      }
      u32 curIdx = instIdx++;
      liveSplits.clear();
      if (splitVregs.n && csIdx < callSites.n && callSites[csIdx].idx == curIdx) {
        const CallSite& cs = callSites[csIdx++];
        u32 used[RC_COUNT] = {};
        for (u32 x : splitVregs)
          if (live[x].covers(cs.pu) && live[x].covers(cs.pd)) {
            liveSplits.push(x);
            if (remat[x])
              continue;
            u8 c = f.vclass[x], g = group[c];
            if (used[g] == pool[g].n) {
              pool[g].push(f.slots.n);
              f.slots.push(MSlot{T.spillSize(c), T.spillAlign(c), 0});
            }
            callSlot[x] = pool[g][used[g]++];
          }
      }
      // spill code of a home slot again on the register (or scratch) of its vreg
      if (m.flags & MF_FRAME && m.sym < sp.isHome.n && sp.isHome[m.sym] && isAccess(f, T, m)) {
        u32 v = 0;
        for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
          if (isVreg(m.r[j]))
            v = m.r[j];
        if (!v)
          out.push(m);
        else if (spilled(v)) {
          u8 c = f.vregClass(v);
          u32 s = ri.scratch[c][0];
          if (m.nd) {
            emitAccess(out, f, T, true, s, m.sym, m, c);
            emitAccess(out, f, T, false, s, (u32)spill[v - VREG0], m, c);
          } else {
            emitReload(out, s, v, m);
            emitAccess(out, f, T, false, s, m.sym, m, c);
          }
        } else
          emitAccess(out, f, T, m.nd, loc(v), m.sym, m, f.vregClass(v));
        continue;
      }
      // a copy with one side in memory is a single load or store
      u32 cd, cs;
      // a rematerialized constant's definition is dropped
      if (m.nd == 1 && spilled(m.r[0]) && remat[m.r[0] - VREG0])
        continue;
      if (T.isCopy(m, cd, cs) && spilled(cd) && spilled(cs) && !remat[cs - VREG0] && spill[cd - VREG0] == spill[cs - VREG0])
        continue;
      if (T.isCopy(m, cd, cs) && spilled(cd) != spilled(cs) && ri.classOf(f, cd) == ri.classOf(f, cs)) {
        if (spilled(cs))
          emitReload(out, loc(cd), cs, m);
        else
          emitStore(out, loc(cs), (u32)spill[cd - VREG0], f.vregClass(cd), m);
        continue;
      }
      for (u32 x : liveSplits)
        if (!remat[x])
          emitStore(out, (u32)assign[x], callSlot[x], f.vclass[x], m);
      splitDbg.clear();
      if (nsv && liveSplits.n) {
        for (u32 k = 0; k < nsv; k++) {
          if (curDbg[k] < 0)
            continue;
          const MInst& dm = dbgPool[(u32)curDbg[k]];
          bool hit = false;
          for (u32 p = 0; p < dbgPieces(dm) && !hit; p++)
            if (dbgKind(dm, p) == DK_REG && isVreg(dm.r[p]))
              for (u32 sx : liveSplits)
                if (sx == dm.r[p] - VREG0) {
                  hit = true;
                  break;
                }
          if (!hit)
            continue;
          splitDbg.push(curDbg[k]);
          MInst pre = dm;
          if (mapDbg(pre, &liveSplits, callSlot))
            emitAt(out, pre, m);
        }
      }
      u32 k[RC_COUNT] = {};
      // an indexed access with more spilled operands than scratch registers
      // first adds the index to the base in the first one
      if (m.index) {
        u32 ns = 0;
        for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
          ns += spilled(m.r[j]) && ri.classOf(f, m.r[j]) == RC_INT;
        if (ns > countof(ri.scratch[RC_INT])) {
          if (m.index != m.nd + m.nu - 1)
            fatal("internal: the index is not the last use");
          u32 rb[2];
          for (u32 p = 0; p < countof(rb); p++) {
            u32 r = m.r[p ? m.index : m.base];
            rb[p] = spilled(r) ? ri.scratch[RC_INT][p] : loc(r);
            if (!spilled(r))
              continue;
            emitReload(out, rb[p], r, m);
          }
          emitAt(out, T.addIndex(ri.scratch[RC_INT][0], rb[0], rb[1], m.shift), m);
          m.r[m.base] = ri.scratch[RC_INT][0];
          m.nu--;
          m.index = m.base = m.shift = 0;
          k[RC_INT] = 1;
        }
      }
      foldUse(
          f, T, m, [&](u32 r) { return spilled(r) && !remat[r - VREG0] ? spill[r - VREG0] : -1; },
          [&](u32 r) -> i64 {
            return spilled(r) && remat[r - VREG0] && (rematDefs[(u32)rdefIdx[r - VREG0]].flags & MF_INARG) ? rematDefs[(u32)rdefIdx[r - VREG0]].imm : -1;
          });
      const MInst orig = m;
      // more spilled uses of a class than scratch registers (fused multiply-
      // adds): another register of the class, saved around the instruction
      // in an emergency slot (LLVM's RegScavenger)
      u32 nb = 0, borrowed[MI_OPS], bsave[MI_OPS];
      u8 bcls[MI_OPS];
      u32 picked[MI_OPS], npk = 0, dpicked[MI_OPS], ndpk = 0;
      bool impReady = false;
      auto isScratch = [&](u8 c, u32 p) {
        for (u32 s = 0; s < countof(ri.scratch[c]); s++)
          if (p == ri.scratch[c][s])
            return true;
        return false;
      };
      auto busy = [&](u32 p, u8 c) {
        if (isScratch(c, p))
          return true;
        for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
          if (!spilled(orig.r[j]) && overlaps(p, loc(orig.r[j])))
            return true;
        for (u32 r : impUses)
          if (!isVreg(r) && overlaps(p, r))
            return true;
        for (u32 r : impDefs)
          if (!isVreg(r) && overlaps(p, r))
            return true;
        for (u32 q = 0; q < nb; q++)
          if (overlaps(p, borrowed[q]) || overlaps(p, bsave[q]))
            return true;
        for (u32 q = 0; q < npk; q++)
          if (overlaps(p, picked[q]))
            return true;
        for (u32 q = 0; q < ndpk; q++)
          if (overlaps(p, dpicked[q]))
            return true;
        return isScratch(ri.cls[p], p);
      };
      // a scratch register sharing storage with another operand's is borrowed instead
      auto clash = [&](u32 p) {
        for (u32 q = 0; q < npk; q++)
          if (overlaps(p, picked[q]))
            return true;
        return false;
      };
      auto borrow = [&](u8 c, u32 x) {
        if (!impReady) {
          impUses.clear();
          impDefs.clear();
          bool clob = false;
          instOperands(T, f, orig, impUses, impDefs, clob);
          impReady = true;
        }
        u32 fbP = ~0u, fbSave = 0;
        u8 fbCls = c;
        u32 pt = 2 * curIdx, csz = T.spillSize(c);
        for (u32 p : f.order[c].n ? f.order[c] : ri.order[c]) {
          if (busy(p, c) || !allowed(x, p))
            continue;
          u32 sr = p;
          u8 sc = c;
          bool blocked = false;
          for (u32 y = 0; y < nv; y++) {
            if (assign[y] < 0 || !overlaps(p, (u32)assign[y]) || !live[y].covers(pt))
              continue;
            u8 yc = f.vclass[y];
            u32 ysz = T.spillSize(yc);
            if (csz && (!ysz || ysz > csz)) {
              if (yc == RC_VEC && !T.vecSpills()) {
                blocked = true;
                break;
              }
              sr = (u32)assign[y];
              sc = yc;
            }
          }
          if (blocked)
            continue;
          if (sc == c) {
            fbP = p;
            fbSave = p;
            fbCls = c;
            break;
          }
          if (fbP == ~0u) {
            fbP = p;
            fbSave = sr;
            fbCls = sc;
          }
        }
        if (fbP != ~0u) {
          while (emergency.n <= nb)
            emergency.push(-1);
          u32 sz = T.spillSize(fbCls), al = T.spillAlign(fbCls);
          if (emergency[nb] < 0 || (!sz) != (!f.slots[(u32)emergency[nb]].size) ||
              f.slots[(u32)emergency[nb]].size < sz || f.slots[(u32)emergency[nb]].align < al) {
            f.slots.push(MSlot{sz, al, 0});
            emergency[nb] = (i32)f.slots.n - 1;
          }
          emitStore(out, fbSave, (u32)emergency[nb], fbCls, m);
          bsave[nb] = fbSave;
          bcls[nb] = fbCls;
          return borrowed[nb++] = fbP;
        }
        fatal("internal: too many spilled operands");
      };
      for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++) {
        u32 r = m.r[j];
        if (!isVreg(r))
          continue;
        u32 x = r - VREG0;
        if (assign[x] >= 0) {
          m.r[j] = (u32)assign[x];
          continue;
        }
        bool reused = false;
        for (u32 q = m.nd; q < j; q++)
          if (orig.r[q] == r) {
            m.r[j] = m.r[q];
            reused = true;
            break;
          }
        if (reused)
          continue;
        u8 c = f.vclass[x];
        while (k[c] < countof(ri.scratch[c]) && (clash(ri.scratch[c][k[c]]) || !allowed(x, ri.scratch[c][k[c]])))
          k[c]++;
        u32 s = k[c] < countof(ri.scratch[c]) ? ri.scratch[c][k[c]++] : borrow(c, x);
        emitReload(out, s, r, m);
        m.r[j] = s;
        picked[npk++] = s;
      }
      // spilled defs: one that is also read keeps the scratch register of
      // its use (an updated address), the others take the free ones
      u32 posts[MI_OPS], np = 0;
      auto defClash = [&](u32 p) {
        if (T.earlyDef(m) && clash(p))
          return true;
        for (u32 q = 0; q < ndpk; q++)
          if (overlaps(p, dpicked[q]))
            return true;
        return false;
      };
      for (u32 j = 0; j < m.nd; j++) {
        u32 r = m.r[j];
        if (!isVreg(r) || assign[r - VREG0] >= 0)
          continue;
        for (u32 q = m.nd; q < (u32)m.nd + m.nu; q++)
          if (orig.r[q] == r) {
            m.r[j] = m.r[q];
            dpicked[ndpk++] = m.r[q];
            break;
          }
      }
      u32 next[RC_COUNT] = {};
      // an early def takes none of the scratch registers its uses were reloaded to
      if (T.earlyDef(m))
        for (u32 c = 0; c < RC_COUNT; c++)
          next[c] = k[c];
      for (u32 j = 0; j < m.nd; j++) {
        u32 r = orig.r[j];
        if (!isVreg(r))
          continue;
        u32 x = r - VREG0;
        if (assign[x] >= 0) {
          m.r[j] = (u32)assign[x];
          continue;
        }
        u8 c = f.vclass[x];
        if (isVreg(m.r[j])) {
          while (next[c] < countof(ri.scratch[c]) &&
                 (defClash(ri.scratch[c][next[c]]) || !allowed(x, ri.scratch[c][next[c]])))
            next[c]++;
          u32 p = next[c] < countof(ri.scratch[c]) ? ri.scratch[c][next[c]++] : borrow(c, x);
          m.r[j] = p;
          dpicked[ndpk++] = p;
        }
        posts[np++] = j;
      }
      u32 d, s;
      if (!(T.isCopy(m, d, s) && d == s))
        out.push(m);
      for (u32 p = 0; p < np; p++)
        emitStore(out, m.r[posts[p]], (u32)spill[orig.r[posts[p]] - VREG0], f.vregClass(orig.r[posts[p]]), m);
      for (u32 q = 0; q < nb; q++)
        emitLoad(out, bsave[q], (u32)emergency[q], bcls[q], m);
      for (u32 x : liveSplits) {
        MInst ld = remat[x] ? rematDefs[(u32)rdefIdx[x]] : T.spillLoad((u32)assign[x], callSlot[x], f.vclass[x]);
        if (remat[x])
          ld.r[0] = (u32)assign[x];
        emitAt(out, ld, m);
      }
      for (i32 id : splitDbg) {
        MInst post = dbgPool[(u32)id];
        mapDbg(post, nullptr, callSlot);
        emitAt(out, post, m);
      }
    }
    mb.insts = std::move(out);
  }
}

// one linear scan; false after rewriting spilled vregs, to run again
[[gnu::noinline]] bool allocate(MFunc& f, Target& T, Split& sp, const Vec<u64>* gen = nullptr, const Vec<u64>* kill = nullptr) {
  AllocScratch& sc = asc;
  Allocator A(f, T, sp, sc, fixedReg, fixedNoCallReg, callRanges, prevAllocSet);
  A.buildLiveRanges(gen, kill);
  A.linearScan();
  Vec<u8> split;
  split.assign(A.nv, 0);
  bool rewrite = false;
  for (u32 x : sc.order)
    if (sc.assign[x] < 0 && A.withScratch[f.vclass[x]])
      rewrite = (split[x] = 1);
  if (rewrite) {
    A.rewriteLoopSpills(split);
    return false;
  }
  A.rewriteOperands();
  return true;
}

}  // namespace

// the spill slot m accesses, -1 for none
static i32 slotOf(const MFunc& f, const MInst& m, u32 first) {
  return !(m.flags & MF_DBG) && (m.flags & MF_FRAME) && m.sym >= first && m.sym < f.slots.n ? (i32)m.sym : -1;
}

// m is exactly a spill load of r[0], or a spill store of the register
// returned, of any class (classes may share registers)
static bool isSpillLoad(Target& T, const MInst& m) {
  for (u32 c = 0; m.nd == 1 && m.r[0] < NPHYS && c < RC_COUNT; c++)
    if (sameInst(m, T.spillLoad(m.r[0], m.sym, (u8)c)))
      return true;
  return false;
}

static i32 spillStoreReg(Target& T, const MInst& m) {
  for (u32 j = 0; !m.nd && j < m.nu; j++)
    for (u32 c = 0; m.r[j] < NPHYS && c < RC_COUNT; c++)
      if (sameInst(m, T.spillStore(m.r[j], m.sym, (u8)c)))
        return (i32)m.r[j];
  return -1;
}

// by register: the spill slot whose value it holds, -1 none; within a block,
// from spill loads and stores until the register or the slot is written again
// or a call clobbers (spill slots are not addressed otherwise)
namespace {
struct Holds {
  const MFunc& f;
  Target& T;
  i32 slot[NPHYS];
  Vec<u32>& uses;
  Vec<u32>& defs;
  Holds(const MFunc& fn, Target& t) : f(fn), T(t), uses(rsc.us), defs(rsc.ds) {}
  RIVR_NOINLINE void reset() {
    for (u32 r = 0; r < NPHYS; r++)
      slot[r] = -1;
  }
  RIVR_NOINLINE void clobberCall() {
    for (u32 r = 0; r < NPHYS; r++)
      if (slot[r] >= 0 && (!T.ri.calleeSaved.has(r) || T.ri.vecClobbered.has(r)))
        forget(r);
  }
  RIVR_NOINLINE void forget(u32 r) {
    slot[r] = -1;
    for (u32 a : T.ri.alias[r])
      slot[a] = -1;
  }
  RIVR_NOINLINE void written(i32 s) {
    for (u32 r = 0; r < NPHYS; r++)
      if (slot[r] == s)
        slot[r] = -1;
  }
  // after m, an access of spill slot s (-1 none) that is no exact load or
  // store: a memory operand the scheduler's view tells read only keeps it
  RIVR_NOINLINE void after(const MInst& m, i32 s) {
    if (m.flags & MF_DBG)
      return;
    if (s >= 0) {
      SchedInfo si;
      T.schedInfo(m, si);
      if (!si.load || si.store)
        written(s);
    }
    bool clobber = false;
    uses.clear();
    defs.clear();
    instOperands(T, f, m, uses, defs, clobber);
    if (clobber)
      clobberCall();
    for (u32 d : defs)
      if (d < NPHYS)
        forget(d);
  }
};
}  // namespace

// spill slot coalescing: Chaitin's coalescing (Chaitin 1982) on the spill
// slots, with their liveness from the spill code after the allocation. A
// slot interferes with those live at its stores but the one whose value the
// store copies (a register still holding it), and with those live where a
// memory operand writes it; slots copied into each other share one where
// they do not interfere, innermost copies first and along each chain of
// copies from its start (a rotation's values pair up); slots not copied stay
// apart, so a variable's debug location in one holds past its live range
static RIVR_NOINLINE void coalesceSlots(MFunc& f, Target& T, u32 first) {
  u32 ns = f.slots.n - first, W = (ns + 63) / 64, nb = f.blocks.n;
  if (ns < 2)
    return;
  Vec<u32> at;
  Vec<i32> src;
  Vec<std::pair<u32, u32>> cp;
  Vec<u32> cpBlock;
  Holds h(f, T);
  for (u32 b = 0; b < nb; b++) {
    at.push(src.n);
    h.reset();
    for (const MInst& m : f.blocks[b].insts) {
      i32 s = slotOf(f, m, first), r = s >= 0 ? spillStoreReg(T, m) : -1, c = -1;
      if (s >= 0 && isSpillLoad(T, m)) {
        h.forget(m.r[0]);
        h.slot[m.r[0]] = s;
      } else if (r >= 0) {
        c = h.slot[(u32)r];
        if (c >= 0 && c != s && f.slots[(u32)c].size == f.slots[(u32)s].size && f.slots[(u32)c].align == f.slots[(u32)s].align) {
          cp.push(std::make_pair((u32)s - first, (u32)c - first));
          cpBlock.push(b);
        }
        h.written(s);
        h.slot[(u32)r] = s;
      } else
        h.after(m, s);
      src.push(c >= 0 ? c - (i32)first : -1);
    }
  }
  if (!cp.n)
    return;
  Vec<u32> depth;
  loopDepth(f, depth);
  // the block's slots read before a store (gen) and stored (kill)
  Vec<u64> gen, kill, lin, lout;
  for (Vec<u64>* v : {&gen, &kill, &lin, &lout}) {
    v->resize(nb * W);
    v->fill(0);
  }
  auto set = [](u64* s, u32 x) { s[x / 64] |= 1ull << (x % 64); };
  auto clr = [](u64* s, u32 x) { s[x / 64] &= ~(1ull << (x % 64)); };
  // slots with spill stores: the others (written otherwise) keep their own
  Vec<u8> known;
  known.assign(ns, 0);
  for (u32 b = 0; b < nb; b++) {
    u64 *g = gen.p + b * W, *k = kill.p + b * W;
    for (u32 j = f.blocks[b].insts.n; j-- > 0;) {
      const MInst& m = f.blocks[b].insts[j];
      i32 s = slotOf(f, m, first);
      if (s < 0)
        continue;
      u32 x = (u32)s - first;
      if (spillStoreReg(T, m) >= 0) {
        clr(g, x);
        set(k, x);
        known[x] = 1;
      } else
        set(g, x);
    }
  }
  solveLiveness(f, W, gen, kill, lin, &lout);
  // interference at each store; rows and members of each group's slots
  Vec<u64> row, mem, live;
  row.assign(ns * W, 0);
  mem.assign(ns * W, 0);
  live.resize(W);
  for (u32 b = 0; b < nb; b++) {
    for (u32 w = 0; w < W; w++)
      live[w] = lout[b * W + w];
    for (u32 j = f.blocks[b].insts.n; j-- > 0;) {
      const MInst& m = f.blocks[b].insts[j];
      i32 s = slotOf(f, m, first);
      if (s < 0)
        continue;
      u32 x = (u32)s - first;
      // a store; a read-modify-write (or what may write) a new value too
      bool store = spillStoreReg(T, m) >= 0, rmw = false;
      if (!store && !isSpillLoad(T, m)) {
        SchedInfo si;
        T.schedInfo(m, si);
        rmw = !si.load || si.store;
      }
      if (store || rmw) {
        u64* rx = row.p + x * W;
        i32 skip = rmw ? -1 : src[at[b] + j];
        for (u32 w = 0; w < W; w++) {
          u64 m = live[w];
          if (w == x / 64)
            m &= ~(1ull << (x % 64));
          if (skip >= 0 && w == (u32)skip / 64)
            m &= ~(1ull << ((u32)skip % 64));
          if (!m)
            continue;
          rx[w] |= m;
          for (u64 t = m; t; t &= t - 1) {
            u32 y = w * 64 + (u32)__builtin_ctzll(t);
            set(row.p + y * W, x);
          }
        }
      }
      if (store)
        clr(live.p, x);
      else
        set(live.p, x);
    }
  }
  // the copies' order: innermost first, then by the distance of their source
  // from a slot no copy stores (breadth first; cycles from any member)
  Vec<u32> first2, to, rank, queue, rep;
  first2.assign(ns + 1, 0);
  rank.assign(ns, NONE);
  for (auto& c : cp)
    first2[c.second + 1]++;
  for (u32 x = 0; x < ns; x++)
    first2[x + 1] += first2[x];
  to.resize(cp.n);
  {
    Vec<u32> fill;
    fill.resize(ns);
    for (u32 x = 0; x < ns; x++)
      fill[x] = first2[x];
    for (auto& c : cp)
      to[fill[c.second]++] = c.first;
  }
  auto walk = [&](u32 root) {
    if (rank[root] != NONE)
      return;
    rank[root] = 0;
    queue.clear();
    queue.push(root);
    for (u32 q = 0; q < queue.n; q++)
      for (u32 e = first2[queue[q]]; e < first2[queue[q] + 1]; e++)
        if (rank[to[e]] == NONE) {
          rank[to[e]] = rank[queue[q]] + 1;
          queue.push(to[e]);
        }
  };
  {
    Vec<u8> stored;
    stored.assign(ns, 0);
    for (auto& c : cp)
      stored[c.first] = 1;
    for (auto& c : cp)
      if (!stored[c.second])
        walk(c.second);
    for (auto& c : cp)
      walk(c.second);
  }
  Vec<u32> order;
  for (u32 k = 0; k < cp.n; k++)
    order.push(k);
  msort(order, [&](u32 a, u32 b) {
    u32 da = depth[cpBlock[a]], db = depth[cpBlock[b]];
    return da != db ? da > db : rank[cp[a].second] < rank[cp[b].second];
  });
  rep.resize(ns);
  for (u32 x = 0; x < ns; x++) {
    rep[x] = x;
    set(mem.p + x * W, x);
  }
  auto find = [&](u32 x) {
    while (rep[x] != x)
      x = rep[x] = rep[rep[x]];
    return x;
  };
  auto join = [&](u32 a, u32 b) {
    const MSlot &sa = f.slots[first + a], &sb = f.slots[first + b];
    if (a == b || !known[a] || !known[b] || sa.size != sb.size || sa.align != sb.align)
      return false;
    for (u32 w = 0; w < W; w++)
      if (row[a * W + w] & mem[b * W + w])
        return false;
    for (u32 w = 0; w < W; w++) {
      row[a * W + w] |= row[b * W + w];
      mem[a * W + w] |= mem[b * W + w];
    }
    rep[b] = a;
    return true;
  };
  for (u32 k : order)
    join(find(cp[k].second), find(cp[k].first));
  for (MBlock& mb : f.blocks)
    for (MInst& m : mb.insts) {
      if (m.flags & MF_DBG) {
        for (u32 p = 0; p < dbgPieces(m); p++)
          if (dbgKind(m, p) == DK_SPILL && m.r[p] >= first && m.r[p] < f.slots.n)
            m.r[p] = first + find(m.r[p] - first);
      } else if (slotOf(f, m, first) >= 0)
        m.sym = first + find(m.sym - first);
    }
  for (u32 x = 0; x < ns; x++)
    if (find(x) != x)
      f.slots[first + x] = MSlot{0, 1, 0};
}

// a reload of a spill slot into a register that still holds it goes, one
// that another register holds becomes a copy where the target has one; a
// store of a register holding the slot's value goes, a spill store the block
// overwrites before any reload too, and a reload whose register the block
// writes before reading it; redundant register-to-register copies go too
static RIVR_NOINLINE void redundantReloads(MFunc& f, Target& T, u32 first) {
  bool hasSpills = f.slots.n > first;
  if (!hasSpills && !f.level)
    return;
  Holds h(f, T);
  Vec<MInst>& out = rsc.out;
  Vec<u8>& over = rsc.over;
  if (hasSpills)
    over.resize(f.slots.n);
  i16 copy[NPHYS];
  u16 copyOp[NPHYS], active[NPHYS];
  u8 copyAux[NPHYS], copyFull[NPHYS];
  i64 copyImm[NPHYS];
  for (u32 i = 0; i < NPHYS; i++)
    copy[i] = -1;
  u32 activeN = 0;
  auto isFullCopy = [&](u32 cd, const MInst& m) {
    return (T.ri.cls[cd] == RC_INT && !m.aux && !m.imm) || T.fullCopy(m);
  };
  auto resetCopy = [&]() {
    for (u32 i = 0; i < activeN; i++)
      copy[active[i]] = -1;
    activeN = 0;
  };
  auto clobberCallCopy = [&]() {
    u32 k = 0;
    for (u32 i = 0; i < activeN; i++) {
      u16 a = active[i];
      u32 b = (u32)copy[a];
      if (!T.ri.calleeSaved.has(a) || T.ri.vecClobbered.has(a) ||
          !T.ri.calleeSaved.has(b) || T.ri.vecClobbered.has(b))
        copy[a] = -1;
      else
        active[k++] = a;
    }
    activeN = k;
  };
  auto setCopy = [&](u32 cd, u32 cs, const MInst& m) {
    if (copy[cd] < 0)
      active[activeN++] = (u16)cd;
    copy[cd] = (i16)cs;
    copyOp[cd] = m.op;
    copyAux[cd] = m.aux;
    copyImm[cd] = m.imm;
    copyFull[cd] = isFullCopy(cd, m);
  };
  auto killOne = [&](u32 r) {
    if (!activeN)
      return;
    u32 k = 0;
    for (u32 i = 0; i < activeN; i++) {
      u16 a = active[i];
      if (a == r || copy[a] == (i16)r)
        copy[a] = -1;
      else
        active[k++] = a;
    }
    activeN = k;
  };
  auto killCopy = [&](u32 r) {
    if (!activeN)
      return;
    killOne(r);
    if (!activeN)
      return;
    for (u32 a : T.ri.alias[r])
      killOne(a);
  };
  auto aliases = [&](u32 a, u32 b) {
    if (a == b)
      return true;
    for (u32 x : T.ri.alias[a])
      if (x == b)
        return true;
    return false;
  };
  auto chainCopy = [&](MInst& m, u32 cd, u32& cs) {
    if (copy[cs] < 0 || copyOp[cs] != m.op || copyAux[cs] != m.aux || copyImm[cs] != m.imm)
      return;
    u32 r1 = (u32)copy[cs];
    if (r1 == cd || r1 >= NPHYS || T.ri.cls[r1] != T.ri.cls[cs] || !T.ri.allocatable.has(r1) || aliases(cd, r1))
      return;
    if (m.nd != 1 || !m.nu || m.r[0] != cd)
      return;
    for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++)
      if (m.r[k] != cs)
        return;
    for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++)
      m.r[k] = r1;
    cs = r1;
  };
  auto propUses = [&](MInst& m, const Vec<u32>& defs, bool clobber) {
    if (!activeN || clobber || m.op == OP_ASM || m.op == OP_TABLE || (m.flags & MF_DBG))
      return;
    bool early = T.earlyDef(m) || (m.flags & MF_SIDE);
    for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++) {
      u32 u = m.r[k];
      if (u >= NPHYS || copy[u] < 0 || !copyFull[u])
        continue;
      u32 src = (u32)copy[u];
      if (src >= NPHYS || !T.ri.allocatable.has(u) || !T.ri.allocatable.has(src) || T.ri.cls[src] != T.ri.cls[u])
        continue;
      bool ok = true;
      for (u32 s = 0; s < countof(T.ri.sub); s++)
        if (T.ri.sub[s].has(u) && !T.ri.sub[s].has(src)) {
          ok = false;
          break;
        }
      if (!ok)
        continue;
      for (u32 d : defs)
        if (aliases(d, u) || (early && aliases(d, src))) {
          ok = false;
          break;
        }
      if (ok)
        m.r[k] = src;
    }
  };
  Vec<u32>&uses = h.uses, &defs = h.defs;
  struct ExitCopy {
    i64 imm;
    u16 reg, op;
    i16 src;
    u8 aux, full;
  };
  struct ExitSlot {
    u16 reg;
    i32 slot;
  };
  struct ExitSpan {
    u32 copyOff = 0, copyLen = 0;
    u32 slotOff = 0, slotLen = 0;
    bool saved = false;
  };
  Vec<Vec<u32>> preds;
  Vec<u32> order;
  Vec<u8> needExit;
  Vec<ExitSpan> exitAt;
  Vec<ExitCopy> exitCopies;
  Vec<ExitSlot> exitSlots;
  u32 nb = f.blocks.n;
  order.reserve(nb);
  if (nb > 1) {
    blockPreds(f, preds);
    needExit.assign(nb, 0);
    for (u32 b = 1; b < nb; b++)
      if (preds[b].n == 1 && preds[b][0] != b)
        needExit[preds[b][0]] = 1;
    exitAt.resize(nb);
    Vec<u8> vis;
    vis.assign(nb, 0);
    struct Frame {
      u32 b, next;
    };
    Vec<Frame> stk;
    stk.push(Frame{0, 0});
    vis[0] = 1;
    while (stk.n) {
      Frame& fr = stk.back();
      const Vec<u32>& su = f.blocks[fr.b].succs;
      if (fr.next < su.n) {
        u32 s = su[fr.next++];
        if (!vis[s]) {
          vis[s] = 1;
          stk.push(Frame{s, 0});
        }
      } else {
        order.push(fr.b);
        stk.pop();
      }
    }
    for (u32 l = 0, r = order.n; l + 1 < r; l++, r--)
      std::swap(order[l], order[r - 1]);
    for (u32 b = 0; b < nb; b++)
      if (!vis[b])
        order.push(b);
  } else {
    for (u32 b = 0; b < nb; b++)
      order.push(b);
  }
  auto saveExit = [&](u32 b) {
    if (!needExit.n || !needExit[b])
      return;
    ExitSpan& es = exitAt[b];
    es.saved = true;
    es.copyOff = exitCopies.n;
    es.copyLen = activeN;
    for (u32 i = 0; i < activeN; i++) {
      u16 a = active[i];
      exitCopies.push(ExitCopy{copyImm[a], a, copyOp[a], copy[a], copyAux[a], copyFull[a]});
    }
    if (hasSpills) {
      es.slotOff = exitSlots.n;
      for (u32 r = 0; r < NPHYS; r++)
        if (h.slot[r] >= 0)
          exitSlots.push(ExitSlot{(u16)r, h.slot[r]});
      es.slotLen = exitSlots.n - es.slotOff;
    }
  };
  auto isBranch = [&](const MInst& m) {
    return m.op != OP_ASM && m.op != OP_TABLE && !(m.flags & MF_DBG) && T.symKind(m.op) == SYM_BLOCK &&
           (!m.nd || T.branchDef(m));
  };
  auto sweepDead = [&](Vec<MInst>& v, bool spills) {
    if (spills)
      over.fill(0);
    RegSet dead;
    u32 keep = v.n;
    for (u32 k = v.n; k-- > 0;) {
      const MInst& m = v[k];
      if (isBranch(m)) {
        if (spills)
          over.fill(0);
        dead = RegSet{};
      }
      bool drop = false;
      if (spills) {
        i32 s = slotOf(f, m, first);
        if (s >= 0 && spillStoreReg(T, m) >= 0) {
          drop = over[(u32)s];
          over[(u32)s] = 1;
        } else if (s >= 0)
          over[(u32)s] = 0;
        if (s >= 0 && isSpillLoad(T, m) && dead.has(m.r[0]))
          drop = true;
      }
      u32 cd, cs;
      if (!drop && !(m.flags & MF_DBG) && !m.pred && !m.cfi && T.isCopy(m, cd, cs) && cd < NPHYS && cs < NPHYS &&
          T.ri.allocatable.has(cd) && isFullCopy(cd, m) && dead.has(cd))
        drop = true;
      if (!drop && !(m.flags & MF_DBG)) {
        bool clobber = false;
        uses.clear();
        defs.clear();
        instOperands(T, f, m, uses, defs, clobber);
        // a predicated instruction may leave its defs as they were;
        // defining a sub-register does not kill an aliased super-register
        for (u32 d : defs)
          if (!m.pred && d < NPHYS)
            dead.set(d);
        for (u32 u : uses) {
          if (u >= NPHYS)
            continue;
          dead.clr(u);
          for (u32 a : T.ri.alias[u])
            dead.clr(a);
        }
      }
      if (!drop)
        v[--keep] = m;
    }
    if (keep) {
      u32 n = v.n - keep;
      for (u32 k = 0; k < n; k++)
        v[k] = v[keep + k];
      v.n = n;
    }
  };
  for (u32 bi : order) {
    MBlock& mb = f.blocks[bi];
    u32 pred = bi > 0 && preds.n && preds[bi].n == 1 && preds[bi][0] != bi ? preds[bi][0] : NONE;
    if (pred != NONE && exitAt[pred].saved) {
      const ExitSpan& es = exitAt[pred];
      if (hasSpills) {
        h.reset();
        for (u32 i = 0; i < es.slotLen; i++) {
          const ExitSlot& s = exitSlots[es.slotOff + i];
          h.slot[s.reg] = s.slot;
        }
      }
      resetCopy();
      activeN = es.copyLen;
      for (u32 i = 0; i < activeN; i++) {
        const ExitCopy& c = exitCopies[es.copyOff + i];
        u16 a = c.reg;
        active[i] = a;
        copy[a] = c.src;
        copyOp[a] = c.op;
        copyAux[a] = c.aux;
        copyFull[a] = c.full;
        copyImm[a] = c.imm;
      }
    } else {
      resetCopy();
      if (hasSpills)
        h.reset();
    }
    if (!hasSpills) {
      bool dropped = false, seenBr = false, midBr = false;
      u32 w = 0, ni = mb.insts.n;
      for (u32 idx = 0; idx < ni; idx++) {
        MInst m = mb.insts[idx];
        if (isBranch(m))
          seenBr = true;
        else if (seenBr && !(m.flags & MF_DBG))
          midBr = true;
        if (m.op == OP_ASM) {
          resetCopy();
          mb.insts[w++] = m;
          continue;
        }
        u32 cd, cs;
        if (!(m.flags & MF_DBG) && !m.pred && T.isCopy(m, cd, cs) && cd < NPHYS && cs < NPHYS &&
            T.ri.cls[cd] == T.ri.cls[cs]) {
          bool same = (copy[cd] == (i16)cs && copyOp[cd] == m.op && copyAux[cd] == m.aux && copyImm[cd] == m.imm) ||
                      (copy[cs] == (i16)cd && copyOp[cs] == m.op && copyAux[cs] == m.aux && copyImm[cs] == m.imm);
          if (same) {
            dropped = true;
            continue;
          }
          chainCopy(m, cd, cs);
          killCopy(cd);
          if (!aliases(cd, cs))
            setCopy(cd, cs, m);
          mb.insts[w++] = m;
          continue;
        }
        if (!(m.flags & MF_DBG) && activeN) {
          bool clobber = false;
          uses.clear();
          defs.clear();
          instOperands(T, f, m, uses, defs, clobber);
          propUses(m, defs, clobber);
          if (clobber)
            clobberCallCopy();
          for (u32 d : defs)
            if (d < NPHYS)
              killCopy(d);
        }
        mb.insts[w++] = m;
      }
      if (dropped)
        mb.insts.n = w;
      if (!midBr)
        saveExit(bi);
      sweepDead(mb.insts, false);
      continue;
    }
    out.clear();
    out.reserve(mb.insts.n);
    bool seenBr = false, midBr = false;
    for (MInst m : mb.insts) {
      if (isBranch(m))
        seenBr = true;
      else if (seenBr && !(m.flags & MF_DBG))
        midBr = true;
      if (m.op == OP_ASM) {
        h.reset();
        resetCopy();
        out.push(m);
        continue;
      }
      i32 s = slotOf(f, m, first);
      i32 r = s >= 0 ? spillStoreReg(T, m) : -1;
      if (s >= 0 && isSpillLoad(T, m)) {
        if (h.slot[m.r[0]] == s)
          continue;
        // forwarded from another register that holds the slot
        MInst c = m;
        for (u32 x = 0; x < NPHYS; x++)
          if (h.slot[x] == s && T.reloadCopy(m.r[0], x, c))
            break;
        h.forget(m.r[0]);
        h.slot[m.r[0]] = s;
        killCopy(m.r[0]);
        u32 cd, cs;
        if (!c.pred && T.isCopy(c, cd, cs) && cd < NPHYS && cs < NPHYS &&
            T.ri.cls[cd] == T.ri.cls[cs] && !aliases(cd, cs))
          setCopy(cd, cs, c);
        out.push(c);
        continue;
      }
      if (r >= 0) {
        if (h.slot[(u32)r] == s)
          continue;
        h.written(s);
        h.slot[(u32)r] = s;
        out.push(m);
        continue;
      }
      u32 cd, cs;
      if (!(m.flags & MF_DBG) && !m.pred && T.isCopy(m, cd, cs) && cd < NPHYS && cs < NPHYS &&
          T.ri.cls[cd] == T.ri.cls[cs]) {
        bool same = (copy[cd] == (i16)cs && copyOp[cd] == m.op && copyAux[cd] == m.aux && copyImm[cd] == m.imm) ||
                    (copy[cs] == (i16)cd && copyOp[cs] == m.op && copyAux[cs] == m.aux && copyImm[cs] == m.imm);
        if (same)
          continue;
        chainCopy(m, cd, cs);
        i32 srcSlot = h.slot[cs];
        h.after(m, s);
        if (srcSlot >= 0 &&
            (T.ri.cls[cd] == RC_INT ? !m.aux && !m.imm
                                    : (T.fullCopy(m) || (T.ri.cls[cd] == RC_FP && !m.aux && !m.imm && f.slots[(u32)srcSlot].size <= 8))) &&
            !aliases(cd, cs))
          h.slot[cd] = srcSlot;
        killCopy(cd);
        if (!aliases(cd, cs))
          setCopy(cd, cs, m);
        out.push(m);
        continue;
      }
      if (!(m.flags & MF_DBG)) {
        if (s >= 0) {
          SchedInfo si;
          T.schedInfo(m, si);
          if (!si.load || si.store)
            h.written(s);
        }
        bool clobber = false;
        uses.clear();
        defs.clear();
        instOperands(T, f, m, uses, defs, clobber);
        propUses(m, defs, clobber);
        if (clobber) {
          h.clobberCall();
          if (activeN)
            clobberCallCopy();
        }
        for (u32 d : defs)
          if (d < NPHYS) {
            h.forget(d);
            if (activeN)
              killCopy(d);
          }
      }
      out.push(m);
    }
    if (!midBr)
      saveExit(bi);
    sweepDead(out, true);
    mb.insts.clear();
    for (u32 k = 0; k < out.n; k++)
      mb.insts.push(out[k]);
  }
}

// Erase spill stores to spill slots (>= first) that no instruction in the function reads.
static RIVR_NOINLINE void deadSpillStores(MFunc& f, Target& T, u32 first) {
  if (first >= f.slots.n)
    return;
  u32 ns = f.slots.n - first;
  Vec<u8> read;
  read.assign(ns, 0);
  for (const MBlock& mb : f.blocks)
    for (MInst m : mb.insts) {
      i32 s = slotOf(f, m, first);
      if (s >= 0 && spillStoreReg(T, m) < 0)
        read[(u32)s - first] = 1;
    }
  bool anyUnread = false;
  for (u32 k = 0; k < ns; k++)
    if (!read[k]) {
      anyUnread = true;
      break;
    }
  if (!anyUnread)
    return;
  for (MBlock& mb : f.blocks) {
    u32 w = 0;
    for (u32 k = 0; k < mb.insts.n; k++) {
      const MInst& m = mb.insts[k];
      i32 s = slotOf(f, m, first);
      if (s >= 0 && !read[(u32)s - first] && spillStoreReg(T, m) >= 0)
        continue;
      mb.insts[w++] = m;
    }
    mb.insts.n = w;
  }
}

// Sink v_res <- RET_REG past immediately following ARG_REG <- v_arg copies so
// dead arguments do not interfere with the call result across a subsequent call.
static RIVR_NOINLINE void sinkPostCallCopies(MFunc& f, Target& T) {
  auto aliases = [&](u32 a, u32 b) {
    if (a == b)
      return true;
    for (u32 x : T.ri.alias[a])
      if (x == b)
        return true;
    return false;
  };
  Vec<u32>& uses = rsc.us;
  Vec<u32>& defs = rsc.ds;
  for (MBlock& mb : f.blocks) {
    Vec<MInst>& is = mb.insts;
    bool clob = false;
    for (u32 i = is.n; i-- > 0;) {
      MInst& m = is[i];
      u32 d, s;
      if ((m.flags & MF_DBG) || m.pred || !T.isCopy(m, d, s) || !isVreg(d) || isVreg(s))
        continue;
      uses.clear();
      defs.clear();
      instOperands(T, f, m, uses, defs, clob);
      if (clob || defs.n != 1 || defs[0] != d || uses.n != 1 || uses[0] != s)
        continue;
      u32 j = i + 1, last = i;
      while (j < is.n) {
        MInst& mj = is[j];
        if (mj.flags & MF_DBG) {
          j++;
          continue;
        }
        u32 jd, js;
        if (mj.pred || !T.isCopy(mj, jd, js) || isVreg(jd) || !isVreg(js) || js == d || aliases(jd, s))
          break;
        uses.clear();
        defs.clear();
        instOperands(T, f, mj, uses, defs, clob);
        if (clob)
          break;
        bool ok = true;
        for (u32 u : uses)
          ok &= u != d && (isVreg(u) || !aliases(u, s));
        for (u32 df : defs)
          ok &= df != d && (isVreg(df) || !aliases(df, s));
        if (!ok)
          break;
        last = j;
        j++;
      }
      if (last > i) {
        MInst tmp = is[i];
        for (u32 k = i; k < last; k++)
          is[k] = is[k + 1];
        is[last] = tmp;
      }
    }
  }
}

// Split vregs live into a single-predecessor shrink-wrap save point s so
// entry/fast-path uses stay in caller-saved registers.
static RIVR_NOINLINE void shrinkWrapSplit(MFunc& f, Target& T) {
  u32 nb = f.blocks.n, nv = f.nvregs - VREG0;
  if (nb < 2 || !nv)
    return;
  Vec<u8> need;
  frameNeed(f, T, T.ri.calleeSaved, need, true);
  if (need[0])
    return;
  bool anyNeed = false;
  for (u32 b = 1; b < nb; b++)
    if (need[b]) {
      anyNeed = true;
      break;
    }
  if (!anyNeed)
    return;
  Vec<i32> idom;
  Vec<u32> domIn, domOut;
  blockDominators(f, idom);
  blockDomTour(idom, domIn, domOut);
  u32 s = savePoint(f, idom, need, &domIn, &domOut);
  if (!s)
    return;
  u32 np = 0;
  for (u32 b = 0; b < nb; b++)
    for (u32 v : f.blocks[b].succs)
      np += v == s;
  if (np != 1)
    return;
  Vec<u8> inS;
  inS.resize(nb);
  for (u32 b = 0; b < nb; b++) {
    inS[b] = blockDominates(domIn, domOut, s, b);
    if (inS[b])
      for (const MInst& m : f.blocks[b].insts)
        if (m.op == OP_ASM)
          return;
  }
  u32 callerN[RC_COUNT] = {}, calleeN[RC_COUNT] = {};
  for (u32 c = 0; c < RC_COUNT; c++) {
    const Vec<u32>& ord = f.order[c].n ? f.order[c] : T.ri.order[c];
    for (u32 r : ord)
      if (T.ri.calleeSaved.has(r))
        calleeN[c]++;
      else
        callerN[c]++;
  }
  Vec<u8> defOut, useIn, defBeforeUseS;
  defOut.resize(nv);
  useIn.resize(nv);
  defBeforeUseS.resize(nv);
  Vec<u32> uses, defs;
  bool clob = false;
  for (u32 b = 0; b < nb; b++) {
    for (const MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      uses.clear();
      defs.clear();
      instOperands(T, f, m, uses, defs, clob);
      if (!inS[b]) {
        for (u32 d : defs)
          if (isVreg(d))
            defOut[d - VREG0] = 1;
      } else {
        for (u32 u : uses)
          if (isVreg(u) && !(b == s && defBeforeUseS[u - VREG0]))
            useIn[u - VREG0] = 1;
        if (b == s)
          for (u32 d : defs)
            if (isVreg(d) && !useIn[d - VREG0])
              defBeforeUseS[d - VREG0] = 1;
      }
    }
  }
  Vec<u32> cands;
  u32 liveC[RC_COUNT] = {};
  for (u32 x = 0; x < nv; x++) {
    if (!defOut[x] || !useIn[x])
      continue;
    u8 c = f.vclass[x];
    liveC[c]++;
    if (calleeN[c] && callerN[c])
      cands.push(x + VREG0);
  }
  if (!cands.n)
    return;
  for (u32 c = 0; c < RC_COUNT; c++)
    if (liveC[c] && liveC[c] + 2 > callerN[c])
      return;
  Vec<u32> map;
  map.resize(nv);
  Vec<MInst> copies;
  for (u32 v : cands) {
    u8 c = f.vclass[v - VREG0];
    const Vec<u32>& ord = f.order[c].n ? f.order[c] : T.ri.order[c];
    if (!ord.n)
      continue;
    u32 p0 = ord[0];
    MInst cp = T.spillLoad(p0, 0, c);
    u32 cd, cs;
    if (!T.reloadCopy(p0, p0, cp) || !T.isCopy(cp, cd, cs) || cd != p0 || cs != p0)
      continue;
    u32 v2 = f.newVreg(c);
    if (v - VREG0 < f.vsub.n && f.vsub[v - VREG0])
      f.restrict(v2, f.vsub[v - VREG0]);
    cp.r[0] = v2;
    for (u32 k = cp.nd; k < (u32)cp.nd + cp.nu; k++)
      if (cp.r[k] == p0)
        cp.r[k] = v;
    map[v - VREG0] = v2;
    copies.push(cp);
  }
  if (!copies.n)
    return;
  for (u32 b = 0; b < nb; b++) {
    if (!inS[b])
      continue;
    for (MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG) {
        u32 np = dbgPieces(m);
        for (u32 k = 0; k < np; k++)
          if (dbgKind(m, k) == DK_REG && isVreg(m.r[k]) && m.r[k] - VREG0 < nv && map[m.r[k] - VREG0])
            m.r[k] = map[m.r[k] - VREG0];
        continue;
      }
      for (u32 k = 0; k < (u32)m.nd + m.nu; k++)
        if (isVreg(m.r[k]) && m.r[k] - VREG0 < nv && map[m.r[k] - VREG0])
          m.r[k] = map[m.r[k] - VREG0];
    }
  }
  MBlock& sb = f.blocks[s];
  u32 line = f.line, file = f.file, site = 0;
  for (const MInst& m : sb.insts)
    if (!(m.flags & MF_DBG) && m.line) {
      line = m.line;
      file = m.file;
      site = m.site;
      break;
    }
  for (u32 k = 0; k < copies.n; k++) {
    copies[k].line = line;
    copies[k].file = file;
    copies[k].site = site;
    sb.insts.insert(k, copies[k]);
  }
}

void regalloc(MFunc& f, Target& T) {
  sinkPostCallCopies(f, T);
  shrinkWrapSplit(f, T);
  Vec<u64>& gen = rsc.gen;
  Vec<u64>& kill = rsc.kill;
  bool haveGK = !deadDefs(f, T, gen, kill);
  Split& sp = rsc.sp;
  sp.home.assign(f.nvregs - VREG0, -1);
  sp.temp.assign(f.nvregs - VREG0, 0);
  sp.isHome.clear();
  sp.within.clear();
  sp.retry.clear();
  sp.rounds = 0;
  for (u32 c = 0; c < RC_COUNT; c++)
    sp.noTemps[c] = 0;
  // slots from here on are spill slots
  u32 first = f.slots.n;
  while (!allocate(f, T, sp, haveGK ? &gen : nullptr, haveGK ? &kill : nullptr))
    haveGK = false;
  coalesceSlots(f, T, first);
  redundantReloads(f, T, first);
  deadSpillStores(f, T, first);
  trimRegallocScratch();
}
