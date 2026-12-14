// rivr - i386 x87 stackifier
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The register allocator assigns x87 values to the virtual registers
// FP0-FP6 like any other class; this pass turns them into stack code, the
// method of LLVM's X86FloatingPoint pass (lib/Target/X86/X86FloatingPoint.
// cpp): per instruction the operands are brought to the top with fxch or
// copied with fld st(i), results are pushed, values die where liveness
// ends them (fstp st(i) removes one below the top). Blocks joined by edges
// form bundles (the connected components of block entries and exits,
// LLVM's EdgeBundles) that share one fixed stack order for the registers
// live into any of their blocks; the first block to leave or enter a
// bundle fixes it, the others shuffle to it before their terminators
// (missing registers get a dummy 0, dead ones are popped). Calls and
// returns see an empty stack, a float result in st(0) only.
#include "x86.h"
#include "codegen/frame.h"

namespace x86 {

namespace {

u8 bit(u32 r) { return (u8)(1u << (r - FP0)); }

// an instruction on mm registers, which alias the x87 stack
bool mmxInst(const MInst& m) {
  if (m.flags & MF_DBG)
    return false;
  for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
    if (isMM(m.r[j]))
      return true;
  return false;
}
bool emms(const MInst& m) { return m.op == EMMS || m.op == FEMMS; }

struct Stackifier {
  X86& T;
  MFunc& f;
  u32 nb;
  Vec<u8> liveIn, liveOut;
  Vec<u32> parent;  // union-find over block entries 2b and exits 2b + 1
  struct Bundle {
    static constexpr bool relocatable = true;
    u8 mask = 0;
    bool fixed = false;
    Vec<u32> order;
  };  // order bottom first
  Vec<Bundle> bundles;
  Vec<u32> stk;  // the stack, bottom first: st(0) is stk.back()
  Vec<MInst>* out = nullptr;
  MInst at;  // source position of the code being emitted
  Vec<u32> uses, defs;

  Stackifier(X86& t, MFunc& fn) : T(t), f(fn), nb(fn.blocks.n) {}

  RIVR_NOINLINE u32 find(u32 x) {
    while (parent[x] != x)
      x = parent[x] = parent[parent[x]];
    return x;
  }
  RIVR_NOINLINE void fpOperands(const MInst& m, u8& u, u8& d) {
    uses.clear();
    defs.clear();
    bool clob;
    T.operands(m, uses, defs, clob);
    u = d = 0;
    for (u32 r : uses)
      if (isX87(r))
        u |= bit(r);
    for (u32 r : defs)
      if (isX87(r))
        d |= bit(r);
  }

  RIVR_NOINLINE void liveness() {
    liveIn.resize(nb);
    liveOut.resize(nb);
    liveIn.fill(0);
    liveOut.fill(0);
    Vec<u8> gen, kill;
    gen.resize(nb);
    kill.resize(nb);
    for (u32 b = 0; b < nb; b++) {
      u8 g = 0, k = 0;
      for (MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        u8 u, d;
        fpOperands(m, u, d);
        g |= u & ~k;
        k |= d;
      }
      gen[b] = g;
      kill[b] = k;
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (u32 b = nb; b-- > 0;) {
        u8 o = 0;
        for (u32 s : f.blocks[b].succs)
          o |= liveIn[s];
        u8 i = gen[b] | (o & ~kill[b]);
        if (o != liveOut[b] || i != liveIn[b]) {
          liveOut[b] = o;
          liveIn[b] = i;
          changed = true;
        }
      }
    }
    parent.resize(2 * nb);
    for (u32 k = 0; k < 2 * nb; k++)
      parent[k] = k;
    for (u32 b = 0; b < nb; b++)
      for (u32 s : f.blocks[b].succs)
        parent[find(2 * b + 1)] = find(2 * s);
    bundles.resize(2 * nb);
    for (u32 b = 0; b < nb; b++)
      bundles[find(2 * b)].mask |= liveIn[b];
  }

