// rivr - MIPS instruction selection (o32 and n64)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "mips.h"
#include "codegen/isel.h"

namespace mips {

// lui sign extends on 64-bit cores; wider constants are built 16 bits at
// a time from their top, trailing zero chunks by one shift
void li(Vec<MInst>& out, u32 rd, i64 v, bool w64) {
  if (!w64)
    v = (i32)v;
  if (fits16(v)) {
    out.push(mI(ADDIU, rd, ZERO, v));
    return;
  }
  if (fitsU16(v)) {
    out.push(mI(ORI, rd, ZERO, v));
    return;
  }
  if (v >= INT32_MIN && v <= INT32_MAX) {
    MInst m = mI(LUI, rd, 0, (v >> 16) & 0xffff);
    m.nu = 0;
    out.push(m);
    if (v & 0xffff)
      out.push(mI(ORI, rd, rd, v & 0xffff));
    return;
  }
  u32 s = 0;
  while (!(v & 0xffff)) {
    v >>= 16;
    s += 16;
  }
  if (s) {
    li(out, rd, v, true);
    out.push(mI(SLL, rd, rd, s));
    return;
  }
  li(out, rd, v >> 16, true);
  out.push(mI(SLL, rd, rd, 16));
  out.push(mI(ORI, rd, rd, v & 0xffff));
}

struct Sel : ISel {
  bool w64, be, r1, r2;
  bool pic;
  u32 base = 0;  // pic: the function's address, t9 at its entry
  Sel(IRModule& m, IRFunc& fn, MFunc& out, bool n64, bool bigEndian, bool rev1, bool rev2, bool p)
      : ISel(m, fn, out), w64(n64), be(bigEndian), r1(rev1), r2(rev2), pic(p) {
    foldsData = !w64 && !pic;
    if (foldsData)
      findLoops();
  }
  // the address operand of pic addresses and calls
  void addBase(MInst& m) {
    if (!pic)
      return;
    if (!base)
      base = newV();
    m.r[m.nd + m.nu++] = base;
  }

  u32 W() const { return w64 ? 64 : 32; }
  // integer constants at the word width (o32 words are 32 bits)
  i64 cv(Inst* c) const { return w64 ? c->imm : (i64)(i32)c->imm; }
  bool cI(Inst* c) const { return isC(c) && !isFloatTy(c->ty); }
  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0; }
  // FPR copies in the value's format: mov.d of a single is unpredictable (the R12000 loses it)
  MInst mov(u32 d, u32 s, bool single = false) {
    MInst m = mMV(d, s);
    if (fp(d)) {
      m.op = P_FMV;
      m.imm = single;
    }
    return m;
  }

  i32 cvtSlot = -1;  // o32: a stack slot for unsigned conversions
  u32 slot() {
    if (cvtSlot < 0) {
      mf.slots.push(MSlot{8, 8, 0});
      cvtSlot = (i32)mf.slots.n - 1;
    }
    return (u32)cvtSlot;
  }
  MInst atSlot(MInst m, i64 off) {
    m.flags = MF_FRAME;
    m.sym = slot();
    m.imm = off;
    return m;
  }

  // constant pool entry in read-only data, deduplicated by width and bits
  Vec<std::pair<u64, u32>> pool;
  u32 poolEntry(u64 bits, u32 size) {
    for (auto& p : pool)
      if (p.first == bits && M.globals[p.second].data.n == size)
        return p.second;
    Global& g = M.globals.add();
    char nm[32];
    snprintf(nm, sizeof nm, ".Lfp%u", M.globals.n - 1);
    g.name = strtab.intern(nm);
    g.align = size;
    for (u32 k = 0; k < size; k++)
      g.data.push((u8)(bits >> (8 * (be ? size - 1 - k : k))));
    pool.push(std::make_pair(bits, M.globals.n - 1));
    return M.globals.n - 1;
  }
  void la(u32 d, u32 sym, bool func = false) {
    MInst m;
    m.op = func ? P_LAF : P_LA;
    m.nd = 1;
    m.r[0] = d;
    m.sym = sym;
    addBase(m);
    put(m);
  }

