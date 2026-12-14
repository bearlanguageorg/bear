// rivr - target independent machine code emission driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/emit.h"
#include "codegen/cfg.h"
#include "codegen/target.h"

Emitter::Emitter(MFunc& fn, Obj& ob, bool bigEndian) : f(fn), o(ob), be(bigEndian) {}
Emitter::~Emitter() = default;

bool Target::enableExtTable(std::string_view name, const ExtEntry* tbl, u32 n, bool allowAll) {
  bool all = allowAll && name == "all", hit = false;
  for (u32 i = 0; i < n; i++)
    if (all || name == tbl[i].name) {
      ext |= tbl[i].ext;
      features |= tbl[i].features;
      hit = true;
    }
  return hit;
}

void Target::addRange(u8 cls, u32 lo, u32 hi, bool rev, bool alloc, i8 saved) {
  u32 n = hi - lo + 1;
  for (u32 k = 0; k < n; k++) {
    u32 r = rev ? hi - k : lo + k;
    ri.cls[r] = cls;
    if (alloc) {
      ri.order[cls].push(r);
      ri.allocatable.set(r);
    }
    if (saved > 0)
      ri.callerSaved.set(r);
    else if (saved < 0)
      ri.calleeSaved.set(r);
  }
}

void Target::addRegs(u8 cls, const u8* regs, u32 n, u32 base, bool alloc, i8 saved) {
  for (u32 i = 0; i < n; i++) {
    u32 r = base + regs[i];
    ri.cls[r] = cls;
    if (alloc) {
      ri.order[cls].push(r);
      ri.allocatable.set(r);
    }
    if (saved > 0)
      ri.callerSaved.set(r);
    else if (saved < 0)
      ri.calleeSaved.set(r);
  }
}

void Target::setRange(RegSet& s, u32 lo, u32 hi) {
  for (u32 r = lo; r <= hi; r++)
    s.set(r);
}

void Target::setScratch(u8 cls, u32 s0, u32 s1, u8 sFree) {
  ri.scratch[cls][0] = s0;
  ri.scratch[cls][1] = s1;
  ri.scratchFree[cls] = sFree;
}

void Target::initRegs(u8 cls, const u8* order, u32 nOrder, u32 base, u32 s0, u32 s1, u8 sFree) {
  addRegs(cls, order, nOrder, base);
  setScratch(cls, s0, s1, sFree);
}

void Emitter::b8(u32 v) { buf->push((u8)v); }
void Emitter::b16(u32 v) { putN(*buf, v, 2, be); }
void Emitter::b32(u32 v) { putN(*buf, v, 4, be); }
void Emitter::b64(u64 v) { putN(*buf, v, 8, be); }
void Emitter::reloc(u16 kind, u8 skind, u32 sym, i64 addend) {
  rel->push(Reloc{buf->n, kind, skind, sym, addend});
}

// Branches to a block of only a jump go to its target, such blocks nobody
// reaches any more are dropped, then jumps to the following block (past
// empty ones) disappear and conditional branches over one are inverted.
// Every transfer is explicit before this, so only jumps reach a block.
// Debug markers are no instructions here, -g keeps the code.
void Emitter::fallthrough() {
  u32 nb = f.blocks.n;
  // table entries and inline asm are no target instructions
  auto jump = [&](const MInst& m) { return m.op != OP_TABLE && m.op != OP_ASM && isJump(m); };
  auto cond = [&](const MInst& m) { return m.op != OP_TABLE && m.op != OP_ASM && isCondBr(m); };
  auto real = [&](u32 b, MInst** last) {
    u32 n = 0;
    for (MInst& m : f.blocks[b].insts)
      if (!(m.flags & MF_DBG)) {
        n++;
        *last = &m;
      }
    return n;
  };
  Vec<i32> to;
  to.resize(nb);
  for (u32 b = 0; b < nb; b++) {
    MInst* last = nullptr;
    to[b] = b && real(b, &last) == 1 && jump(*last) ? (i32)last->sym : -1;
  }
  auto final = [&](u32 b) {
    u32 x = b;
    for (u32 k = 0; k < nb && to[x] >= 0; k++)
      x = (u32)to[x];
    return to[x] >= 0 ? b : x;  // a cycle of jumps stays
  };
  Vec<u32> refs;
  refs.resize(nb);
  for (u32 b = 0; b < nb; b++)
    for (MInst& m : f.blocks[b].insts)
      if (!(m.flags & MF_DBG) && (m.op == OP_TABLE || jump(m) || cond(m))) {
        m.sym = final(m.sym);
        refs[m.sym]++;
      }
  for (u32 b = 1; b < nb; b++) {
    if (to[b] < 0 || refs[b])
      continue;
    Vec<MInst>& in = f.blocks[b].insts;
    u32 k = 0;
    for (MInst& m : in)
      if (m.flags & MF_DBG)
        in[k++] = m;
    in.resize(k);
  }
  // the block that follows b in the code, past empty ones
  auto next = [&](u32 b) {
    u32 x = b + 1;
    MInst* last;
    while (x < nb && !real(x, &last))
      x++;
    return x;
  };
  for (u32 b = 0; b < nb; b++) {
    Vec<MInst>& in = f.blocks[b].insts;
    i32 last = (i32)in.n - 1;
    while (last >= 0 && (in[(u32)last].flags & MF_DBG))
      last--;
    if (last < 0 || !jump(in[(u32)last]))
      continue;
    u32 nx = next(b);
    i32 prev = last - 1;
    while (prev >= 0 && (in[(u32)prev].flags & MF_DBG))
      prev--;
    if (in[(u32)last].sym == nx || in[(u32)last].sym == b + 1) {
      u32 t = in[(u32)last].sym;
      in.erase((u32)last);
      if (refs[t])
        refs[t]--;
      // merge a single-predecessor fall-through block into b so delay-slot
      // filling can reach across the elided jump
      if (t == b + 1 && nx == b + 1 && !refs[nx] && !blockAlign(nx) && (prev < 0 || !cond(in[(u32)prev])) &&
          (!f.frameAt.n || f.frameAt[b] == f.frameAt[nx])) {
        Vec<MInst>& ni = f.blocks[nx].insts;
        bool hasTab = false;
        for (const MInst& m : ni)
          hasTab |= m.op == OP_TABLE;
        if (!hasTab) {
          for (const MInst& m : ni)
            in.push(m);
          ni.clear();
          f.blocks[b].succs = std::move(f.blocks[nx].succs);
          b--;
        }
      }
      continue;
    }
    if (prev >= 0 && cond(in[(u32)prev]) && invertible(in[(u32)prev])) {
      MInst& br = in[(u32)prev];
      if (br.sym == nx || br.sym == b + 1) {
        invert(br);
        br.sym = in[(u32)last].sym;
        in.erase((u32)last);
      } else {
        // neither target follows: take the likelier branch on the conditional
        const MBlock& B = f.blocks[b];
        if (B.succs.n == 2 && B.weight.n == 2) {
          u32 s0 = final(B.succs[0]), s1 = final(B.succs[1]);
          if (s0 != s1 && ((br.sym == s0 && B.weight[1] > B.weight[0]) ||
                           (br.sym == s1 && B.weight[0] > B.weight[1]))) {
            invert(br);
            std::swap(br.sym, in[(u32)last].sym);
          }
        }
      }
    }
  }
}

