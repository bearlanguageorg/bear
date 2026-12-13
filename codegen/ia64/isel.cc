// rivr - IA-64 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "ia64.h"
#include "codegen/isel.h"

namespace ia64 {

static bool fits8(i64 v) { return v >= -128 && v <= 127; }
static bool fits14(i64 v) { return v >= -8192 && v <= 8191; }

// imm: log2 lane bytes (shifts: << 8); the logic of general registers
static const VecForm vecForms[] = {
    {::Op::Add, VL_8, VS_BIN, PADD, 0},
    {::Op::Add, VL_16, VS_BIN, PADD, 1},
    {::Op::Add, VL_32, VS_BIN, PADD, 2},
    {::Op::UAddSat, VL_8, VS_BIN, PADDUS, 0},
    {::Op::UAddSat, VL_16, VS_BIN, PADDUS, 1},
    {::Op::Sub, VL_8, VS_BIN, PSUB, 0},
    {::Op::Sub, VL_16, VS_BIN, PSUB, 1},
    {::Op::Sub, VL_32, VS_BIN, PSUB, 2},
    {::Op::Neg, VL_8, VS_NEG, PSUB, 0},
    {::Op::Neg, VL_16, VS_NEG, PSUB, 1},
    {::Op::Neg, VL_32, VS_NEG, PSUB, 2},
    {::Op::And, VL_INT, VS_BIN, AND},
    {::Op::Or, VL_INT, VS_BIN, OR},
    {::Op::Xor, VL_INT, VS_BIN, XOR},
    {::Op::Not, VL_INT, VS_IMM, XORI, -1},
    {::Op::Mul, VL_16, VS_BIN, PMPY2},
    {::Op::Shl, VL_16, VS_SHIFT, PSHLI, 1 << 8},
    {::Op::Shl, VL_32, VS_SHIFT, PSHLI, 2 << 8},
    {::Op::ShrL, VL_16, VS_SHIFT, PSHRUI, 1 << 8},
    {::Op::ShrL, VL_32, VS_SHIFT, PSHRUI, 2 << 8},
    {::Op::ShrA, VL_16, VS_SHIFT, PSHRI, 1 << 8},
    {::Op::ShrA, VL_32, VS_SHIFT, PSHRI, 2 << 8},
    {::Op::FNeg, VL_F32, VS_UN, FPNEG},
};

namespace {

struct Sel : ISel {
  bool saveGp;
  Sel(IRModule& m, IRFunc& fn, MFunc& out, bool gp) : ISel(m, fn, out), saveGp(gp) {
    vec = vecForms;
    nvec = countof(vecForms);
  }

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0; }
  MInst mov(u32 d, u32 s) {
    MInst m = mI(fp(d) ? P_FMV : P_MV, d, s, 0);
    return m;
  }
  void li(u32 d, i64 v) {
    MInst m = mP(MOVI);
    m.nd = 1;
    m.r[0] = d;
    m.imm = v;
    put(m);
  }
  static u8 pc(u8 ty) { return ty == IT_F32 ? PC_S : PC_D; }
  void fma(u16 op, u32 d, u32 a, u32 b, u32 c, u8 p) {
    MInst m = mR(op, d, a, b);
    m.nu = 3;
    m.r[3] = c;
    m.imm = p;
    put(m);
  }

  // +0.0 and 1.0 are f0 and f1, the others through a general register
  void fconst(u32 d, Inst* c) {
    u64 bits = (u64)c->imm;
    bool s = c->ty == IT_F32;
    if (!bits) {
      put(mov(d, F0));
      return;
    }
    if (bits == (s ? 0x3f800000ull : 0x3ff0000000000000ull)) {
      put(mov(d, F1));
      return;
    }
    u32 t = newV();
    li(t, (i64)bits);
    put(mI(s ? SETFS : SETFD, d, t, 0));
  }

