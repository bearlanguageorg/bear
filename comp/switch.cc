// rivr - lowering of switch terminators
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// A Switch becomes a binary search tree of compares over clusters of its
// cases: ranges of consecutive values with one target, and jump tables
// for dense runs. The clustering is the dynamic program of Kannan and
// Proebsting ("Correction to 'Producing Good Code for the Case
// Statement'", 1994, as in LLVM): the fewest clusters, where a run of
// clusters is a table when it holds enough cases densely. The tree tracks
// the bounds its compares establish, so leaves test only what is unknown.
#include "ir.h"
#include "fold.h"

namespace {

const u32 MIN_TABLE = 4;     // cases for a jump table
const u32 DENSITY = 10;      // percent of a table's entries that are cases
const u32 MAX_VALTAB = 256;  // max entries in a .rodata value table

struct Cluster {
  i64 lo, hi;
  Block* to;        // range target, null for a table
  u32 first, last;  // table: the ranges it holds
};

struct Lower {
  IRModule& M;
  IRFunc* f;
  Inst* v = nullptr;
  Block* def = nullptr;
  Loc loc;
  Vec<Cluster> ranges, cls;
  Vec<Block*> made;
  // phi values of the switch block's targets, given again on new edges
  Vec<std::pair<Inst*, Inst*>> phiVals;

  Lower(IRModule& m, IRFunc* fn) : M(m), f(fn) {}

  Inst* make(Block* b, Op op, u8 ty, Inst* a = nullptr, Inst* c = nullptr) {
    Inst* i = f->A.make<Inst>();
    i->op = op;
    i->ty = ty;
    i->id = f->nextId++;
    i->bb = b;
    i->loc = loc;
    if (a)
      addArg(i, a);
    if (c)
      addArg(i, c);
    b->insts.push(i);
    return i;
  }
  Inst* k(Block* b, i64 x) {
    Inst* c = make(b, Op::Const, IT_W);
    c->imm = canonW(x, M.wordBits);
    return c;
  }
  Inst* offset(Block* b, i64 lo) { return lo ? make(b, Op::Add, IT_W, v, k(b, (i64)(0 - (u64)lo))) : v; }
  Block* block() {
    Block* b = f->A.make<Block>();
    b->sealed = b->reachable = true;
    made.push(b);
    return b;
  }
  void edge(Block* from, Block* to) {
    from->succs.push(to);
    to->preds.push(from);
    for (auto& pv : phiVals)
      if (pv.first->bb == to)
        addArg(pv.first, pv.second);
  }
  void br(Block* b, Block* to) {
    Inst* j = make(b, Op::Br, IT_VOID);
    j->tgt[0] = to;
    edge(b, to);
  }
  void condbr(Block* b, Inst* c, Block* t, Block* e) {
    Inst* j = make(b, Op::CondBr, IT_VOID, c);
    j->tgt[0] = t;
    j->tgt[1] = e;
    edge(b, t);
    edge(b, e);
  }

  // 3+ cases all targeting one non-default block within wordBits -> bit test
  bool bitTest(const Vec<Cluster>& r, u32 i, u32 j, u64 n) const {
    if (n < 3 || j <= i || (u64)r[j].hi - (u64)r[i].lo >= M.wordBits)
      return false;
    Block* t = r[i].to;
    if (!t || t == def)
      return false;
    for (u32 q = i + 1; q <= j; q++)
      if (r[q].to != t)
        return false;
    return true;
  }
  // ranges i..j with n cases are a table: enough of them, densely (-Os/-Oz: denser)
  bool table(const Vec<Cluster>& r, u32 i, u32 j, u64 n) const {
    u32 minT = M.size ? 6 : MIN_TABLE, dens = M.size >= 2 ? 60 : M.size ? 50
                                                                        : DENSITY;
    u64 span = (u64)r[j].hi - (u64)r[i].lo;  // exact: hi >= lo
    return n >= minT && span < (u64)1 << 31 && (span + 1) * dens <= n * 100;
  }
  // the fewest clusters for the ranges: minimal partitions of each suffix
  void cluster() {
    u32 m = ranges.n;
    Vec<u32> best, end;
    best.resize(m + 1);
    end.resize(m + 1);
    for (u32 i = m; i-- > 0;) {
      best[i] = 1 + best[i + 1];
      end[i] = i;
      u64 n = ((u64)ranges[i].hi - (u64)ranges[i].lo) + 1;
      for (u32 j = i + 1; j < m; j++) {
        n += ((u64)ranges[j].hi - (u64)ranges[j].lo) + 1;
        if ((bitTest(ranges, i, j, n) || table(ranges, i, j, n)) && 1 + best[j + 1] < best[i]) {
          best[i] = 1 + best[j + 1];
          end[i] = j;
        }
      }
    }
    for (u32 i = 0; i < m; i = end[i] + 1) {
      if (end[i] == i) {
        cls.push(ranges[i]);
        continue;
      }
      cls.push(Cluster{ranges[i].lo, ranges[end[i]].hi, nullptr, i, end[i]});
    }
  }

