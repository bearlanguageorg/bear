// rivr - SPARC V8 and V9 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sparc.h"
#include "codegen/isel.h"

namespace sparc {
// the instructions of Sel::li for v
static u32 liCost(i64 v, bool v9) {
  if (fits13(v))
    return 1;
  if (!v9)
    v = (i64)(u32)v;
  if (v >= 0 && v <= 0xffffffffll)
    return 1 + ((v & 0x3ff) != 0);
  if (v >= INT32_MIN && v < 0)
    return 2;
  u32 lo = (u32)v;
  return liCost(v >> 32, v9) + 1 + (!lo ? 0 : lo < 4096 ? 1
                                                        : liCost(lo, v9) + 1);
}
u32 SPARC::constCost(i64 v) const { return liCost(v, v9); }

// VIS lane operations (doubles, d = a op b)
static const VecForm vecForms[] = {
    {::Op::Add, VL_16, VS_BIN, FPADD16},
    {::Op::Add, VL_32, VS_BIN, FPADD32},
    {::Op::Sub, VL_16, VS_BIN, FPSUB16},
    {::Op::Sub, VL_32, VS_BIN, FPSUB32},
    {::Op::Neg, VL_16, VS_NEG, FPSUB16},
    {::Op::Neg, VL_32, VS_NEG, FPSUB32},
    {::Op::And, VL_INT, VS_BIN, FAND},
    {::Op::Or, VL_INT, VS_BIN, FOR},
    {::Op::Xor, VL_INT, VS_BIN, FXOR},
};
// fpcmp opf of 16-bit lanes, those of 32-bit ones 4 above
enum : u32 { PC_LE = 0x020,
             PC_NE = 0x022,
             PC_GT = 0x028,
             PC_EQ = 0x02a };

namespace {

struct Sel : ISel {
  SPARC& T;
  bool v9, isa9;
  i64 bias;
  u32 bmaskVal = 0;
  bool bmaskOk = false;
  void prepare(Block*) override { bmaskOk = false; }
  Sel(IRModule& m, IRFunc& fn, MFunc& out, SPARC& t) : ISel(m, fn, out), T(t), v9(t.v9), isa9(t.isa9()), bias(t.v9 ? BIAS64 : 0) {
    tgt = &t;
    foldsData = !t.pic && t.addrModel() == AM_LOW;
    vec = vecForms;
    nvec = countof(vecForms);
  }
  // vectors in the doubles, VIS realignment controls (addresses) in integer registers
  u8 cls(Inst* i) override {
    if (i->op == ::Op::VAlignCtl)
      return RC_INT;
    return isVecTy(i->ty) || isFloatTy(i->ty) ? RC_FP : RC_INT;
  }

  // V8+ (FT_MULDIV64): legalization's 64-bit helper calls by mulx, udivx,
  // sdivx on doublewords in %g and %o (RegInfo::sub[1]); wideHi: by Call
  // id, the high word of the result for its CallRes
  Vec<u32> wideHi;
  bool wideCall(Inst* i) {
    if (!(M.features & FT_MULDIV64) || i->op != ::Op::Call)
      return false;
    std::string_view n = S(M.funcs[(u32)i->imm]->name);
    bool mul = n == "__muldi3", sg = n == "__divdi3" || n == "__moddi3", rem = n == "__umoddi3" || n == "__moddi3";
    if (!mul && !sg && !rem && n != "__udivdi3")
      return false;
    u32 x = dword(i->args[0], i->args[1]), y = dword(i->args[2], i->args[3]), r = wideV();
    put(mR(mul ? MULX : sg ? SDIVX
                           : UDIVX,
           r, x, y));
    // the remainder x - (x / y) * y
    if (rem) {
      u32 p = wideV(), d = wideV();
      put(mR(MULX, p, r, y));
      put(mR(SUB, d, x, p));
      r = d;
    }
    u32 hi = newV();
    put(mI(P_MV, v(i), r, 0));
    put(mI(SRLX, hi, r, 32));
    while (wideHi.n <= i->id)
      wideHi.push(0u);
    wideHi[i->id] = hi;
    return true;
  }
  u32 wideV() {
    u32 r = newV();
    mf.restrict(r, 1);
    return r;
  }
  // the doubleword hi:lo
  u32 dword(Inst* lo, Inst* hi) {
    u32 l = wideV();
    put(mI(SRL, l, reg(lo), 0));
    if (isC(hi) && !hi->imm)
      return l;
    u32 t = wideV(), d = wideV();
    put(mI(SLLX, t, reg(hi), 32));
    put(mR(OR, d, t, l));
    return d;
  }

  // moves between the register files go through memory
  i32 cvtSlot = -1;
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
  void toSlot(u16 op, u32 r, i64 off = 0) { put(atSlot(mS(op, SP, r, 0), off)); }
  void fromSlot(u16 op, u32 d, i64 off = 0) { put(atSlot(mI(op, d, SP, 0), off)); }

  void sethi(u32 d, u64 v) {
    MInst m = mP(SETHI);
    m.nd = 1;
    m.r[0] = d;
    m.imm = (i64)((v >> 10) & 0x3fffff);
    put(m);
  }
  // V8 words as their 32 bits; V9 sethi zero extends, xor with a negative
  // simm13 sets the upper half for negative words; others from the halves
  void li(u32 d, i64 v) {
    if (fits13(v)) {
      MInst m = mP(MOVI);
      m.nd = 1;
      m.r[0] = d;
      m.imm = v;
      put(m);
      return;
    }
    if (!v9)
      v = (i64)(u32)v;
    if (v >= 0 && v <= 0xffffffffll) {
      sethi(d, (u64)v);
      if (v & 0x3ff)
        put(mI(OR, d, d, v & 0x3ff));
      return;
    }
    if (v >= INT32_MIN && v < 0) {
      sethi(d, ~(u64)v);
      put(mI(XOR, d, d, (v & 0x3ff) - 1024));
      return;
    }
    li(d, v >> 32);
    put(mI(SLLX, d, d, 32));
    u32 lo = (u32)v;
    if (!lo)
      return;
    if (lo < 4096) {
      put(mI(OR, d, d, lo));
      return;
    }
    u32 t = newV();
    li(t, lo);
    put(mR(OR, d, d, t));
  }

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0; }
  MInst mov(u32 d, u32 s, u8 ty) {
    if (!fp(d)) {
      MInst m = mI(P_MV, d, s, 0);
      return m;
    }
    MInst m = mI(P_FMV, d, s, ty == IT_F32 ? FMV_SINGLE : 0);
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
  // address of data or a function, some forms with a temporary
  void la(u32 d, u32 sym, bool func = false) {
    MInst m = mP(func ? P_LAF : P_LA);
    m.nd = T.laTemp() ? 2 : 1;
    m.r[0] = d;
    if (T.laTemp())
      m.r[1] = newV();
    m.sym = sym;
    put(m);
  }
  void poolLoad(u32 d, u64 bits, bool single) {
    u32 sym = poolEntry(bits, single ? 4 : 8);
    if (foldsData) {
      MInst m = mI(single ? LDF : LDDF, d, G0, 0);
      m.flags = MF_DATA;
      m.sym = sym;
      m.aux = 1;
      put(m);
      return;
    }
    u32 t = newV();
    la(t, sym);
    MInst m = mI(single ? LDF : LDDF, d, t, 0);
    m.aux = 1;
    put(m);
  }
  void fconst(u32 d, Inst* c) {
    if (!c->imm && (M.features & FT_VEC)) {
      MInst m = mP(FZERO);
      m.nd = 1;
      m.r[0] = d;
      m.imm = c->ty == IT_F32;
      put(m);
      return;
    }
    poolLoad(d, (u64)c->imm, c->ty == IT_F32);
  }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      if (!i->imm)
        return G0;
      u32 t = newV();
      li(t, i->imm);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst m = mI(ADD, t, SP, 0);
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
      fconst(dst, a);
    else if (isC(a))
      li(dst, a->imm);
    else
      put(mov(dst, reg(a), a->ty));
  }

