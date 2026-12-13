// rivr - Motorola 68k instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "m68k.h"
#include "codegen/isel.h"

namespace m68k {

static bool fits32(i64 v) { return v >= INT32_MIN && v <= INT32_MAX; }

namespace {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out, bool i, bool p) : ISel(m, fn, out), ieee(i), pic(p) {
    rmw = rmwForms;
    nrmw = countof(rmwForms);
  }
  bool ieee;         // -mieee
  bool pic;          // globals PC-relative, never written through such operands
  i32 fixSlot = -1;  // FFIX's slot: the result, the first operand

  Vec<u8> inA;       // by instruction: its value is computed in an address register
  i32 rndSlot = -1;  // the slot that rounds float results to their format

  u8 cls(Inst* i) override {
    if (isFloatTy(i->ty))
      return RC_FP;
    return i->id < inA.n && inA[i->id] ? RC_ADDR : RC_INT;
  }
  u8 rc(u32 r) { return isVreg(r) ? mf.vregClass(r) : r >= FP0 ? (u8)RC_FP
                                                  : r >= A0    ? (u8)RC_ADDR
                                                               : (u8)RC_INT; }
  MInst mov(u32 d, u32 s) {
    MInst m = mMV(d, s);
    if (rc(d) == RC_FP)
      m.op = P_FMV;
    return m;
  }