  // pure block: only dead insts, Const, DbgValue, Phi, and its terminator
  static bool pureBlock(Block* b) {
    Inst* t = b->term();
    if (!t)
      return false;
    for (Inst* i : b->insts)
      if (!i->dead && i != t && i->op != Op::Const && i->op != Op::DbgValue && i->op != Op::Phi)
        return false;
    return true;
  }
  static bool retConst(Block* b, i64& val) {
    if (!pureBlock(b))
      return false;
    Inst* t = b->term();
    if (t->op != Op::Ret || t->imm || t->args.n != 1 || t->args[0]->op != Op::Const || t->args[0]->ty != IT_W)
      return false;
    val = t->args[0]->imm;
    return true;
  }
  // constant values block T supplies to each live phi of join block J
  bool joinConsts(Block* T, Block* J, const Vec<Inst*>& phis, Vec<i64>& out) {
    out.clear();
    if (T == J) {
      for (Inst* p : phis) {
        Inst* v = nullptr;
        for (auto& pv : phiVals)
          if (pv.first == p) {
            v = pv.second;
            break;
          }
        if (!v || v->op != Op::Const || v->ty != IT_W)
          return false;
        out.push(v->imm);
      }
      return true;
    }
    if (!pureBlock(T))
      return false;
    Inst* t = T->term();
    if (t->op != Op::Br || t->tgt[0] != J)
      return false;
    u32 pk = J->preds.n;
    for (u32 i = 0; i < J->preds.n; i++)
      if (J->preds[i] == T) {
        pk = i;
        break;
      }
    if (pk == J->preds.n)
      return false;
    for (Inst* p : phis) {
      Inst* v = p->args[pk];
      if (!v || v->op != Op::Const || v->ty != IT_W)
        return false;
      out.push(v->imm);
    }
    return true;
  }
  // emit a compact .rodata table for vals[0..span-1] and load table[idx] in to
  Inst* emitValueLoad(Block* to, Inst* idx, const Vec<i64>& vals) {
    u32 W = M.wordBits;
    bool u8ok = true, s8ok = true, u16ok = true, s16ok = true, u32ok = true, s32ok = true;
    for (i64 raw : vals) {
      i64 v = canonW(raw, W);
      u64 u = (u64)v;
      u8ok &= u <= 0xffull;
      s8ok &= v >= -128 && v <= 127;
      u16ok &= u <= 0xffffull;
      s16ok &= v >= -32768 && v <= 32767;
      u32ok &= u <= 0xffffffffull;
      s32ok &= v >= INT32_MIN && v <= INT32_MAX;
    }
    u32 elemSize = 8;
    bool isSigned = false;
    if (u8ok) {
      elemSize = 1;
      isSigned = false;
    } else if (s8ok) {
      elemSize = 1;
      isSigned = true;
    } else if (W <= 16) {
      elemSize = 2;
      isSigned = false;
    } else if (u16ok) {
      elemSize = 2;
      isSigned = false;
    } else if (s16ok) {
      elemSize = 2;
      isSigned = true;
    } else if (W <= 32) {
      elemSize = 4;
      isSigned = false;
    } else if (u32ok) {
      elemSize = 4;
      isSigned = false;
    } else if (s32ok) {
      elemSize = 4;
      isSigned = true;
    }
    u32 gi = M.globals.n;
    Global& g = M.globals.add();
    g.name = strtab.intern(".Lswt." + std::to_string(gi));
    g.sect = Global::RODATA;
    g.align = elemSize;
    for (i64 raw : vals) {
      u64 u = (u64)canonW(raw, W);
      for (u32 k = 0; k < elemSize; k++) {
        u32 sh = (M.bigEndian ? elemSize - 1 - k : k) * 8;
        g.data.push((u8)(u >> sh));
      }
    }
    g.size = g.data.n;
    Inst* off = idx;
    if (elemSize > 1)
      off = make(to, Op::Shl, IT_W, idx, k(to, elemSize == 2 ? 1 : elemSize == 4 ? 2
                                                                                 : 3));
    Inst* tab = make(to, Op::Global, IT_W);
    tab->imm = gi;
    Inst* addr = make(to, Op::Add, IT_W, tab, off);
    Inst* ld = make(to, Op::Load, IT_W, addr);
    ld->size = (u8)elemSize;
    ld->sign = isSigned;
    return ld;
  }
  // lower dense constant-result switch cluster to .rodata value table(s)
  bool valueTable(Block* to, const Cluster& c, Inst* idx) {
    if (!M.level)
      return false;
    u64 span64 = (u64)c.hi - (u64)c.lo + 1;
    if (span64 < MIN_TABLE || span64 > MAX_VALTAB)
      return false;
    u32 span = (u32)span64;
    bool hasGaps = false;
    {
      u64 covered = 0;
      for (u32 r = c.first; r <= c.last; r++)
        covered += ((u64)ranges[r].hi - (u64)ranges[r].lo) + 1;
      hasGaps = covered < span64;
    }
    // Case A: every case block (and def if gaps exist) returns an IT_W constant
    if (f->retTy == IT_W && !f->sret) {
      i64 defVal = 0;
      bool ok = !hasGaps || retConst(def, defVal);
      Vec<i64> rvals;
      for (u32 r = c.first; ok && r <= c.last; r++) {
        i64 rv = 0;
        if (!retConst(ranges[r].to, rv))
          ok = false;
        else
          rvals.push(rv);
      }
      if (ok) {
        Vec<i64> vals;
        vals.resize(span);
        u32 r = c.first;
        for (u32 i = 0; i < span; i++) {
          i64 x = c.lo + (i64)i;
          while (ranges[r].hi < x)
            r++;
          vals[i] = ranges[r].lo <= x ? rvals[r - c.first] : defVal;
        }
        Inst* ld = emitValueLoad(to, idx, vals);
        make(to, Op::Ret, IT_VOID, ld);
        return true;
      }
    }
    // Case B: every case block jumps to the same join block J, feeding IT_W constants to J's phis
    Block* J = nullptr;
    for (u32 r = c.first; r <= c.last; r++) {
      Block* T = ranges[r].to;
      if (pureBlock(T) && T->term()->op == Op::Br) {
        J = T->term()->tgt[0];
        break;
      }
    }
    if (!J)
      return false;
    Vec<Inst*> phis;
    for (Inst* p : J->insts)
      if (!p->dead && p->op == Op::Phi) {
        if (p->ty != IT_W)
          return false;
        phis.push(p);
      }
    if (!phis.n || phis.n > 2)
      return false;
    Vec<i64> defVals;
    if (hasGaps && !joinConsts(def, J, phis, defVals))
      return false;
    u32 nr = c.last - c.first + 1;
    Vec<i64> rvals, tmp;
    rvals.resize(nr * phis.n);
    for (u32 r = c.first; r <= c.last; r++) {
      if (!joinConsts(ranges[r].to, J, phis, tmp))
        return false;
      for (u32 m = 0; m < phis.n; m++)
        rvals[(r - c.first) * phis.n + m] = tmp[m];
    }
    Vec<Inst*> loads;
    Vec<i64> vals;
    vals.resize(span);
    for (u32 m = 0; m < phis.n; m++) {
      u32 r = c.first;
      for (u32 i = 0; i < span; i++) {
        i64 x = c.lo + (i64)i;
        while (ranges[r].hi < x)
          r++;
        vals[i] = ranges[r].lo <= x ? rvals[(r - c.first) * phis.n + m] : defVals[m];
      }
      loads.push(emitValueLoad(to, idx, vals));
    }
    Inst* j = make(to, Op::Br, IT_VOID);
    j->tgt[0] = J;
    to->succs.push(J);
    J->preds.push(to);
    for (u32 m = 0; m < phis.n; m++)
      addArg(phis[m], loads[m]);
    return true;
  }