  // n64 moves the bits through an integer register; o32 doubles (two FPRs
  // in the FR=0 mode of MIPS II) come from the pool, +0.0 converted from 0
  void fconst(u32 d, Inst* c) {
    bool single = c->ty == IT_F32;
    u64 bits = single ? (u64)(u32)c->imm : (u64)c->imm;
    if (!single && !w64) {
      if (!bits) {
        put(mI(MTC1, d, ZERO, 0));
        put(mI(CVT, d, d, FMT_D | FMT_W << 8));
        return;
      }
      u32 sym = poolEntry(bits, 8);
      if (foldsData) {
        MInst m = mI(LDC1, d, ZERO, 0);
        m.flags = MF_DATA;
        m.sym = sym;
        m.aux = 1;
        put(m);
        return;
      }
      u32 t = newV();
      la(t, sym);
      MInst m = mI(LDC1, d, t, 0);
      m.aux = 1;
      put(m);
      return;
    }
    u32 t = ZERO;
    if (bits) {
      t = newV();
      li(cb->insts, t, (i64)bits, w64);
    }
    put(mI(single ? MTC1 : DMTC1, d, t, 0));
  }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      if (!cv(i))
        return ZERO;
      u32 t = newV();
      li(cb->insts, t, cv(i), w64);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst m = mI(ADDIU, t, SP, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    case ::Op::Global:
      if (u32 r = dataReg(i))
        return r;
      [[fallthrough]];
    case ::Op::Func: {
      u32 t = newV();
      la(t, (u32)i->imm, i->op == ::Op::Func);
      if (i->op == ::Op::Global)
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
      li(cb->insts, dst, cv(a), w64);
    else
      put(mov(dst, reg(a), a->ty == IT_F32));
  }

  // a word product of the low 32 bits: mult, for the low half only
  bool mul32(Inst* i) const { return w64 && i->op == ::Op::Mul && i->lowBits && i->lowBits <= 32; }
  // x's register holds a sign extended 32-bit value: narrow loads and
  // extensions, values below 2^31 and the results of the 32-bit forms
  bool isSext32(Inst* x) const {
    if (cI(x))
      return cv(x) == (i32)cv(x);
    if ((x->op == ::Op::Load || x->op == ::Op::Arg) && x->size && x->size * 8u <= (x->sign ? 32u : 31u))
      return true;
    if ((x->op == ::Op::SExt && x->imm <= 32) || (x->zeroAbove && x->zeroAbove <= 31) || mul32(x))
      return true;
    bool uns = x->op == ::Op::DivU || x->op == ::Op::RemU;
    bool div = x->op == ::Op::DivS || x->op == ::Op::RemS || (uns && x->lowBits && x->lowBits <= 32);
    return w64 && div && x->imm == 32;
  }
  u32 sext32(Inst* x) {
    u32 r = reg(x);
    if (isSext32(x))
      return r;
    u32 t = newV();
    put(mI(SLL32, t, r, 0));
    return t;
  }
  // HI and LO of the block's last multiply or divide hold op of a, b (lo:
  // the low product, mult's and multu's alike) unless something since
  // changed a or b or called: a quotient and remainder share one div
  bool hiloOf(u16 op, u32 a, u32 b, bool lo, bool w) {
    for (u32 k = cb->insts.n; k-- > 0;) {
      const MInst& m = cb->insts[k];
      if (m.flags & MF_DBG)
        continue;
      if (m.op == MUL)
        return false;
      if (m.op >= MULT && m.op <= DIVU) {
        bool mul = op <= MULTU && m.op <= MULTU;
        bool same = (m.r[2] == a && m.r[3] == b) || (mul && m.r[2] == b && m.r[3] == a);
        return same && m.aux == w && (m.op == op || (mul && lo));
      }
      if (m.op == P_CALL || m.op == P_CALLR || m.op == SYSCALL)
        return false;
      for (u32 j = 0; j < m.nd; j++)
        if (m.r[j] == a || m.r[j] == b)
          return false;
    }
    return false;
  }

  // d = a op b, op with a 16-bit immediate where b (or a, commutative) fits
  void rri(u16 opr, u16 opi, Inst* d, Inst* a, Inst* b, bool commut, bool uimm) {
    auto ok = [&](Inst* c) { return cI(c) && (uimm ? fitsU16(cv(c)) : fits16(cv(c))); };
    if (commut && ok(a) && !ok(b))
      std::swap(a, b);
    if (ok(b)) {
      put(mI(opi, v(d), reg(a), cv(b)));
      return;
    }
    u32 ra = reg(a), rb = reg(b);
    put(mR(opr, v(d), ra, rb));
  }

  // n for a constant of n low ones (2^n - 1), else 0
  u32 lowOnes(Inst* c) {
    if (!cI(c) || !cv(c))
      return 0;
    u64 v = (u64)cv(c) & (w64 ? ~0ull : 0xffffffffull);
    if (v & (v + 1))
      return 0;
    u32 n = 0;
    while (v) {
      v >>= 1;
      n++;
    }
    return n;
  }
  // the low n bits of a, zero extended
  void zext(u32 d, u32 a, u32 n) {
    if (n <= 16) {
      put(mI(ANDI, d, a, (1 << n) - 1));
      return;
    }
    if (n >= W()) {
      put(mMV(d, a));
      return;
    }
    if (r2 && n <= 32 && (w64 || n > 16)) {
      put(mI(DEXT, d, a, n << 8));
      return;
    }
    u32 t = newV();
    put(mI(SLL, t, a, W() - n));
    put(mI(SRL, d, t, W() - n));
  }
  void sext(u32 d, u32 a, u32 n) {
    if (n >= W()) {
      put(mMV(d, a));
      return;
    }
    if (n == 32) {
      put(mI(SLL32, d, a, 0));
      return;
    }
    if (r2 && (n == 8 || n == 16)) {
      put(mI(n == 8 ? SEB : SEH, d, a, 0));
      return;
    }
    u32 t = newV();
    put(mI(SLL, t, a, W() - n));
    put(mI(SRA, d, t, W() - n));
  }

  // the register of compare c and whether it holds when that is nonzero
  // (else when it is zero)
  u32 condReg(Inst* c, bool& nz) {
    Inst *a = c->args[0], *b = c->args[1];
    u32 t = newV();
    nz = true;
    switch (c->op) {
    case ::Op::Eq:
    case ::Op::Ne:
      nz = c->op == ::Op::Ne;
      if (cI(b) && !cv(b))
        return reg(a);
      if (cI(a) && !cv(a))
        return reg(b);
      if (cI(a))
        std::swap(a, b);
      if (cI(b) && fitsU16(cv(b))) {
        put(mI(XORI, t, reg(a), cv(b)));
        return t;
      }
      {
        u32 ra = reg(a), rb = reg(b);
        put(mR(XOR, t, ra, rb));
      }
      return t;
    case ::Op::LtS:
    case ::Op::LtU: {
      bool u = c->op == ::Op::LtU;
      if (cI(b) && fits16(cv(b))) {
        put(mI(u ? SLTIU : SLTI, t, reg(a), cv(b)));
        return t;
      }
      u32 ra = reg(a), rb = reg(b);
      put(mR(u ? SLTU : SLT, t, ra, rb));
      return t;
    }
    case ::Op::LeS:
    case ::Op::LeU: {
      // a <= c is a < c + 1 below the largest value, else !(b < a)
      bool u = c->op == ::Op::LeU;
      if (cI(b)) {
        i64 n = cv(b) + 1;
        // cv() sign extends: the largest unsigned value is -1 in both widths
        bool wraps = u ? cv(b) == -1 : cv(b) == (w64 ? INT64_MAX : INT32_MAX);
        if (!w64)
          n = (i32)n;
        if (!wraps && fits16(n)) {
          put(mI(u ? SLTIU : SLTI, t, reg(a), n));
          return t;
        }
      }
      u32 ra = reg(a), rb = reg(b);
      put(mR(u ? SLTU : SLT, t, rb, ra));
      nz = false;
      return t;
    }
    default: fatal("internal: bad compare");
    }
  }
  void setcc(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    u32 d = v(i);
    if (i->op == ::Op::Eq || i->op == ::Op::Ne) {
      u32 x;
      if (cI(b) && !cv(b))
        x = reg(a);
      else if (cI(b) && fitsU16(cv(b))) {
        x = newV();
        put(mI(XORI, x, reg(a), cv(b)));
      } else {
        u32 ra = reg(a), rb = reg(b);
        x = newV();
        put(mR(XOR, x, ra, rb));
      }
      if (i->op == ::Op::Eq)
        put(mI(SLTIU, d, x, 1));
      else
        put(mR(SLTU, d, ZERO, x));
      return;
    }
    bool nz;
    u32 t = condReg(i, nz);
    if (nz)
      put(mMV(d, t));
    else
      put(mI(XORI, d, t, 1));
  }

  // c.cond code of a float compare, the branch or value inverted for FNe
  static u32 fcond(::Op op, bool& inv) {
    inv = op == ::Op::FNe;
    return op == ::Op::FLt ? C_OLT : op == ::Op::FLe ? C_OLE
                                                     : C_EQ;
  }
  void fcmp(Inst* c, bool& inv) {
    u32 ra = reg(c->args[0]), rb = reg(c->args[1]);
    MInst m = mP(FCMP);
    m.nu = 2;
    m.r[0] = ra;
    m.r[1] = rb;
    m.imm = fcond(c->op, inv) | (c->args[0]->ty == IT_F32 ? 0x10 : 0);
    put(m);
  }

  // MIPS IV / MIPS32r2 (FT_MADD): msub takes a negated addend, nmadd and nmsub
  // negate the rounded sum, which signed zeros (c - a * b) do not permit for a negated product
  u32 fmaNegs(u8 ty) override { return w64 || r2 ? 2 : 0; }
  bool fmaNegSum(u8 ty) override { return w64 || r2; }
  void madd(Inst* d, Inst* f, bool negSum) {
    u32 neg = 0, ra = reg(fmaArg(f, 0, neg)), rb = reg(fmaArg(f, 1, neg)), rc = reg(fmaArg(f, 2, neg));
    MInst m = mR((u16)(FMADD + (negSum ? 2 : 0) + (neg >> 1)), v(d), ra, rb);
    m.nu = 3;
    m.r[3] = rc;
    m.imm = f->ty == IT_F32;
    put(m);
  }

  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }
  bool foldsSelect(Inst* c) override { return (w64 || r1) && isCmp(c->op); }
  bool hasInsert() override { return true; }
  bool insertOk(const Insert& r) override {
    return r2 && r.bits == W() && (r.y || !r.k) && (!r.off || (r.off < 32 && r.width <= 32 && r.off + r.width <= W()));
  }
  void insert(Inst* i, const Insert& r) {
    u32 s = r.y ? reg(r.y) : ZERO;
    if (r.off) {
      u32 t = newV();
      put(mI(DEXT, t, s, r.off | r.width << 8));
      s = t;
    }
    u32 d = v(i);
    put(mMV(d, reg(r.x)));
    MInst m = mR(DINS, d, s, d);
    m.imm = r.lsb | r.width << 8;
    put(m);
  }
  MInst br2(u16 op, u32 a, u32 b, u32 blk) {
    MInst m = mP(op);
    m.nu = 2;
    m.r[0] = a;
    m.r[1] = b;
    m.sym = blk;
    return m;
  }
  MInst br1(u16 op, u32 a, u32 blk) {
    MInst m = mP(op);
    m.nu = 1;
    m.r[0] = a;
    m.sym = blk;
    return m;
  }
  void branch(Inst* t) {
    Inst* c = t->args[0];
    u32 tb = t->tgt[0]->id;
    if (folded[c->id] && isFCmp(c->op)) {
      bool inv;
      fcmp(c, inv);
      MInst m = mP(inv ? BC1F : BC1T);
      m.sym = tb;
      put(m);
    } else if (folded[c->id]) {
      Inst *a = c->args[0], *b = c->args[1];
      bool z0 = cI(a) && !cv(a), z1 = cI(b) && !cv(b);
      switch (c->op) {
      case ::Op::Eq:
      case ::Op::Ne: {
        u32 ra = reg(a), rb = reg(b);
        put(br2(c->op == ::Op::Eq ? BEQ : BNE, ra, rb, tb));
        break;
      }
      // compares with zero branch on the sign
      case ::Op::LtS:
      case ::Op::LeS:
        if (z1) {
          put(br1(c->op == ::Op::LtS ? BLTZ : BLEZ, reg(a), tb));
          break;
        }
        if (z0) {
          put(br1(c->op == ::Op::LtS ? BGTZ : BGEZ, reg(b), tb));
          break;
        }
        [[fallthrough]];
      default: {
        if (c->op == ::Op::LtU && z0) {
          put(br2(BNE, reg(b), ZERO, tb));
          break;
        }
        if (c->op == ::Op::LeU && z1) {
          put(br2(BEQ, reg(a), ZERO, tb));
          break;
        }
        bool nz;
        u32 r = condReg(c, nz);
        put(br2(nz ? BNE : BEQ, r, ZERO, tb));
      }
      }
    } else {
      put(br2(BNE, reg(c), ZERO, tb));
    }
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // base + signed 16-bit displacement; n64/r2 float accesses also base + index
  bool dataFold(Inst*, i64, u32) override { return foldsData && !curInLoop(); }
  bool dispOk(i64 d) override { return fits16(d); }
  bool fpMem = false;
  u32 indexShifts(u32 size) override { return fpMem && (M.features & FT_INDEXED) ? ISel::indexShifts(size) : 0; }
  void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size, bool fl) {
    fpMem = fl;
    Addr r = address(a, size);
    fpMem = false;
    if (r.index) {
      m.r[baseIdx] = reg(r.base);
      u32 x = m.nd + m.nu++;
      m.r[x] = reg(r.index);
      m.base = (u8)baseIdx;
      m.index = (u8)x;
      m.op = (u16)(m.op - LWC1 + LWXC1);
      return;
    }
    if (r.slot >= 0) {
      m.r[baseIdx] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (r.base->op == ::Op::Global && dataFolded(r.base, r.disp, size)) {
      m.r[baseIdx] = ZERO;
      m.flags = MF_DATA;
      m.sym = (u32)r.base->imm;
    } else {
      m.r[baseIdx] = reg(r.base);
    }
    m.imm = r.disp;
  }
  void load(Inst* i) {
    static const u16 ops[][4] = {{LBU, LHU, LWU, LD}, {LB, LH, LW, LD}};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    u16 op = isFloatTy(i->ty) ? (u16)(i->size == 4 ? LWC1 : LDC1) : ops[i->sign][k];
    if (!w64 && op == LWU)
      op = LW;
    MInst m = mI(op, v(i), 0, 0);
    addrMode(i->args[0], m, 1, i->size, isFloatTy(i->ty));
    put(m);
  }
  void store(Inst* i) {
    static const u16 ops[] = {SB, SH, SW, SD};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 4 ? SWC1 : SDC1) : ops[k], 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    addrMode(i->args[0], m, 0, i->size, f);
    put(m);
  }