  // --- stack operations, emitted before the instruction being translated ---
  RIVR_NOINLINE i32 pos(u32 r) {
    for (u32 k = 0; k < stk.n; k++)
      if (stk[k] == r)
        return (i32)(stk.n - 1 - k);
    return -1;
  }
  RIVR_NOINLINE void op(u16 o, u32 aux = 0, i64 imm = 0) {
    MInst m;
    m.op = o;
    m.aux = aux;
    m.imm = imm;
    m.line = at.line;
    m.file = at.file;
    m.site = at.site;
    out->push(m);
  }
  void raw(u32 bytes, u32 i = 0) { op(XSTK, bytes, i); }
  RIVR_NOINLINE void push(u32 r) {
    if (stk.n >= X87_DEPTH || (r != ~0u && pos(r) >= 0))
      fatal("internal: x87 stack overflow or fp%u twice in '%s'", r - FP0, S(f.name));
    stk.push(r);
  }
  RIVR_NOINLINE void toTop(u32 r) {
    i32 i = pos(r);
    if (i < 0)
      fatal("internal: x87 register fp%u not on the stack in '%s'", r - FP0, S(f.name));
    if (!i)
      return;
    raw(0xD9C8, (u32)i);  // fxch st(i)
    std::swap(stk[stk.n - 1], stk[stk.n - 1 - (u32)i]);
  }
  // fstp st(i): st(i) = st(0), pop
  RIVR_NOINLINE void drop(u32 r) {
    i32 i = pos(r);
    raw(0xDDD8, (u32)i);
    stk[stk.n - 1 - (u32)i] = stk.back();
    stk.pop();
  }
  RIVR_NOINLINE void dup(u32 r, u32 d) {
    raw(0xD9C0, (u32)pos(r));  // fld st(i)
    push(d);
  }
  void rename(u32 from, u32 to) { stk[stk.n - 1 - (u32)pos(from)] = to; }
  u8 onStack() {
    u8 m = 0;
    for (u32 r : stk)
      m |= bit(r);
    return m;
  }
  // exactly the registers of mask live: dead ones renamed to missing ones
  // (no code), popped, or missing ones loaded as 0 (LLVM's adjustLiveRegs)
  RIVR_NOINLINE void adjust(u8 mask) {
    u8 kill = onStack() & ~mask, def = mask & ~onStack();
    while (kill && def) {
      u32 k = FP0 + __builtin_ctz(kill), d = FP0 + __builtin_ctz(def);
      rename(k, d);
      kill &= kill - 1;
      def &= def - 1;
    }
    while (kill) {
      // the top first, it needs no store into a lower slot
      u32 k = kill & bit(stk.back()) ? stk.back() : FP0 + __builtin_ctz(kill);
      drop(k);
      kill &= ~bit(k);
    }
    for (; def; def &= def - 1) {
      raw(0xD9EE);  // fldz
      push(FP0 + __builtin_ctz(def));
    }
  }
  // the stack in the fixed order (LLVM's shuffleStackTop): from the bottom
  // up each position gets its register by two exchanges through st(0)
  RIVR_NOINLINE void shuffle(const Vec<u32>& order) {
    for (u32 k = 0; k < order.n; k++) {
      u32 want = order[k], old = stk[k];
      if (want == old)
        continue;
      toTop(want);
      if (k != stk.n - 1)
        toTop(old);
    }
  }

  RIVR_NOINLINE void finishBlock(u32 b) {
    if (!f.blocks[b].succs.n)
      return;
    Bundle& B = bundles[find(2 * b + 1)];
    adjust(B.mask);
    if (!B.mask)
      return;
    if (B.fixed) {
      shuffle(B.order);
      return;
    }
    B.fixed = true;
    for (u32 r : stk)
      B.order.push(r);
  }

  // the memory operand of x87 load or store m as an XMEM instruction
  RIVR_NOINLINE MInst memOp(const MInst& m, u32 opc, u32 digit) {
    MInst x = m;
    x.op = XMEM;
    x.aux = opc | digit << 8;
    x.nd = 0;
    x.cfi = 0;
    // drop the x87 registers: the load's def, the store's value, the
    // operation's def and operand (before the address)
    u32 skip = m.op == XLD || (m.flags & MF_DATA) ? 0 : 1, nx = m.op == XOPM ? 2 : 1;
    if (m.op == XOPM)
      skip = 0;
    u32 n = m.nd + m.nu, k = 0;
    for (u32 j = 0; j < n; j++)
      if (j < skip || j >= skip + nx)
        x.r[k++] = m.r[j];
    x.nu = (u8)k;
    if (m.index) {
      x.index = (u8)(m.index - (skip < m.index ? nx : 0));
      x.base = (u8)(m.base - (skip < m.base ? nx : 0));
    }
    return x;
  }
  RIVR_NOINLINE void emitMem(const MInst& m, u32 opc, u32 digit) { out->push(memOp(m, opc, digit)); }