  // b branches to cluster c's targets, v known within [lo, hi]
  void leaf(Block* b, const Cluster& c, i64 lo, i64 hi) {
    bool below = lo<c.lo, above = hi> c.hi;
    Block* to = c.to;
    if (!to)
      to = below || above ? block() : b;
    // v - c.lo: the range check's and the table's index
    Inst* d = nullptr;
    if (below || above) {
      Inst* x;
      if (c.lo == c.hi)
        x = make(b, Op::Eq, IT_W, v, k(b, c.lo));
      else if (!below)
        x = make(b, Op::LeS, IT_W, v, k(b, c.hi));
      else if (!above)
        x = make(b, Op::LeS, IT_W, k(b, c.lo), v);
      else
        x = make(b, Op::LeU, IT_W, d = offset(b, c.lo), k(b, (i64)((u64)c.hi - (u64)c.lo)));
      condbr(b, x, to, def);
    } else if (c.to) {
      br(b, to);
    }
    if (c.to)
      return;
    Inst* idx = d ? d : offset(to, c.lo);
    if ((u64)c.hi - (u64)c.lo < M.wordBits) {
      Block* t = ranges[c.first].to;
      bool single = t && t != def;
      for (u32 r = c.first + 1; single && r <= c.last; r++)
        single = ranges[r].to == t;
      if (single) {
        u64 mask = 0;
        for (u32 r = c.first; r <= c.last; r++)
          for (i64 x = ranges[r].lo;; x++) {
            mask |= 1ull << ((u64)x - (u64)c.lo);
            if (x == ranges[r].hi)
              break;
          }
        Inst* bit = make(to, Op::And, IT_W, make(to, Op::ShrL, IT_W, k(to, (i64)mask), idx), k(to, 1));
        condbr(to, bit, t, def);
        return;
      }
    }
    if (valueTable(to, c, idx))
      return;
    // the table's index is v - lo, every entry a case's target or the default
    make(to, Op::JumpTable, IT_VOID, idx);
    u32 r = c.first;
    for (i64 x = c.lo;; x++) {
      while (ranges[r].hi < x)
        r++;
      edge(to, ranges[r].lo <= x ? ranges[r].to : def);
      if (x == c.hi)
        break;
    }
  }
  // clusters i..j, v within [lo, hi]: split at the middle one
  void tree(Block* b, u32 i, u32 j, i64 lo, i64 hi) {
    if (i == j) {
      leaf(b, cls[i], lo, hi);
      return;
    }
    u32 mid = (i + j + 1) / 2;
    i64 pivot = cls[mid].lo;
    Block *l = block(), *r = block();
    condbr(b, make(b, Op::LtS, IT_W, v, k(b, pivot)), l, r);
    tree(l, i, mid - 1, lo, pivot - 1);
    tree(r, mid, j, pivot, hi);
  }