  // d = a op b, a constant b as simm13; vol keeps an addcc or subcc whose
  // carry only the addx or subx after it reads
  void alu(u16 op, u32 d, Inst* a, Inst* b, bool commutes, bool vol = false) {
    if (commutes && isC(a) && !isC(b))
      std::swap(a, b);
    u32 ra = reg(a);
    MInst m = isC(b) && fits13(b->imm) ? mI(op, d, ra, b->imm) : mR(op, d, ra, reg(b));
    if (vol)
      m.flags |= MF_VOL;
    put(m);
  }

  // the condition of a compare after its CMP or FCMP: Bicc/FBfcc code,
  // CC_X for whole V9 words (xcc), CC_F for floats
  static u32 swapped(u32 c) {
    switch (c) {
    case C_L: return C_G;
    case C_LE: return C_GE;
    case C_CS: return C_GU;
    case C_LEU: return C_CC;
    default: return c;
    }
  }
  void cmpOp(u32 a, Inst* b) {
    MInst m = mP(CMP);
    m.r[0] = a;
    if (isC(b) && fits13(b->imm)) {
      m.nu = 1;
      m.imm = b->imm;
    } else {
      m.nu = 2;
      m.r[1] = reg(b);
    }
    put(m);
  }
  u32 compare(Inst* c) {
    u8 cc;
    if (flagsHold(c, cc))
      return cc;
    Inst *a = c->args[0], *b = c->args[1];
    if (isFCmp(c->op)) {
      u32 ra = reg(a), rb = reg(b);
      MInst m = mP(FCMP);
      m.nu = 2;
      m.r[0] = ra;
      m.r[1] = rb;
      m.imm = a->ty == IT_F32;
      put(m);
      u32 fc = c->op == ::Op::FEq ? FC_E : c->op == ::Op::FNe ? FC_NE
                                       : c->op == ::Op::FLt   ? FC_L
                                                              : FC_LE;
      u32 res = fc | CC_F;
      flagsSet(c, (u8)res);
      return res;
    }
    u32 cond;
    switch (c->op) {
    case ::Op::Eq: cond = C_E; break;
    case ::Op::Ne: cond = C_NE; break;
    case ::Op::LtS: cond = C_L; break;
    case ::Op::LeS: cond = C_LE; break;
    case ::Op::LtU: cond = C_CS; break;
    case ::Op::LeU: cond = C_LEU; break;
    default: fatal("internal: bad compare");
    }
    if (isC(a) && !isC(b)) {
      std::swap(a, b);
      cond = swapped(cond);
    }
    cmpOp(reg(a), b);
    u32 res = cond | (v9 && c->imm != 32 ? CC_X : 0);
    flagsSet(c, (u8)res);
    return res;
  }
  static u32 rcondOf(u32 c) {
    switch (c) {
    case C_E: return RC_Z;
    case C_NE: return RC_NZ;
    case C_L: return RC_LZ;
    case C_LE: return RC_LEZ;
    case C_G: return RC_GZ;
    case C_GE: return RC_GEZ;
    default: return 0;
    }
  }
  // V9 64-bit register comparison against zero (for BPr and MOVR)
  Inst* zeroCmp(Inst* c, u32& rc) {
    if (!v9)
      return nullptr;
    if (!folded[c->id]) {
      rc = RC_NZ;
      return c;
    }
    if (!isCmp(c->op) || c->imm == 32)
      return nullptr;
    u32 cond;
    switch (c->op) {
    case ::Op::Eq: cond = C_E; break;
    case ::Op::Ne: cond = C_NE; break;
    case ::Op::LtS: cond = C_L; break;
    case ::Op::LeS: cond = C_LE; break;
    default: return nullptr;
    }
    Inst *a = c->args[0], *b = c->args[1];
    if (isK0(b)) {
      rc = rcondOf(cond);
      return a;
    }
    if (isK0(a)) {
      rc = rcondOf(swapped(cond));
      return b;
    }
    return nullptr;
  }
  // a value tested against zero
  u32 testZero(Inst* a) {
    MInst m = mP(CMP);
    m.nu = 1;
    m.r[0] = reg(a);
    put(m);
    return C_NE | (v9 ? CC_X : 0);
  }

  // 32-bit: equality and unsigned order from the carry (Hacker's Delight
  // 2-12, also V8+); V8 has no conditional moves, signed order flips the sign bits
  void setcc(Inst* i) {
    u32 cond;
    if (!v9 && (i->op == ::Op::Eq || i->op == ::Op::Ne)) {
      Inst *a = i->args[0], *b = i->args[1];
      u32 x;
      if (isC(b) && !b->imm)
        x = reg(a);
      else if (isC(a) && !a->imm)
        x = reg(b);
      else {
        x = newV();
        alu(XOR, x, a, b, true);
      }
      MInst m = mP(CMP);
      m.nu = 2;
      m.r[0] = G0;
      m.r[1] = x;
      put(m);
      cond = i->op == ::Op::Ne ? C_CS : C_CC;
    } else if (!v9 && i->op == ::Op::LeU) {
      cmpOp(reg(i->args[1]), i->args[0]);
      cond = C_CC;
    } else if (!v9 && (i->op == ::Op::LtU || (!isa9 && (i->op == ::Op::LtS || i->op == ::Op::LeS)))) {
      // the carry of a - b (b - a for <=); signed as unsigned with the sign
      // bits flipped (Hacker's Delight 2-12), a sign test of 0 its sign bit
      Inst *a = i->args[0], *b = i->args[1];
      bool sgn = i->op != ::Op::LtU, le = i->op == ::Op::LeS;
      if (sgn && !le && isK0(b)) {
        put(mI(SRL, v(i), reg(a), 31));
        return;
      }
      if (le && isK0(a)) {
        u32 n = newV();
        put(mR(XNOR, n, reg(b), G0));
        put(mI(SRL, v(i), n, 31));
        return;
      }
      u32 x = reg(le ? b : a), y = reg(le ? a : b);
      if (sgn) {
        u32 m = newV(), fx = newV(), fy = newV();
        li(m, (i64)0x80000000);
        put(mR(XOR, fx, x, m));
        put(mR(XOR, fy, y, m));
        x = fx;
        y = fy;
      }
      MInst m = mP(CMP);
      m.nu = 2;
      m.r[0] = x;
      m.r[1] = y;
      put(m);
      cond = le ? C_CC : C_CS;
    } else {
      cond = compare(i);
    }
    MInst s = mP(SETCC);
    s.nd = 1;
    s.r[0] = v(i);
    s.imm = cond;
    put(s);
  }

  // X-form: base + index, without shift or displacement
  u32 fmaNegs(u8) override { return 3; }
  bool dataFold(Inst*, i64, u32) override { return foldsData; }
  bool dispOk(i64 d) override { return fits13(d); }
  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }
  bool foldsSelect(Inst* c) override { return isa9 && (isCmp(c->op) || isFCmp(c->op)); }

  void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
    if (r.slot >= 0) {
      m.r[baseIdx] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (!r.index && r.base->op == ::Op::Global && dataFolded(r.base, r.disp, size)) {
      m.r[baseIdx] = G0;
      m.flags = MF_DATA;
      m.sym = (u32)r.base->imm;
    } else {
      m.r[baseIdx] = reg(r.base);
    }
    m.imm = r.disp;
    if (!r.index)
      return;
    u32 x = m.nd + m.nu++;
    m.r[x] = reg(r.index);
    m.base = (u8)baseIdx;
    m.index = (u8)x;
  }

