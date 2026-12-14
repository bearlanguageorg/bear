// rivr - list scheduling of basic blocks for a CPU model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/cfg.h"
#include "codegen/cpu.h"
#include "codegen/target.h"

// List scheduling (Gibbons and Muchnick, "Efficient Instruction Scheduling
// for a Pipelined Architecture", SIGPLAN 1986; Muchnick, "Advanced Compiler
// Design and Implementation", ch. 17) of the regions between barriers of
// each block: a dependence DAG over registers and implicit resources (true,
// anti, output; a dead definition only kept out of other live ranges) and
// memory (ordered unless the addresses provably differ), priority by the
// critical path of the model's latencies, cycle by cycle issue within its
// width and units. A schedule the model estimates slower is not taken.
// Hazards the hardware does not interlock are minimum distances on the
// edges (Hennessy and Gross, ACM TOPLAS 5(3), 1983): useful work for nops.
// Models that issue out of order from dispatch groups formed in order
// (CpuModel::group, POWER4 and the 970) are simulated as such: one group a
// cycle, its slots bound to units, operations issued when their operands
// and unit are ready, flushes of loads close after stores they may read;
// the slots are filled by the earliest start first, ties by the critical
// path (ETF: Hwang, Chow, Anger and Lee, SIAM J. Comput. 18(2), 1989).
// Debug markers stay after the instruction they followed: -g changes no code.

namespace {

const u32 NONE = ~0u;
const u32 UNITS = 8 * sizeof(OpCost::units);  // one bit per unit

// a memory access: frame slot, incoming argument, global, register based
enum MemKind : u8 { MK_FRAME,
                    MK_INARG,
                    MK_DATA,
                    MK_BASE,
                    MK_ANY };

struct Node {
  u32 pos;         // in the block
  u32 r0, nu, nd;  // uses then defs in Sched::regs
  u8 cls;
  bool barrier, load, store, vol, ro;
  u8 mem, bytes;
  u32 sym;              // slot, global, or base register
  u32 bver, idx, iver;  // base version, index register and version (NONE: none)
  u8 shift;
  i64 off;
  u32 lat, occ, iss, early;
  u16 units;
  bool alone;     // issues alone in its cycle
  u8 slots, grp;  // dispatch group slots and GroupFlag bits
  bool inc;       // an in-place add of incK to register incR
  u32 incR;
  i64 incK;
  u32 before;  // inc: the def its use reads (NONE: before the region)
  u32 brk;     // an access whose base is an inc's result: that inc (NONE: none)
};

struct SchedPool {
  struct Ev {
    u32 node, next;
  };
  struct Edge {
    u32 from, to, lat;
  };
  Vec<Node> nodes;
  Vec<u32> first, regs, rlat;
  Vec<u8> flag, taken;
  Vec<u64> liveOut, liveEnd, lGen, lKill, lIn, lLive;
  Vec<MInst> rOut;
  Vec<u32> stamp, lastLive, useHead, deadHead, lastDef;
  Vec<Ev> evs;
  Vec<Edge> edges, brks, carried, exposed, lhs;
  Vec<u32> mem, gid, gpos, lhs0, lhsFrom;
  Vec<u32> scSucc0, scNpred, scReady, scCand, scHeight, scH1, simReady;
  Vec<Edge> scEs, scBk;
  Vec<u8> scDone, simDone;
  Vec<u32> cUses, cDefs, cAddr, rOrder, rSeq, rAt;
};

struct Sched {
  using Ev = SchedPool::Ev;
  using Edge = SchedPool::Edge;
  MFunc& f;
  Target& T;
  const CpuModel& C;
  u32 maxReg = 1, nres = 0, words = 0;
  Vec<Node>& nodes;  // the function's instructions, debug markers left out
  Vec<u32>& first;   // the first node of each block, nodes.n at the end
  Vec<u32>& regs;    // resources (registers, RES0 + k after maxReg)
  Vec<u8>& flag;     // per regs entry: a use as address, a dead def
  Vec<u32>& rlat;    // per regs entry of a def: its latency
  Vec<u64>& liveOut;
  Vec<u64>& liveEnd;  // at a region's end
  Vec<u64>& lGen;
  Vec<u64>& lKill;
  Vec<u64>& lIn;
  Vec<u64>& lLive;
  Vec<MInst>& rOut;
  Vec<u8>& taken;  // by slot: an MF_FRAME operation that is no access makes its address
  // per resource, per region (stamped): the last live def, the uses since,
  // the dead defs since, the last def of any kind
  Vec<u32>& stamp;
  Vec<u32>& lastLive;
  Vec<u32>& useHead;
  Vec<u32>& deadHead;
  Vec<u32>& lastDef;
  Vec<Ev>& evs;
  Vec<Edge>& edges;
  Vec<Edge>& brks;                  // add, access after it: the latency where the access stays after
  Vec<Edge>& carried;               // live-out def, the read of its register before any def (a recurrence)
  Vec<Edge>& exposed;               // register, its first read before any def in the region
  Vec<u32>& mem;                    // the region's memory accesses
  const Vec<MInst>* blk = nullptr;  // the block being scheduled
  // dispatch groups: store, later load that may read its bytes; per region
  // node its group and the instructions dispatched through it; per load
  // (from lhs0) the stores in lhsFrom; the next slot at the region's start
  Vec<Edge>& lhs;
  Vec<u32>& gid;
  Vec<u32>& gpos;
  Vec<u32>& lhs0;
  Vec<u32>& lhsFrom;
  // reusable per-region scheduling scratch
  Vec<u32>& scSucc0;
  Vec<u32>& scNpred;
  Vec<u32>& scReady;
  Vec<u32>& scCand;
  Vec<u32>& scHeight;
  Vec<u32>& scH1;
  Vec<u32>& simReady;
  Vec<Edge>& scEs;
  Vec<Edge>& scBk;
  Vec<u8>& scDone;
  Vec<u8>& simDone;
  Vec<u32>& cUses;
  Vec<u32>& cDefs;
  Vec<u32>& cAddr;
  Vec<u32>& rOrder;
  Vec<u32>& rSeq;
  Vec<u32>& rAt;
  u32 gslot = 0;
  // a dispatch group: its cycle, number and next slot, the instructions dispatched
  struct Grp {
    u32 t, id, slot, iop;
  };

