// rivr - Analog Devices Blackfin instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bfin.h"
#include "codegen/isel.h"

namespace bfin {

static bool fits7(i64 v) { return v >= -64 && v <= 63; }
static bool fits16(i64 v) { return v >= -32768 && v <= 32767; }

namespace {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out) : ISel(m, fn, out) {}

  Vec<u8> inP;  // by instruction id: value lives in RC_ADDR (P0-P5)

  u8 cls(Inst* i) override {
    if (isVecTy(i->ty))
      return RC_INT;
    return i->id < inP.n && inP[i->id] ? RC_ADDR : RC_INT;
  }
  u8 rc(u32 r) const { return isVreg(r) ? mf.vregClass(r) : isP(r) ? (u8)RC_ADDR
                                                                   : (u8)RC_INT; }
  bool dispOk(i64 d) override { return fits16(d); }

  // Classify values that naturally live in pointer registers P0-P5:
  // slots, globals, functions, bases of memory accesses, indirect call targets,
  // and what they are computed from: phi webs and the sums and differences
  // feeding them. A pointer register read after a move from a data register
  // stalls four cycles (EE-197, register move latencies).
  static bool canP(Inst* x) {
    if (x->ty != IT_W)
      return false;
    switch (x->op) {
    case ::Op::Slot:
    case ::Op::Global:
    case ::Op::Func:
    case ::Op::Add:
    case ::Op::Sub:
    case ::Op::Phi:
    case ::Op::Arg:
    case ::Op::Call:
    case ::Op::CallInd:
    case ::Op::CallRes: return true;
    case ::Op::Load: return x->size == 4;
    default: return false;
    }
  }