  void asiAddr(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
    if (r.slot < 0 && !r.disp && r.index) {
      m.r[baseIdx] = reg(r.base);
      u32 x = m.nd + m.nu++;
      m.r[x] = reg(r.index);
      m.base = (u8)baseIdx;
      m.index = (u8)x;
      return;
    }
    m.r[baseIdx] = reg(a);
  }

  void load(Inst* i, u32 dst = 0, bool rev = false) {
    u16 op;
    if (isFloatTy(i->ty))
      op = i->size == 4 ? LDF : LDDF;
    else if (i->size == 1)
      op = i->sign ? LDSB : LDUB;
    else if (i->size == 2)
      op = !rev && i->sign ? LDSH : LDUH;
    else if (i->size == 4)
      op = v9 && !rev && i->sign ? LDSW : LDUW;
    else
      op = LDX;
    MInst m = mI(op, dst ? dst : v(i), 0, 0);
    if (rev) {
      m.aux = 0x88;
      asiAddr(i->args[0], m, 1, i->size);
    } else
      addrMode(i->args[0], m, 1, i->size);
    put(m);
  }

  void store(Inst* i, bool rev = false) {
    Inst* val = rev ? i->args[1]->args[0] : i->args[1];
    bool f = !rev && isFloatTy(val->ty);
    u16 op = f ? (i->size == 4 ? STF : STDF) : i->size == 1 ? STB
                                           : i->size == 2   ? STH
                                           : i->size == 4   ? STW
                                                            : STX;
    MInst m = mS(op, 0, 0, 0);
    m.r[1] = reg(val);
    if (rev) {
      m.aux = 0x88;
      asiAddr(i->args[0], m, 0, i->size);
    } else
      addrMode(i->args[0], m, 0, i->size);
    put(m);
  }

  // the registers of argument and result locations: integers in the outs
  // (the callee's ins after its save), floats by single register number
  static u32 fpReg(const ArgLoc& l) { return F0 + l.reg / 2; }
  // aux bits 0-5 %o0-%o5 (%i0-%i5), 6-21 the doubles %d0-%d30
  static u32 locBit(const ArgLoc& l) { return l.fp ? 1u << (ARG_GPRS + l.reg / 2) : 1u << l.reg; }
  // a stack argument word: V8 words; V9 doublewords, singles and doubles
  u16 stackOp(const ArgLoc& l, u8 ty, bool load) {
    if (isFloatTy(ty))
      return ty == IT_F32 ? (load ? LDF : STF) : (load ? LDDF : STDF);
    return v9 ? (load ? LDX : STX) : (load ? LDUW : STW);
  }
  // a value into a float location, halves of one double merge (the
  // second one written keeps the first); written: the doubles so far
  void toFp(const ArgLoc& l, u32 r, u8 ty, u32& written) {
    u32 d = fpReg(l), bit = 1u << (l.reg / 2);
    u32 fl = ty == IT_F32 ? FMV_SINGLE : 0;
    if (l.reg & 1)
      fl |= FMV_ODDDST;
    if (fl & FMV_SINGLE && written & bit)
      fl |= FMV_MERGE;
    written |= bit;
    put(mI(P_FMV, d, r, fl));
  }
  MInst fromFp(u32 d, const ArgLoc& l, u8 ty) {
    return mI(P_FMV, d, fpReg(l), (ty == IT_F32 ? FMV_SINGLE : 0) | (l.reg & 1 ? FMV_ODDSRC : 0));
  }

