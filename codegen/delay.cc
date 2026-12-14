// rivr - delay slot filling for the targets with delayed transfers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/emit.h"
#include "codegen/cfg.h"

// Delayed-branch scheduling after register allocation and branch layout
// (Gross and Hennessy, "Optimizing delayed branches", MICRO 1982;
// McFarling and Hennessy, "Reducing the cost of branches", ISCA 1986; GCC's
// reorg.cc). A transfer's slot takes (1) an instruction from before it that
// neither it nor the instructions in between depend on, (2) a copy of its
// target's first instruction, the transfer going past it (a conditional
// branch in its form that annuls the slot when not taken, or where the copy
// is harmless on the fall-through: no store, no trap, its results dead
// there; such a copy passing a jump also replaces a slot filled from
// before, which goes back before the branch), or (3) the first
// instruction of a fall-through that only it reaches, where that is
// harmless on the taken path: no store, no trap, its results dead at the
// target. Moves come first, in layout order; copies follow once every
// block's first instruction stays, a filled jump at the target followed to
// where it goes. Every pair of instructions whose distance changes keeps
// the target's hazard rules.

namespace {

// call frame events that apply after their instruction
const u8 CFI_AFTER = CFI_DEF | CFI_REG | CFI_SAVE | CFI_RESTORE | CFI_RESTATE | CFI_WINDOW;

// an instruction at a position of a path (null: any instruction); the
// group tells which pairs a change brings closer
enum Grp : u8 { G_BEFORE,
                G_MID,
                G_SLOT,
                G_AFTER };
struct Ent {
  const MInst* m;
  i32 pos;
  u8 grp;
};

struct Filler {
  Emitter& e;
  MFunc& f;
  u32 nb, W;
  Vec<u32> refs;
  Vec<RegSet> live;  // live into each block
  // natural loops: each block's innermost one (-1: none), their headers
  // and the loops around them
  Vec<i32> loopOf, outer;
  Vec<u32> hdr;
  DsInfo di, xi;
  Vec<u8> code;
  Vec<Reloc> rel;
  Vec<Ent> seq;

  explicit Filler(Emitter& em) : e(em), f(em.f), nb(em.f.blocks.n), W(em.hazardWindow()) {}

  RIVR_NOINLINE void info(const MInst& m, DsInfo& d) {
    d.uses.clear();
    d.defs.clear();
    d.barrier = d.load = d.store = d.slot = d.spec = false;
    if (m.op == OP_ASM) {
      const AsmBlob& b = (*f.asms)[m.sym];
      for (u32 r : b.inRegs)
        d.uses.push(r);
      for (u32 r : b.outRegs)
        d.defs.push(r);
      for (u32 r : b.clobRegs)
        d.defs.push(r);
      d.barrier = true;
      d.load = d.store = b.clobMem;
      return;
    }
    e.dsInfo(m, d);
  }
  RIVR_NOINLINE u32 bytes(const MInst& m) {
    if (m.flags & MF_DBG)
      return 0;
    if (m.op == OP_ASM)
      return (*f.asms)[m.sym].bytes.n;
    Vec<u8>* ob = e.buf;
    Vec<Reloc>* orl = e.rel;
    code.clear();
    rel.clear();
    e.buf = &code;
    e.rel = &rel;
    if (m.op == OP_TABLE)
      e.b32(0);
    else
      e.encode(m, 0, 0);
    e.buf = ob;
    e.rel = orl;
    return code.n;
  }
  bool counts(const MInst& m) { return !(m.flags & MF_DBG) && m.op != OP_TABLE && bytes(m); }
  RIVR_NOINLINE bool transfer(const MInst& m) {
    if (m.op == OP_ASM)
      return true;
    if (e.isJump(m) || e.isCondBr(m) || e.delaySlot(m))
      return true;
    info(m, di);
    return di.barrier;
  }
  RIVR_NOINLINE bool real(u32 b) {
    for (const MInst& m : f.blocks[b].insts)
      if (!(m.flags & MF_DBG))
        return true;
    return false;
  }
  // the instruction at i is the slot of the transfer before it
  bool inSlot(u32 b, u32 i) {
    Vec<MInst>& in = f.blocks[b].insts;
    while (i-- > 0)
      if (!(in[i].flags & MF_DBG))
        return in[i].ds & DS_SLOT;
    return false;
  }

