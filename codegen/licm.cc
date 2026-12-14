// rivr - machine loop-invariant code motion
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Constants and addresses selection materializes at each use move out of
// loops (LLVM's MachineLICM; Click, PLDI 1995): per natural loop, innermost
// first, what Target::invariant accepts with invariant operands moves from
// the blocks each iteration runs to the preheader, a vreg with all its
// definitions (chains like lui, addiw, slli) in one block when no value of
// it enters the loop, within the loop's register pressure. Equal moved
// chains merge. Chains of several instructions (Target::rematCost) also
// move out of blocks not run each iteration and keep a callee-saved register.
// Then equal chains merge across the function (Licm::cse).
#include "codegen/cfg.h"
#include "codegen/target.h"

namespace {

// a vreg: definitions in the function and in the loop, their block and the
// last place there, reads in the loop and by moved code, representative;
// moved definitions seen and the last one (value numbering)
struct VReg {
  u32 ndef, nIn, blk, last, reads, mreads, canon, seen, at, cost;
  bool used, ok, mark, touched;
};

const u32 NO = UINT32_MAX;

struct LicmScratch {
  struct Scope {
    u32 b, ents, keys;
    bool exit;
  };
  struct Ent {
    u64 h;
    u32 vreg, off, nwords;
    i32 next;
  };
  Vec<i32> idom, place;
  Vec<u32> domIn, domOut;
  Vec<Vec<u32>> preds;
  Vec<u32> us, ds, touched;
  Vec<VReg> v;
  Vec<u8> in;
  Vec<u64> liveIn, live, inLoop, gen, kill;
  Vec<std::pair<u32, u32>> cand;
  Vec<u32> order;
  Vec<u32> nd, blk, first, last, cost, depth;
  Vec<u8> bad, rd, drop, preUse;
  Vec<i32> firstKid, nextSib, heads;
  Vec<Ent> ents;
  Vec<u64> keys, kx;
  Vec<Scope> stack;

  RIVR_NOINLINE void trimScratch() {
    trimNestedVecRaw(preds.raw(), sizeof(u32), 64, 4096);
    static constexpr TrimSlot slots[] = {
        TRIM_SLOT(LicmScratch, idom),
        TRIM_SLOT(LicmScratch, place),
        TRIM_SLOT(LicmScratch, domIn),
        TRIM_SLOT(LicmScratch, domOut),
        TRIM_SLOT(LicmScratch, us),
        TRIM_SLOT(LicmScratch, ds),
        TRIM_SLOT(LicmScratch, touched),
        TRIM_SLOT(LicmScratch, v),
        TRIM_SLOT(LicmScratch, in),
        TRIM_SLOT(LicmScratch, liveIn),
        TRIM_SLOT(LicmScratch, live),
        TRIM_SLOT(LicmScratch, inLoop),
        TRIM_SLOT(LicmScratch, gen),
        TRIM_SLOT(LicmScratch, kill),
        TRIM_SLOT(LicmScratch, cand),
        TRIM_SLOT(LicmScratch, order),
        TRIM_SLOT(LicmScratch, nd),
        TRIM_SLOT(LicmScratch, blk),
        TRIM_SLOT(LicmScratch, first),
        TRIM_SLOT(LicmScratch, last),
        TRIM_SLOT(LicmScratch, cost),
        TRIM_SLOT(LicmScratch, depth),
        TRIM_SLOT(LicmScratch, bad),
        TRIM_SLOT(LicmScratch, rd),
        TRIM_SLOT(LicmScratch, drop),
        TRIM_SLOT(LicmScratch, preUse),
        TRIM_SLOT(LicmScratch, firstKid),
        TRIM_SLOT(LicmScratch, nextSib),
        TRIM_SLOT(LicmScratch, heads),
        TRIM_SLOT(LicmScratch, ents),
        TRIM_SLOT(LicmScratch, keys),
        TRIM_SLOT(LicmScratch, kx),
        TRIM_SLOT(LicmScratch, stack),
    };
    trimVecTable(this, slots, countof(slots));
  }
};

struct Licm {
  using Scope = LicmScratch::Scope;
  using Ent = LicmScratch::Ent;
  MFunc& f;
  Target& T;
  LicmScratch& sc;
  u32 nb, nv, W;
  Vec<i32>& idom;
  Vec<i32>& place;
  Vec<u32>& domIn;
  Vec<u32>& domOut;
  Vec<Vec<u32>>& preds;
  Vec<u32>& us;
  Vec<u32>& ds;
  Vec<u32>& touched;
  bool clob = false, calls = false, hoisted = false, hasLoops = false;
  RegSet defd;
  Vec<VReg>& v;
  Vec<u8>& in;
  Vec<u64>& liveIn;
  Vec<u64>& live;
  Vec<u64>& inLoop;
  Vec<u64>& gen;
  Vec<u64>& kill;
  Vec<std::pair<u32, u32>>& cand;