  Sched(MFunc& fn, Target& t, const CpuModel& c, SchedPool& p)
      : f(fn), T(t), C(c), nodes(p.nodes), first(p.first), regs(p.regs), flag(p.flag), rlat(p.rlat),
        liveOut(p.liveOut), liveEnd(p.liveEnd), lGen(p.lGen), lKill(p.lKill), lIn(p.lIn), lLive(p.lLive),
        rOut(p.rOut), taken(p.taken), stamp(p.stamp), lastLive(p.lastLive),
        useHead(p.useHead), deadHead(p.deadHead), lastDef(p.lastDef), evs(p.evs), edges(p.edges),
        brks(p.brks), carried(p.carried), exposed(p.exposed), mem(p.mem), lhs(p.lhs), gid(p.gid),
        gpos(p.gpos), lhs0(p.lhs0), lhsFrom(p.lhsFrom), scSucc0(p.scSucc0), scNpred(p.scNpred),
        scReady(p.scReady), scCand(p.scCand), scHeight(p.scHeight), scH1(p.scH1), simReady(p.simReady),
        scEs(p.scEs), scBk(p.scBk), scDone(p.scDone), simDone(p.simDone), cUses(p.cUses), cDefs(p.cDefs),
        cAddr(p.cAddr), rOrder(p.rOrder), rSeq(p.rSeq), rAt(p.rAt) {
    nodes.clear();
    first.clear();
    regs.clear();
    flag.clear();
    rlat.clear();
  }

  u32 res(u32 r) const { return r >= RES0 ? maxReg + (r - RES0) : r; }

  RIVR_NOINLINE void collect() {
    SchedInfo si;
    Vec<u32>& uses = cUses;
    Vec<u32>& defs = cDefs;
    Vec<u32>& addr = cAddr;
    bool clob;
    u32 maxImpl = 0;
    taken.assign(f.slots.n, 0);
    for (MBlock& b : f.blocks) {
      first.push(nodes.n);
      for (u32 p = 0; p < b.insts.n; p++) {
        const MInst& m = b.insts[p];
        if (m.flags & MF_DBG)
          continue;
        uses.clear();
        defs.clear();
        si.uses.clear();
        si.defs.clear();
        si.defCls.clear();
        si.cls = OC_NONE;
        si.load = si.store = false;
        si.bytes = 0;
        si.base = -1;
        si.addr = 0;
        si.slots = 1;
        si.group = 0;
        clob = false;
        if (m.op == OP_ASM) {
          instOperands(T, f, m, uses, defs, clob);
          si.load = si.store = (*f.asms)[m.sym].clobMem;
        } else if (m.op != OP_TABLE) {
          T.operands(m, uses, defs, clob);
          T.schedInfo(m, si);
        }
        Node& n = nodes.add();
        n.pos = p;
        n.cls = si.cls;
        n.barrier = si.cls == OC_NONE || clob || m.cfi || m.pred || (m.flags & MF_HERE);
        n.load = si.load;
        n.store = si.store;
        n.vol = m.flags & MF_VOL;
        n.ro = si.load && !si.store && !n.vol && T.invariant(m);
        n.bytes = si.bytes;
        n.off = m.imm;
        n.shift = m.shift;
        n.idx = n.bver = n.iver = n.brk = n.before = NONE;
        u32 ir = 0;
        n.inc = !n.barrier && m.op != OP_TABLE && m.op != OP_ASM && T.addImm(m, ir, n.incK);
        n.incR = n.inc ? ir : NONE;
        if ((m.flags & MF_FRAME) && !si.load && !si.store && m.sym < taken.n)
          taken[m.sym] = 1;
        n.mem = m.flags & MF_FRAME ? MK_FRAME : m.flags & MF_INARG           ? MK_INARG
                                            : m.flags & (MF_DATA | MF_PCREL) ? MK_DATA
                                            : si.base >= 0                   ? MK_BASE
                                                                             : MK_ANY;
        n.sym = n.mem == MK_BASE ? m.r[si.base] : m.sym;
        if ((si.load || si.store) && m.index)
          n.idx = m.r[m.index];
        addr.clear();
        for (u32 k = 0; k < MI_OPS; k++)
          if (si.addr >> k & 1)
            addr.push(m.r[k]);
        n.r0 = regs.n;
        const OpCost& c = C.of(n.barrier ? (u8)OC_ALU : n.cls);
        u32 width = n.load ? C.loadBytes : n.store ? C.storeBytes
                                                   : 0;
        u32 extra = width && n.bytes ? (n.bytes - 1) / width : 0;
        n.lat = c.lat + extra + (n.load && n.cls != OC_LOAD && n.cls != OC_FLOAD ? C.of(OC_LOAD).lat : 0);
        auto pushUse = [&](u32 r, bool a) {
          regs.push(r);
          flag.push((u8)a);
          rlat.push(0);
          if (r < NPHYS)
            for (u32 al : T.ri.alias[r]) {
              regs.push(al);
              flag.push((u8)0);
              rlat.push(0);
            }
        };
        for (u32 r : uses) {
          bool a = false;
          for (u32 x : addr)
            a |= x == r;
          pushUse(r, a);
        }
        for (u32 r : si.uses)
          pushUse(r, false);
        // defining a sub-register partially preserves any aliased super-register
        for (u32 r : defs)
          if (r < NPHYS)
            for (u32 al : T.ri.alias[r]) {
              regs.push(al);
              flag.push((u8)0);
              rlat.push(0);
            }
        for (u32 r : si.defs)
          if (r < NPHYS)
            for (u32 al : T.ri.alias[r]) {
              regs.push(al);
              flag.push((u8)0);
              rlat.push(0);
            }
        n.nu = regs.n - n.r0;
        u32 d0 = regs.n;
        for (u32 k = 0; k < defs.n; k++) {
          u32 l = k < si.defCls.n && si.defCls[k] != OC_NONE ? C.of(si.defCls[k]).lat : n.lat;
          regs.push(defs[k]);
          flag.push((u8)0);
          rlat.push(l);
          if (defs[k] < NPHYS)
            for (u32 al : T.ri.alias[defs[k]]) {
              regs.push(al);
              flag.push((u8)0);
              rlat.push(l);
            }
        }
        for (u32 r : si.defs) {
          regs.push(r);
          flag.push((u8)0);
          rlat.push(n.lat);
          if (r < NPHYS)
            for (u32 al : T.ri.alias[r]) {
              regs.push(al);
              flag.push((u8)0);
              rlat.push(n.lat);
            }
        }
        n.nd = regs.n - d0;
        auto track = [&](u32 r) {
          if (r >= RES0) {
            if (r - RES0 + 1 > maxImpl)
              maxImpl = r - RES0 + 1;
          } else if (r + 1 > maxReg)
            maxReg = r + 1;
        };
        for (u32 k = n.r0; k < regs.n; k++)
          track(regs[k]);
        if (n.inc)
          track(n.incR);
        if (n.mem == MK_BASE)
          track(n.sym);
        if (n.idx != NONE)
          track(n.idx);
        n.occ = c.occ + extra;
        n.iss = c.iss;
        n.early = c.early;
        n.units = c.units;
        n.alone = c.alone;
        n.slots = si.slots;
        n.grp = si.group;
      }
    }
    first.push(nodes.n);
    nres = maxReg + maxImpl;
    for (u32& r : regs)
      r = res(r);
    for (Node& n : nodes) {
      if (n.inc)
        n.incR = res(n.incR);
      if (n.mem == MK_BASE)
        n.sym = res(n.sym);
      if (n.idx != NONE)
        n.idx = res(n.idx);
    }
    words = (nres + 63) / 64;
  }

