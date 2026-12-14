// rivr - Alpha instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "alpha.h"
#include "codegen/isel.h"

namespace alpha {

// lda, ldah and lda, or the upper part recursively, sll 32, ldah and lda
void li(Vec<MInst>& out, u32 rd, i64 v) {
  if (fits16(v)) {
    pushI(out, LDA, rd, ZERO, v);
    return;
  }
  i64 hi, lo;
  if (hiLo(v, hi, lo)) {
    pushI(out, LDAH, rd, ZERO, hi);
    if (lo)
      pushI(out, LDA, rd, rd, lo);
    return;
  }
  // v = u << 32 + hi << 16 + lo, the halves signed (exact, no overflow)
  lo = (i64)(i16)v;
  i64 r = (v >> 16) + ((v >> 15) & 1);
  hi = (i64)(i16)r;
  i64 u = (r >> 16) + ((r >> 15) & 1);
  li(out, rd, u);
  pushI(out, SLL, rd, rd, 32);
  if (hi)
    pushI(out, LDAH, rd, rd, hi);
  if (lo)
    pushI(out, LDA, rd, rd, lo);
}

// MVI byte/halfword min/max and 64-bit GPR bitwise logic
static const VecForm vecForms[] = {
    {::Op::And, VL_INT, VS_BIN, AND},
    {::Op::Or, VL_INT, VS_BIN, BIS},
    {::Op::Xor, VL_INT, VS_BIN, XOR},
    {::Op::Not, VL_INT, VS_NEG, ORNOT},
    {::Op::SMin, VL_8, VS_BIN, MINSB8},
    {::Op::SMax, VL_8, VS_BIN, MAXSB8},
    {::Op::UMin, VL_8, VS_BIN, MINUB8},
    {::Op::UMax, VL_8, VS_BIN, MAXUB8},
    {::Op::SMin, VL_16, VS_BIN, MINSW4},
    {::Op::SMax, VL_16, VS_BIN, MAXSW4},
    {::Op::UMin, VL_16, VS_BIN, MINUW4},
    {::Op::UMax, VL_16, VS_BIN, MAXUW4},
};

namespace {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out, u32 e, bool i) : ISel(m, fn, out), exts(e), ieee(i) {
    vec = vecForms;
    nvec = countof(vecForms);
    foldsData = true;
    findLoops();
  }