  // the x87 forms: load and store opcode, digit by XKind; arithmetic
  // st(0) = st(0) op st(i), st(i) = st(i) op st(0) with pop, and their
  // reversed forms for sub and div (Intel SDM vol. 2, FADD, FSUB, FDIV)
  static void loadForm(u32 k, u32& opc, u32& dg) {
    static const u8 o[] = {0xD9, 0xDD, 0xDF, 0xDB, 0xDF, 0xDB}, d[] = {0, 0, 0, 0, 5, 5};
    opc = o[k];
    dg = d[k];
  }
  static void storeForm(u32 k, bool pop, u32& opc, u32& dg) {
    static const u8 o[] = {0xD9, 0xDD, 0xDF, 0xDB, 0xDF, 0xDB}, d[] = {2, 2, 2, 2, 6, 6};
    opc = o[k];
    dg = d[k] + (pop ? 1 : 0);
  }
  // st(0) = st(0) op st(i) (rev: st(i) op st(0)), D8 /r
  RIVR_NOINLINE static u32 opTop(u32 a, bool rev) {
    static const u16 f[] = {0xD8C0, 0xD8C8, 0xD8E0, 0xD8F0}, r[] = {0xD8C0, 0xD8C8, 0xD8E8, 0xD8F8};
    return rev ? r[a] : f[a];
  }
  // st(i) = st(i) op st(0) and pop (rev: st(0) op st(i)), DE /r
  RIVR_NOINLINE static u32 opPop(u32 a, bool rev) {
    static const u16 f[] = {0xDEC0, 0xDEC8, 0xDEE8, 0xDEF8}, r[] = {0xDEC0, 0xDEC8, 0xDEE0, 0xDEF0};
    return rev ? r[a] : f[a];
  }

  RIVR_NOINLINE void inst(MInst& m, u8 after) {
    // placeEmms put emms between MMX code and the x87 code after it
    if (mmxInst(m) || emms(m)) {
      if (stk.n)
        fatal("internal: x87 values live across MMX code in '%s'", S(f.name));
      out->push(m);
      return;
    }
    u8 u, d;
    fpOperands(m, u, d);
    auto dead = [&](u32 r) { return !(after & bit(r)); };
    // an operand dies here, also where the result takes its register
    auto kill = [&](u32 r) { return dead(r) || (d & bit(r)); };
    switch (m.op) {
    case XLD: {
      u32 opc, dg;
      loadForm(m.aux & 7, opc, dg);
      emitMem(m, opc, dg);
      push(m.r[0]);
      break;
    }
    case XCONST:
      raw(m.imm ? 0xD9E8 : 0xD9EE);
      push(m.r[0]);
      break;
    case XST: {
      u32 s = m.r[(m.flags & MF_DATA) ? 0 : 1], k = m.aux & 7, opc, dg;
      bool pop = kill(s), trunc = m.aux & XK_TRUNC;
      // 64-bit integers, 80-bit floats and fisttp have only the popping store
      if ((k == XK_I64 || k == XK_F80 || trunc) && !pop) {
        dup(s, ~0u);
        pop = true;
      } else
        toTop(s);
      storeForm(k, pop, opc, dg);
      // fisttp m16 DF /1, m32 DB /1, m64 DD /1 (SDM vol. 2A, FISTTP)
      if (trunc) {
        opc = k == XK_I64 ? 0xDD : opc;
        dg = 1;
      }
      emitMem(m, opc, dg);
      if (pop)
        stk.pop();
      break;
    }
    case P_XMV: {
      u32 dd = m.r[0], s = m.r[1];
      if (dd == s)
        break;
      if (kill(s))
        rename(s, dd);
      else if (!dead(dd))
        dup(s, dd);
      break;
    }
    // st(0) = st(0) op mem: D8 (f32), DC (f64) /0 add, /1 mul, /4 sub,
    // /5 subr, /6 div, /7 divr
    case XOPM: {
      u32 dd = m.r[0], a = m.r[1], o = m.aux & 7, rev = m.aux & XA_REV ? 1 : 0;
      static const u8 dg[] = {0, 1, 4, 6};
      if (kill(a)) {
        toTop(a);
        rename(a, dd);
      } else
        dup(a, dd);
      emitMem(m, (m.aux >> 4 & 7) == XK_F32 ? 0xD8 : 0xDC, dg[o] + (o >= XA_SUB ? rev : 0));
      break;
    }
    case XUN: {
      u32 dd = m.r[0], a = m.r[1];
      static const u16 ops[] = {0xD9E0, 0xD9E1, 0xD9FA};
      if (kill(a)) {
        toTop(a);
        rename(a, dd);
      } else
        dup(a, dd);
      raw(ops[m.aux]);
      break;
    }
    case XOP: {
      u32 dd = m.r[0], a = m.r[1], b = m.r[2], op = m.aux;
      if (a == b) {
        if (kill(a)) {
          toTop(a);
          rename(a, dd);
        } else
          dup(a, dd);
        raw(opTop(op, false), 0);
        break;
      }
      bool ka = kill(a), kb = kill(b);
      if (ka && kb) {
        // the result replaces the one not on top, the top popped
        if (pos(b) == 0) {
          raw(opPop(op, false), (u32)pos(a));
          stk.pop();
          rename(a, dd);
        } else {
          toTop(a);
          raw(opPop(op, true), (u32)pos(b));
          stk.pop();
          rename(b, dd);
        }
      } else if (ka) {
        if (pos(b) == 0)
          raw(opPop(op, false) - 0x0200, (u32)pos(a));
        else {
          toTop(a);
          raw(opTop(op, false), (u32)pos(b));
        }
        rename(a, dd);
      } else if (kb) {
        if (pos(a) == 0)
          raw(opPop(op, true) - 0x0200, (u32)pos(b));
        else {
          toTop(b);
          raw(opTop(op, true), (u32)pos(a));
        }
        rename(b, dd);
      } else {
        dup(a, dd);
        raw(opTop(op, false), (u32)pos(b));
      }
      break;
    }
    // st(0) = a against st(i) = b; fucomi sets the flags itself, fucom's
    // condition codes go to ax by fnstsw before a pop leaves them undefined
    case XCMP: {
      u32 a = m.r[0], b = m.r[1];
      toTop(a);
      bool ka = kill(a), kb = kill(b) && a != b;
      if (m.aux) {
        raw(ka ? 0xDFE8 : 0xDBE8, (u32)pos(b));
        if (ka)
          stk.pop();
      } else if (ka && kb && pos(b) == 1) {
        raw(0xDAE9);  // fucompp
        stk.pop();
        stk.pop();
        kb = false;
      } else {
        raw(ka ? 0xDDE8 : 0xDDE0, (u32)pos(b));
        if (ka)
          stk.pop();
      }
      if (!m.aux) {
        MInst s;
        s.op = FNSTSW;
        s.nd = 1;
        s.r[0] = RAX;
        s.line = at.line;
        s.file = at.file;
        s.site = at.site;
        out->push(s);
      }
      if (kb)
        drop(b);
      break;
    }
    default:
      if (u || (d & ~bit(FP0)) || ((d & bit(FP0)) && m.op != P_CALL && m.op != P_CALLR && m.op != WINCALL))
        fatal("internal: unexpected x87 operands of '%s'", T.opName(m.op));
      if (m.op == P_CALL || m.op == P_CALLR || m.op == WINCALL) {
        if (stk.n)
          fatal("internal: x87 values live across a call in '%s'", S(f.name));
        out->push(m);
        if (d)
          push(FP0);
      } else {
        out->push(m);
      }
      break;
    }
    // dead results and operands leave the stack
    for (u32 k = 0; k < stk.n;)
      if (dead(stk[k]))
        drop(stk[k]);
      else
        k++;
  }