  // registers live out of each block (calls are barriers: their clobbers
  // need not kill), then the defs nothing reads before the next one
  RIVR_NOINLINE void liveness() {
    u32 nb = f.blocks.n;
    Vec<u64>& gen = lGen;
    Vec<u64>& kill = lKill;
    Vec<u64>& in = lIn;
    gen.resize(nb * words);
    kill.resize(nb * words);
    in.resize(nb * words);
    liveOut.resize(nb * words);
    gen.fill(0);
    kill.fill(0);
    in.fill(0);
    liveOut.fill(0);
    for (u32 b = 0; b < nb; b++) {
      u64 *g = &gen[b * words], *k = &kill[b * words];
      for (u32 i = first[b]; i < first[b + 1]; i++) {
        Node& n = nodes[i];
        for (u32 j = n.r0; j < n.r0 + n.nu; j++)
          if (!(k[regs[j] >> 6] >> (regs[j] & 63) & 1))
            g[regs[j] >> 6] |= 1ull << (regs[j] & 63);
        for (u32 j = n.r0 + n.nu; j < n.r0 + n.nu + n.nd; j++)
          k[regs[j] >> 6] |= 1ull << (regs[j] & 63);
      }
    }
    solveLiveness(f, words, gen, kill, in, &liveOut);
    Vec<u64>& live = lLive;
    live.resize(words);
    for (u32 b = 0; b < nb; b++) {
      for (u32 w = 0; w < words; w++)
        live[w] = liveOut[b * words + w];
      for (u32 i = first[b + 1]; i-- > first[b];) {
        Node& n = nodes[i];
        for (u32 j = n.r0 + n.nu; j < n.r0 + n.nu + n.nd; j++) {
          u32 r = regs[j];
          flag[j] = !(live[r >> 6] >> (r & 63) & 1);
        }
        for (u32 j = n.r0 + n.nu; j < n.r0 + n.nu + n.nd; j++)
          live[regs[j] >> 6] &= ~(1ull << (regs[j] & 63));
        for (u32 j = n.r0; j < n.r0 + n.nu; j++)
          live[regs[j] >> 6] |= 1ull << (regs[j] & 63);
      }
    }
  }

  // the latency of node j's result in r
  RIVR_NOINLINE u32 defLat(u32 j, u32 r) const {
    const Node& n = nodes[j];
    for (u32 k = n.r0 + n.nu; k < n.r0 + n.nu + n.nd; k++)
      if (regs[k] == r)
        return rlat[k];
    return n.lat;
  }
  RIVR_NOINLINE void touch(u32 r, u32 region) {
    if (stamp[r] == region)
      return;
    stamp[r] = region;
    lastLive[r] = useHead[r] = deadHead[r] = lastDef[r] = NONE;
  }
  RIVR_NOINLINE void edge(u32 from, u32 to, u32 lat) {
    if (from == to)
      return;
    u32 h = T.hazard(&(*blk)[nodes[from].pos], &(*blk)[nodes[to].pos]);
    edges.push(Edge{from, to, h && h + 1 > lat ? h + 1 : lat});
  }