// Block placement of the final code, after register allocation (whose
// linear order, the IR layout, keeps a loop's header first). Costs as in
// Calder and Grunwald (ASPLOS 1994), by the estimated edge frequencies
// (MBlock::weight): a taken branch 1, a jump 2 (an instruction and a taken
// branch), a fall-through 0. Chains by Pettis and Hansen's bottom-up
// placement (PLDI 1990): the costliest forward edges first join the tail
// of a chain to the head of another. Then a loop's run in a chain, from its
// header on, has the header's part moved behind a latch where that costs
// less (rotation: the latch falls into the header, the loop is entered by a
// jump), innermost loops first, and chains join again. From the entry's
// chain on, the next is the one the placed blocks reach by the heaviest
// edge; jump tables stay last.
void placeBlocks(MFunc& f, Target& T) {
  u32 nb = f.blocks.n;
  bool known = false;
  for (MBlock& b : f.blocks)
    known |= b.weight.n > 0;
  if (!known || nb < 3)
    return;
  Vec<i32> idom;
  Vec<u32> domIn, domOut;
  Vec<Vec<u32>> loops;
  bool cyclic = hasBackEdge(f);
  if (cyclic) {
    blockDominators(f, idom);
    blockDomTour(idom, domIn, domOut);
    naturalLoops(f, idom, loops, &domIn, &domOut);
  }
  auto w = [&](u32 b, u32 k) {
    const MBlock& B = f.blocks[b];
    return B.weight.n == B.succs.n ? B.weight[k] : 0.0;
  };
  // jump tables; blocks of only a jump, which emission bypasses (to: the
  // successors past them)
  Vec<u8> table, skip;
  table.resize(nb);
  skip.resize(nb);
  for (u32 b = 0; b < nb; b++) {
    u32 n = 0;
    const MInst* last = nullptr;
    for (const MInst& m : f.blocks[b].insts)
      if (!(m.flags & MF_DBG)) {
        table[b] |= m.op == OP_TABLE;
        last = &m;
        n++;
      }
    skip[b] = b && n == 1 && f.blocks[b].succs.n == 1 && last->op != OP_TABLE && last->op != OP_ASM && T.symKind(last->op) == SYM_BLOCK;
  }
  Vec<Vec<u32>> to;
  to.resize(nb);
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs) {
      for (u32 k = 0; k < nb && skip[s]; k++)
        s = f.blocks[s].succs[0];
      to[b].push(s);
    }
  struct Edge {
    double w;
    u32 from, to, seq;
  };
  Vec<Edge> es;
  for (u32 b = 0; b < nb; b++)
    for (u32 k = 0; k < to[b].n && !skip[b]; k++) {
      u32 s = to[b][k];
      if (s != b && s && !table[s] && !skip[s] && (!cyclic || !blockDominates(domIn, domOut, s, b)))
        es.push(Edge{w(b, k) * (to[b].n == 1 ? 2 : 1), b, s, es.n});
    }
  msort(es, [](const Edge& x, const Edge& y) { return x.w > y.w || (x.w == y.w && x.seq < y.seq); });
  // chains as linked blocks: next, prev, the chain's head and tail
  Vec<i32> next, prev, head, tail;
  next.assign(nb, -1);
  prev.assign(nb, -1);
  head.resize(nb);
  tail.resize(nb);
  for (u32 k = 0; k < nb; k++)
    head[k] = tail[k] = (i32)k;
  auto setHead = [&](u32 from, i32 c) {
    for (i32 x = (i32)from; x >= 0; x = next[(u32)x])
      head[(u32)x] = c;
  };
  auto join = [&]() {
    for (const Edge& e : es) {
      u32 hu = (u32)head[e.from], hv = (u32)head[e.to];
      if (hu == hv || (u32)tail[hu] != e.from || hv != e.to)
        continue;
      next[e.from] = (i32)e.to;
      prev[e.to] = (i32)e.from;
      tail[hu] = tail[hv];
      setHead(e.to, (i32)hu);
    }
  };
  join();
  // the cost of block b's branches followed by block nx (-1: none yet; the
  // heaviest successor heading another chain may join it later)
  auto cost = [&](i32 b, i32 nx) {
    if (b < 0)
      return 0.0;
    const Vec<u32>& S = to[(u32)b];
    u32 n = S.n;
    if (nx < 0) {
      double bw = -1;
      for (u32 k = 0; k < n; k++) {
        u32 s = S[k];
        if (s && !table[s] && head[s] == (i32)s && head[s] != head[(u32)b] && w((u32)b, k) > bw) {
          bw = w((u32)b, k);
          nx = (i32)s;
        }
      }
    }
    if (n == 1)
      return (i32)S[0] == nx ? 0.0 : 2 * w((u32)b, 0);
    if (n != 2 || S[0] == S[1])
      return 0.0;
    double a = w((u32)b, 0), c = w((u32)b, 1);
    if ((i32)S[0] == nx)
      return c;
    if ((i32)S[1] == nx)
      return a;
    // a conditional branch to the likelier, a jump to the other
    return a + c + (a < c ? a : c);
  };
  Vec<u32> byLoopSize, run;
  for (u32 l = 0; l < loops.n; l++)
    byLoopSize.push(l);
  msort(byLoopSize, [&](u32 x, u32 y) { return loops[x].n < loops[y].n; });
  Vec<u8> in;
  in.resize(nb);
  bool rotated = false;
  for (u32 l : byLoopSize) {
    const Vec<u32>& body = loops[l];
    u32 h = body[0];
    if (!h || skip[h])
      continue;
    in.fill(0);
    for (u32 b : body)
      in[b] = 1;
    run.clear();
    for (i32 x = (i32)h; x >= 0 && in[(u32)x]; x = next[(u32)x])
      run.push((u32)x);
    // run[0 .. j-1] moves behind latch run[m]: p, run[j .. m], run[0 .. j-1], nx
    i32 p = prev[h];
    u32 bj = 0, bm = 0;
    double best = 0;
    for (u32 m = 1; m < run.n; m++) {
      bool latch = false;
      for (u32 x : to[run[m]])
        latch |= x == h;
      if (!latch)
        continue;
      i32 nx = next[run[m]];
      for (u32 j = 1; j <= m; j++) {
        i32 a = (i32)run[j - 1], b = (i32)run[j], r = (i32)run[m];
        double d = cost(p, b) + cost(a, nx) + cost(r, (i32)h) - cost(p, (i32)h) - cost(a, b) - cost(r, nx);
        if (d < best) {
          best = d;
          bj = j;
          bm = m;
        }
      }
    }
    if (!bj)
      continue;
    u32 first = run[bj], last = run[bj - 1], r = run[bm];
    i32 nx = next[r];
    if (p >= 0)
      next[(u32)p] = (i32)first;
    prev[first] = p;
    next[r] = (i32)h;
    prev[h] = (i32)r;
    next[last] = nx;
    if (nx >= 0)
      prev[(u32)nx] = (i32)last;
    u32 c = (u32)head[h];
    if (c == h) {
      c = first;
      setHead(first, (i32)c);
      tail[c] = tail[h];
    }
    if (nx < 0)
      tail[c] = (i32)last;
    rotated = true;
  }
  if (rotated)
    join();
  // chains placed from the entry's, jump tables last
  Vec<Vec<u32>> out;
  out.resize(nb);
  for (u32 i = 0; i < es.n; i++)
    if (head[es[i].to] == (i32)es[i].to)
      out[es[i].from].push(i);
  Vec<u32> heap;
  auto pushHeap = [&](u32 v) {
    u32 i = heap.n;
    heap.push(v);
    while (i && heap[(i - 1) / 2] > v) {
      heap[i] = heap[(i - 1) / 2];
      i = (i - 1) / 2;
    }
    heap[i] = v;
  };
  auto popHeap = [&]() {
    u32 r = heap[0], v = heap.back();
    heap.pop();
    if (heap.n) {
      u32 i = 0;
      for (;;) {
        u32 l = 2 * i + 1, ri = l + 1, m = i;
        if (l < heap.n && heap[l] < v)
          m = l;
        if (ri < heap.n && heap[ri] < (m == i ? v : heap[m]))
          m = ri;
        if (m == i)
          break;
        heap[i] = heap[m];
        i = m;
      }
      heap[i] = v;
    }
    return r;
  };
  Vec<u8> placed;
  placed.resize(nb);
  Vec<u32> order;
  u32 scan = 0;
  for (u32 c = 0;;) {
    for (i32 x = (i32)c; x >= 0; x = next[(u32)x]) {
      placed[(u32)x] = 1;
      order.push((u32)x);
      for (u32 i : out[(u32)x])
        if (!placed[es[i].to])
          pushHeap(i);
    }
    i32 pick = -1;
    while (heap.n) {
      u32 i = popHeap();
      if (!placed[es[i].to]) {
        pick = (i32)es[i].to;
        break;
      }
    }
    for (; scan < nb && pick < 0; scan++)
      if (!placed[scan] && !table[scan] && !skip[scan] && head[scan] == (i32)scan)
        pick = (i32)scan;
    if (pick < 0)
      break;
    c = (u32)pick;
  }
  for (u32 k = 0; k < nb; k++)
    if (skip[k])
      order.push(k);
  for (u32 k = 0; k < nb; k++)
    if (table[k])
      order.push(k);
  if (order.n != nb)
    return;
  bool same = true;
  for (u32 k = 0; k < nb; k++)
    same &= order[k] == k;
  if (same)
    return;
  // the blocks in their new order, block references renamed
  Vec<u32> pos;
  pos.resize(nb);
  for (u32 k = 0; k < nb; k++)
    pos[order[k]] = k;
  Vec<MBlock> blocks;
  blocks.resize(nb);
  for (u32 k = 0; k < nb; k++)
    blocks[k] = std::move(f.blocks[order[k]]);
  f.blocks = std::move(blocks);
  for (MBlock& b : f.blocks) {
    for (u32& x : b.succs)
      x = pos[x];
    for (MInst& m : b.insts)
      if (!(m.flags & MF_DBG) && m.op != OP_ASM && (m.op == OP_TABLE || T.symKind(m.op) == SYM_BLOCK)) {
        m.sym = pos[m.sym];
        // a relative entry's base: its own table
        if (m.op == OP_TABLE)
          m.aux = pos[m.aux];
      }
  }
  if (f.frameAt.n) {
    Vec<u8> at;
    for (u32 k = 0; k < nb; k++)
      at.push(f.frameAt[order[k]]);
    f.frameAt = std::move(at);
  }
}