  RIVR_NOINLINE void block(u32 b, Vec<u8>& done) {
    done[b] = 1;
    MBlock& mb = f.blocks[b];
    Bundle& B = bundles[find(2 * b)];
    stk.clear();
    if (B.mask && !B.fixed) {
      B.fixed = true;
      for (u8 m = B.mask; m; m &= m - 1)
        B.order.push(FP0 + __builtin_ctz(m));
    }
    for (u32 r : B.order)
      stk.push(r);
    Vec<MInst> res;
    out = &res;
    at = mb.insts.n ? mb.insts[0] : MInst();
    adjust(liveIn[b]);
    // liveness after each instruction, backwards from the exit
    Vec<u8> after;
    after.resize(mb.insts.n);
    u8 live = liveOut[b];
    for (u32 k = mb.insts.n; k-- > 0;) {
      MInst& m = mb.insts[k];
      after[k] = live;
      if (m.flags & MF_DBG)
        continue;
      u8 u, d;
      fpOperands(m, u, d);
      live = (live & ~d) | u;
    }
    bool finished = false;
    for (u32 k = 0; k < mb.insts.n; k++) {
      MInst& m = mb.insts[k];
      at = m;
      if (m.flags & MF_DBG) {
        // values in x87 registers have no fixed place: unavailable
        for (u32 p = 0; p < dbgPieces(m); p++)
          if (dbgKind(m, p) == DK_REG && isX87(m.r[p]))
            setDbgKind(m, p, DK_NONE);
        res.push(m);
        continue;
      }
      auto isIntCmp = [](u16 op) {
        return op == CMP || op == CMPI || op == CMPM || op == CMPMI || op == CMPMR || op == TEST || op == TESTI;
      };
      auto nextIsJcc = [&]() {
        for (u32 j = k + 1; j < mb.insts.n; j++) {
          if (mb.insts[j].flags & MF_DBG)
            continue;
          return mb.insts[j].op == JCC;
        }
        return false;
      };
      if (!finished && (m.op == JCC || m.op == P_J || m.op == JMPR || m.op == JMPT || (isIntCmp(m.op) && nextIsJcc()))) {
        finishBlock(b);
        finished = true;
      }
      if (finished) {
        res.push(m);
        continue;
      }
      if (m.op == P_RET) {
        adjust(m.aux & RET_X87 ? bit(FP0) : 0);
        res.push(m);
        continue;
      }
      inst(m, after[k]);
    }
    if (!finished)
      finishBlock(b);
    mb.insts = std::move(res);
  }

