// rivr - SuperH SH-4 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sh4.h"
#include "codegen/isel.h"

namespace sh4 {

namespace {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out, SH4& t) : ISel(m, fn, out) { tgt = &t; }

  Vec<u8> argDone;  // by instruction: a register parameter copied at the entry
  Vec<u32> dotQ;    // by VDot: the quad of its fipr, which its one FAdd reads

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : isFP(r); }
  MInst mov(u32 d, u32 s, bool single) {
    MInst m = mI(P_MV, d, s, 0);
    if (fp(d)) {
      m.op = P_FMV;
      m.imm = single || isFO(d) || isFO(s);
    }
    return m;
  }
  void li(u32 d, i64 v) {
    MInst m = mI(P_LI, d, 0, (i32)(u32)v);
    m.nu = 0;
    put(m);
  }
  void fconst(u32 d, Inst* c) {
    bool single = c->ty == IT_F32;
    MInst m = mI(P_FLI, d, 0, single ? (i64)(u32)c->imm : c->imm);
    m.nu = 0;
    m.aux = single;
    put(m);
  }
  void fbits(u32 d, u64 bits) {
    MInst m = mI(P_FLI, d, 0, (i64)bits);
    m.nu = 0;
    put(m);
  }

  u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      u32 t = newV();
      li(t, i->imm);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      put(mI(P_MV, t, SP, 0));
      MInst m = m2i(ADDI, t, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      u32 t = newV();
      MInst m = mP(i->op == ::Op::Func ? P_LAF : P_LA);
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
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a))
      li(dst, a->imm);
    else
      put(mov(dst, reg(a), a->ty == IT_F32));
  }

  // d = a op b in two-address form: a copy of a, then the operation; of a
  // commutative one, the operand that dies here is copied
  void two(u16 op, Inst* i, Inst* a, Inst* b, bool commut, i64 imm = 0) {
    if (commut && realUsers(b) == 1 && b->bb == i->bb && (realUsers(a) > 1 || a->bb != i->bb))
      std::swap(a, b);
    u32 rb = reg(b);
    copyTo(v(i), a);
    MInst m = m2(op, v(i), rb);
    m.imm = imm;
    put(m);
  }
  // clrt and addc or subc setting T for the AddC or SubC after them (kept
  // though nothing else reads them)
  void carry(u16 op, Inst* i, Inst* a, Inst* b) {
    MInst c = mP(CLRT);
    c.flags |= MF_VOL;
    put(c);
    two(op, i, a, b, op == ADDC);
    cb->insts.back().flags |= MF_VOL;
  }
  void twoImm(u16 op, Inst* i, Inst* a, i64 imm) {
    copyTo(v(i), a);
    put(m2i(op, v(i), imm));
  }

  // --- compares set T; the sense is 1 when T holds for c, 0 when !T does ---
  u32 cmp(Inst* c) {
    u8 cc;
    if (flagsHold(c, cc))
      return cc;
    Inst *a = c->args[0], *b = c->args[1];
    if (isFCmp(c->op)) {
      u32 dbl = a->ty == IT_F64, ra = reg(a), rb = reg(b);
      MInst m = mC(FCMPEQ, ra, rb);
      m.imm = dbl;
      u32 sense = 1;
      switch (c->op) {
      case ::Op::FEq: break;
      case ::Op::FNe: sense = 0; break;
      case ::Op::FLt:
        m.op = FCMPGT;
        m.r[0] = rb;
        m.r[1] = ra;
        break;
      default: m.op = FCMPLE; break;
      }
      put(m);
      flagsSet(c, (u8)sense);
      return sense;
    }
    bool za = isC(a) && !a->imm, zb = isC(b) && !b->imm;
    auto one = [&](u16 op, Inst* x) {
      MInst m = mP(op);
      m.nu = 1;
      m.r[0] = reg(x);
      if (op == TST) {
        m.nu = 2;
        m.r[1] = m.r[0];
      }
      put(m);
    };
    auto both = [&](u16 op, Inst* x, Inst* y) {
      u32 rx = reg(x), ry = reg(y);
      put(mC(op, rx, ry));
    };
    u32 sense = 1;
    switch (c->op) {
    case ::Op::Eq:
    case ::Op::Ne: {
      sense = c->op == ::Op::Eq;
      if (za)
        std::swap(a, b), std::swap(za, zb);
      if (zb) {
        one(TST, a);
        break;
      }
      if (isC(a) && !isC(b))
        std::swap(a, b);
      if (isC(b) && fits8(b->imm)) {
        MInst m = mP(CMPEQI);
        m.nu = 1;
        m.r[0] = reg(a);
        m.imm = b->imm;
        put(m);
        break;
      }
      both(CMPEQ, a, b);
      break;
    }
    // a < b is b > a; against zero cmp/pz and cmp/pl
    case ::Op::LtS:
      if (zb) {
        one(CMPPZ, a);
        sense = 0;
      } else if (za) {
        one(CMPPL, b);
      } else {
        both(CMPGT, b, a);
      }
      break;
    case ::Op::LeS:
      if (zb) {
        one(CMPPL, a);
        sense = 0;
      } else if (za) {
        one(CMPPZ, b);
      } else {
        both(CMPGE, b, a);
      }
      break;
    case ::Op::LtU: both(CMPHI, b, a); break;
    case ::Op::LeU: both(CMPHS, b, a); break;
    default: fatal("internal: bad compare");
    }
    flagsSet(c, (u8)sense);
    return sense;
  }
  // the condition value c into T: c when folded, else c != 0 as !T
  u32 test(Inst* c) {
    u8 cc;
    if (flagsHold(c, cc))
      return cc;
    if (folded[c->id])
      return cmp(c);
    u32 r = reg(c);
    put(mC(TST, r, r));
    return 0;
  }
  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }
  bool foldsSelect(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }
  void setT(Inst* i) {
    u32 sense = cmp(i);
    MInst s = mP(MOVT);
    s.nd = 1;
    s.r[0] = v(i);
    s.imm = !sense;
    put(s);
  }

  // --- memory: @Rn, @(disp,Rn) of words, @(r0,Rn) with an index or
  // other displacements in r0 ---
  bool dispOk(i64 d) override { return d >= INT32_MIN && d <= INT32_MAX; }
  void addrMode(Inst* a, MInst& m, u32 bi, u32 size) {
    Addr r = address(a, size);
    if (r.slot >= 0) {
      m.r[bi] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
      m.imm = r.disp;
      return;
    }
    m.r[bi] = reg(r.base);
    m.imm = r.disp;
    if (!r.index)
      return;
    u32 k = m.nd + m.nu++;
    m.r[k] = reg(r.index);
    m.base = (u8)bi;
    m.index = (u8)k;
  }
  // mov.l @rm+, rn and mov.l rm, @-rn (fmov.s alike, doubles in two)
  bool updateForm(MInst& m, Inst* i, bool store) {
    Update up = update(i);
    if (!up.u)
      return false;
    updateRegs(m, up, store);
    m.imm = up.c;
    m.aux = AUX_UPD;
    return true;
  }
  void load(Inst* i) {
    MInst m = mI(LDL, v(i), 0, 0);
    if (isFloatTy(i->ty))
      m.op = i->size == 4 ? FLDS : FLDD;
    else if (i->size == 1)
      m.op = i->sign ? LDB : LDUB;
    else if (i->size == 2)
      m.op = i->sign ? LDW : LDUW;
    if (!updateForm(m, i, false))
      addrMode(i->args[0], m, 1, i->size);
    put(m);
  }
  void store(Inst* i) {
    Inst* x = i->args[1];
    MInst m = mS(STL, 0, reg(x), 0);
    if (isFloatTy(x->ty))
      m.op = i->size == 4 ? FSTS : FSTD;
    else if (i->size == 1)
      m.op = STB;
    else if (i->size == 2)
      m.op = STW;
    if (!updateForm(m, i, true))
      addrMode(i->args[0], m, 0, i->size);
    put(m);
  }

  // --- calls: ArgLoc.reg is the register number (r2, r4-r7, fr0-fr11) ---
  static u32 argReg(const ArgLoc& l, bool single) {
    if (!l.fp)
      return l.reg;
    return single || l.single ? regOfFR(l.reg) : D0 + l.reg / 2;
  }
  static u32 argBit(const ArgLoc& l) { return l.fp ? frBit(l.reg) : 1u << l.reg; }
  static u16 stackOp(u8 ty, bool load) {
    return ty == IT_F32 ? (load ? FLDS : FSTS) : ty == IT_F64 ? (load ? FLDD : FSTD)
                                             : load           ? LDL
                                                              : STL;
  }
  // register arguments by register: a single reloaded into fr2k loads the
  // pair, before fr2k+1 takes its own
  static u32 order(const ArgLoc& l) { return l.fp ? 16 + l.reg : l.reg; }

  void call(Inst* i) {
    const CallSig& g = callSig(i);
    u32 first = i->op == ::Op::CallInd ? 1 : 0, tgt = first ? reg(i->args[0]) : 0;
    Vec<u32> av;
    for (u32 k = first; k < i->args.n; k++)
      av.push(reg(i->args[k]));
    const Vec<ArgLoc>& al = g.locs;
    if (g.argStack > mf.outArgs)
      mf.outArgs = g.argStack;
    for (u32 k = 0; k < av.n; k++)
      if (al[k].stack)
        put(mS(stackOp(i->args[k + first]->ty, false), SP, av[k], al[k].off));
    MInst c = mP(first ? P_CALLR : P_CALL);
    Vec<u32> regs;
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack)
        regs.push(k);
    msort(regs, [&](u32 x, u32 y) { return order(al[x]) < order(al[y]); });
    for (u32 k : regs) {
      bool single = i->args[k + first]->ty == IT_F32;
      put(mov(argReg(al[k], single), av[k], single));
      c.aux |= argBit(al[k]);
    }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    // the results at once: r0 first (later copies may take r0 as a
    // temporary), r1, then the floats
    Vec<Inst*> rs;
    if (i->ty != IT_VOID && realUsers(i))
      rs.push(i);
    for (Inst* u : i->users)
      if (u->op == ::Op::CallRes)
        rs.push(u);
    auto piece = [&](Inst* x) { return x == i ? 0u : (u32)x->imm; };
    msort(rs, [&](Inst* x, Inst* y) { return order(g.rets[piece(x)]) < order(g.rets[piece(y)]); });
    for (Inst* x : rs) {
      bool single = x->ty == IT_F32;
      put(mov(v(x), argReg(g.rets[piece(x)], single), single));
    }
  }

  bool tailOk(Inst*) override { return true; }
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
    Vec<u32> regs;
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack)
        regs.push(k);
    msort(regs, [&](u32 x, u32 y) { return order(al[x]) < order(al[y]); });
    for (u32 k : regs) {
      bool single = i->args[k]->ty == IT_F32;
      put(mov(argReg(al[k], single), av[k], single));
      c.aux |= argBit(al[k]);
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  // r0 last, the copies before may take it as a temporary
  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    if (av.n > countof(sysRegs) + 1)
      fatal("system call with more than six arguments");
    for (u32 k = av.n; k-- > 1;)
      if (sysRegs[k - 1] != R0)
        put(mov(sysRegs[k - 1], av[k], false));
    put(mov(R3, av[0], false));
    if (av.n > 5)
      put(mov(R0, av[5], false));
    MInst c = mP(TRAPA);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mov(v(i), R0, false));
  }

  void branch(Inst* t) {
    MInst b = mP(BCC);
    b.imm = test(t->args[0]);
    b.sym = t->tgt[0]->id;
    put(b);
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // the table holds the targets' offsets from its start
  void jumpTable(Inst* i) {
    u32 t = newV(), s = newV(), e = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = 1;
    l.r[0] = t;
    l.sym = table(i->bb);
    put(l);
    copyTo(s, i->args[0]);
    put(m2i(SHLI, s, 2));
    MInst ld = mR(LDL, e, t, s);
    ld.base = 1;
    ld.index = 2;
    put(ld);
    put(mR(ADD, q, t, e));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }

  bool dot(Inst* x) { return x->op == ::Op::VDot && x->id < dotQ.n && dotQ[x->id]; }
  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 dbl = a->ty == IT_F64;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {FADD, FSUB, FMUL, FDIV};
      bool commut = i->op == ::Op::FAdd || i->op == ::Op::FMul;
      if (i->op == ::Op::FAdd && (dot(a) || dot(b))) {
        if (dot(a))
          std::swap(a, b);
        if (dot(a)) {
          put(mI(VEXT, v(a), dotQ[a->id], 0));
          dotQ[a->id] = 0;
        }
        copyTo(v(i), a);
        put(m2(FADDV, v(i), dotQ[b->id]));
        break;
      }
      if (commut && realUsers(b) == 1 && b->bb == i->bb && (realUsers(a) > 1 || a->bb != i->bb))
        std::swap(a, b);
      u32 rb = reg(b);
      copyTo(v(i), a);
      MInst m = m2(ops[(u32)i->op - (u32)::Op::FAdd], v(i), rb);
      m.imm = dbl;
      put(m);
      break;
    }
    // fmac fr0, frm, frn: the multiplicand that dies here goes to fr0
    case ::Op::FMA: {
      Inst *y = i->args[1], *c = i->args[2];
      if (realUsers(a) > 1 && realUsers(y) == 1)
        std::swap(a, y);
      u32 ra = reg(a), ry = reg(y);
      copyTo(v(i), c);
      put(mov(D0, ra, true));
      MInst m = mR(FMAC, v(i), v(i), D0);
      m.nu = 3;
      m.r[3] = ry;
      put(m);
      break;
    }
    case ::Op::FNeg:
    case ::Op::FAbs:
    case ::Op::FSqrt:
      copyTo(v(i), a);
      put(m2i(i->op == ::Op::FNeg ? FNEG : i->op == ::Op::FAbs ? FABS
                                                               : FSQRT,
              v(i), dbl));
      break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
      if (!folded[i->id])
        setT(i);
      break;
    // in double precision: words convert exactly, unsigned ones add 2^32
    // where negative; a single is the double rounded once
    case ::Op::IToF: {
      u32 ra = reg(a), d = i->ty == IT_F64 ? v(i) : newV(RC_FP);
      put(mI(FLOAT, d, ra, 0));
      if (!i->sign) {
        u32 c = newV(RC_FP);
        fbits(c, 0x41f0000000000000ull);
        MInst m = m2(FADDU, d, c);
        m.nu = 3;
        m.r[3] = ra;
        put(m);
      }
      if (i->ty == IT_F32)
        put(mI(FCNVDS, v(i), d, 0));
      break;
    }
    // signed words (unsigned ones are a helper), truncated in double
    // precision: a single converts exactly
    case ::Op::FToI: {
      u32 ra = reg(a);
      if (!dbl) {
        u32 t = newV(RC_FP);
        put(mI(FCNVSD, t, ra, 0));
        ra = t;
      }
      put(mI(FTRC, v(i), ra, 0));
      break;
    }
    case ::Op::FConv:
      if (i->ty == a->ty)
        put(mov(v(i), reg(a), !dbl));
      else
        put(mI(i->ty == IT_F64 ? FCNVSD : FCNVDS, v(i), reg(a), 0));
      break;
    default: fatal("internal: bad float operation");
    }
  }

  void shift(Inst* i) {
    static const u16 ri[] = {SHLI, SHRLI, SHRAI}, rr[] = {SHL, SHRL, SHRA};
    u32 k = (u32)i->op - (u32)::Op::Shl;
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(b)) {
      u32 s = (u32)b->imm & 31;
      if (!s) {
        copyTo(v(i), a);
        return;
      }
      twoImm(ri[k], i, a, s);
      return;
    }
    // shld and shad take the count's sign as the direction: a count not
    // known below 32 is masked
    bool below = (b->zeroAbove && b->zeroAbove <= 5) || (b->op == ::Op::And && isC(b->args[1]) && (u64)b->args[1]->imm < 32);
    two(rr[k], i, a, b, false, below);
  }

  void inst(Inst* i) override {
    // the quads load, store, splat and take inner products only
    if (isVecTy(i->ty) && i->op != ::Op::VLoad && i->op != ::Op::VSplat)
      fatal("internal: '%s' of a vector on this target", opName(i->op));
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    switch (i->op) {
    case ::Op::Const:
    case ::Op::Slot:
    case ::Op::Global:
    case ::Op::Func: break;
    case ::Op::Arg: {
      if (argDone[i->id])
        break;
      const ArgLoc& l = paramLoc(i);
      MInst m = mI(stackOp(i->ty, true), v(i), SP, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: break;  // copied at the call
    case ::Op::Sp: put(mov(v(i), SP, false)); break;
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv:
    case ::Op::FNeg:
    case ::Op::FSqrt:
    case ::Op::FAbs:
    case ::Op::FMA:
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
    case ::Op::IToF:
    case ::Op::FToI:
    case ::Op::FConv:
      fop(i);
      break;
    case ::Op::Bitcast: put(mI(isFloatTy(i->ty) ? FMOVSR : FMOVRS, v(i), reg(a), 0)); break;
    case ::Op::Add:
      if (isC(a))
        std::swap(a, b);
      if (carryUser(i))
        carry(ADDC, i, a, b);
      else if (isC(b))
        twoImm(ADDI, i, a, (i32)(u32)b->imm);
      else
        two(ADD, i, a, b, true);
      break;
    case ::Op::Sub:
      if (carryUser(i))
        carry(SUBC, i, a, b);
      else if (isC(b))
        twoImm(ADDI, i, a, (i32)(u32)-b->imm);
      else
        two(SUB, i, a, b, false);
      break;
    case ::Op::AddC: two(ADDC, i, a, b, true); break;
    case ::Op::SubC: two(SUBC, i, a, b, false); break;
    case ::Op::Mul: {
      if (isC(a))
        std::swap(a, b);
      u32 c = isC(b) ? (u32)b->imm : 0;
      if (c > 1 && !(c & (c - 1))) {
        u32 s = 0;
        while ((1u << s) != c)
          s++;
        twoImm(SHLI, i, a, s);
        break;
      }
      u32 ra = reg(a), rb = reg(b);
      put(mR(MUL, v(i), ra, rb));
      break;
    }
    case ::Op::MulHU: {
      u32 ra = reg(a), rb = reg(b);
      put(mR(MULHU, v(i), ra, rb));
      break;
    }
    case ::Op::And: {
      if (isC(a))
        std::swap(a, b);
      u32 c = isC(b) ? (u32)b->imm : 0;
      if (isC(b) && c == 0xff) {
        put(mI(EXTUB, v(i), reg(a), 0));
        break;
      }
      if (isC(b) && c == 0xffff) {
        put(mI(EXTUW, v(i), reg(a), 0));
        break;
      }
      if (isC(b) && c <= 0xff) {
        put(mI(ANDI, v(i), reg(a), c));
        break;
      }
      two(AND, i, a, b, true);
      break;
    }
    case ::Op::Or:
    case ::Op::Xor: {
      if (isC(a))
        std::swap(a, b);
      bool o = i->op == ::Op::Or;
      if (isC(b) && (u32)b->imm <= 0xff) {
        put(mI(o ? ORI : XORI, v(i), reg(a), (u32)b->imm));
        break;
      }
      two(o ? OR : XOR, i, a, b, true);
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: shift(i); break;
    case ::Op::Neg: put(mI(NEG, v(i), reg(a), 0)); break;
    case ::Op::Not: put(mI(NOT, v(i), reg(a), 0)); break;
    // swap.b exchanges the low bytes, swap.w the halves
    case ::Op::Bswap: {
      u32 ra = reg(a);
      put(mI(SWAPB, v(i), ra, 0));
      if (i->imm == 16)
        put(mI(EXTUW, v(i), v(i), 0));
      else {
        put(mI(SWAPW, v(i), v(i), 0));
        put(mI(SWAPB, v(i), v(i), 0));
      }
      break;
    }
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id])
        setT(i);
      break;
    // a move skipped by bt or bf after the condition's compare
    case ::Op::Select: {
      bool f = isFloatTy(i->ty);
      u32 rx = reg(b), ry = reg(i->args[2]);
      u32 s = test(a);
      MInst m = mR(f ? FSEL : SEL, v(i), rx, ry);
      m.imm = s | (i->ty == IT_F64 ? 2 : 0);
      put(m);
      break;
    }
    case ::Op::SExt:
    case ::Op::ZExt: {
      bool s = i->op == ::Op::SExt;
      u32 w = (u32)i->imm;
      if (w >= 32)
        copyTo(v(i), a);
      else if (w == 8)
        put(mI(s ? EXTSB : EXTUB, v(i), reg(a), 0));
      else if (w == 16)
        put(mI(s ? EXTSW : EXTUW, v(i), reg(a), 0));
      else if (s) {
        twoImm(SHLI, i, a, 32 - w);
        put(m2i(SHRAI, v(i), 32 - w));
      } else if (w < 8)
        put(mI(ANDI, v(i), reg(a), (1u << w) - 1));
      else {
        u32 m = newV(), ra = reg(a);
        li(m, (i64)((1u << w) - 1));
        put(mR(AND, v(i), ra, m));
      }
      break;
    }
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::VLoad: {
      MInst m = mI(VLD, v(i), 0, 0);
      if (!updateForm(m, i, false))
        addrMode(i->args[0], m, 1, i->size);
      put(m);
      break;
    }
    case ::Op::VStore: {
      MInst m = mS(VST, 0, reg(i->args[1]), 0);
      if (!updateForm(m, i, true))
        addrMode(i->args[0], m, 0, i->size);
      put(m);
      break;
    }
    case ::Op::VSplat: put(mI(VSPLAT, v(i), reg(a), 0)); break;
    // fipr FVm, FVn puts the inner product into lane 3 of FVn: a copy of the
    // operand that dies here, read by its one FAdd onto a scalar or moved out
    case ::Op::VDot: {
      Inst* b = i->args[1];
      if (realUsers(a) > 1 && realUsers(b) == 1)
        std::swap(a, b);
      u32 q = newV(RC_VEC), rb = reg(b);
      put(mI(VMV, q, reg(a), 0));
      put(mR(FIPR, q, q, rb));
      Inst* u = nullptr;
      for (Inst* x : i->users)
        if (x->op != ::Op::DbgValue)
          u = x;
      if (realUsers(i) == 1 && u->op == ::Op::FAdd && u->bb == i->bb) {
        dotQ[i->id] = q;
        break;
      }
      put(mI(VEXT, v(i), q, 0));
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
      // the floats first, r0 last: loading another may take r0
      MInst r = mP(P_RET);
      Vec<u32> ks;
      for (u32 k = 0; k < i->args.n; k++)
        ks.push(k);
      msort(ks, [&](u32 x, u32 y) { return order(f.abi.rets[x]) > order(f.abi.rets[y]); });
      for (u32 k : ks) {
        const ArgLoc& l = f.abi.rets[k];
        copyTo(argReg(l, i->args[k]->ty == IT_F32), i->args[k]);
        r.aux |= argBit(l);
      }
      put(r);
      break;
    }
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  // the register parameters copied at once, before any instruction that
  // may take the spill scratch registers
  void entry() override {
    MInst e = mP(P_ENTRY);
    for (ArgLoc& l : f.abi.locs)
      if (!l.stack)
        e.aux |= argBit(l);
    put(e);
    argDone.resize(f.nextId);
    dotQ.resize(f.nextId);
    dotQ.fill(0);
    argDone.fill(0);
    for (Inst* i : f.blocks[0]->insts) {
      if (i->op != ::Op::Arg || i->dead)
        continue;
      const ArgLoc& l = paramLoc(i);
      if (l.stack)
        continue;
      bool single = i->ty == IT_F32;
      put(mov(v(i), argReg(l, single), single));
      argDone[i->id] = 1;
    }
  }
};

}  // namespace

void SH4::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  // fr0 is fmac's fixed operand: functions with them allocate dr0 last
  bool fma = false;
  for (Block* b : f.blocks)
    for (Inst* i : b->insts)
      fma |= !i->dead && i->op == ::Op::FMA;
  if (fma) {
    for (u32 r : ri.order[RC_FP])
      if (r != D0)
        mf.order[RC_FP].push(r);
    mf.order[RC_FP].push(D0);
  }
  Sel s(m, f, mf, *this);
  s.run();
}

}  // namespace sh4