  // two accesses of one object: disjoint byte ranges at the same index
  RIVR_NOINLINE static bool overlap(const Node& a, const Node& b) {
    if (a.idx != b.idx || a.iver != b.iver || (a.idx != NONE && a.shift != b.shift))
      return true;
    return !a.bytes || !b.bytes || (a.off < b.off + b.bytes && b.off < a.off + a.bytes);
  }
  RIVR_NOINLINE bool mayAlias(const Node& a, const Node& b) {
    if (a.vol || b.vol)
      return true;
    if (a.ro || b.ro)
      return false;
    if (a.mem > b.mem)
      return mayAlias(b, a);
    switch (a.mem) {
    case MK_FRAME:
      if (b.mem == MK_FRAME)
        return a.sym == b.sym && overlap(a, b);
      return (taken[a.sym] || f.slots[a.sym].taken) && b.mem >= MK_BASE;
    case MK_INARG: return b.mem == MK_INARG ? overlap(a, b) : b.mem >= MK_BASE;
    case MK_DATA: return b.mem == MK_DATA ? a.sym == b.sym && overlap(a, b) : true;
    case MK_BASE: return b.mem != MK_BASE || a.sym != b.sym || a.bver != b.bver || overlap(a, b);
    default: return true;
    }
  }

  // access j reads its base (regs[k]) from an in-place add of a constant:
  // it may go before the add with the constant in its displacement
  // (dependence breaking)
  RIVR_NOINLINE bool breakable(u32 j, u32 k) {
    Node& n = nodes[j];
    u32 r = regs[k];
    Node& a = nodes[lastLive[r]];
    if (!a.inc || a.incR != r || !flag[k] || !(n.load || n.store) || n.mem != MK_BASE || n.sym != r ||
        n.idx != NONE || n.inc)
      return false;
    for (u32 q = n.r0; q < n.r0 + n.nu + n.nd; q++)
      if (q != k && regs[q] == r)
        return false;
    return T.dispFits((*blk)[n.pos], n.off + a.incK);
  }

  // the dependence DAG of nodes [s, e)
  RIVR_NOINLINE void build(u32 s, u32 e, u32 region) {
    edges.clear();
    brks.clear();
    evs.clear();
    exposed.clear();
    for (u32 j = s; j < e; j++) {
      Node& n = nodes[j];
      if (n.mem == MK_BASE) {
        touch(n.sym, region);
        n.bver = lastDef[n.sym];
      }
      if (n.idx != NONE) {
        touch(n.idx, region);
        n.iver = lastDef[n.idx];
      }
      for (u32 k = n.r0; k < n.r0 + n.nu; k++) {
        u32 r = regs[k];
        touch(r, region);
        if (lastDef[r] == NONE && useHead[r] == NONE)
          exposed.push(Edge{r, j, 0});
        if (n.inc && r == n.incR)
          n.before = lastLive[r];
        if (lastLive[r] != NONE && breakable(j, k)) {
          Node& a = nodes[lastLive[r]];
          n.brk = lastLive[r];
          brks.push(Edge{lastLive[r], j, defLat(lastLive[r], r) + C.agi});
          if (a.before != NONE)
            edge(a.before, j, defLat(a.before, r) + C.agi);
        } else if (lastLive[r] != NONE)
          edge(lastLive[r], j, defLat(lastLive[r], r) + (flag[k] ? C.agi : n.early));
        evs.push(Ev{j, useHead[r]});
        useHead[r] = evs.n - 1;
      }
      for (u32 k = n.r0 + n.nu; k < n.r0 + n.nu + n.nd; k++) {
        u32 r = regs[k];
        touch(r, region);
        lastDef[r] = j;
        for (u32 u = useHead[r]; u != NONE; u = evs[u].next)
          edge(evs[u].node, j, 0);
        if (flag[k]) {
          evs.push(Ev{j, deadHead[r]});
          deadHead[r] = evs.n - 1;
          continue;
        }
        for (u32 d = deadHead[r]; d != NONE; d = evs[d].next)
          edge(evs[d].node, j, 0);
        if (lastLive[r] != NONE) {
          u32 pl = defLat(lastLive[r], r);
          edge(lastLive[r], j, pl > rlat[k] ? pl - rlat[k] : 0);
        }
        lastLive[r] = j;
        useHead[r] = deadHead[r] = NONE;
      }
    }
    u32 sl = C.of(OC_STORE).lat, fsl = C.of(OC_FSTORE).lat;
    mem.clear();
    lhs.clear();
    for (u32 j = s; j < e; j++) {
      Node& b = nodes[j];
      if (!b.load && !b.store)
        continue;
      for (u32 i : mem) {
        Node& a = nodes[i];
        if ((a.store || b.store || a.vol || b.vol) && mayAlias(a, b)) {
          edge(i, j, !a.store ? 0 : a.cls == OC_FSTORE ? fsl
                                                       : sl);
          if (C.group && a.store && b.load)
            lhs.push(Edge{i, j, 0});
        }
      }
      mem.push(j);
    }
  }

  // the model's cycles to run nodes in order (in-order issue)
  RIVR_NOINLINE u32 simulate(const Vec<u32>& order, u32 s, const Vec<u32>& succ0, const Vec<Edge>& es, const Vec<Edge>& bk) {
    Vec<u32>& ready = simReady;
    Vec<u8>& done = simDone;
    ready.assign(order.n, 0);
    done.assign(order.n, 0);
    u32 unitFree[UNITS] = {}, t = 0, slots = 0, issueFree = 0, end = 0;
    for (u32 k : order) {
      Node& n = nodes[s + k];
      u32 at = t > ready[k] ? t : ready[k];
      if (issueFree > at)
        at = issueFree;
      for (;; at++) {
        if (at == t && (slots >= C.width || (n.alone && slots)))
          continue;
        if (!n.units)
          break;
        u32 u = 0;
        while (u < UNITS && !(n.units >> u & 1 && unitFree[u] <= at))
          u++;
        if (u < UNITS) {
          unitFree[u] = at + n.occ;
          break;
        }
      }
      if (at != t)
        slots = 0;
      t = at;
      slots = n.alone ? C.width : slots + 1;
      if (n.iss > 1)
        issueFree = t + n.iss;
      if (t + (n.lat ? n.lat : 1) > end)
        end = t + (n.lat ? n.lat : 1);
      for (u32 x = succ0[k]; x < succ0[k + 1]; x++)
        if (t + es[x].lat > ready[es[x].to])
          ready[es[x].to] = t + es[x].lat;
      done[k] = 1;
      for (const Edge& b : bk)
        if (b.from == k && !done[b.to] && t + b.lat > ready[b.to])
          ready[b.to] = t + b.lat;
    }
    return end;
  }