  RIVR_NOINLINE void run() {
    liveness();
    Vec<u8> done;
    done.assign(nb, 0);
    // depth first, so a block's bundle is mostly fixed by a predecessor
    Vec<std::pair<u32, u32>> st;
    if (nb)
      st.push(std::make_pair(0u, 0u));
    if (nb)
      block(0, done);
    while (st.n) {
      auto& top = st.back();
      MBlock& mb = f.blocks[top.first];
      if (top.second < mb.succs.n) {
        u32 s = mb.succs[top.second++];
        if (!done[s]) {
          block(s, done);
          st.push(std::make_pair(s, 0u));
        }
      } else {
        st.pop();
      }
    }
    for (u32 b = 0; b < nb; b++)
      if (!done[b])
        block(b, done);
  }
};

// emms (femms with 3DNow!) between MMX code, which leaves the x87 tag word
// full, and the x87 code, calls, returns and stack shuffles after it, which
// need it empty (Intel SDM vol. 2, EMMS; AMD 3DNow! Technology Manual,
// FEMMS). emms keeps the mm registers, so it may run early: the emms points
// are a minimum cut between the ends of MMX code and those needs, weighted
// by the estimated frequencies (partial redundancy elimination as a minimum
// cut, Cai and Xue, CGO 2003, after Knoop, Rüthing and Steffen's lazy code
// motion, PLDI 1992); among equal costs the one of fewer instructions, then
// the one nearest the MMX code; a point in a loop costs at least its entry.
struct EmmsPlacer {
  X86& T;
  MFunc& f;
  u32 nb;
  Vec<u8> needIn, needOut;      // i386: x87 stack code at a block's entry or exit (bundles with values)
  Vec<u32> tail;                // a block's first jump, else its end
  Vec<std::pair<u32, u32>> at;  // emms before instruction (block, index)
  Vec<u32> uses, defs;
  enum : u8 { E_NONE,
              E_NEED,
              E_MMX,
              E_EMMS };

  EmmsPlacer(X86& t, MFunc& fn) : T(t), f(fn), nb(fn.blocks.n) {
    needIn.resize(nb);
    needOut.resize(nb);
    needIn.fill(0);
    needOut.fill(0);
    tail.resize(nb);
    if (!T.m32)
      return;
    Stackifier s(T, f);
    s.liveness();
    for (u32 b = 0; b < nb; b++) {
      needIn[b] = s.bundles[s.find(2 * b)].mask != 0;
      needOut[b] = f.blocks[b].succs.n && s.bundles[s.find(2 * b + 1)].mask;
    }
  }
  RIVR_NOINLINE u8 event(const MInst& m) {
    if (m.flags & MF_DBG)
      return E_NONE;
    if (mmxInst(m))
      return E_MMX;
    if (emms(m))
      return E_EMMS;
    if (m.op == P_CALL || m.op == P_CALLR || m.op == P_TAIL || m.op == P_RET || m.op == WINCALL)
      return E_NEED;
    if (!T.m32)
      return E_NONE;
    uses.clear();
    defs.clear();
    bool clob;
    T.operands(m, uses, defs, clob);
    for (u32 r : uses)
      if (isX87(r))
        return E_NEED;
    for (u32 r : defs)
      if (isX87(r))
        return E_NEED;
    return E_NONE;
  }
  static bool jump(const MInst& m) { return !(m.flags & MF_DBG) && (m.op == JCC || m.op == P_J || m.op == JMPR || m.op == JMPT); }
  // the events of block b in order, the exit's need at its first jump
  template <class F>
  void events(u32 b, F step) {
    const MBlock& B = f.blocks[b];
    bool ended = false;
    if (b < nb && needIn[b])
      step(E_NEED, 0);
    for (u32 k = 0; k < B.insts.n; k++) {
      if (!ended && jump(B.insts[k])) {
        ended = true;
        if (b < nb) {
          tail[b] = k;
          if (needOut[b])
            step(E_NEED, k);
        }
      }
      step(event(B.insts[k]), k);
    }
    if (!ended && b < nb) {
      tail[b] = B.insts.n;
      if (needOut[b])
        step(E_NEED, B.insts.n);
    }
  }

