// rivr - AVR instruction selection on 16-bit words in register pairs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "avr.h"
#include "codegen/isel.h"

namespace avr {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out) : ISel(m, fn, out) {}

  u8 cls(Inst* i) override {
    if (isFloatTy(i->ty) || isVecTy(i->ty))
      fatal("internal: no float or vector registers on avr");
    return RC_INT;
  }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      u32 t = newV();
      put(mI(t, i->imm));
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst m = mLd(LASLOT, t, Y, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      u32 t = newV();
      MInst m = mP(i->op == ::Op::Func ? LAF : LA);
      m.nd = 1;
      m.r[0] = t;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    default: return v(i);
    }
  }
  void copyTo(u32 dst, Inst* a) override {
    if (isC(a))
      put(mI(dst, a->imm));
    else
      put(mMV(dst, reg(a)));
  }

  // --- memory: a register base plus a displacement (Z, Y), a frame slot
  // (Y), or an absolute global ---
  bool dispOk(i64 d) override { return d > -32768 && d < 32768; }
  void addBase(MInst& m, Inst* a, u32 size) {
    Addr r = address(a, size);
    m.imm = r.disp;
    if (r.slot >= 0) {
      m.flags |= MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (r.base->op == ::Op::Global) {
      m.flags |= MF_DATA;
      m.sym = (u32)r.base->imm;
      return;
    }
    m.base = (u8)(m.nd + m.nu);
    m.r[m.nd + m.nu++] = r.slot >= 0 ? Y : reg(r.base);
  }
  void load(Inst* i) {
    MInst m;
    m.op = i->size == 1 ? (i->sign ? LD8S : LD8U) : LD16;
    if (i->size > 2)
      fatal("internal: %u-byte load on avr", i->size);
    m.nd = 1;
    m.r[0] = v(i);
    addBase(m, i->args[0], i->size);
    put(m);
  }
  void store(Inst* i) {
    Inst* val = i->args[1];
    if (i->size > 2)
      fatal("internal: %u-byte store on avr", i->size);
    bool zero = isC(val) && !val->imm;
    u32 rv = zero ? 0 : reg(val);
    MInst m;
    m.op = zero ? (i->size == 1 ? STZ8 : STZ16) : i->size == 1 ? ST8
                                                               : ST16;
    addBase(m, i->args[0], i->size);
    if (!zero)
      m.r[m.nd + m.nu++] = rv;
    put(m);
  }

  // d = a op b in two-address form
  void alu(u16 rr, u16 ri, Inst* d, Inst* a, Inst* b, bool commut) {
    if (commut && isC(a) && !isC(b))
      std::swap(a, b);
    u32 rd = v(d);
    if (ri != OP_COUNT && isC(b)) {
      copyTo(rd, a);
      put(m2i(ri, rd, b->imm));
      return;
    }
    u32 rb = reg(b);
    copyTo(rd, a);
    put(m2(rr, rd, rb));
  }
  void shift(Inst* i) {
    static const u16 rr[] = {LSL, LSR, ASR}, ri[] = {LSLI, LSRI, ASRI};
    u32 k = (u32)i->op - (u32)::Op::Shl;
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(b)) {
      u32 s = (u32)b->imm & 15;
      copyTo(v(i), a);
      if (s)
        put(m2i(ri[k], v(i), s));
      return;
    }
    u32 rb = reg(b);
    copyTo(v(i), a);
    put(m2(rr[k], v(i), rb));
  }
  // a narrow integer of b bits extended (SExt, ZExt)
  void extend(Inst* i) {
    u32 b = (u32)i->imm, d = v(i);
    copyTo(d, i->args[0]);
    if (b >= 16)
      return;
    if (i->op == ::Op::ZExt) {
      put(b == 8 ? m2i(ZEXT8, d, 0) : m2i(ANDI, d, (1 << b) - 1));
      return;
    }
    if (b == 8) {
      put(m2i(SEXT8, d, 0));
      return;
    }
    put(m2i(LSLI, d, 16 - b));
    put(m2i(ASRI, d, 16 - b));
  }

  // --- compares: the flags of a - b and the condition that holds; a
  // constant goes right, as k + 1 where the order asks for it ---
  u8 cmp(Inst* c) {
    Inst *a = c->args[0], *b = c->args[1];
    ::Op op = c->op;
    auto inc = [&](Inst* k, bool sign) { return sign ? k->imm != 32767 : (k->imm & 0xffff) != 0xffff; };
    u8 cc;
    bool swap = false, plus = false;
    switch (op) {
    case ::Op::Eq:
      cc = CEQ;
      swap = isC(a) && !isC(b);
      break;
    case ::Op::Ne:
      cc = CNE;
      swap = isC(a) && !isC(b);
      break;
    // a <= b is b >= a, a <= k is a < k + 1
    case ::Op::LtS:
    case ::Op::LtU:
      cc = op == ::Op::LtS ? CLT : CLO;
      if (isC(a) && !isC(b) && inc(a, op == ::Op::LtS)) {
        cc = op == ::Op::LtS ? CGE : CSH;
        swap = plus = true;
      }
      break;
    default:
      cc = op == ::Op::LeS ? CGE : CSH;
      if (isC(b) && !isC(a) && inc(b, op == ::Op::LeS)) {
        cc = op == ::Op::LeS ? CLT : CLO;
        plus = true;
      } else
        swap = true;
    }
    if (swap)
      std::swap(a, b);
    MInst m;
    m.r[0] = reg(a);
    if (isC(b)) {
      m.op = CMPI;
      m.nu = 1;
      m.imm = (i64)(i16)(b->imm + plus);
    } else {
      m.op = CMP;
      m.nu = 2;
      m.r[1] = reg(b);
    }
    put(m);
    return cc;
  }
  void branch(Inst* t) {
    Inst* c = t->args[0];
    MInst j = mP(BCC);
    j.sym = t->tgt[0]->id;
    if (folded[c->id])
      j.imm = cmp(c);
    else {
      MInst m = mP(CMPI);
      m.nu = 1;
      m.r[0] = reg(c);
      put(m);
      j.imm = CNE;
    }
    put(j);
    MInst jj = mP(P_J);
    jj.sym = t->tgt[1]->id;
    put(jj);
  }

  // --- calls: avr-gcc's registers from r25 down, the stack arguments at
  // Y + 1 (the outgoing area at the frame's bottom, SP + 1 at the call) ---
  static u32 bit(u32 p) { return 1u << p; }
  void call(Inst* i) {
    const CallSig& g = callSig(i);
    u32 first = i->op == ::Op::CallInd ? 1 : 0, tgt = first ? reg(i->args[0]) : 0;
    if (g.argStack > mf.outArgs)
      mf.outArgs = g.argStack;
    Vec<u32> av;
    for (u32 k = first; k < i->args.n; k++)
      av.push(reg(i->args[k]));
    MInst c = mP(first ? P_CALLR : P_CALL);
    for (u32 k = 0; k < av.n; k++) {
      const ArgLoc& l = g.locs[k];
      if (l.stack)
        put(mSt(l.byte ? ST8 : ST16, Y, av[k], 1 + l.off));
    }
    for (u32 k = 0; k < av.n; k++) {
      const ArgLoc& l = g.locs[k];
      if (l.stack)
        continue;
      put(mMV(l.reg, av[k]));
      c.aux |= bit(l.reg);
    }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mMV(v(i), g.rets[0].reg));
  }

  // caller-saved argument pairs only (r18-r25): the epilogue pops r4-r17
  bool tailOk(Inst* i) override {
    for (const ArgLoc& l : callSig(i).locs)
      if (l.reg < P9)
        return false;
    return true;
  }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++) {
      const ArgLoc& l = g.locs[k];
      put(mMV(l.reg, av[k]));
      c.aux |= bit(l.reg);
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  void inst(Inst* i) override {
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    switch (i->op) {
    case ::Op::Const:
    case ::Op::Slot:
    case ::Op::Global:
    case ::Op::Func: break;
    case ::Op::Arg: {
      const ArgLoc& l = paramLoc(i);
      if (!l.stack) {
        put(mMV(v(i), l.reg));
        break;
      }
      MInst m = mLd(l.byte ? LD8U : LD16, v(i), Y, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: put(mMV(v(i), callSig(a).rets[(u32)i->imm].reg)); break;
    case ::Op::Sp: {
      MInst m = mP(RDSP);
      m.nd = 1;
      m.r[0] = v(i);
      put(m);
      break;
    }
    case ::Op::Add: alu(ADD, ADDI, i, a, b, true); break;
    case ::Op::Sub:
      if (isC(b)) {
        copyTo(v(i), a);
        put(m2i(ADDI, v(i), (i64)(i16)(0 - b->imm)));
      } else
        alu(SUB, OP_COUNT, i, a, b, false);
      break;
    case ::Op::And: alu(AND, ANDI, i, a, b, true); break;
    case ::Op::Or: alu(OR, ORI, i, a, b, true); break;
    case ::Op::Xor: alu(EOR, EORI, i, a, b, true); break;
    case ::Op::Mul: {
      u32 ra = reg(a), rb = reg(b);
      MInst m;
      m.op = MUL;
      m.nd = 1;
      m.nu = 2;
      m.r[0] = v(i);
      m.r[1] = ra;
      m.r[2] = rb;
      put(m);
      break;
    }
    case ::Op::MulHU: {
      u32 rb = reg(b);
      copyTo(v(i), a);
      put(m2(MULHU, v(i), rb));
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: shift(i); break;
    case ::Op::Neg:
    case ::Op::Not:
      copyTo(v(i), a);
      put(m2i(i->op == ::Op::Neg ? NEG : COM, v(i), 0));
      break;
    case ::Op::SExt:
    case ::Op::ZExt: extend(i); break;
    case ::Op::Bswap:
      if (i->imm != 16)
        fatal("internal: %lld-bit byte swap on avr", (long long)i->imm);
      copyTo(v(i), a);
      put(m2i(SWAPB, v(i), 0));
      break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id]) {
        u8 cc = cmp(i);
        MInst s = mP(SETCC);
        s.nd = 1;
        s.r[0] = v(i);
        s.aux = cc;
        put(s);
      }
      break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Call:
    case ::Op::CallInd: call(i); break;
    case ::Op::Br: {
      MInst j = mP(P_J);
      j.sym = i->tgt[0]->id;
      put(j);
      break;
    }
    case ::Op::CondBr: branch(i); break;
    case ::Op::JumpTable: {
      // kept although nothing reads its temporary
      MInst m = m1(JTAB, newV(), reg(a));
      m.flags = MF_VOL;
      m.sym = table(i->bb);
      put(m);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        u32 p = f.abi.rets[k].reg;
        copyTo(p, i->args[k]);
        r.aux |= bit(p);
      }
      put(r);
      break;
    }
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  void entry() override {
    MInst e = mP(P_ENTRY);
    for (ArgLoc& l : f.abi.locs)
      if (!l.stack)
        e.aux |= bit(l.reg);
    put(e);
  }
};

void AVR::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf);
  s.run();
}

}  // namespace avr
