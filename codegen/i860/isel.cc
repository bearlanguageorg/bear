// rivr - i860 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "i860.h"
#include "codegen/isel.h"

namespace i860 {

// the graphics unit's word lanes and the adder's and multiplier's single ones
static const VecForm vecForms[] = {
    {::Op::Add, VL_32, VS_BIN, VADD32},
    {::Op::Sub, VL_32, VS_BIN, VSUB32},
    {::Op::Neg, VL_32, VS_NEG, VSUB32},
    {::Op::UMin, VL_16, VS_BIN, FZCHKS},
    {::Op::UMin, VL_32, VS_BIN, FZCHKL},
    {::Op::FAdd, VL_F32, VS_BIN, VFADD},
    {::Op::FSub, VL_F32, VS_BIN, VFSUB},
    {::Op::FMul, VL_F32, VS_BIN, VFMUL},
    {::Op::FNeg, VL_F32, VS_UN, VFNEG},
};

struct Sel : ISel {
  bool pic;  // globals through their address, never orh and the access
  Sel(IRModule& m, IRFunc& fn, MFunc& out, bool p) : ISel(m, fn, out), pic(p) {
    vec = vecForms;
    nvec = countof(vecForms);
    foldsData = !pic;
    findLoops();
  }
  u32 cnt = 0, step = 0;  // bla's registers of the counted loops (CountSet, CountBr)
  bool prime = false;     // LCC to prime before the block's terminator

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : isFP(r); }
  MInst mov(u32 d, u32 s, bool single) {
    MInst m = mI(P_MV, d, s, 0);
    if (fp(d)) {
      m.op = P_FMV;
      m.imm = single;
    }
    return m;
  }
  void li(u32 d, i64 v) {
    MInst m = mI(LI, d, 0, (i32)v);
    m.nu = 0;
    put(m);
  }
  u32 word(u32 v) {
    if (!v)
      return R0;
    u32 t = newV();
    li(t, (i32)v);
    return t;
  }