  RIVR_NOINLINE bool overlaps(u32 a, u32 b) const {
    if (a == b)
      return true;
    const RegInfo* ri = e.regInfo();
    if (ri && a < NPHYS)
      for (u32 x : ri->alias[a])
        if (x == b)
          return true;
    return false;
  }
  RIVR_NOINLINE bool isLive(const RegSet& s, u32 r) const {
    if (s.has(r))
      return true;
    const RegInfo* ri = e.regInfo();
    if (ri && r < NPHYS)
      for (u32 a : ri->alias[r])
        if (s.has(a))
          return true;
    return false;
  }

  RIVR_NOINLINE void liveness() {
    const u32 W64 = NPHYS / 64;
    Vec<RegSet> gen, kill;
    gen.resize(nb);
    kill.resize(nb);
    live.resize(nb);
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts) {
        if ((m.flags & MF_DBG) || m.op == OP_TABLE)
          continue;
        info(m, xi);
        const RegInfo* ri = e.regInfo();
        for (u32 r : xi.uses) {
          if (!kill[b].has(r))
            gen[b].set(r);
          if (ri && r < NPHYS)
            for (u32 a : ri->alias[r])
              if (!kill[b].has(a))
                gen[b].set(a);
        }
        for (u32 r : xi.defs)
          kill[b].set(r);
      }
    for (bool changed = true; changed;) {
      changed = false;
      for (u32 b = nb; b-- > 0;) {
        RegSet out;
        for (u32 s : f.blocks[b].succs)
          for (u32 w = 0; w < W64; w++)
            out.w[w] |= live[s].w[w];
        for (u32 w = 0; w < W64; w++) {
          u64 v = gen[b].w[w] | (out.w[w] & ~kill[b].w[w]);
          if (v != live[b].w[w]) {
            live[b].w[w] = v;
            changed = true;
          }
        }
      }
    }
  }

  // the instructions before (b, k), at position pos, back over the window:
  // the layout's fall-through and, into a block others transfer to, any
  // instruction before their transfer and its slot
  RIVR_NOINLINE void before(u32 b, u32 k, i32 pos) {
    for (i32 p = pos;;) {
      Vec<MInst>& in = f.blocks[b].insts;
      while (k > 0) {
        const MInst& m = in[--k];
        if (!(m.flags & MF_DBG) && m.op == OP_TABLE)
          return;
        if (!counts(m))
          continue;
        seq.push(Ent{&m, --p, G_BEFORE});
        if (pos - p >= (i32)W)
          return;
      }
      if (!b || refs[b])
        seq.push(Ent{nullptr, p - 1, G_BEFORE});
      if (!b)
        return;
      k = f.blocks[--b].insts.n;
    }
  }
  // the instructions from (b, k) on in layout order over the window, up to
  // a transfer, past which any instruction may follow
  RIVR_NOINLINE void after(u32 b, u32 k, i32 pos) {
    for (i32 p = pos; b < nb; b++, k = 0) {
      Vec<MInst>& in = f.blocks[b].insts;
      for (; k < in.n; k++) {
        const MInst& m = in[k];
        if (!(m.flags & MF_DBG) && m.op == OP_TABLE)
          return;
        if (!counts(m))
          continue;
        seq.push(Ent{&m, p, G_AFTER});
        if (transfer(m)) {
          seq.push(Ent{nullptr, p + 1, G_AFTER});
          return;
        }
        if (++p - pos >= (i32)W)
          return;
      }
    }
  }
  // the pairs with the slot's instruction and, for a move from before
  // (mid), those it no longer separates
  RIVR_NOINLINE bool safe(bool mid) {
    for (const Ent& a : seq)
      for (const Ent& b : seq) {
        if (a.pos >= b.pos || b.pos - a.pos - 1 >= (i32)W || (!a.m && !b.m))
          continue;
        if (a.grp != G_SLOT && b.grp != G_SLOT && !(mid && a.grp == G_BEFORE && b.grp == G_MID))
          continue;
        if (e.hazard(a.m, b.m) > (u32)(b.pos - a.pos - 1))
          return false;
      }
    return true;
  }