  RIVR_NOINLINE void run() {
    // per block its first event (E_NONE: it passes the state on) and the
    // last MMX instruction no need follows (-1 none); emms between MMX
    // code and a need after it in one block
    Vec<u8> head;
    Vec<i32> gen;
    head.resize(nb);
    gen.resize(nb);
    bool open = false;
    for (u32 b = 0; b < nb; b++) {
      u8 h = E_NONE;
      i32 last = -1;
      events(b, [&](u8 e, u32 k) {
        if (e == E_NONE)
          return;
        if (h == E_NONE)
          h = e;
        if (e == E_MMX) {
          last = (i32)k;
          return;
        }
        if (e == E_NEED && last >= 0)
          at.push(std::make_pair(b, (u32)last + 1));
        last = -1;
      });
      head[b] = h;
      gen[b] = last;
      open |= last >= 0;
    }
    if (open)
      cut(head, gen);
    apply();
    verify();
  }

  // block and edge frequencies by Wu and Larus' propagation (MICRO 1994,
  // Algorithm 1) of the edges' probabilities, their shares of the weights
  // (else even): loops innermost first, a header's frequency its entries'
  // over 1 - its cyclic probability, so loops keep the flow (its exits
  // carry what entered it); the entry 1
  Vec<i32> idom, place;
  Vec<Vec<u32>> preds, loops;
  Vec<double> freq;
  Vec<Vec<double>> efreq, back;
  RIVR_NOINLINE void frequencies() {
    blockDominators(f, idom, &place);
    blockPreds(f, preds);
    naturalLoops(idom, preds, loops);
    freq.assign(nb, 0);
    efreq.resize(nb);
    back.resize(nb);
    for (u32 b = 0; b < nb; b++) {
      efreq[b].assign(f.blocks[b].succs.n, 0);
      back[b].assign(f.blocks[b].succs.n, 0);
    }
    auto prob = [&](u32 b, u32 k) {
      const MBlock& B = f.blocks[b];
      double t = 0;
      for (double w : B.weight)
        t += w;
      return B.weight.n == B.succs.n && t > 0 ? B.weight[k] / t : 1.0 / B.succs.n;
    };
    Vec<u32> mark, region;
    mark.assign(nb, ~0u);
    auto propagate = [&](u32 h, u32 id) {
      msort(region, [&](u32 x, u32 y) { return place[x] < place[y]; });
      for (u32 b : region) {
        double v = 1, cyc = 0;
        if (b != h) {
          v = 0;
          for (u32 j = 0; j < preds[b].n; j++) {
            u32 p = preds[b][j];
            if (mark[p] != id || (j && preds[b][j - 1] == p))
              continue;
            for (u32 k = 0; k < f.blocks[p].succs.n; k++)
              if (f.blocks[p].succs[k] == b) {
                if (place[p] >= place[b])
                  cyc += back[p][k];
                else
                  v += efreq[p][k];
              }
          }
          v /= 1 - (cyc < CYCLIC ? cyc : CYCLIC);
        }
        freq[b] = v;
        for (u32 k = 0; k < f.blocks[b].succs.n; k++) {
          efreq[b][k] = v * prob(b, k);
          if (f.blocks[b].succs[k] == h)
            back[b][k] = efreq[b][k];
        }
      }
    };
    Vec<u32> order;
    for (u32 l = 0; l < loops.n; l++)
      order.push(l);
    msort(order, [&](u32 x, u32 y) { return loops[x].n < loops[y].n; });
    for (u32 l : order) {
      region.clear();
      for (u32 b : loops[l]) {
        mark[b] = l;
        region.push(b);
      }
      propagate(loops[l][0], l);
    }
    region.clear();
    for (u32 b = 0; b < nb; b++)
      if (place[b] >= 0) {
        mark[b] = loops.n;
        region.push(b);
      }
    propagate(0, loops.n);
  }
  static constexpr double CYCLIC = 1 - 1.0 / 4096;  // an endless loop's cyclic probability
  static constexpr double TIE = 1e-6;               // relative cost differences of rounding
  static constexpr double SIZE = 1.0 / 4096;        // an instruction's cost, per run of the function