  void classify() {
    u32 n = f.nextId;
    inP.resize(n);
    inP.fill(0);
    Vec<u8> want;
    want.resize(n);
    want.fill(0);
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->op == ::Op::Load || i->op == ::Op::Store) {
          Addr r = address(i->args[0], i->size);
          if (r.base)
            want[r.base->id] = 1;
        } else if (i->op == ::Op::CallInd) {
          want[i->args[0]->id] = 1;
        } else if (i->op == ::Op::Slot || i->op == ::Op::Global || i->op == ::Op::Func) {
          want[i->id] = 1;
        }
      }
    // Propagate through Phis whose inputs are all P-capable or constants
    for (bool again = true; again;) {
      again = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts) {
          if (!canP(i))
            continue;
          if (want[i->id] && !inP[i->id]) {
            inP[i->id] = 1;
            again = true;
          }
          if ((i->op == ::Op::Phi || i->op == ::Op::Add || i->op == ::Op::Sub) && inP[i->id]) {
            for (Inst* a : i->args)
              if (canP(a) && !inP[a->id]) {
                inP[a->id] = 1;
                again = true;
              }
          }
        }
    }
  }

  u32 toR(Inst* x) {
    if (isC(x)) {
      u32 d = newV(RC_INT);
      put(mLI(d, (i32)x->imm));
      return d;
    }
    u32 r = v(x);
    if (rc(r) == RC_INT)
      return r;
    u32 d = newV(RC_INT);
    put(mMV(d, r));
    return d;
  }

  u32 toP(Inst* x) {
    if (isC(x)) {
      u32 d = newV(RC_ADDR);
      put(mLI(d, (i32)x->imm));
      return d;
    }
    u32 r = v(x);
    if (rc(r) == RC_ADDR)
      return r;
    u32 d = newV(RC_ADDR);
    put(mMV(d, r));
    return d;
  }

  void copyTo(u32 dst, Inst* x) override {
    if (isC(x)) {
      put(mLI(dst, (i32)x->imm));
      return;
    }
    put(mMV(dst, v(x)));
  }

  bool foldsSelect(Inst* c) override { return isCmp(c->op); }

  void entry() override {
    MInst e = mP(P_ENTRY);
    for (u32 k = 0; k < f.abi.locs.n; k++)
      if (!f.abi.locs[k].stack)
        e.aux |= 1u << f.abi.locs[k].reg;
    put(e);
  }

  void emitJump(u32 b) {
    MInst j = mP(P_J);
    j.sym = b;
    put(j);
  }

  void emitFrameAddr(u32 d, u32 slot, i64 disp, bool inarg = false) {
    MInst m = mP(LEA);
    m.nd = 1;
    m.r[0] = d;
    m.sym = slot;
    m.imm = disp;
    m.flags = inarg ? MF_INARG : MF_FRAME;
    put(m);
  }

  // [Preg++]: the step and its operand in pointer registers; a store of the
  // base itself would read it while it steps
  bool updateOk(Inst* m, Inst* u, i64 c, bool pre) override {
    Inst* p = u->args[0];
    return ISel::updateOk(m, u, c, pre) && inP[u->id] && inP[p->id] && !(m->op == ::Op::Store && m->args[1] == p);
  }

  // up: the access steps its base (r is unused)
  void emitLoad(u32 d, const Addr& r, u32 size, bool sgn, bool vol, const Update* up = nullptr) {
    Op op = size == 1 ? (sgn ? LD8S : LD8U) : size == 2 ? (sgn ? LD16S : LD16U)
                                                        : LD32;
    u32 ldDst = (op != LD32 && rc(d) != RC_INT) ? newV(RC_INT) : d;
    MInst m;
    m.op = op;
    m.nd = 1;
    m.nu = 1;
    m.r[0] = ldDst;
    if (up) {
      updateRegs(m, *up, false);
      m.aux = 1;
    } else if (r.slot >= 0) {
      m.r[1] = SP;
      m.sym = (u32)r.slot;
      m.flags = MF_FRAME;
    } else {
      m.r[1] = toP(r.base);
    }
    m.imm = r.disp;
    if (vol)
      m.flags |= MF_VOL;
    put(m);
    if (ldDst != d)
      put(mMV(d, ldDst));
  }

  void emitStore(const Addr& r, Inst* val, u32 size, bool vol, const Update* up = nullptr) {
    Op op = size == 1 ? ST8 : size == 2 ? ST16
                                        : ST32;
    u32 vr = op == ST32 ? (isC(val) ? toR(val) : v(val)) : toR(val);
    MInst m;
    m.op = op;
    m.nd = 0;
    m.nu = 2;
    m.r[1] = vr;
    if (up) {
      updateRegs(m, *up, true);
      m.aux = 1;
    } else if (r.slot >= 0) {
      m.r[0] = SP;
      m.sym = (u32)r.slot;
      m.flags = MF_FRAME;
    } else {
      m.r[0] = toP(r.base);
    }
    m.imm = r.disp;
    if (vol)
      m.flags |= MF_VOL;
    put(m);
  }

  // Emit comparison setting CC; returns sense (1 = IF CC, 0 = IF !CC)
  u8 emitCmp(Inst* cond) {
    Inst* a = cond->args[0];
    Inst* b = cond->args[1];
    u8 cc = CC_EQ, sense = 1;
    switch (cond->op) {
    case ::Op::Eq: cc = CC_EQ; break;
    case ::Op::Ne:
      cc = CC_EQ;
      sense = 0;
      break;
    case ::Op::LtS: cc = CC_LT; break;
    case ::Op::LeS: cc = CC_LE; break;
    case ::Op::LtU: cc = CC_LTU; break;
    case ::Op::LeU: cc = CC_LEU; break;
    default: fatal("internal: bfin cmp");
    }
    bool uns = cc == CC_LTU || cc == CC_LEU;
    if (isC(b)) {
      i32 k = (i32)b->imm;
      bool ok = uns ? ((u32)k <= 7) : (k >= -4 && k <= 3);
      if (ok) {
        u32 ra = isC(a) ? toR(a) : v(a);
        MInst m = mP(CMPI);
        m.nu = 1;
        m.r[0] = ra;
        m.aux = cc;
        m.imm = k;
        put(m);
        return sense;
      }
    }
    // Both operands must be in the same register class
    bool useP = !isC(a) && !isC(b) && rc(v(a)) == RC_ADDR && rc(v(b)) == RC_ADDR;
    u32 ra = useP ? toP(a) : toR(a);
    u32 rb = useP ? toP(b) : toR(b);
    MInst m = mP(CMP);
    m.nu = 2;
    m.r[0] = ra;
    m.r[1] = rb;
    m.imm = cc;
    put(m);
    return sense;
  }

  u8 emitCond(Inst* c) {
    if (isCmp(c->op))
      return emitCmp(c);
    u32 r = isC(c) ? toR(c) : v(c);
    MInst m = mP(CMPI);
    m.nu = 1;
    m.r[0] = r;
    m.aux = CC_EQ;
    m.imm = 0;
    put(m);
    return 0;  // IF !CC (i.e. != 0)
  }

  // the product of two halves (bit 0 of hi: a's high half, bit 1: b's)
  void mul16(u32 d, u32 a, u32 b, u32 hi, bool sgn) {
    MInst m = mR(MUL16, d, a, b);
    m.imm = hi;
    m.aux = sgn;
    put(m);
  }

  // x is the extension of its low 16 bits (zero, or sign with sgn)
  static bool half(Inst* x, bool sgn) {
    if (isC(x))
      return sgn ? fits16((i32)x->imm) : (u32)x->imm <= 0xFFFF;
    if (x->zeroAbove && x->zeroAbove <= (sgn ? 15u : 16u))
      return true;
    return sgn && ((x->op == ::Op::SExt && x->imm <= 16) || (x->op == ::Op::Load && x->size <= 2 && x->sign));
  }

  // The operands of sum or difference i through the sums and differences only
  // it uses, their products of 16-bit values first: true if an accumulator
  // sums two or more of these without saturating, sgn as signed values
  // (multiply-accumulate; a difference's left side may wrap below 0 only there)
  struct Term {
    Inst* x;
    bool neg, mul;
  };
  Vec<Term> terms;
  Vec<Inst*> inner;

  bool macTerms(Inst* i, bool& sgn) {
    terms.clear();
    inner.clear();
    if (!M.level || i->ty != IT_W || inP[i->id])
      return false;
    terms.push(Term{i, false, false});
    u32 np = 0, pos = 0;
    bool uns = true, sg = true;
    for (u32 k = 0; k < terms.n;) {
      Term t = terms[k];
      Inst *x = t.x, *a = x->args.n > 1 ? x->args[0] : nullptr, *b = a ? x->args[1] : nullptr;
      bool own = x == i || (x->ty == IT_W && x->bb == i->bb && realUsers(x) == 1 && !inP[x->id]);
      if (own && (x->op == ::Op::Add || x->op == ::Op::Sub)) {
        if (x != i)
          inner.push(x);
        terms[k] = {a, t.neg, false};
        terms.push(Term{b, t.neg != (x->op == ::Op::Sub), false});
        continue;
      }
      if (own && x->op == ::Op::Mul && ((half(a, false) && half(b, false)) || (half(a, true) && half(b, true)))) {
        uns &= half(a, false) && half(b, false) && !t.neg;
        sg &= half(a, true) && half(b, true);
        pos += !t.neg;
        terms[k] = terms[np];
        terms[np++] = {x, t.neg, true};
      }
      k++;
    }
    sgn = !uns;
    if (np < 2 || (sgn && !sg))
      return false;
    // a sum of subtracted products is subtracted from an added operand
    bool add = pos;
    for (u32 k = np; !add && k < terms.n; k++)
      add = !terms[k].neg;
    u64 sum = 0;
    for (u32 k = 0; k < np; k++)
      sum += mag(terms[k].x->args[0], sgn) * mag(terms[k].x->args[1], sgn);
    return add && sum <= (sgn ? 0x7FFFFFFFu : 0xFFFFFFFFu);
  }

  // the largest magnitude of a 16-bit operand
  static u64 mag(Inst* x, bool sgn) {
    if (isC(x))
      return sgn && (i32)x->imm < 0 ? -(i64)(i32)x->imm : (u32)x->imm;
    return x->zeroAbove ? lowOnes(x->zeroAbove) : 0x8000;
  }

  void prepare(Block* b) override {
    for (u32 k = b->insts.n; k--;) {
      Inst* i = b->insts[k];
      bool sgn;
      if (i->dead || folded[i->id] || (i->op != ::Op::Add && i->op != ::Op::Sub) || !macTerms(i, sgn))
        continue;
      for (Inst* x : inner)
        folded[x->id] = F_MAC;
      for (u32 j = 0; j < terms.n && terms[j].mul; j++)
        folded[terms[j].x->id] = F_MAC;
    }
  }

  // the sum prepare found: its products, with only constants and copies
  // between the accumulator's instructions, then the other operands. Two
  // constant factors share a register, the second in its high half
  void mac(Inst* i) {
    bool sgn;
    macTerms(i, sgn);
    u32 np = 0, first = 0;
    while (np < terms.n && terms[np].mul)
      np++;
    while (first + 1 < np && terms[first].neg)
      first++;
    bool neg = terms[first].neg;
    Term t0 = terms[first];
    terms[first] = terms[0];
    terms[0] = t0;
    u32 left = terms.n - np, cur = left ? newV() : v(i), two = 0;
    bool high = false;
    for (u32 k = 0; k < np; k++) {
      Inst* b = terms[k].x->args[1];
      u32 ra = toR(terms[k].x->args[0]), j = k + 1, hi = high;
      while (j < np && !isC(terms[j].x->args[1]))
        j++;
      if (isC(b) && !high && j < np) {
        two = newV();
        put(mLI(two, (i32)((u32)b->imm & 0xFFFF) | (i32)((u32)terms[j].x->args[1]->imm << 16)));
      }
      if (isC(b))
        high = !high && j < np;
      MInst m = mR(MAC, cur, ra, isC(b) && (hi || high) ? two : toR(b));
      if (k + 1 < np) {
        m.nd = 0;
        m.r[0] = m.r[1];
        m.r[1] = m.r[2];
      }
      m.imm = k ? 1 + (terms[k].neg != neg) : 0;
      m.aux = sgn | (isC(b) && hi) << 1;
      put(m);
    }
    for (u32 k = np; neg && k < terms.n; k++)
      if (!terms[k].neg) {
        Term t = terms[k];
        terms[k] = terms[np];
        terms[np] = t;
        break;
      }
    for (u32 k = np; k < terms.n; k++) {
      Inst* x = terms[k].x;
      u32 d = --left ? newV() : v(i);
      i64 c = isC(x) ? (terms[k].neg ? -(i64)(i32)x->imm : (i32)x->imm) : 64;
      if (neg) {
        put(mR(SUB, d, toR(x), cur));
        neg = false;
      } else if (fits7(c)) {
        put(mMV(d, cur));
        if (c)
          put(mI(ADDI, d, d, c));
      } else {
        put(mR(terms[k].neg ? SUB : ADD, d, cur, toR(x)));
      }
      cur = d;
    }
  }

  // SIGNBITS counts a word's sign bits less one, the leading zeros of half its
  // value: a narrower field goes to the top with a one below it, so that 0
  // counts its width; a whole word's 0 is counted by a compare
  void clz(Inst* i) {
    u32 n = (u32)i->imm, x = toR(i->args[0]), t = newV(), c = newV();
    put(mMV(t, x));
    if (n < 32) {
      put(mI(SHLI, t, t, 1));
      put(mI(ADDI, t, t, 1));
      if (n < 31)
        put(mI(SHLI, t, t, 31 - n));
    }
    put(mI(SHRLI, t, t, 1));
    put(m2(SIGNBITS, c, t));
    if (n < 32) {
      put(m2(ZEXTW, v(i), c));
      return;
    }
    u32 lo = newV(), z = newV();
    put(m2(ZEXTW, lo, c));
    MInst m = mP(CMPI);
    m.nu = 1;
    m.r[0] = x;
    m.aux = CC_EQ;
    put(m);
    m = mP(CC2D);
    m.nd = 1;
    m.r[0] = z;
    put(m);
    put(mR(ADD, v(i), lo, z));
  }

  void addP(u32 d, Inst* a, Inst* b) {
    if (isC(b) && fits7((i32)b->imm)) {
      put(mMV(d, toP(a)));
      if ((i32)b->imm != 0)
        put(mI(ADDI, d, d, (i32)b->imm));
      return;
    }
    // Check P + (x << 1) or P + (x << 2)
    auto shAdd = [&](Inst* base, Inst* off) -> bool {
      if (off->op == ::Op::Shl && isC(off->args[1]) && (off->args[1]->imm == 1 || off->args[1]->imm == 2)) {
        put(mR(off->args[1]->imm == 1 ? PADD1 : PADD2, d, toP(base), toP(off->args[0])));
        return true;
      }
      return false;
    };
    if (shAdd(a, b) || shAdd(b, a))
      return;
    put(mR(PADD, d, toP(a), toP(b)));
  }

  void inst(Inst* i) override {
    if (i->op == ::Op::Phi || i->op == ::Op::CallRes || i->op == ::Op::SlotEnd)
      return;
    if (folded[i->id] == F_COND)
      return;
    Inst* a = i->args.n ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    switch (i->op) {
    case ::Op::Const:
      break;
    case ::Op::Arg: {
      const ArgLoc& l = paramLoc(i);
      if (l.stack) {
        MInst m;
        m.op = LD32;
        m.nd = 1;
        m.nu = 1;
        m.r[0] = v(i);
        m.r[1] = SP;
        m.imm = l.off;
        m.flags = MF_INARG;
        put(m);
      } else {
        put(mMV(v(i), argRegs[l.reg]));
      }
      break;
    }
    case ::Op::Slot:
      emitFrameAddr(v(i), (u32)i->imm, 0);
      break;
    case ::Op::Global: {
      MInst m = mP(LA);
      m.nd = 1;
      m.r[0] = v(i);
      m.sym = (u32)i->imm;
      put(m);
      break;
    }
    case ::Op::Func: {
      MInst m = mP(LAF);
      m.nd = 1;
      m.r[0] = v(i);
      m.sym = (u32)i->imm == FUNC_HERE ? mf.index : (u32)i->imm;
      if ((u32)i->imm == FUNC_HERE)
        m.flags |= MF_HERE;
      put(m);
      break;
    }
    case ::Op::Add: {
      u32 d = v(i);
      if (isVecTy(i->ty)) {
        put(mR(VADD16, d, toR(a), toR(b)));
      } else if (folded[a->id] == F_MAC || folded[b->id] == F_MAC) {
        mac(i);
      } else if (rc(d) == RC_ADDR) {
        addP(d, a, b);
      } else if (isC(b) && fits7((i32)b->imm)) {
        put(mMV(d, toR(a)));
        if ((i32)b->imm != 0)
          put(mI(ADDI, d, d, (i32)b->imm));
      } else {
        put(mR(ADD, d, toR(a), toR(b)));
      }
      break;
    }
    case ::Op::Sub: {
      u32 d = v(i);
      if (isVecTy(i->ty)) {
        put(mR(VSUB16, d, toR(a), toR(b)));
      } else if (folded[a->id] == F_MAC || folded[b->id] == F_MAC) {
        mac(i);
      } else if (rc(d) == RC_ADDR) {
        if (isC(b) && fits7(-(i32)b->imm)) {
          put(mMV(d, toP(a)));
          if ((i32)b->imm != 0)
            put(mI(ADDI, d, d, -(i32)b->imm));
        } else {
          put(mMV(d, toP(a)));
          put(m2T(PSUB, d, toP(b)));
        }
      } else if (isC(b) && fits7(-(i32)b->imm)) {
        put(mMV(d, toR(a)));
        if ((i32)b->imm != 0)
          put(mI(ADDI, d, d, -(i32)b->imm));
      } else {
        put(mR(SUB, d, toR(a), toR(b)));
      }
      break;
    }
    case ::Op::Mul: {
      u32 d = v(i);
      u32 ra = toR(a), rb = toR(b);
      bool sgn = !(half(a, false) && half(b, false));
      if (half(a, sgn) && half(b, sgn)) {
        mul16(d, ra, rb, 0, sgn);
        break;
      }
      put(mMV(d, ra));
      put(m2T(MUL, d, rb));
      break;
    }
    case ::Op::MulHU: {
      u32 ra = toR(i->args[0]);
      put(mR(MULHU, v(i), ra, toR(i->args[1])));
      break;
    }
    case ::Op::Clz:
      clz(i);
      break;
    case ::Op::And:
    case ::Op::Or:
    case ::Op::Xor: {
      Op op = i->op == ::Op::And ? AND : i->op == ::Op::Or ? OR
                                                           : XOR;
      put(mR(op, v(i), toR(a), toR(b)));
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      u32 d = v(i);
      put(mMV(d, toR(a)));
      if (isC(b)) {
        u32 sh = (u32)b->imm & 31;
        if (sh) {
          Op op = i->op == ::Op::Shl ? SHLI : i->op == ::Op::ShrL ? SHRLI
                                                                  : SHRAI;
          put(mI(op, d, d, sh));
        }
      } else {
        // Mask count to 0..31 (Blackfin ALU2op shifts saturate at >=32)
        u32 cnt = newV();
        u32 m31 = newV();
        put(mLI(m31, 31));
        put(mR(AND, cnt, toR(b), m31));
        Op op = i->op == ::Op::Shl ? SHL : i->op == ::Op::ShrL ? SHRL
                                                               : SHRA;
        put(m2T(op, d, cnt));
      }
      break;
    }
    case ::Op::Neg:
      if (isVecTy(i->ty)) {
        u32 z = newV();
        put(mLI(z, 0));
        put(mR(VSUB16, v(i), z, toR(a)));
      } else {
        put(m2(NEG, v(i), toR(a)));
      }
      break;
    case ::Op::Not:
      put(m2(NOT, v(i), toR(a)));
      break;
    case ::Op::Abs:
      put(m2(VABS16, v(i), toR(a)));
      break;
    case ::Op::SMin:
      put(mR(VMIN16, v(i), toR(a), toR(b)));
      break;
    case ::Op::SMax:
      put(mR(VMAX16, v(i), toR(a), toR(b)));
      break;
    case ::Op::SExt:
    case ::Op::ZExt: {
      u32 d = v(i);
      u32 ra = toR(a);
      if (i->imm == 8)
        put(m2(i->op == ::Op::SExt ? SEXTB : ZEXTB, d, ra));
      else if (i->imm == 16)
        put(m2(i->op == ::Op::SExt ? SEXTW : ZEXTW, d, ra));
      else
        put(mMV(d, ra));
      break;
    }
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU: {
      u8 sense = emitCmp(i);
      if (!sense)
        put(mP(CCNOT));
      MInst m = mP(CC2D);
      m.nd = 1;
      m.r[0] = v(i);
      put(m);
      break;
    }
    case ::Op::Select: {
      u32 d = v(i);
      u8 sense = emitCond(a);
      u32 tv = rc(d) == RC_ADDR ? toP(b) : toR(b);
      u32 fv = rc(d) == RC_ADDR ? toP(i->args[2]) : toR(i->args[2]);
      put(mMV(d, fv));
      MInst m = m2T(CCMV, d, tv);
      m.imm = sense;
      put(m);
      break;
    }
    case ::Op::Load: {
      Update up = update(i);
      emitLoad(v(i), up.u ? Addr() : address(a, i->size), i->size, i->sign, i->vol, up.u ? &up : nullptr);
      break;
    }
    case ::Op::Store: {
      Update up = update(i);
      emitStore(up.u ? Addr() : address(a, i->size), b, i->size, i->vol, up.u ? &up : nullptr);
      break;
    }
    case ::Op::Call:
    case ::Op::CallInd: {
      const CallSig& sig = callSig(i);
      bool ind = i->op == ::Op::CallInd;
      u32 first = ind ? 1 : 0;
      u32 target = ind ? toP(a) : 0;
      if (sig.argStack > mf.outArgs)
        mf.outArgs = sig.argStack;
      mf.hasCalls = true;
      u32 mask = 0;
      // Store stack args first, then copy register args
      for (u32 k = first; k < i->args.n; k++) {
        const ArgLoc& l = sig.locs[k - first];
        if (!l.stack)
          continue;
        MInst st;
        st.op = ST32;
        st.nu = 2;
        st.r[0] = SP;
        st.r[1] = isC(i->args[k]) ? toR(i->args[k]) : v(i->args[k]);
        st.imm = l.off;
        put(st);
      }
      for (u32 k = first; k < i->args.n; k++) {
        const ArgLoc& l = sig.locs[k - first];
        if (l.stack)
          continue;
        copyTo(argRegs[l.reg], i->args[k]);
        mask |= 1u << l.reg;
      }
      MInst c = mP(ind ? CALLR : CALL);
      if (ind) {
        c.nu = 1;
        c.r[0] = target;
      } else {
        c.sym = (u32)i->imm;
      }
      c.aux = mask;
      put(c);
      if (i->ty != IT_VOID) {
        u32 rr = sig.rets.n ? R0 + sig.rets[0].reg : R0;
        put(mMV(v(i), rr));
      }
      for (Inst* u : i->users)
        if (u->op == ::Op::CallRes && !u->dead) {
          u32 rr = R0 + sig.rets[u->imm].reg;
          put(mMV(v(u), rr));
        }
      break;
    }
    case ::Op::Syscall: {
      u32 nargs = i->args.n - 1;
      for (u32 k = 0; k < nargs; k++)
        copyTo(sysRegs[k], i->args[k + 1]);
      copyTo(P0, a);
      MInst m = mP(EXCPT);
      m.aux = nargs;
      put(m);
      if (i->ty != IT_VOID)
        put(mMV(v(i), R0));
      break;
    }
    case ::Op::Br:
      emitJump(i->tgt[0]->id);
      break;
    case ::Op::CondBr: {
      u8 sense = emitCond(a);
      MInst br = mP(BRCC);
      br.imm = sense;
      br.aux = i->aux;
      br.sym = i->tgt[0]->id;
      put(br);
      emitJump(i->tgt[1]->id);
      break;
    }
    case ::Op::JumpTable: {
      u32 tb = table(i->bb);
      u32 pTab = newV(RC_ADDR);
      MInst la = mP(LAB);
      la.nd = 1;
      la.r[0] = pTab;
      la.sym = tb;
      put(la);
      u32 pEntry = newV(RC_ADDR);
      put(mR(PADD2, pEntry, pTab, toP(a)));
      u32 pOff = newV(RC_ADDR);
      MInst ld;
      ld.op = LD32;
      ld.nd = 1;
      ld.nu = 1;
      ld.r[0] = pOff;
      ld.r[1] = pEntry;
      put(ld);
      u32 pDest = newV(RC_ADDR);
      put(mR(PADD, pDest, pTab, pOff));
      MInst j = mP(JMPX);
      j.nu = 1;
      j.r[0] = pDest;
      put(j);
      break;
    }
    case ::Op::CountSet: {
      MInst m = mP(LC0_SET);
      m.nu = 1;
      m.r[0] = toP(a);
      put(m);
      break;
    }
    case ::Op::CountBr: {
      MInst br = mP(LC0_BR);
      br.sym = i->tgt[0]->id;
      put(br);
      emitJump(i->tgt[1]->id);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        u32 reg = R0 + f.abi.rets[k].reg;
        copyTo(reg, i->args[k]);
        r.aux |= 1u << f.abi.rets[k].reg;
      }
      put(r);
      break;
    }
    // --- 2x16-bit DSP SIMD (in R0-R7) ---
    case ::Op::VLoad: {
      Addr r = address(a, 4);
      emitLoad(v(i), r, 4, false, i->vol);
      break;
    }
    case ::Op::VStore: {
      Addr r = address(a, 4);
      emitStore(r, b, 4, i->vol);
      break;
    }
    case ::Op::VSplat: {
      u32 s = toR(a);
      put(mR(VPACKLL, v(i), s, s));
      break;
    }
    case ::Op::VRed: {
      u32 ra = toR(a), hi = newV(), sum = newV();
      put(mMV(hi, ra));
      put(mI(SHRLI, hi, hi, 16));
      put(mR(ADD, sum, ra, hi));
      put(m2(i->sign ? SEXTW : ZEXTW, v(i), sum));
      break;
    }
    case ::Op::Sp:
      put(mMV(v(i), SP));
      break;
    case ::Op::DbgValue:
      dbg(i);
      break;
    default:
      fatal("internal: bfin cannot select op %d", (int)i->op);
    }
  }

  void run() {
    classify();
    ISel::run();
  }
};

}  // namespace

void BFIN::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf);
  s.run();
}

}  // namespace bfin
