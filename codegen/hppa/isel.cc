// rivr - PA-RISC instruction selection (PA-RISC 1.1 32-bit, PA 2.0 wide)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "hppa.h"
#include "codegen/isel.h"

namespace hppa {

static bool fits14(i64 v) { return v >= -8192 && v <= 8191; }
static bool fits11(i64 v) { return v >= -1024 && v <= 1023; }
static bool fits5(i64 v) { return v >= -16 && v <= 15; }

// halfword lanes (MAX-1, MAX-2) and the logic of the integer registers
static const VecForm vecForms[] = {
    {::Op::Add, VL_16, VS_BIN, HADD},
    {::Op::Sub, VL_16, VS_BIN, HSUB},
    {::Op::Neg, VL_16, VS_NEG, HSUB},
    {::Op::And, VL_INT, VS_BIN, AND},
    {::Op::Or, VL_INT, VS_BIN, OR},
    {::Op::Xor, VL_INT, VS_BIN, XOR},
    {::Op::Not, VL_INT, VS_IMM, SUBI, -1},
    {::Op::Shl, VL_16, VS_SHIFT, HSHL},
    {::Op::ShrL, VL_16, VS_SHIFT, HSHR},
    {::Op::ShrA, VL_16, VS_SHIFT, HSHR, 16},
};

// result k of a class: r28, r29, then the argument registers downwards
static const u32 retInt[] = {RET0, RET1, 26, 25, 24, 23, R22, R21};

namespace {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out, HPPA& tgt) : ISel(m, fn, out), T(tgt), w64(tgt.w64), ext(tgt.ext), W(tgt.w64 ? 64 : 32) {
    vec = vecForms;
    nvec = countof(vecForms);
    foldsData = true;
    findLoops();
  }
  HPPA& T;
  bool w64;
  u32 ext;  // Ext
  u32 W;    // word bits