  // dispatch groups: non-branch slots, whether x may start at slot (its
  // cracked pair within one group), the next group
  u32 slotsPer() const { return C.group - 1; }
  RIVR_NOINLINE bool fits(const Node& x, u32 slot) const {
    if ((x.grp & (GF_FIRST | GF_ALONE)) && slot)
      return false;
    return !(x.grp & GF_CRACK) || (slot + x.slots - 2) % slotsPer() != slotsPer() - 1;
  }
  RIVR_NOINLINE static void next(Grp& G) {
    G.t++;
    G.id++;
    G.slot = 0;
  }
  // the slot after a barrier x at slot
  RIVR_NOINLINE u32 advance(const Node& x, u32 slot) const {
    if (x.grp & GF_END)
      return 0;
    if (!fits(x, slot))
      slot = 0;
    slot = (slot + x.slots) % slotsPer();
    return x.grp & GF_ALONE ? 0 : slot;
  }
  // the unit of x in slot: of a class with two units the one the slot feeds
  RIVR_NOINLINE u32 unitAt(const Node& x, u32 slot, const u32* unitFree) const {
    if (!x.units)
      return UNITS;
    if (C.groupSide && __builtin_popcount(x.units) == 2)
      return C.groupSide >> slot & 1 ? 31 - __builtin_clz(x.units) : __builtin_ctz(x.units);
    u32 best = UNITS;
    for (u32 u = 0; u < UNITS; u++)
      if (x.units >> u & 1 && (best == UNITS || unitFree[u] < unitFree[best]))
        best = u;
    return best;
  }
  // load k dispatched next would read an older store too close (its group,
  // fewer than lhsDist instructions after it)
  RIVR_NOINLINE bool hazard(u32 k, const Grp& G) const {
    for (u32 x = lhs0[k]; x < lhs0[k + 1]; x++) {
      u32 st = lhsFrom[x];
      if (gid[st] != NONE && (gid[st] == G.id || G.iop + 1 - gpos[st] < C.lhsDist))
        return true;
    }
    return false;
  }
  // dispatches node k of the region at s: its issue cycle's result
  u32 dispatch(u32 s, u32 k, Grp& G, Vec<u32>& ready, Vec<u8>& done, u32* unitFree, const Vec<u32>& succ0,
               const Vec<Edge>& es, const Vec<Edge>& bk) {
    Node& x = nodes[s + k];
    if (!fits(x, G.slot))
      next(G);
    // a flush refetches the load into a group of its own
    if (x.load && hazard(k, G)) {
      G.t += C.lhsCost;
      next(G);
    }
    u32 u = unitAt(x, G.slot, unitFree), t = G.t + 1 > ready[k] ? G.t + 1 : ready[k];
    if (u < UNITS) {
      if (unitFree[u] > t)
        t = unitFree[u];
      unitFree[u] = t + x.occ;
    }
    gid[k] = G.id;
    G.iop += x.slots;
    gpos[k] = G.iop;
    for (G.slot += x.slots; G.slot >= slotsPer(); G.slot -= slotsPer()) {
      G.t++;
      G.id++;
    }
    if ((x.grp & GF_ALONE) && G.slot)
      next(G);
    done[k] = 1;
    for (u32 q = succ0[k]; q < succ0[k + 1]; q++)
      if (t + es[q].lat > ready[es[q].to])
        ready[es[q].to] = t + es[q].lat;
    for (const Edge& b : bk)
      if (b.from == k && !done[b.to] && t + b.lat > ready[b.to])
        ready[b.to] = t + b.lat;
    return t + (x.lat ? x.lat : 1);
  }
  // the model's cycles to run the region's nodes in order from group G
  RIVR_NOINLINE u32 simGroups(const Vec<u32>& order, u32 s, Grp& G, const Vec<u32>& succ0, const Vec<Edge>& es,
                              const Vec<Edge>& bk) {
    Vec<u32>& ready = simReady;
    Vec<u8>& done = simDone;
    ready.assign(order.n, 0);
    done.assign(order.n, 0);
    gid.fill(NONE);
    u32 unitFree[UNITS] = {}, end = 0;
    for (u32 k : order) {
      u32 c = dispatch(s, k, G, ready, done, unitFree, succ0, es, bk);
      if (c > end)
        end = c;
    }
    return end;
  }
  // list scheduling for dispatch groups: each slot takes the candidate that
  // fits it without a flush and starts first, ties by height, then order
  RIVR_NOINLINE void groupSchedule(u32 s, u32 n, const Vec<u32>& succ0, Vec<u32>& npred, const Vec<Edge>& es,
                                   const Vec<Edge>& bk, const Vec<u32>& height, Vec<u32>& order, u32& before, u32& after) {
    gid.resize(n);
    gpos.resize(n);
    lhs0.assign(n + 1, 0);
    lhsFrom.resize(lhs.n);
    for (const Edge& x : lhs)
      lhs0[x.to - s + 1]++;
    for (u32 k = 0; k < n; k++)
      lhs0[k + 1] += lhs0[k];
    for (const Edge& x : lhs)
      lhsFrom[lhs0[x.to - s]++] = x.from - s;
    for (u32 k = n; k-- > 0;)
      lhs0[k + 1] = lhs0[k];
    lhs0[0] = 0;
    Grp G0 = {0, 0, gslot, 0}, G = G0, B = G0;
    order.clear();
    for (u32 k = 0; k < n; k++)
      order.push(k);
    before = simGroups(order, s, B, succ0, es, bk);
    Vec<u32>& ready = scReady;
    Vec<u32>& cand = scCand;
    Vec<u8>& done = scDone;
    ready.assign(n, 0);
    cand.clear();
    done.assign(n, 0);
    gid.fill(NONE);
    for (u32 k = 0; k < n; k++)
      if (!npred[k])
        cand.push(k);
    u32 unitFree[UNITS] = {};
    order.clear();
    while (order.n < n) {
      u32 best = NONE, bEst = 0;
      bool bHaz = false;
      for (u32 c = 0; c < cand.n; c++) {
        u32 k = cand[c];
        Node& x = nodes[s + k];
        if (!fits(x, G.slot))
          continue;
        bool hz = x.load && hazard(k, G);
        u32 u = unitAt(x, G.slot, unitFree), est = G.t + 1 > ready[k] ? G.t + 1 : ready[k];
        if (u < UNITS && unitFree[u] > est)
          est = unitFree[u];
        u32 b = best == NONE ? 0 : cand[best];
        if (best == NONE || hz < bHaz ||
            (hz == bHaz && (est < bEst || (est == bEst && (height[k] > height[b] || (height[k] == height[b] && k < b)))))) {
          best = c;
          bEst = est;
          bHaz = hz;
        }
      }
      if (best == NONE) {
        next(G);
        continue;
      }
      u32 k = cand[best];
      cand[best] = cand.back();
      cand.pop();
      order.push(k);
      dispatch(s, k, G, ready, done, unitFree, succ0, es, bk);
      for (u32 q = succ0[k]; q < succ0[k + 1]; q++)
        if (!--npred[es[q].to])
          cand.push(es[q].to);
    }
    Grp A = G0;
    after = simGroups(order, s, A, succ0, es, bk);
    if (after >= before) {
      after = before;
      for (u32 k = 0; k < n; k++)
        order[k] = k;
      A = B;
    }
    gslot = A.slot;
  }