// the cost of block B's branches to the blocks to (B's successors past
// blocks of only a jump) when block nx follows it, as placeBlocks'
static double branchCost(const MBlock& B, const Vec<u32>& to, u32 nx, double scale) {
  if (B.weight.n != B.succs.n || !to.n)
    return 0;
  if (to.n == 1)
    return to[0] == nx ? 0 : 2 * B.weight[0] * scale;
  if (to.n != 2 || to[0] == to[1])
    return 0;
  double a = B.weight[0] * scale, c = B.weight[1] * scale;
  if (to[0] == nx)
    return c;
  if (to[1] == nx)
    return a;
  return a + c + (a < c ? a : c);
}

// Tail duplication after the placement (Mueller and Whalley, "Avoiding
// unconditional jumps by code replication", PLDI 1992): a block's only
// transfer, a jump to a block of at most TAIL_DUP instructions that does not
// follow it and runs at least as often as the function is entered, becomes
// a copy of that block placed after it where the costs of placeBlocks fall;
// the copy takes the jump's share of the block's weights. Blocks nothing
// reaches any more are dropped.
const u32 TAIL_DUP = 4;
void duplicateTails(MFunc& f, Target& T) {
  u32 nb = f.blocks.n;
  if (nb < 2)
    return;
  auto real = [](const MInst& m) { return !(m.flags & MF_DBG); };
  auto toBlock = [&](const MInst& m) { return m.op != OP_TABLE && m.op != OP_ASM && T.symKind(m.op) == SYM_BLOCK; };
  Vec<u32> len;
  Vec<i32> lastAt;
  Vec<u8> skip, ok;
  len.resize(nb);
  lastAt.resize(nb);
  skip.resize(nb);
  ok.resize(nb);
  for (u32 b = 0; b < nb; b++) {
    const MBlock& B = f.blocks[b];
    len[b] = 0;
    lastAt[b] = -1;
    ok[b] = b && !(f.frameAt.n && f.frameAt[b] == FA_SAVE);
    for (u32 j = 0; j < B.insts.n; j++)
      if (real(B.insts[j])) {
        len[b]++;
        lastAt[b] = (i32)j;
        ok[b] &= B.insts[j].op != OP_TABLE && B.insts[j].op != OP_ASM && !(B.insts[j].flags & MF_HERE);
      }
    skip[b] = b && len[b] == 1 && B.succs.n == 1 && toBlock(B.insts[(u32)lastAt[b]]);
    // every transfer explicit, the weights known
    ok[b] &= len[b] && len[b] <= TAIL_DUP && !skip[b] && (!B.succs.n || (toBlock(B.insts[(u32)lastAt[b]]) && B.weight.n == B.succs.n));
  }
  auto fwd = [&](u32 s) {
    for (u32 k = 0; k < nb && skip[s]; k++)
      s = f.blocks[s].succs[0];
    return s;
  };
  Vec<Vec<u32>> to;
  Vec<double> in;
  to.resize(nb);
  in.assign(nb, 0);
  for (u32 b = 0; b < nb; b++) {
    const MBlock& B = f.blocks[b];
    for (u32 k = 0; k < B.succs.n; k++) {
      u32 s = fwd(B.succs[k]);
      to[b].push(s);
      ok[b] &= s != b;
      if (!skip[b] && B.weight.n == B.succs.n)
        in[s] += B.weight[k];
    }
  }
  // the block that follows b in the code
  Vec<u32> nxt;
  nxt.resize(nb);
  for (u32 b = nb, x = nb; b-- > 0;) {
    nxt[b] = x;
    if (len[b] && !skip[b])
      x = b;
  }
  // jumps estimated to run less often than the function is entered stay
  double entry = 0;
  for (double x : f.blocks[0].weight)
    entry += x;
  if (entry <= 0)
    return;
  Vec<i32> copyOf;
  copyOf.assign(nb, -1);
  Vec<u8> src;
  src.assign(nb, 0);
  Vec<MBlock> copies;
  Vec<u32> copyFrom;
  for (u32 p = 0; p < nb; p++) {
    MBlock& P = f.blocks[p];
    if (skip[p] || !len[p] || P.succs.n != 1 || P.weight.n != 1 || src[p] || !toBlock(P.insts[(u32)lastAt[p]]))
      continue;
    u32 s = to[p][0];
    double w = P.weight[0];
    if (s == nxt[p] || !ok[s] || copyOf[s] >= 0 || w < entry * (1 - 1e-6) || in[s] <= 0)
      continue;
    MBlock& S = f.blocks[s];
    double share = w < in[s] ? w / in[s] : 1;
    if (2 * w + branchCost(S, to[s], nxt[s], share) - branchCost(S, to[s], nxt[p], share) <= 0)
      continue;
    // the target's hazards where the code of p runs into the copy
    bool hazard = false;
    u32 da = 0;
    for (u32 j = (u32)lastAt[p]; j-- > 0 && da < TAIL_DUP && !hazard;) {
      if (!real(P.insts[j]))
        continue;
      u32 db = 0;
      for (const MInst& m : S.insts)
        if (real(m))
          hazard |= T.hazard(&P.insts[j], &m) > da + db++;
      da++;
    }
    if (hazard)
      continue;
    MBlock& C = copies.add();
    for (const MInst& m : S.insts)
      C.insts.push(m);
    for (u32 k = 0; k < S.succs.n; k++) {
      C.succs.push(S.succs[k]);
      C.weight.push(S.weight[k] * share);
      S.weight[k] *= 1 - share;
    }
    in[s] -= w;
    copyOf[p] = (i32)copyFrom.n;
    copyFrom.push(s);
    src[s] = 1;
  }
  if (!copies.n)
    return;
  // blocks still reached: from the entry, by references and successors
  Vec<u32> refs;
  refs.assign(nb, 0);
  refs[0] = 1;
  auto count = [&](const MBlock& B) {
    for (u32 s : B.succs)
      refs[s]++;
    for (const MInst& m : B.insts)
      if (real(m) && m.op != OP_ASM && (m.op == OP_TABLE || T.symKind(m.op) == SYM_BLOCK))
        refs[m.sym]++;
  };
  for (u32 b = 0; b < nb; b++)
    count(f.blocks[b]);
  for (u32 p = 0; p < nb; p++)
    if (copyOf[p] >= 0) {
      const MBlock& P = f.blocks[p];
      refs[P.succs[0]]--;
      refs[P.insts[(u32)lastAt[p]].sym]--;
    }
  for (const MBlock& C : copies)
    count(C);
  Vec<u32> pos, cpos;
  pos.resize(nb);
  cpos.resize(copies.n);
  Vec<u8> dead;
  dead.resize(nb);
  u32 n = 0;
  for (u32 b = 0; b < nb; b++) {
    dead[b] = b && !refs[b] && src[b];
    pos[b] = n;
    n += !dead[b];
    if (copyOf[b] >= 0)
      cpos[(u32)copyOf[b]] = n++;
  }
  Vec<MBlock> blocks;
  blocks.resize(n);
  Vec<u8> at;
  for (u32 b = 0; b < nb; b++) {
    if (!dead[b]) {
      if (f.frameAt.n)
        at.push(f.frameAt[b]);
      blocks[pos[b]] = std::move(f.blocks[b]);
    }
    if (copyOf[b] >= 0) {
      u32 c = (u32)copyOf[b];
      if (f.frameAt.n)
        at.push(f.frameAt[copyFrom[c]]);
      blocks[cpos[c]] = std::move(copies[c]);
    }
  }
  for (MBlock& B : blocks) {
    for (u32& x : B.succs)
      x = pos[x];
    for (MInst& m : B.insts)
      if (real(m) && m.op != OP_ASM && (m.op == OP_TABLE || T.symKind(m.op) == SYM_BLOCK)) {
        m.sym = pos[m.sym];
        if (m.op == OP_TABLE)
          m.aux = pos[m.aux];
      }
  }
  for (u32 p = 0; p < nb; p++)
    if (copyOf[p] >= 0) {
      MBlock& P = blocks[pos[p]];
      u32 c = cpos[(u32)copyOf[p]];
      P.succs[0] = c;
      P.insts[(u32)lastAt[p]].sym = c;
    }
  f.blocks = std::move(blocks);
  if (f.frameAt.n)
    f.frameAt = std::move(at);
}