  RIVR_NOINLINE void loops() {
    Vec<i32> idom;
    Vec<Vec<u32>> preds, body;
    blockDominators(f, idom);
    blockPreds(f, preds);
    naturalLoops(idom, preds, body);
    // outer loops first: an inner loop's blocks then take it, its header
    // having the loop around it
    Vec<u32> order;
    for (u32 l = 0; l < body.n; l++)
      order.push(l);
    msort(order, [&](u32 a, u32 b) { return body[a].n > body[b].n; });
    loopOf.assign(nb, -1);
    outer.resize(body.n);
    hdr.resize(body.n);
    for (u32 l : order) {
      hdr[l] = body[l][0];
      outer[l] = loopOf[hdr[l]];
      for (u32 x : body[l])
        loopOf[x] = (i32)l;
    }
  }
  bool inLoop(u32 x, i32 l) {
    for (i32 y = loopOf[x]; y >= 0; y = outer[y])
      if (y == l)
        return true;
    return false;
  }
  // where the branch at k goes when not taken: the jump after it, else the
  // next block with code (-1: none)
  i32 fallTo(u32 b, u32 k) {
    Vec<MInst>& in = f.blocks[b].insts;
    for (u32 j = k + 1; j < in.n; j++)
      if (!(in[j].flags & MF_DBG))
        return in[j].op != OP_TABLE && in[j].op != OP_ASM && e.isJump(in[j]) ? (i32)in[j].sym : -1;
    u32 fb = b + 1;
    for (; fb < nb && !real(fb); fb++) {
    }
    return fb < nb ? (i32)fb : -1;
  }
  // static prediction of the conditional branch at k by Ball and Larus's
  // loop heuristics ("Branch prediction for free", PLDI 1993): of the
  // innermost loop around it, the back edge to its head is taken, an edge
  // leaving it is not; otherwise backward branches are taken (layout)
  bool taken(u32 b, u32 k) {
    const MInst& m = f.blocks[b].insts[k];
    i32 l = loopOf[b], ft = fallTo(b, k);
    if (l >= 0 && ft >= 0) {
      bool bs = m.sym == hdr[l], bf = (u32)ft == hdr[l];
      if (bs != bf)
        return bs;
      bool ss = inLoop(m.sym, l), sf = inLoop((u32)ft, l);
      if (ss != sf)
        return ss;
    }
    return m.sym <= b;
  }