  Licm(MFunc& fn, Target& t, LicmScratch& s)
      : f(fn), T(t), sc(s), nb(fn.blocks.n), nv(fn.nvregs - VREG0), W((nv + 63) / 64), idom(s.idom), place(s.place),
        domIn(s.domIn), domOut(s.domOut), preds(s.preds), us(s.us), ds(s.ds), touched(s.touched), v(s.v), in(s.in),
        liveIn(s.liveIn), live(s.live), inLoop(s.inLoop), gen(s.gen), kill(s.kill), cand(s.cand) {
    idom.clear();
    liveIn.clear();
  }

  RIVR_NOINLINE void ops(const MInst& m) {
    us.clear();
    ds.clear();
    instOperands(T, f, m, us, ds, clob);
  }
  MInst& at(u32 c) { return f.blocks[cand[c].first].insts[cand[c].second]; }
  // one-instruction chains of the same operation, operands and class
  RIVR_NOINLINE bool sameOne(const MInst& a, const MInst& b) {
    bool eq = a.op == b.op && a.nd == 1 && b.nd == 1 && a.nu == b.nu && a.imm == b.imm && a.sym == b.sym && a.aux == b.aux &&
              a.flags == b.flags && a.base == b.base && a.index == b.index && a.shift == b.shift && a.msize == b.msize &&
              f.vclass[a.r[0] - VREG0] == f.vclass[b.r[0] - VREG0];
    for (u32 j = 0; eq && j < a.nu; j++)
      eq = a.r[1 + j] == b.r[1 + j] && a.r[1 + j] != a.r[0] && b.r[1 + j] != b.r[0];
    return eq;
  }
  RIVR_NOINLINE bool self(u32 r) {
    for (u32 d : ds)
      if (d == r)
        return true;
    return false;
  }
  u32 rep(u32 r) { return isVreg(r) ? v[r - VREG0].canon : r; }
  VReg& touch(u32 r) {
    if (!v[r - VREG0].touched)
      touched.push(r - VREG0);
    v[r - VREG0].touched = true;
    return v[r - VREG0];
  }

  // walks block b back from the vregs live at its end to its start (live);
  // most: the most live at once, per class, of the vregs in count if given
  RIVR_NOINLINE void walk(u32 b, u32* most, const Vec<u64>* count = nullptr) {
    live.fill(0);
    u32 cnt[RC_COUNT] = {};
    auto set = [&](u32 x, bool on) {
      if ((live[x >> 6] >> (x & 63) & 1) != on) {
        live[x >> 6] ^= 1ull << (x & 63);
        if (!count || (*count)[x >> 6] >> (x & 63) & 1)
          cnt[f.vclass[x]] += on ? 1 : -1;
      }
    };
    for (u32 s : f.blocks[b].succs)
      for (u32 w = 0; w < W; w++)
        for (u64 x = liveIn[s * W + w]; x; x &= x - 1)
          set(w * 64 + __builtin_ctzll(x), true);
    Vec<MInst>& is = f.blocks[b].insts;
    for (u32 k = is.n; k-- > 0;) {
      if (is[k].flags & MF_DBG)
        continue;
      ops(is[k]);
      if (!(is[k].flags & (MF_VOL | MF_SIDE | MF_HERE)) && is[k].op != OP_ASM && !clob && ds.n &&
          T.symKind(is[k].op) != SYM_BLOCK) {
        bool allDead = true;
        for (u32 d : ds)
          if (!isVreg(d) || (live[(d - VREG0) >> 6] >> ((d - VREG0) & 63) & 1)) {
            allDead = false;
            break;
          }
        if (allDead)
          continue;
      }
      for (u32 d : ds)
        if (isVreg(d))
          set(d - VREG0, false);
      for (u32 u : us)
        if (isVreg(u))
          set(u - VREG0, true);
      for (u32 c = 0; c < RC_COUNT; c++)
        most[c] = cnt[c] > most[c] ? cnt[c] : most[c];
    }
  }