// fetch cycles of n bytes from address a, w bytes a cycle within aligned
// blocks of b bytes
static u32 fetchCycles(u32 a, u32 n, u32 w, u32 b) {
  u32 c = 0;
  while (n) {
    u32 s = b - a % b < n ? b - a % b : n;
    c += (s + w - 1) / w;
    a += s;
    n -= s;
  }
  return c;
}

void Emitter::run() {
  fallthrough();
  beforeDelaySlots();
  delaySlots();
  prepare();
  u32 nb = f.blocks.n;
  boff.resize(nb + 1);
  pad.assign(nb, 0);
  Vec<u8> head;
  head.assign(nb, 0);
  // -Os: no padding, functions at the instruction alignment
  u32 la = f.size ? 0 : f.loopAlign ? f.loopAlign
                                    : loopAlign(),
      ll = f.size ? 0 : loopLine(), fw = f.size ? 0 : f.fetch, fb = f.fetchBlock;
  u32 lp = f.loopAlign ? f.loopPad : loopPad();
  if (ll > o.textAlign)
    o.textAlign = ll;
  // loop heads: the first block with code of a natural loop, where its
  // iterations restart; not a cold block laid out later jumping back. A
  // loop's last block: the latest of its blocks branching back to its head
  Vec<u32> last, back;
  last.assign(nb, 0);
  back.resize(nb);
  if ((la || ll || fw) && hasBackEdge(f)) {
    Vec<i32> idom;
    Vec<Vec<u32>> loops;
    blockDominators(f, idom);
    naturalLoops(f, idom, loops);
    for (Vec<u32>& body : loops) {
      u32 top = nb;
      for (u32 b : body)
        for (MInst& m : f.blocks[b].insts)
          if (!(m.flags & MF_DBG) && b < top)
            top = b;
      for (u32 b : body)
        for (u32 j = 0; j < f.blocks[b].insts.n; j++) {
          MInst& m = f.blocks[b].insts[j];
          if (!(m.flags & MF_DBG) && m.op != OP_TABLE && m.op != OP_ASM && (isJump(m) || isCondBr(m)) && m.sym == top &&
              (!head[top] || b > last[top] || (b == last[top] && j > back[top]))) {
            head[top] = 1;
            last[top] = b;
            back[top] = j;
          }
        }
    }
  }
  // innermost loops (no other head within) of at most a line that would
  // cross one start at the next (the loop's size from the previous layout)
  Vec<u8> inner;
  inner.assign(nb, 0);
  if (ll || fw)
    for (u32 h = 1; h < nb; h++) {
      if (!head[h])
        continue;
      // a remainder loop runs fewer iterations than padding before it costs
      inner[h] = !f.blocks[h].rem;
      for (u32 b = h + 1; b <= last[h]; b++)
        if (head[b])
          inner[h] = 0;
    }
  // the fetch placement and the loop alignment pad where no instruction
  // runs the nops: before a block the code before does not fall into (a
  // jump, no successors), for a loop entered by falling through at the
  // nearest such block before it (the code between moves along) or before
  // the function (nb), one loop per place; a loop without one pads before
  // its head (970FX User's Manual 6.2: branch targets at fetch block
  // boundaries)
  Vec<u32> host, carry;
  host.assign(nb, ~0u);
  carry.assign(nb + 1, 0);
  if (fw || la || ll) {
    u32 gap = nb;
    bool falls = false, seen = false;
    Vec<u8> used;
    used.assign(nb + 1, 0);
    for (u32 b = 0; b < nb; b++) {
      const MInst* lastM = nullptr;
      for (const MInst& m : f.blocks[b].insts)
        if (!(m.flags & MF_DBG))
          lastM = &m;
      if (!lastM)
        continue;
      if (seen && !falls)
        gap = b;
      if ((((fw || ll) && inner[b]) || (la && head[b] && b && !f.blocks[b].rem)) && !used[gap]) {
        used[gap] = 1;
        host[b] = gap;
      }
      falls = lastM->op != OP_TABLE && lastM->op != OP_ASM && !isJump(*lastM) && f.blocks[b].succs.n;
      seen = true;
    }
  }
  u32 fa = f.size ? codeAlign() : funcAlign() > la ? funcAlign()
                                                   : la;
  u32 base0 = (o.text.n + fa - 1) / fa * fa;
  base = base0;
  // span: an innermost loop's bytes; with a fetch model those fetched per
  // iteration, from the back edge's destination (from bytes past the head)
  // through its delay slot
  Vec<u32> span, from;
  span.assign(nb, 0);
  from.assign(nb, 0);
  for (u32 b = 0; b < nb; b++) {
    from[b] = list.n;
    for (MInst& m : f.blocks[b].insts)
      list.push(&m);
  }
  for (u32 h = 0; h < nb; h++)
    if (inner[h])
      back[h] += from[last[h]];
  from.fill(0);
  off.resize(list.n);
  size.resize(list.n);
  state.resize(list.n);
  Vec<u8> tmp;
  Vec<Reloc> dummy;
  buf = &tmp;
  rel = &dummy;
  for (u32 round = 0, changed = 1; changed; round++) {
    u32 pos = 0, k = 0;
    base = base0 + carry[nb];
    changed = 0;
    startPass();
    for (u32 b = 0; b < nb; b++) {
      u32 old = pad[b];
      pad[b] = 0;
      if (head[b] && b && la && !f.blocks[b].rem) {
        u32 p = (la - (base + pos) % la) % la;
        if (p <= lp)
          pad[b] = p;
      }
      pad[b] += carry[b];
      // the line placement settles in a few rounds, then stays
      if (inner[b] && round >= 8)
        pad[b] = old;
      else if (inner[b] && span[b] && (fw || ll)) {
        u32 q = 0;
        if (fw) {
          // the least padding to the fewest fetch cycles per iteration
          u32 best = ~0u;
          for (u32 p = 0; p < fb; p += codeAlign())
            if (u32 c = fetchCycles(base + pos + p + from[b], span[b], fw, fb); c < best) {
              best = c;
              q = p;
            }
        }
        // if that placement crosses an ll boundary (e.g. an 8 KiB page),
        // advance to the next ll boundary (which is also aligned to fb)
        if (ll && from[b] + span[b] <= ll && (base + pos + (fw ? q : pad[b])) % ll + from[b] + span[b] > ll)
          q = ll - (base + pos) % ll;
        if (host[b] == b || host[b] == ~0u) {
          if (fw || q > pad[b])
            pad[b] = q;
        } else if (q) {
          u32 m = ll > fb ? ll : fb;
          carry[host[b]] = (carry[host[b]] + q) % m;
          changed = 1;
        }
      }
      // a head the code before falls into moves along by padding at its host
      if (u32 g = host[b]; head[b] && g != b && g != ~0u && !((fw || ll) && inner[b])) {
        u32 m = ll > la ? ll : la;
        if (round < 8 && pad[b] % m) {
          carry[g] = (carry[g] + pad[b]) % m;
          changed = 1;
        }
        pad[b] = 0;
      }
      if (inner[b] && pad[b] != old)
        changed = 1;
      if (u32 ba = blockAlign(b))
        pad[b] += (ba - (base + pos + pad[b]) % ba) % ba;
      // jump tables align to their 4-byte entries (16-bit instructions before)
      if (f.blocks[b].insts.n && f.blocks[b].insts[0].op == OP_TABLE)
        pad[b] += (4 - (base + pos + pad[b]) % 4) % 4;
      pos += pad[b];
      boff[b] = pos;
      for (u32 j = 0; j < f.blocks[b].insts.n; j++, k++) {
        tmp.clear();
        dummy.clear();
        if (list[k]->op == OP_TABLE)
          b32(0);
        else if (list[k]->op == OP_ASM)
          for (u8 byte : (*f.asms)[list[k]->sym].bytes)
            b8(byte);
        else if (!(list[k]->flags & MF_DBG))
          encode(*list[k], state[k], pos);
        if (round && tmp.n != size[k])
          changed = 1;
        off[k] = pos;
        size[k] = tmp.n;
        pos += tmp.n;
      }
    }
    boff[nb] = pos;
    for (u32 h = 0; h < nb; h++)
      if (inner[h]) {
        u32 s = boff[last[h] + 1] - boff[h], a = 0;
        if (fw) {
          const MInst& m = *list[back[h]];
          a = (u32)(dest(m) - boff[h]);
          s = off[back[h]] + size[back[h]] + (m.ds & DS_SLOT ? slotBytes() : 0) - boff[h] - a;
        }
        if (s != span[h] || a != from[h]) {
          span[h] = s;
          from[h] = a;
          changed = 1;
        }
      }
    for (u32 i = 0; i < list.n; i++) {
      MInst& m = *list[i];
      if ((m.flags & MF_DBG) || m.op == OP_TABLE || m.op == OP_ASM || (!isJump(m) && !isCondBr(m)))
        continue;
      u8 need = relax(m, dest(m) - (i64)off[i]);
      if (need > state[i]) {
        state[i] = need;
        changed = 1;
      }
    }
  }
  while (o.text.n % fa)
    o.text.push(padByte());
  buf = &o.text;
  nops(carry[nb]);
  u32 start = o.text.n;
  base = start;
  startPass();
  rel = &o.relocs;
  ObjFunc& of = o.funcs[f.index];
  u32 lastLine = 0, lastFile = 0;
  // variable ranges follow the markers and end at block boundaries
  Vec<i32> open;
  auto closeVar = [&](u32 v) {
    if (v >= open.n || open[v] < 0)
      return;
    of.vars[(u32)open[v]].end = o.text.n;
    open[v] = -1;
  };
  Vec<u8> blockStart;
  Vec<u32> padAt;
  blockStart.resize(list.n + 1);
  padAt.assign(list.n + 1, 0);
  Vec<u32> blockAt;
  blockAt.resize(list.n + 1);
  for (u32 b = 0, s = 0; b < f.blocks.n; s += f.blocks[b++].insts.n) {
    blockStart[s] = 1;
    padAt[s] += pad[b];
    blockAt[s] = b;
  }
  // a shrink-wrapped frame: the CFI state each block's code starts in, the
  // body's within the frame's region, else the entry's
  bool wrapped = f.frameAt.n, body = false, first = false;
  u32 cb = 0;
  auto ends = [&]() {
    u8 a = f.frameAt[cb];
    if (!first && a != FA_NONE)
      body = a != FA_OUT;
  };
  for (u32 k = 0; k < list.n; k++) {
    const MInst& m = *list[k];
    if (padAt[k])
      nops(padAt[k]);
    u32 before = o.text.n;
    if (blockStart[k])
      for (u32 v = 0; v < open.n; v++)
        closeVar(v);
    if (wrapped && blockStart[k]) {
      if (k)
        ends();
      cb = blockAt[k];
      first = true;
    }
    if (wrapped && first && !(m.flags & MF_DBG) && m.op != OP_TABLE) {
      first = false;
      u8 a = f.frameAt[cb];
      bool want = a == FA_NONE ? body : a == FA_IN;
      if (want != body)
        for (CfiEvent e : want ? f.cfiBody : f.cfiEntry) {
          e.off = before;
          of.cfi.push(e);
        }
      body = want;
    }
    if (m.flags & MF_DBG) {
      closeVar(m.sym);
      if (dbgPieces(m)) {
        VarRange r{m.sym, before, before, (u8)dbgPieces(m), {0, 0}, {0, 0}, {0, 0}};
        for (u32 p = 0; p < r.pieces; p++) {
          r.kind[p] = (u8)dbgKind(m, p);
          i64 val = p ? m.coff : m.imm;
          switch (r.kind[p]) {
          case DK_REG: r.reg[p] = m.r[p]; break;
          case DK_SPILL: r.val[p] = f.slots[m.r[p]].offset - f.cfaFromSP; break;
          case DK_SLOTADDR: r.val[p] = f.slots[(u32)val].offset - f.cfaFromSP; break;
          default: r.val[p] = val;
          }
        }
        if (open.n <= m.sym) {
          u32 n = open.n;
          open.resize(m.sym + 1);
          for (u32 v = n; v < open.n; v++)
            open[v] = -1;
        }
        open[m.sym] = (i32)of.vars.n;
        of.vars.push(r);
      }
      continue;
    }
    // a row where the source line changes; one address keeps its last row
    if (m.line && (m.line != lastLine || m.file != lastFile)) {
      if (o.lines.n && o.lines.back().off == before)
        o.lines.back() = LineRow{before, m.file, m.line};
      else
        o.lines.push(LineRow{before, m.file, m.line});
      lastLine = m.line;
      lastFile = m.file;
    }
    if (m.cfi & CFI_REMEMBER)
      of.cfi.push(CfiEvent{before, CFI_REMEMBER, 0, 0});
    u32 nrel = o.relocs.n;
    if (m.op == OP_TABLE && m.imm)
      tableAbs(boff[m.sym]);
    else if (m.op == OP_TABLE)
      b32((u32)(boff[m.sym] - boff[m.aux]));
    else if (m.op == OP_ASM)
      for (u8 byte : (*f.asms)[m.sym].bytes)
        b8(byte);
    else
      encode(m, state[k], off[k]);
    if (m.flags & MF_HERE)
      for (u32 r = nrel; r < o.relocs.n; r++)
        o.relocs[r].addend += before - start;
    if (o.text.n - before != size[k])
      fatal("internal: instruction size changed during emission");
    u32 after = o.text.n;
    if (m.site && after > before) {
      if (of.sites.n && of.sites.back().site == m.site && of.sites.back().end == before)
        of.sites.back().end = after;
      else
        of.sites.push(SiteRange{m.site, before, after});
    }
    if (m.cfi & CFI_DEF)
      of.cfi.push(CfiEvent{after, CFI_DEF, 0, m.coff});
    if (m.cfi & CFI_SAVE)
      of.cfi.push(CfiEvent{after, CFI_SAVE, m.creg, (m.cfi & CFI_DEF) ? -m.coff : m.coff});
    if (m.cfi & CFI_RESTORE)
      of.cfi.push(CfiEvent{after, CFI_RESTORE, m.creg, 0});
    if (m.cfi & CFI_RESTATE)
      of.cfi.push(CfiEvent{after, CFI_RESTATE, 0, 0});
    if (m.cfi & CFI_WINDOW)
      of.cfi.push(CfiEvent{after, CFI_WINDOW, m.creg, m.coff});
    if (m.cfi & CFI_REG)
      of.cfi.push(CfiEvent{after, CFI_REG, m.creg, m.coff});
  }
  for (u32 v = 0; v < open.n; v++)
    closeVar(v);
  for (MSlot& s : f.slots)
    of.slotFb.push(s.offset - f.cfaFromSP);
  of.name = f.name;
  of.off = start;
  of.size = o.text.n - start;
  of.emitted = true;
  of.line = f.line;
  of.file = f.file;
}