  void packArgs(Inst* i, u32 first, Vec<u32>& av, Vec<u8>& aty) {
    // a value per location: V8 helper calls after the lowering pass floats
    // as their words (a double's low word location first)
    for (u32 k = first; k < i->args.n; k++) {
      Inst* x = i->args[k];
      u32 r = reg(x);
      if (v9 || !isFloatTy(x->ty)) {
        av.push(r);
        aty.push(x->ty);
        continue;
      }
      u32 hi = newV();
      toSlot(x->ty == IT_F32 ? STF : STDF, r);
      fromSlot(LDUW, hi);
      if (x->ty == IT_F64) {
        u32 lo = newV();
        fromSlot(LDUW, lo, 4);
        av.push(lo);
        aty.push(IT_W);
      }
      av.push(hi);
      aty.push(IT_W);
    }
  }
  bool tailOk(Inst* i) override {
    if (!v9 && f.sret)
      return false;
    if (M.features & FT_MULDIV64) {
      std::string_view n = S(M.funcs[(u32)i->imm]->name);
      if (n == "__muldi3" || n == "__divdi3" || n == "__moddi3" || n == "__udivdi3" || n == "__umoddi3")
        return false;
    }
    return true;
  }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    Vec<u8> aty;
    packArgs(i, 0, av, aty);
    MInst c = mP(P_TAIL);
    c.sym = (u32)i->imm;
    u32 written = 0;
    for (u32 k = 0; k < av.n; k++) {
      const ArgLoc& l = g.locs[k];
      if (l.fp)
        toFp(l, av[k], aty[k], written);
      else
        put(mI(P_MV, I0 + l.reg, av[k], 0));
      c.aux |= locBit(l);
    }
    put(c);
  }

  void call(Inst* i) {
    if (wideCall(i))
      return;
    const CallSig& g = callSig(i);
    u32 first = i->op == ::Op::CallInd ? 1 : 0, tgt = first ? reg(i->args[0]) : 0;
    Vec<u32> av;
    Vec<u8> aty;
    packArgs(i, first, av, aty);
    const Vec<ArgLoc>& al = g.locs;
    if (g.argStack > mf.outArgs)
      mf.outArgs = g.argStack;
    MInst c = mP(first ? P_CALLR : P_CALL);
    for (u32 k = 0; k < av.n; k++)
      if (al[k].stack) {
        // V8: the hidden result address word, unimp takes the result size
        if (!v9 && al[k].off == 64)
          c.imm = 0x1000 | (al[k].reg & 0xfff);
        put(mS(stackOp(al[k], aty[k], false), SP, av[k], bias + al[k].off));
      }
    u32 written = 0;
    for (u32 k = 0; k < av.n; k++) {
      if (al[k].stack)
        continue;
      if (al[k].fp)
        toFp(al[k], av[k], aty[k], written);
      else
        put(mI(P_MV, O0 + al[k].reg, av[k], 0));
      c.aux |= locBit(al[k]);
    }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    bmaskOk = false;
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i)) {
      const ArgLoc& r = g.rets[0];
      put(r.fp ? fromFp(v(i), r, i->ty) : mI(P_MV, v(i), O0 + r.reg, 0));
    }
  }

  // 2^52 + x as a double from its two words, minus 2^52: x exactly
  void u32ToF(Inst* i, u32 x) {
    u32 hi = newV();
    li(hi, 0x43300000);
    toSlot(STW, hi, 0);
    toSlot(STW, x, 4);
    u32 d = newV(RC_FP), c = newV(RC_FP), r = i->ty == IT_F32 ? newV(RC_FP) : v(i);
    fromSlot(LDDF, d);
    poolLoad(c, 0x4330000000000000ull, false);
    MInst s = mR(FSUB, r, d, c);
    put(s);
    if (i->ty == IT_F32)
      put(mI(FDTOS, v(i), r, 0));
  }
  // the 64-bit integer x as a float in a new FPR
  u32 xToF(u32 x, bool single) {
    u32 t = newV(RC_FP), d = newV(RC_FP);
    toFpr(t, x);
    put(mI(FXTO, d, t, single));
    return d;
  }
  // the truncated integer of float a through memory
  u32 fToX(u32 a, bool single) {
    u32 t = newV(RC_FP), d = newV();
    put(mI(FTOX, t, a, single));
    if (T.vis3)
      put(mI(MOVDTOX, d, t, 0));
    else {
      toSlot(STDF, t);
      fromSlot(LDX, d);
    }
    return d;
  }
  // the doubleword x into the double t (VIS 3 movxtod, else through memory)
  void toFpr(u32 t, u32 x) {
    if (T.vis3) {
      put(mI(MOVXTOD, t, x, 0));
      return;
    }
    toSlot(STX, x);
    fromSlot(LDDF, t);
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
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      MInst m = mR(FMADD, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = rc;
      m.imm = single | neg << 1;
      put(m);
      break;
    }
    case ::Op::FNeg: put(mI(FNEG, v(i), reg(a), single)); break;
    case ::Op::FAbs: put(mI(FABS, v(i), reg(a), single)); break;
    case ::Op::FSqrt: put(mI(FSQRT, v(i), reg(a), single)); break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
      if (!folded[i->id])
        setcc(i);
      break;
    case ::Op::IToF: {
      bool sg = i->ty == IT_F32;
      u32 x = reg(a);
      if (!v9) {
        if (!i->sign) {
          u32ToF(i, x);
          break;
        }
        u32 t = newV(RC_FP);
        toSlot(STW, x);
        fromSlot(LDF, t);
        put(mI(FITO, v(i), t, sg));
        break;
      }
      u32 s = xToF(x, sg);
      if (i->sign) {
        put(mov(v(i), s, i->ty));
        break;
      }
      // u64 from 2^63: halved with the low bit kept for rounding, doubled
      u32 h = newV(), l = newV(), o = newV(), b2 = newV(RC_FP);
      put(mI(SRLX, h, x, 1));
      put(mI(AND, l, x, 1));
      put(mR(OR, o, h, l));
      u32 bg = xToF(o, sg);
      MInst ad = mR(FADD, b2, bg, bg);
      ad.imm = sg;
      put(ad);
      MInst c = mP(CMP);
      c.nu = 1;
      c.r[0] = x;
      put(c);
      MInst m = mR(FMOVCC, v(i), b2, s);
      m.imm = (C_L | CC_X) | (sg ? 0x100 : 0);
      put(m);
      break;
    }
    case ::Op::FToI: {
      u32 x = reg(a);
      if (!v9) {
        u32 t = newV(RC_FP);
        put(mI(FTOI, t, x, single));
        toSlot(STF, t);
        fromSlot(LDUW, v(i));
        break;
      }
      u32 r0 = fToX(x, single);
      if (i->sign) {
        put(mI(P_MV, v(i), r0, 0));
        break;
      }
      // u64 from 2^63 on: x - 2^63 converted, the top bit set again
      u32 c = newV(RC_FP), u = newV(RC_FP), k = newV(), r2 = newV();
      poolLoad(c, single ? 0x5f000000ull : 0x43e0000000000000ull, single);
      MInst sb = mR(FSUB, u, x, c);
      sb.imm = single;
      put(sb);
      u32 r1 = fToX(u, single);
      li(k, INT64_MIN);
      put(mR(XOR, r2, r1, k));
      MInst fc = mP(FCMP);
      fc.nu = 2;
      fc.r[0] = x;
      fc.r[1] = c;
      fc.imm = single;
      put(fc);
      MInst m = mR(MOVCC, v(i), r2, r0);
      m.imm = FC_GE | CC_F;
      put(m);
      break;
    }
    case ::Op::FConv:
      if (i->ty == IT_F32)
        put(mI(FDTOS, v(i), reg(a), 0));
      else
        put(mI(FSTOD, v(i), reg(a), 0));
      break;
    default: fatal("internal: bad float operation");
    }
  }

  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mI(P_MV, O0 + k - 1, av[k], 0));
    put(mI(P_MV, G1, av[0], 0));
    MInst c = mP(TA);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mI(P_MV, v(i), O0, 0));
  }

  void branch(Inst* t) {
    Inst* c = t->args[0];
    u32 rc = 0;
    if (!T.cbcond)
      if (Inst* z = zeroCmp(c, rc)) {
        MInst b = mP(BPR);
        b.nu = 1;
        b.r[0] = reg(z);
        b.imm = rc;
        b.sym = t->tgt[0]->id;
        put(b);
        MInst j = mP(P_J);
        j.sym = t->tgt[1]->id;
        put(j);
        return;
      }
    MInst b = mP(BICC);
    b.sym = t->tgt[0]->id;
    u8 cc;
    bool held = flagsHold(c, cc);
    b.imm = held ? cc : folded[c->id] ? compare(c)
                                      : testZero(c);
    // CBcond: the compare (registers or a simm5) branches itself
    MInst& k = cb->insts.back();
    if (!held && T.cbcond && k.op == CMP && (k.nu == 2 || (k.imm >= -16 && k.imm < 16))) {
      k.op = CBCOND;
      k.aux = k.nu == 1 ? (u32)k.imm : 0;
      k.imm = b.imm;
      k.sym = b.sym;
    } else {
      put(b);
    }
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // the table holds the targets' offsets from its start
  void jumpTable(Inst* i) {
    u32 t = newV(), s = newV(), e = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = T.laTemp() ? 2 : 1;
    l.r[0] = t;
    if (T.laTemp())
      l.r[1] = newV();
    l.sym = table(i->bb);
    put(l);
    put(mI(v9 ? SLLX : SLL, s, reg(i->args[0]), 2));
    MInst ld = mI(v9 ? LDSW : LDUW, e, t, 0);
    ld.nu = 2;
    ld.r[2] = s;
    ld.base = 1;
    ld.index = 2;
    put(ld);
    put(mR(ADD, q, t, e));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }

  // n for a constant of n low ones (2^n - 1), else 0
  static u32 lowOnes(Inst* c) {
    if (!isC(c) || c->ty != IT_W || !c->imm)
      return 0;
    u64 v = (u64)c->imm;
    return v & (v + 1) ? 0 : 64 - (u32)__builtin_clzll(v);
  }
  // V9: the low word of x zero extended (ZExt 32 or a mask), else null
  Inst* low32(Inst* x) {
    if (!v9)
      return nullptr;
    if (x->op == ::Op::ZExt && x->imm == 32)
      return x->args[0];
    if (x->op == ::Op::And)
      for (u32 j = 0; j < 2; j++)
        if (lowOnes(x->args[1 - j]) == 32)
          return x->args[j];
    return nullptr;
  }
  // and-not, or-not, xor-not (andn, orn, xnor): the operand under a Not
  bool logicNot(u16 op, Inst* d, Inst* a, Inst* b) {
    Inst* y = b->op == ::Op::Not ? b->args[0] : nullptr;
    if (!y && a->op == ::Op::Not) {
      y = a->args[0];
      std::swap(a, b);
    }
    if (!y)
      return false;
    u32 ra = reg(a), ry = reg(y);
    put(mR(op, v(d), ra, ry));
    return true;
  }

  void shift(Inst* i, Inst* a, Inst* b) {
    int k = (int)i->op - (int)::Op::Shl;
    u32 bits = v9 ? 64 : 32;
    u16 op = (u16)((v9 ? SLLX : SLL) + k);
    // V9 srl shifts the low word, zero extended: of x's low word itself
    Inst* x = i->op == ::Op::ShrL && isC(b) && b->imm >= 1 && b->imm <= 31 ? low32(a) : nullptr;
    if (x) {
      put(mI(SRL, v(i), reg(x), b->imm));
      return;
    }
    if (isC(b)) {
      u32 s = (u32)(b->imm & (bits - 1));
      if (!s)
        put(mI(P_MV, v(i), reg(a), 0));
      else
        put(mI(op, v(i), reg(a), s));
      return;
    }
    // the hardware takes counts modulo the word size
    u32 ra = reg(a), rb = reg(b);
    put(mR(op, v(i), ra, rb));
  }

  // V9 high doubleword of the unsigned product from the four 32-bit products
  void mulhu64(u32 d, u32 a, u32 b) {
    u32 al = newV(), ah = newV(), bl = newV(), bh = newV();
    put(mI(SRL, al, a, 0));
    put(mI(SRLX, ah, a, 32));
    put(mI(SRL, bl, b, 0));
    put(mI(SRLX, bh, b, 32));
    u32 ll = newV(), lh = newV(), hl = newV(), hh = newV();
    put(mR(MULX, ll, al, bl));
    put(mR(MULX, lh, al, bh));
    put(mR(MULX, hl, ah, bl));
    put(mR(MULX, hh, ah, bh));
    u32 t = newV(), t2 = newV(), u = newV(), u2 = newV(), h1 = newV(), h2 = newV(), w = newV();
    put(mI(SRLX, t, ll, 32));
    put(mR(ADD, t2, t, lh));
    put(mI(SRL, u, t2, 0));
    put(mR(ADD, u2, u, hl));
    put(mI(SRLX, h1, t2, 32));
    put(mR(ADD, h2, hh, h1));
    put(mI(SRLX, w, u2, 32));
    put(mR(ADD, d, h2, w));
  }

  // the bits of x that may be set
  static u32 valueBits(Inst* x) {
    if (isC(x))
      return 64 - (u32)__builtin_clzll((u64)(u32)x->imm | 1);
    u32 n = x->zeroAbove ? x->zeroAbove : 32;
    if (x->op == ::Op::And)
      for (Inst* k : x->args)
        if (isC(k) && valueBits(k) < n)
          n = valueBits(k);
    if (x->op == ::Op::ZExt && x->imm < n)
      n = (u32)x->imm;
    if (x->op == ::Op::Load && !x->sign && x->size * 8u < n)
      n = x->size * 8u;
    return n;
  }
  // V7 (FT_MULSTEP): the product by multiply steps over the n bits of the
  // multiplier in %y: the word (p << n) | (%y >> (32 - n)) (the V8 manual's
  // Appendix E .umul), the high word p >> (32 - n); the multiplicand adds
  // as signed, its sign adds the multiplier to the high word. The word and
  // high products of the same operands share the steps.
  Vec<u8> stepped;
  void mulSteps(Inst* i, Inst* a, Inst* b) {
    stepped.resize(f.nextId);
    if (stepped[i->id])
      return;
    Inst *lo = i->op == ::Op::Mul ? i : nullptr, *hi = lo ? nullptr : i;
    for (Inst* u : a->users)
      if (u != i && !u->dead && u->bb == i->bb && (u->op == ::Op::Mul || u->op == ::Op::MulHU) && u->op != i->op &&
          ((u->args[0] == a && u->args[1] == b) || (u->args[0] == b && u->args[1] == a))) {
        (lo ? hi : lo) = u;
        stepped[u->id] = 1;
        break;
      }
    u32 na = valueBits(a), nb = valueBits(b);
    if (nb < na) {
      std::swap(a, b);
      std::swap(na, nb);
    }
    u32 ra = reg(a), rb = reg(b), p = G0;
    MInst w = mP(WRY);
    w.nu = 1;
    w.r[0] = ra;
    put(w);
    MInst c = mP(CMP);
    c.nu = 2;
    c.r[0] = c.r[1] = G0;
    put(c);
    for (u32 k = 0; k <= na; k++) {
      // kept for %y where the partial products go unused
      u32 q = newV();
      MInst m = mR(MULSCC, q, p, k < na ? rb : G0);
      m.flags |= MF_VOL;
      put(m);
      p = q;
    }
    if (lo && na == 32) {
      MInst r = mP(RDY);
      r.nd = 1;
      r.r[0] = v(lo);
      put(r);
    } else if (lo) {
      u32 y = newV(), s = newV(), t = newV();
      MInst r = mP(RDY);
      r.nd = 1;
      r.r[0] = y;
      put(r);
      put(mI(SLL, s, p, na));
      put(mI(SRL, t, y, 32 - na));
      put(mR(OR, v(lo), s, t));
    }
    // the high word p >> (32 - n), a nonnegative multiplicand's uncorrected
    if (hi) {
      u32 h = nb < 32 ? v(hi) : newV();
      if (na < 32)
        put(mI(SRA, h, p, 32 - na));
      else
        put(mI(P_MV, h, p, 0));
      if (nb == 32) {
        u32 s = newV(), t = newV();
        put(mI(SRA, s, rb, 31));
        put(mR(AND, t, s, ra));
        put(mR(ADD, v(hi), h, t));
      }
    }
  }

  void divide(Inst* i, Inst* a, Inst* b, u32 d) {
    bool s = i->op == ::Op::DivS || i->op == ::Op::RemS;
    if (v9) {
      alu(s ? SDIVX : UDIVX, d, a, b, false);
      return;
    }
    u32 ra = reg(a), rb = reg(b);
    if (!s) {
      put(mR(UDIV, d, ra, rb));
      return;
    }
    u32 sg = newV();
    put(mI(SRA, sg, ra, 31));
    MInst m = mR(SDIV, d, ra, rb);
    m.nu = 3;
    m.r[3] = sg;
    put(m);
  }

  // --- VIS vectors: lanes in the doubles (big endian, lane 0 the most
  // significant); compares give integer bits (bit L - 1 lane 0), their
  // lane masks come from a table (search loops need no VAll: ldd aligns) ---
  u32 vecZero() override {
    MInst m = mP(FZERO);
    m.nd = 1;
    m.r[0] = newV(RC_FP);
    put(m);
    return m.r[0];
  }
  static bool vcmp(Inst* x) { return (x->op == ::Op::Eq || x->op == ::Op::LtS) && isVecTy(x->ty); }
  // a compare whose users are all nots (each computes the inverse itself)
  static bool notsOnly(Inst* x) {
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::Not)
        return false;
    return true;
  }
  // a not that each of its users (vector ands) takes as fandnot2
  static bool andNot(Inst* x) {
    if (x->op != ::Op::Not || !isVecTy(x->ty) || vcmp(x->args[0]) || !realUsers(x))
      return false;
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && (u->op != ::Op::And || u->args[0] == u->args[1]))
        return false;
    return true;
  }
  // the lane mask of compare m (Eq, LtS as b > a, or a not of one): its
  // fpcmp bits, the mask from the module's table of 16 (or 4) doubles
  void mask(Inst* m) {
    bool inv = m->op == ::Op::Not;
    Inst* c = inv ? m->args[0] : m;
    bool eq = c->op == ::Op::Eq, w32 = laneBytes(c->ty) == 4;
    u32 ra = reg(c->args[eq ? 0 : 1]), rb = reg(c->args[eq ? 1 : 0]), g = newV(), x = newV(), t = newV();
    MInst f = mR(FPCMP, g, ra, rb);
    f.imm = (eq ? (inv ? PC_NE : PC_EQ) : (inv ? PC_LE : PC_GT)) + (w32 ? 4 : 0);
    put(f);
    la(t, maskTable(w32));
    put(mI(SLLX, x, g, 3));
    MInst l = mI(LDDF, v(m), t, 0);
    l.nu = 2;
    l.r[2] = x;
    l.base = 1;
    l.index = 2;
    put(l);
  }
  // the lane masks of the fpcmp bits b of 16-bit (or 32-bit) lanes, once per module
  u32 maskTable(bool w32) {
    Sym name = strtab.intern(w32 ? ".Lvismask32" : ".Lvismask16");
    if (T.tabMod != &M) {
      T.tabMod = &M;
      T.tabGlobal[0] = T.tabGlobal[1] = ~0u;
    }
    u32& g = T.tabGlobal[w32];
    if (g < M.globals.n && M.globals[g].name == name)
      return g;
    u32 L = w32 ? 2 : 4;
    Global& gl = M.globals.add();
    gl.name = name;
    gl.align = 8;
    for (u32 b = 0; b < (1u << L); b++)
      for (u32 k = 0; k < 8; k++)
        gl.data.push((u8)(b >> (L - 1 - k * L / 8) & 1 ? 0xff : 0));
    g = M.globals.n - 1;
    return g;
  }
  // VIS 2: d = the bytes of x:y that the nibbles of m select (bmask, bshuffle)
  void shuffle(u32 d, u32 x, u32 y, u32 m) {
    if (!bmaskOk || bmaskVal != m) {
      u32 k = newV();
      li(k, (i32)m);
      MInst b = mP(BMASK);
      b.nu = 1;
      b.r[0] = k;
      put(b);
      bmaskVal = m;
      bmaskOk = true;
    }
    put(mR(BSHUFFLE, d, x, y));
  }
  // the n = lanes * s bytes of a load of s-byte elements, aligned to n
  // (VLoad aux 2), in the upper single, each moved to the low end of its
  // lane next to zeros (byte 8 of x:0); signed: (v ^ h) - h, h the sign bit
  void widen(Inst* i) {
    u32 L = laneBytes(i->ty), s = i->size, n = 8 / L * s, m = 0;
    if (n != 4 || i->aux != 2)
      fatal("internal: no VIS form of this extending load");
    u32 x = newV(RC_FP), z = i->sign ? newV(RC_FP) : v(i);
    MInst l = mI(LDF, x, 0, 0);
    addrMode(i->args[0], l, 1, 4);
    put(l);
    if (L == 2 && s == 1) {
      MInst z0 = mP(FZERO);
      z0.nd = 1;
      z0.r[0] = newV(RC_FP);
      z0.imm = 1;
      put(z0);
      put(mR(FPMERGE, z, z0.r[0], x));
    } else {
      for (u32 j = 0; j < 8; j++) {
        u32 p = j % L;
        m = m << 4 | (p < L - s ? 8 : j / L * s + p - (L - s));
      }
      shuffle(z, x, vecZero(), m);
    }
    if (!i->sign)
      return;
    u64 h = 1ull << (8 * s - 1);
    for (u32 w = 8 * L; w < 64; w *= 2)
      h |= h << w;
    u32 c = newV(RC_FP), t = newV(RC_FP);
    poolLoad(c, h, false);
    put(mR(FXOR, t, z, c));
    put(mR(L == 2 ? FPSUB16 : FPSUB32, v(i), t, c));
  }
  // lanes truncated to s bytes, packed into the upper single, stored there
  void narrow(Inst* i) {
    Inst* x = i->args[1];
    u32 L = laneBytes(x->ty), s = i->size, n = 8 / L * s, m = 0;
    if (n != 4 || i->aux != 2)
      fatal("internal: no VIS form of this truncating store");
    for (u32 j = 0; j < 8; j++)
      m = m << 4 | ((j % n) / s * L + L - s + j % s);
    u32 r = reg(x), t = newV(RC_FP);
    shuffle(t, r, r, m);
    MInst st = mS(STF, 0, t, 0);
    addrMode(i->args[0], st, 0, 4);
    put(st);
  }
  // a word in every lane of a double
  void splat(Inst* i) {
    u32 S = laneBytes(i->ty), w = 8 * S;
    Inst* a = i->args[0];
    if (isC(a)) {
      u64 x = (u64)a->imm & (w == 64 ? ~0ull : (1ull << w) - 1);
      for (u32 s = w; s < 64; s *= 2)
        x |= x << s;
      poolLoad(v(i), x, false);
      return;
    }
    u32 x = reg(a), z = newV();
    if (S == 1)
      put(mI(AND, z, x, 0xff));
    else if (S == 4)
      put(mI(SRL, z, x, 0));
    else {
      u32 t = newV();
      if (v9) {
        put(mI(SLLX, t, x, 64 - w));
        put(mI(SRLX, z, t, 64 - w));
      } else {
        put(mI(SLL, t, x, 32 - w));
        put(mI(SRL, z, t, 32 - w));
      }
    }
    // V8+: the word twice through memory, only %g and %o keep 64 bits
    for (u32 s = w; s < (v9 ? 64u : 32u); s *= 2) {
      u32 t = newV(), o = newV();
      put(mI(v9 ? SLLX : SLL, t, z, s));
      put(mR(OR, o, z, t));
      z = o;
    }
    if (!v9) {
      toSlot(STW, z, 0);
      toSlot(STW, z, 4);
      fromSlot(LDDF, v(i));
      return;
    }
    toFpr(v(i), z);
  }
  void vinst(Inst* i) {
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    switch (i->op) {
    case ::Op::Eq:
    case ::Op::LtS:
      if (!notsOnly(i))
        mask(i);
      return;
    case ::Op::Not:
      if (vcmp(a))
        mask(i);
      else if (!andNot(i))
        put(mI(FNOT1, v(i), reg(a), 0));
      return;
    // VIS 3: the counts (constants) in every lane
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      u32 w = 8 * laneBytes(i->ty), k = newV(RC_FP);
      if (!isC(b) || w == 8)
        fatal("internal: no VIS shift of this vector");
      u64 c = (u64)b->imm & (w - 1);
      for (u32 s = w; s < 64; s *= 2)
        c |= c << s;
      poolLoad(k, c, false);
      u32 ra = reg(a);
      put(mR(FSLL16 + (w == 32 ? 3 : 0) + ((u32)i->op - (u32)::Op::Shl), v(i), ra, k));
      return;
    }
    case ::Op::And:
      if (andNot(a) || andNot(b)) {
        Inst *nx = andNot(a) ? a : b, *y = nx == a ? b : a;
        u32 ry = reg(y), rx = reg(nx->args[0]);
        put(mR(FANDNOT2, v(i), ry, rx));
        return;
      }
      break;
    // VIS 1: 8-bit unsigned saturating add via fexpand (u8 << 4), fpadd16,
    // and fpack16 with GSR.scale_factor = 3 ((s16 << 3) >> 7 clamped to [0, 255])
    case ::Op::UAddSat: {
      if (laneBytes(i->ty) != 1)
        fatal("internal: no VIS form of vector UAddSat");
      u32 ra = reg(a), rb = reg(b), d = v(i);
      u32 t0 = newV(RC_FP), t1 = newV(RC_FP), t2 = newV(RC_FP), t3 = newV(RC_FP);
      put(mI(FEXPAND, t0, ra, 0));
      put(mI(FEXPAND, t1, rb, 0));
      put(mR(FPADD16, t0, t0, t1));
      put(mI(FEXPAND, t2, ra, 1));
      put(mI(FEXPAND, t3, rb, 1));
      put(mR(FPADD16, t2, t2, t3));
      put(mI(FPACK16, d, t0, 0));
      put(mI(FPACK16, d, t2, 1));
      return;
    }
    default: break;
    }
    if (vecForm(i))
      return;
    switch (i->op) {
    case ::Op::VLoad: {
      if (i->size != laneBytes(i->ty) && !i->imm) {
        widen(i);
        break;
      }
      if (i->size != laneBytes(i->ty) || i->imm)
        fatal("internal: no VIS form of this vector load");
      MInst m = mI(LDDF, v(i), 0, 0);
      if (i->aux == 3) {
        u32 t = newV();
        put(mI(AND, t, reg(a), -8));
        m.r[1] = t;
      } else
        addrMode(a, m, 1, 8);
      put(m);
      break;
    }
    case ::Op::VStore: {
      if (i->size != laneBytes(b->ty) && !i->imm) {
        narrow(i);
        break;
      }
      if (i->size != laneBytes(b->ty) || i->imm)
        fatal("internal: no VIS form of this vector store");
      MInst m = mS(STDF, 0, reg(b), 0);
      addrMode(a, m, 0, 8);
      put(m);
      break;
    }
    case ::Op::VSplat: splat(i); break;
    // the realignment control is the address modulo 8: alignaddr sets
    // GSR.align before each faligndata (streams differ), an aligned one takes hi
    case ::Op::VAlignCtl: put(mI(AND, v(i), reg(a), 7)); break;
    case ::Op::VRealign: {
      u32 lo = reg(a), hi = reg(b), c = reg(i->args[2]), t = newV(RC_FP);
      MInst al = mP(ALIGNADDR);
      al.nu = 1;
      al.r[0] = c;
      put(al);
      bmaskOk = false;
      put(mR(FALIGNDATA, t, lo, hi));
      MInst m = mR(FMOVRZ, v(i), t, hi);
      m.nu = 3;
      m.r[3] = c;
      put(m);
      break;
    }
    default: fatal("internal: no VIS form of vector '%s'", opName(i->op));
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
    case ::Op::Arg: {
      const ArgLoc& l = paramLoc(i);
      if (!l.stack) {
        put(l.fp ? fromFp(v(i), l, i->ty) : mI(P_MV, v(i), I0 + l.reg, 0));
        break;
      }
      MInst m = mI(stackOp(l, i->ty, true), v(i), FP, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::Sp: put(mov(v(i), SP, IT_W)); break;
    // the windows spill at their stack pointers: no separate backing store
    case ::Op::Bsp:
      put(mP(FLUSHW));
      put(mov(v(i), G0, IT_W));
      break;
    case ::Op::CallRes: {
      if (i->args[0]->id < wideHi.n && wideHi[i->args[0]->id]) {
        put(mI(P_MV, v(i), wideHi[i->args[0]->id], 0));
        break;
      }
      const ArgLoc& r = callSig(i->args[0]).rets[(u32)i->imm];
      put(r.fp ? fromFp(v(i), r, i->ty) : mI(P_MV, v(i), O0 + r.reg, 0));
      break;
    }
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv:
    case ::Op::FMA:
    case ::Op::FNeg:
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
    case ::Op::Add: alu(carryUser(i) ? ADDCC : ADD, v(i), a, b, true, carryUser(i)); break;
    case ::Op::UAddSat: {
      u32 wb = (u32)i->imm, W = v9 ? 64 : 32;
      if (wb >= W) {
        u32 s = newV();
        alu(ADDCC, s, a, b, true, true);
        if (v9) {
          MInst m = mI(MOVCC, v(i), s, C_CS | CC_X | MOV_IMM);
          m.aux = (u32)-1;
          put(m);
        } else {
          u32 t = newV();
          put(mR(SUBX, t, G0, G0));
          put(mR(OR, v(i), s, t));
        }
        break;
      }
      u64 m = (1ull << wb) - 1;
      auto maskLow = [&](u32 d, u32 r) {
        if (wb == 32)
          put(mI(SRL, d, r, 0));
        else if (fits13((i64)m))
          put(mI(AND, d, r, (i64)m));
        else {
          u32 k = newV();
          li(k, (i64)m);
          put(mR(AND, d, r, k));
        }
      };
      auto maskIn = [&](Inst* x) -> u32 {
        u32 r = reg(x);
        if ((x->zeroAbove && x->zeroAbove <= wb) || (x->op == ::Op::ZExt && (u32)x->imm <= wb) ||
            ((x->op == ::Op::Load || x->op == ::Op::Arg) && !x->sign && x->size && x->size * 8u <= wb) ||
            (isC(x) && ((u64)x->imm & ~m) == 0))
          return r;
        u32 t = newV();
        maskLow(t, r);
        return t;
      };
      u32 ra = maskIn(a), rb = maskIn(b), s = newV(), t = newV();
      put(mR(ADD, s, ra, rb));
      put(mI(v9 ? SRLX : SRL, t, s, wb));
      put(mR(SUB, t, G0, t));
      bool truncOnly = true;
      for (Inst* u : i->users)
        if (u->op != ::Op::DbgValue &&
            !((u->op == ::Op::Store && u->args[1] == i && u->args[0] != i && u->size * 8u <= wb) ||
              (u->op == ::Op::ZExt && (u32)u->imm <= wb) ||
              (u->op == ::Op::And && isC(u->args[1]) && ((u64)u->args[1]->imm & ~m) == 0))) {
          truncOnly = false;
          break;
        }
      if (truncOnly) {
        put(mR(OR, v(i), s, t));
      } else {
        u32 o = newV();
        put(mR(OR, o, s, t));
        maskLow(v(i), o);
      }
      break;
    }
    case ::Op::Sub:
      if (carryUser(i))
        alu(SUBCC, v(i), a, b, false, true);
      else if (isC(b) && fits13(-b->imm))
        put(mI(ADD, v(i), reg(a), -b->imm));
      else
        alu(SUB, v(i), a, b, false);
      break;
    case ::Op::AddC: alu(ADDX, v(i), a, b, true); break;
    case ::Op::SubC: alu(SUBX, v(i), a, b, false); break;
    case ::Op::Mul:
      if (T.v8)
        alu(v9 ? MULX : SMUL, v(i), a, b, true);
      else
        mulSteps(i, a, b);
      break;
    case ::Op::MulHU:
      if (!T.v8) {
        mulSteps(i, a, b);
      } else if (T.vis3 && v9) {
        u32 ra = reg(a), rb = reg(b);
        put(mR(UMULXHI, v(i), ra, rb));
      } else if (v9) {
        u32 ra = reg(a), rb = reg(b);
        mulhu64(v(i), ra, rb);
      } else {
        u32 ra = reg(a), rb = reg(b);
        put(mR(MULHU, v(i), ra, rb));
      }
      break;
    case ::Op::DivS:
    case ::Op::DivU: divide(i, a, b, v(i)); break;
    case ::Op::RemS:
    case ::Op::RemU: {
      u32 q = newV(), p = newV(), rb = reg(b);
      divide(i, a, b, q);
      put(mR(v9 ? MULX : SMUL, p, q, rb));
      put(mR(SUB, v(i), reg(a), p));
      break;
    }
    case ::Op::And:
      if (Inst* x = low32(i))
        put(mI(SRL, v(i), reg(x), 0));
      else if (!logicNot(ANDN, i, a, b))
        alu(AND, v(i), a, b, true);
      break;
    case ::Op::Or:
      if (!logicNot(ORN, i, a, b))
        alu(OR, v(i), a, b, true);
      break;
    case ::Op::Xor:
      if (!logicNot(XNOR, i, a, b))
        alu(XOR, v(i), a, b, true);
      break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: shift(i, a, b); break;
    case ::Op::Neg: put(mR(SUB, v(i), G0, reg(a))); break;
    // VIS 3 (FT_CLZ): lzcnt of the zero-extended value, less the bits above it
    case ::Op::Clz: {
      u32 n = (u32)i->imm, x = reg(a);
      if (n == 64) {
        put(mI(LZCNT, v(i), x, 0));
        break;
      }
      u32 z = newV(), c = newV();
      if (n == 8)
        put(mI(AND, z, x, 255));
      else if (n == 32)
        put(mI(SRL, z, x, 0));
      else {
        u32 t = newV();
        if (v9) {
          put(mI(SLLX, t, x, 64 - n));
          put(mI(SRLX, z, t, 64 - n));
        } else {
          put(mI(SLL, t, x, 32 - n));
          put(mI(SRL, z, t, 32 - n));
        }
      }
      put(mI(LZCNT, c, z, 0));
      put(mI(ADD, v(i), c, (i64)n - 64));
      break;
    }
    case ::Op::Popcnt: {
      u32 n = (u32)i->imm, x = reg(a);
      if (n == 64) {
        put(mI(POPC, v(i), x, 0));
      } else {
        u32 z = newV();
        if (n == 8) {
          put(mI(AND, z, x, 255));
        } else if (n == 32) {
          put(mI(SRL, z, x, 0));
        } else {
          u32 t = newV();
          put(mI(SLLX, t, x, 64 - n));
          put(mI(SRLX, z, t, 64 - n));
        }
        put(mI(POPC, v(i), z, 0));
      }
      break;
    }
    // VIS 3 (FT_FMOVE): moves between the register files
    case ::Op::Bitcast: {
      bool single = (isFloatTy(i->ty) ? i->ty : a->ty) == IT_F32;
      u16 op = isFloatTy(i->ty) ? (single ? MOVWTOS : MOVXTOD) : (single ? MOVSTOUW : MOVDTOX);
      put(mI(op, v(i), reg(a), 0));
      break;
    }
    case ::Op::Not: put(mR(XNOR, v(i), reg(a), G0)); break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id])
        setcc(i);
      break;
    case ::Op::Select: {
      Inst *x = b, *y = i->args[2];
      u32 rc = 0;
      if (Inst* z = zeroCmp(a, rc)) {
        if (!isC(x) && isC(y) && fits10(y->imm)) {
          std::swap(x, y);
          rc ^= 4;
        }
        u32 rz = reg(z), ry = reg(y);
        if (isC(x) && fits10(x->imm)) {
          MInst m = mR(MOVR, v(i), rz, ry);
          m.imm = rc | MOV_IMM;
          m.aux = (u32)x->imm;
          put(m);
        } else {
          u32 rx = reg(x);
          MInst m = mR(MOVR, v(i), rz, ry);
          m.nu = 3;
          m.r[3] = rx;
          m.imm = rc;
          put(m);
        }
        break;
      }
      bool sw = !isC(x) && isC(y) && fits11(y->imm);
      if (sw)
        std::swap(x, y);
      bool imm = isC(x) && fits11(x->imm);
      u32 rx = imm ? 0 : reg(x), ry = reg(y);
      u8 cc;
      u32 cond = flagsHold(a, cc) ? cc : folded[a->id] ? compare(a)
                                                       : testZero(a);
      if (sw)
        cond ^= 8;
      if (imm) {
        MInst m = mI(MOVCC, v(i), ry, cond | MOV_IMM);
        m.aux = (u32)x->imm;
        put(m);
      } else {
        MInst m = mR(MOVCC, v(i), rx, ry);
        m.imm = cond;
        put(m);
      }
      break;
    }
    case ::Op::SExt: {
      u32 x = reg(a);
      if (i->imm == 32) {
        put(mI(SRA, v(i), x, 0));
        break;
      }
      u32 t = newV(), sh = (v9 ? 64 : 32) - (u32)i->imm;
      put(mI(v9 ? SLLX : SLL, t, x, sh));
      put(mI(v9 ? SRAX : SRA, v(i), t, sh));
      break;
    }
    case ::Op::ZExt: {
      u32 x = reg(a);
      if (i->imm == 8) {
        put(mI(AND, v(i), x, 0xff));
        break;
      }
      if (i->imm == 32) {
        put(mI(SRL, v(i), x, 0));
        break;
      }
      u32 t = newV(), sh = (v9 ? 64 : 32) - (u32)i->imm;
      put(mI(v9 ? SLLX : SLL, t, x, sh));
      put(mI(v9 ? SRLX : SRL, v(i), t, sh));
      break;
    }
    case ::Op::Load:
      if (Inst* u = realUser(i); !(u && u->op == ::Op::Bswap && swapLoad(u)))
        load(i);
      break;
    case ::Op::Bswap:
      if (swapLoad(i))
        load(a, v(i), true);
      break;
    case ::Op::Store:
      if (b->op == ::Op::Bswap && !swapLoad(b) && swapStores(b))
        store(i, true);
      else
        store(i);
      break;
    case ::Op::Prefetch: {
      MInst m = mS(PREFETCH, 0, 0, 0);
      m.nu = 1;
      addrMode(a, m, 0, 1);
      m.aux = i->imm ? 2 : 0;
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
    case ::Op::JumpTable: jumpTable(i); break;
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      u32 written = 0;
      for (u32 k = 0; k < i->args.n; k++) {
        const ArgLoc& l = f.abi.rets[k];
        Inst* x = i->args[k];
        if (l.fp)
          toFp(l, reg(x), x->ty, written);
        else
          copyTo(I0 + l.reg, x);
        r.aux |= locBit(l);
      }
      if (!v9 && f.sret)
        r.imm = RET_AGG;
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
        e.aux |= locBit(l);
    put(e);
  }
};

}  // namespace