  // (1) from before the transfer at k
  RIVR_NOINLINE bool fromBefore(u32 b, u32 k) {
    Vec<MInst>& in = f.blocks[b].insts;
    Vec<u32> eu, ed;
    e.dsEarly(in[k], eu, ed);
    RegSet yu, yd, early, edSet, addSet;
    i64 addOff[NPHYS] = {};
    for (u32 r : eu)
      early.set(r);
    for (u32 r : ed) {
      early.set(r);
      edSet.set(r);
      yd.set(r);
    }
    bool yload = false, ystore = false, yvol = false, ycfi = false;
    for (u32 i = k; i-- > 0;) {
      const MInst& x = in[i];
      if (x.flags & MF_DBG)
        continue;
      if (x.op == OP_TABLE || transfer(x) || inSlot(b, i))
        return false;
      info(x, xi);
      bool xvol = (x.flags & MF_VOL) != 0;
      bool dep = (xi.load && ystore) || (xi.store && (yload || ystore)) ||
                 (xvol && (yload || ystore || yvol)) || ((xi.load || xi.store) && yvol);
      for (u32 r : xi.defs)
        dep |= isLive(yu, r) || isLive(yd, r) || isLive(early, r);
      u32 adjR = NPHYS;
      for (u32 r : xi.uses) {
        if (!isLive(yd, r))
          continue;
        if ((xi.load || xi.store) && addSet.has(r) && adjR == NPHYS)
          adjR = r;
        else
          dep = true;
      }
      MInst m = x;
      if (!dep && adjR < NPHYS && !e.dsAdjMem(m, adjR, -addOff[adjR]))
        dep = true;
      if (!dep && xi.slot && cfiOK(x, in[k], ycfi) && bytes(m) == e.slotBytes() && hazardFree(b, i, k)) {
        MInst& br = in[k];
        u8 a = br.cfi & CFI_AFTER;
        if (a & ~CFI_RESTATE) {
          m.creg = br.creg;
          m.coff = br.coff;
        }
        m.cfi |= a;
        br.cfi &= ~CFI_AFTER;
        br.ds = DS_SLOT;
        Vec<MInst> dbg;
        while (i + 1 < k && (in[i + 1].flags & MF_DBG)) {
          bool usesDef = false;
          for (u32 p = 0; p < dbgPieces(in[i + 1]); p++)
            if (dbgKind(in[i + 1], p) == DK_REG)
              for (u32 r : xi.defs)
                usesDef |= overlaps(in[i + 1].r[p], r);
          if (!usesDef)
            break;
          dbg.push(in[i + 1]);
          in.erase(i + 1);
          k--;
        }
        in.erase(i);
        in.insert(k, m);
        for (u32 j = 0; j < dbg.n; j++)
          in.insert(k + 1 + j, dbg[j]);
        return true;
      }
      u32 ar = 0;
      i64 ad = 0;
      if (e.dsBaseAdd(x, ar, ad) && ar < NPHYS && !isLive(yd, ar) && !edSet.has(ar)) {
        addSet.set(ar);
        addOff[ar] = ad;
      } else {
        for (u32 r : xi.defs)
          if (r < NPHYS)
            addSet.clr(r);
      }
      for (u32 r : xi.uses)
        yu.set(r);
      for (u32 r : xi.defs)
        yd.set(r);
      yload |= xi.load;
      ystore |= xi.store;
      yvol |= xvol;
      ycfi |= x.cfi != 0;
    }
    return false;
  }
  // frame events: an instruction's own only into the slot of a transfer
  // out of the function's blocks, none passed; the transfer's move with it
  bool cfiOK(const MInst& x, const MInst& br, bool passed) {
    if (x.cfi && (passed || e.isJump(br) || e.isCondBr(br)))
      return false;
    u8 a = br.cfi & CFI_AFTER;
    return !a || (a == CFI_RESTATE ? !(x.cfi & (CFI_RESTATE | CFI_WINDOW)) : !x.cfi);
  }
  RIVR_NOINLINE bool hazardFree(u32 b, u32 i, u32 k) {
    if (!W)
      return true;
    Vec<MInst>& in = f.blocks[b].insts;
    seq.clear();
    before(b, i, 0);
    i32 p = 0;
    for (u32 j = i + 1; j <= k; j++)
      if (counts(in[j]))
        seq.push(Ent{&in[j], p++, G_MID});
    seq.push(Ent{&in[i], p++, G_SLOT});
    const MInst& br = in[k];
    u32 n = seq.n;
    if (e.isCondBr(br)) {
      after(b, k + 1, p);
      if (!safe(true))
        return false;
      seq.resize(n);
    }
    if (e.isCondBr(br) || e.isJump(br))
      after(br.sym, 0, p);
    else
      seq.push(Ent{nullptr, p, G_AFTER});
    return safe(true);
  }

  // the first instruction of block b, -1 none
  RIVR_NOINLINE i32 first(u32 b) {
    Vec<MInst>& in = f.blocks[b].insts;
    for (u32 t = 0; t < in.n; t++)
      if (!(in[t].flags & MF_DBG))
        return in[t].op == OP_TABLE || in[t].op == OP_ASM ? -1 : (i32)t;
    return -1;
  }
  RIVR_NOINLINE bool slotOK(const MInst& x, bool spec) {
    if (x.cfi || transfer(x))
      return false;
    info(x, xi);
    return xi.slot && (!spec || xi.spec) && bytes(x) == e.slotBytes();
  }