  // nodes [s, e) in a new order, with the cycle estimates before and after
  RIVR_NOINLINE void listSchedule(u32 s, u32 e, Vec<u32>& order, u32& before, u32& after) {
    u32 n = e - s;
    msort(edges, [](const Edge& a, const Edge& b) { return a.from < b.from; });
    Vec<u32>& succ0 = scSucc0;
    Vec<u32>& npred = scNpred;
    Vec<u32>& ready = scReady;
    Vec<u32>& cand = scCand;
    Vec<Edge>& es = scEs;
    succ0.assign(n + 1, 0);
    npred.assign(n, 0);
    es.clear();
    for (Edge& x : edges) {
      succ0[x.from - s + 1]++;
      npred[x.to - s]++;
      es.push(Edge{x.from - s, x.to - s, x.lat});
    }
    Vec<Edge>& bk = scBk;
    Vec<u8>& done = scDone;
    bk.clear();
    for (Edge& x : brks)
      bk.push(Edge{x.from - s, x.to - s, x.lat});
    done.assign(n, 0);
    for (u32 k = 0; k < n; k++)
      succ0[k + 1] += succ0[k];
    // the critical path from each node to the end
    Vec<u32>& height = scHeight;
    height.resize(n);
    for (u32 k = n; k-- > 0;) {
      u32 h = nodes[s + k].lat;
      for (u32 x = succ0[k]; x < succ0[k + 1]; x++)
        if (es[x].lat + height[es[x].to] > h)
          h = es[x].lat + height[es[x].to];
      height[k] = h;
    }
    // a recurrence: the def's latency and its read's path one pass ahead
    if (carried.n) {
      Vec<u32>& h1 = scH1;
      h1.clear();
      for (u32 h : height)
        h1.push(h);
      for (const Edge& x : carried)
        if (x.lat + h1[x.to - s] > height[x.from - s])
          height[x.from - s] = x.lat + h1[x.to - s];
      for (u32 k = n; k-- > 0;)
        for (u32 x = succ0[k]; x < succ0[k + 1]; x++)
          if (es[x].lat + height[es[x].to] > height[k])
            height[k] = es[x].lat + height[es[x].to];
    }
    if (C.group) {
      groupSchedule(s, n, succ0, npred, es, bk, height, order, before, after);
      return;
    }
    order.clear();
    for (u32 k = 0; k < n; k++)
      order.push(k);
    before = simulate(order, s, succ0, es, bk);
    order.clear();
    ready.assign(n, 0);
    cand.clear();
    for (u32 k = 0; k < n; k++)
      if (!npred[k])
        cand.push(k);
    u32 unitFree[UNITS] = {}, t = 0, slots = 0, issueFree = 0;
    while (order.n < n) {
      if (issueFree > t) {
        t = issueFree;
        slots = 0;
      }
      u32 best = NONE, bu = UNITS;
      for (u32 c = 0; c < cand.n && slots < C.width; c++) {
        u32 k = cand[c], u = 0;
        Node& x = nodes[s + k];
        if (ready[k] > t || (x.alone && slots))
          continue;
        while (x.units && u < UNITS && !(x.units >> u & 1 && unitFree[u] <= t))
          u++;
        if (u == UNITS)
          continue;
        if (best == NONE || height[k] > height[cand[best]] ||
            (height[k] == height[cand[best]] && succ0[k + 1] - succ0[k] > succ0[cand[best] + 1] - succ0[cand[best]]) ||
            (height[k] == height[cand[best]] && succ0[k + 1] - succ0[k] == succ0[cand[best] + 1] - succ0[cand[best]] && k < cand[best])) {
          best = c;
          bu = x.units ? u : UNITS;
        }
      }
      if (best == NONE) {
        t++;
        slots = 0;
        continue;
      }
      u32 k = cand[best];
      Node& x = nodes[s + k];
      cand[best] = cand.back();
      cand.pop();
      order.push(k);
      if (bu < UNITS)
        unitFree[bu] = t + x.occ;
      slots = x.alone ? C.width : slots + 1;
      if (x.iss > 1)
        issueFree = t + x.iss;
      done[k] = 1;
      for (const Edge& b : bk)
        if (b.from == k && !done[b.to] && t + b.lat > ready[b.to])
          ready[b.to] = t + b.lat;
      for (u32 q = succ0[k]; q < succ0[k + 1]; q++) {
        u32 to = es[q].to;
        if (t + es[q].lat > ready[to])
          ready[to] = t + es[q].lat;
        if (!--npred[to])
          cand.push(to);
      }
    }
    after = simulate(order, s, succ0, es, bk);
    if (after >= before) {
      after = before;
      for (u32 k = 0; k < n; k++)
        order[k] = k;
    }
  }