void SPARC::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, *this);
  s.run();
  // V9 single-precision instructions address only %f0-%f31 (ri.sub[1])
  if (v9) {
    auto single = [&](u32 r) {
      if (isVreg(r) && mf.vregClass(r) == RC_FP)
        mf.restrict(r, 1);
    };
    for (MBlock& b : mf.blocks)
      for (MInst& mi : b.insts) {
        if (mi.flags & MF_DBG)
          continue;
        switch (mi.op) {
        case LDF:
        case FDTOS:
        case MOVWTOS:
        case FPACK16: single(mi.r[0]); break;
        case STF:
        case FSTOD:
        case MOVSTOUW:
        case FEXPAND: single(mi.r[1]); break;
        case FPMERGE:
          single(mi.r[1]);
          single(mi.r[2]);
          break;
        case FITO:
          single(mi.r[1]);
          if (mi.imm & 1)
            single(mi.r[0]);
          break;
        case FXTO:
        case FZERO:
          if (mi.imm & 1)
            single(mi.r[0]);
          break;
        case FTOI:
          single(mi.r[0]);
          if (mi.imm & 1)
            single(mi.r[1]);
          break;
        case FTOX:
          if (mi.imm & 1)
            single(mi.r[1]);
          break;
        case FADD:
        case FSUB:
        case FMUL:
        case FDIV:
        case FMADD:
        case FNEG:
        case FABS:
        case FSQRT:
        case FCMP:
          if (mi.imm & 1)
            for (u32 j = 0; j < (u32)mi.nd + mi.nu; j++)
              single(mi.r[j]);
          break;
        case FMOVCC:
          if (mi.imm & 0x100)
            for (u32 j = 0; j < (u32)mi.nd + mi.nu; j++)
              single(mi.r[j]);
          break;
        case P_FMV:
          if (mi.imm & FMV_SINGLE) {
            single(mi.r[0]);
            single(mi.r[1]);
          }
          break;
        default: break;
        }
      }
  }
  // without calls the leaf registers first: the ins (the caller's outs
  // when no window is saved) and globals, then those that need a window
  if (!mf.hasCalls) {
    for (u32 r = O0; r < I0; r++)
      mf.window.set(r);
    for (u32 r = 0; r < 6; r++)
      mf.order[RC_INT].push(I0 + r);
    mf.order[RC_INT].push(G2);
    mf.order[RC_INT].push(G3);
    for (u32 r = 0; r < 8; r++)
      mf.order[RC_INT].push(L0 + r);
    for (u32 r = 0; r < 6; r++)
      mf.order[RC_INT].push(O0 + r);
  }
  // set GSR.scale_factor = 3 once at entry and after calls (alignaddr and
  // bmask leave scale_factor unchanged)
  bool hasPack = false;
  for (MBlock& b : mf.blocks)
    for (MInst& mi : b.insts)
      if (!(mi.flags & MF_DBG) && mi.op == FPACK16) {
        hasPack = true;
        break;
      }
  if (hasPack) {
    MInst w = mP(WRGSR);
    w.imm = 3 << 3;
    mf.blocks[0].insts.insert(1, w);
    for (MBlock& b : mf.blocks)
      for (u32 k = 0; k < b.insts.n; k++)
        if (!(b.insts[k].flags & MF_DBG) && (b.insts[k].op == P_CALL || b.insts[k].op == P_CALLR))
          b.insts.insert(++k, w);
  }
}

}  // namespace sparc