  // in dominance order: a candidate whose operands are not invariant, or
  // one of whose vregs stays, keeps its vregs in the loop
  RIVR_NOINLINE void prune() {
    for (u32 c = 0; c < cand.n; c++) {
      ops(at(c));
      bool good = true;
      for (u32 d : ds)
        good &= v[d - VREG0].ok;
      for (u32 u : us)
        if (!isVreg(u))
          good &= !T.ri.allocatable.has(u) && !defd.has(u) && !(calls && T.ri.callerSaved.has(u));
        else if (v[u - VREG0].nIn)
          good &= v[u - VREG0].ok;
      for (u32 d : ds)
        v[d - VREG0].ok &= good;
    }
  }

  // loop body (its blocks marked in in, the header first) to the preheader:
  // the only predecessor outside, ending in a jump to the header
  RIVR_NOINLINE void hoist(Vec<u32>& body) {
    u32 h = body[0];
    i32 P = -1, jt;
    for (u32 p : preds[h])
      if (!in[p])
        P = P == -1 || P == (i32)p ? (i32)p : -2;
    if (P < 0 || f.blocks[P].succs.n != 1)
      return;
    Vec<MInst>& pi = f.blocks[P].insts;
    for (jt = (i32)pi.n - 1; jt >= 0 && (pi[jt].flags & MF_DBG);)
      jt--;
    if (jt < 0 || pi[jt].op == OP_TABLE || pi[jt].op == OP_ASM || T.symKind(pi[jt].op) != SYM_BLOCK || pi[jt].sym != h)
      return;
    msort(body, [&](u32 a, u32 b) { return place[a] < place[b]; });
    // the loop's definitions and reads, none between those of a chain;
    // candidates in the blocks each iteration runs (dominating the latches)
    defd = RegSet();
    calls = false;
    touched.clear();
    cand.clear();
    for (u32 b : body) {
      bool every = true;
      for (u32 p : preds[h])
        every &= !in[p] || blockDominates(domIn, domOut, b, p);
      Vec<MInst>& is = f.blocks[b].insts;
      for (u32 k = 0; k < is.n; k++) {
        if (is[k].flags & MF_DBG)
          continue;
        ops(is[k]);
        calls |= clob;
        bool c = (every || T.rematCost(is[k]) > 1) && !(is[k].flags & (MF_VOL | MF_HERE)) && !is[k].pred && !clob && ds.n && T.invariant(is[k]);
        for (u32 u : us)
          if (isVreg(u) && !self(u)) {
            VReg& x = touch(u);
            x.reads++;
            x.mark |= x.nIn && x.blk == b;
          }
        for (u32 d : ds) {
          c &= isVreg(d);
          if (!isVreg(d)) {
            defd.set(d);
            continue;
          }
          VReg& x = touch(d);
          x.ok = x.nIn++ ? x.ok && x.blk == b && !x.mark : true;
          x.blk = b;
          x.last = k;
          x.cost += T.rematCost(is[k]);
        }
        if (c)
          cand.push(std::make_pair(b, k));
        for (u32 d : ds)
          if (!c && isVreg(d))
            v[d - VREG0].ok = false;
      }
    }
    // a vreg moves when all its definitions are here and no value enters
    for (u32 r : touched)
      v[r].ok &= v[r].nIn == v[r].ndef && !(liveIn[h * W + (r >> 6)] >> (r & 63) & 1);
    auto resetTouched = [&]() {
      for (u32 r : touched)
        v[r].nIn = v[r].reads = v[r].mreads = v[r].cost = v[r].ok = v[r].mark = v[r].touched = 0;
    };
    auto anyOk = [&]() {
      for (u32 r : touched)
        if (v[r].ok)
          return true;
      return false;
    };
    prune();
    if (!anyOk()) {
      resetTouched();
      return;
    }
    // readers first, so an operand only moved code reads holds no register
    // in the loop; one instruction beside calls saves less than the
    // callee-saved register it would take. The pressure counts the vregs the
    // loop reads or writes: those live through it unused spill around it
    // cheaply (LLVM MachineLICM's InitRegPressure)
    u32 most[RC_COUNT] = {}, room[RC_COUNT] = {};
    inLoop.assign(W, 0);
    for (u32 r : touched)
      inLoop[r >> 6] |= 1ull << (r & 63);
    for (u32 b : body)
      walk(b, most, &inLoop);
    for (u32 c = 0; c < RC_COUNT; c++)
      for (u32 r : f.order[c].n ? f.order[c] : T.ri.order[c])
        room[c] += !calls || !(T.ri.callerSaved.has(r) || (c == RC_VEC && T.ri.vecClobbered.has(r)));
    // and the scratch registers the allocator takes while nothing spills
    for (u32 c = 0; c < RC_COUNT; c++)
      for (u32 k = 0; k < countof(T.ri.scratch[c]) && T.ri.scratch[c][0] != T.ri.scratch[c][1]; k++) {
        u32 r = T.ri.scratch[c][k];
        room[c] += (T.ri.scratchFree[c] >> k & 1) && (!calls || !(T.ri.callerSaved.has(r) || (c == RC_VEC && T.ri.vecClobbered.has(r))));
      }
    // a one-instruction chain equal to a held one merges into it: no register
    Vec<u32> kept;
    for (u32 c = cand.n; c-- > 0;) {
      ops(at(c));
      bool all = true;
      for (u32 d : ds) {
        VReg& x = v[d - VREG0];
        if (x.ok && x.last == cand[c].second) {
          bool held = x.reads > x.mreads, dup = false;
          u8 cl = f.vclass[d - VREG0];
          for (u32 k : kept)
            dup |= x.nIn == 1 && sameOne(at(c), at(k));
          // an operand from before the loop that only moved code reads then
          // leaves its register to the result
          bool frees = false;
          for (u32 u : us)
            if (isVreg(u) && !self(u) && f.vclass[u - VREG0] == cl && !v[u - VREG0].nIn) {
              u32 n = 0;
              for (u32 w : us)
                n += w == u;
              frees |= v[u - VREG0].reads == v[u - VREG0].mreads + n;
            }
          x.ok = dup || (!(x.cost < 2 && calls && held) && (!held || frees || most[cl] < room[cl]));
          most[cl] += x.ok && held && !dup && !frees;
          if (x.ok && held && !dup && x.nIn == 1)
            kept.push(c);
        }
        all &= x.ok;
      }
      for (u32 u : us)
        if (all && isVreg(u) && !self(u))
          v[u - VREG0].mreads++;
    }
    prune();
    if (!anyOk()) {
      resetTouched();
      return;
    }
    // out of the blocks in dominance order; a moved value read in the loop
    // is live all over it
    Vec<MInst> moved;
    for (u32 b : body) {
      Vec<MInst>& is = f.blocks[b].insts;
      u32 w = 0;
      for (u32 k = 0; k < is.n; k++) {
        bool go = !(is[k].flags & MF_DBG);
        if (go)
          ops(is[k]);
        go &= ds.n != 0;
        for (u32 d : ds)
          go &= isVreg(d) && v[d - VREG0].ok;
        if (!go) {
          is[w++] = is[k];
          continue;
        }
        moved.push(is[k]);
        for (u32 d : ds)
          for (u32 l : body)
            liveIn[l * W + ((d - VREG0) >> 6)] |= (u64)(v[d - VREG0].reads > v[d - VREG0].mreads) << ((d - VREG0) & 63);
      }
      is.resize(w);
    }
    resetTouched();
    if (!moved.n)
      return;
    hoisted = true;
    bool merged = number(moved);
    if (merged)
      for (u32 b = 0; b < f.blocks.n; b++)
        for (u32 w = 0; w < W; w++) {
          u64 m = liveIn[b * W + w];
          while (m) {
            u32 bit = (u32)__builtin_ctzll(m);
            m &= m - 1;
            u32 r = w * 64 + bit, k = rep(r + VREG0) - VREG0;
            if (k != r) {
              liveIn[b * W + w] &= ~(1ull << bit);
              liveIn[b * W + (k >> 6)] |= 1ull << (k & 63);
            }
          }
        }
    // before the preheader's jump, at its source position
    for (MInst& m : moved) {
      m.line = pi[jt].line;
      m.file = pi[jt].file;
      m.site = pi[jt].site;
      pi.insert(jt++, m);
    }
    if (merged)
      for (MBlock& mb : f.blocks)
        for (MInst& m : mb.insts)
          for (u32 j = 0; j < MI_OPS; j++)
            if (m.flags & MF_DBG ? j < dbgPieces(m) && dbgKind(m, j) == DK_REG : j >= m.nd && j < (u32)m.nd + m.nu)
              m.r[j] = rep(m.r[j]);
  }