void printMFunc(Target& T, IRModule& M, MFunc& f, FILE* out) {
  char b[REG_NAME_SIZE];
  fprintf(out, "%s:\t# frame %lld\n", S(f.name), (long long)f.frameSize);
  for (u32 bi = 0; bi < f.blocks.n; bi++) {
    fprintf(out, ".Lb%u:\n", bi);
    for (MInst& m : f.blocks[bi].insts) {
      if (m.flags & MF_DBG) {
        fprintf(out, "\t# dbg var %u, location %x\n", m.sym, m.aux);
        continue;
      }
      if (m.op == OP_TABLE) {
        if (m.imm)
          fprintf(out, "\t.long\t.Lb%u\n", m.sym);
        else
          fprintf(out, "\t.long\t.Lb%u - .Lb%u\n", m.sym, m.aux);
        continue;
      }
      if (m.op == OP_ASM) {
        fprintf(out, "\tasm\t");
        const Vec<u8>& bs = (*f.asms)[m.sym].bytes;
        for (u32 j = 0; j < bs.n; j++)
          fprintf(out, "%s0x%02x", j ? ", " : "", bs[j]);
        fputc('\n', out);
        continue;
      }
      fprintf(out, "\t%s", T.opName(m.op));
      const char* sep = "\t";
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++) {
        fprintf(out, "%s%s", sep, T.regName(m.r[j], b));
        if (m.index && j == m.index && m.shift)
          fprintf(out, " << %u", m.shift);
        sep = ", ";
        if (j + 1 == m.nd && m.nu)
          sep = " <- ";
      }
      if (m.imm || (m.flags & (MF_FRAME | MF_INARG)))
        fprintf(out, "%s%lld%s", sep, (long long)m.imm,
                m.flags & MF_FRAME ? "[slot]" : m.flags & MF_INARG ? "[inarg]"
                                                                   : ""),
            sep = ", ";
      if (m.flags & (MF_DATA | MF_PCREL))
        fprintf(out, "%s%s", sep, S(M.globals[m.sym].name)), sep = ", ";
      switch (T.symKind(m.op)) {
      case SYM_BLOCK: fprintf(out, "%s.Lb%u", sep, m.sym); break;
      case SYM_FUNC: fprintf(out, "%s%s", sep, S(M.funcs[m.sym]->name)); break;
      case SYM_DATA: fprintf(out, "%s%s", sep, S(M.globals[m.sym].name)); break;
      default: break;
      }
      fputc('\n', out);
    }
  }
  fputc('\n', out);
}