  // the minimum cut by Edmonds and Karp's shortest augmenting paths over
  // block entries 2b, exits 2b + 1, a source (MMX code) and a sink (needs);
  // arcs left with less than TIE of their capacity count as saturated, so
  // rounding moves no cut away from the source
  struct Arc {
    u32 to;
    double cap, full;
  };
  struct Place {
    u32 b, k;
    bool split;  // the edge from block b to block k
  };
  RIVR_NOINLINE void cut(const Vec<u8>& head, const Vec<i32>& gen) {
    frequencies();
    // a loop's blocks and inner edges cost at least its entry edges
    Vec<double> least;
    least.assign(nb, 0);
    Vec<Vec<double>> eleast;
    eleast.resize(nb);
    for (u32 p = 0; p < nb; p++)
      eleast[p].assign(f.blocks[p].succs.n, 0);
    Vec<u32> mark;
    mark.assign(nb, ~0u);
    Vec<u8> in;
    in.assign(nb, 0);
    for (u32 l = 0; l < loops.n; l++) {
      const Vec<u32>& L = loops[l];
      for (u32 b : L)
        in[b] = 1;
      double e = 0;
      for (u32 p : preds[L[0]])
        if (!in[p] && mark[p] != l) {
          mark[p] = l;
          for (u32 k = 0; k < f.blocks[p].succs.n; k++)
            if (f.blocks[p].succs[k] == L[0])
              e += efreq[p][k];
        }
      for (u32 b : L) {
        least[b] = least[b] > e ? least[b] : e;
        for (u32 k = 0; k < f.blocks[b].succs.n; k++)
          if (in[f.blocks[b].succs[k]] && eleast[b][k] < e)
            eleast[b][k] = e;
      }
      for (u32 b : L)
        in[b] = 0;
    }
    Vec<u32> npred;
    npred.assign(nb, 0);
    mark.fill(~0u);
    for (u32 s = 0; s < nb; s++)
      for (u32 p : preds[s])
        if (mark[p] != s) {
          mark[p] = s;
          npred[s]++;
        }
    u32 S = 2 * nb, Z = S + 1;
    Vec<Arc> arcs;
    Vec<Place> places;
    Vec<Vec<u32>> adj;
    adj.resize(Z + 1);
    auto arc = [&](u32 a, u32 z, double c, Place p) {
      adj[a].push(arcs.n);
      arcs.push(Arc{z, c + SIZE, c + SIZE});
      adj[z].push(arcs.n);
      arcs.push(Arc{a, 0, c + SIZE});
      places.push(p);
    };
    auto cost = [&](u32 b) { return freq[b] > least[b] ? freq[b] : least[b]; };
    for (u32 b = 0; b < nb; b++) {
      const MBlock& B = f.blocks[b];
      if (head[b] == E_NEED)
        arc(2 * b, Z, cost(b), Place{b, 0, false});
      else if (head[b] == E_NONE)
        arc(2 * b, 2 * b + 1, cost(b), Place{b, 0, false});
      if (gen[b] >= 0)
        arc(S, 2 * b + 1, cost(b), Place{b, (u32)gen[b] + 1, false});
      auto first = [&](u32 k) {
        for (u32 j = 0; j < k; j++)
          if (B.succs[j] == B.succs[k])
            return false;
        return true;
      };
      u32 distinct = 0;
      for (u32 k = 0; k < B.succs.n; k++)
        distinct += first(k);
      bool table = tail[b] < B.insts.n && (B.insts[tail[b]].op == JMPR || B.insts[tail[b]].op == JMPT);
      for (u32 k = 0; k < B.succs.n; k++) {
        u32 s = B.succs[k];
        if (!first(k))
          continue;
        double w = 0, lw = 0;
        for (u32 j = k; j < B.succs.n; j++)
          if (B.succs[j] == s) {
            w += efreq[b][j];
            lw = lw > eleast[b][j] ? lw : eleast[b][j];
          }
        w = w > lw ? w : lw;
        // at b's end, at s's start, else in a new block of emms and a jump
        if (distinct == 1)
          arc(2 * b + 1, 2 * s, w, Place{b, tail[b], false});
        else if (npred[s] == 1)
          arc(2 * b + 1, 2 * s, w, Place{s, 0, false});
        else if (table)
          arc(2 * b + 1, 2 * s, cost(s), Place{s, 0, false});
        else
          arc(2 * b + 1, 2 * s, 2 * w, Place{b, s, true});
      }
    }
    Vec<i32> via;
    via.resize(Z + 1);
    Vec<u32> q;
    for (;;) {
      via.fill(-1);
      q.clear();
      q.push(S);
      via[S] = (i32)arcs.n;
      for (u32 h = 0; h < q.n && via[Z] < 0; h++)
        for (u32 a : adj[q[h]]) {
          u32 z = arcs[a].to;
          if (via[z] < 0 && arcs[a].cap > 0) {
            via[z] = (i32)a;
            q.push(z);
          }
        }
      if (via[Z] < 0)
        break;
      double d = arcs[(u32)via[Z]].cap;
      for (u32 z = Z; z != S; z = arcs[(u32)via[z] ^ 1].to)
        d = arcs[(u32)via[z]].cap < d ? arcs[(u32)via[z]].cap : d;
      for (u32 z = Z; z != S; z = arcs[(u32)via[z] ^ 1].to) {
        arcs[(u32)via[z]].cap -= d;
        arcs[(u32)via[z] ^ 1].cap += d;
      }
    }
    // the cut: arcs from what the source still reaches to what reaches the sink
    via.fill(-1);
    q.clear();
    q.push(S);
    via[S] = 0;
    for (u32 h = 0; h < q.n; h++)
      for (u32 a : adj[q[h]]) {
        u32 z = arcs[a].to;
        if (via[z] < 0 && arcs[a].cap > TIE * arcs[a].full) {
          via[z] = 0;
          q.push(z);
        }
      }
    Vec<u8> sink;
    sink.assign(Z + 1, 0);
    sink[Z] = 1;
    q.clear();
    q.push(Z);
    for (u32 h = 0; h < q.n; h++)
      for (u32 a : adj[q[h]])
        if ((a & 1) && !sink[arcs[a].to]) {
          sink[arcs[a].to] = 1;
          q.push(arcs[a].to);
        }
    Vec<std::pair<u32, u32>> splits;
    for (u32 a = 0; a < arcs.n; a += 2) {
      u32 from = arcs[a + 1].to, to = arcs[a].to;
      if (via[from] < 0 || via[to] >= 0 || !sink[to])
        continue;
      const Place& p = places[a / 2];
      if (p.split)
        splits.push(std::make_pair(p.b, p.k));
      else
        at.push(std::make_pair(p.b, p.k));
    }
    for (auto& e : splits)
      split(e.first, e.second);
  }