  // an instruction of a chain as numbers: its operands' representatives,
  // the chain's own vreg as ~0
  static constexpr u32 KEY_FIELDS = 4, KEY_WORDS = KEY_FIELDS + MI_OPS - 1;
  RIVR_NOINLINE void key(const MInst& m, u64* k) {
    u32 x = m.r[0] - VREG0;
    k[0] = m.op | (u64)m.nd << 16 | (u64)m.nu << 20 | (u64)m.flags << 24 | (u64)m.base << 32 | (u64)m.index << 40 |
           (u64)m.shift << 48;
    k[1] = (u64)m.imm;
    k[2] = m.sym | (u64)m.aux << 32;
    k[3] = m.msize | (u64)f.vclass[x] << 8 | (u64)(x < f.vsub.n ? f.vsub[x] : 0) << 16;
    for (u32 j = 0; j < MI_OPS - 1; j++)
      k[KEY_FIELDS + j] = j >= m.nu ? 0 : m.r[m.nd + j] == m.r[0] ? ~0ull
                                                                  : rep(m.r[m.nd + j]);
  }

  // value numbering: a moved chain (the definitions of a vreg, besides
  // scratch vregs nothing reads) equal to an earlier one gives way to it
  RIVR_NOINLINE bool number(Vec<MInst>& moved) {
    Vec<u32> prev;  // a chain's previous definition
    Vec<u64> keys;
    Vec<u8> drop;
    prev.resize(moved.n);
    keys.resize(moved.n * KEY_WORDS);
    drop.resize(moved.n);
    struct Ent {
      u64 h;
      u32 idx;
      i32 next;
    };
    u32 nbuk = 16;
    while (nbuk < moved.n * 2)
      nbuk *= 2;
    u32 mask = nbuk - 1;
    Vec<i32> heads;
    heads.assign(nbuk, -1);
    Vec<Ent> ents;
    bool any = false;
    for (u32 i = 0; i < moved.n; i++) {
      VReg& x = v[moved[i].r[0] - VREG0];
      prev[i] = x.seen++ ? x.at : NO;
      x.at = i;
      key(moved[i], &keys[KEY_WORDS * i]);
      for (u32 d = 1; d < moved[i].nd; d++)
        x.mark |= !isVreg(moved[i].r[d]) || v[moved[i].r[d] - VREG0].used;
      bool eq = false;
      if (x.seen == x.ndef && !x.mark) {
        u64 h = 0x9E3779B97F4A7C15ull;
        for (u32 a = i; a != NO; a = prev[a])
          for (u32 t = 0; t < KEY_WORDS; t++)
            h = (h ^ keys[KEY_WORDS * a + t]) * 0x9E3779B97F4A7C15ull;
        for (i32 e = heads[h & mask]; e >= 0 && !eq; e = ents[e].next) {
          if (ents[e].h != h)
            continue;
          u32 a = i, b = ents[e].idx;
          for (eq = true; eq && a != NO && b != NO; a = prev[a], b = prev[b])
            for (u32 t = 0; t < KEY_WORDS; t++)
              eq &= keys[KEY_WORDS * a + t] == keys[KEY_WORDS * b + t];
          eq &= a == b;
          if (eq)
            x.canon = moved[ents[e].idx].r[0];
        }
        if (!eq) {
          ents.push(Ent{h, i, heads[h & mask]});
          heads[h & mask] = (i32)ents.n - 1;
        }
      }
      for (u32 a = i; eq && a != NO; a = prev[a])
        drop[a] = 1;
      any |= eq;
    }
    u32 w = 0;
    for (u32 i = 0; i < moved.n; i++) {
      v[moved[i].r[0] - VREG0].seen = v[moved[i].r[0] - VREG0].mark = 0;
      if (!drop[i])
        moved[w++] = moved[i];
    }
    moved.resize(w);
    return any;
  }