  // per block: registers holding global and function addresses and
  // base + displacement (kind 0 global, 1 function, 2 value base, 3 slot)
  struct Cached {
    u8 kind;
    u32 id;
    i64 disp;
    u32 r;
  };
  Vec<Cached> cache;
  MBlock* cacheOf = nullptr;
  u32 cached(u8 kind, u32 id, i64 disp) {
    if (cacheOf != cb) {
      cache.clear();
      cacheOf = cb;
    }
    for (Cached& c : cache)
      if (c.kind == kind && c.id == id && c.disp == disp)
        return c.r;
    return 0;
  }
  void remember(u8 kind, u32 id, i64 disp, u32 r) { cache.push(Cached{kind, id, disp, r}); }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      if (!i->imm)
        return R0;
      u32 t = newV();
      li(t, i->imm);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      mf.slots[(u32)i->imm].taken = true;
      MInst m = mI(ADDS, t, SP, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      u8 kind = i->op == ::Op::Func;
      bool here = kind && (u32)i->imm == FUNC_HERE;
      if (!here)
        if (u32 r = cached(kind, (u32)i->imm, 0))
          return r;
      MInst m = mP(i->op == ::Op::Func ? P_LAF : P_LA);
      m.nd = 1;
      m.r[0] = newV();
      m.sym = (u32)i->imm;
      put(m);
      if (!here)
        remember(kind, (u32)i->imm, 0, m.r[0]);
      return m.r[0];
    }
    default: return v(i);
    }
  }

  void copyTo(u32 dst, Inst* a) override {
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a) && a->imm)
      li(dst, a->imm);
    else
      put(mov(dst, reg(a)));
  }

  // memory operands are an address register, frame accesses add their
  // offset (the emitter computes the address in r2 or r3)
  bool dispOk(i64 d) override { return fits14(d); }
  void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
    m.imm = 0;
    // alias classes in aux: bit 1 a frame slot sym, bit 2 global sym, bit
    // 3 the address register holds base + coff, the base a last use (for
    // values) or the slot or global
    if (r.slot >= 0) {
      u32 t = cached(3, (u32)r.slot, r.disp);
      if (!t) {
        t = newV();
        MInst a = mI(ADDS, t, SP, r.disp);
        a.flags = MF_FRAME;
        a.sym = (u32)r.slot;
        put(a);
        remember(3, (u32)r.slot, r.disp, t);
      }
      m.r[baseIdx] = t;
      m.sym = (u32)r.slot;
      m.aux |= 2 | 8;
      m.coff = (i32)r.disp;
      m.imm = 0;
      return;
    }
    bool g = r.base->op == ::Op::Global;
    if (g) {
      m.aux |= 4;
      m.sym = (u32)r.base->imm;
    }
    u32 b = reg(r.base);
    m.imm = 0;
    if (!r.disp) {
      m.r[baseIdx] = b;
      return;
    }
    u32 t = cached(2, b, r.disp);
    if (!t) {
      t = newV();
      put(mI(ADDS, t, b, r.disp));
      remember(2, b, r.disp, t);
    }
    m.r[baseIdx] = t;
    m.aux |= 8;
    m.coff = (i32)r.disp;
    if (!g)
      m.r[m.nd + m.nu++] = b;
    return;
  }

  // a post-increment (aux 1) by the step of an update form
  void postForm(MInst& m, const Update& up, bool store) {
    updateRegs(m, up, store);
    m.imm = up.c;
    m.aux = 1;
  }
  // signed narrow load (< 4 bytes) tested only for its sign bit: tbit skips extr
  static bool signBitCmp(Inst* c, Inst*& s, bool& lt0) {
    if (c->op != ::Op::LtS && c->op != ::Op::LeS)
      return false;
    Inst *a = c->args[0], *b = c->args[1];
    if (isC(b) && (c->op == ::Op::LtS ? b->imm == 0 : b->imm == -1)) {
      s = a;
      lt0 = true;
      return true;
    }
    if (isC(a) && (c->op == ::Op::LeS ? a->imm == 0 : a->imm == -1)) {
      s = b;
      lt0 = false;
      return true;
    }
    return false;
  }
  static bool skipLoadSext(Inst* i) {
    if (i->lowBits && i->lowBits <= 8 * i->size)
      return true;
    if (i->size >= 4)
      return false;
    bool any = false;
    for (Inst* u : i->users) {
      if (u->dead || u->op == ::Op::DbgValue)
        continue;
      Inst* s = nullptr;
      bool lt0 = false;
      if (!signBitCmp(u, s, lt0) || s != i)
        return false;
      any = true;
    }
    return any;
  }
  void load(Inst* i) {
    static const u16 ops[] = {LD1, LD2, LD4, LD8};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->ty);
    MInst m = mI(f ? (u16)(i->size == 4 ? LDFS : LDFD) : ops[k], v(i), 0, 0);
    Update up = update(i);
    if (up.u)
      postForm(m, up, false);
    else
      addrMode(i->args[0], m, 1, i->size);
    if ((M.strictAlias && i->tc) || i->tc == TC_RO)
      m.aux |= (u32)i->tc << 8;
    put(m);
    if (!f && i->sign && k < 3 && !skipLoadSext(i))
      put(mI(EXTR, v(i), v(i), (i64)(8 * i->size) << 8));
  }

  void store(Inst* i) {
    static const u16 ops[] = {ST1, ST2, ST4, ST8};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 4 ? STFS : STFD) : ops[k], 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    Update up = update(i);
    if (up.u)
      postForm(m, up, true);
    else
      addrMode(i->args[0], m, 0, i->size);
    if ((M.strictAlias && i->tc) || i->tc == TC_RO)
      m.aux |= (u32)i->tc << 8;
    put(m);
  }

  // argument slots: out0-7 at calls, in0-7 at entry; r8 holds the result
  // address; floats in f8-f15; results in r8-r11 and f8-f15. P_ENTRY,
  // P_CALL and P_RET aux: bits 0-7 the slot registers, 8 r8-r11 (P_RET:
  // bits 8-11), 12-19 f8-f15
  static u32 argReg(const ArgLoc& l, bool call) {
    if (l.fp)
      return F8 + l.reg;
    if (l.reg == 8)
      return R8;
    return (call ? OUT0 : IN0) + l.reg;
  }
  static u32 retReg(const ArgLoc& l) { return l.fp ? F8 + l.reg : R8 + l.reg; }
  static u32 argBit(const ArgLoc& l) { return l.fp ? 1u << (12 + l.reg) : l.reg == 8 ? 1u << 8
                                                                                     : 1u << l.reg; }
  static u32 retBit(const ArgLoc& l) { return l.fp ? 1u << (12 + l.reg) : 1u << (8 + l.reg); }

  static u16 stackOp(u8 ty, bool load) {
    if (ty == IT_F32)
      return load ? LDFS : STFS;
    if (ty == IT_F64)
      return load ? LDFD : STFD;
    return load ? LD8 : ST8;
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
        put(mS(stackOp(i->args[k + first]->ty, false), SP, av[k], 16 + al[k].off));
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        put(mov(argReg(al[k], true), av[k]));
        c.aux |= argBit(al[k]);
      }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    // the callee's descriptor sets gp in pic/object code; static images share one gp
    bool gpSave = first && saveGp;
    u32 gp = gpSave ? newV() : 0;
    if (gpSave)
      put(mov(gp, GP));
    put(c);
    if (gpSave)
      put(mov(GP, gp));
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), retReg(g.rets[0])));
  }

  u32 abiArgBit(const ArgLoc& l) override { return argBit(l); }
  u32 abiRetReg(const ArgLoc& l) override { return retReg(l); }
  u32 abiRetBit(const ArgLoc& l) override { return retBit(l); }
  u32 abiReg(Inst* a) override { return reg(a); }
  void abiMoveArg(const ArgLoc& l, u32 val, u8, bool tail) override { put(mov(argReg(l, !tail), val)); }
  // direct sibling branch: same gp (static image or local function),
  // arguments in in0..in7 (r32..), f8..f15, r8
  bool tailOk(Inst* i) override { return !saveGp || !M.funcs[(u32)i->imm]->exported; }
  void tailCall(Inst* i) override { stdTailCall(i, P_TAIL); }

  // the relation cond = not ^ (x rel y), x an imm8 or a register
  void cmp(Inst* c) {
    Inst* sb = nullptr;
    bool lt0 = false;
    if (signBitCmp(c, sb, lt0) && sb->op == ::Op::Load && !isFloatTy(sb->ty) && sb->sign && sb->size < 4 && skipLoadSext(sb)) {
      MInst m = mP(CMP);
      m.nu = 1;
      m.r[0] = reg(sb);
      m.imm = 8 * sb->size - 1;
      m.aux = CMP_BIT | CMP_IMM | (lt0 ? (u32)CMP_NOT : 0);
      put(m);
      return;
    }
    Inst *x = c->args[0], *y = c->args[1];
    u32 aux = c->imm == 32 ? (u32)CMP_W32 : 0;
    bool neg = false;
    switch (c->op) {
    case ::Op::Eq: aux |= CMP_EQ; break;
    case ::Op::Ne:
      aux |= CMP_EQ;
      neg = true;
      break;
    case ::Op::LtS: aux |= CMP_LT; break;
    case ::Op::LtU: aux |= CMP_LTU; break;
    case ::Op::LeS:
      aux |= CMP_LT;
      std::swap(x, y);
      neg = true;
      break;
    case ::Op::LeU:
      aux |= CMP_LTU;
      std::swap(x, y);
      neg = true;
      break;
    default: fatal("internal: bad compare");
    }
    u32 rel = aux & 3;
    bool w = aux & CMP_W32;
    auto imm = [&](Inst* k, i64 v) {
      if (!isC(k) || !k->imm)
        return false;
      return rel == CMP_LTU ? v >= 0 && v <= 127 : w ? fits8(v) && v == (i32)v
                                                     : fits8(v);
    };
    if (Inst* a = tested(c); a && folded[a->id] == F_AND) {
      Inst* k = isC(a->args[1]) ? a->args[1] : a->args[0];
      MInst m = mP(CMP);
      m.nu = 1;
      m.r[0] = reg(k == a->args[1] ? a->args[0] : a->args[1]);
      m.imm = __builtin_ctzll((u64)k->imm);
      m.aux = CMP_BIT | CMP_IMM | (neg ? (u32)CMP_NOT : 0);
      put(m);
      return;
    }
    if (rel == CMP_EQ && isC(y) && !isC(x))
      std::swap(x, y);
    // x < k is not k - 1 < x
    if (rel != CMP_EQ && isC(y) && !isC(x) && y->imm != INT64_MIN && (rel != CMP_LTU || y->imm >= 1) && imm(y, y->imm - 1)) {
      MInst m = mP(CMP);
      m.nu = 1;
      m.r[0] = reg(x);
      m.imm = y->imm - 1;
      m.aux = aux | CMP_IMM | (neg ? 0 : (u32)CMP_NOT);
      put(m);
      return;
    }
    MInst m = mP(CMP);
    if (imm(x, x->imm)) {
      m.nu = 1;
      m.r[0] = reg(y);
      m.imm = x->imm;
      aux |= CMP_IMM;
    } else {
      m.nu = 2;
      m.r[0] = reg(x);
      m.r[1] = reg(y);
    }
    m.aux = aux | (neg ? (u32)CMP_NOT : 0);
    put(m);
  }
  // float compares: unordered leaves eq, lt and le false, ne is not eq
  void fcmp(Inst* c) {
    MInst m = mP(FCMP);
    m.nu = 2;
    m.r[0] = reg(c->args[0]);
    m.r[1] = reg(c->args[1]);
    m.aux = c->op == ::Op::FLt ? 1 : c->op == ::Op::FLe ? 2
                                                        : 0;
    if (c->op == ::Op::FNe)
      m.aux |= CMP_NOT;
    put(m);
  }
  // parallel .or.andcm compare leaf: eq/ne (any operands) or signed compare
  // against 0 (A7 format), excluding tbit-folded masks/sign bits
  bool parCmpLeaf(Inst* c) {
    if (c->op == ::Op::Eq || c->op == ::Op::Ne) {
      Inst* a = tested(c);
      return !(a && folded[a->id] == F_AND);
    }
    if (c->op == ::Op::LtS || c->op == ::Op::LeS) {
      Inst* sb = nullptr;
      bool lt0 = false;
      if (signBitCmp(c, sb, lt0) && sb->op == ::Op::Load && !isFloatTy(sb->ty) && sb->sign && sb->size < 4 && skipLoadSext(sb))
        return false;
      return (isC(c->args[0]) && c->args[0]->imm == 0) || (isC(c->args[1]) && c->args[1]->imm == 0);
    }
    return false;
  }
  bool parTree(Inst* c, ::Op op, Block* b) {
    if (c->op != op || c->bb != b || (op != ::Op::Or && op != ::Op::And))
      return false;
    for (u32 k = 0; k < 2; k++) {
      Inst* a = c->args[k];
      if (a->bb != b || realUsers(a) != 1)
        return false;
      if (!parCmpLeaf(a) && !parTree(a, op, b))
        return false;
    }
    return true;
  }
  void markParTree(Inst* c, ::Op op) {
    for (u32 k = 0; k < 2; k++) {
      Inst* a = c->args[k];
      folded[a->id] = F_PART;
      if (a->op == op)
        markParTree(a, op);
    }
  }
  void emitParLeaf(Inst* c, u32 par, bool inv) {
    Inst *x = c->args[0], *y = c->args[1];
    u32 aux = (c->imm == 32 ? (u32)CMP_W32 : 0) | par;
    bool neg = inv;
    if (c->op == ::Op::Eq || c->op == ::Op::Ne) {
      aux |= CMP_EQ;
      if (c->op == ::Op::Ne)
        neg = !neg;
      if (isC(y) && !isC(x))
        std::swap(x, y);
      bool w = aux & CMP_W32;
      bool imm = isC(x) && x->imm && (w ? fits8(x->imm) && x->imm == (i32)x->imm : fits8(x->imm));
      MInst m = mP(CMP);
      if (imm) {
        m.nu = 1;
        m.r[0] = reg(y);
        m.imm = x->imm;
        aux |= CMP_IMM;
      } else {
        m.nu = 2;
        m.r[0] = reg(x);
        m.r[1] = reg(y);
      }
      m.aux = aux | (neg ? (u32)CMP_NOT : 0);
      put(m);
      return;
    }
    aux |= CMP_LT;
    if (c->op == ::Op::LeS) {
      std::swap(x, y);
      neg = !neg;
    }
    MInst m = mP(CMP);
    m.nu = 2;
    m.r[0] = reg(x);
    m.r[1] = reg(y);
    m.aux = aux | (neg ? (u32)CMP_NOT : 0);
    put(m);
  }
  void emitParTree(Inst* c, ::Op op, u32 par, bool inv) {
    for (u32 k = 0; k < 2; k++) {
      Inst* a = c->args[k];
      if (a->op == op)
        emitParTree(a, op, par, inv);
      else
        emitParLeaf(a, par, inv);
    }
  }
  // p6 for the condition c (a value: not equal to 0)
  void cond(Inst* c) {
    if (folded[c->id] && isCmp(c->op)) {
      cmp(c);
      return;
    }
    if (folded[c->id] && (c->op == ::Op::Or || c->op == ::Op::And) && parTree(c, c->op, c->bb)) {
      bool isAnd = c->op == ::Op::And;
      MInst init = mP(CMP);
      init.nu = 2;
      init.r[0] = R0;
      init.r[1] = R0;
      init.aux = CMP_EQ | (isAnd ? 0u : (u32)CMP_NOT);
      put(init);
      emitParTree(c, c->op, isAnd ? CMP_PAR_AND : CMP_PAR_OR, isAnd);
      return;
    }
    if (folded[c->id] && c->op == ::Op::And) {
      Inst* k = isC(c->args[1]) ? c->args[1] : c->args[0];
      MInst m = mP(CMP);
      m.nu = 1;
      m.r[0] = reg(k == c->args[1] ? c->args[0] : c->args[1]);
      m.imm = __builtin_ctzll((u64)k->imm);
      m.aux = CMP_BIT | CMP_IMM | CMP_NOT;
      put(m);
      return;
    }
    if (folded[c->id]) {
      fcmp(c);
      return;
    }
    MInst m = mP(CMP);
    m.nu = 1;
    m.r[0] = reg(c);
    m.imm = 0;
    m.aux = CMP_EQ | CMP_IMM | CMP_NOT;
    put(m);
  }
  static bool bitMask(Inst* c) {
    if (c->op != ::Op::And || c->ty != IT_W)
      return false;
    Inst* k = isC(c->args[1]) ? c->args[1] : isC(c->args[0]) ? c->args[0]
                                                             : nullptr;
    u64 v = k ? (u64)k->imm : 0;
    return v && !(v & (v - 1));
  }
  bool foldsBranch(Inst* c) override {
    return isCmp(c->op) || isFCmp(c->op) || bitMask(c) || parTree(c, c->op, c->bb);
  }
  // a test of one bit (of the compared width) as tbit
  bool testsAnd(Inst* a) override {
    Inst* k = isC(a->args[1]) ? a->args[1] : isC(a->args[0]) ? a->args[0]
                                                             : nullptr;
    u64 v = k ? (u64)k->imm : 0;
    bool w32 = false;
    for (Inst* c : a->users)
      w32 |= c->op != ::Op::DbgValue && c->imm == 32;
    return v && !(v & (v - 1)) && (!w32 || v >> 32 == 0);
  }
  bool foldsSelect(Inst* c) override {
    return isCmp(c->op) || isFCmp(c->op) || bitMask(c) || parTree(c, c->op, c->bb);
  }

  void branch(Inst* t) {
    cond(t->args[0]);
    MInst b = mP(BRC);
    b.imm = 6;
    b.sym = t->tgt[0]->id;
    b.aux = t->aux;
    put(b);
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // the table holds the targets' offsets from its start
  void jumpTable(Inst* i) {
    u32 t = newV(), e = newV(), x = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = 1;
    l.r[0] = t;
    l.sym = table(i->bb);
    put(l);
    MInst s = mR(SHLADD, e, reg(i->args[0]), t);
    s.imm = 2;
    put(s);
    put(mI(LD4, x, e, 0));
    put(mI(EXTR, x, x, 32 << 8));
    put(mR(ADD, q, t, x));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }

  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mov(OUT0 + k - 1, av[k]));
    put(mov(R15, av[0]));
    MInst c = mP(SYSCALL);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mov(v(i), R8));
  }

  // products of the significands in the float unit
  void mul(Inst* i, u16 op) {
    u32 fa = newV(RC_FP), fb = newV(RC_FP), fd = newV(RC_FP);
    put(mI(SETFSIG, fa, reg(i->args[0]), 0));
    put(mI(SETFSIG, fb, reg(i->args[1]), 0));
    put(mR(op, fd, fa, fb));
    put(mI(GETFSIG, v(i), fd, 0));
  }

  static bool fitsS16(Inst* x) {
    switch (x->op) {
    case ::Op::Const: return x->imm >= -32768 && x->imm <= 32767;
    case ::Op::SExt: return x->imm <= 16;
    case ::Op::ZExt: return x->imm <= 8;
    case ::Op::Load: return !isFloatTy(x->ty) && (x->size == 1 || (x->size == 2 && x->sign));
    case ::Op::And:
      return (isC(x->args[0]) && (u64)x->args[0]->imm <= 0x7fff) ||
             (isC(x->args[1]) && (u64)x->args[1]->imm <= 0x7fff);
    case ::Op::ShrL: return isC(x->args[1]) && (x->args[1]->imm & 63) >= 49;
    case ::Op::ShrA: return isC(x->args[1]) && (x->args[1]->imm & 63) >= 48;
    default: return false;
    }
  }
  static bool fitsU16(Inst* x) {
    switch (x->op) {
    case ::Op::Const: return (u64)x->imm <= 0xffff;
    case ::Op::ZExt: return x->imm <= 16;
    case ::Op::Load: return !isFloatTy(x->ty) && !x->sign && x->size <= 2;
    case ::Op::And:
      return (isC(x->args[0]) && (u64)x->args[0]->imm <= 0xffff) ||
             (isC(x->args[1]) && (u64)x->args[1]->imm <= 0xffff);
    case ::Op::ShrL: return isC(x->args[1]) && (x->args[1]->imm & 63) >= 48;
    default: return false;
    }
  }

  // a * b mod 2^32 from 16-bit products in general registers (pmpy2.r for
  // signed 16-bit operands, else pmpyshr2 as IA-32 EL translates imul), not
  // 15 cycles through setf/xma/getf:
  // lo16(al bl) + (hi16(al bl) + lo16(al bh) + lo16(ah bl) << 16)
  void mul32(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    if (fitsS16(a) && fitsS16(b)) {
      if (a->op == ::Op::SExt && a->imm == 16)
        a = a->args[0];
      if (b->op == ::Op::SExt && b->imm == 16)
        b = b->args[0];
      u32 ra = reg(a), rb = reg(b);
      put(mR(PMPY2R, v(i), ra, rb));
      return;
    }
    if (isC(a) || (!isC(b) && fitsU16(a) && !fitsU16(b)))
      std::swap(a, b);
    bool u16 = fitsU16(b);
    u32 ra = reg(a), bh = u16 ? 0 : newV(), bb = newV();
    if (isC(b)) {
      u64 c = (u64)b->imm & 0xffff;
      if (!u16)
        li(bh, (i64)(((u64)b->imm >> 16) & 0xffff));
      li(bb, (i64)(c | c << 16));
    } else {
      u32 rb = reg(b);
      if (!u16)
        put(mI(EXTRU, bh, rb, 16 | 16 << 8));
      MInst m = mR(DEP, bb, rb, rb);
      m.imm = 16 | 16 << 8;
      put(m);
    }
    u32 hi = newV(), lo = newV(), sh = newV();
    put(mR(PMPYU16, hi, ra, bb));
    put(mR(PMPY2, lo, ra, bb));
    u32 s = hi;
    if (!u16) {
      u32 cr = newV();
      s = newV();
      put(mR(PMPY2, cr, ra, bh));
      put(mR(ADD, s, hi, cr));
    }
    put(mI(DEPZ, sh, s, 16 | 16 << 8));
    put(mR(ADD, v(i), sh, lo));
  }

  // the Intel sequences for division and square root on f8 (and f9)
  void fseq(Inst* i, u16 op) {
    put(mov(F8, reg(i->args[0])));
    if (i->args.n > 1)
      put(mov(F9, reg(i->args[1])));
    put(mP(op));
    put(mov(v(i), F8));
  }

  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u8 p = pc(i->ty);
    switch (i->op) {
    case ::Op::FAdd: {
      if (b->op == ::Op::FNeg) {
        u32 ra = reg(a), rb = reg(b->args[0]);
        fma(FMS, v(i), ra, F1, rb, p);
      } else if (a->op == ::Op::FNeg) {
        u32 ra = reg(a->args[0]), rb = reg(b);
        fma(FMS, v(i), rb, F1, ra, p);
      } else {
        u32 ra = reg(a), rb = reg(b);
        fma(FMA, v(i), ra, F1, rb, p);
      }
      break;
    }
    case ::Op::FSub: {
      if (b->op == ::Op::FNeg) {
        u32 ra = reg(a), rb = reg(b->args[0]);
        fma(FMA, v(i), ra, F1, rb, p);
      } else {
        u32 ra = reg(a), rb = reg(b);
        fma(FMS, v(i), ra, F1, rb, p);
      }
      break;
    }
    case ::Op::FMul: {
      u32 ra = reg(a), rb = reg(b);
      fma(FMA, v(i), ra, rb, F0, p);
      break;
    }
    case ::Op::FMA: {
      Inst* c = i->args[2];
      if (c->op == ::Op::FNeg) {
        u32 ra = reg(a), rb = reg(b), rc = reg(c->args[0]);
        fma(FMS, v(i), ra, rb, rc, p);
      } else if (a->op == ::Op::FNeg) {
        u32 ra = reg(a->args[0]), rb = reg(b), rc = reg(c);
        fma(FNMA, v(i), ra, rb, rc, p);
      } else if (b->op == ::Op::FNeg) {
        u32 ra = reg(a), rb = reg(b->args[0]), rc = reg(c);
        fma(FNMA, v(i), ra, rb, rc, p);
      } else {
        u32 ra = reg(a), rb = reg(b), rc = reg(c);
        fma(FMA, v(i), ra, rb, rc, p);
      }
      break;
    }
    case ::Op::FDiv: fseq(i, i->ty == IT_F32 ? FDIVS : FDIVD); break;
    case ::Op::FSqrt: fseq(i, i->ty == IT_F32 ? FSQRTS : FSQRTD); break;
    case ::Op::FNeg: {
      u32 ra = reg(a);
      put(mR(FMERGENS, v(i), ra, ra));
      break;
    }
    case ::Op::FMin:
    case ::Op::FMax: {
      u32 ra = reg(a), rb = reg(b);
      put(mR(i->op == ::Op::FMin ? FMIN : FMAX, v(i), ra, rb));
      break;
    }
    case ::Op::FAbs: put(mR(FMERGES, v(i), F0, reg(a))); break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
      if (!folded[i->id]) {
        fcmp(i);
        MInst s = mP(SETP);
        s.nd = 1;
        s.r[0] = v(i);
        put(s);
      }
      break;
    // the integer as significand, signed ones converted, then rounded
    case ::Op::IToF: {
      u32 t = newV(RC_FP);
      put(mI(SETFSIG, t, reg(a), 0));
      if (i->sign) {
        u32 c = newV(RC_FP);
        put(mI(FCVTXF, c, t, 0));
        t = c;
      }
      fma(FMA, v(i), t, F1, F0, p);
      break;
    }
    case ::Op::FToI: {
      u32 t = newV(RC_FP);
      put(mI(i->sign ? FCVTFX : FCVTFXU, t, reg(a), 0));
      put(mI(GETFSIG, v(i), t, 0));
      break;
    }
    // registers hold any float exactly: narrowing rounds, widening is
    // fnorm.d for the f32 denormals that ldfs and setf.s leave unnormalized
    // (getf.d of those gives no double)
    case ::Op::FConv:
      fma(FMA, v(i), reg(a), F1, F0, i->ty == IT_F32 ? PC_S : PC_D);
      break;
    default: fatal("internal: bad float operation");
    }
  }

  void shift(Inst* i, u16 imm, u16 var) {
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(b)) {
      u32 s = (u32)(b->imm & 63);
      if (!s) {
        put(mov(v(i), reg(a)));
        return;
      }
      put(mI(imm, v(i), reg(a), s | (64 - s) << 8));
      return;
    }
    // counts modulo 64 like on the other targets
    u32 ra = reg(a), t = newV();
    put(mI(ANDI, t, reg(b), 63));
    put(mR(var, v(i), ra, t));
  }

  void rotate(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    bool right = i->op == ::Op::RotR;
    if (isC(b)) {
      u32 s = (u32)(b->imm & 63);
      if (!right)
        s = (64 - s) & 63;
      u32 ra = reg(a);
      if (!s) {
        put(mov(v(i), ra));
        return;
      }
      MInst m = mR(SHRP, v(i), ra, ra);
      m.imm = s;
      put(m);
      return;
    }
    // x << s | x >> (64 - s): a count of 64 shifts all bits out
    u32 ra = reg(a), s = newV(), n = newV(), l = newV(), r = newV();
    put(mI(ANDI, s, reg(b), 63));
    put(mI(SUBI, n, s, 64));
    put(mR(right ? SHRU : SHL, l, ra, s));
    put(mR(right ? SHL : SHRU, r, ra, n));
    put(mR(OR, v(i), l, r));
  }

  static bool fitsU32(Inst* x) {
    switch (x->op) {
    case ::Op::Const: return (u64)x->imm <= 0xffffffffull;
    case ::Op::ZExt: return x->imm <= 32;
    case ::Op::Load: return !isFloatTy(x->ty) && !x->sign && x->size <= 4;
    case ::Op::And:
      return (isC(x->args[0]) && (u64)x->args[0]->imm <= 0xffffffffull) ||
             (isC(x->args[1]) && (u64)x->args[1]->imm <= 0xffffffffull);
    case ::Op::ShrL: return isC(x->args[1]) && (x->args[1]->imm & 63) >= 32;
    default: return false;
    }
  }

  // the low word doubled (dep.z + or/shrp), its window at the count
  void rotate32(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    bool right = i->op == ::Op::RotR;
    u32 ra = reg(a);
    // x >> s | x << (32 - s) by extr.u and dep.z, one cycle each (the
    // multimedia unpack4.l takes 4 cycles to an integer consumer); when a
    // has multiple constant 32-bit rotates in the block, double it once so
    // each rotate is a single extr.u (fewer I-unit ops)
    if (isC(b)) {
      u32 s = (u32)(b->imm & 31);
      if (!right)
        s = (32 - s) & 31;
      if (!s) {
        put(mI(EXTRU, v(i), ra, 32 << 8));
        return;
      }
      u32 d = cached(4, ra, 0);
      if (!d) {
        u32 rots = 0;
        for (Inst* u : a->users)
          if (!u->dead && u->bb == i->bb && (u->op == ::Op::RotL || u->op == ::Op::RotR) && u->imm == 32 && u->args[0] == a && isC(u->args[1]) && (u->args[1]->imm & 31))
            rots++;
        if (rots >= 3 || (rots >= 2 && fitsU32(a))) {
          u32 w = newV();
          d = newV();
          put(mI(DEPZ, w, ra, 32 | 32 << 8));
          if (fitsU32(a))
            put(mR(OR, d, w, ra));
          else {
            MInst m = mR(SHRP, d, ra, w);
            m.imm = 32;
            put(m);
          }
          remember(4, ra, 0, d);
        }
      }
      if (d) {
        put(mI(EXTRU, v(i), d, s | 32 << 8));
        return;
      }
      u32 lo = newV(), hi = newV();
      put(mI(EXTRU, lo, ra, s | (32 - s) << 8));
      put(mI(DEPZ, hi, ra, (32 - s) | s << 8));
      put(mR(OR, v(i), lo, hi));
      return;
    }
    // the word doubled by dep.z and shrp, shifted by the count
    u32 w = newV(), t = newV();
    put(mI(DEPZ, w, ra, 32 | 32 << 8));
    MInst m = mR(SHRP, t, ra, w);
    m.imm = 32;
    put(m);
    u32 c = newV(), u = newV();
    put(mI(ANDI, c, reg(b), 31));
    if (!right) {
      u32 n = newV(), m = newV();
      put(mI(SUBI, n, c, 32));
      put(mI(ANDI, m, n, 31));
      c = m;
    }
    put(mR(SHRU, u, t, c));
    put(mI(EXTRU, v(i), u, 32 << 8));
  }

  // imm8 forms, operands commuted
  void logic(Inst* i, u16 rr, u16 ri) {
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(a))
      std::swap(a, b);
    if (isC(b) && fits8(b->imm)) {
      put(mI(ri, v(i), reg(a), b->imm));
      return;
    }
    u32 x = reg(a), y = reg(b);
    put(mR(rr, v(i), x, y));
  }

  // vectors: integer lanes in general registers, f32 pairs in float ones
  u8 cls(Inst* i) override {
    if (isVecTy(i->ty))
      return isVecFloat(i->ty) ? RC_FP : RC_INT;
    return isFloatTy(i->ty) ? RC_FP : RC_INT;
  }
  static u32 lg(u32 bytes) { return bytes == 1 ? 0 : bytes == 2 ? 1
                                                 : bytes == 4   ? 2
                                                                : 3; }
  u32 fpOnes() {
    u32 t = newV(), o = newV(RC_FP);
    li(t, 0x3f8000003f800000);
    put(mI(SETFSIG, o, t, 0));
    return o;
  }
  Vec<u8> vpSkip;
  Vec<Inst*> vpPair;

  static Inst* splitAddr(Inst* a, i64& off) {
    off = 0;
    while (a->op == ::Op::Add && isC(a->args[1])) {
      off += a->args[1]->imm;
      a = a->args[0];
    }
    return a;
  }

  // pair consecutive aligned narrowing u16->u8 (st8) and u32->u8 (st4) vector stores
  void prepare(Block* b) override {
    Inst* t = b->term();
    if (t && t->op == ::Op::CondBr && folded[t->args[0]->id] && parTree(t->args[0], t->args[0]->op, b))
      markParTree(t->args[0], t->args[0]->op);
    for (Inst* i : b->insts)
      if (!i->dead && i->op == ::Op::Select && folded[i->args[0]->id] && parTree(i->args[0], i->args[0]->op, b))
        markParTree(i->args[0], i->args[0]->op);
    vpSkip.clear();
    vpPair.clear();
    auto pairable = [](Inst* s) {
      if (s->dead || s->op != ::Op::VStore || s->size != 1 || isVecFloat(s->args[1]->ty) || !s->aux)
        return false;
      u32 lb = laneBytes(s->args[1]->ty);
      return lb == 2 || lb == 4;
    };
    bool any = false;
    for (Inst* i : b->insts)
      if (pairable(i))
        any = true;
    if (!any)
      return;
    vpSkip.resize(f.nextId);
    vpSkip.fill(0);
    vpPair.resize(f.nextId);
    vpPair.fill(nullptr);
    auto aligned2 = [&](Inst* base, i64 off, u32 al) {
      if (off & (al - 1))
        return false;
      if (base->op == ::Op::Slot)
        return f.slots[(u32)base->imm].align >= al;
      if (base->op == ::Op::Global)
        return M.globals[(u32)base->imm].align >= al;
      return false;
    };
    auto distinctObj = [](Inst* a, Inst* b) {
      return (a->op == ::Op::Slot || a->op == ::Op::Global) && (b->op == ::Op::Slot || b->op == ::Op::Global) &&
             (a->op != b->op || a->imm != b->imm);
    };
    auto vbytes = [](Inst* x) -> i64 {
      u8 ty = x->op == ::Op::VStore ? x->args[1]->ty : x->ty;
      return x->size ? (i64)((8 / laneBytes(ty)) * x->size) : 8;
    };
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* s1 = b->insts[k];
      if (!pairable(s1) || vpSkip[s1->id])
        continue;
      u32 lb = laneBytes(s1->args[1]->ty), step = 8 / lb;
      i64 o1 = 0;
      Inst* b1 = splitAddr(s1->args[0], o1);
      if (!aligned2(b1, o1, 2 * step))
        continue;
      for (u32 j = k + 1; j < b->insts.n; j++) {
        Inst* s2 = b->insts[j];
        if (s2->dead)
          continue;
        if (isCall(s2) || s2->op == ::Op::Syscall || s2->vol || s2->op == ::Op::Load || s2->op == ::Op::Store)
          break;
        if (s2->op == ::Op::VLoad) {
          i64 o2 = 0;
          Inst* b2 = splitAddr(s2->args[0], o2);
          if (b2 == b1) {
            if (o2 + vbytes(s2) > o1 && o1 + (i64)step > o2)
              break;
            continue;
          }
          if (distinctObj(b1, b2))
            continue;
          break;
        }
        if (s2->op != ::Op::VStore)
          continue;
        i64 o2 = 0;
        Inst* b2 = splitAddr(s2->args[0], o2);
        if (b2 == b1) {
          if (s2->size == 1 && !isVecFloat(s2->args[1]->ty) && laneBytes(s2->args[1]->ty) == lb && o2 == o1 + (i64)step) {
            vpSkip[s1->id] = 1;
            vpPair[s2->id] = s1;
          }
          break;
        }
        if (distinctObj(b1, b2))
          continue;
        break;
      }
    }
  }

  void vmem(MInst& m, Inst* a, u32 baseIdx) { addrMode(a, m, baseIdx, 8); }
  u32 vecZero() override { return R0; }
  u32 packU8Src(Inst* x) {
    u32 val = reg(x);
    if (x->op == ::Op::ShrL && isC(x->args[1]) && (x->args[1]->imm & 15) >= 8)
      return val;
    u32 mask = newV(), src = newV();
    li(mask, 0x00ff00ff00ff00ffll);
    put(mR(AND, src, val, mask));
    return src;
  }
  void vinst(Inst* i) {
    if (vecForm(i))
      return;
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u8 t = i->op == ::Op::VStore ? b->ty : i->ty;
    u32 k = lg(laneBytes(t));
    bool fl = isVecFloat(t);
    switch (i->op) {
    case ::Op::VUnpack: {
      u32 lb = laneBytes(i->ty), sz = i->size, part = (u32)i->imm, src = reg(a);
      auto unp = [&](u32 dst, u32 hi, u32 uk, u32 s) {
        if (!i->sign) {
          MInst u = mR(hi ? UNPACKH : UNPACKL, dst, R0, s);
          u.imm = uk;
          put(u);
        } else {
          u32 u2 = newV();
          MInst u = mR(hi ? UNPACKH : UNPACKL, u2, s, R0);
          u.imm = uk;
          put(u);
          put(mI(PSHRI, dst, u2, (8 << uk) | (uk + 1) << 8));
        }
      };
      if (sz == 1 && lb == 2) {
        unp(v(i), part & 1, 0, src);
      } else if (sz == 2 && lb == 4) {
        unp(v(i), part & 1, 1, src);
      } else {
        u32 t1 = newV();
        if (!i->sign) {
          MInst u1 = mR((part >> 1) & 1 ? UNPACKH : UNPACKL, t1, R0, src);
          u1.imm = 0;
          put(u1);
          MInst u2 = mR(part & 1 ? UNPACKH : UNPACKL, v(i), R0, t1);
          u2.imm = 1;
          put(u2);
        } else {
          u32 t2 = newV();
          MInst u1 = mR((part >> 1) & 1 ? UNPACKH : UNPACKL, t1, src, R0);
          u1.imm = 0;
          put(u1);
          MInst u2 = mR(part & 1 ? UNPACKH : UNPACKL, t2, t1, R0);
          u2.imm = 1;
          put(u2);
          put(mI(PSHRI, v(i), t2, 24 | 2 << 8));
        }
      }
      break;
    }
    case ::Op::VLoad: {
      u32 lb = laneBytes(i->ty), sz = i->size;
      if (!fl && sz && sz < lb) {
        u32 bytes = sz * (8 / lb), t = newV();
        MInst m = mI(bytes == 2 ? LD2 : LD4, t, 0, 0);
        addrMode(a, m, 1, bytes);
        m.aux |= 16;
        put(m);
        if (sz == 1 && lb == 2) {
          if (!i->sign) {
            MInst u = mR(UNPACKL, v(i), R0, t);
            u.imm = 0;
            put(u);
          } else {
            u32 u2 = newV();
            MInst u = mR(UNPACKL, u2, t, R0);
            u.imm = 0;
            put(u);
            put(mI(PSHRI, v(i), u2, 8 | 1 << 8));
          }
        } else if (sz == 2 && lb == 4) {
          if (!i->sign) {
            MInst u = mR(UNPACKL, v(i), R0, t);
            u.imm = 1;
            put(u);
          } else {
            u32 u2 = newV();
            MInst u = mR(UNPACKL, u2, t, R0);
            u.imm = 1;
            put(u);
            put(mI(PSHRI, v(i), u2, 16 | 2 << 8));
          }
        } else {
          u32 t1 = newV();
          if (!i->sign) {
            MInst u1 = mR(UNPACKL, t1, R0, t);
            u1.imm = 0;
            put(u1);
            MInst u2 = mR(UNPACKL, v(i), R0, t1);
            u2.imm = 1;
            put(u2);
          } else {
            u32 t2 = newV();
            MInst u1 = mR(UNPACKL, t1, t, R0);
            u1.imm = 0;
            put(u1);
            MInst u2 = mR(UNPACKL, t2, t1, R0);
            u2.imm = 1;
            put(u2);
            put(mI(PSHRI, v(i), t2, 24 | 2 << 8));
          }
        }
        break;
      }
      MInst m = mI(fl ? LDF8 : LD8, v(i), 0, 0);
      vmem(m, a, 1);
      m.aux |= 16;
      put(m);
      break;
    }
    case ::Op::VStore: {
      if (vpSkip.n && vpSkip[i->id])
        break;
      if (vpPair.n && vpPair[i->id]) {
        Inst* lo = vpPair[i->id];
        if (laneBytes(b->ty) == 4) {
          u32 v1 = reg(lo->args[1]), v2 = reg(b);
          u32 u1 = newV(), u2 = newV(), c = newV(), mask = newV(), cm = newV(), p = newV();
          MInst mh = mR(UNPACKH, u1, v2, v1);
          mh.imm = 2;
          put(mh);
          MInst ml = mR(UNPACKL, u2, v2, v1);
          ml.imm = 2;
          put(ml);
          put(mR(MIX2R, c, u1, u2));
          li(mask, 0x00ff00ff00ff00ffll);
          put(mR(AND, cm, c, mask));
          put(mR(PACK2USS, p, cm, R0));
          MInst st = mS(ST4, 0, p, 0);
          addrMode(lo->args[0], st, 0, 4);
          st.aux |= 16;
          put(st);
          break;
        }
        u32 slo = packU8Src(lo->args[1]), shi = packU8Src(b), p = newV();
        put(mR(PACK2USS, p, slo, shi));
        MInst st = mS(ST8, 0, p, 0);
        addrMode(lo->args[0], st, 0, 8);
        st.aux |= 16;
        put(st);
        break;
      }
      u32 lb = laneBytes(b->ty), sz = i->size;
      if (!fl && sz && sz < lb) {
        if (sz == 1 && lb == 2) {
          u32 src = packU8Src(b), p = newV();
          put(mR(PACK2USS, p, src, R0));
          MInst st = mS(ST4, 0, p, 0);
          addrMode(a, st, 0, 4);
          st.aux |= 16;
          put(st);
        } else if (sz == 2 && lb == 4) {
          u32 val = reg(b), p = newV();
          put(mI(MUX2, p, val, 0x08));
          MInst st = mS(ST4, 0, p, 0);
          addrMode(a, st, 0, 4);
          st.aux |= 16;
          put(st);
        } else {
          u32 val = reg(b), mask = newV(), m1 = newV(), m2 = newV(), p = newV();
          put(mI(MUX2, m1, val, 0x08));
          li(mask, 0x00ff00ffll);
          put(mR(AND, m2, m1, mask));
          put(mR(PACK2USS, p, m2, R0));
          MInst st = mS(ST2, 0, p, 0);
          addrMode(a, st, 0, 2);
          st.aux |= 16;
          put(st);
        }
        break;
      }
      MInst m = mS(fl ? STF8 : ST8, 0, reg(b), 0);
      vmem(m, a, 0);
      m.aux |= 16;
      put(m);
      break;
    }
    case ::Op::VSplat: {
      u32 x = reg(a);
      if (fl) {
        put(mR(FPACK, v(i), x, x));
        break;
      }
      put(mI(PSPLAT, v(i), x, k));
      break;
    }
    case ::Op::Mul: {
      u32 ra = reg(a), rb = reg(b);
      auto vecFitsS16 = [](Inst* x) {
        switch (x->op) {
        case ::Op::VSplat: return fitsS16(x->args[0]);
        case ::Op::VLoad: return !isVecFloat(x->ty) && (x->size == 1 || (x->size == 2 && x->sign));
        case ::Op::VUnpack: return x->size == 1 || (x->size == 2 && x->sign);
        case ::Op::And:
          return (x->args[0]->op == ::Op::VSplat && isC(x->args[0]->args[0]) && (u64)x->args[0]->args[0]->imm <= 0x7fff) ||
                 (x->args[1]->op == ::Op::VSplat && isC(x->args[1]->args[0]) && (u64)x->args[1]->args[0]->imm <= 0x7fff);
        case ::Op::ShrL: return isC(x->args[1]) && (x->args[1]->imm & 31) >= 17;
        case ::Op::ShrA: return isC(x->args[1]) && (x->args[1]->imm & 31) >= 16;
        default: return false;
        }
      };
      if (vecFitsS16(a) && vecFitsS16(b)) {
        put(mR(PMPY2R, v(i), ra, rb));
        break;
      }
      // word lanes: the low product's halves, the cross products of the
      // halves swapped, their sum into the high half by mix2.r
      u32 bs = newV(), lo = newV(), hi = newV(), cr = newV(), cd = newV(), s = newV(), t = newV();
      put(mI(MUX2, bs, rb, 0xb1));
      put(mR(PMPY2, lo, ra, rb));
      put(mR(PMPYU16, hi, ra, rb));
      put(mR(PMPY2, cr, ra, bs));
      put(mI(PSHRUI, cd, cr, 16 | 2 << 8));
      MInst m1 = mR(PADD, s, hi, cr);
      m1.imm = 1;
      put(m1);
      MInst m2 = mR(PADD, t, s, cd);
      m2.imm = 1;
      put(m2);
      put(mR(MIX2R, v(i), t, lo));
      break;
    }
    case ::Op::FAdd:
    case ::Op::FSub: {
      u32 ra = reg(a), rb = reg(b), o = fpOnes();
      MInst m = mR(i->op == ::Op::FAdd ? FPMA : FPMS, v(i), ra, o);
      m.nu = 3;
      m.r[3] = rb;
      put(m);
      break;
    }
    case ::Op::FMul: {
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(FPMA, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = F0;
      put(m);
      break;
    }
    default: fatal("internal: no IA-64 form of vector '%s'", opName(i->op));
    }
  }

  // dep of y's low bits (fields of up to 16 bits), a field of y elsewhere
  // extracted first (extr.u)
  bool hasInsert() override { return true; }
  bool insertOk(const Insert& r) override { return r.bits == 64 && r.y && r.width <= 16; }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VStore) {
      vinst(i);
      return;
    }
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    if (const Insert* r = insertAt(i)) {
      u32 s = reg(r->y);
      if (r->off) {
        u32 t = newV();
        put(mI(EXTRU, t, s, r->off | r->width << 8));
        s = t;
      }
      MInst m = mR(DEP, v(i), s, reg(r->x));
      m.imm = r->lsb | r->width << 8;
      put(m);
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
        put(mov(v(i), argReg(l, false)));
        break;
      }
      MInst m = mI(stackOp(i->ty, true), v(i), SP, 16 + l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: put(mov(v(i), retReg(callSig(i->args[0]).rets[(u32)i->imm]))); break;
    case ::Op::Sp: put(mov(v(i), SP)); break;
    case ::Op::Bsp: {
      MInst m = mP(BSP);
      m.nd = 1;
      m.r[0] = v(i);
      put(m);
      break;
    }
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv:
    case ::Op::FNeg:
    case ::Op::FSqrt:
    case ::Op::FAbs:
    case ::Op::FMA:
    case ::Op::FMin:
    case ::Op::FMax:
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
      if (isFloatTy(i->ty))
        put(mI(i->ty == IT_F32 ? SETFS : SETFD, v(i), reg(a), 0));
      else
        put(mI(a->ty == IT_F32 ? GETFS : GETFD, v(i), reg(a), 0));
      break;
    case ::Op::Add: {
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && fits14(b->imm)) {
        put(mI(ADDS, v(i), reg(a), b->imm));
        break;
      }
      // (x << 1..4) + y
      for (u32 k = 0; k < 2; k++) {
        Inst *x = k ? b : a, *y = k ? a : b;
        if (x->op == ::Op::Shl && isC(x->args[1]) && x->args[1]->imm >= 1 && x->args[1]->imm <= 4 && realUsers(x) == 1 && x->bb == i->bb) {
          u32 rx = reg(x->args[0]), ry = reg(y);
          MInst m = mR(SHLADD, v(i), rx, ry);
          m.imm = x->args[1]->imm;
          put(m);
          return;
        }
      }
      u32 ra = reg(a), rb = reg(b);
      put(mR(ADD, v(i), ra, rb));
      break;
    }
    case ::Op::Sub:
      if (isC(b) && fits14(-b->imm)) {
        put(mI(ADDS, v(i), reg(a), -b->imm));
        break;
      }
      if (isC(a) && fits8(a->imm)) {
        put(mI(SUBI, v(i), reg(b), a->imm));
        break;
      }
      {
        u32 ra = reg(a), rb = reg(b);
        put(mR(SUB, v(i), ra, rb));
      }
      break;
    case ::Op::Mul:
      if (i->lowBits && i->lowBits <= 32)
        mul32(i);
      else
        mul(i, XMAL);
      break;
    // only in the division helpers
    case ::Op::DivS:
    case ::Op::DivU:
    case ::Op::RemS:
    case ::Op::RemU: {
      static const u16 ops[] = {IDIVS, IDIVU, IREMS, IREMU};
      u32 ra = reg(a), rb = reg(b);
      put(mR(ops[(int)i->op - (int)::Op::DivS], v(i), ra, rb));
      break;
    }
    case ::Op::MulHU: mul(i, XMAHU); break;
    case ::Op::And: {
      if (folded[i->id])
        break;
      // x & ~y
      for (u32 k = 0; k < 2; k++) {
        Inst *x = k ? b : a, *y = k ? a : b;
        if (y->op == ::Op::Not && !isC(x)) {
          u32 rx = reg(x), ry = reg(y->args[0]);
          put(mR(ANDCM, v(i), rx, ry));
          return;
        }
      }
      logic(i, AND, ANDI);
      break;
    }
    case ::Op::Or:
      if (folded[i->id])
        break;
      logic(i, OR, ORI);
      break;
    case ::Op::Xor: logic(i, XOR, XORI); break;
    case ::Op::Shl:
      if (isC(b)) {
        u32 s = (u32)(b->imm & 63);
        if (!s) {
          put(mov(v(i), reg(a)));
          break;
        }
        // by 1-4 on the six A-units (shladd with r0) instead of the two I-units
        if (s <= 4) {
          MInst m = mR(SHLADD, v(i), reg(a), R0);
          m.imm = s;
          put(m);
          break;
        }
        put(mI(DEPZ, v(i), reg(a), s | (64 - s) << 8));
        break;
      }
      shift(i, DEPZ, SHL);
      break;
    case ::Op::ShrL: shift(i, EXTRU, SHRU); break;
    case ::Op::ShrA: shift(i, EXTR, SHR); break;
    case ::Op::RotL:
    case ::Op::RotR:
      if (i->imm == 32) {
        rotate32(i);
        break;
      }
      rotate(i);
      break;
    case ::Op::Neg: put(mR(SUB, v(i), R0, reg(a))); break;
    case ::Op::Not: put(mI(XORI, v(i), reg(a), -1)); break;
    case ::Op::Bswap: {
      u32 bits = (u32)i->imm;
      if (bits == 64) {
        put(mI(MUX1REV, v(i), reg(a), 0));
        break;
      }
      u32 t = newV();
      put(mI(MUX1REV, t, reg(a), 0));
      put(mI(EXTRU, v(i), t, (64 - bits) | bits << 8));
      break;
    }
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id]) {
        cmp(i);
        MInst m = mP(SETP);
        m.nd = 1;
        m.r[0] = v(i);
        put(m);
      }
      break;
    // predicated moves on the condition, recomputed by each select
    case ::Op::Select: {
      u32 rx = reg(b), ry = reg(i->args[2]);
      cond(a);
      put(mR(SEL, v(i), rx, ry));
      break;
    }
    case ::Op::SExt: put(mI(EXTR, v(i), reg(a), i->imm << 8)); break;
    case ::Op::ZExt: put(mI(EXTRU, v(i), reg(a), i->imm << 8)); break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Prefetch: {
      MInst m = mP(LFETCH);
      m.nu = 1;
      m.r[0] = reg(a);
      m.imm = i->imm;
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
    case ::Op::CountSet: {
      MInst m = mP(MOVTLC);
      m.nu = 1;
      m.r[0] = reg(a);
      put(m);
      break;
    }
    case ::Op::CountBr: {
      MInst c = mP(CLOOP);
      c.sym = i->tgt[0]->id;
      put(c);
      MInst j = mP(P_J);
      j.sym = i->tgt[1]->id;
      put(j);
      break;
    }
    case ::Op::Ret: stdRet(i, P_RET); break;
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  void entry() override { stdEntry(P_ENTRY); }
};

}  // namespace

void IA64::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, pic || object);
  s.run();
}

}  // namespace ia64