  // the registers live on the fall-through of the branch at k (null:
  // unknown): of the next block, or of where a jump after it goes
  RIVR_NOINLINE const RegSet* fallLive(u32 b, u32 k) {
    Vec<MInst>& in = f.blocks[b].insts;
    for (u32 j = k + 1; j < in.n; j++) {
      if (in[j].flags & MF_DBG)
        continue;
      if (in[j].op == OP_TABLE || in[j].op == OP_ASM || !e.isJump(in[j]) || in[j].ds)
        return nullptr;
      for (u32 q = j + 1; q < in.n; q++)
        if (!(in[q].flags & MF_DBG))
          return nullptr;
      return &live[in[j].sym];
    }
    u32 fb = b + 1;
    for (; fb < nb && !real(fb); fb++) {
    }
    return fb < nb ? &live[fb] : nullptr;
  }

  // (2) a copy of the target's first instruction; a jump there with its
  // slot filled is followed: the copy of that slot's, to where it goes. A
  // slot that always runs (FILL_ALWAYS) takes it where it is harmless on
  // the fall-through.
  RIVR_NOINLINE bool fromTarget(u32 b, u32 k, u8 w) {
    Vec<MInst>& in = f.blocks[b].insts;
    bool always = (w & FILL_ALWAYS) && e.isCondBr(in[k]);
    u32 s = in[k].sym, to = s;
    u8 skip = DS_SKIP;
    i32 t = first(s), at = t + 1;
    if (t < 0)
      return false;
    Vec<MInst>& ts = f.blocks[s].insts;
    const MInst* x = &ts[(u32)t];
    if (e.isJump(*x) && (x->ds & DS_SLOT)) {
      u32 j = (u32)t + 1;
      while (j < ts.n && (ts[j].flags & MF_DBG))
        j++;
      if (j == ts.n)
        return false;
      to = x->sym;
      skip = x->ds & DS_SKIP;
      at = skip ? first(to) + 1 : 0;
      x = &ts[j];
    }
    if (!slotOK(*x, always))
      return false;
    if (always) {
      const RegSet* fl = fallLive(b, k);
      if (!fl)
        return false;
      for (u32 r : xi.defs)
        if (isLive(*fl, r))
          return false;
    }
    if (W) {
      seq.clear();
      before(b, k, 0);
      seq.push(Ent{&in[k], 0, G_MID});
      seq.push(Ent{x, 1, G_SLOT});
      if (always) {
        u32 n = seq.n;
        after(b, k + 1, 2);
        if (!safe(false))
          return false;
        seq.resize(n);
      }
      after(to, (u32)at, 2);
      if (!safe(false))
        return false;
    }
    MInst c = *x;
    refs[s]--;
    refs[to]++;
    in[k].sym = to;
    in[k].ds = DS_SLOT | (always ? 0 : DS_ANNUL) | skip;
    in.insert(k + 1, c);
    return true;
  }
  // a slot that always runs, filled otherwise, for a copy that passes a
  // filled jump at the target: the slot's instruction goes before the
  // branch, unless it writes what the branch reads or reads what it writes
  RIVR_NOINLINE bool refill(u32 b, u32 k, u8 w) {
    Vec<MInst>& in = f.blocks[b].insts;
    if (W || in[k].ds != DS_SLOT)
      return false;
    u32 slot = k + 1;
    while (slot < in.n && (in[slot].flags & MF_DBG))
      slot++;
    if (slot >= in.n)
      return false;
    i32 t = first(in[k].sym);
    if (t < 0)
      return false;
    const MInst& j = f.blocks[in[k].sym].insts[(u32)t];
    if (!e.isJump(j) || !(j.ds & DS_SLOT))
      return false;
    MInst y = in[slot];
    if (y.cfi)
      return false;
    Vec<u32> eu, ed;
    e.dsEarly(in[k], eu, ed);
    info(y, xi);
    for (u32 r : xi.defs)
      for (u32 q : eu)
        if (overlaps(r, q))
          return false;
    for (u32 r : xi.defs)
      for (u32 q : ed)
        if (overlaps(r, q))
          return false;
    for (u32 r : xi.uses)
      for (u32 q : ed)
        if (overlaps(r, q))
          return false;
    in.erase(slot);
    in[k].ds = 0;
    if (!fromTarget(b, k, w)) {
      in.insert(slot, y);
      in[k].ds = DS_SLOT;
      return false;
    }
    in.insert(k, y);
    return true;
  }