  // dominator-based value numbering of chains (Briggs, Cooper and Simpson,
  // "Value Numbering", SPE 1997): a chain equal to one of a dominating block
  // (or earlier in its own) goes, its readers take that one's vreg
  RIVR_NOINLINE void cse() {
    if (!nv)
      return;
    bool single = nb == 1 && !f.blocks[0].succs.n;
    defd = RegSet();
    calls = false;
    v.resize(nv);
    for (u32 x = 0; x < nv; x++)
      v[x].canon = x + VREG0;
    // per vreg: its definitions, in one block without a read between them
    // and all invariant (else bad), their cost
    Vec<u32>& nd = sc.nd;
    Vec<u32>& blk = sc.blk;
    Vec<u32>& first = sc.first;
    Vec<u32>& last = sc.last;
    Vec<u32>& cost = sc.cost;
    Vec<u8>& bad = sc.bad;
    Vec<u8>& rd = sc.rd;
    Vec<u8>& drop = sc.drop;
    Vec<u8>& preUse = sc.preUse;
    for (Vec<u32>* a : {&nd, &blk, &first, &last, &cost}) {
      a->resize(nv);
      a->fill(0);
    }
    for (Vec<u8>* a : {&bad, &rd, &drop}) {
      a->resize(nv);
      a->fill(0);
    }
    if (single)
      preUse.assign(nv, 0);
    bool needLive = !single && (!liveIn.n || hoisted);
    if (needLive) {
      gen.assign(nb * W, 0);
      kill.assign(nb * W, 0);
    }
    for (u32 b = 0; b < nb; b++) {
      u64 *g = needLive ? gen.p + b * W : nullptr, *ki = needLive ? kill.p + b * W : nullptr;
      Vec<MInst>& is = f.blocks[b].insts;
      for (u32 k = 0; k < is.n; k++) {
        if (is[k].flags & MF_DBG)
          continue;
        ops(is[k]);
        calls |= clob;
        bool inv = !(is[k].flags & (MF_VOL | MF_HERE)) && !is[k].pred && !clob && ds.n == 1 && T.invariant(is[k]);
        for (u32 u : us)
          if (isVreg(u)) {
            u32 x = u - VREG0;
            if (needLive && !(ki[x >> 6] >> (x & 63) & 1))
              g[x >> 6] |= 1ull << (x & 63);
            if (single && !nd[x])
              preUse[x] = 1;
            if (!self(u) && nd[x] && blk[x] == b)
              rd[x] = 1;
          }
        for (u32 d : ds) {
          if (!isVreg(d)) {
            defd.set(d);
            continue;
          }
          u32 x = d - VREG0;
          if (needLive)
            ki[x >> 6] |= 1ull << (x & 63);
          if (!nd[x]++) {
            blk[x] = b;
            first[x] = k;
          }
          bad[x] |= blk[x] != b || rd[x] || !inv;
          last[x] = k;
          cost[x] += T.rematCost(is[k]);
        }
      }
    }
    u32 nc = 0;
    for (u32 x = 0; x < nv; x++)
      nc += nd[x] && !bad[x];
    if (nc < 2)
      return;
    if (!single) {
      if (!idom.n)
        blockDominators(f, idom, &place);
      if (needLive)
        solveLiveness(f, W, gen, kill, liveIn);
    }
    auto liveAt = [&](u32 b, u32 x) -> u64 { return single ? preUse[x] : (liveIn[b * W + (x >> 6)] >> (x & 63) & 1); };
    // one value wherever read: defined once, or a chain, before its reads
    auto once = [&](u32 x) { return nd[x] && (nd[x] == 1 || !bad[x]) && !liveAt(blk[x], x) && !liveAt(0, x); };
    Vec<u32>& depth = sc.depth;
    bool useDepth = !single && (hasLoops || (nb == 1 && f.blocks[0].succs.n));
    if (useDepth)
      loopDepth(f, depth);
    Vec<i32>& firstKid = sc.firstKid;
    Vec<i32>& nextSib = sc.nextSib;
    if (!single) {
      firstKid.assign(nb, -1);
      nextSib.assign(nb, -1);
      for (u32 b = nb; b-- > 1;)
        if (idom[b] >= 0) {
          u32 p = (u32)idom[b];
          nextSib[b] = firstKid[p];
          firstKid[p] = (i32)b;
        }
    }
    // the scoped hash table: the chains (their vreg and keys) of the dominators
    u32 nbuk = 64;
    while (nbuk < nv * 2)
      nbuk *= 2;
    u32 mask = nbuk - 1;
    Vec<i32>& heads = sc.heads;
    heads.assign(nbuk, -1);
    Vec<Ent>& ents = sc.ents;
    Vec<u64>& keys = sc.keys;
    Vec<u64>& kx = sc.kx;
    Vec<Scope>& stack = sc.stack;
    ents.clear();
    keys.clear();
    stack.clear();
    stack.push(Scope{0, 0, 0, false});
    bool any = false;
    while (stack.n) {
      Scope s = stack.back();
      stack.pop();
      if (s.exit) {
        while (ents.n > s.ents) {
          Ent& e = ents.back();
          heads[e.h & mask] = e.next;
          ents.pop();
        }
        keys.resize(s.keys);
        continue;
      }
      stack.push(Scope{s.b, ents.n, keys.n, true});
      if (!single)
        for (i32 c = firstKid[s.b]; c >= 0; c = nextSib[c])
          stack.push(Scope{(u32)c, 0, 0, false});
      Vec<MInst>& is = f.blocks[s.b].insts;
      for (u32 k = 0; k < is.n; k++) {
        if (is[k].flags & MF_DBG || is[k].nd != 1 || !isVreg(is[k].r[0]))
          continue;
        u32 x = is[k].r[0] - VREG0;
        if (bad[x] || last[x] != k || !once(x))
          continue;
        // its operands hold one value: such vregs, registers nobody writes
        bool good = true;
        kx.clear();
        for (u32 j = first[x]; j <= k && good; j++) {
          if (is[j].flags & MF_DBG || is[j].r[0] != x + VREG0)
            continue;
          ops(is[j]);
          for (u32 u : us)
            if (!isVreg(u))
              good &= !T.ri.allocatable.has(u) && !defd.has(u) && !(calls && T.ri.callerSaved.has(u));
            else if (!self(u))
              good &= once(u - VREG0);
          kx.resize(kx.n + KEY_WORDS);
          key(is[j], &kx[kx.n - KEY_WORDS]);
        }
        if (!good)
          continue;
        // one live into the block already; else never into a deeper loop,
        // single instructions (the allocator rematerializes) within a block
        u64 h = 0x9E3779B97F4A7C15ull ^ kx.n;
        for (u64 w : kx)
          h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        u32 y = NO;
        for (i32 e = heads[h & mask]; e >= 0 && y == NO; e = ents[e].next) {
          if (ents[e].h != h || ents[e].nwords != kx.n)
            continue;
          bool eq = true;
          for (u32 i = 0; eq && i < kx.n; i++)
            eq = keys[ents[e].off + i] == kx[i];
          if (eq)
            y = ents[e].vreg;
        }
        bool near = y != NO && (!useDepth || depth[s.b] <= depth[blk[y]]) && (cost[x] > 1 || (blk[y] == s.b && nd[x] == 1 && T.remat(is[k])));
        if (y != NO && (near || liveAt(s.b, y))) {
          v[x].canon = y + VREG0;
          drop[x] = any = true;
          continue;
        }
        u32 off = keys.n;
        for (u64 w : kx)
          keys.push(w);
        ents.push(Ent{h, x, off, kx.n, heads[h & mask]});
        heads[h & mask] = (i32)ents.n - 1;
      }
    }
    if (!any)
      return;
    for (MBlock& mb : f.blocks) {
      u32 w = 0;
      for (u32 k = 0; k < mb.insts.n; k++) {
        MInst m = mb.insts[k];
        if (!(m.flags & MF_DBG) && m.nd == 1 && isVreg(m.r[0]) && drop[m.r[0] - VREG0])
          continue;
        for (u32 j = 0; j < MI_OPS; j++)
          if (m.flags & MF_DBG ? j < dbgPieces(m) && dbgKind(m, j) == DK_REG : j >= m.nd && j < (u32)m.nd + m.nu)
            m.r[j] = rep(m.r[j]);
        mb.insts[w++] = m;
      }
      mb.insts.resize(w);
    }
  }