#ifdef RIVR_BACKEND_MIPS
static Target* mkMIPS() { return targetMIPS(true, false); }
static Target* mkMIPSEL() { return targetMIPS(false, false); }
static Target* mkMIPS64() { return targetMIPS(true, true); }
static Target* mkMIPS64EL() { return targetMIPS(false, true); }
#endif

Target* targetByName(std::string_view name) {
  static const struct {
    const char* name;
    const char* backend;
    Target* (*make)();
  } targets[] = {
#ifdef RIVR_BACKEND_RISCV
      {"rv64", "riscv", targetRV64},
      {"rv64-krnl", "riscv", targetRV64Krnl},
#else
      {"rv64", "riscv", nullptr},
      {"rv64-krnl", "riscv", nullptr},
#endif
#ifdef RIVR_BACKEND_ARM
      {"arm64", "arm", targetARM64},
      {"arm64-macos", "arm", targetARM64MacOS},
      {"arm64-krnl", "arm", targetARM64Krnl},
#else
      {"arm64", "arm", nullptr},
      {"arm64-macos", "arm", nullptr},
      {"arm64-krnl", "arm", nullptr},
#endif
#ifdef RIVR_BACKEND_X86
      {"x86-64", "x86", targetX86_64},
      {"x86-64-macos", "x86", targetX86_64MacOS},
      {"x86-64-krnl", "x86", targetX86_64Krnl},
      {"x86-64-windows", "x86", targetX86_64Windows},
      {"i386", "x86", targetI386},
      {"i386-krnl", "x86", targetI386Krnl},
      {"i386-windows", "x86", targetI386Windows},
#else
      {"x86-64", "x86", nullptr},
      {"x86-64-macos", "x86", nullptr},
      {"x86-64-krnl", "x86", nullptr},
      {"x86-64-windows", "x86", nullptr},
      {"i386", "x86", nullptr},
      {"i386-krnl", "x86", nullptr},
      {"i386-windows", "x86", nullptr},
#endif
#ifdef RIVR_BACKEND_PPC
      {"ppc64", "ppc", targetPPC64},
      {"ppc64be", "ppc", targetPPC64BE},
      {"ppc64-krnl", "ppc", targetPPC64Krnl},
      {"ppc", "ppc", targetPPC32},
      {"ppc-krnl", "ppc", targetPPC32Krnl},
#else
      {"ppc64", "ppc", nullptr},
      {"ppc64be", "ppc", nullptr},
      {"ppc64-krnl", "ppc", nullptr},
      {"ppc", "ppc", nullptr},
      {"ppc-krnl", "ppc", nullptr},
#endif
#ifdef RIVR_BACKEND_IA64
      {"ia64", "ia64", targetIA64},
#else
      {"ia64", "ia64", nullptr},
#endif
#ifdef RIVR_BACKEND_ARM32
      {"arm", "arm32", targetARM32},
#else
      {"arm", "arm32", nullptr},
#endif
#ifdef RIVR_BACKEND_ALPHA
      {"alpha", "alpha", targetAlpha},
#else
      {"alpha", "alpha", nullptr},
#endif
#ifdef RIVR_BACKEND_MIPS
      {"mips", "mips", mkMIPS},
      {"mipsel", "mips", mkMIPSEL},
      {"mips64", "mips", mkMIPS64},
      {"mips64el", "mips", mkMIPS64EL},
      {"mips64-krnl", "mips", targetMIPS64Krnl},
#else
      {"mips", "mips", nullptr},
      {"mipsel", "mips", nullptr},
      {"mips64", "mips", nullptr},
      {"mips64el", "mips", nullptr},
      {"mips64-krnl", "mips", nullptr},
#endif
#ifdef RIVR_BACKEND_SPARC
      {"sparc", "sparc", targetSPARC},
      {"sparc64", "sparc", targetSPARC64},
      {"sparc64-krnl", "sparc", targetSPARC64Krnl},
#else
      {"sparc", "sparc", nullptr},
      {"sparc64", "sparc", nullptr},
      {"sparc64-krnl", "sparc", nullptr},
#endif
#ifdef RIVR_BACKEND_M68K
      {"m68k", "m68k", targetM68K},
#else
      {"m68k", "m68k", nullptr},
#endif
#ifdef RIVR_BACKEND_HPPA
      {"hppa", "hppa", targetHPPA},
      {"hppa64", "hppa", targetHPPA64},
#else
      {"hppa", "hppa", nullptr},
      {"hppa64", "hppa", nullptr},
#endif
#ifdef RIVR_BACKEND_SH
      {"sh4", "sh", targetSH4},
#else
      {"sh4", "sh", nullptr},
#endif
#ifdef RIVR_BACKEND_I860
      {"i860", "i860", targetI860},
#else
      {"i860", "i860", nullptr},
#endif
#ifdef RIVR_BACKEND_AVR
      {"avr", "avr", targetAVR},
#else
      {"avr", "avr", nullptr},
#endif
#ifdef RIVR_BACKEND_BFIN
      {"bfin", "bfin", targetBFIN},
#else
      {"bfin", "bfin", nullptr},
#endif
  };
  for (const auto& t : targets)
    if (name == t.name) {
      if (!t.make)
        fatal("target '%.*s' is not built in (rebuild with BACKENDS=%s)", (int)name.size(), name.data(), t.backend);
      return t.make();
    }
  return nullptr;
}