  // --- register classes: a value an address register can compute goes
  // there when it is the base of memory accesses, the target of indirect
  // calls, or a phi web with one (its other values join it) ---
  static bool canAddr(Inst* x) {
    if (x->ty != IT_W)
      return false;
    switch (x->op) {
    case ::Op::Add:
    case ::Op::Sub: return !carryUser(x);
    case ::Op::Arg:
    case ::Op::CallRes:
    case ::Op::Phi:
    case ::Op::Call:
    case ::Op::CallInd: return true;
    case ::Op::Load: return x->size == 4 || (x->size == 2 && x->sign);
    default: return false;
    }
  }
  // the access's base and index without shift are interchangeable: the
  // address register takes the pointer, as far as it is known
  void classify() {
    u32 n = f.nextId;
    Vec<u8> want, ptr;
    Vec<u32> up;
    want.resize(n);
    want.fill(0);
    ptr.resize(n);
    ptr.fill(0);
    up.resize(n);
    for (u32 k = 0; k < n; k++)
      up[k] = k;
    auto find = [&](u32 x) { while (up[x] != x) x = up[x] = up[up[x]]; return x; };
    Vec<std::pair<Inst*, Inst*>> pairs;
    auto access = [&](Inst* a, u32 size) {
      Addr r = address(a, size);
      if (!r.base)
        return;
      if (r.index && !r.shift) {
        pairs.push(std::make_pair(r.base, r.index));
        return;
      }
      want[r.base->id] = 1;
    };
    Vec<Inst*> phis;
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->op == ::Op::Load || i->op == ::Op::Store)
          access(i->args[0], i->size);
        else if (i->op == ::Op::CallInd)
          want[i->args[0]->id] = 1;
        else if (i->op == ::Op::Phi) {
          phis.push(i);
          for (Inst* a : i->args)
            if (a->op != ::Op::Const && a->op != ::Op::Slot && a->op != ::Op::Global && a->op != ::Op::Func)
              up[find(a->id)] = find(i->id);
        }
      }
    // pointers: bases, addresses, sums and phis of them
    for (u32 k = 0; k < n; k++)
      ptr[k] = want[k];
    for (bool again = true; again;) {
      again = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts) {
          bool p = ptr[i->id];
          if (i->op == ::Op::Slot || i->op == ::Op::Global || i->op == ::Op::Func)
            p = true;
          else if (i->op == ::Op::Add)
            p |= ptr[i->args[0]->id] || ptr[i->args[1]->id];
          else if (i->op == ::Op::Sub)
            p |= ptr[i->args[0]->id] && isC(i->args[1]);
          else if (i->op == ::Op::Phi)
            for (Inst* a : i->args)
              p |= ptr[a->id];
          if (p && !ptr[i->id]) {
            ptr[i->id] = 1;
            again = true;
          }
        }
      for (Inst* p : phis)
        if (ptr[p->id])
          for (Inst* a : p->args)
            if (!ptr[a->id] && a->op != ::Op::Const) {
              ptr[a->id] = 1;
              again = true;
            }
    }
    for (auto& pr : pairs) {
      Inst* b = ptr[pr.second->id] && !ptr[pr.first->id] ? pr.second : pr.first;
      want[b->id] = 1;
    }
    Vec<u8> web;
    web.resize(n);
    web.fill(0);
    for (u32 k = 0; k < n; k++)
      web[find(k)] |= want[k];
    inA.resize(n);
    inA.fill(0);
    for (Block* b : f.blocks)
      for (Inst* i : b->insts)
        inA[i->id] = web[find(i->id)] && canAddr(i);
  }

  // --- registers of values ---

  void fconst(u32 d, Inst* c) {
    u64 bits = (u64)c->imm;
    MInst m;
    m.op = FMOVEI;
    m.nd = 1;
    m.r[0] = d;
    if (c->ty == IT_F32) {
      m.imm = (i64)(bits & 0xffffffff);
      m.aux = 1;
      put(m);
      return;
    }
    // a double that a single holds exactly is the shorter immediate
    double x;
    memcpy(&x, &bits, 8);
    float s = (float)x;
    u32 sb;
    memcpy(&sb, &s, 4);
    if ((double)s == x && x == x) {
      m.imm = sb;
      m.aux = 1;
    } else
      m.imm = (i64)bits;
    put(m);
  }
  RIVR_NOINLINE u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      u32 t = newV();
      put(mI(t, i->imm));
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV(RC_ADDR);
      MInst m = mLd(LEA, t, SP, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      put(m);
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      u32 t = newV(RC_ADDR);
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
  // the value in a register of class c, copied where it is in the other
  u32 regc(Inst* i, u8 c) {
    if (isC(i) && !isFloatTy(i->ty)) {
      u32 t = newV(c);
      put(mI(t, i->imm));
      return t;
    }
    u32 r = reg(i);
    if (rc(r) == c)
      return r;
    u32 t = newV(c);
    putI(P_MV, t, r);
    return t;
  }
  u32 dr(Inst* i) { return regc(i, RC_INT); }
  u32 ar(Inst* i) { return regc(i, RC_ADDR); }

  void copyTo(u32 dst, Inst* a) override {
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a))
      put(mI(dst, a->imm));
    else
      put(mov(dst, reg(a)));
  }

  // --- memory operands: (d, An), (d, An, Dn.l * 1/2/4/8), absolute
  // globals with an optional index; any 32-bit displacement (the 68020's
  // full extension word) ---
  bool dispOk(i64 d) override { return fits32(d); }

  struct Mem {
    Addr r;
    u32 base = 0, index = 0;
    bool data = false;
  };
  // alone: no register operand comes before the memory operand, so an
  // indexed global takes its address in a base register (index 0 is none)
  // write: a destination, which PC-relative modes cannot be (pic)
  Mem memOf(Inst* a, u32 size, bool alone = false, bool write = false, bool self = false) {
    Mem x;
    x.r = address(a, size, self);
    Addr& r = x.r;
    // an unshifted index that is in an address register is the base
    if (r.index && !r.shift && r.base && r.base->op != ::Op::Global && cls(r.base) != RC_ADDR && !isC(r.index) &&
        r.index->op != ::Op::Slot && cls(r.index) == RC_ADDR)
      std::swap(r.base, r.index);
    if (r.slot >= 0)
      x.base = SP;
    else if (r.base->op == ::Op::Global && !(alone && r.index) && !(pic && write))
      x.data = true;
    else
      x.base = ar(r.base);
    if (r.index)
      x.index = dr(r.index);
    return x;
  }
  void addBase(MInst& m, const Mem& x) {
    m.imm = x.r.disp;
    if (x.r.slot >= 0) {
      m.flags |= MF_FRAME;
      m.sym = (u32)x.r.slot;
    }
    if (x.data) {
      m.flags |= MF_DATA;
      m.sym = (u32)x.r.base->imm;
      return;
    }
    m.base = (u8)(m.nd + m.nu);
    m.r[m.nd + m.nu++] = x.base;
  }
  void addIndex(MInst& m, const Mem& x) {
    if (!x.index)
      return;
    u32 k = m.nd + m.nu++;
    m.r[k] = x.index;
    m.index = (u8)k;
    m.shift = (u8)x.r.shift;
  }

  // (an)+ and -(an): a step in an address register, no immediate stores
  bool updateOk(Inst* m, Inst* u, i64 c, bool pre) override {
    if (cls(u) != RC_ADDR || (m->op == ::Op::Store && !isFloatTy(m->args[1]->ty) && isC(m->args[1])))
      return false;
    return ISel::updateOk(m, u, c, pre);
  }
  bool updateForm(MInst& m, Inst* i, bool store) {
    Update up = ISel::update(i);
    if (!up.u)
      return false;
    updateRegs(m, up, store);
    m.base = store ? 1 : 2;
    m.aux = up.pre ? AUX_PRE : AUX_POST;
    return true;
  }

  void load(Inst* i) {
    MInst m;
    m.nd = 1;
    m.r[0] = v(i);
    if (isFloatTy(i->ty))
      m.op = i->size == 4 ? FLDS : FLDD;
    else
      m.op = i->size == 1 ? (i->sign ? LD8S : LD8U) : i->size == 2 ? (i->sign ? LD16S : LD16U)
                                                                   : LD32;
    if (!updateForm(m, i, false)) {
      Mem x = memOf(i->args[0], i->size);
      addBase(m, x);
      addIndex(m, x);
    }
    put(m);
  }

  void store(Inst* i) {
    Inst* val = i->args[1];
    if (folded[val->id] == F_RMW) {
      update(i, val);
      return;
    }
    MInst m;
    Mem x = memOf(i->args[0], i->size, !isFloatTy(val->ty) && isC(val), true);
    u32 rv = 0;
    // an index of a global would be the first operand (r[0], index 0 is none)
    bool imm = !isFloatTy(val->ty) && isC(val) && !(x.data && x.index);
    if (isFloatTy(val->ty)) {
      m.op = i->size == 4 ? FSTS : FSTD;
      rv = reg(val);
    } else if (imm) {
      m.op = i->size == 1 ? STI8 : i->size == 2 ? STI16
                                                : STI32;
      m.aux = (u32)val->imm;
    } else {
      m.op = i->size == 1 ? ST8 : i->size == 2 ? ST16
                                               : ST32;
      rv = i->size == 1 ? dr(val) : reg(val);
    }
    m.r[1] = rv;
    if (updateForm(m, i, true)) {
      put(m);
      return;
    }
    m.r[1] = 0;
    addBase(m, x);
    if (!imm)
      m.r[m.nd + m.nu++] = rv;
    addIndex(m, x);
    put(m);
  }

  // --- memory operands: long words, floats of their format ---
  bool hasMemOps() override { return true; }
  bool memSource(Inst* u, Inst* l) override {
    Inst *a = u->args[0], *b = u->args.n > 1 ? u->args[1] : nullptr;
    if (isFloatTy(l->ty)) {
      if (l->ty != IT_F32 && l->ty != IT_F64)
        return false;
      switch (u->op) {
      case ::Op::FAdd:
      case ::Op::FMul: return dies(a == l ? b : a, u) && !fixed(u);
      case ::Op::FEq:
      case ::Op::FNe:
      case ::Op::FLt:
      case ::Op::FLe: return true;
      case ::Op::FSub:
      case ::Op::FDiv: return b == l && !fixed(u);
      default: return false;
      }
    }
    if (l->ty != IT_W || l->size != 4)
      return false;
    if (isCmp(u->op))
      return true;
    Inst* x = a == l ? b : a;
    switch (u->op) {
    // in an address register only a sum lea would take from two registers,
    // and only without a copy (ISel::dies)
    case ::Op::Add: {
      if (isC(x) || x->op == ::Op::Slot)
        return false;
      if (cls(u) != RC_ADDR)
        return true;
      Addr r = address(u, 4, true);
      return dies(x, u) && (!r.index || (!r.shift && !r.disp && r.slot < 0));
    }
    case ::Op::Mul:
    case ::Op::And:
    case ::Op::Or: return !isC(x);
    case ::Op::Sub:
    case ::Op::DivS:
    case ::Op::DivU: return b == l;
    default: return false;
    }
  }
  // m's memory operand is load l's, after its registers
  void memAt(MInst& m, Inst* l) {
    Mem x = memOf(l->args[0], l->size, !m.nd && !m.nu);
    addBase(m, x);
    addIndex(m, x);
  }
  // d = a op [m], b the folded load after commuting; false without one
  bool aluMem(u16 op, Inst* d, Inst* a, Inst* b, bool commut) {
    if (commut && memLoad(a))
      std::swap(a, b);
    if (!memLoad(b))
      return false;
    u32 rd = v(d);
    MInst m = m2(op, rd, 0);
    m.nu = 1;
    m.msize = b->size;
    memAt(m, b);
    copyTo(rd, a);
    put(m);
    return true;
  }
  // the store of u as one instruction on its memory
  void update(Inst* s, Inst* u) {
    Inst* x = rmwOperand(u);
    bool imm = isC(x);
    MInst m = rmwInst(s, u, imm);
    u32 rx = imm ? 0 : dr(x);
    Mem mm = memOf(s->args[0], s->size, imm, true);
    addBase(m, mm);
    if (!imm)
      m.r[m.nd + m.nu++] = rx;
    addIndex(m, mm);
    put(m);
  }

  // d = a op b in two-address form
  void alu(u16 rr, u16 ri, Inst* d, Inst* a, Inst* b, bool commut, bool dataSrc) {
    if (commut && isC(a) && !isC(b))
      std::swap(a, b);
    u32 rd = v(d);
    if (ri != OP_COUNT && isC(b)) {
      copyTo(rd, a);
      put(m2i(ri, rd, b->imm));
      return;
    }
    u32 rb = dataSrc ? dr(b) : reg(b);
    copyTo(rd, a);
    put(m2(rr, rd, rb));
  }
  // add.l and sub.l into a data register setting X for the AddC or SubC
  // after them (kept though nothing else reads them)
  void carry(u16 rm, u16 rr, u16 ri, Inst* d, Inst* a, Inst* b) {
    if (!aluMem(rm, d, a, b, rr == ADD))
      alu(rr, ri, d, a, b, rr == ADD, false);
    cb->insts.back().flags |= MF_VOL;
  }
  // sums in address registers are lea where they scale, add a constant
  // or a slot address (three-address)
  void add(Inst* i) {
    if (carryUser(i)) {
      carry(ADDM, ADD, ADDIX, i, i->args[0], i->args[1]);
      return;
    }
    if (aluMem(ADDM, i, i->args[0], i->args[1], true))
      return;
    if (cls(i) != RC_ADDR) {
      alu(ADD, ADDI, i, i->args[0], i->args[1], true, false);
      return;
    }
    Mem x = memOf(i, 4, false, false, true);
    if (!x.index && !x.r.disp && x.r.slot < 0 && !x.data) {
      // a plain sum: the base's copy plus the other operand
      Inst *a = i->args[0], *b = i->args[1];
      if (cls(a) != RC_ADDR && cls(b) == RC_ADDR)
        std::swap(a, b);
      u32 rb = reg(b);
      copyTo(v(i), a);
      put(m2(ADD, v(i), rb));
      return;
    }
    MInst m = mP(LEA);
    m.nd = 1;
    m.r[0] = v(i);
    addBase(m, x);
    addIndex(m, x);
    put(m);
  }

  void shift(Inst* i) {
    static const u16 rr[] = {LSL, LSR, ASR}, ri[] = {LSLI, LSRI, ASRI};
    u32 k = (u32)i->op - (u32)::Op::Shl;
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(b)) {
      u32 s = (u32)b->imm & 31;
      copyTo(v(i), a);
      if (s)
        put(m2i(ri[k], v(i), s));
      return;
    }
    // counts modulo the word size, like the other targets (the 68k takes them modulo 64)
    u32 t = newV(), rb = dr(b);
    put(mI(t, 31));
    put(m2(AND, t, rb));
    copyTo(v(i), a);
    put(m2(rr[k], v(i), t));
  }

  static u8 cond(::Op op) {
    switch (op) {
    case ::Op::Eq: return CEQ;
    case ::Op::Ne: return CNE;
    case ::Op::LtS: return CLT;
    case ::Op::LeS: return CLE;
    case ::Op::LtU: return CCS;
    case ::Op::LeU: return CLS;
    default: fatal("internal: bad compare");
    }
  }
  // the condition for swapped operands
  static u8 mirror(u8 cc) {
    switch (cc) {
    case CLT: return CGT;
    case CLE: return CGE;
    case CCS: return CHI;
    case CLS: return CCC;
    default: return cc;
    }
  }
  // the flags of a - b for compare c; the condition that holds for c
  u8 cmp(Inst* c) {
    Inst *a = c->args[0], *b = c->args[1];
    u8 cc = cond(c->op);
    if (isC(a) && !isC(b)) {
      std::swap(a, b);
      cc = mirror(cc);
    }
    // a folded load: cmp.l <ea>, Rn as the second operand, else tst.l and
    // cmpi.l on it
    if (memLoad(a) && !isC(b)) {
      std::swap(a, b);
      cc = mirror(cc);
    }
    if (memLoad(b) || memLoad(a)) {
      MInst m = mP(memLoad(b) ? CMPM : isC(b) && !b->imm ? TSTM
                                                         : CMPIM);
      if (memLoad(b))
        m.r[m.nu++] = reg(a);
      else
        m.aux = (u32)b->imm;
      m.msize = 4;
      memAt(m, memLoad(b) ? b : a);
      put(m);
      return cc;
    }
    MInst m;
    m.r[0] = reg(a);
    if (isC(b) && !b->imm) {
      m.op = TST;
      m.nu = 1;
    } else if (isC(b) && fits32(b->imm)) {
      m.op = CMPI;
      m.nu = 1;
      m.imm = b->imm;
    } else {
      m.op = CMP;
      m.nu = 2;
      m.r[1] = reg(b);
    }
    put(m);
    return cc;
  }
  static u8 fcond(::Op op) {
    return op == ::Op::FEq ? FEQ : op == ::Op::FNe ? FNE
                               : op == ::Op::FLt   ? FOLT
                                                   : FOLE;
  }
  // the flags of a - b, b a register or a folded load; the predicate of c
  u8 fcmp(Inst* c) {
    Inst *a = c->args[0], *b = c->args[1];
    u8 p = fcond(c->op);
    if (memLoad(a)) {
      std::swap(a, b);
      p = p == FOLT ? (u8)FOGT : p == FOLE ? (u8)FOGE
                                           : p;
    }
    MInst m = mP(memLoad(b) ? FCMPM : FCMP);
    m.nu = 1;
    m.r[0] = reg(a);
    if (memLoad(b)) {
      m.msize = b->size;
      memAt(m, b);
    } else
      m.r[m.nu++] = reg(b);
    put(m);
    return p;
  }

  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }
  void branch(Inst* t) {
    Inst* c = t->args[0];
    MInst j = mP(BCC);
    j.sym = t->tgt[0]->id;
    if (folded[c->id] && isFCmp(c->op)) {
      j.imm = fcmp(c);
      j.op = FBCC;
    } else if (folded[c->id]) {
      j.imm = cmp(c);
    } else {
      MInst m = mP(TST);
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

  // --- 68881: registers are extended precision; with the FPCR at double
  // precision (_start) every result is rounded once to 53 bits, then to its
  // format through memory, which also gives the format's exponent range ---
  void round(u32 d, u8 ty) {
    if (rndSlot < 0) {
      mf.slots.push(MSlot{8, 4, 0});
      rndSlot = (i32)mf.slots.n - 1;
    }
    MInst m = m2(FRND, d, SP);
    m.flags = MF_FRAME;
    m.sym = (u32)rndSlot;
    m.aux = ty == IT_F32 ? 4 : 8;
    put(m);
  }
  // -mieee: a double product or quotient rounds to 53 bits in the extended
  // exponent range, then again where subnormal; FFIX corrects it (sums and
  // singles round once as they are)
  bool fixed(Inst* i) { return ieee && i->ty == IT_F64 && (i->op == ::Op::FMul || i->op == ::Op::FDiv); }
  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {FADD, FSUB, FMUL, FDIV};
      if ((i->op == ::Op::FAdd || i->op == ::Op::FMul) && realUsers(b) == 1 && b->bb == i->bb &&
          (realUsers(a) > 1 || a->bb != i->bb))
        std::swap(a, b);
      if (memLoad(a))
        std::swap(a, b);
      if (fixed(i)) {
        u32 ra = reg(a), rb = reg(b);
        if (fixSlot < 0) {
          mf.slots.push(MSlot{16, 8, 0});
          fixSlot = (i32)mf.slots.n - 1;
        }
        MInst st = mSt(FSTD, SP, ra, 8);
        st.flags = MF_FRAME;
        st.sym = (u32)fixSlot;
        put(st);
        put(mov(v(i), ra));
        put(m2(ops[(u32)i->op - (u32)::Op::FAdd], v(i), rb));
        MInst x = m2(FFIX, v(i), rb);
        x.flags = MF_FRAME;
        x.sym = (u32)fixSlot;
        x.aux = i->op == ::Op::FMul;
        put(x);
        break;
      }
      if (memLoad(b)) {
        u32 ra = reg(a);
        MInst m = m2((u16)(FADDM + ((u32)i->op - (u32)::Op::FAdd)), v(i), 0);
        m.nu = 1;
        m.msize = b->size;
        memAt(m, b);
        put(mov(v(i), ra));
        put(m);
      } else {
        u32 ra = reg(a), rb = reg(b);
        put(mov(v(i), ra));
        put(m2(ops[(u32)i->op - (u32)::Op::FAdd], v(i), rb));
      }
      round(v(i), i->ty);
      break;
    }
    case ::Op::FNeg: put(m1(FNEG, v(i), reg(a))); break;
    case ::Op::FAbs: put(m1(FABS, v(i), reg(a))); break;
    case ::Op::FSqrt:
      put(m1(FSQRT, v(i), reg(a)));
      round(v(i), i->ty);
      break;
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      u8 p = fcmp(i);
      MInst s = mP(FSCC);
      s.nd = 1;
      s.r[0] = v(i);
      s.imm = p;
      put(s);
      break;
    }
    // words convert exactly; unsigned ones add 2^32 where they are negative
    case ::Op::IToF: {
      u32 x = dr(a);
      put(m1(FFROMI, v(i), x));
      if (!i->sign)
        put(m2(FADDU32, v(i), x));
      if (i->ty == IT_F32)
        round(v(i), i->ty);
      break;
    }
    // signed words: truncated to an integer, then moved exactly
    case ::Op::FToI: {
      u32 t = newV(RC_FP);
      put(m1(FINTRZ, t, reg(a)));
      put(m1(FTOI, v(i), t));
      break;
    }
    case ::Op::FConv:
      put(mov(v(i), reg(a)));
      if (i->ty == IT_F32)
        round(v(i), i->ty);
      break;
    default: fatal("internal: bad float operation");
    }
  }

  // --- calls: arguments in the outgoing area at sp, results in d0/d1 or
  // fp0/fp1, the result address in a1 ---
  static u32 retReg(const ArgLoc& l) { return l.fp ? FP0 + l.reg : D0 + l.reg; }
  static u32 bit(u32 r) { return r == D0 ? B_D0 : r == D1 ? B_D1
                                              : r == A0   ? B_A0
                                              : r == A1   ? B_A1
                                              : r == FP0  ? B_FP0
                                                          : B_FP1; }

  void call(Inst* i) {
    const CallSig& g = callSig(i);
    u32 first = i->op == ::Op::CallInd ? 1 : 0, tgt = first ? ar(i->args[0]) : 0;
    if (g.argStack > mf.outArgs)
      mf.outArgs = g.argStack;
    Vec<u32> regs;
    for (u32 k = first; k < i->args.n; k++) {
      const ArgLoc& l = g.locs[k - first];
      Inst* x = i->args[k];
      if (!l.stack) {
        regs.push(reg(x));
        continue;
      }
      if (isFloatTy(x->ty)) {
        put(mSt(x->ty == IT_F32 ? FSTS : FSTD, SP, reg(x), l.off));
        continue;
      }
      if (isC(x)) {
        MInst s = mSt(STI32, SP, 0, l.off);
        s.nu = 1;
        s.aux = (u32)x->imm;
        put(s);
        continue;
      }
      put(mSt(ST32, SP, reg(x), l.off));
    }
    MInst c = mP(first ? P_CALLR : P_CALL);
    for (u32 r : regs) {
      putI(P_MV, A1, r);
      c.aux |= B_A1;
    }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), retReg(g.rets[0])));
  }

  bool tailOk(Inst*) override { return true; }
  bool tailStack() override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++) {
      const ArgLoc& l = g.locs[k];
      if (!l.stack)
        continue;
      u16 op = isFloatTy(i->args[k]->ty) ? (i->args[k]->ty == IT_F32 ? FSTS : FSTD) : ST32;
      MInst s = mSt(op, SP, av[k], 4 + l.off);
      s.flags = MF_INARG;
      put(s);
    }
    for (u32 k = 0; k < av.n; k++) {
      if (g.locs[k].stack)
        continue;
      putI(P_MV, A1, av[k]);
      c.aux |= B_A1;
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      putI(P_MV, sysRegs[k - 1], av[k]);
    putI(P_MV, D0, av[0]);
    MInst c = mP(TRAP);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      putI(P_MV, v(i), D0);
  }

  // bfins of y's low bits, a field of y elsewhere extracted first (bfextu);
  // constants stay andi and ori, as short
  bool hasInsert() override { return true; }
  bool insertOk(const Insert& r) override { return r.y; }
  // the field of x at lsb into the data register d
  void bfext(u32 d, u32 x, u32 lsb, u32 w, bool sgn) {
    MInst m = m1(sgn ? BFEXTS : BFEXTU, d, x);
    m.imm = (32 - lsb - w) | w << 8;
    put(m);
  }
  // a data register for i, moved to an address register i is in
  u32 dataV(Inst* i) { return rc(v(i)) == RC_INT ? v(i) : newV(RC_INT); }
  void insert(Inst* i, const Insert& r) {
    u32 s = dr(r.y), d = dataV(i);
    if (r.off) {
      u32 t = newV(RC_INT);
      bfext(t, s, r.off, r.width, false);
      s = t;
    }
    copyTo(d, r.x);
    MInst m = m2(BFINS, d, s);
    m.imm = (32 - r.lsb - r.width) | r.width << 8;
    put(m);
    if (d != v(i))
      put(mov(v(i), d));
  }

  void inst(Inst* i) override {
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    if (const Insert* r = insertAt(i)) {
      insert(i, *r);
      return;
    }
    // bfextu and bfexts where a shift and a mask or two shifts would extract
    Inst* x;
    u32 lsb, w;
    bool sgn;
    if (bitField(i, 32, x, lsb, w, sgn) && inReg(x) && lsb + w < 32 && (lsb || (sgn && w != 8 && w != 16))) {
      u32 d = dataV(i);
      bfext(d, dr(x), lsb, w, sgn);
      if (d != v(i))
        put(mov(v(i), d));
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
        put(mov(v(i), A1));
        break;
      }
      // above the return address
      MInst m = mLd(isFloatTy(i->ty) ? (i->ty == IT_F32 ? FLDS : FLDD) : LD32, v(i), SP, 4 + l.off);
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
    case ::Op::Add: add(i); break;
    case ::Op::Sub:
      if (carryUser(i)) {
        carry(SUBM, SUB, SUBIX, i, a, b);
        break;
      }
      if (aluMem(SUBM, i, a, b, false))
        break;
      if (isC(b) && cls(i) == RC_ADDR && fits32(-b->imm)) {
        MInst m = mLd(LEA, v(i), ar(a), -b->imm);
        put(m);
      } else {
        alu(SUB, SUBI, i, a, b, false, false);
      }
      break;
    case ::Op::AddC:
      if (isK0(a))
        std::swap(a, b);
      // a + X as -(-a - X), without a register of zero
      if (isK0(b)) {
        copyTo(v(i), a);
        put(m1(NEGX, v(i), v(i)));
        put(m1(NEG, v(i), v(i)));
      } else {
        alu(ADDX, OP_COUNT, i, a, b, true, true);
      }
      break;
    case ::Op::SubC: alu(SUBX, OP_COUNT, i, a, b, false, true); break;
    case ::Op::Mul:
      if (!aluMem(MULSM, i, a, b, true))
        alu(MULS, MULSI, i, a, b, true, true);
      break;
    case ::Op::DivS:
      if (!aluMem(DIVSM, i, a, b, false))
        alu(DIVS, OP_COUNT, i, a, b, false, true);
      break;
    case ::Op::DivU:
      if (!aluMem(DIVUM, i, a, b, false))
        alu(DIVU, OP_COUNT, i, a, b, false, true);
      break;
    case ::Op::RemS:
    case ::Op::RemU:
    case ::Op::MulHU: {
      // two results: the remainder (high product) in r[0], the quotient (low) in r[1]
      u32 rb = dr(b), q = newV();
      copyTo(q, a);
      MInst m;
      m.op = i->op == ::Op::RemS ? DIVSL : i->op == ::Op::RemU ? DIVUL
                                                               : MULUL;
      m.nd = 2;
      m.nu = 2;
      m.r[0] = v(i);
      m.r[1] = q;
      m.r[2] = q;
      m.r[3] = rb;
      put(m);
      break;
    }
    case ::Op::And:
      if (!aluMem(ANDM, i, a, b, true))
        alu(AND, ANDI, i, a, b, true, true);
      break;
    case ::Op::Or:
      if (!aluMem(ORM, i, a, b, true))
        alu(OR, ORI, i, a, b, true, true);
      break;
    case ::Op::Xor: alu(EOR, EORI, i, a, b, true, true); break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: shift(i); break;
    case ::Op::RotL:
    case ::Op::RotR: {
      bool left = i->op == ::Op::RotL;
      if (isC(b)) {
        u32 s = (u32)b->imm & 31;
        copyTo(v(i), a);
        if (s)
          put(m2i(left ? ROLI : RORI, v(i), s));
      } else {
        u32 rb = dr(b);
        copyTo(v(i), a);
        put(m2(left ? ROL : ROR, v(i), rb));
      }
      break;
    }
    case ::Op::Neg:
    case ::Op::Not:
    case ::Op::SExt:
    case ::Op::ZExt:
    case ::Op::Bswap: {
      u16 op = i->op == ::Op::Neg ? NEG : i->op == ::Op::Not ? NOT
                                      : i->op == ::Op::SExt  ? (i->imm == 8 ? EXTB : EXTW)
                                      : i->op == ::Op::ZExt  ? (i->imm == 8 ? ZEXTB : ZEXTW)
                                                             : (i->imm == 16 ? BSWAP16 : BSWAP32);
      copyTo(v(i), a);
      MInst m;
      m.op = op;
      m.nd = 1;
      m.nu = 1;
      m.r[0] = m.r[1] = v(i);
      put(m);
      break;
    }
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id]) {
        u8 cc = cmp(i);
        MInst s = mP(SCC);
        s.nd = 1;
        s.r[0] = v(i);
        s.imm = cc;
        put(s);
      }
      break;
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
    // the table holds the targets' offsets from its start
    case ::Op::JumpTable: {
      u32 t = newV(RC_ADDR), e = newV(), x = dr(a);
      MInst l = mP(LEAB);
      l.nd = 1;
      l.r[0] = t;
      l.sym = table(i->bb);
      put(l);
      MInst ld = mLd(LD32, e, t, 0);
      ld.nu = 2;
      ld.r[2] = x;
      ld.index = 2;
      ld.shift = 2;
      put(ld);
      MInst j = mP(JMPX);
      j.nu = 2;
      j.r[0] = t;
      j.r[1] = e;
      put(j);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        const ArgLoc& l = f.abi.rets[k];
        u32 rr = retReg(l);
        copyTo(rr, i->args[k]);
        r.aux |= bit(rr);
        // pointers in a0 as well
        if (l.ptr) {
          putI(P_MV, A0, rr);
          r.aux |= B_A0;
        }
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
        e.aux |= B_A1;
    put(e);
  }
};

}  // namespace

void M68K::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, ieee, this->pic);
  s.classify();
  s.run();
}

}  // namespace m68k