  RIVR_NOINLINE MInst emmsAt(const MBlock& B, u32 k) {
    MInst m = mP(T.ext & EXT_3DNOW ? FEMMS : EMMS);
    if (B.insts.n) {
      const MInst& x = B.insts[k < B.insts.n ? k : B.insts.n - 1];
      m.line = x.line;
      m.file = x.file;
      m.site = x.site;
    }
    return m;
  }
  // the edge from p to s through a new block of emms and a jump
  RIVR_NOINLINE void split(u32 p, u32 s) {
    u32 n = f.blocks.n;
    MBlock N;
    N.insts.push(emmsAt(f.blocks[p], tail[p]));
    MInst j = N.insts[0];
    j.op = P_J;
    j.sym = s;
    N.insts.push(j);
    N.succs.push(s);
    MBlock& P = f.blocks[p];
    if (P.weight.n == P.succs.n) {
      double w = 0;
      for (u32 k = 0; k < P.succs.n; k++)
        w += P.succs[k] == s ? P.weight[k] : 0;
      N.weight.push(w);
    }
    for (u32& x : P.succs)
      if (x == s)
        x = n;
    for (MInst& m : P.insts)
      if (!(m.flags & MF_DBG) && (m.op == JCC || m.op == P_J) && m.sym == s)
        m.sym = n;
    f.blocks.push(std::move(N));
  }
  RIVR_NOINLINE void apply() {
    // by block, from its end, each point once
    msort(at, [](const std::pair<u32, u32>& x, const std::pair<u32, u32>& y) { return x.first < y.first || (x.first == y.first && x.second > y.second); });
    for (u32 i = 0; i < at.n; i++) {
      if (i && at[i] == at[i - 1])
        continue;
      MBlock& B = f.blocks[at[i].first];
      B.insts.insert(at[i].second, emmsAt(B, at[i].second));
    }
  }
  // no path from MMX code reaches a need without emms
  RIVR_NOINLINE void verify() {
    u32 n = f.blocks.n;
    Vec<u8> din;
    din.assign(n, 0);
    bool bad = false;
    for (bool changed = true; changed;) {
      changed = false;
      for (u32 b = 0; b < n; b++) {
        u8 s = din[b];
        events(b, [&](u8 e, u32) {
          bad |= e == E_NEED && s;
          if (e != E_NONE)
            s = e == E_MMX;
        });
        for (u32 x : f.blocks[b].succs)
          if (s && !din[x]) {
            din[x] = 1;
            changed = true;
          }
      }
    }
    if (bad)
      fatal("internal: MMX state reaches x87 code, a call or a return in '%s'", S(f.name));
  }
};

}  // namespace

void X86::placeEmms(MFunc& f) {
  bool any = false;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts)
      any |= mmxInst(m);
  if (!any)
    return;
  EmmsPlacer p(*this, f);
  p.run();
}

void X86::stackify(MFunc& f) {
  bool any = false;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG)
        continue;
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        any |= isX87(m.r[j]);
      any |= (m.op == P_CALL || m.op == P_CALLR || m.op == WINCALL) && (m.aux & RET_X87);
    }
  if (!any)
    return;
  Stackifier s(*this, f);
  s.run();
}

}  // namespace x86