  u32 count = 0;  // the register of the counted loops (CountSet, CountBr)
  u32 counter() {
    if (!count)
      count = newV();
    return count;
  }
  u32 ap = 0;  // hppa64: the incoming argument pointer (r29 at the entry)

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0; }
  MInst mov(u32 d, u32 s) {
    MInst m = mMV(d, s);
    if (fp(d))
      m.op = P_FMV;
    return m;
  }
  // a constant operand as the word it is
  i64 cval(Inst* c) { return w64 ? c->imm : (i32)c->imm; }
  void li(u32 d, i64 v) {
    MInst m = mI(LI, d, 0, w64 ? v : (i32)v);
    m.nu = 0;
    put(m);
  }
  // the compare of a Cond: doublewords on hppa64 unless of the low 32 bits
  u32 dw(Inst* c) { return w64 && c->imm != 32 ? C_DW : 0; }

  // moves between the register files go through the frame marker's
  // scratch area (see scratchAt), as GCC's
  MInst atSlot(MInst m, i64 off) {
    m.imm = scratchAt(w64) + off;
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
      g.data.push((u8)(bits >> (8 * (size - 1 - k))));
    pool.push(std::make_pair(bits, M.globals.n - 1));
    return M.globals.n - 1;
  }
  // hppa64: a function value is its descriptor's address, read from a
  // doubleword the linker fills (R_PARISC_FPTR64), one per function
  u32 descWord(u32 fn) {
    char nm[32];
    snprintf(nm, sizeof nm, ".Lfd%u", fn);
    Sym s = strtab.intern(nm);
    for (u32 k = 0; k < M.globals.n; k++)
      if (M.globals[k].name == s)
        return k;
    Global& g = M.globals.add();
    g.name = s;
    g.align = 8;
    g.sect = Global::RELRO;
    for (u32 k = 0; k < 8; k++)
      g.data.push(0);
    g.refs.push(GlobalRef{0, true, fn, 0});
    return M.globals.n - 1;
  }
  void la(u32 d, u32 sym, bool func = false) {
    if (func && w64 && sym != FUNC_HERE) {
      MInst m = mI(LDD, d, R0, 0);
      m.flags = MF_DATA;
      m.sym = descWord(sym);
      put(m);
      return;
    }
    MInst m;
    m.op = func ? P_LAF : P_LA;
    m.nd = 1;
    m.r[0] = d;
    m.sym = sym;
    put(m);
  }
  void fconst(u32 d, u64 bits, bool single) {
    u32 t = newV();
    la(t, poolEntry(bits, single ? 4 : 8));
    put(mI(single ? FLDW : FLDD, d, t, 0));
  }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, (u64)i->imm, i->ty == IT_F32);
        return d;
      }
      if (!cval(i))
        return R0;
      u32 t = newV();
      li(t, i->imm);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst m = mI(LDO, t, SP, 0);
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
      la(t, (u32)i->imm, i->op == ::Op::Func);
      dataDef(i, t);
      return t;
    }
    default: return v(i);
    }
  }

  void copyTo(u32 dst, Inst* a) override {
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, (u64)a->imm, a->ty == IT_F32);
    else if (isC(a))
      li(dst, a->imm);
    else
      put(mov(dst, reg(a)));
  }

  void rr(u16 op, Inst* d, Inst* a, Inst* b) {
    u32 ra = reg(a), rb = reg(b);
    put(mR(op, v(d), ra, rb));
  }

  // add, addi, sub and subi setting the carry of the AddC or SubC after them
  // (kept though nothing else reads them); a - k is addi -k, whose carry is
  // sub's (no borrow) for k != 0
  void carry(Inst* d, Inst* a, Inst* b) {
    bool sub = d->op == ::Op::Sub;
    MInst m;
    if (sub && isC(a) && fits11(cval(a)))
      m = mI(SUBI, v(d), reg(b), cval(a));
    else if (isC(b) && cval(b) && fits11(sub ? -cval(b) : cval(b)))
      m = mI(ADDI, v(d), reg(a), sub ? -cval(b) : cval(b));
    else {
      u32 ra = reg(a), rb = reg(b);
      m = mR(sub ? SUB : ADD, v(d), ra, rb);
    }
    m.flags |= MF_VOL;
    put(m);
  }

  static Cond cond(::Op op) {
    switch (op) {
    case ::Op::Eq: return C_EQ;
    case ::Op::Ne: return C_NE;
    case ::Op::LtS: return C_LT;
    case ::Op::LeS: return C_LE;
    case ::Op::LtU: return C_LTU;
    case ::Op::LeU: return C_LEU;
    default: fatal("internal: bad compare");
    }
  }
  static u32 fcond(::Op op) {
    return op == ::Op::FEq ? FC_EQ : op == ::Op::FNe ? FC_NE
                                 : op == ::Op::FLt   ? FC_LT
                                                     : FC_LE;
  }

  // 14-bit integer displacements; float displacements are 5 bits on PA 1.1,
  // 14 bits aligned to the access size on PA 2.0
  bool fpMem = false;
  u32 memSize = 4;
  bool dispOk(i64 d) override {
    if (!fpMem)
      return fits14(d);
    return fits5(d) || ((w64 || (ext & EXT_PA20)) && fits14(d) && !(d & (memSize - 1)));
  }
  // indexed loads (ldwx, flddx) unscaled or scaled by the size (,s); float
  // stores only, PA-RISC has no indexed integer stores
  bool intStore = false;
  u32 indexShifts(u32 size) override { return intStore ? 0 : ISel::indexShifts(size); }
  // fold single/pair global accesses outside loops into ldil + memop (1..4 byte int only)
  bool dataFold(Inst*, i64, u32 size) override { return !curInLoop() && size <= 4; }

  void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
    if (r.index) {
      m.r[baseIdx] = reg(r.base);
      u32 x = m.nd + m.nu++;
      m.r[x] = reg(r.index);
      m.base = (u8)baseIdx;
      m.index = (u8)x;
      m.shift = (u8)r.shift;
      return;
    }
    if (r.slot >= 0) {
      m.r[baseIdx] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (!fpMem && r.base->op == ::Op::Global && dataFolded(r.base, r.disp, size)) {
      // a global plus a displacement: ldil (hppa64 mfia, addil) into r1
      // and the access at R'
      m.r[baseIdx] = R0;
      m.flags = MF_DATA;
      m.sym = (u32)r.base->imm;
    } else {
      m.r[baseIdx] = reg(r.base);
    }
    m.imm = r.disp;
  }

  // a post-increment (aux 1) by the step of an update form
  void postForm(MInst& m, const Update& up, bool store) {
    updateRegs(m, up, store);
    m.imm = up.c;
    m.aux = 1;
  }
  static u32 sizeIdx(u32 size) { return size == 1 ? 0 : size == 2 ? 1
                                                    : size == 4   ? 2
                                                                  : 3; }
  void load(Inst* i) {
    bool f = isFloatTy(i->ty);
    u16 op = f ? (u16)(i->size == 4 ? FLDW : FLDD) : (u16)(LDB + sizeIdx(i->size));
    MInst m = mI(op, v(i), 0, 0);
    fpMem = f;
    memSize = i->size;
    Update up = update(i);
    if (up.u)
      postForm(m, up, false);
    else
      addrMode(i->args[0], m, 1, i->size);
    fpMem = false;
    put(m);
    if (!f && i->sign && i->size * 8u < W)
      put(mI(EXTRS, v(i), v(i), (W - 1) | (8 * i->size) << 8));
  }

  void store(Inst* i) {
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 4 ? FSTW : FSTD) : (u16)(STB + sizeIdx(i->size)), 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    intStore = !f;
    fpMem = f;
    memSize = i->size;
    Update up = update(i);
    if (up.u)
      postForm(m, up, true);
    else
      addrMode(i->args[0], m, 0, i->size);
    intStore = false;
    fpMem = false;
    put(m);
  }

  // argument slots 0-3 (hppa64 0-7) in r26 down (then the result address in
  // r28), floats in fr4 up; results r28, r29, then r26 down, fr4 and up
  u32 argReg(const ArgLoc& l) { return l.fp ? FR4 + l.reg : l.reg < (w64 ? NARG64 : NARG) ? 26 - l.reg
                                                                                          : (u32)RET0; }
  static u32 retReg(const ArgLoc& l) { return l.fp ? FR4 + l.reg : retInt[l.reg]; }
  u16 stOp(u8 ty) { return ty == IT_F32 ? FSTW : ty == IT_F64 ? FSTD
                                             : w64            ? STD
                                                              : STW; }
  u16 ldOp(u8 ty) { return ty == IT_F32 ? FLDW : ty == IT_F64 ? FLDD
                                             : w64            ? LDD
                                                              : LDW; }
  u32 mask(u32 r) { return maskBit(w64, r); }

  // 32-bit: stack arguments at their (negative) offsets from the caller's
  // sp. hppa64: the argument block of argStack bytes below the 48-byte
  // frame marker, its slot k at 8k, the argument pointer r29 64 bytes into
  // it (for stack arguments and calls through function values)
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
    i64 block = w64 ? -48 - (i64)g.argStack : 0;
    bool stack = false;
    for (u32 k = 0; k < av.n; k++)
      if (al[k].stack) {
        put(mS(stOp(i->args[k + first]->ty), SP, av[k], block + al[k].off));
        stack = true;
      }
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        put(mov(argReg(al[k]), av[k]));
        c.aux |= mask(argReg(al[k]));
      }
    if (w64 && (stack || first)) {
      put(mI(LDO, RET1, SP, block + 64));
      c.aux |= mask(RET1);
    }
    if (first)
      put(mMV(w64 ? R31 : R22, tgt));
    else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), retReg(g.rets[0])));
  }

  bool tailOk(Inst* i) override {
    return !w64 || !(T.object || T.pic) || !M.funcs[(u32)i->imm]->exported;
  }
  bool tailStack() override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    const Vec<ArgLoc>& al = g.locs;
    bool stack = false;
    for (u32 k = 0; k < av.n; k++)
      if (al[k].stack) {
        if (w64) {
          put(mS(stOp(i->args[k]->ty), ap, av[k], al[k].off - 64));
        } else {
          MInst s = mS(stOp(i->args[k]->ty), SP, av[k], al[k].off);
          s.flags = MF_INARG;
          put(s);
        }
        stack = true;
      }
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        put(mov(argReg(al[k]), av[k]));
        c.aux |= mask(argReg(al[k]));
      }
    if (w64 && stack) {
      put(mMV(RET1, ap));
      c.aux |= mask(RET1);
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  // the other word of the same product later in the block (legalized
  // 64-bit products), which the same xmpyu gives
  Inst* otherWord(Inst* i) {
    ::Op o = i->op == ::Op::Mul ? ::Op::MulHU : ::Op::Mul;
    bool after = false;
    for (Inst* x : i->bb->insts) {
      if (x == i) {
        after = true;
        continue;
      }
      if (!after || x->dead || x->op != o || folded[x->id])
        continue;
      if ((x->args[0] == i->args[0] && x->args[1] == i->args[1]) || (x->args[0] == i->args[1] && x->args[1] == i->args[0]))
        return x;
    }
    return nullptr;
  }
  MInst xmpyu(u32 d, u32 a, u32 b, u32 halves) {
    MInst m = mR(XMPYU, d, a, b);
    m.imm = halves;
    return m;
  }
  // the 64-bit product of two words by xmpyu in the float unit, through
  // memory: the low word (Mul), the high one (MulHU), or both
  void mul(Inst* i) {
    u32 ra = reg(i->args[0]), rb = reg(i->args[1]), t = newV(RC_FP), p = newV(RC_FP);
    Inst* o = otherWord(i);
    put(atSlot(mS(STW, SP, ra, 0), 0));
    put(atSlot(mS(STW, SP, rb, 0), 4));
    put(atSlot(mI(FLDD, t, SP, 0), 0));
    put(xmpyu(p, t, t, 2));
    put(atSlot(mS(FSTD, SP, p, 0), 0));
    put(atSlot(mI(LDW, v(i), SP, 0), i->op == ::Op::MulHU ? 0 : 4));
    if (!o)
      return;
    put(atSlot(mI(LDW, v(o), SP, 0), o->op == ::Op::MulHU ? 0 : 4));
    folded[o->id] = 2;
  }
  // a word known to fit 32 bits
  static bool fits32u(Inst* x) { return isC(x) ? (u64)x->imm >> 32 == 0 : x->zeroAbove && x->zeroAbove <= 32; }
  // hppa64: doubleword products from the 32-bit halves, a = ah:al and
  // b = bh:bl. Low: al*bl + (ah*bl + al*bh) << 32. High (MulHU): ah*bh plus
  // the high words of ah*bl and al*bh plus the carries of the middle sum
  // hi(al*bl) + lo(ah*bl) + lo(al*bh) (Knuth, TAOCP 4.3.1, schoolbook
  // multiplication). Products of words of 32 bits, or whose low 32 bits
  // alone are read, take al*bl only.
  void mul64(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    Inst* o = otherWord(i);
    Inst *lo = i->op == ::Op::Mul ? i : o, *hi = i->op == ::Op::MulHU ? i : o;
    u32 ra = reg(a), rb = reg(b);
    if (!hi && ((i->lowBits && i->lowBits <= 32) || (fits32u(a) && fits32u(b)))) {
      u32 t = newV(RC_FP), p = newV(RC_FP);
      put(atSlot(mS(STW, SP, ra, 0), 0));
      put(atSlot(mS(STW, SP, rb, 0), 4));
      put(atSlot(mI(FLDD, t, SP, 0), 0));
      put(xmpyu(p, t, t, 2));
      put(atSlot(mS(FSTD, SP, p, 0), 0));
      put(atSlot(mI(LDD, v(i), SP, 0), 0));
      return;
    }
    u32 fa = newV(RC_FP), fb = newV(RC_FP);
    put(atSlot(mS(STD, SP, ra, 0), 0));
    put(atSlot(mS(STD, SP, rb, 0), 8));
    put(atSlot(mI(FLDD, fa, SP, 0), 0));
    put(atSlot(mI(FLDD, fb, SP, 0), 8));
    // al*bl, ah*bl, al*bh, ah*bh at 0, 8, 16, 24 of the scratch area
    static const u32 halves[] = {3, 2, 1, 0};
    for (u32 k = 0; k < countof(halves) - !hi; k++) {
      u32 p = newV(RC_FP);
      put(xmpyu(p, fa, fb, halves[k]));
      put(atSlot(mS(FSTD, SP, p, 0), 8 * k));
    }
    u32 s = newV(), t = newV();
    put(atSlot(mI(LDW, s, SP, 0), 12));
    put(atSlot(mI(LDW, t, SP, 0), 20));
    put(mR(ADD, s, s, t));
    if (lo) {
      u32 p0 = newV(), sh = newV();
      put(atSlot(mI(LDD, p0, SP, 0), 0));
      put(mI(SHLI, sh, s, 32));
      put(mR(ADD, v(lo), p0, sh));
    }
    if (hi) {
      u32 m = newV(), x = newV(), y = newV(), z = newV(), h = newV(), c = newV();
      put(atSlot(mI(LDW, m, SP, 0), 0));
      put(mR(ADD, m, m, s));
      put(atSlot(mI(LDD, h, SP, 0), 24));
      put(atSlot(mI(LDW, x, SP, 0), 8));
      put(atSlot(mI(LDW, y, SP, 0), 16));
      put(mR(ADD, z, x, y));
      put(mR(ADD, h, h, z));
      put(mI(SHRLI, c, m, 32));
      put(mR(ADD, v(hi), h, c));
    }
    if (o)
      folded[o->id] = 2;
  }

  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 dbl = a->ty == IT_F64;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {FADD, FSUB, FMPY, FDIV};
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(ops[(int)i->op - (int)::Op::FAdd], v(i), ra, rb);
      m.imm = dbl;
      put(m);
      break;
    }
    // PA 1.1 has no fneg: a product with -1 flips the sign of zeros too
    case ::Op::FNeg: {
      if (ext & EXT_PA20) {
        put(mI(FNEG, v(i), reg(a), dbl));
        break;
      }
      u32 ra = reg(a), m1 = newV(RC_FP);
      fconst(m1, dbl ? 0xbff0000000000000ull : 0xbf800000ull, !dbl);
      MInst m = mR(FMPY, v(i), ra, m1);
      m.imm = dbl;
      put(m);
      break;
    }
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      MInst m = mR(neg ? FMPYNFADD : FMPYFADD, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = rc;
      m.imm = dbl;
      put(m);
      break;
    }
    case ::Op::FAbs: put(mI(FABS, v(i), reg(a), dbl)); break;
    case ::Op::FSqrt: put(mI(FSQRT, v(i), reg(a), dbl)); break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      MInst m = mR(FSET, v(i), reg(a), reg(b));
      m.aux = fcond(i->op);
      m.imm = dbl;
      put(m);
      break;
    }
    // 32-bit: a signed word converts from fr.L, an unsigned one as the
    // doubleword 0:x; hppa64: doublewords, unsigned by PA 2.0's fcnv,udw
    case ::Op::IToF: {
      u32 x = reg(a), t = newV(RC_FP), df = i->ty == IT_F64;
      if (w64) {
        put(atSlot(mS(STD, SP, x, 0), 0));
        put(atSlot(mI(FLDD, t, SP, 0), 0));
        put(mI(FCNV, v(i), t, (i->sign ? 1 : 5) | 1 << 4 | df << 6));
      } else if (i->sign) {
        put(atSlot(mS(STW, SP, x, 0), 0));
        put(atSlot(mI(FLDW, t, SP, 0), 0));
        put(mI(FCNV, v(i), t, 1 | df << 6));
      } else {
        put(atSlot(mS(STW, SP, R0, 0), 0));
        put(atSlot(mS(STW, SP, x, 0), 4));
        put(atSlot(mI(FLDD, t, SP, 0), 0));
        put(mI(FCNV, v(i), t, 1 | 1 << 4 | df << 6));
      }
      break;
    }
    // 32-bit: signed only, unsigned word conversions are runtime helpers;
    // hppa64: to doublewords, truncating, unsigned by fcnv,t,udw
    case ::Op::FToI: {
      u32 t = newV(RC_FP);
      if (w64) {
        put(mI(FCNV, t, reg(a), (i->sign ? 3 : 7) | dbl << 4 | 1 << 6));
        put(atSlot(mS(FSTD, SP, t, 0), 0));
        put(atSlot(mI(LDD, v(i), SP, 0), 0));
        break;
      }
      put(mI(FCNV, t, reg(a), 3 | dbl << 4));
      put(atSlot(mS(FSTW, SP, t, 0), 0));
      put(atSlot(mI(LDW, v(i), SP, 0), 0));
      break;
    }
    case ::Op::FConv: put(mI(FCNV, v(i), reg(a), dbl << 4 | (i->ty == IT_F64) << 6)); break;
    default: fatal("internal: bad float operation");
    }
  }

  // number in r20, arguments in r26..r21, the result in r28
  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mMV(26 - (k - 1), av[k]));
    put(mMV(R20, av[0]));
    MInst c = mP(P_SC);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mMV(v(i), RET0));
  }

  // fmpynfadd: a negated product
  u32 fmaNegs(u8 ty) override { return 1; }
  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }
  // selects nullify by cmpiclr (11-bit immediate) or cmpclr (register-register
  // when at least one arm is a 14-bit immediate or a compare operand)
  bool selDirect(Inst* c, Inst* u) {
    Inst *a = c->args[0], *b = c->args[1];
    if ((isC(b) && fits11(cval(b))) || (isC(a) && fits11(cval(a))))
      return true;
    Inst *x = u->args[1], *y = u->args[2];
    return (isC(x) && fits14(cval(x))) || (isC(y) && fits14(cval(y))) || x == a || x == b || y == a || y == b;
  }
  bool foldsSelect(Inst* c) override {
    if (!isCmp(c->op))
      return false;
    for (Inst* u : c->users)
      if (u->op == ::Op::Select && !selDirect(c, u))
        return false;
    return true;
  }
  void select(Inst* i) {
    Inst *c = i->args[0], *x = i->args[1], *y = i->args[2];
    Inst *a = nullptr, *b = nullptr;
    Cond k = C_NE;
    u32 width = w64 ? C_DW : 0;
    bool rr = false;
    i64 cimm = 0;
    if (folded[c->id]) {
      a = c->args[0];
      b = c->args[1];
      k = cond(c->op);
      width = dw(c);
      if (isC(a) && fits11(cval(a))) {
        std::swap(a, b);
        k = commute(k);
      }
      if (isC(b) && fits11(cval(b)))
        cimm = cval(b);
      else
        rr = true;
    } else {
      a = c;
    }
    MInst m;
    m.op = SEL;
    m.nd = 1;
    m.r[0] = v(i);
    m.r[1] = reg(a);
    u32 next = 2;
    if (rr)
      m.r[next++] = reg(b);
    u32 aux = k | width | (rr ? SEL_RR : 0);
    u64 imm = (u16)cimm;
    auto arm = [&](Inst* v_, u32 shift, u32 immShift) {
      if (isC(v_) && fits14(cval(v_))) {
        aux |= SA_IMM << shift;
        imm |= (u64)(u16)cval(v_) << immShift;
      } else if (v_ == a) {
        aux |= SA_A << shift;
      } else if (rr && v_ == b) {
        aux |= SA_B << shift;
      } else {
        m.r[next++] = reg(v_);
      }
    };
    arm(x, SEL_X_SHIFT, 16);
    arm(y, SEL_Y_SHIFT, 32);
    m.nu = (u8)(next - 1);
    m.aux = aux;
    m.imm = (i64)imm;
    put(m);
  }

  static Cond commute(Cond c) {
    static const Cond t[] = {C_EQ, C_NE, C_GT, C_LE, C_GE, C_LT, C_GTU, C_LEU, C_GEU, C_LTU};
    return t[c];
  }
  // a cond b with a register a: by r0, a 5-bit immediate or a register;
  // the doubleword cmpib has no <<= and >> (of the commuted condition)
  void cmpBranch(Inst* a, Inst* b, Cond c, u32 width, u32 blk) {
    if (isC(a) && !isC(b)) {
      std::swap(a, b);
      c = commute(c);
    }
    u32 ra = reg(a);
    MInst m;
    m.sym = blk;
    m.aux = c | width;
    bool imm = isC(b) && cval(b) && fits5(cval(b)) && !(width && (c == C_LTU || c == C_GEU));
    if (imm) {
      m.op = CMPIB;
      m.nu = 1;
      m.r[0] = ra;
      m.imm = cval(b);
    } else {
      m.op = CMPB;
      m.nu = 2;
      m.r[0] = ra;
      m.r[1] = reg(b);
    }
    put(m);
  }

  void branch(Inst* t) {
    Inst* c = t->args[0];
    u32 tb = t->tgt[0]->id;
    if (folded[c->id] && isFCmp(c->op)) {
      MInst m = mP(FBR);
      m.nu = 2;
      m.r[0] = reg(c->args[0]);
      m.r[1] = reg(c->args[1]);
      m.aux = fcond(c->op);
      m.imm = c->args[0]->ty == IT_F64;
      m.sym = tb;
      put(m);
    } else if (folded[c->id]) {
      cmpBranch(c->args[0], c->args[1], cond(c->op), dw(c), tb);
    } else {
      MInst m;
      m.op = CMPB;
      m.nu = 2;
      m.r[0] = reg(c);
      m.r[1] = R0;
      m.aux = C_NE | (w64 ? C_DW : 0);
      m.sym = tb;
      put(m);
    }
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // the table's address PC-relative, its entries the targets' offsets from
  // it (negative ones sign extended on hppa64)
  void jumpTable(Inst* i) {
    u32 t = newV(), a = newV(), e = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = 1;
    l.r[0] = t;
    l.sym = table(i->bb);
    put(l);
    put(mR(SH2ADD, a, reg(i->args[0]), t));
    put(mI(LDW, e, a, 0));
    if (w64)
      put(mI(EXTRS, e, e, 63 | 32 << 8));
    put(mR(ADD, q, t, e));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }

  // x << 1..3 used only by the sum
  Inst* shAdd(Inst* x, u32& n) {
    if (x->op != ::Op::Shl || !isC(x->args[1]) || x->args[1]->imm < 1 || x->args[1]->imm > 3 || realUsers(x) != 1)
      return nullptr;
    n = (u32)x->args[1]->imm;
    return x->args[0];
  }

  // the field of ones in the word mask m: lsb position and length, false if none
  bool field(u64 m, u32& lsb, u32& len) {
    if (W == 32)
      m &= 0xffffffffull;
    if (!m)
      return false;
    lsb = 0;
    while (!(m >> lsb & 1))
      lsb++;
    u64 f = m >> lsb;
    if (f & (f + 1))
      return false;
    len = 0;
    while (len < 64 && (f >> len & 1))
      len++;
    return true;
  }
  i64 fieldImm(u32 lsb, u32 len) { return (i64)(W - 1 - lsb) | (i64)len << 8; }

  // vectors of halfword lanes: words (hppa64 doublewords) in integer registers
  u8 cls(Inst* i) override { return isFloatTy(i->ty) ? RC_FP : RC_INT; }
  u32 vecZero() override { return R0; }
  void vinst(Inst* i) {
    if (vecForm(i))
      return;
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    u32 bytes = w64 ? 8 : 4;
    switch (i->op) {
    case ::Op::VLoad: {
      MInst m = mI(w64 ? LDD : LDW, v(i), 0, 0);
      addrMode(a, m, 1, bytes);
      put(m);
      break;
    }
    case ::Op::VStore: {
      MInst m = mS(w64 ? STD : STW, 0, reg(i->args[1]), 0);
      intStore = true;
      addrMode(a, m, 0, bytes);
      intStore = false;
      put(m);
      break;
    }
    case ::Op::VSplat:
      if (i->ty == IT_V8) {
        if (isC(a)) {
          li(v(i), (i64)((u64)(u8)a->imm * (w64 ? 0x0101010101010101ull : 0x01010101ull)));
        } else {
          u32 d = v(i), s = reg(a);
          put(mI(EXTRU, d, s, fieldImm(0, 8)));
          put(mR(DEP, d, d, s));
          cb->insts.back().imm = fieldImm(8, 8);
          put(mI(HSPLAT, d, d, 0));
        }
      } else if (isC(a)) {
        li(v(i), (i64)((u64)(u16)a->imm * (w64 ? 0x0001000100010001ull : 0x00010001ull)));
      } else {
        put(mI(HSPLAT, v(i), reg(a), 0));
      }
      break;
    default: fatal("internal: no PA-RISC form of vector '%s'", opName(i->op));
    }
  }

  // dep (depd) of y's low bits, a field of y elsewhere extracted first;
  // depi (depdi) of a constant the sign extended 5-bit immediate gives, else
  // loaded where the or would need it loaded too
  static bool depImm(const Insert& r) { return r.width < 5 || (u64)r.k < 16 || (u64)r.k >= lowOnes(r.width) - 15; }
  bool hasInsert() override { return true; }
  bool insertOk(const Insert& r) override {
    u32 lsb, len;
    return r.bits == W && (r.y || depImm(r) || !field((u64)r.k << r.lsb, lsb, len));
  }
  void insert(Inst* i, const Insert& r) {
    u32 s = r.y ? reg(r.y) : 0;
    if (r.y && r.off) {
      u32 t = newV();
      put(mI(EXTRU, t, s, fieldImm(r.off, r.width)));
      s = t;
    }
    put(mMV(v(i), reg(r.x)));
    if (!r.y && depImm(r)) {
      put(mI(DEPI, v(i), v(i), fieldImm(r.lsb, r.width) | (r.k & 31) << 16));
      return;
    }
    if (!r.y) {
      s = newV();
      li(s, r.k);
    }
    put(mR(DEP, v(i), v(i), s));
    cb->insts.back().imm = fieldImm(r.lsb, r.width);
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VStore) {
      vinst(i);
      return;
    }
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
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
      // split 64-bit parameters: aux 1 is the low, 2 the high word
      const ArgLoc& l = paramLoc(i);
      if (!l.stack) {
        put(mov(v(i), argReg(l)));
        break;
      }
      // hppa64: the slots below the argument pointer, the home area at -64
      if (w64) {
        put(mI(ldOp(i->ty), v(i), ap, l.off - 64));
        break;
      }
      MInst m = mI(ldOp(i->ty), v(i), SP, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: put(mov(v(i), retReg(callSig(i->args[0]).rets[(u32)i->imm]))); break;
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
      if (folded[i->id])
        break;
      fop(i);
      break;
    case ::Op::Add: {
      if (isC(a))
        std::swap(a, b);
      if (carryUser(i)) {
        carry(i, a, b);
        break;
      }
      if (isC(b) && fits14(cval(b))) {
        put(mI(LDO, v(i), reg(a), cval(b)));
        break;
      }
      u32 n = 0;
      if (Inst* x = shAdd(a, n)) {
        u32 rx = reg(x), rb = reg(b);
        put(mR((u16)(SH1ADD + n - 1), v(i), rx, rb));
        break;
      }
      if (Inst* x = shAdd(b, n)) {
        u32 rx = reg(x), ra = reg(a);
        put(mR((u16)(SH1ADD + n - 1), v(i), rx, ra));
        break;
      }
      rr(ADD, i, a, b);
      break;
    }
    case ::Op::Sub:
      if (carryUser(i))
        carry(i, a, b);
      else if (isC(b) && fits14(-cval(b)))
        put(mI(LDO, v(i), reg(a), -cval(b)));
      else if (isC(a) && fits11(cval(a)))
        put(mI(SUBI, v(i), reg(b), cval(a)));
      else
        rr(SUB, i, a, b);
      break;
    case ::Op::AddC: rr(ADDC, i, a, b); break;
    case ::Op::SubC: rr(SUBB, i, a, b); break;
    // only in the 32-bit target's helpers: the divide step sequences on r26, r25
    case ::Op::DivS:
    case ::Op::DivU:
    case ::Op::RemS:
    case ::Op::RemU: {
      if (w64)
        fatal("internal: division on hppa64");
      u32 ra = reg(a), rb = reg(b);
      put(mMV(R26, ra));
      put(mMV(25, rb));
      put(mP((u16)(DIVS + ((int)i->op - (int)::Op::DivS))));
      put(mMV(v(i), RET0));
      break;
    }
    case ::Op::Mul:
    case ::Op::MulHU:
      if (w64)
        mul64(i);
      else
        mul(i);
      break;
    case ::Op::And: {
      if (isC(a))
        std::swap(a, b);
      u32 lsb, len;
      u64 c = isC(b) ? (u64)b->imm : 0;
      u64 clr = ~c & (a->zeroAbove && a->zeroAbove < W ? (1ull << a->zeroAbove) - 1 : ~0ull);
      if (isC(b) && field(c, lsb, len) && !lsb)
        put(mI(EXTRU, v(i), reg(a), fieldImm(0, len)));
      else if (isC(b) && field(clr, lsb, len))
        put(mI(DEPI0, v(i), reg(a), fieldImm(lsb, len)));
      else
        rr(AND, i, a, b);
      break;
    }
    case ::Op::Or: {
      if (isC(a))
        std::swap(a, b);
      u32 lsb, len;
      if (isC(b) && field((u64)b->imm, lsb, len))
        put(mI(DEPI1, v(i), reg(a), fieldImm(lsb, len)));
      else
        rr(OR, i, a, b);
      break;
    }
    case ::Op::Xor: rr(XOR, i, a, b); break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      int k = (int)i->op - (int)::Op::Shl;
      if (isC(b)) {
        u32 s = (u32)b->imm & (W - 1);
        if (!s)
          put(mMV(v(i), reg(a)));
        else
          put(mI((u16)(SHLI + k), v(i), reg(a), s));
      } else {
        u32 ra = reg(a), rb = reg(b);
        MInst m = mR((u16)(SHLV + k), v(i), ra, rb);
        m.aux = w64;
        put(m);
      }
      break;
    }
    case ::Op::RotL:
    case ::Op::RotR: {
      u32 wb = (u32)i->imm;
      if (isC(b)) {
        u32 s = (u32)b->imm & (wb - 1);
        if (i->op == ::Op::RotL)
          s = (wb - s) & (wb - 1);
        if (!s)
          put(w64 && wb == 32 ? mI(EXTRU, v(i), reg(a), 63 | 32 << 8) : mMV(v(i), reg(a)));
        else
          put(mI(ROTRI, v(i), reg(a), s | (wb == 64 ? 64 << 8 : 0)));
      } else {
        u32 ra = reg(a), rb = reg(b);
        MInst m = mR(i->op == ::Op::RotL ? ROTLV : ROTRV, v(i), ra, rb);
        m.aux = wb == 64;
        put(m);
      }
      break;
    }
    case ::Op::Abs: put(mI(ABS, v(i), reg(a), 0)); break;
    case ::Op::Neg: put(mR(SUB, v(i), R0, reg(a))); break;
    case ::Op::Not: put(mI(SUBI, v(i), reg(a), -1)); break;
    case ::Op::Bswap:
      put(mI(i->imm == 16 ? BSWAP16 : i->imm == 32 ? BSWAP32
                                                   : BSWAP64,
             v(i), reg(a), 0));
      break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU: {
      if (folded[i->id])
        break;
      Cond c = cond(i->op);
      if (isC(a) && !isC(b)) {
        std::swap(a, b);
        c = commute(c);
      }
      MInst m;
      if (isC(b) && fits11(cval(b)))
        m = mI(SETCI, v(i), reg(a), cval(b));
      else {
        u32 ra = reg(a), rb = reg(b);
        m = mR(SETC, v(i), ra, rb);
      }
      m.aux = c | dw(i);
      put(m);
      break;
    }
    case ::Op::SExt:
      if (i->imm >= W)
        put(mMV(v(i), reg(a)));
      else
        put(mI(EXTRS, v(i), reg(a), (W - 1) | i->imm << 8));
      break;
    case ::Op::ZExt:
      if (i->imm >= W)
        put(mMV(v(i), reg(a)));
      else
        put(mI(EXTRU, v(i), reg(a), (W - 1) | i->imm << 8));
      break;
    case ::Op::Select: select(i); break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    // indexed forms scaled by the size of ldw or ldd
    case ::Op::Prefetch: {
      MInst m = mS(PREFETCH, 0, 0, 0);
      m.nu = 1;
      m.aux = i->imm != 0;
      addrMode(a, m, 0, m.aux ? 8 : 4);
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
    // counted loops (32-bit): the decrement and its test become addib,uv in the emitter
    case ::Op::CountSet: put(mMV(counter(), reg(a))); break;
    case ::Op::CountBr: {
      put(mI(LDO, counter(), counter(), -1));
      MInst m;
      m.op = CMPIB;
      m.nu = 1;
      m.r[0] = counter();
      m.imm = -1;
      m.aux = C_NE;
      m.sym = i->tgt[0]->id;
      put(m);
      MInst j = mP(P_J);
      j.sym = i->tgt[1]->id;
      put(j);
      break;
    }
    case ::Op::JumpTable: jumpTable(i); break;
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        copyTo(retReg(f.abi.rets[k]), i->args[k]);
        r.aux |= mask(retReg(f.abi.rets[k]));
      }
      put(r);
      break;
    }
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  void entry() override {
    MInst e = mP(P_ENTRY);
    bool stack = false;
    for (ArgLoc& l : f.abi.locs) {
      if (!l.stack)
        e.aux |= mask(argReg(l));
      stack |= l.stack;
    }
    if (w64 && stack)
      e.aux |= mask(RET1);
    put(e);
    if (w64 && stack) {
      ap = newV();
      put(mMV(ap, RET1));
    }
  }
};

}  // namespace

void HPPA::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, *this);
  s.run();
}

}  // namespace hppa