  // (3) the fall-through's first instruction, when only the branch at k,
  // the block's last, reaches it
  RIVR_NOINLINE bool fromFall(u32 b, u32 k) {
    Vec<MInst>& in = f.blocks[b].insts;
    for (u32 j = k + 1; j < in.n; j++)
      if (!(in[j].flags & MF_DBG))
        return false;
    u32 fb = b + 1, s = in[k].sym;
    for (; fb < nb && !refs[fb] && !real(fb); fb++) {
    }
    if (fb >= nb || refs[fb] || fb == s)
      return false;
    i32 t = first(fb);
    if (t < 0)
      return false;
    Vec<MInst>& fi = f.blocks[fb].insts;
    const MInst& x = fi[(u32)t];
    if (!slotOK(x, true))
      return false;
    for (u32 r : xi.defs)
      if (isLive(live[s], r))
        return false;
    if (W) {
      seq.clear();
      before(b, k, 0);
      seq.push(Ent{&in[k], 0, G_MID});
      seq.push(Ent{&x, 1, G_SLOT});
      u32 n = seq.n;
      after(fb, (u32)t + 1, 2);
      if (!safe(false))
        return false;
      seq.resize(n);
      after(s, 0, 2);
      if (!safe(false))
        return false;
    }
    MInst c = x;
    fi.erase((u32)t);
    in[k].ds = DS_SLOT;
    in.insert(k + 1, c);
    return true;
  }

  void run() {
    refs.assign(nb, 0);
    for (MBlock& b : f.blocks)
      for (const MInst& m : b.insts)
        if (!(m.flags & MF_DBG) && (m.op == OP_TABLE || e.isJump(m) || e.isCondBr(m)))
          refs[m.sym]++;
    liveness();
    loops();
    // a conditional branch predicted taken fills from its target first,
    // others from the fall-through; copies go backward in the layout, so
    // jumps later on are filled when a branch to them is
    for (u32 pass = 0; pass < 2; pass++) {
      if (pass)
        liveness();
      for (u32 n = 0; n < nb; n++)
        for (u32 b = pass ? nb - 1 - n : n, k = 0; k < f.blocks[b].insts.n; k++) {
          const MInst& m = f.blocks[b].insts[k];
          if ((m.flags & MF_DBG) || m.op == OP_TABLE || m.op == OP_ASM)
            continue;
          // -O1 and -Oz copy no code from the target
          u8 w = e.delaySlot(m) & (f.level >= 2 && f.size < 2 ? 0xff : ~FILL_TARGET);
          bool cond = e.isCondBr(m), tk = cond ? taken(b, k) : m.sym <= b;
          if ((w & FILL_TAKEN) && !tk)
            w &= ~FILL_TARGET;
          if (m.ds) {
            if (!f.size && pass && (w & FILL_TARGET) && (w & FILL_ALWAYS) && refill(b, k, w))
              k++;
            continue;
          }
          if (!(w & ~(FILL_TAKEN | FILL_ALWAYS)))
            continue;
          bool fall = cond && (w & FILL_FALL);
          bool fallFirst = fall && (!tk || !(w & FILL_TARGET));
          if (!pass) {
            if (!((w & FILL_BEFORE) && fromBefore(b, k)) && fallFirst)
              fromFall(b, k);
          } else if (!((w & FILL_TARGET) && fromTarget(b, k, w)) && fall && !fallFirst) {
            fromFall(b, k);
          }
        }
    }
  }
};

}  // namespace

void Emitter::delaySlots() {
  bool any = false;
  if (!f.level)
    return;
  for (MBlock& b : f.blocks)
    for (const MInst& m : b.insts)
      any |= !(m.flags & MF_DBG) && m.op != OP_TABLE && m.op != OP_ASM && delaySlot(m);
  if (!any)
    return;
  // sizes come from encoding, the transfers' at no distance
  boff.assign(f.blocks.n + 1, 0);
  Filler(*this).run();
}