  // the words through integer registers, zero ones from f0
  void fconst(u32 d, Inst* c) {
    u64 bits = c->ty == IT_F32 ? (u32)c->imm : (u64)c->imm;
    if (!bits) {
      put(mov(d, F0, c->ty == IT_F32));
      return;
    }
    put(mI(IXFR, d, word((u32)bits), 0));
    if (c->ty == IT_F32)
      return;
    MInst h = mR(IXFRH, d, word((u32)(bits >> 32)), d);
    put(h);
  }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      return word((u32)i->imm);
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst m = mI(ADDI, t, SP, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      if (u32 s = dataReg(i))
        return s;
      u32 t = newV();
      MInst m = mP(i->op == ::Op::Func ? P_LAF : P_LA);
      m.nd = 1;
      m.r[0] = t;
      m.sym = (u32)i->imm;
      put(m);
      dataDef(i, t);
      return t;
    }
    default: return v(i);
    }
  }

  void copyTo(u32 dst, Inst* a) override {
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a))
      li(dst, a->imm);
    else
      put(mov(dst, reg(a), a->ty == IT_F32));
  }

  // --- compares: the CC of a compare instruction, branches on its state ---

  // kind and branch sense of compare c, operands in r[0], r[1] or imm
  void cmp(Inst* c, MInst& m) {
    Inst *a = c->args[0], *b = c->args[1];
    u8 k = CK_XOR;
    bool set = true;
    if (isFCmp(c->op)) {
      switch (c->op) {
      case ::Op::FEq: k = CK_PFEQ; break;
      case ::Op::FNe:
        k = CK_PFEQ;
        set = false;
        break;
      case ::Op::FLt: k = CK_PFGTR; break;
      default: k = CK_PFLE; break;
      }
      m.nu = 2;
      m.r[0] = reg(a);
      m.r[1] = reg(b);
      m.aux = k | (u32)set << 4 | (u32)(a->ty == IT_F32) << 5;
      return;
    }
    switch (c->op) {
    case ::Op::Eq: break;
    case ::Op::Ne: set = false; break;
    case ::Op::LtS: k = CK_SUBS; break;
    case ::Op::LeS:
      k = CK_SUBSR;
      set = false;
      break;
    case ::Op::LtU:
      k = CK_SUBU;
      set = false;
      break;
    default: k = CK_SUBUR; break;
    }
    // a constant second: the operands swap with the order of the compare
    if (isC(a) && !isC(b)) {
      std::swap(a, b);
      if (k == CK_SUBS || k == CK_SUBSR)
        k = k == CK_SUBS ? CK_SUBSR : CK_SUBS;
      if (k == CK_SUBU || k == CK_SUBUR)
        k = k == CK_SUBU ? CK_SUBUR : CK_SUBU;
    }
    // (x & mask) == 0 as one and setting CC
    if (k == CK_XOR && isC(b) && !b->imm && a->op == ::Op::And && realUsers(a) == 1 && realUser(a) == c) {
      Inst *x = a->args[0], *y = a->args[1];
      if (isC(x))
        std::swap(x, y);
      k = CK_AND;
      a = x;
      b = y;
    }
    m.r[0] = reg(a);
    if (isC(b)) {
      m.nu = 1;
      m.imm = (i32)b->imm;
    } else {
      m.nu = 2;
      m.r[1] = reg(b);
    }
    m.aux = k | (u32)set << 4;
  }
  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }

  void branch(Inst* t) {
    Inst* c = t->args[0];
    MInst m = mP(CMPBR);
    if (folded[c->id])
      cmp(c, m);
    else {
      m.nu = 1;
      m.r[0] = reg(c);
      m.aux = CK_XOR;
    }
    m.sym = t->tgt[0]->id;
    put(m);
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }
  void setcc(Inst* i) {
    MInst m = mP(SETCC);
    cmp(i, m);
    // the destination first: the operands move up
    for (u32 k = m.nu; k-- > 0;)
      m.r[k + 1] = m.r[k];
    m.nd = 1;
    m.r[0] = v(i);
    put(m);
  }

  // a 32-bit shift count, unless it is known to be below 32
  u32 count(Inst* b) {
    u32 rb = reg(b);
    if ((b->zeroAbove && b->zeroAbove <= 5) || (b->op == ::Op::And && isC(b->args[1]) && (u64)b->args[1]->imm < 32))
      return rb;
    u32 t = newV();
    put(mI(ANDI, t, rb, 31));
    return t;
  }

  // --- memory: base + 16-bit displacement (larger ones through r31), base
  // + index for loads and FP stores (st.x has no register form); a global
  // plus a displacement is orh of its adjusted high half into r31 and the
  // access at the low half ---

  bool dispOk(i64 d) override { return fits16(d); }
  bool dataFold(Inst* g, i64 d, u32 size) override {
    return !pic && !curInLoop() && M.globals[(u32)g->imm].align >= size && !(d & (size - 1));
  }
  bool dataNear(i64 d, u32 size) override { return fits16(d) && !(d & (size - 1)); }
  bool intStore = false;
  u32 indexShifts(u32 size) override { return intStore ? 0 : ISel::indexShifts(size); }
  void addrMode(Inst* a, MInst& m, u32 bi, u32 size) {
    Addr r = address(a, size);
    if (r.index) {
      m.r[bi] = reg(r.base);
      u32 x = m.nd + m.nu++;
      m.r[x] = reg(r.index);
      m.base = (u8)bi;
      m.index = (u8)x;
      return;
    }
    if (r.slot >= 0) {
      m.r[bi] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (r.base->op == ::Op::Global && dataFolded(r.base, r.disp, size)) {
      MInst h = mP(P_HA);
      h.nd = 1;
      h.r[0] = m.r[bi] = newV();
      h.sym = (u32)r.base->imm;
      h.imm = r.disp;
      put(h);
      m.flags = MF_DATA;
      m.sym = h.sym;
    } else {
      m.r[bi] = reg(r.base);
    }
    m.imm = r.disp;
  }
  bool updateOk(Inst* m, Inst* u, i64 c, bool pre) override {
    bool st = m->op == ::Op::Store;
    if (!pre || !isFloatTy(st ? m->args[1]->ty : m->ty))
      return false;
    if (isC(u->args[1]) && (c & (m->size - 1)))
      return false;
    return ISel::updateOk(m, u, c, pre);
  }
  bool updateForm(MInst& m, Inst* i, bool store) {
    Update up = update(i);
    if (!up.u)
      return false;
    updateRegs(m, up, store);
    m.imm = up.c;
    m.aux |= AUX_UPD | (up.s ? AUX_UREG : 0);
    return true;
  }
  void load(Inst* i) {
    u16 op = i->size == 1 ? (i->sign ? LDB : LDBU) : i->size == 2 ? (i->sign ? LDS : LDSU)
                                                                  : LDL;
    if (isFloatTy(i->ty))
      op = i->size == 4 ? FLDL : FLDD;
    MInst m = mI(op, v(i), 0, 0);
    if (!updateForm(m, i, false))
      addrMode(i->args[0], m, 1, i->size);
    put(m);
  }
  void store(Inst* i) {
    Inst* x = i->args[1];
    bool f = isFloatTy(x->ty);
    u16 op = i->size == 1 ? STB : i->size == 2 ? STS
                                               : STL;
    if (f)
      op = i->size == 4 ? FSTL : FSTD;
    MInst m = mS(op, 0, reg(x), 0);
    intStore = !f;
    if (!updateForm(m, i, true))
      addrMode(i->args[0], m, 0, i->size);
    intStore = false;
    put(m);
  }

  // --- calls: aux bits 0-11 r16-r27, 12-19 the words f8-f15 ---

  static u32 argReg(const ArgLoc& l) { return l.fp ? F8 + l.reg : R16 + l.reg; }
  static u32 argBit(const ArgLoc& l) { return l.fp ? 1u << (12 + l.reg) : 1u << l.reg; }
  // results: r16.., f8, f10, ...
  static u32 resReg(const ArgLoc& l) { return l.fp ? F8 + 2 * l.reg : R16 + l.reg; }
  static u32 resBit(const ArgLoc& l) { return l.fp ? 1u << (12 + 2 * l.reg) : 1u << l.reg; }
  static u16 stackOp(u8 ty, bool load) {
    return ty == IT_F32 ? (load ? FLDL : FSTL) : ty == IT_F64 ? (load ? FLDD : FSTD)
                                             : load           ? LDL
                                                              : STL;
  }
  void call(Inst* i) {
    const CallSig& g = callSig(i);
    u32 first = i->op == ::Op::CallInd ? 1 : 0, tgt = first ? reg(i->args[0]) : 0;
    Vec<u32> av;
    for (u32 k = first; k < i->args.n; k++)
      av.push(reg(i->args[k]));
    const Vec<ArgLoc>& al = g.locs;
    if (g.argStack > mf.outArgs)
      mf.outArgs = g.argStack;
    MInst c = mP(first ? P_CALLR : P_CALL);
    for (u32 k = 0; k < av.n; k++)
      if (al[k].stack)
        put(mS(stackOp(i->args[k + first]->ty, false), SP, av[k], al[k].off));
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        put(mov(argReg(al[k]), av[k], i->args[k + first]->ty == IT_F32));
        c.aux |= argBit(al[k]);
      }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), resReg(g.rets[0]), i->ty == IT_F32));
  }
  bool tailOk(Inst*) override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++) {
      put(mov(argReg(g.locs[k]), av[k], i->args[k]->ty == IT_F32));
      c.aux |= argBit(g.locs[k]);
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  // trap with the number in r28, arguments in r16-r21, the result in r16;
  // the number goes in last (r28 is a spill scratch register)
  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mov(R16 + k - 1, av[k], false));
    put(mov(R28, av[0], false));
    MInst c = mP(SYSCALL);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mov(v(i), R16, false));
  }

  void jumpTable(Inst* i) {
    u32 t = newV(), s = newV(), e = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = 1;
    l.r[0] = t;
    l.sym = table(i->bb);
    put(l);
    put(mI(SHLI, s, reg(i->args[0]), 2));
    put(mR(LDLX, e, t, s));
    put(mR(ADDU, q, t, e));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }

  // --- integer multiplication in the FP multiplier: fmlow.dd gives the low
  // word of the product of the low words ---
  u32 mul(u32 a, u32 b, u32 d = 0) {
    u32 fa = newV(RC_FP), fb = fa, fd = newV(RC_FP);
    if (!d)
      d = newV();
    put(mI(IXFR, fa, a, 0));
    if (b != a) {
      fb = newV(RC_FP);
      put(mI(IXFR, fb, b, 0));
    }
    put(mR(MUL, fd, fa, fb));
    put(mI(FXFR, d, fd, 0));
    return d;
  }
  u32 bin(u16 op, u32 a, u32 b) {
    u32 d = newV();
    put(mR(op, d, a, b));
    return d;
  }
  u32 imm(u16 op, u32 a, i64 c) {
    u32 d = newV();
    put(mI(op, d, a, c));
    return d;
  }
  // the high word of the unsigned product from the four products of the
  // 16-bit halves (schoolbook multiplication), each exact in 32 bits
  void mulhu(Inst* i) {
    u32 a = reg(i->args[0]), b = reg(i->args[1]);
    u32 al = imm(ANDI, a, 0xffff), ah = imm(SHRI, a, 16), bl = imm(ANDI, b, 0xffff), bh = imm(SHRI, b, 16);
    u32 p0 = mul(al, bl), p1 = mul(al, bh), p2 = mul(ah, bl), p3 = mul(ah, bh);
    u32 mid = bin(ADDU, bin(ADDU, imm(SHRI, p0, 16), imm(ANDI, p1, 0xffff)), imm(ANDI, p2, 0xffff));
    u32 hi = bin(ADDU, bin(ADDU, p3, imm(SHRI, p1, 16)), imm(SHRI, p2, 16));
    put(mR(ADDU, v(i), hi, imm(SHRI, mid, 16)));
  }

  // --- floating point ---

  // a word to a double: 2^52 + x (x biased by 2^31 when signed) built from
  // its words, minus the same without x, exact
  void itof(Inst* i) {
    u32 x = reg(i->args[0]), hi = word(0x43300000), lo = x, clo = R0;
    if (i->sign) {
      lo = imm(XORI, x, (i32)0x80000000);
      clo = word(0x80000000);
    }
    u32 t = newV(RC_FP), c = newV(RC_FP), r = i->ty == IT_F64 ? v(i) : newV(RC_FP);
    put(mI(IXFR, t, lo, 0));
    put(mR(IXFRH, t, hi, t));
    put(mI(IXFR, c, clo, 0));
    put(mR(IXFRH, c, hi, c));
    put(mR(FSUB, r, t, c));
    if (i->ty == IT_F32)
      put(mI(FCVTDS, v(i), r, 0));
  }

  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 single = a->ty == IT_F32;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul: {
      static const u16 ops[] = {FADD, FSUB, FMUL};
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(ops[(int)i->op - (int)::Op::FAdd], v(i), ra, rb);
      m.imm = single;
      put(m);
      break;
    }
    case ::Op::FNeg: put(mI(FNEG, v(i), reg(a), single)); break;
    case ::Op::FAbs: put(mI(FABS, v(i), reg(a), single)); break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
      if (!folded[i->id])
        setcc(i);
      break;
    case ::Op::IToF: itof(i); break;
    case ::Op::FToI: {
      u32 t = newV(RC_FP);
      put(mI(FTRUNC, t, reg(a), single));
      put(mI(FXFR, v(i), t, 0));
      break;
    }
    case ::Op::FConv:
      if (i->ty == a->ty)
        put(mov(v(i), reg(a), single));
      else
        put(mI(i->ty == IT_F64 ? FCVTSD : FCVTDS, v(i), reg(a), 0));
      break;
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  // vectors of 8 bytes in FP pairs: two words or two singles, one a half
  u8 cls(Inst* i) override { return isVecTy(i->ty) || isFloatTy(i->ty) ? RC_FP : RC_INT; }
  // a lane operation as its low half and its high half, which keeps the low
  void halves(u16 op, u32 d, u32 a, u32 b) {
    MInst lo = mR(op, d, a, b);
    put(lo);
    MInst hi = lo;
    hi.imm = 1;
    hi.nu = 3;
    hi.r[3] = d;
    put(hi);
  }
  u32 vecZero() override { return F0; }
  void vecPut(MInst m, const VecForm& f, Inst* i) override {
    if (f.shape == VS_UN || m.op == FZCHKS || m.op == FZCHKL)
      put(m);
    else
      halves(m.op, m.r[0], m.r[1], m.r[2]);
  }
  void vinst(Inst* i) {
    if (vecForm(i))
      return;
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    bool fl = isVecFloat(i->op == ::Op::VStore ? b->ty : i->ty);
    switch (i->op) {
    case ::Op::VLoad: {
      MInst m = mI(FLDD, v(i), 0, 0);
      addrMode(a, m, 1, 8);
      put(m);
      break;
    }
    case ::Op::VStore: {
      MInst m = mS(FSTD, 0, reg(b), 0);
      addrMode(a, m, 0, 8);
      put(m);
      break;
    }
    case ::Op::UMax: {
      // max_u(a, b) = ~min_u(~a, ~b), with ~x = -1 - x (fisub.dd)
      u32 ra = reg(a), rb = reg(b), all1 = newV(RC_FP), w = word(~0u);
      put(mI(IXFR, all1, w, 0));
      put(mR(IXFRH, all1, w, all1));
      u32 na = newV(RC_FP), nb = newV(RC_FP), mn = newV(RC_FP);
      put(mR(FISUB64, na, all1, ra));
      put(mR(FISUB64, nb, all1, rb));
      put(mR(i->ty == IT_V16 ? FZCHKS : FZCHKL, mn, na, nb));
      put(mR(FISUB64, v(i), all1, mn));
      break;
    }
    case ::Op::VSplat: {
      u32 x = reg(a);
      if (fl) {
        put(mI(VSPLATF, v(i), x, 0));
        MInst hi = mR(VSPLATF, v(i), x, v(i));
        hi.imm = 1;
        put(hi);
        break;
      }
      if (i->ty == IT_V16) {
        u32 lo = imm(ANDI, x, 0xffff);
        x = bin(OR, lo, imm(SHLI, lo, 16));
      }
      put(mI(IXFR, v(i), x, 0));
      put(mR(IXFRH, v(i), x, v(i)));
      break;
    }
    default: fatal("internal: no i860 form of vector '%s'", opName(i->op));
    }
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VStore) {
      vinst(i);
      return;
    }
    if (prime && i == i->bb->term()) {
      MInst m = mR(BLAP, cnt, step, cnt);
      m.flags |= MF_SIDE;
      put(m);
      prime = false;
    }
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
        put(mov(v(i), argReg(l), i->ty == IT_F32));
        break;
      }
      MInst m = mI(stackOp(i->ty, true), v(i), SP, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: put(mov(v(i), resReg(callSig(i->args[0]).rets[(u32)i->imm]), i->ty == IT_F32)); break;
    case ::Op::Sp: put(mov(v(i), SP, false)); break;
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FNeg:
    case ::Op::FAbs:
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
    case ::Op::IToF:
    case ::Op::FToI:
    case ::Op::FConv:
      fop(i);
      break;
    case ::Op::Bitcast:
      put(mI(isFloatTy(i->ty) ? IXFR : FXFR, v(i), reg(a), 0));
      break;
    case ::Op::Add:
      if (isC(a))
        std::swap(a, b);
      if (isC(b))
        put(mI(ADDI, v(i), reg(a), (i32)b->imm));
      else {
        u32 ra = reg(a), rb = reg(b);
        put(mR(ADDU, v(i), ra, rb));
      }
      break;
    case ::Op::Sub:
      if (isC(b))
        put(mI(ADDI, v(i), reg(a), -(i64)(i32)b->imm));
      else if (isC(a) && fits16((i32)a->imm))
        put(mI(SUBFI, v(i), reg(b), (i32)a->imm));
      else {
        u32 ra = reg(a), rb = reg(b);
        put(mR(SUBU, v(i), ra, rb));
      }
      break;
    case ::Op::Mul: {
      u32 ra = reg(a), rb = reg(b);
      mul(ra, rb, v(i));
      break;
    }
    case ::Op::MulHU: mulhu(i); break;
    case ::Op::And:
    case ::Op::Or:
    case ::Op::Xor: {
      u32 k = (u32)i->op - (u32)::Op::And;
      if (isC(a))
        std::swap(a, b);
      if (isC(b)) {
        put(mI((u16)(ANDI + k), v(i), reg(a), (i32)b->imm));
        break;
      }
      // a & ~b: andnot
      Inst* n = nullptr;
      if (i->op == ::Op::And && b->op == ::Op::Not && realUsers(b) == 1)
        n = b;
      else if (i->op == ::Op::And && a->op == ::Op::Not && realUsers(a) == 1) {
        n = a;
        a = b;
      }
      if (n) {
        u32 ra = reg(a), rn = reg(n->args[0]);
        put(mR(ANDNOT, v(i), ra, rn));
        break;
      }
      u32 ra = reg(a), rb = reg(b);
      put(mR((u16)(AND + k), v(i), ra, rb));
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      u32 k = (u32)i->op - (u32)::Op::Shl;
      if (isC(b)) {
        u32 s = (u32)b->imm & 31;
        if (!s)
          put(mov(v(i), reg(a), false));
        else
          put(mI((u16)(SHLI + k), v(i), reg(a), s));
      } else {
        u32 ra = reg(a), rb = count(b);
        put(mR((u16)(SHL + k), v(i), ra, rb));
      }
      break;
    }
    // shrd shifts a and a by the count shr leaves in SC; left is right by -n
    case ::Op::RotL:
    case ::Op::RotR: {
      if (isC(b)) {
        u32 s = (u32)b->imm & 31;
        if (i->op == ::Op::RotL)
          s = (32 - s) & 31;
        if (!s)
          put(mov(v(i), reg(a), false));
        else
          put(mI(ROTRI, v(i), reg(a), s));
        break;
      }
      u32 ra = reg(a), rb = reg(b), t = newV();
      if (i->op == ::Op::RotL) {
        u32 n = newV();
        put(mR(SUBU, n, R0, rb));
        rb = n;
      }
      put(mI(ANDI, t, rb, 31));
      put(mR(ROTR, v(i), ra, t));
      break;
    }
    case ::Op::Neg: put(mR(SUBU, v(i), R0, reg(a))); break;
    case ::Op::Not: put(mI(SUBFI, v(i), reg(a), -1)); break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id])
        setcc(i);
      break;
    case ::Op::SExt:
    case ::Op::ZExt: {
      u32 w = (u32)i->imm;
      if (w >= 32) {
        put(mov(v(i), reg(a), false));
        break;
      }
      if (i->op == ::Op::ZExt && w <= 16) {
        put(mI(ANDI, v(i), reg(a), (1 << w) - 1));
        break;
      }
      u32 t = imm(SHLI, reg(a), 32 - w);
      put(mI(i->op == ::Op::SExt ? SHRAI : SHRI, v(i), t, 32 - w));
      break;
    }
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Call:
    case ::Op::CallInd: call(i); break;
    case ::Op::Syscall: syscall(i); break;
    case ::Op::Br: {
      MInst j = mP(P_J);
      j.sym = i->tgt[0]->id;
      put(j);
      break;
    }
    case ::Op::CondBr: branch(i); break;
    case ::Op::JumpTable: jumpTable(i); break;
    // a count of n branches back: LCC primed from it after the phi copies,
    // which may fill the slot
    case ::Op::CountSet:
      if (!cnt) {
        cnt = newV();
        step = newV();
      }
      put(mov(cnt, reg(a), false));
      li(step, -1);
      prime = true;
      break;
    case ::Op::CountBr: {
      MInst m = mR(BLA, cnt, step, cnt);
      m.sym = i->tgt[0]->id;
      m.flags |= MF_SIDE;
      put(m);
      MInst j = mP(P_J);
      j.sym = i->tgt[1]->id;
      put(j);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        const ArgLoc& l = f.abi.rets[k];
        copyTo(resReg(l), i->args[k]);
        r.aux |= resBit(l);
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
        e.aux |= argBit(l);
    put(e);
  }
};

void I860::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, pic);
  s.run();
  // pic addresses come from call .+8, which writes r1: saved as for calls
  if (pic)
    for (MBlock& b : mf.blocks)
      for (MInst& x : b.insts)
        mf.hasCalls |= x.op == P_LA || x.op == P_LAF || x.op == P_LAB;
  // the pipelined loops copy code: -O3, not for size
  if (m.level >= 3 && !m.size)
    pipelineLoops(mf, *this);
}

}  // namespace i860