  RIVR_NOINLINE void run() {
    if (!hasBackEdge(f)) {
      hasLoops = false;
      return;
    }
    blockDominators(f, idom, &place);
    blockDomTour(idom, domIn, domOut);
    Vec<Vec<u32>> loops;
    naturalLoops(f, idom, loops, &domIn, &domOut);
    hasLoops = loops.n != 0;
    if (!loops.n)
      return;
    blockPreds(f, preds);
    in.assign(nb, 0);
    v.assign(nv, VReg{});
    for (u32 x = 0; x < nv; x++)
      v[x].canon = x + VREG0;
    gen.assign(nb * W, 0);
    kill.assign(nb * W, 0);
    for (u32 b = 0; b < nb; b++) {
      u64 *g = gen.p + b * W, *ki = kill.p + b * W;
      for (MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        ops(m);
        for (u32 u : us)
          if (isVreg(u)) {
            u32 x = u - VREG0;
            v[x].used = true;
            if (!(ki[x >> 6] >> (x & 63) & 1))
              g[x >> 6] |= 1ull << (x & 63);
          }
        for (u32 d : ds)
          if (isVreg(d)) {
            u32 x = d - VREG0;
            v[x].ndef++;
            ki[x >> 6] |= 1ull << (x & 63);
          }
      }
    }
    solveLiveness(f, W, gen, kill, liveIn);
    live.resize(W);
    // innermost first: an inner loop's body is a part of the outer one's
    Vec<u32>& order = sc.order;
    order.clear();
    for (u32 k = 0; k < loops.n; k++)
      order.push(k);
    msort(order, [&](u32 a, u32 b) { return loops[a].n < loops[b].n; });
    for (u32 k : order) {
      for (u32 b : loops[k])
        in[b] = 1;
      hoist(loops[k]);
      for (u32 b : loops[k])
        in[b] = 0;
    }
  }
};

}  // namespace

void hoistInvariants(MFunc& f, Target& T) {
  static LicmScratch sc;
  Licm licm(f, T, sc);
  if (f.blocks.n > 1)
    licm.run();
  licm.cse();
  sc.trimScratch();
}