  // a barrier's condition code writer right before it stays there (fusion)
  RIVR_NOINLINE void glue() {
    for (u32 b = 0; b < f.blocks.n; b++)
      for (u32 i = first[b] + 1; i < first[b + 1]; i++) {
        Node& br = nodes[i];
        Node& p = nodes[i - 1];
        if (!br.barrier || p.barrier)
          continue;
        for (u32 j = br.r0; j < br.r0 + br.nu; j++)
          for (u32 k = p.r0 + p.nu; k < p.r0 + p.nu + p.nd; k++)
            if (regs[j] >= maxReg && regs[j] == regs[k])
              p.barrier = true;
      }
  }

  // a region with in-order vector or scalar FP operations
  RIVR_NOINLINE bool vector(u32 s, u32 e) {
    for (u32 k = s; k < e; k++) {
      u8 c = nodes[k].cls;
      if ((C.vecInOrder & 1) && (c == OC_VALU || c == OC_VMUL || c == OC_VFP))
        return true;
      if ((C.vecInOrder & 2) && (c == OC_FADD || c == OC_FMUL || c == OC_FMA || c == OC_FDIV || c == OC_FLOAD))
        return true;
    }
    return false;
  }

  // out of order, a loop's next pass waits on the values carried into it
  // rather than on its branch: live-out defs of registers the region reads first
  RIVR_NOINLINE void recurrences(u32 b, u32 e) {
    carried.clear();
    if (!C.ooo || !exposed.n)
      return;
    liveEnd.resize(words);
    for (u32 w = 0; w < words; w++)
      liveEnd[w] = liveOut[b * words + w];
    for (u32 i = first[b + 1]; i-- > e;) {
      Node& n = nodes[i];
      for (u32 j = n.r0 + n.nu; j < n.r0 + n.nu + n.nd; j++)
        liveEnd[regs[j] >> 6] &= ~(1ull << (regs[j] & 63));
      for (u32 j = n.r0; j < n.r0 + n.nu; j++)
        liveEnd[regs[j] >> 6] |= 1ull << (regs[j] & 63);
    }
    for (const Edge& x : exposed)
      if (lastLive[x.from] != NONE && lastDef[x.from] == lastLive[x.from] && (liveEnd[x.from >> 6] >> (x.from & 63) & 1))
        carried.push(Edge{lastLive[x.from], x.to, defLat(lastLive[x.from], x.from)});
  }

  RIVR_NOINLINE void run(u64* est) {
    collect();
    if (C.ooo && !C.group && !est && !vector(0, nodes.n))
      return;
    if (C.fuse)
      glue();
    liveness();
    stamp.assign(nres, NONE);
    lastLive.resize(nres);
    useHead.resize(nres);
    deadHead.resize(nres);
    lastDef.resize(nres);
    Vec<u32>& order = rOrder;
    Vec<u32>& seq = rSeq;
    Vec<u32>& at = rAt;
    Vec<MInst>& out = rOut;
    u32 region = 0;
    for (u32 b = 0; b < f.blocks.n; b++) {
      Vec<MInst>& in = f.blocks[b].insts;
      // the block's nodes in their new order
      seq.clear();
      gslot = 0;
      bool mod = false;
      for (u32 s = first[b]; s < first[b + 1];) {
        if (nodes[s].barrier) {
          if (C.group)
            gslot = advance(nodes[s], gslot);
          seq.push(s++);
          continue;
        }
        u32 e = s;
        while (e < first[b + 1] && !nodes[e].barrier)
          e++;
        u32 before = 0, after = 0;
        if (e - s == 1 && C.group)
          gslot = advance(nodes[s], gslot);
        if (e - s > 1 && (!C.ooo || C.group || vector(s, e))) {
          blk = &in;
          build(s, e, region++);
          recurrences(b, e);
          listSchedule(s, e, order, before, after);
          bool changed = false;
          for (u32 k = 0; k < order.n; k++) {
            seq.push(s + order[k]);
            changed |= order[k] != k;
          }
          if (changed) {
            mod = true;
            // an access now before its base's add takes the constant
            at.resize(order.n);
            for (u32 k = 0; k < order.n; k++)
              at[order[k]] = k;
            for (u32 k = 0; k < order.n; k++) {
              Node& x = nodes[s + k];
              if (x.brk != NONE && at[k] < at[x.brk - s])
                in[x.pos].imm += nodes[x.brk].incK;
            }
          }
        } else {
          for (u32 k = s; k < e; k++) {
            seq.push(k);
            before += nodes[k].lat;
          }
          after = before;
        }
        if (est) {
          est[0] += before;
          est[1] += after;
        }
        s = e;
      }
      if (!mod)
        continue;
      // each node followed by the debug markers after it
      out.clear();
      out.reserve(in.n);
      for (u32 p = 0; p < in.n && (in[p].flags & MF_DBG); p++)
        out.push(in[p]);
      for (u32 k : seq)
        for (u32 p = nodes[k].pos; p < in.n && (p == nodes[k].pos || (in[p].flags & MF_DBG)); p++)
          out.push(in[p]);
      in.resize(out.n);
      for (u32 p = 0; p < out.n; p++)
        in[p] = out[p];
    }
  }
};

}  // namespace