  void run(Block* b, Inst* t) {
    v = t->args[0];
    def = b->succs[0];
    loc = t->loc;
    ranges.clear();
    cls.clear();
    made.clear();
    phiVals.clear();
    for (u32 x = 1; x < t->args.n; x++) {
      if (t->args[x]->op != Op::Const)
        fatal("internal: switch case operand is not Const");
      if (b->succs[x] != def)
        ranges.push(Cluster{t->args[x]->imm, t->args[x]->imm, b->succs[x], 0, 0});
    }
    msort(ranges, [](const Cluster& a, const Cluster& c) { return a.lo < c.lo; });
    u32 n = 0;
    for (Cluster& c : ranges)
      if (n && ranges[n - 1].to == c.to && (u64)ranges[n - 1].hi + 1 == (u64)c.lo)
        ranges[n - 1].hi = c.hi;
      else
        ranges[n++] = c;
    ranges.resize(n);
    // the edges from b go, their phi values come again on the new ones
    Vec<Block*> ss;
    for (Block* s : b->succs) {
      bool seen = false;
      for (Block* x : ss)
        seen |= x == s;
      if (seen)
        continue;
      ss.push(s);
      u32 pk = 0;
      while (s->preds[pk] != b)
        pk++;
      for (Inst* p : s->insts)
        if (!p->dead && p->op == Op::Phi)
          phiVals.push(std::make_pair(p, p->args[pk]));
    }
    for (Block* s : ss)
      while (true) {
        bool any = false;
        for (Block* p : s->preds)
          any |= p == b;
        if (!any)
          break;
        removeEdge(f, b, s);
      }
    for (Inst* a : t->args)
      removeUser(a, t);
    t->args.clear();
    t->dead = true;
    irEpoch++;
    b->insts.pop();
    i64 lo = canonW((i64)(1ull << (M.wordBits - 1)), M.wordBits), hi = canonW((i64)((1ull << (M.wordBits - 1)) - 1), M.wordBits);
    if (!ranges.n)
      br(b, def);
    else {
      cluster();
      tree(b, 0, cls.n - 1, lo, hi);
    }
    // the new blocks follow b
    u32 at = 0;
    while (f->blocks[at] != b)
      at++;
    for (u32 x = 0; x < made.n; x++)
      f->blocks.insert(at + 1 + x, made[x]);
    f->cfgEpoch++;
  }
};

}  // namespace

void lowerSwitches(IRModule& m, IRFunc* f) {
  Lower l(m, f);
  Vec<Block*> blocks;
  for (Block* b : f->blocks)
    blocks.push(b);
  for (Block* b : blocks) {
    Inst* t = b->term();
    if (t && t->op == Op::Switch)
      l.run(b, t);
  }
  for (u32 x = 0; x < f->blocks.n; x++)
    f->blocks[x]->id = x;
}