  u32 exts;     // Ext bits
  bool ieee;    // -mieee: software completion
  u32 gpv = 0;  // the function's gp, from P_GP at the entry
  i32 xslot = -1;
  // FIX moves between the register files, else they go through memory
  bool fix() const { return (exts & EXT_FIX) && (M.features & FT_FMOVE); }

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0; }
  RIVR_NOINLINE MInst& putMov(u32 d, u32 s) { return putI(fp(d) ? (u16)P_FMV : (u16)P_MV, d, s); }
  RIVR_NOINLINE u32 gp() {
    if (!gpv)
      gpv = newV();
    return gpv;
  }
  // constants of more than three instructions load from read-only data
  RIVR_NOINLINE void liv(u32 d, i64 v) {
    Vec<MInst> t;
    li(t, d, v);
    if (t.n > 3) {
      auto _h0 = poolEntry((u64)v, 8);
      MInst& m = putI(LDQ, d, gp(), 0);
      m.flags = MF_DATA;
      m.aux = 1;
      m.sym = _h0;
      return;
    }
    for (MInst& m : t)
      put(m);
  }

  // the stack slot of moves between integer and float registers
  RIVR_NOINLINE void atSlot(MInst& m) {
    if (xslot < 0) {
      mf.slots.push(MSlot{8, 8, 0});
      xslot = (i32)mf.slots.n - 1;
    }
    m.flags = MF_FRAME;
    m.sym = (u32)xslot;
  }
  RIVR_NOINLINE u32 toFloat(u32 x) {
    u32 t = newV(RC_FP);
    if (fix()) {
      putR(ITOFT, t, x, FZERO);
      return t;
    }
    atSlot(putS(STQ, SP, x, 0));
    atSlot(putI(LDT, t, SP, 0));
    return t;
  }
  RIVR_NOINLINE void toInt(u32 d, u32 f) {
    if (fix()) {
      putR(FTOIT, d, f, ZERO);
      return;
    }
    atSlot(putS(STT, SP, f, 0));
    atSlot(putI(LDQ, d, SP, 0));
  }

  // constant pool entry in read-only data, deduplicated by width and bits
  Vec<std::pair<u64, u32>> pool;
  RIVR_NOINLINE u32 poolEntry(u64 bits, u32 size) {
    for (auto& p : pool)
      if (p.first == bits && M.globals[p.second].data.n == size)
        return p.second;
    Global& g = M.globals.add();
    char nm[32];
    snprintf(nm, sizeof nm, ".Lfp%u", M.globals.n - 1);
    g.name = strtab.intern(nm);
    g.align = size;
    for (u32 k = 0; k < size; k++)
      g.data.push((u8)(bits >> (8 * k)));
    pool.push(std::make_pair(bits, M.globals.n - 1));
    return M.globals.n - 1;
  }
  // singles load in S format (lds widens them to the register format)
  RIVR_NOINLINE void fconst(u32 d, Inst* c) {
    u32 sz = c->ty == IT_F32 ? 4 : 8;
    auto _h0 = poolEntry(sz == 4 ? (u64)c->imm & 0xffffffff : (u64)c->imm, sz);
    MInst& m = putI(sz == 4 ? LDS : LDT, d, gp(), 0);
    m.flags = MF_DATA;
    m.aux = 1;
    m.sym = _h0;
  }

  // constants and addresses are rematerialized at each use
  RIVR_NOINLINE u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        if (!i->imm)
          return FZERO;
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      if (!i->imm)
        return ZERO;
      u32 t = newV();
      liv(t, i->imm);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst& m = putI(LDA, t, SP, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      if (u32 s = dataReg(i))
        return s;
      u32 t = newV();
      MInst& m = putI(i->op == ::Op::Func ? P_LAF : P_LA, t, gp(), 0);
      m.sym = (u32)i->imm;
      dataDef(i, t);
      return t;
    }
    default: return v(i);
    }
  }

  void copyTo(u32 dst, Inst* a) override {
    if (isC(a) && isFloatTy(a->ty))
      if (a->imm)
        fconst(dst, a);
      else
        putMov(dst, FZERO);
    else if (isC(a))
      liv(dst, a->imm);
    else
      putMov(dst, reg(a));
  }

  // arguments in slots k = 0..5: $16+k or $f16+k; results in $0, $f0, $f1,
  // rivr's further ones in a0-a5, $f16-$f21; mask bits by maskBit
  static u32 argReg(const ArgLoc& l) { return (l.fp ? FA0 : A0) + l.reg; }
  RIVR_NOINLINE static u32 retReg(const ArgLoc& l) {
    if (l.fp)
      return l.reg < 2 ? F0 + l.reg : FA0 + l.reg - 2;
    return l.reg ? A0 + l.reg - 1 : V0;
  }

  // Rc = a op b, a constant operand of 0..255 as the literal
  RIVR_NOINLINE void rri(u16 op, u32 d, Inst* a, Inst* b, bool commut) {
    if (isC(b) && fitsLit(b->imm)) {
      putI(op, d, reg(a), b->imm);
      return;
    }
    if (commut && isC(a) && fitsLit(a->imm)) {
      putI(op, d, reg(b), a->imm);
      return;
    }
    u32 ra = reg(a), rb = reg(b);
    putR(op, d, ra, rb);
  }

  // d = the compare as 0 or 1 (Eq and Ne both cmpeq)
  RIVR_NOINLINE void cmpInto(u32 d, ::Op op, Inst* a, Inst* b) {
    u16 o = op == ::Op::LtS ? CMPLT : op == ::Op::LeS ? CMPLE
                                  : op == ::Op::LtU   ? CMPULT
                                  : op == ::Op::LeU   ? CMPULE
                                                      : CMPEQ;
    rri(o, d, a, b, o == CMPEQ);
  }

  // c as a test of one value x against zero, or of its low bit: the
  // branch on x, 0 for none
  RIVR_NOINLINE static u16 zeroTest(Inst* c, Inst*& x) {
    if (c->op == ::Op::And && isC(c->args[1]) && c->args[1]->imm == 1) {
      x = c->args[0];
      return BLBS;
    }
    if (!isCmp(c->op))
      return 0;
    Inst *a = c->args[0], *b = c->args[1];
    if (isC(b) && !b->imm) {
      x = a;
      if ((c->op == ::Op::Eq || c->op == ::Op::Ne) && a->op == ::Op::And && isC(a->args[1]) && a->args[1]->imm == 1) {
        x = a->args[0];
        return c->op == ::Op::Eq ? BLBC : BLBS;
      }
      switch (c->op) {
      case ::Op::Eq:
      case ::Op::LeU: return BEQ;
      case ::Op::Ne: return BNE;
      case ::Op::LtS: return BLT;
      case ::Op::LeS: return BLE;
      default: return 0;
      }
    }
    if (isC(a) && !a->imm) {
      x = b;
      switch (c->op) {
      case ::Op::Eq: return BEQ;
      case ::Op::Ne:
      case ::Op::LtU: return BNE;
      case ::Op::LtS: return BGT;
      case ::Op::LeS: return BGE;
      default: return 0;
      }
    }
    return 0;
  }
  RIVR_NOINLINE static u16 cmovOf(u16 br) {
    switch (br) {
    case BEQ: return CMOVEQ;
    case BNE: return CMOVNE;
    case BLT: return CMOVLT;
    case BGE: return CMOVGE;
    case BLE: return CMOVLE;
    case BGT: return CMOVGT;
    case BLBC: return CMOVLBC;
    default: return CMOVLBS;
    }
  }

  // a trapping operation's result never takes a source's register (software
  // completion reads them again): P_KEEP keeps them live past it
  RIVR_NOINLINE void trapping(u16 op, u32 d, u32 a, u32 b) {
    putR(op, d, a, b);
    if (!ieee)
      return;
    MInst& k = putP(P_KEEP);
    if (a != FZERO)
      k.r[k.nu++] = a;
    if (b != FZERO)
      k.r[k.nu++] = b;
  }

  // ft = 2.0 where the float compare holds, else 0.0 (FNe: where FEq holds)
  u32 fcmp(Inst* c) {
    u16 op = c->op == ::Op::FLt ? CMPTLT : c->op == ::Op::FLe ? CMPTLE
                                                              : CMPTEQ;
    u32 ra = reg(c->args[0]), rb = reg(c->args[1]), t = newV(RC_FP);
    trapping(op, t, ra, rb);
    return t;
  }

  RIVR_NOINLINE void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    bool s = a->ty == IT_F32;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[][4] = {{ADDT, SUBT, MULT, DIVT}, {ADDS, SUBS, MULS, DIVS}};
      u32 ra = reg(a), rb = reg(b);
      trapping(ops[s][(int)i->op - (int)::Op::FAdd], v(i), ra, rb);
      break;
    }
    case ::Op::FNeg: {
      u32 ra = reg(a);
      putR(CPYSN, v(i), ra, ra);
      break;
    }
    case ::Op::FAbs: putR(CPYS, v(i), FZERO, reg(a)); break;
    case ::Op::FSqrt: trapping(s ? SQRTS : SQRTT, v(i), FZERO, reg(a)); break;
    // 2.0 to 1: ftoit and the top bits, else a float branch
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      u32 t = fcmp(i);
      bool ne = i->op == ::Op::FNe;
      if (fix()) {
        u32 x = newV();
        putR(FTOIT, x, t, ZERO);
        if (ne)
          putI(CMPEQ, v(i), x, 0);
        else
          putI(SRL, v(i), x, 62);
      } else {
        putI(P_FSET, v(i), t, ne ? 0 : 1);
      }
      break;
    }
    case ::Op::IToF: {
      u32 x = reg(a), y = x;
      bool sg = i->ty == IT_F32;
      // unsigned from 2^63: halved with the low bit kept for rounding, and
      // doubled after the conversion
      if (!i->sign) {
        u32 h = newV(), l = newV(), hl = newV();
        y = newV();
        putI(SRL, h, x, 1);
        putI(AND, l, x, 1);
        putR(BIS, hl, h, l);
        putI(P_MV, y, x);
        MInst& c = putR(CMOVLT, y, x, hl);
        c.nu = 3;
        c.r[3] = y;
      }
      putR(sg ? CVTQS : CVTQT, v(i), FZERO, toFloat(y));
      if (!i->sign)
        putRI(P_UFLOAT, v(i), x, v(i), sg);
      break;
    }
    // cvttq keeps the low 64 bits of the integer: unsigned ones from 2^63 too
    case ::Op::FToI: {
      u32 t = newV(RC_FP);
      trapping(CVTTQ, t, FZERO, reg(a));
      toInt(v(i), t);
      break;
    }
    case ::Op::FConv: trapping(i->ty == IT_F32 ? CVTTS : CVTST, v(i), FZERO, reg(a)); break;
    default: fatal("internal: bad float operation");
    }
  }

  // n for a constant whose bytes are all 0 or 0xff: the zapnot byte mask
  RIVR_NOINLINE static i32 byteMask(Inst* c) {
    if (!isC(c))
      return -1;
    u64 v = (u64)c->imm;
    u32 m = 0;
    for (u32 k = 0; k < sizeof v; k++) {
      u64 by = v >> (8 * k) & 0xff;
      if (by == 0xff)
        m |= 1u << k;
      else if (by)
        return -1;
    }
    return (i32)m;
  }

  RIVR_NOINLINE void ext(Inst* d, Inst* a, bool sign) {
    u32 bits = (u32)d->imm, rd = v(d), ra = reg(a);
    if (sign && bits == 32) {
      putR(ADDL, rd, ZERO, ra);
      return;
    }
    if (sign && (bits == 8 || bits == 16)) {
      putR(bits == 8 ? SEXTB : SEXTW, rd, ZERO, ra);
      return;
    }
    if (!sign && bits == 8) {
      putI(AND, rd, ra, 255);
      return;
    }
    if (!sign && (bits == 16 || bits == 32)) {
      putI(ZAPNOT, rd, ra, bits == 16 ? 3 : 15);
      return;
    }
    u32 t = newV();
    putI(SLL, t, ra, 64 - bits);
    putI(sign ? SRA : SRL, rd, t, 64 - bits);
  }

  // and-not, or-not, xor-not: the operand under a Not
  RIVR_NOINLINE bool logicNot(u16 op, Inst* d, Inst* a, Inst* b) {
    Inst* y = b->op == ::Op::Not ? b->args[0] : nullptr;
    if (!y && a->op == ::Op::Not) {
      y = a->args[0];
      std::swap(a, b);
    }
    if (!y)
      return false;
    u32 ra = reg(a), ry = reg(y);
    putR(op, v(d), ra, ry);
    return true;
  }
  // and, or, xor with a constant whose complement is a literal: bic, ornot, eqv
  RIVR_NOINLINE bool notLit(u16 op, Inst* d, Inst* a, Inst* b) {
    if (!isC(b) || fitsLit(b->imm) || !fitsLit(~b->imm))
      return false;
    putI(op, v(d), reg(a), ~b->imm);
    return true;
  }
  static bool scaled(Inst* x) {
    return x->op == ::Op::Shl && isC(x->args[1]) && (x->args[1]->imm == 2 || x->args[1]->imm == 3);
  }

  // base + 16-bit displacement, no indexed mode; gp-relative ldah + access for globals outside loops
  bool dispOk(i64 d) override { return fits16(d); }
  bool dataFold(Inst*, i64, u32) override { return !curInLoop(); }

  // a global's data plus a constant from gp in one ldah and the access (MF_DATA)
  RIVR_NOINLINE void addrMode(Inst* a, MInst& m, u32 bi, u32 size) {
    Addr r = address(a, size);
    if (r.slot >= 0) {
      m.r[bi] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (r.base->op == ::Op::Global && dataFolded(r.base, r.disp, size)) {
      m.r[bi] = gp();
      m.flags = MF_DATA;
      m.sym = (u32)r.base->imm;
    } else {
      m.r[bi] = reg(r.base);
    }
    m.imm = r.disp;
  }

  // BWX: ldbu and ldwu zero extend, sextb and sextw sign extend; ldl sign extends
  RIVR_NOINLINE void load(Inst* i) {
    bool f = isFloatTy(i->ty);
    u32 sz = i->size;
    u16 op = f ? (sz == 4 ? LDS : LDT) : sz == 1 ? LDBU
                                     : sz == 2   ? LDWU
                                     : sz == 4   ? LDL
                                                 : LDQ;
    bool low = i->lowBits && i->lowBits <= 8 * sz;
    bool sx = !f && i->sign && sz < 4 && !low, zx = !f && !i->sign && sz == 4 && !low;
    u32 d = sx || zx ? newV() : v(i);
    MInst m = mI(op, d, 0, 0);
    addrMode(i->args[0], m, 1, sz);
    put(m);
    if (sx)
      putR(sz == 1 ? SEXTB : SEXTW, v(i), ZERO, d);
    if (zx)
      putI(ZAPNOT, v(i), d, 15);
  }

  RIVR_NOINLINE void store(Inst* i) {
    static const u16 ops[] = {STB, STW, STL, STQ};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 4 ? STS : STT) : ops[k], 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    addrMode(i->args[0], m, 0, i->size);
    put(m);
  }

  // calls: bsr, or jsr through $27 (the procedure value of the Alpha
  // calling standard)
  u32 abiArgBit(const ArgLoc& l) override { return 1u << maskBit(argReg(l)); }
  u32 abiReg(Inst* a) override { return reg(a); }
  void abiStoreArg(const ArgLoc& l, u32 val, u8 ty, bool) override {
    putS(ty == IT_F32 ? STS : isFloatTy(ty) ? STT
                                            : STQ,
         SP, val, l.off);
  }
  void abiMoveArg(const ArgLoc& l, u32 val, u8, bool) override { putMov(argReg(l), val); }
  void abiMoveRet(u32 dst, const ArgLoc& l, u8) override { putMov(dst, retReg(l)); }
  u32 abiRetReg(const ArgLoc& l) override { return retReg(l); }
  u32 abiRetBit(const ArgLoc& l) override { return 1u << maskBit(retReg(l)); }
  void abiCallInd(MInst& c, u32 tgt) override {
    putI(P_MV, PV, tgt);
    c.nu = 1;
    c.r[0] = PV;
  }
  void call(Inst* i) { stdCall(i, P_CALL, P_CALLR); }

  bool tailOk(Inst*) override { return true; }
  void tailCall(Inst* i) override { stdTailCall(i, P_TAIL); }

  // number in v0, arguments in a0-a5
  RIVR_NOINLINE void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      putI(P_MV, A0 + k - 1, av[k]);
    putI(P_MV, V0, av[0]);
    MInst& c = putP(P_SYS);
    c.aux = av.n - 1;
    if (hasRealUser(i))
      putI(P_MV, v(i), V0);
  }

  bool foldsBranch(Inst* c) override {
    Inst* x;
    return isCmp(c->op) || isFCmp(c->op) || zeroTest(c, x) != 0;
  }
  bool foldsSelect(Inst* c) override {
    Inst* x;
    return zeroTest(c, x) != 0 || c->op == ::Op::Ne;
  }
  RIVR_NOINLINE void branch(Inst* t) {
    Inst* c = t->args[0];
    u32 tb = t->tgt[0]->id, fb = t->tgt[1]->id;
    Inst* x = nullptr;
    u16 op = folded[c->id] ? zeroTest(c, x) : 0;
    if (folded[c->id] && isFCmp(c->op)) {
      u32 ft = fcmp(c);
      putBr1(c->op == ::Op::FNe ? FBEQ : FBNE, ft, tb);
    } else if (op) {
      putBr1(op, reg(x), tb);
    } else if (folded[c->id]) {
      u32 r = newV();
      cmpInto(r, c->op, c->args[0], c->args[1]);
      putBr1(c->op == ::Op::Ne ? BEQ : BNE, r, tb);
    } else {
      putBr1(BNE, reg(c), tb);
    }
    putBr(P_J, fb);
  }

  // the longword forms sign extend their 32-bit result
  ::Op ext32() override { return ::Op::SExt; }
  bool w32(MInst& m, bool last) override {
    switch (m.op) {
    case ADDQ: m.op = ADDL; return true;
    case SUBQ: m.op = SUBL; return true;
    case MULQ: m.op = MULL; return true;
    case S4ADDQ: m.op = S4ADDL; return true;
    case S8ADDQ: m.op = S8ADDL; return true;
    case S4SUBQ: m.op = S4SUBL; return true;
    case S8SUBQ: m.op = S8SUBL; return true;
    case P_MV: return !last;
    default: return false;
    }
  }

  // MVI vectors live in 64-bit integer registers
  u8 cls(Inst* i) override { return isFloatTy(i->ty) ? RC_FP : RC_INT; }
  u32 vecZero() override { return ZERO; }

  RIVR_NOINLINE void vinst(Inst* i) {
    if (vecForm(i))
      return;
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    switch (i->op) {
    case ::Op::VLoad: {
      MInst m = mI(i->aux == 3 ? LDQ_U : LDQ, v(i), 0, 0);
      addrMode(a, m, 1, 8);
      put(m);
      break;
    }
    case ::Op::VStore: {
      MInst m = mS(STQ, 0, reg(i->args[1]), 0);
      addrMode(a, m, 0, 8);
      put(m);
      break;
    }
    case ::Op::VSplat: {
      u32 sz = laneBytes(i->ty), d = v(i);
      if (isC(a)) {
        u64 m = sz == 1 ? 0x0101010101010101ull : sz == 2 ? 0x0001000100010001ull
                                                          : 0x0000000100000001ull;
        u64 mask = sz == 1 ? 0xff : sz == 2 ? 0xffff
                                            : 0xffffffff;
        liv(d, (i64)(((u64)a->imm & mask) * m));
        break;
      }
      u32 s = reg(a), t = newV();
      if (sz == 1)
        putI(AND, t, s, 255);
      else
        putI(ZAPNOT, t, s, sz == 2 ? 3 : 15);
      if (sz == 1) {
        u32 u = newV(), w = newV();
        putI(SLL, u, t, 8);
        putR(BIS, w, t, u);
        t = w;
      }
      if (sz <= 2) {
        u32 u = newV(), w = newV();
        putI(SLL, u, t, 16);
        putR(BIS, w, t, u);
        t = w;
      }
      u32 u = newV();
      putI(SLL, u, t, 32);
      putR(BIS, d, t, u);
      break;
    }
    // saturating unsigned add: b + min(a, ~b) never carries across lanes
    case ::Op::UAddSat: {
      u32 ra = v(a), rb = v(i->args[1]), t1 = newV(), t2 = newV();
      putR(ORNOT, t1, ZERO, rb);
      putR(i->ty == IT_V8 ? MINUB8 : MINUW4, t2, ra, t1);
      putR(ADDQ, v(i), rb, t2);
      break;
    }
    // realignment control: address mod 8; when 0, lo is the previous quadword so take hi
    case ::Op::VAlignCtl: putI(AND, v(i), reg(a), 7); break;
    case ::Op::VRealign: {
      u32 lo = reg(a), hi = reg(i->args[1]), c = reg(i->args[2]), t1 = newV(), t2 = newV();
      putR(EXTQL, t1, lo, c);
      putR(EXTQH, t2, hi, c);
      putR(BIS, v(i), t1, t2);
      MInst& m = putR(CMOVEQ, v(i), c, hi);
      m.nu = 3;
      m.r[3] = v(i);
      break;
    }
    default: fatal("internal: no Alpha form of vector '%s'", opName(i->op));
    }
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VStore) {
      vinst(i);
      return;
    }
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    switch (i->op) {
    case ::Op::Const:
    case ::Op::Slot:
    case ::Op::Global:
    case ::Op::Func: break;
    case ::Op::CallRes: putMov(v(i), retReg(callSig(i->args[0]).rets[(u32)i->imm])); break;
    case ::Op::Sp: putMov(v(i), SP); break;
    case ::Op::Arg: {
      const ArgLoc& l = paramLoc(i);
      if (!l.stack) {
        putMov(v(i), argReg(l));
        break;
      }
      MInst m = mI(i->ty == IT_F32 ? LDS : isFloatTy(i->ty) ? LDT
                                                            : LDQ,
                   v(i), SP, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
      if (!folded[i->id])
        fop(i);
      break;
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv:
    case ::Op::FNeg:
    case ::Op::FSqrt:
    case ::Op::FAbs:
    case ::Op::IToF:
    case ::Op::FToI:
    case ::Op::FConv:
      fop(i);
      break;
    // FIX only (FT_FMOVE); ftois sign extends the single's bits
    case ::Op::Bitcast:
      if (isFloatTy(i->ty)) {
        putR(i->ty == IT_F32 ? ITOFS : ITOFT, v(i), reg(a), FZERO);
        break;
      }
      if (a->ty == IT_F32 && (!i->lowBits || i->lowBits > 32)) {
        u32 t = newV();
        putR(FTOIS, t, reg(a), ZERO);
        putI(ZAPNOT, v(i), t, 15);
      } else {
        putR(a->ty == IT_F32 ? FTOIS : FTOIT, v(i), reg(a), ZERO);
      }
      break;
    case ::Op::Add: {
      // (x << 2 or 3) + y: s4addq, s8addq
      Inst* x = scaled(b) ? b : scaled(a) ? a
                                          : nullptr;
      if (x) {
        Inst* y = x == b ? a : b;
        u16 op = x->args[1]->imm == 2 ? S4ADDQ : S8ADDQ;
        u32 rx = reg(x->args[0]);
        if (isC(y) && fitsLit(y->imm))
          putI(op, v(i), rx, y->imm);
        else {
          u32 ry = reg(y);
          putR(op, v(i), rx, ry);
        }
        break;
      }
      if (isC(b) && !fitsLit(b->imm)) {
        if (fitsLit(-b->imm)) {
          putI(SUBQ, v(i), reg(a), -b->imm);
          break;
        }
        if (fits16(b->imm)) {
          putI(LDA, v(i), reg(a), b->imm);
          break;
        }
      }
      if (isC(b) && !(b->imm & 0xffff) && fits16(b->imm >> 16)) {
        putI(LDAH, v(i), reg(a), b->imm >> 16);
        break;
      }
      rri(ADDQ, v(i), a, b, true);
      break;
    }
    case ::Op::Sub:
      // (x << 2 or 3) - y: s4subq, s8subq
      if (scaled(a)) {
        rri(a->args[1]->imm == 2 ? S4SUBQ : S8SUBQ, v(i), a->args[0], b, false);
        break;
      }
      if (isC(b) && !fitsLit(b->imm)) {
        if (fitsLit(-b->imm)) {
          putI(ADDQ, v(i), reg(a), -b->imm);
          break;
        }
        if (fits16(-b->imm)) {
          putI(LDA, v(i), reg(a), -b->imm);
          break;
        }
      }
      rri(SUBQ, v(i), a, b, false);
      break;
    // mull (faster than mulq on EV4 and EV5) where its sign extended 32-bit product is exact
    case ::Op::Mul: {
      bool l = (i->lowBits && i->lowBits <= 32) || (i->zeroAbove && i->zeroAbove <= 31);
      rri(l ? MULL : MULQ, v(i), a, b, true);
      break;
    }
    case ::Op::MulHU: rri(UMULH, v(i), a, b, true); break;
    case ::Op::And: {
      if (folded[i->id])
        break;
      if (logicNot(BIC, i, a, b) || notLit(BIC, i, a, b))
        break;
      i32 bm = byteMask(b);
      if (bm >= 0 && !fitsLit(b->imm)) {
        putI(ZAPNOT, v(i), reg(a), bm);
        break;
      }
      rri(AND, v(i), a, b, true);
      break;
    }
    case ::Op::Or:
      if (!logicNot(ORNOT, i, a, b) && !notLit(ORNOT, i, a, b))
        rri(BIS, v(i), a, b, true);
      break;
    case ::Op::Xor:
      if (!logicNot(EQV, i, a, b) && !notLit(EQV, i, a, b))
        rri(XOR, v(i), a, b, true);
      break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      static const u16 ops[] = {SLL, SRL, SRA};
      u16 op = ops[(int)i->op - (int)::Op::Shl];
      // x << 1 to 3 as addq, s4addq and s8addq: both integer pipes issue them, shifts only E0
      i64 sh = isC(b) ? b->imm & 63 : 0;
      if (i->op == ::Op::Shl && sh >= 1 && sh <= 3) {
        static const u16 sa[] = {ADDQ, S4ADDQ, S8ADDQ};
        u32 ra = reg(a);
        putR(sa[sh - 1], v(i), ra, sh == 1 ? ra : ZERO);
        break;
      }
      if (isC(b))
        putI(op, v(i), reg(a), b->imm & 63);
      else {
        u32 ra = reg(a), rb = reg(b);
        putR(op, v(i), ra, rb);
      }
      break;
    }
    // CIX: ctlz of the operand zero extended from imm bits, less the bits above them
    case ::Op::Clz: {
      u32 n = (u32)i->imm, x = reg(a);
      if (n == 64) {
        putR(CTLZ, v(i), ZERO, x);
        break;
      }
      u32 z = newV(), c = newV();
      if (n == 8)
        putI(AND, z, x, 255);
      else
        putI(ZAPNOT, z, x, n == 16 ? 3 : 15);
      putR(CTLZ, c, ZERO, z);
      putI(SUBQ, v(i), c, 64 - n);
      break;
    }
    case ::Op::Neg: putR(SUBQ, v(i), ZERO, reg(a)); break;
    case ::Op::Not: putR(ORNOT, v(i), ZERO, reg(a)); break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (folded[i->id])
        break;
      if (i->op != ::Op::Ne) {
        cmpInto(v(i), i->op, a, b);
        break;
      }
      // 0 <u x, or not equal
      if (isC(b) && !b->imm) {
        putR(CMPULT, v(i), ZERO, reg(a));
        break;
      }
      if (isC(a) && !a->imm) {
        putR(CMPULT, v(i), ZERO, reg(b));
        break;
      }
      {
        u32 t = newV();
        cmpInto(t, ::Op::Eq, a, b);
        putI(CMPEQ, v(i), t, 0);
      }
      break;
    // d = y, then cmov d = x where the condition holds
    case ::Op::Select: {
      Inst *x = b, *y = i->args[2], *t = nullptr;
      u16 op = CMOVNE;
      u32 rc;
      if (folded[a->id]) {
        if (u16 br = zeroTest(a, t)) {
          op = cmovOf(br);
          // y tested: d = x and the inverse cmov, so d need not copy y (abs)
          if (t == y && !(isC(x) && fitsLit(x->imm))) {
            std::swap(x, y);
            op = (u16)(CMOVEQ + ((op - CMOVEQ) ^ 1));
          }
          rc = reg(t);
        } else {
          // folded Ne: cmpeq + cmoveq saves the inverting cmpeq 0
          rc = newV();
          cmpInto(rc, ::Op::Eq, a->args[0], a->args[1]);
          op = CMOVEQ;
        }
      } else
        rc = reg(a);
      // prefer an 8-bit literal in the cmov operand (saves materializing y)
      if (isC(y) && fitsLit(y->imm) && !(isC(x) && fitsLit(x->imm))) {
        std::swap(x, y);
        op = (u16)(CMOVEQ + ((op - CMOVEQ) ^ 1));
      }
      MInst m = mP(op);
      m.nd = 1;
      m.r[0] = v(i);
      m.r[1] = rc;
      if (isC(x) && fitsLit(x->imm)) {
        m.nu = 2;
        m.imm = x->imm;
        m.r[2] = v(i);
      } else {
        m.nu = 3;
        m.r[2] = reg(x);
        m.r[3] = v(i);
      }
      copyTo(v(i), y);
      put(m);
      break;
    }
    case ::Op::SExt: ext(i, a, true); break;
    case ::Op::ZExt: ext(i, a, false); break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Prefetch: {
      MInst m = mS(PREFETCH, 0, 0, 0);
      m.nu = 1;
      addrMode(a, m, 0, 1);
      m.aux = i->imm != 0;
      put(m);
      break;
    }
    case ::Op::Call:
    case ::Op::CallInd: call(i); break;
    case ::Op::Syscall: syscall(i); break;
    case ::Op::Br: {
      putBr(P_J, i->tgt[0]->id);
      break;
    }
    case ::Op::CondBr: branch(i); break;
    // the table holds the targets' offsets from its start
    case ::Op::JumpTable: {
      u32 t = newV(), p = newV(), e = newV(), q = newV();
      auto _h0 = table(i->bb);
      MInst& l = putP(P_LAB);
      l.nd = 1;
      l.r[0] = t;
      l.sym = _h0;
      putR(S4ADDQ, p, reg(a), t);
      putI(LDL, e, p, 0);
      putR(ADDQ, q, t, e);
      MInst& j = putP(P_JR);
      j.nu = 1;
      j.r[0] = q;
      break;
    }
    case ::Op::Ret: stdRet(i, P_RET); break;
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  void entry() override { stdEntry(P_ENTRY); }
};

}  // namespace

void Alpha::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, ext, ieee);
  s.run();
  // gp for the function's addresses, computed once at the entry
  if (s.gpv) {
    MInst g = mP(P_GP);
    g.nd = 1;
    g.r[0] = s.gpv;
    g.line = mf.line;
    g.file = mf.file;
    mf.blocks[0].insts.insert(1, g);
  }
}

}  // namespace alpha