// out-of-order models are not scheduled (on the out-of-order host it
// gained nothing, README.md, CPU models), but their in-order vector unit's regions
// and those issuing from dispatch groups
bool schedule(MFunc& f, Target& T, const CpuModel& C, u64* est) {
  if (!C.cost || (C.ooo && !C.vecInOrder && !C.group))
    return false;
  static SchedPool pool;
  Sched s(f, T, C, pool);
  s.run(est);
  return true;
}

// each value through memory has a temporary slot of its own, so the
// scheduler sees no false dependences between them; afterwards the slots of
// one block share by interval coloring in the final order (Chaitin's
// interference of live ranges, here intervals in one block: first fit)
void shareTempSlots(MFunc& f) {
  u32 ns = f.slots.n;
  bool hasTemp = false;
  for (u32 s = 0; s < ns; s++)
    if (f.slots[s].temp) {
      hasTemp = true;
      break;
    }
  if (!hasTemp)
    return;
  Vec<i32> blk;
  Vec<u32> last, map, busy;
  blk.assign(ns, -1);
  last.resize(ns);
  map.resize(ns);
  busy.resize(ns);
  bool any = false;
  for (u32 b = 0; b < f.blocks.n; b++)
    for (u32 k = 0; k < f.blocks[b].insts.n; k++) {
      const MInst& m = f.blocks[b].insts[k];
      if (!(m.flags & MF_FRAME) || (m.flags & MF_DBG) || m.sym >= ns || !f.slots[m.sym].temp)
        continue;
      // accessed in several blocks: its own
      if (blk[m.sym] >= 0 && blk[m.sym] != (i32)b)
        f.slots[m.sym].temp = false;
      blk[m.sym] = (i32)b;
      last[m.sym] = k;
      any = true;
    }
  if (!any)
    return;
  Vec<u32> pool;  // the shared slots
  for (u32 s = 0; s < ns; s++)
    map[s] = ~0u;
  for (u32 b = 0; b < f.blocks.n; b++) {
    for (u32 p : pool)
      busy[p] = 0;
    for (u32 k = 0; k < f.blocks[b].insts.n; k++) {
      MInst& m = f.blocks[b].insts[k];
      if (!(m.flags & MF_FRAME) || (m.flags & MF_DBG) || m.sym >= ns || !f.slots[m.sym].temp)
        continue;
      u32 s = m.sym;
      if (map[s] == ~0u) {
        for (u32 p : pool)
          if (map[s] == ~0u && busy[p] <= k && f.slots[p].size == f.slots[s].size && f.slots[p].align == f.slots[s].align)
            map[s] = p;
        if (map[s] == ~0u) {
          map[s] = s;
          pool.push(s);
        }
        busy[map[s]] = last[s] + 1;
      }
      m.sym = map[s];
    }
  }
  for (u32 s = 0; s < ns; s++)
    if (f.slots[s].temp && map[s] != s) {
      f.slots[s].size = 0;
      f.slots[s].align = 1;
    }
}

#include "modsched.h"

bool moduloScheduleRaw(u32 n, const void* deps, u32 ndeps, size_t stride, u32 II,
                       bool (*fits)(u32, u32, void*), void (*take)(u32, u32, void*),
                       void* ctx, Vec<i64>& t) {
  if (!II)
    return false;
  auto dep = [&](u32 k) -> const ModDep& { return *(const ModDep*)((const u8*)deps + (size_t)k * stride); };
  Vec<i64> est;
  est.assign(n, 0);
  for (u32 it = 0;; it++) {
    bool ch = false;
    for (u32 k = 0; k < ndeps; k++) {
      const ModDep& d = dep(k);
      i64 x = est[d.from] + d.lat - (i64)II * d.dist;
      if (x > est[d.to]) {
        est[d.to] = x;
        ch = true;
      }
    }
    if (!ch)
      break;
    if (it >= n)
      return false;
  }
  Vec<u32> order;
  order.reserve(n);
  for (u32 j = 0; j < n; j++)
    order.push(j);
  msort(order, [&](u32 a, u32 b) { return est[a] < est[b] || (est[a] == est[b] && a < b); });
  const i64 NONE = INT64_MIN;
  t.assign(n, NONE);
  for (u32 u : order) {
    i64 lo = est[u], hi = INT64_MAX;
    for (u32 k = 0; k < ndeps; k++) {
      const ModDep& d = dep(k);
      if (d.to == u && t[d.from] != NONE) {
        i64 v = t[d.from] + d.lat - (i64)II * d.dist;
        if (v > lo)
          lo = v;
      }
      if (d.from == u && t[d.to] != NONE) {
        i64 v = t[d.to] - d.lat + (i64)II * d.dist;
        if (v < hi)
          hi = v;
      }
    }
    bool placed = false;
    for (i64 x = lo; x < lo + (i64)II && x <= hi && !placed; x++) {
      u32 row = (u32)(((x % (i64)II) + II) % II);
      if (!fits(row, u, ctx))
        continue;
      take(row, u, ctx);
      t[u] = x;
      placed = true;
    }
    if (!placed)
      return false;
  }
  return true;
}