  // argument registers a0-a7 and f12-f19 (o32: f12, f14), results v0, v1
  // (more of rivr's own in a0..) and f0, f2, ...; P_ENTRY and P_CALL aux
  // bits 0-7 are $4-$11, 8-15 f12-f19, P_RET's the result registers
  static u32 argReg(const ArgLoc& l) { return l.fp ? F12 + l.reg : A0 + l.reg; }
  static u32 argBit(u32 r) { return r >= F0 ? 1u << (AUX_REGS + r - F12) : 1u << (r - A0); }
  static u32 resReg(const ArgLoc& l) { return l.fp ? F0 + 2 * l.reg : l.reg < 2 ? V0 + l.reg
                                                                                : A0 + l.reg - 2; }
  static u32 resBit(const ArgLoc& l) { return 1u << (l.fp ? AUX_REGS + l.reg : l.reg); }
  // stack words by type
  u16 stackOp(u8 ty, bool load) {
    if (ty == IT_F32)
      return load ? LWC1 : SWC1;
    if (ty == IT_F64)
      return load ? LDC1 : SDC1;
    return w64 ? (load ? LD : SD) : (load ? LW : SW);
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
    for (u32 k = 0; k < av.n; k++) {
      if (al[k].stack)
        continue;
      u32 r = argReg(al[k]);
      // the helper calls of the expansion pass an o32 single for an
      // integer register as it is: its bits
      if (fp(av[k]) != fp(r)) {
        if (i->args[k + first]->ty == IT_F64)
          fatal("internal: a double for an integer register pair");
        put(mI(fp(r) ? MTC1 : MFC1, r, av[k], 0));
      } else {
        put(mov(r, av[k], i->args[k + first]->ty == IT_F32));
      }
      c.aux |= argBit(r);
    }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else {
      c.sym = (u32)i->imm;
      addBase(c);
    }
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), resReg(g.rets[0]), i->ty == IT_F32));
  }

  // pic opts out: its calls go through t9 from the function's base
  bool tailOk(Inst* i) override { return !pic; }
  bool tailStack() override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    const Vec<ArgLoc>& al = g.locs;
    for (u32 k = 0; k < av.n; k++)
      if (al[k].stack) {
        MInst s = mS(stackOp(i->args[k]->ty, false), SP, av[k], al[k].off);
        s.flags = MF_INARG;
        put(s);
      }
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++) {
      if (al[k].stack)
        continue;
      u32 r = argReg(al[k]);
      if (fp(av[k]) != fp(r) && i->args[k]->ty == IT_F64)
        fatal("internal: a double for an integer register pair");
      if (fp(av[k]) != fp(r))
        put(mI(fp(r) ? MTC1 : MFC1, r, av[k], 0));
      else
        put(mov(r, av[k], i->args[k]->ty == IT_F32));
      c.aux |= argBit(r);
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  // o32 passes the fifth and sixth argument at 16(sp) and 20(sp); the
  // number goes into v0 last
  void syscall(Inst* i) {
    Vec<u32> av;
    for (u32 k = 1; k < i->args.n; k++)
      av.push(reg(i->args[k]));
    u32 nreg = w64 ? 8 : 4;
    for (u32 k = nreg; k < av.n; k++)
      put(mS(SW, SP, av[k], 4 * k));
    if (av.n > nreg && 4 * av.n > mf.outArgs)
      mf.outArgs = 4 * av.n;
    for (u32 k = 0; k < av.n && k < nreg; k++)
      put(mMV(A0 + k, av[k]));
    copyTo(V0, i->args[0]);
    MInst c = mP(SYSCALL);
    c.aux = av.n;
    put(c);
    if (hasRealUser(i))
      put(mMV(v(i), V0));
  }

  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 single = a->ty == IT_F32;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {FADD, FSUB, FMUL, FDIV};
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(ops[(int)i->op - (int)::Op::FAdd], v(i), ra, rb);
      m.imm = single;
      put(m);
      break;
    }
    case ::Op::FNeg:
      if (folded[a->id] == F_NEG)
        madd(i, a, true);
      else
        put(mI(FNEG, v(i), reg(a), single));
      break;
    case ::Op::FMA: madd(i, i, false); break;
    case ::Op::FAbs: put(mI(FABS, v(i), reg(a), single)); break;
    case ::Op::FSqrt: put(mI(FSQRT, v(i), reg(a), single)); break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      bool inv;
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(FSET, v(i), ra, rb);
      m.imm = fcond(i->op, inv) | (single ? 0x10 : 0);
      if (inv)
        m.imm |= 0x20;
      put(m);
      break;
    }
    case ::Op::IToF: {
      u32 to = i->ty == IT_F32 ? FMT_S : FMT_D;
      if (!w64 && !i->sign) {
        // o32 u32: 2^52 + x built in memory minus 2^52 is x exactly
        u32 h = newV(), x = newV(RC_FP), c = newV(RC_FP), r = to == FMT_S ? newV(RC_FP) : v(i);
        MInst hi = mI(LUI, h, 0, 0x4330);
        hi.nu = 0;
        put(hi);
        put(atSlot(mS(SW, SP, h, 0), be ? 0 : 4));
        put(atSlot(mS(SW, SP, reg(a), 0), be ? 4 : 0));
        put(atSlot(mI(LDC1, x, SP, 0), 0));
        put(atSlot(mS(SW, SP, ZERO, 0), be ? 4 : 0));
        put(atSlot(mI(LDC1, c, SP, 0), 0));
        put(mR(FSUB, r, x, c));
        if (to == FMT_S)
          put(mI(CVT, v(i), r, FMT_S | FMT_D << 8));
        break;
      }
      // n64 u64: below 2^63 directly, else half of it (the dropped bit
      // kept as a sticky bit, so it rounds once) doubled
      if (w64 && !i->sign) {
        u32 x = reg(a), h = newV(), lb = newV(), hs = newV(), c = newV();
        u32 fa = newV(RC_FP), ca = newV(RC_FP), da = newV(RC_FP), fb = newV(RC_FP), cb2 = newV(RC_FP);
        put(mI(SRL, h, x, 1));
        put(mI(ANDI, lb, x, 1));
        put(mR(OR, hs, h, lb));
        put(mI(DMTC1, fa, hs, 0));
        put(mI(CVT, ca, fa, to | FMT_L << 8));
        MInst add = mR(FADD, da, ca, ca);
        add.imm = to == FMT_S;
        put(add);
        put(mI(DMTC1, fb, x, 0));
        put(mI(CVT, cb2, fb, to | FMT_L << 8));
        put(mR(SLT, c, x, ZERO));
        put(mov(v(i), cb2, to == FMT_S));
        MInst m = mR(FMOVN, v(i), da, c);
        m.nu = 3;
        m.r[3] = v(i);
        m.imm = to == FMT_S;
        put(m);
        break;
      }
      u32 t = newV(RC_FP);
      put(mI(w64 ? DMTC1 : MTC1, t, reg(a), 0));
      put(mI(CVT, v(i), t, to | (w64 ? FMT_L : FMT_W) << 8));
      break;
    }
    case ::Op::FToI: {
      u32 from = single ? FMT_S : FMT_D;
      // n64 to u64: from 2^63 on, the conversion of x - 2^63 with the top bit set
      if (w64 && !i->sign) {
        u32 x = reg(a), k = newV(RC_FP), y = newV(RC_FP), ta = newV(RC_FP), tb = newV(RC_FP);
        u32 ra = newV(), rb = newV(), top = newV(), rc = newV();
        Inst two63;
        two63.op = ::Op::Const;
        two63.ty = a->ty;
        two63.imm = single ? 0x5f000000 : 0x43e0000000000000;
        fconst(k, &two63);
        put(mI(TRUNC, ta, x, from | 0x100));
        put(mI(DMFC1, ra, ta, 0));
        MInst sub = mR(FSUB, y, x, k);
        sub.imm = single;
        put(sub);
        put(mI(TRUNC, tb, y, from | 0x100));
        put(mI(DMFC1, rb, tb, 0));
        li(cb->insts, top, INT64_MIN, true);
        put(mR(XOR, rc, rb, top));
        MInst c = mP(FCMP);
        c.nu = 2;
        c.r[0] = x;
        c.r[1] = k;
        c.imm = C_OLT | (single ? 0x10 : 0);
        put(c);
        put(mMV(v(i), rc));
        MInst m = mR(MOVT, v(i), ra, v(i));
        m.nu = 2;
        put(m);
        break;
      }
      u32 t = newV(RC_FP);
      put(mI(TRUNC, t, reg(a), from | (w64 ? 0x100 : 0)));
      put(mI(w64 ? DMFC1 : MFC1, v(i), t, 0));
      break;
    }
    case ::Op::FConv: {
      u32 to = i->ty == IT_F32 ? FMT_S : FMT_D;
      put(mI(CVT, v(i), reg(a), to | (single ? FMT_S : FMT_D) << 8));
      break;
    }
    default: fatal("internal: bad float operation");
    }
  }

  void rotate(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    u32 bits = (u32)i->imm;
    bool left = i->op == ::Op::RotL, word = w64 && bits == 32;
    // n64's word rotates read sign extended words and sign extend
    u32 x = reg(a);
    if (word) {
      u32 t = newV();
      put(mI(SLL32, t, x, 0));
      x = t;
    }
    bool fix = word && !(i->lowBits && i->lowBits <= 32);
    u32 d = fix ? newV() : v(i);
    if (cI(b)) {
      u32 s = (u32)cv(b) & (bits - 1);
      if (left)
        s = (bits - s) & (bits - 1);
      put(mI(word ? ROTR32 : ROTR, d, x, s));
    } else {
      u32 rb = reg(b);
      if (left) {
        u32 t = newV();
        put(mR(SUBU, t, ZERO, rb));
        rb = t;
      }
      put(mR(word ? ROTRV32 : ROTRV, d, x, rb));
    }
    if (fix)
      zext(v(i), d, 32);
  }
  // r2: bytes swapped within halfwords, then halfwords within the word
  void bswap(Inst* i) {
    u32 bits = (u32)i->imm, x = reg(i->args[0]);
    if (!w64) {
      u32 t = bits == 16 ? newV() : v(i);
      put(mI(WSBH, t, x, 0));
      if (bits == 16)
        put(mI(ANDI, v(i), t, 0xffff));
      else
        put(mI(ROTR, v(i), t, 16));
      return;
    }
    u32 t = newV();
    put(mI(DSBH, t, x, 0));
    if (bits == 16) {
      put(mI(ANDI, v(i), t, 0xffff));
      return;
    }
    u32 h = bits == 64 ? v(i) : newV();
    put(mI(DSHD, h, t, 0));
    if (bits == 32)
      put(mI(SRL, v(i), h, 32));
  }

  void inst(Inst* i) override {
    Inst *a = i->args.n > 0 ? i->args[0] : nullptr, *x;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 lsb, bw;
    bool sgn;
    if (r2 && bitField(i, W(), x, lsb, bw, sgn) && !sgn && lsb < 32 && bw <= 32 && lsb + bw <= W()) {
      put(mI(DEXT, v(i), reg(x), lsb | bw << 8));
      return;
    }
    if (const Insert* r = insertAt(i)) {
      insert(i, *r);
      return;
    }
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
    case ::Op::Sp: put(mov(v(i), SP)); break;
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv:
    case ::Op::FNeg:
    case ::Op::FMA:
    case ::Op::FSqrt:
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
    // mfc1 sign extends a single's bits on n64: zero extended unless only
    // the low word is read
    case ::Op::Bitcast:
      if (isFloatTy(i->ty)) {
        put(mI(i->ty == IT_F32 ? MTC1 : DMTC1, v(i), reg(a), 0));
        break;
      }
      if (a->ty == IT_F32 && w64 && (!i->lowBits || i->lowBits > 32)) {
        u32 t = newV();
        put(mI(MFC1, t, reg(a), 0));
        zext(v(i), t, 32);
      } else {
        put(mI(a->ty == IT_F32 ? MFC1 : DMFC1, v(i), reg(a), 0));
      }
      break;
    case ::Op::Add: rri(ADDU, ADDIU, i, a, b, true, false); break;
    case ::Op::Sub:
      if (cI(b) && fits16(-cv(b))) {
        put(mI(ADDIU, v(i), reg(a), -cv(b)));
        break;
      }
      {
        u32 ra = reg(a), rb = reg(b);
        put(mR(SUBU, v(i), ra, rb));
      }
      break;
    case ::Op::Mul:
      if (r1 && (!w64 || mul32(i))) {
        bool w = mul32(i);
        put(mR(MUL, v(i), w ? sext32(a) : reg(a), w ? sext32(b) : reg(b)));
        break;
      }
      [[fallthrough]];
    case ::Op::DivS:
    case ::Op::DivU:
    case ::Op::RemS:
    case ::Op::RemU:
    case ::Op::MulHU: {
      u16 op = i->op == ::Op::Mul ? MULT : i->op == ::Op::MulHU                     ? MULTU
                                       : i->op == ::Op::DivS || i->op == ::Op::RemS ? DIV
                                                                                    : DIVU;
      bool hi = i->op == ::Op::MulHU || i->op == ::Op::RemS || i->op == ::Op::RemU;
      // n64 divides of the low 32 bits and products read in the low 32
      // bits only (aux 1): of sign extended operands (MIPS64 leaves mult of
      // others unpredictable), with sign extended results
      bool w = mul32(i) || (w64 && i->op != ::Op::Mul && i->op != ::Op::MulHU && i->imm == 32);
      u32 ra = w ? sext32(a) : reg(a), rb = w ? sext32(b) : reg(b);
      if (!hiloOf(op, ra, rb, !hi, w)) {
        MInst m;
        m.op = op;
        m.nd = 2;
        m.nu = 2;
        m.r[0] = HI;
        m.r[1] = LO;
        m.r[2] = ra;
        m.r[3] = rb;
        m.aux = w;
        put(m);
      }
      bool zx = w && op == DIVU && !(i->lowBits && i->lowBits <= 32);
      u32 d = zx ? newV() : v(i);
      MInst mf = mI(hi ? MFHI : MFLO, d, hi ? HI : LO, 0);
      mf.aux = w;
      put(mf);
      if (zx)
        zext(v(i), d, 32);
      break;
    }
    case ::Op::And: {
      u32 n = lowOnes(cI(a) ? a : b);
      if (n > 16) {
        zext(v(i), reg(cI(a) ? b : a), n);
        break;
      }
      rri(AND, ANDI, i, a, b, true, true);
      break;
    }
    case ::Op::Or: rri(OR, ORI, i, a, b, true, true); break;
    case ::Op::Xor: rri(XOR, XORI, i, a, b, true, true); break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      int k = (int)i->op - (int)::Op::Shl;
      if (cI(b)) {
        u32 s = (u32)cv(b) & (W() - 1);
        if (!s)
          put(mMV(v(i), reg(a)));
        else
          put(mI((u16)(SLL + k), v(i), reg(a), s));
      } else {
        // the shift instructions take the count modulo the word size
        u32 ra = reg(a), rb = reg(b);
        put(mR((u16)(SLLV + k), v(i), ra, rb));
      }
      break;
    }
    case ::Op::RotL:
    case ::Op::RotR: rotate(i); break;
    case ::Op::Bswap: bswap(i); break;
    case ::Op::Clz: {
      u32 n = (u32)i->imm, ra = reg(a);
      if (n == W() || (w64 && n == 32)) {
        MInst m = mI(CLZ, v(i), w64 && n == 32 ? sext32(a) : ra, 0);
        m.aux = n == 32;
        put(m);
      } else {
        u32 t = newV(), c = newV();
        put(mI(ANDI, t, ra, (1ll << n) - 1));
        MInst m = mI(CLZ, c, t, 0);
        m.aux = 1;
        put(m);
        put(mI(ADDIU, v(i), c, -(i64)(32 - n)));
      }
      break;
    }
    case ::Op::Neg: put(mR(SUBU, v(i), ZERO, reg(a))); break;
    case ::Op::Not: put(mR(NOR, v(i), reg(a), ZERO)); break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id])
        setcc(i);
      break;
    // MIPS IV: the value for a false condition, replaced where it holds
    case ::Op::Select: {
      bool nz = true;
      u32 t = folded[a->id] ? condReg(a, nz) : reg(a);
      u32 rx = reg(b), ry = reg(i->args[2]), d = v(i);
      put(mov(d, ry, i->ty == IT_F32));
      MInst m = mR(nz ? MOVN : MOVZ, d, rx, t);
      m.nu = 3;
      m.r[3] = d;
      put(m);
      break;
    }
    case ::Op::SExt: sext(v(i), reg(a), (u32)i->imm); break;
    case ::Op::ZExt: zext(v(i), reg(a), (u32)i->imm); break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Prefetch: {
      MInst m = mP(PREF);
      m.nu = 1;
      addrMode(a, m, 0, 1, false);
      m.aux = i->imm ? 1 : 0;
      put(m);
      break;
    }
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
    // the table holds the targets' offsets from its start
    case ::Op::JumpTable: {
      u32 t = newV(), s = newV(), p = newV(), e = newV(), q = newV();
      MInst l = mP(P_LAB);
      l.nd = 1;
      l.r[0] = t;
      l.sym = table(i->bb);
      addBase(l);
      put(l);
      put(mI(SLL, s, reg(a), 2));
      put(mR(ADDU, p, t, s));
      put(mI(LW, e, p, 0));
      put(mR(ADDU, q, t, e));
      MInst j = mP(P_JR);
      j.nu = 1;
      j.r[0] = q;
      put(j);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        copyTo(resReg(f.abi.rets[k]), i->args[k]);
        r.aux |= resBit(f.abi.rets[k]);
      }
      put(r);
      break;
    }
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  // a 64-bit sll of a constant below 32 is the 32-bit sll, which sign
  // extends its result
  ::Op ext32() override { return w64 ? ::Op::SExt : ::Op::Const; }
  bool w32(MInst& m, bool last) override {
    if (m.op == SLL && m.imm < 32) {
      m.op = SLL32;
      return true;
    }
    if (m.op == MUL)
      return true;
    // moves from a 32-bit divide's HI or LO
    if ((m.op == MFLO || m.op == MFHI) && m.aux)
      return true;
    return m.op == P_MV && !last;
  }

  void entry() override {
    MInst e = mP(P_ENTRY);
    for (ArgLoc& l : f.abi.locs)
      if (!l.stack)
        e.aux |= argBit(argReg(l));
    put(e);
  }
};

void MIPS::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  // pic long jumps keep ra in t8
  ri.scratchFree[RC_INT] = pic ? 2 : 3;
  Sel s(m, f, mf, w64, bigEndian, ext & EXT_R1, ext & EXT_R2, pic);
  s.run();
  // pic: the function's address from t9, which calls set (the MIPS ABI's
  // convention), after P_ENTRY
  if (s.base) {
    MInst c = mMV(s.base, T9);
    Vec<MInst>& e = mf.blocks[0].insts;
    u32 k = 0;
    while (k < e.n && e[k].op != P_ENTRY)
      k++;
    if (k == e.n)
      fatal("internal: no entry");
    c.line = e[k].line;
    c.file = e[k].file;
    e.insert(k + 1, c);
  }
}

}  // namespace mips