u32 Target::regByName(std::string_view n) const {
  if (n.empty())
    return ~0u;
  char buf[REG_NAME_SIZE], vbuf[REG_NAME_SIZE];
  for (u32 r = 0; r < NPHYS; r++) {
    const char* s = const_cast<Target*>(this)->regName(r, buf);
    if (!s || !s[0])
      continue;
    snprintf(vbuf, sizeof vbuf, "v%u", r - VREG0);
    std::string_view rn(s);
    if (rn == vbuf)
      continue;
    if (rn == n)
      return r;
    if ((rn[0] == '%' || rn[0] == '$') && svSub(rn, 1) == n)
      return r;
  }
  return ~0u;
}

void foldCmpZero(Target& t, MFunc& f, u32 flagsRes, CmpFold& cf) {
  Vec<u32> uses, defs;
  SchedInfo si;
  for (MBlock& mb : f.blocks) {
    Vec<u8> kill;
    kill.assign(mb.insts.n, 0);
    bool any = false;
    for (u32 k = 0; k < mb.insts.n; k++) {
      if (mb.insts[k].flags & MF_DBG)
        continue;
      u32 r0 = ~0u, r1 = ~0u;
      if (!cf.isCmp(mb, k, r0, r1))
        continue;
      for (u32 j = k; j-- > 0;) {
        MInst& p = mb.insts[j];
        if (kill[j] || (p.flags & MF_DBG))
          continue;
        if (cf.isBarrier(p.op))
          break;
        si = SchedInfo{};
        t.schedInfo(p, si);
        if (hasSchedRes(si.uses, flagsRes))
          break;
        int rc = cf.tryFold(mb, kill, j, k, hasSchedRes(si.defs, flagsRes));
        if (rc > 0) {
          kill[k] = 1;
          any = true;
          break;
        }
        if (rc < 0)
          break;
        uses.clear();
        defs.clear();
        bool clob = false;
        t.operands(p, uses, defs, clob);
        bool hit = clob;
        for (u32 d : defs)
          if (d == r0 || d == r1)
            hit = true;
        if (hit)
          break;
      }
    }
    if (any) {
      u32 w = 0;
      for (u32 k = 0; k < mb.insts.n; k++)
        if (!kill[k])
          mb.insts[w++] = mb.insts[k];
      mb.insts.n = w;
    }
  }
}

bool Target::applySched(const MInst& m, SchedInfo& s, const u16* tbl, u32 n, bool checkData) {
  if (m.op >= n)
    return false;
  u16 e = tbl[m.op];
  if (!e)
    return false;
  s.cls = (u8)(e & 31);
  bool ld = (e >> 5) & 1, st = (e >> 6) & 1;
  if (ld || st) {
    s.load = ld;
    s.store = st;
    u32 sc = (e >> 7) & 7;
    s.bytes = sc ? (u8)(1u << (sc - 1)) : 0;
    i8 base = st && !ld ? 0 : 1;
    if (checkData && (m.flags & MF_DATA))
      base = -1;
    if (base >= 0 && base < m.nd + m.nu) {
      s.base = base;
      s.addr = (u8)(1 << base | (m.index ? 1 << m.index : 0));
    } else if (m.index) {
      s.addr = (u8)(1 << m.index);
    }
  }
  u32 um = (e >> 10) & 7, dm = (e >> 13) & 7;
  for (u32 k = 0; k < 3; k++) {
    if (um >> k & 1)
      s.uses.push(RES0 + k);
    if (dm >> k & 1)
      s.defs.push(RES0 + k);
  }
  return true;
}
