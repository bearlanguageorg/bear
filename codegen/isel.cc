// rivr - target independent instruction selection driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/isel.h"

ISel::ISel(IRModule& m, IRFunc& fn, MFunc& out) : M(m), f(fn), mf(out) { folded.resize(fn.nextId); }
ISel::~ISel() = default;

bool ISel::flagsHold(Inst* c, u8& cc) {
  if (!c || flagsCond != c)
    return false;
  if (flagsIdx < cb->insts.n && cb->insts[flagsIdx].nd)
    cb->insts[flagsIdx].flags |= MF_VOL;  // kept for its flags
  cc = flagsCc;
  return true;
}

void ISel::flagsSet(Inst* c, u8 cc) {
  if (!tgt || !tgt->flagsRes())
    return;
  flagsCond = c;
  flagsCc = cc;
  flagsIdx = cb->insts.n ? cb->insts.n - 1 : ~0u;
}

MInst mP(u16 op) {
  MInst m;
  m.op = op;
  return m;
}

MInst mI(u16 op, u32 d, u32 a, i64 imm) {
  MInst m;
  m.op = op;
  m.nd = 1;
  m.nu = 1;
  m.r[0] = d;
  m.r[1] = a;
  m.imm = imm;
  return m;
}

MInst mR(u16 op, u32 d, u32 a, u32 b) {
  MInst m;
  m.op = op;
  m.nd = 1;
  m.nu = 2;
  m.r[0] = d;
  m.r[1] = a;
  m.r[2] = b;
  return m;
}

MInst mS(u16 op, u32 base, u32 val, i64 imm) {
  MInst m;
  m.op = op;
  m.nu = 2;
  m.r[0] = base;
  m.r[1] = val;
  m.imm = imm;
  return m;
}

MInst& setP(MInst& m, u16 op) {
  m = MInst{};
  m.op = op;
  return m;
}

MInst& setI(MInst& m, u16 op, u32 d, u32 a, i64 imm) {
  m = MInst{};
  m.op = op;
  m.nd = 1;
  m.nu = 1;
  m.r[0] = d;
  m.r[1] = a;
  m.imm = imm;
  return m;
}

MInst& setR(MInst& m, u16 op, u32 d, u32 a, u32 b) {
  m = MInst{};
  m.op = op;
  m.nd = 1;
  m.nu = 2;
  m.r[0] = d;
  m.r[1] = a;
  m.r[2] = b;
  return m;
}

MInst& setS(MInst& m, u16 op, u32 base, u32 val, i64 imm) {
  m = MInst{};
  m.op = op;
  m.nu = 2;
  m.r[0] = base;
  m.r[1] = val;
  m.imm = imm;
  return m;
}

[[gnu::noinline]] static MInst& addInst(Vec<MInst>& out, u16 op) {
  MInst& m = out.add();
  m.op = op;
  return m;
}

MInst& pushP(Vec<MInst>& out, u16 op) { return addInst(out, op); }

MInst& pushI(Vec<MInst>& out, u16 op, u32 d, u32 a, i64 imm) {
  MInst& m = addInst(out, op);
  m.nd = 1;
  m.nu = 1;
  m.r[0] = d;
  m.r[1] = a;
  m.imm = imm;
  return m;
}

MInst& pushR(Vec<MInst>& out, u16 op, u32 d, u32 a, u32 b) {
  MInst& m = addInst(out, op);
  m.nd = 1;
  m.nu = 2;
  m.r[0] = d;
  m.r[1] = a;
  m.r[2] = b;
  return m;
}

MInst& pushS(Vec<MInst>& out, u16 op, u32 base, u32 val, i64 imm) {
  MInst& m = addInst(out, op);
  m.nu = 2;
  m.r[0] = base;
  m.r[1] = val;
  m.imm = imm;
  return m;
}

MInst& pushR3(Vec<MInst>& out, u16 op, u32 d, u32 a, u32 b, u32 c) {
  MInst& m = addInst(out, op);
  m.nd = 1;
  m.nu = 3;
  m.r[0] = d;
  m.r[1] = a;
  m.r[2] = b;
  m.r[3] = c;
  return m;
}

MInst& pushU(Vec<MInst>& out, u16 op, u32 d, i64 imm) {
  MInst& m = addInst(out, op);
  m.nd = 1;
  m.r[0] = d;
  m.imm = imm;
  return m;
}

bool Target::stdOperands(const MInst& m, const CallOps& c, Vec<u32>& uses, Vec<u32>& defs, bool& clobber, bool pushExplicit) {
  clobber = false;
  if (pushExplicit) {
    for (u32 j = 0; j < m.nd; j++)
      defs.push(m.r[j]);
    for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
      uses.push(m.r[j]);
  }
  auto pushMask = [](u32 mask, const u8* tbl, u8 n, Vec<u32>& out) {
    for (u32 k = 0; k < n; k++)
      if (mask >> k & 1)
        out.push(tbl[k]);
  };
  if (m.op == c.entry) {
    pushMask(m.aux, c.regs, c.nbits, defs);
    return true;
  }
  if (m.op == c.call || m.op == c.callr) {
    pushMask(m.aux, c.regs, c.nbits, uses);
    pushMask(c.callDefs, c.retRegs ? c.retRegs : c.regs, c.retRegs ? c.nret : c.nbits, defs);
    clobber = true;
    return true;
  }
  if (m.op == c.tail) {
    pushMask(m.aux, c.regs, c.nbits, uses);
    return true;
  }
  if (m.op == c.ret) {
    pushMask(m.aux, c.retRegs ? c.retRegs : c.regs, c.retRegs ? c.nret : c.nbits, uses);
    return true;
  }
  return false;
}

void asmOperands(const MFunc& f, const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  clobber = false;
  const AsmBlob& b = (*f.asms)[m.sym];
  for (u32 r : b.inRegs)
    uses.push(r);
  for (u32 r : b.outRegs)
    defs.push(r);
  for (u32 r : b.clobRegs)
    defs.push(r);
}

u32 MFunc::newVreg(u8 cls) {
  vclass.push(cls);
  return nvregs++;
}

[[gnu::noinline]] MInst& ISel::finish(MInst& m) {
  if (flagsCond && !(m.flags & MF_DBG) && writesFlags(m))
    flagsCond = nullptr;
  m.line = line;
  m.file = (u16)file;
  m.site = (u16)site;
  return m;
}

MInst& ISel::put(const MInst& m) {
  cb->insts.push(m);
  return finish(cb->insts.back());
}

MInst& ISel::putP(u16 op) { return finish(addInst(cb->insts, op)); }

MInst& ISel::putI(u16 op, u32 d, u32 a, i64 imm) { return finish(pushI(cb->insts, op, d, a, imm)); }

MInst& ISel::putIA(u16 op, u32 d, u32 a, i64 imm, u32 aux) {
  MInst& m = pushI(cb->insts, op, d, a, imm);
  m.aux = aux;
  return finish(m);
}

MInst& ISel::putR(u16 op, u32 d, u32 a, u32 b) { return finish(pushR(cb->insts, op, d, a, b)); }

MInst& ISel::putRA(u16 op, u32 d, u32 a, u32 b, u32 aux) {
  MInst& m = pushR(cb->insts, op, d, a, b);
  m.aux = aux;
  return finish(m);
}

MInst& ISel::putRI(u16 op, u32 d, u32 a, u32 b, i64 imm) {
  MInst& m = pushR(cb->insts, op, d, a, b);
  m.imm = imm;
  return finish(m);
}

MInst& ISel::putS(u16 op, u32 base, u32 val, i64 imm) { return finish(pushS(cb->insts, op, base, val, imm)); }

MInst& ISel::putSA(u16 op, u32 base, u32 val, i64 imm, u32 aux) {
  MInst& m = pushS(cb->insts, op, base, val, imm);
  m.aux = aux;
  return finish(m);
}

MInst& ISel::putU(u16 op, u32 d, i64 imm) { return finish(pushU(cb->insts, op, d, imm)); }

MInst& ISel::putR3(u16 op, u32 d, u32 a, u32 b, u32 c) { return finish(pushR3(cb->insts, op, d, a, b, c)); }

MInst& ISel::putFrame(u16 op, u32 d, u32 base, u32 slot, i64 imm) {
  MInst& m = pushI(cb->insts, op, d, base, imm);
  m.flags = MF_FRAME;
  m.sym = slot;
  return finish(m);
}

MInst& ISel::putSym(u16 op, u32 d, u32 sym) {
  MInst& m = addInst(cb->insts, op);
  m.nd = 1;
  m.r[0] = d;
  m.sym = sym;
  return finish(m);
}

MInst& ISel::putBr(u16 op, u32 sym) {
  MInst& m = addInst(cb->insts, op);
  m.sym = sym;
  return finish(m);
}

MInst& ISel::putBr1(u16 op, u32 a, u32 sym) {
  MInst& m = addInst(cb->insts, op);
  m.nu = 1;
  m.r[0] = a;
  m.sym = sym;
  return finish(m);
}

MInst& ISel::putBr2(u16 op, u32 a, u32 b, u32 sym) {
  MInst& m = addInst(cb->insts, op);
  m.nu = 2;
  m.r[0] = a;
  m.r[1] = b;
  m.sym = sym;
  return finish(m);
}

MInst& ISel::put2(u16 op, u32 d, u32 b) { return putR(op, d, d, b); }

MInst& ISel::put2A(u16 op, u32 d, u32 b, u32 aux) { return putRA(op, d, d, b, aux); }

MInst& ISel::put2i(u16 op, u32 d, i64 imm) { return putI(op, d, d, imm); }

bool ISel::writesFlags(const MInst& m) {
  if (m.op == OP_ASM)
    return true;
  SchedInfo& s = flagsSi;
  s.reset();
  tgt->schedInfo(m, s);
  for (u32 r : s.defs)
    if (r == tgt->flagsRes())
      return true;
  if (s.cls == OC_NONE)
    return true;
  flagsUses.clear();
  flagsDefs.clear();
  bool clob = false;
  instOperands(*tgt, mf, m, flagsUses, flagsDefs, clob);
  return clob;
}

u32 ISel::v(Inst* i) {
  if (i == physTmp)
    return physReg;
  if (folded[i->id] >= F_MEM)
    fatal("internal: '%s' is folded into memory operands", opName(i->op));
  if (!vr[i->id])
    vr[i->id] = newV(cls(i));
  return vr[i->id];
}

void ISel::stdEntry(u16 opEntry) {
  u32 aux = 0;
  for (ArgLoc& l : f.abi.locs)
    if (!l.stack)
      aux |= abiArgBit(l);
  putP(opEntry).aux = aux;
}

void ISel::stdCall(Inst* i, u16 opCall, u16 opCallR) {
  const CallSig& g = callSig(i);
  u32 first = i->op == Op::CallInd ? 1 : 0, tgt = first ? abiReg(i->args[0]) : 0;
  Vec<u32> av;
  for (u32 k = first; k < i->args.n; k++)
    av.push(abiReg(i->args[k]));
  const Vec<ArgLoc>& al = g.locs;
  if (g.argStack > mf.outArgs)
    mf.outArgs = g.argStack;
  MInst c = mP(first ? opCallR : opCall);
  for (u32 k = 0; k < av.n; k++)
    if (al[k].stack)
      abiStoreArg(al[k], av[k], i->args[k + first]->ty, false);
  c.aux = abiMoveArgs(i, first, av, al, false);
  if (first)
    abiCallInd(c, tgt);
  else
    abiCallDir(c, (u32)i->imm);
  put(c);
  mf.hasCalls = true;
  if (i->ty != IT_VOID && hasRealUser(i))
    abiMoveRet(v(i), g.rets[0], i->ty);
}

void ISel::stdTailCall(Inst* i, u16 opTail) {
  const CallSig& g = callSig(i);
  Vec<u32> av;
  for (Inst* a : i->args)
    av.push(abiReg(a));
  const Vec<ArgLoc>& al = g.locs;
  for (u32 k = 0; k < av.n; k++)
    if (al[k].stack)
      abiStoreArg(al[k], av[k], i->args[k]->ty, true);
  u32 aux = abiMoveArgs(i, 0, av, al, true);
  MInst& c = putP(opTail);
  c.aux = aux;
  c.sym = (u32)i->imm;
}

void ISel::stdRet(Inst* i, u16 opRet) {
  u32 aux = 0;
  for (u32 k = 0; k < i->args.n; k++) {
    const ArgLoc& l = f.abi.rets[k];
    copyTo(abiRetReg(l), i->args[k]);
    aux |= abiRetBit(l);
  }
  putP(opRet).aux = aux;
}

void ISel::selectAsm(Inst* i) {
  const AsmBlob& b = M.asms[(u32)i->imm];
  for (u32 k = 0; k < b.inRegs.n; k++) {
    copyTo(b.inRegs[k], i->args[k]);
    mf.usedRegs.set(b.inRegs[k]);
  }
  MInst& m = putP(OP_ASM);
  m.sym = (u32)i->imm;
  m.flags = b.vol ? MF_VOL : 0;
  for (u32 r : b.outRegs)
    mf.usedRegs.set(r);
  for (u32 r : b.clobRegs)
    mf.usedRegs.set(r);
  auto copyFromPhys = [&](u32 dst, u32 phys, u8 ty) {
    Inst tmp;
    tmp.op = Op::Arg;
    tmp.ty = ty;
    tmp.id = 0;
    physTmp = &tmp;
    physReg = phys;
    copyTo(dst, &tmp);
    physTmp = nullptr;
  };
  if (b.outRegs.n >= 1 && i->ty != IT_VOID)
    copyFromPhys(v(i), b.outRegs[0], i->ty);
  for (Inst* u : i->users)
    if (!u->dead && u->op == Op::CallRes)
      copyFromPhys(v(u), b.outRegs[(u32)u->imm], u->ty);
}

Inst* ISel::carryUser(Inst* s) {
  for (Inst* u : s->users)
    if ((u->op == ::Op::AddC || u->op == ::Op::SubC) && u->args[2] == s)
      return u;
  return nullptr;
}

static bool peelableOr(Inst* a) {
  if (a->op != Op::Or || !ISel::isC(a->args[1]))
    return false;
  Inst* s = a->args[0];
  return s->op == Op::Shl && ISel::isC(s->args[1]) && (u64)s->args[1]->imm < 32 &&
         (u64)a->args[1]->imm < (1ull << (u32)s->args[1]->imm);
}

RIVR_NOINLINE bool ISel::onlyAddresses(Inst* x) {
  for (Inst* u : x->users) {
    if (u->op == Op::DbgValue || u->op == Op::Add)
      continue;
    if (((u->op == Op::Shl && isC(u->args[1])) || peelableOr(u)) && u->args[0] == x && onlyAddresses(u))
      continue;
    bool mem = u->op == Op::Load || u->op == Op::VLoad || u->op == Op::Store || u->op == Op::VStore;
    if (!mem || u->args[0] != x || (u->args.n > 1 && u->args[1] == x))
      return false;
  }
  return true;
}

Inst* ISel::peel(Inst* a, i64& d, bool top) {
  i64 nd;
  while ((a->op == Op::Add || (peelableOr(a) && !folded[a->id])) && (!insAt.n || !insAt[a->id]) && isC(a->args[1]) &&
         (top || onlyAddresses(a)) && !condUser(a) && !__builtin_add_overflow(d, a->args[1]->imm, &nd) && dispOk(nd)) {
    top = false;
    d = nd;
    a = a->args[0];
  }
  return a;
}

bool ISel::stepped(Inst* a) {
  for (Inst* u : a->users)
    if (u->op == Op::Phi)
      return true;
  return false;
}

ISel::Addr ISel::address(Inst* a, u32 size, bool self) {
  Addr r;
  Inst* top = a;
  // an induction step is computed anyway: an access (not self, the sum
  // itself) takes it, so its operand need not live on (and an update
  // form may compute it)
  a = peel(a, r.disp, self || !stepped(a));
  if (a->op == Op::Slot) {
    r.slot = (i32)a->imm;
    return r;
  }
  r.base = a;
  // the step an update form computes is the base, its operands need not live on
  if (a->op == Op::Add && folded[a->id] == F_EXT32)
    return r;
  if (foldsData && a->op == Op::Add)
    a = peelData(a, r.disp, a == top);
  r.base = a;
  u32 shifts = indexShifts(size);
  if (!shifts || a->op != Op::Add || condUser(a) || (insAt.n && insAt[a->id]) || (a != top && !onlyAddresses(a)))
    return r;
  // a sum with a constant left whole (needed elsewhere) is the base
  i64 nd;
  if (isC(a->args[1]) && !__builtin_add_overflow(r.disp, a->args[1]->imm, &nd) && dispOk(nd))
    return r;
  auto shifted = [&](Inst* y, i64& d, u32& s) -> Inst* {
    i64 td = d;
    Inst* p = indexDisp() ? peel(y, td) : y;
    if (p->op == Op::Shl && isC(p->args[1]) && (u64)p->args[1]->imm < 32 && (shifts >> (u32)p->args[1]->imm & 1)) {
      d = td;
      s = (u32)p->args[1]->imm;
      return p->args[0];
    }
    return nullptr;
  };
  for (u32 k = 0; k < 2; k++) {
    // a shifted operand is the index, a slot only a base
    Inst *x = a->args[k], *b = a->args[1 - k];
    i64 d = r.disp;
    u32 s = 0;
    if (Inst* sx = shifted(x, d, s)) {
      x = sx;
    } else {
      i64 td = d;
      u32 ts = 0;
      if (!k && shifted(b, td, ts))
        continue;
      if (!(shifts & 1))
        continue;
    }
    // (j + c) << s is j << s plus c << s, unless j + c is computed anyway
    // (an induction variable's next value): then j would stay live too
    if (x->op == Op::Add && isC(x->args[1]) && onlyAddresses(x) && indexDisp() && !condUser(x) &&
        !__builtin_add_overflow(d, (i64)((u64)x->args[1]->imm << s), &nd) && dispOk(nd)) {
      d = nd;
      x = x->args[0];
    }
    if (x->op == Op::Slot || absorbed(x))
      continue;
    if (indexDisp())
      b = peel(b, d);
    if (absorbed(b))
      continue;
    // without displacements a slot base becomes a register, sp + offset
    bool slot = b->op == Op::Slot && indexDisp();
    if (d && !indexDisp())
      continue;
    r.base = slot ? nullptr : b;
    r.slot = slot ? (i32)b->imm : -1;
    r.index = x;
    r.shift = s;
    r.disp = d;
    return r;
  }
  return r;
}

bool ISel::updateOk(Inst* m, Inst* u, i64 c, bool pre) {
  bool st = m->op == Op::Store, fp = isFloatTy(st ? m->args[1]->ty : m->ty);
  return isC(u->args[1]) ? M.addr.update(m->size, st, c, pre, fp) : M.addr.updateReg(m->size, st, pre, fp);
}

bool ISel::stepAdd(Inst* u) {
  if (u->op != Op::Add || carryUser(u) || condUser(u))
    return false;
  Inst* s = u->args[1];
  return isC(s) || (s != u->args[0] && s->ty == IT_W && s->bb != u->bb && !fixedAddr(s) && !folded[s->id]);
}

bool ISel::matchFunnelShift(Inst* i, Inst*& hi, Inst*& lo, u32& k, bool& w32) {
  if (i->op != Op::Or || i->ty != IT_W || i->args.n != 2)
    return false;
  for (u32 side = 0; side < 2; side++) {
    Inst *sr = i->args[side], *sl = i->args[1 - side];
    if (sr->op != Op::ShrL || sl->op != Op::Shl || !isC(sr->args[1]) || !isC(sl->args[1]))
      continue;
    u64 rk = (u64)sr->args[1]->imm, lk = (u64)sl->args[1]->imm;
    if (M.wordBits == 64 && rk >= 1 && rk < 64 && lk == 64 - rk) {
      lo = sr->args[0];
      hi = sl->args[0];
      k = (u32)rk;
      w32 = false;
      return true;
    }
    if (rk >= 1 && rk < 32 && lk == 32 - rk) {
      if (M.wordBits == 32 ||
          ((sr->args[0]->zeroAbove && sr->args[0]->zeroAbove <= 32) && ((i->lowBits && i->lowBits <= 32) || fuse32(i)))) {
        lo = sr->args[0];
        hi = sl->args[0];
        k = (u32)rk;
        w32 = true;
        return true;
      }
    }
  }
  return false;
}

bool ISel::bitField(Inst* i, u32 bits, Inst*& x, u32& lsb, u32& width, bool& sgn) {
  if (i->ty != IT_W || !i->args.n)
    return false;
  Inst* a = i->args[0];
  auto shift = [&](Inst* s, u32& n) {
    bool ok = isC(s->args[1]) && (u64)s->args[1]->imm - 1 < bits - 1;
    n = ok ? (u32)s->args[1]->imm : 0;
    return ok;
  };
  u32 w = 0, l = 0;
  sgn = i->op == Op::SExt;
  if (i->op == Op::And && isC(i->args[1]) && i->args[1]->imm > 0 && !((u64)i->args[1]->imm & ((u64)i->args[1]->imm + 1)))
    w = 64 - __builtin_clzll((u64)i->args[1]->imm);
  else if (i->op == Op::ZExt || i->op == Op::SExt)
    w = (u32)i->imm;
  else if ((i->op == Op::ShrL || i->op == Op::ShrA) && a->op == Op::Shl && shift(a, l) && shift(i, lsb) && l <= lsb) {
    x = a->args[0];
    sgn = i->op == Op::ShrA;
    width = bits - lsb;
    lsb -= l;
    return true;
  } else if (i->op == Op::ShrL && shift(i, lsb)) {
    u32 aw = 0;
    if (a->op == Op::ZExt)
      aw = (u32)a->imm;
    else if (a->op == Op::And && isC(a->args[1]) && a->args[1]->imm > 0 && !((u64)a->args[1]->imm & ((u64)a->args[1]->imm + 1)))
      aw = 64 - __builtin_clzll((u64)a->args[1]->imm);
    if (aw > lsb && aw < bits) {
      x = a->args[0];
      sgn = false;
      width = aw - lsb;
      return true;
    }
  } else if (i->op == Op::ShrA && a->op == Op::SExt && shift(i, lsb) && (u32)a->imm > lsb && (u32)a->imm < bits) {
    x = a->args[0];
    sgn = true;
    width = (u32)a->imm - lsb;
    return true;
  }
  if (!w || w >= bits || (a->op != Op::ShrL && a->op != Op::ShrA) || !shift(a, lsb))
    return false;
  // the field reaching past the top: a mask of a logical shift or the
  // sign extension of an arithmetic one only repeats the shift
  if (lsb + w > bits && (a->op == Op::ShrL) == !sgn)
    w = bits - lsb;
  x = a->args[0];
  width = w;
  return lsb + w <= bits;
}

void ISel::insSources(Inst* b, u64 V, Vec<InsSrc>& out) {
  u32 W = M.wordBits;
  u64 all = lowOnes(W);
  i32 sh = 0;
  auto at = [&](u64 m) { return (sh >= 0 ? m << sh : m >> -sh) & all; };
  for (Inst* c = b; V && c->ty == IT_W && (u32)(sh < 0 ? -sh : sh) < W;) {
    out.push(InsSrc{c, V & at(c->zeroAbove ? lowOnes(c->zeroAbove) : all), sh});
    Inst* s = c->args.n ? c->args[0] : nullptr;
    u64 n = s ? (u64)c->args[c->args.n - 1]->imm : 0;
    if (c->op == Op::And && isC(c->args[1]) && !isC(s))
      V &= at(n);
    else if (c->op == Op::Shl && isC(c->args[1]) && n < W) {
      V &= at(all & ~lowOnes((u32)n));
      sh += (i32)n;
    } else if (c->op == Op::ShrL && isC(c->args[1]) && n < W) {
      V &= at(lowOnes(W - (u32)n));
      sh -= (i32)n;
    } else if (c->op == Op::ZExt)
      V &= at(lowOnes((u32)c->imm));
    else if (c->op != Op::SExt || (V & ~at(lowOnes((u32)c->imm))))
      break;
    c = s;
  }
}

bool ISel::sameAt(Inst* a, Inst* u, u64 m) {
  auto ext = [&](Inst* e, Inst* o) {
    return (e->op == Op::ZExt || e->op == Op::SExt) && e->args[0] == o && !(m & ~lowOnes((u32)e->imm));
  };
  return a == u || ext(a, u) || ext(u, a);
}

static u64 knownZeroBits(Inst* v, u32 W, u32 depth = 0) {
  u64 all = ISel::lowOnes(W);
  u64 z = v->zeroAbove && v->zeroAbove < W ? (~ISel::lowOnes(v->zeroAbove) & all) : 0;
  if (depth >= 6 || v->ty != IT_W)
    return z;
  switch (v->op) {
  case Op::Const: return ~(u64)v->imm & all;
  case Op::ZExt: return z | (~ISel::lowOnes((u32)v->imm) & all);
  case Op::And:
    return z | knownZeroBits(v->args[0], W, depth + 1) | knownZeroBits(v->args[1], W, depth + 1);
  case Op::Or:
  case Op::Xor:
    return z | (knownZeroBits(v->args[0], W, depth + 1) & knownZeroBits(v->args[1], W, depth + 1));
  case Op::Shl:
    if (ISel::isC(v->args[1]) && (u64)v->args[1]->imm < W) {
      u32 s = (u32)v->args[1]->imm;
      return z | ISel::lowOnes(s) | ((knownZeroBits(v->args[0], W, depth + 1) << s) & all);
    }
    return z;
  case Op::ShrL:
    if (ISel::isC(v->args[1]) && (u64)v->args[1]->imm < W) {
      u32 s = (u32)v->args[1]->imm;
      return z | (~ISel::lowOnes(W - s) & all) | (knownZeroBits(v->args[0], W, depth + 1) >> s);
    }
    return z;
  default: return z;
  }
}

bool ISel::bitInsert(Inst* i, Insert& r) {
  if (i->ty != IT_W || (i->op != Op::Or && i->op != Op::Xor && i->op != Op::Add))
    return false;
  if (i->op == Op::Add)
    for (Inst* u : i->users)
      if (!u->dead && u->op == Op::AddC && u->args.n > 2 && u->args[2] == i)
        return false;
  u32 W = M.wordBits;
  u64 all = lowOnes(W), dem = i->lowBits ? lowOnes(i->lowBits) : all;
  Vec<InsSrc>& src = insSrc;
  for (u32 k = 0; k < 2; k++) {
    Inst *a = i->args[k], *b = i->args[1 - k], *x = nullptr;
    u64 C = 0, K = 0;
    bool konst = isC(b);
    src.clear();
    if (a->op == Op::And && isC(a->args[1]) && !isC(a->args[0]) && realUsers(a) == 1) {
      x = a->args[0];
      C = (u64)a->args[1]->imm & all;
      if (konst)
        K = (u64)b->imm & all;
      else
        insSources(b, all, src);
    } else if (i->op == Op::Xor && b->op == Op::And && isC(b->args[1]) && b->args[0]->op == Op::Xor && realUsers(b) == 1 &&
               realUsers(b->args[0]) == 1) {
      Inst* d = b->args[0];
      C = ~(u64)b->args[1]->imm & all;
      for (u32 j = 0; j < 2 && !x; j++)
        if (sameAt(a, d->args[j], ~C & all)) {
          x = a;
          insSources(d->args[1 - j], ~C & all, src);
          // a zero extension of x is a mask of it
          if (a->op == Op::ZExt && a->args[0] == d->args[j] && realUsers(a) == 1) {
            x = d->args[j];
            C &= lowOnes((u32)a->imm);
          }
        }
      konst = false;
    }
    bool noMask = false;
    if (!x && !konst && realUsers(b) == 1) {
      x = a;
      C = all;
      noMask = true;
      insSources(b, all, src);
    }
    if (!x || !inReg(x) || !inReg(b) || (!konst && !src.n))
      continue;
    u64 xz = knownZeroBits(x, W);
    for (u32 bits = W; bits >= 32; bits = bits == 64 ? 32 : 0) {
      u64 low = lowOnes(bits), up = all & ~low;
      for (u32 c = konst ? 1 : src.n; c-- > 0;) {
        if (noMask && src[c].y == b)
          continue;
        u64 F = (konst ? K : src[c].V) & dem;
        if (konst) {
          F |= ~C & ~xz & dem & low;
          if (F)
            F = lowOnes(64 - __builtin_clzll(F)) & ~lowOnes(__builtin_ctzll(F));
        }
        u32 lsb = F ? __builtin_ctzll(F) : 0, w = F ? 64 - __builtin_clzll(F) - lsb : 0;
        if (!F || F != (lowOnes(lsb + w) & ~lowOnes(lsb)) || (F & up) || (F & C & ~xz & dem) ||
            (~F & low & ~C & ~xz & dem))
          continue;
        i32 off = konst ? 0 : (i32)lsb - src[c].sh;
        if (off < 0 || (u32)off + w > bits || (!konst && !inReg(src[c].y)))
          continue;
        r = Insert();
        r.x = x;
        r.y = konst ? nullptr : src[c].y;
        r.bits = bits;
        r.lsb = lsb;
        r.width = w;
        r.off = (u32)off;
        r.k = konst ? (i64)((K >> lsb) & lowOnes(w)) : 0;
        r.up0 = !(C & ~xz & dem & up);
        r.upx = !(~C & ~xz & dem & up);
        if (insertOk(r))
          return true;
      }
    }
  }
  return false;
}

void ISel::absorb(Inst* n, Inst* i, const Insert& r) {
  bool part = n->op == Op::And || n->op == Op::Shl || n->op == Op::ShrL || n->op == Op::ZExt || n->op == Op::SExt || n->op == Op::Xor;
  if (n == r.x || n == r.y || !part || n->bb != i->bb || realUsers(n) != 1 || folded[n->id])
    return;
  folded[n->id] = F_INS;
  for (Inst* a : n->args)
    absorb(a, i, r);
}

void ISel::insertions(Block* b) {
  if (!M.level || !hasInsert())
    return;
  for (Inst* i : b->insts) {
    Insert r;
    // a sum whose carry is read stays an addition
    if (i->dead || folded[i->id] || (bitIdx.n && bitIdx[i->id]) || carryUser(i) || !bitInsert(i, r))
      continue;
    ins.push(r);
    insAt[i->id] = ins.n;
    for (Inst* a : i->args)
      absorb(a, i, r);
  }
}

Inst* ISel::bitNum(Inst* n) {
  u32 W = M.wordBits, lg = __builtin_ctz(W);
  for (;;)
    if ((n->op == Op::ZExt || n->op == Op::SExt) && (u32)n->imm >= lg)
      n = n->args[0];
    else if (n->op == Op::And && isC(n->args[1]) && ((u64)n->args[1]->imm & (W - 1)) == W - 1)
      n = n->args[0];
    else
      return n;
}

Inst* ISel::oneShl(Inst* b, bool inv, u32& w, bool& sgn) {
  w = 0;
  if (b->op == Op::ZExt || b->op == Op::SExt) {
    w = (u32)b->imm;
    sgn = b->op == Op::SExt;
    b = b->args[0];
  }
  if (inv && b->op != Op::Not)
    return nullptr;
  if (inv)
    b = b->args[0];
  return b->op == Op::Shl && isC(b->args[0]) && b->args[0]->imm == 1 ? b->args[1] : nullptr;
}

bool ISel::lowBit(Inst* i, Inst* x, Inst* b, bool c32, Bit& r) {
  u64 all = lowOnes(M.wordBits);
  if ((x->op == Op::ZExt || x->op == Op::SExt) && b->op == x->op && b->imm == x->imm) {
    r.ext = (u8)x->imm;
    r.sgn = x->op == Op::SExt;
    x = x->args[0];
    b = b->args[0];
  }
  bool dec = b->op == Op::Add && b->args[0] == x && isC(b->args[1]) && ((u64)b->args[1]->imm & all) == all;
  bool neg = (b->op == Op::Sub && isK0(b->args[0]) && b->args[1] == x) || (b->op == Op::Neg && b->args[0] == x);
  if (i->op == Op::And && (dec || neg))
    r.kind = dec ? Bit::LCLR : Bit::LISO;
  else if (i->op == Op::Xor && dec)
    r.kind = Bit::LMSK;
  else
    return false;
  r.x = x;
  // a 32-bit compare with 0 tests the low half
  if (r.cond && c32 && !r.ext) {
    r.ext = 32;
    r.sgn = false;
  }
  return true;
}

bool ISel::singleBit(Inst* i, Bit& r) {
  if (i->ty != IT_W || (i->op != Op::Or && i->op != Op::Xor && i->op != Op::And))
    return false;
  u32 W = M.wordBits;
  u64 all = lowOnes(W);
  Inst* c = realUsers(i) == 1 ? realUser(i) : nullptr;
  bool eq = c && (c->op == Op::Eq || c->op == Op::Ne) && (isK0(c->args[0]) || isK0(c->args[1]));
  // tested by its compare with 0, or a condition the target tests (F_AND)
  bool cond = i->op == Op::And && c && (eq || folded[i->id] == F_AND);
  bool c32 = eq && c->imm == 32;
  for (u32 j = 0; j < 2; j++) {
    Inst *x = i->args[j], *b = i->args[1 - j];
    r = Bit();
    r.x = x;
    r.cond = cond;
    if (lowBit(i, x, b, c32, r))
      return true;
    r = Bit();
    r.x = x;
    r.cond = cond;
    // (x >> n) & 1; a constant n below an extension's width reads x's bit
    if (i->op == Op::And && isC(b) && ((u64)b->imm & all) == 1 && (x->op == Op::ShrL || x->op == Op::ShrA)) {
      r.kind = Bit::EXT;
      r.x = x->args[0];
      if (!isC(x->args[1])) {
        r.n = bitNum(x->args[1]);
        return true;
      }
      r.k = (u32)x->args[1]->imm & (W - 1);
      while ((r.x->op == Op::ZExt || r.x->op == Op::SExt) && r.k < r.x->imm)
        r.x = r.x->args[0];
      return true;
    }
    if (isC(b) && !isFloatTy(b->ty)) {
      u64 v = (u64)b->imm & all, nv = ~v & all;
      if (i->op != Op::And && isPow2(v))
        r.kind = i->op == Op::Or ? Bit::SET : Bit::INV;
      else if (i->op == Op::And && isPow2(nv))
        r.kind = Bit::CLR;
      else if (i->op == Op::And && cond && isPow2(v) && (!c32 || v >> 32 == 0))
        r.kind = Bit::TEST;
      else
        continue;
      r.k = log2u(r.kind == Bit::CLR ? nv : v);
      return true;
    }
    u32 w;
    bool sgn = false;
    Inst* n = oneShl(b, i->op == Op::And, w, sgn);
    if (n)
      r.kind = i->op == Op::Or ? Bit::SET : i->op == Op::Xor ? Bit::INV
                                                             : Bit::CLR;
    else if (cond && !c32 && (n = oneShl(b, false, w, sgn)))
      r.kind = Bit::TEST;
    else
      continue;
    r.n = bitNum(n);
    // op(ext(x), ext(1 << n)) is ext(op(x, 1 << n)); zero-extended x has
    // nothing to clear or test above w bits
    if (w) {
      bool same = sgn ? x->op == Op::SExt && x->imm <= w : x->zeroAbove && x->zeroAbove <= w;
      if (w >= W || !same || (sgn && r.kind == Bit::TEST))
        continue;
      r.ext = (u8)(sgn || (r.kind != Bit::CLR && r.kind != Bit::TEST) ? w : 0);
      r.sgn = sgn;
      if (i->lowBits && i->lowBits <= w)
        r.ext = 0;
    }
    return true;
  }
  return false;
}

void ISel::absorbBit(Inst* p, Inst* i, const Bit& r) {
  if (p == r.x || p == r.n || isC(p) || p->bb != i->bb || realUsers(p) != 1 || folded[p->id])
    return;
  folded[p->id] = F_BIT;
  for (Inst* a : p->args)
    absorbBit(a, i, r);
}

void ISel::singleBits(Block* b) {
  if (!M.level || !hasBit())
    return;
  for (Inst* i : b->insts) {
    Bit r;
    if (i->dead || (folded[i->id] && folded[i->id] != F_AND) || !singleBit(i, r) || !inReg(r.x) || (r.n && !inReg(r.n)))
      continue;
    // an and its compare tests (F_AND) is a test of the bit there
    if ((folded[i->id] == F_AND && r.kind != Bit::EXT && r.kind != Bit::TEST && (r.kind < Bit::LCLR || !r.cond)) || !bitOk(i, r))
      continue;
    bits.push(r);
    bitIdx[i->id] = bits.n;
    for (Inst* a : i->args)
      absorbBit(a, i, r);
  }
}

u64 ISel::laneMax(Inst* x, u32 depth) {
  u32 bits = 8 * laneBytes(x->ty);
  u64 all = bits >= 64 ? ~0ull : (1ull << bits) - 1, a, b;
  if (!depth)
    return all;
  auto arg = [&](u32 k) { return laneMax(x->args[k], depth - 1); };
  // a constant lane (~0: none)
  auto con = [&](Inst* s) {
    Inst* c = s->op == Op::VSplat ? s->args[0] : s;
    return isC(c) ? (u64)c->imm & all : ~0ull;
  };
  switch (x->op) {
  case Op::VLoad:
  case Op::VUnpack:
    return !x->sign && (x->op == Op::VUnpack || !x->imm) && x->size && x->size < laneBytes(x->ty) ? (1ull << 8 * x->size) - 1 : all;
  case Op::VSplat: return con(x) <= all ? con(x) : all;
  case Op::Add:
    a = arg(0), b = arg(1);
    return a <= all - b ? a + b : all;
  case Op::Sub: return con(x->args[0]) <= all && arg(1) <= con(x->args[0]) ? con(x->args[0]) : all;
  case Op::Mul:
    a = arg(0), b = arg(1);
    return a && b > all / a ? all : a * b;
  case Op::And:
    a = arg(0), b = arg(1);
    return a < b ? a : b;
  case Op::ShrL: return con(x->args[1]) < bits ? arg(0) >> con(x->args[1]) : all;
  // the lane bytes a constant control fills, with those of the or'ed operand
  case Op::VPerm: {
    Inst* c = x->args[1];
    if (c->op != Op::VLoad || c->args[0]->op != Op::Global)
      return all;
    const Global& g = M.globals[(u32)c->args[0]->imm];
    u32 L = bits / 8;
    if (g.sect != Global::RODATA || !g.data.n || (M.vec.bytes && g.data.n < M.vec.bytes))
      return all;
    u32 n = M.vec.bytes && M.vec.bytes < g.data.n ? M.vec.bytes : g.data.n;
    u64 m = x->args.n > 2 ? arg(2) : 0;
    for (u32 k = 0; k < n; k++)
      if (g.data[k] < 0x80)
        m |= 0xffull << 8 * (M.bigEndian ? L - 1 - k % L : k % L);
    for (u32 sh = 1; sh < 64; sh *= 2)
      m |= m >> sh;
    return m & all;
  }
  case Op::VNarrow:
    a = arg(0), b = arg(1);
    return a <= all && b <= all ? (a > b ? a : b) : all;
  default: return all;
  }
}

bool ISel::uses(Inst* x, Inst* v) {
  for (Inst* a : x->args)
    if (a == v)
      return true;
  return false;
}

ISel::Update ISel::findUpdate(Inst* m) {
  Update r;
  Inst* a = m->args[0];
  bool st = m->op == Op::Store;
  if (!M.level || m->vol)
    return r;
  u32 mk = at[m->id];
  if (stepAdd(a) && a->bb == m->bb && !folded[a->id] && !fixedAddr(a->args[0]) && !onlyAddresses(a) &&
      !(st && (m->args[1] == a || m->args[1] == a->args[0])) && updateOk(m, a, stepC(a), true)) {
    u32 ak = at[a->id];
    if (ak < mk) {
      bool first = true;
      for (Inst* x : a->users)
        if (!x->dead && x->op != Op::DbgValue && x->bb == m->bb && at[x->id] > ak && at[x->id] < mk) {
          first = false;
          break;
        }
      if (first) {
        r.u = a;
        r.p = a->args[0];
        r.pre = true;
        return r;
      }
    }
  }
  if (fixedAddr(a))
    return r;
  for (Inst* u : a->users) {
    if (!stepAdd(u) || u->bb != m->bb || u->args[0] != a || folded[u->id] || onlyAddresses(u) ||
        (st && (m->args[1] == u || m->args[1] == a)) || !updateOk(m, u, stepC(u), false))
      continue;
    u32 uk = at[u->id];
    if (uk <= mk)
      continue;
    bool later = false;
    for (Inst* x : a->users)
      if (!x->dead && (x->op == Op::Load || x->op == Op::Store) && x->args[0] == a && x->bb == m->bb &&
          at[x->id] > mk && at[x->id] < uk) {
        later = true;
        break;
      }
    if (!later) {
      r.u = u;
      r.p = a;
      return r;
    }
  }
  return r;
}

void ISel::updates(Block* b) {
  if (!M.level || !(M.addr.post | M.addr.pre))
    return;
  for (Inst* m : b->insts) {
    updStep[m->id] = nullptr;
    if (m->dead || (m->op != Op::Load && m->op != Op::Store) || folded[m->id] ||
        (m->op == Op::Store && folded[m->args[1]->id] == F_RMW))
      continue;
    Update r = findUpdate(m);
    if (r.u) {
      updStep[m->id] = r.u;
      folded[r.u->id] = F_EXT32;
    }
  }
}

ISel::Update ISel::update(Inst* m) {
  Update r;
  r.u = updStep.n > m->id ? updStep[m->id] : nullptr;
  if (!r.u)
    return r;
  r.pre = m->args[0] == r.u;
  r.p = r.pre ? r.u->args[0] : m->args[0];
  r.c = stepC(r.u);
  r.s = isC(r.u->args[1]) ? nullptr : r.u->args[1];
  updStep[m->id] = nullptr;
  return r;
}

void ISel::updateRegs(MInst& m, const Update& r, bool store) {
  u32 nb = v(r.u);
  copyTo(nb, r.p);
  if (store) {
    m.nd = 1;
    m.nu = 2;
    m.r[2] = m.r[1];
    m.r[0] = m.r[1] = nb;
    m.flags |= MF_SIDE;
  } else {
    m.nd = 2;
    m.nu = 1;
    m.r[1] = m.r[2] = nb;
  }
  if (r.s)
    m.r[m.nd + m.nu++] = v(r.s);
}

Inst* ISel::peelData(Inst* a, i64& d, bool top) {
  i64 e = d, ne;
  Inst* x = a;
  while (x->op == Op::Add && isC(x->args[1]) && (top || onlyAddresses(x))) {
    if (__builtin_add_overflow(e, x->args[1]->imm, &ne))
      return a;
    top = false;
    e = ne;
    x = x->args[0];
  }
  if (x->op != Op::Global || (i64)(i32)e != e)
    return a;
  d = e;
  return x;
}

void ISel::findLoops() {
  u32 nb = f.blocks.n;
  inLoop.resize(nb);
  if (!nb)
    return;
  Vec<u8> st;
  st.resize(nb);
  Vec<u32> stk, cur, work;
  stk.push(0);
  cur.push(0);
  st[0] = 1;
  while (stk.n) {
    u32 u = stk.back();
    auto& succs = f.blocks[u]->succs;
    if (cur.back() < succs.n) {
      u32 v = succs[cur.back()++]->id;
      if (!st[v]) {
        st[v] = 1;
        stk.push(v);
        cur.push(0);
      } else if (st[v] == 1) {
        inLoop[v] = 1;
        if (u != v && !inLoop[u]) {
          inLoop[u] = 1;
          work.push(u);
        }
        while (work.n) {
          u32 w = work.back();
          work.pop();
          for (Block* p : f.blocks[w]->preds)
            if (p->id != v && (p->id != 0 || v == 0) && !inLoop[p->id]) {
              inLoop[p->id] = 1;
              work.push(p->id);
            }
        }
      }
    } else {
      st[u] = 2;
      stk.pop();
      cur.pop();
    }
  }
}

void ISel::dataUse(Inst* g, u32 c) {
  u32 k = (u32)g->imm;
  if (gMark[k] != stretch) {
    gMark[k] = stretch;
    gCost[k] = 0;
    gReg[k] = 0;
  }
  gCost[k] += c;
}

void ISel::dataCount(Inst* i) {
  bool mem = i->op == Op::Load || i->op == Op::VLoad || i->op == Op::Store || i->op == Op::VStore || i->op == Op::Prefetch;
  for (u32 j = 0; j < i->args.n; j++) {
    Inst* x = i->args[j];
    if (mem && !j) {
      Addr r = address(x, i->size);
      // an index register takes the whole address
      if (r.index && r.index->op == Op::Global)
        dataUse(r.index, 2);
      if (r.slot >= 0 || r.base->op != Op::Global)
        continue;
      bool scalar = (i->op == Op::Load || i->op == Op::Store) && !r.index;
      dataUse(r.base, !scalar || !dataFold(r.base, r.disp, i->size) ? 2 : dataNear(r.disp, i->size) ? 1
                                                                                                    : 0);
    } else if (x->op == Op::Global && !(i->op == Op::Add && !j && isC(i->args[1]) && onlyAddresses(i))) {
      dataUse(x, 2);
    }
  }
}

void ISel::dataStretch(Block* b, u32 k) {
  stretch++;
  for (; k < b->insts.n; k++) {
    Inst* i = b->insts[k];
    if (!i->dead && i->op != Op::DbgValue)
      dataCount(i);
    if (isCall(i))
      return;
  }
}

bool ISel::tryW32(u32 r, u32 from, bool fits, bool narrow) {
  u32 n = cb->insts.n;
  bool any = false;
  for (u32 k = from; k < n; k++) {
    MInst& m = cb->insts[k];
    if (m.flags & MF_DBG)
      continue;
    bool def = m.nd && m.r[0] == r, use = false;
    for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
      use |= m.r[j] == r;
    if (!def) {
      if (use)
        return false;
      continue;
    }
    bool last = true;
    for (u32 j = k + 1; j < n; j++)
      if (cb->insts[j].nd && cb->insts[j].r[0] == r)
        last = false;
    MInst c = m;
    if (!(fits && copy32(c)) && !w32(c, last))
      return false;
    any |= c.aux != m.aux || c.op != m.op;
  }
  if (narrow && !any)
    return false;
  for (u32 k = from; k < n; k++) {
    MInst& m = cb->insts[k];
    if ((m.flags & MF_DBG) || !m.nd || m.r[0] != r)
      continue;
    bool last = true;
    for (u32 j = k + 1; j < n; j++)
      if (cb->insts[j].nd && cb->insts[j].r[0] == r)
        last = false;
    // a copy before a two-address operation (its low half is enough), or
    // of a value that fits
    if (!((fits || (narrow && !last)) && copy32(m)))
      w32(m, last);
  }
  return true;
}

void ISel::narrow32(Inst* i, u32 from, bool fits) {
  if (i->id >= vr.n || !vr[i->id])
    return;
  u32 r = vr[i->id];
  if (!tryW32(r, from, fits, true) || fits)
    return;
  // Other users may still need the low bits. The narrowed definition
  // also supplies the target's extension without a separate instruction.
  for (Inst* u : i->users)
    if (u->op == ext32() && u->imm == 32 && u->bb == i->bb && !folded[u->id] && !vr[u->id]) {
      vr[u->id] = r;
      folded[u->id] = F_EXT32;
    }
}

RIVR_NOINLINE Inst* ISel::fuse32(Inst* i) {
  if (ext32() == Op::Const || M.wordBits != 64 || i->ty != IT_W)
    return nullptr;
  switch (i->op) {
  case Op::Add:
  case Op::Sub:
  case Op::Mul:
  case Op::Neg:
  case Op::Not:
  case Op::And:
  case Op::Or:
  case Op::Xor:
  case Op::Select:
    break;
  // a 32-bit shift takes its count modulo 32
  case Op::Shl:
    if ((isC(i->args[1]) && (u64)i->args[1]->imm < 32) || (i->args[1]->zeroAbove && i->args[1]->zeroAbove <= 5))
      break;
    return nullptr;
  // 32-bit rotates (FT_ROT32)
  case Op::RotL:
  case Op::RotR:
    if (i->imm == 32)
      break;
    return nullptr;
  // divisions of the low 32 bits (FT_DIV32)
  case Op::DivS:
  case Op::DivU:
  case Op::RemS:
  case Op::RemU:
    if (i->imm == 32)
      break;
    return nullptr;
  default: return nullptr;
  }
  Inst* x = nullptr;
  for (Inst* u : i->users) {
    if (u->op == Op::DbgValue)
      continue;
    if (x)
      return nullptr;
    x = u;
  }
  return x && x->op == ext32() && x->imm == 32 && x->bb == i->bb && !folded[x->id] ? x : nullptr;
}

const RmwForm* ISel::rmwOf(Op op) {
  for (u32 k = 0; k < nrmw; k++)
    if (rmw[k].op == op)
      return &rmw[k];
  return nullptr;
}

bool ISel::memUpdate(Inst* s, Inst* u, Inst* l) {
  const RmwForm* r = l->ty == IT_W && u->ty == IT_W ? rmwOf(u->op) : nullptr;
  return r && (r->commut || u->args[0] == l);
}

MInst ISel::rmwInst(Inst* s, Inst* u, bool imm) {
  const RmwForm* r = rmwOf(u->op);
  MInst m;
  m.op = imm ? r->mi : r->mr;
  m.msize = s->size;
  if (imm)
    m.aux = (u32)rmwOperand(u)->imm;
  return m;
}

const VecForm* ISel::vecOf(Op op, u8 ty) {
  if (!isVecTy(ty))
    return nullptr;
  for (u32 k = 0; k < nvec; k++)
    if (vec[k].op == op && (vec[k].lanes >> (ty - IT_V8) & 1))
      return &vec[k];
  return nullptr;
}

bool ISel::vecForm(Inst* i) {
  const VecForm* f = vecOf(i->op, i->ty);
  if (!f)
    return false;
  MInst m;
  m.op = f->mop;
  m.nd = 1;
  m.nu = 1;
  m.imm = f->imm;
  m.r[1] = memLoad(i->args[0]) ? 0 : v(i->args[0]);
  switch (f->shape) {
  case VS_BIN:
    m.nu = 2;
    m.r[2] = memLoad(i->args[1]) ? 0 : v(i->args[1]);
    break;
  case VS_REV:
    m.nu = 2;
    m.r[2] = m.r[1];
    m.r[1] = v(i->args[1]);
    break;
  case VS_SELF:
    m.nu = 2;
    m.r[2] = m.r[1];
    break;
  case VS_NEG:
    m.nu = 2;
    m.r[2] = m.r[1];
    m.r[1] = vecZero();
    break;
  case VS_SHIFT:
  case VS_ROTL:
  case VS_ROTR: {
    u32 bits = 8 * laneBytes(i->ty), c = (u32)i->args[1]->imm & (bits - 1);
    if (f->shape != VS_SHIFT && (f->shape == VS_ROTL) != (i->op == Op::RotL))
      c = (bits - c) & (bits - 1);
    m.imm |= c;
    break;
  }
  default: break;
  }
  m.r[0] = v(i);
  vecPut(m, *f, i);
  return true;
}

RIVR_NOINLINE bool ISel::privateObj(Inst* o) {
  if (o->op == Op::Global)
    return o->imm < M.escapes.n && !M.escapes[(u32)o->imm];
  if (!slotEsc.n) {
    slotEsc.assign(f.slots.n + 1, 0);
    for (Block* b : f.blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Slot && addressEscapes(i))
          slotEsc[(u32)i->imm] = 1;
  }
  return !slotEsc[(u32)o->imm];
}

bool ISel::keeps(Inst* w, Inst* l) {
  switch (w->op) {
  case Op::Call:
  case Op::CallInd:
  case Op::Syscall:
  case Op::Asm: {
    Inst* o = addrObject(l->args[0]);
    return readOnlyObject(M, o) || (o && o->op == Op::Slot && privateObj(o));
  }
  case Op::Load:
  case Op::VLoad: {
    if (!w->vol)
      return true;
    Inst* o = addrObject(l->args[0]);
    return readOnlyObject(M, o) || (o && privateObj(o));
  }
  case Op::Store:
  case Op::VStore: {
    if (w->vol) {
      Inst* o = addrObject(l->args[0]);
      if (!readOnlyObject(M, o) && !(o && privateObj(o)))
        return false;
    }
    return !mayAlias(M, w->args[0], w->op == Op::Store ? w->size : 0, l->args[0], l->op == Op::Load ? l->size : 0,
                     [&](Inst* x) { return privateObj(x); });
  }
  default: return true;
  }
}

RIVR_NOINLINE bool ISel::unchanged(Inst* l, u32 e) {
  const u32 BUDGET = 256;
  u32 n = 0;
  bool haveObj = false, calm = false;
  Inst* o = nullptr;
  auto getObj = [&]() {
    if (!haveObj) {
      o = addrObject(l->args[0]);
      calm = readOnlyObject(M, o) || (o && o->op == Op::Slot && privateObj(o));
      haveObj = true;
    }
  };
  for (u32 p = at[l->id] + 1; p < e; p++) {
    Inst* w = l->bb->insts[p];
    if (w->op == Op::DbgValue)
      continue;
    if (++n > BUDGET)
      return false;
    switch (w->op) {
    case Op::Call:
    case Op::CallInd:
    case Op::Syscall:
    case Op::Asm:
      getObj();
      if (!calm)
        return false;
      break;
    case Op::Load:
    case Op::VLoad:
      if (w->vol) {
        getObj();
        if (!calm && !(o && privateObj(o)))
          return false;
      }
      break;
    case Op::Store:
    case Op::VStore:
      if (w->vol) {
        getObj();
        if (!calm && !(o && privateObj(o)))
          return false;
      }
      if (mayAlias(M, w->args[0], w->op == Op::Store ? w->size : 0, l->args[0], l->op == Op::Load ? l->size : 0,
                   [&](Inst* x) { return privateObj(x); }))
        return false;
      break;
    default: break;
    }
  }
  return true;
}

bool ISel::takenApart(Inst* u) {
  if (u->op != Op::Add)
    return false;
  for (Inst* w : u->users) {
    bool mem = w->op == Op::Load || w->op == Op::VLoad || w->op == Op::Store || w->op == Op::VStore || w->op == Op::Prefetch;
    if ((mem && w->args[0] == u) || (w->op == Op::Add && isC(w->args[1]) && w->args[0] == u))
      return true;
  }
  return false;
}

bool ISel::condUser(Inst* u) {
  for (Inst* a : u->args)
    if (a->id < folded.n && folded[a->id] == F_COND && u->op != Op::CondBr && u->op != Op::Select)
      return true;
  return false;
}

void ISel::memOperands(Block* b) {
  if (!M.level)
    return;
  // store s of u = l op x (or x op l), l loaded from s's address
  for (Inst* s : b->insts) {
    if (s->op != Op::Store || s->vol)
      continue;
    Inst* u = s->args[1];
    if (u->bb != b || folded[u->id] || (bitIdx.n && bitIdx[u->id]) || takenApart(u) || condUser(u))
      continue;
    u32 ru = realUsers(u);
    if (ru != 1) {
      if (ru != 2 || !rmwFlags() || s->size != M.wordBits / 8)
        continue;
      Inst* t = b->term();
      if (!t || t->op != Op::CondBr)
        continue;
      Inst* c = t->args[0];
      if (c->bb != b || folded[c->id] != F_COND || (c->op != Op::Eq && c->op != Op::Ne) || c->imm ||
          realUsers(c) != 1 || !((c->args[0] == u && isC(c->args[1]) && !c->args[1]->imm) || (c->args[1] == u && isC(c->args[0]) && !c->args[0]->imm)))
        continue;
      bool ok = true;
      for (u32 k = at[s->id] + 1; k + 1 < b->insts.n; k++) {
        Inst* w = b->insts[k];
        if (!w->dead && w->op != Op::DbgValue && w->op != Op::Const && w != c)
          ok = false;
      }
      for (Block* su : b->succs)
        if (su->insts.n && su->insts[0]->op == Op::Phi)
          ok = false;
      if (!ok)
        continue;
    }
    for (Inst* l : u->args)
      if (single(l, b) && l->args[0] == s->args[0] && l->size == s->size && memUpdate(s, u, l) && unchanged(l, at[s->id])) {
        folded[l->id] = folded[u->id] = F_RMW;
        break;
      }
  }
  // a load its user reads from memory, one per instruction: at its
  // user's place, or a compare's branch or select that computes it
  for (Inst* l : b->insts) {
    bool vld = l->op == Op::VLoad && !l->vol && !l->dead && l->bb == b && realUsers(l) == 1;
    if ((!single(l, b) && !vld) || folded[l->id])
      continue;
    Inst* u = realUser(l);
    if (u->bb != b || u->op == Op::Phi || folded[u->id] >= F_EXT32 || (bitIdx.n && bitIdx[u->id]) || takenApart(u) || condUser(u))
      continue;
    bool other = false;
    for (Inst* a : u->args)
      other |= memLoad(a);
    Inst* e = u;
    if (folded[u->id] == F_COND) {
      if (realUsers(u) != 1)
        continue;
      e = realUser(u);
    }
    if (!other && memSource(u, l) && unchanged(l, at[e->id]))
      folded[l->id] = F_MEM;
  }
}

void ISel::fmaOperands(Block* b) {
  if (!M.level || !(M.features & (FT_FMA | FT_FMAF | FT_MADD)))
    return;
  for (Inst* i : b->insts) {
    if (i->dead || i->op != Op::FNeg)
      continue;
    bool all = realUsers(i) > 0;
    for (Inst* u : i->users)
      if (!u->dead && u->op != Op::DbgValue) {
        u32 n = u->op == Op::FMA ? fmaNegs(u->ty) : 0;
        if (!n)
          all = false;
        for (u32 k = 0; all && k < 3; k++)
          if (u->args[k] == i && !(n >> (k / 2) & 1))
            all = false;
      }
    if (all)
      folded[i->id] = F_NEG;
  }
  // an FMA only its negation uses: F_NEG, computed by the negation
  for (Inst* i : b->insts) {
    Inst* a = i->dead || i->op != Op::FNeg || folded[i->id] ? nullptr : i->args[0];
    if (a && a->op == Op::FMA && a->bb == b && realUsers(a) == 1 && fmaNegSum(a->ty))
      folded[a->id] = F_NEG;
  }
}

void ISel::notOperands(Block* b) {
  if (!M.level || !notForms())
    return;
  for (Inst* i : b->insts) {
    if (i->dead || i->op != Op::Not || i->ty != IT_W || folded[i->id])
      continue;
    bool all = realUsers(i) > 0;
    for (Inst* u : i->users)
      if (!u->dead && u->op != Op::DbgValue) {
        Inst* o = otherOf(u, i);
        all &= u->bb == b && logical(u) && !folded[u->id] && o != i && !isC(o) && o->op != Op::Not;
      }
    Inst* a = i->args[0];
    if (all)
      folded[i->id] = F_NOT;
    else if (logical(a) && a->bb == b && realUsers(a) == 1 && !folded[a->id] && !isC(a->args[0]) && !isC(a->args[1]) &&
             !folded[a->args[0]->id] && !folded[a->args[1]->id])
      folded[a->id] = F_NOT;
  }
}

Inst* ISel::fmaArg(Inst* i, u32 k, u32& neg) {
  Inst* a = i->args[k];
  if (folded[a->id] != F_NEG)
    return a;
  neg ^= k / 2 + 1;
  return a->args[0];
}

bool ISel::sameLoc(const ArgLoc& a, const ArgLoc& b) {
  return a.stack == b.stack && a.fp == b.fp && a.single == b.single && a.ptr == b.ptr && a.byte == b.byte && a.reg == b.reg &&
         a.off == b.off;
}

bool ISel::escapes(Inst* x) {
  for (Inst* u : x->users) {
    if (u->dead || u->op == Op::DbgValue)
      continue;
    bool mem = u->op == Op::Load || u->op == Op::VLoad || u->op == Op::Prefetch || u->op == Op::Store || u->op == Op::VStore;
    if (mem && u->args[0] == x && !(u->args.n > 1 && u->args[1] == x))
      continue;
    if ((u->op == Op::Add || u->op == Op::Sub) && u->args[0] == x && isC(u->args[1]) && !escapes(u))
      continue;
    return true;
  }
  return false;
}

Inst* ISel::sibling(Block* b) {
  Inst* t = b->term();
  if (!M.level || frameEscapes || !t)
    return nullptr;
  Inst* ret = t;
  Vec<Inst*> vals;
  if (t->op == Op::Br) {
    Block* r = t->tgt[0];
    ret = r->term();
    if (!ret || ret->op != Op::Ret)
      return nullptr;
    for (Inst* v : ret->args)
      vals.push(v);
    for (Inst* i : r->insts) {
      if (i->dead || i == ret || i->op == Op::DbgValue)
        continue;
      bool used = false;
      for (Inst* v : vals)
        used |= i == v;
      if (!used || i->op != Op::Phi)
        return nullptr;
    }
    for (u32 j = 0; j < vals.n; j++)
      if (vals[j]->bb == r)
        for (u32 k = 0; k < r->preds.n; k++)
          if (r->preds[k] == b) {
            vals[j] = vals[j]->args[k];
            break;
          }
  } else {
    for (Inst* v : ret->args)
      vals.push(v);
  }
  if (ret->op != Op::Ret || ret->imm == RET_NEVER)
    return nullptr;
  Inst* c = nullptr;
  for (u32 k = b->insts.n - 1; k-- > 0 && !c;)
    if (!b->insts[k]->dead && b->insts[k]->op != Op::DbgValue && b->insts[k]->op != Op::CallRes)
      c = b->insts[k];
  if (!c || c->op != Op::Call)
    return nullptr;
  for (u32 k = b->insts.n - 1; k-- > 0 && b->insts[k] != c;)
    if (!b->insts[k]->dead && b->insts[k]->op == Op::CallRes && b->insts[k]->args[0] != c)
      return nullptr;
  const CallSig& g = callSig(c);
  bool res = (!vals.n && c->ty == IT_VOID) ||
             (vals.n && vals.n == g.rets.n && g.rets.n == f.abi.rets.n && vals[0] == c);
  for (u32 k = 0; res && k < vals.n; k++) {
    res &= sameLoc(g.rets[k], f.abi.rets[k]);
    if (k)
      res &= vals[k]->op == Op::CallRes && vals[k]->args[0] == c && (u32)vals[k]->imm == k;
  }
  for (const ArgLoc& l : g.locs)
    res &= !l.stack || tailStack();
  return res && g.argStack <= f.abi.argStack && !g.pop && !f.abi.pop && tailOk(c) ? c : nullptr;
}

Inst* ISel::tested(Inst* c) {
  if ((c->op != Op::Eq && c->op != Op::Ne) || c->args[0]->ty != IT_W)
    return nullptr;
  Inst *a = c->args[0], *z = c->args[1];
  if (isC(a))
    std::swap(a, z);
  if (!isC(z) || z->imm || a->op != Op::And || a->bb != c->bb || realUsers(a) != 1 || (a->id < folded.n && folded[a->id] && folded[a->id] != F_AND))
    return nullptr;
  return a;
}

u32 ISel::realUsers(Inst* x) {
  u32 n = 0;
  for (Inst* u : x->users)
    n += u->op != Op::DbgValue;
  return n;
}

RIVR_NOINLINE bool ISel::foldable(Inst* c, Block* b) {
  if (c->bb != b)
    return false;
  for (Inst* u : c->users) {
    if (u->op == Op::DbgValue)
      continue;
    if (u->bb != b)
      return false;
    bool sel = u->op == Op::Select && u->args[1] != c && u->args[2] != c;
    if (u->op == Op::CondBr ? !foldsBranch(c) : sel ? !foldsSelect(c)
                                                    : !foldsUse(c, u))
      return false;
    // an operation computes one condition itself, its other operand is a value
    if (u->op != Op::CondBr && !sel)
      for (Inst* a : u->args)
        if (a != c && folded[a->id] == F_COND)
          return false;
  }
  return true;
}

Inst* ISel::realUser(Inst* x) {
  for (Inst* u : x->users)
    if (u->op != Op::DbgValue)
      return u;
  return nullptr;
}

u32 ISel::table(Block* b) {
  u32 t = tables[b->id];
  MBlock& tb = mf.blocks[t];
  if (!tb.insts.n)
    for (Block* s : b->succs) {
      MInst m;
      m.op = OP_TABLE;
      m.sym = s->id;
      m.aux = t;
      tb.insts.push(m);
    }
  return t;
}

// Parallel-copy sequentialization directly into phi vregs (Briggs et al. 1998):
// omit self-copies and allocate a temporary only to break true swap cycles.
void ISel::phiCopies(Block* b) {
  auto emitCopy = [&](Inst* p, u32 dst, Inst* src) {
    u32 from = cb->insts.n;
    copyTo(dst, src);
    // a phi of values that fit in 32 bits takes them by 32-bit copies
    if (short32() && p->ty == IT_W && p->zeroAbove && p->zeroAbove <= 32)
      for (u32 k = from; k < cb->insts.n; k++)
        if (cb->insts[k].nd && cb->insts[k].r[0] == dst)
          copy32(cb->insts[k]);
  };
  auto regSrc = [](Inst* x) { return x->op != Op::Const && x->op != Op::Global && x->op != Op::Func && x->op != Op::Slot; };
  struct Copy {
    Inst* phi;
    Inst* src;
    Inst* srcPhi;
    u32 dst;
    u32 srcV;
    bool done;
  };
  for (u32 si = 0; si < b->succs.n; si++) {
    Block* s = b->succs[si];
    if (!s->insts.n || s->insts[0]->op != Op::Phi)
      continue;
    bool dup = false;
    for (u32 k = 0; k < si; k++)
      dup |= b->succs[k] == s;
    if (dup)
      continue;
    u32 pi = 0;
    while (s->preds[pi] != b)
      pi++;
    Vec<Copy> copies;
    for (Inst* p : s->insts) {
      if (p->op != Op::Phi)
        break;
      Inst* a = p->args[pi];
      u32 dst = v(p);
      if (a == p)
        continue;
      u32 sv = regSrc(a) ? v(a) : 0;
      if (sv == dst)
        continue;
      copies.push(Copy{p, a, nullptr, dst, sv, false});
    }
    for (u32 rem = copies.n; rem;) {
      u32 ready = copies.n;
      for (u32 j = 0; j < copies.n; j++) {
        if (copies[j].done)
          continue;
        bool busy = false;
        for (u32 k = 0; k < copies.n; k++)
          if (!copies[k].done && copies[k].srcV == copies[j].dst) {
            busy = true;
            break;
          }
        if (!busy) {
          ready = j;
          break;
        }
      }
      if (ready < copies.n) {
        Copy& c = copies[ready];
        if (c.src) {
          emitCopy(c.phi, c.dst, c.src);
        } else {
          u32 saved = vr[c.srcPhi->id];
          vr[c.srcPhi->id] = c.srcV;
          emitCopy(c.phi, c.dst, c.srcPhi);
          vr[c.srcPhi->id] = saved;
        }
        c.done = true;
        rem--;
      } else {
        u32 j = 0;
        while (copies[j].done)
          j++;
        Inst* src = copies[j].src;
        u32 sv = copies[j].srcV, t = newV(cls(src));
        copyTo(t, src);
        for (Copy& c : copies)
          if (!c.done && c.srcV == sv) {
            c.srcPhi = src;
            c.src = nullptr;
            c.srcV = t;
          }
      }
    }
  }
}

void ISel::dbg(Inst* i) {
  MInst m;
  m.op = OP_DBG;
  m.flags = MF_DBG;
  m.sym = (u32)i->imm;
  m.aux = i->args.n << 8;
  // a condition folded into its branch, a load or operation folded into
  // memory operands have no register, a value of more than two words (64
  // bits on 16-bit targets) no location yet: unavailable
  if (i->args.n > DBG_PIECES) {
    m.aux = 0;
    put(m);
    return;
  }
  for (Inst* a : i->args)
    if (folded[a->id] == F_COND || folded[a->id] >= F_MEM) {
      m.aux = 0;
      put(m);
      return;
    }
  for (u32 k = 0; k < i->args.n; k++) {
    Inst* a = i->args[k];
    u32 kind = DK_REG;
    i64 val = 0;
    if (a->op == Op::Const) {
      kind = isFloatTy(a->ty) ? DK_FCONST : DK_CONST;
      val = a->imm;
    } else if (a->op == Op::Slot) {
      kind = DK_SLOTADDR;
      val = a->imm;
    } else if (a->op == Op::Global) {
      kind = DK_GLOBAL;
      val = a->imm;
    } else if (a->op == Op::Func) {
      kind = DK_FUNC;
      val = a->imm;
    } else {
      m.r[k] = PENDING | a->id;  // resolved after selection: no vreg numbering of its own
      hasDbgPending = true;
    }
    setDbgKind(m, k, kind);
    if (k == 0)
      m.imm = val;
    else
      m.coff = (i32)val;
  }
  put(m);
}

static bool usesAddrOf(Inst* u, Inst* p, Block* b, u32 depth = 0) {
  for (Inst* a : u->args) {
    if (a == p)
      return true;
    if (depth < 4 && a->bb == b &&
        (a->op == Op::Load || a->op == Op::VLoad || a->op == Op::Add || a->op == Op::Shl ||
         a->op == Op::Eq || a->op == Op::LtS || a->op == Op::LtU)) {
      u32 nu = 0;
      for (Inst* x : a->users)
        if (!x->dead && x->op != Op::DbgValue)
          nu++;
      if (nu == 1 && usesAddrOf(a, p, b, depth + 1))
        return true;
    }
  }
  return false;
}

// Sink loop IV steps next = Add(phi, inv) past the last use of phi (including
// through folded loads/addresses) in the same block, stopping before any user
// of next or the branch's flag-setting op, so phi dies before next is defined.
static void sinkLatchSteps(Block* b) {
  u32 n = b->insts.n;
  if (n < 3)
    return;
  Inst* t = b->term();
  Inst* brCond = t && t->op == Op::CondBr && t->args[0]->bb == b ? t->args[0] : nullptr;
  Inst* brFlag = nullptr;
  if (brCond && (brCond->op == Op::Eq || brCond->op == Op::Ne) && brCond->args.n == 2) {
    Inst* z = brCond->args[1]->op == Op::Const && !brCond->args[1]->imm   ? brCond->args[0]
              : brCond->args[0]->op == Op::Const && !brCond->args[0]->imm ? brCond->args[1]
                                                                          : nullptr;
    if (z && z->bb == b && (z->op == Op::Add || z->op == Op::Sub || z->op == Op::And))
      brFlag = z;
  }
  for (u32 k = n - 1; k-- > 0;) {
    Inst* s = b->insts[k];
    if (s->dead || s->op != Op::Add || s->ty != IT_W || s->args.n != 2)
      continue;
    Inst* p = s->args[0]->op == Op::Phi ? s->args[0] : s->args[1]->op == Op::Phi ? s->args[1]
                                                                                 : nullptr;
    if (!p || p->dead)
      continue;
    bool feeds = false;
    for (Inst* a : p->args)
      if (a == s) {
        feeds = true;
        break;
      }
    if (!feeds)
      continue;
    u32 lastP = 0;
    for (u32 j = k + 1; j < n - 1; j++) {
      Inst* u = b->insts[j];
      if (u->dead || u->op == Op::Phi || u->op == Op::DbgValue)
        continue;
      if (u == brCond || u == brFlag)
        break;
      bool uses = false;
      for (Inst* a : u->args)
        if (a == s) {
          uses = true;
          break;
        }
      if (uses)
        break;
      if (usesAddrOf(u, p, b))
        lastP = j;
    }
    if (lastP <= k)
      continue;
    for (u32 j = k; j < lastP; j++)
      b->insts[j] = b->insts[j + 1];
    b->insts[lastP] = s;
  }
}

void ISel::run() {
  mf.name = f.name;
  mf.index = f.index;
  mf.nparams = f.nparams;
  mf.line = f.loc.line;
  mf.file = f.loc.file;
  // jump tables follow the code
  tables.resize(f.blocks.n);
  u32 nb = f.blocks.n;
  for (Block* b : f.blocks)
    if (b->term() && b->term()->op == Op::JumpTable)
      tables[b->id] = nb++;
  mf.blocks.resize(nb);
  for (Slot& s : f.slots)
    mf.slots.push(MSlot{s.size, s.align, 0});
  bool doFma = M.level && (M.features & (FT_FMA | FT_FMAF | FT_MADD));
  bool doNot = M.level && notForms();
  bool doBit = M.level && hasBit();
  bool doMem = M.level && hasMemOps();
  bool doUpd = M.level && (M.addr.post | M.addr.pre);
  bool doIns = M.level && hasInsert();
  bool doFu = hasFoldsUse();
  vr.resize(f.nextId);
  folded.resize(f.nextId);
  bool doAt = hasMemOps() || doUpd;
  if (doAt)
    at.resize(f.nextId);
  if (doUpd)
    updStep.resize(f.nextId);
  if (doIns)
    insAt.resize(f.nextId);
  if (doBit)
    bitIdx.resize(f.nextId);
  if (foldsData) {
    gMark.assign(M.globals.n, 0);
    gCost.resize(M.globals.n);
    gReg.resize(M.globals.n);
  }
  if (f.slots.n)
    for (Block* b : f.blocks)
      for (Inst* i : b->insts)
        frameEscapes |= !i->dead && i->op == Op::Slot && escapes(i);
  if (doFma)
    for (Block* b : f.blocks)
      fmaOperands(b);
  Vec<u8> tailEnd;
  bool anyTail = false;
  Vec<u32> weightIdx;
  if (f.blockWeights.n) {
    weightIdx.assign(f.blocks.n, ~0u);
    for (u32 k = 0; k < f.blockWeights.n; k++) {
      Block* wb = f.blockWeights[k].b;
      if (wb->id < f.blocks.n && f.blocks[wb->id] == wb)
        weightIdx[wb->id] = k;
    }
  }
  for (Block* b : f.blocks) {
    cb = &mf.blocks[b->id];
    flagsCond = nullptr;
    Inst* tail = sibling(b);
    if (tail) {
      if (!tailEnd.n)
        tailEnd.assign(f.blocks.n, 0);
      tailEnd[b->id] = 1;
      anyTail = true;
    }
    if (b->id == 0) {
      line = mf.line;
      file = mf.file;
      site = 0;
      entry();
    }
    if (M.level)
      sinkLatchSteps(b);
    prepare(b);
    for (Inst* i : b->insts)
      if (Inst* a = i->dead ? nullptr : tested(i))
        if (testsAnd(a))
          folded[a->id] = F_AND;
    Inst* t = b->term();
    if (t && t->op == Op::CondBr && foldable(t->args[0], b))
      folded[t->args[0]->id] = 1;
    for (Inst* i : b->insts) {
      if (!i->dead && i->op == Op::Select && foldable(i->args[0], b))
        folded[i->args[0]->id] = 1;
      if (doFu && !i->dead && i->op != Op::Select && i->op != Op::CondBr && !condUser(i))
        for (Inst* c : i->args)
          if (foldsUse(c, i) && foldable(c, b)) {
            folded[c->id] = 1;
            break;
          }
    }
    if (doNot)
      notOperands(b);
    if (doBit)
      singleBits(b);
    if (doAt)
      for (u32 k = 0; k < b->insts.n; k++)
        at[b->insts[k]->id] = k;
    if (doMem)
      memOperands(b);
    if (doUpd)
      updates(b);
    if (doIns)
      insertions(b);
    foldMore(b);
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (foldsData && (!k || isCall(b->insts[k - 1])))
        dataStretch(b, k);
      line = i->loc.line;
      file = i->loc.file;
      site = i->loc.site;
      if (i == t && b->succs.n)
        phiCopies(b);
      if (i->op == Op::Phi)
        continue;
      if (i->op == Op::DbgValue) {
        dbg(i);
        continue;
      }
      if (i->op == Op::Asm) {
        selectAsm(i);
        continue;
      }
      if (i->op == Op::CallRes && i->args[0]->op == Op::Asm)
        continue;
      if (i == tail) {
        tailCall(i);
        break;
      }
      if (folded[i->id] >= F_EXT32)
        continue;  // computed by its operand's 32-bit form, or its user
      // i defines the extension's vreg; if a 32-bit form is missing, the
      // extension still runs on that vreg
      if (Inst* x = fuse32(i)) {
        vr[i->id] = v(x);
        u32 from = cb->insts.n;
        inst(i);
        if (tryW32(vr[i->id], from, false, false))
          folded[x->id] = 2;
        continue;
      }
      u32 from = cb->insts.n;
      inst(i);
      if (updStep.n && updStep[i->id])
        fatal("internal: an update form not taken");
      // 32-bit forms compute the low half from the operands' low halves
      // and clear the upper one: exact where only the low half is read,
      // or where the value fits in it (not Abs: the sign is its operand's top bit)
      bool fits = i->zeroAbove && i->zeroAbove <= 32;
      if (short32() && i->ty == IT_W && i->op != ::Op::Abs && ((i->lowBits && i->lowBits <= 32) || fits))
        narrow32(i, from, fits);
      if (i->vol)
        for (u32 mi = from; mi < cb->insts.n; mi++)
          cb->insts[mi].flags |= MF_VOL;
    }
    // a sibling call ends the function
    for (Block* s : b->succs)
      if (!tail)
        cb->succs.push(s->id);
    if (!tail && weightIdx.n && weightIdx[b->id] != ~0u) {
      const BlockWeight& bw = f.blockWeights[weightIdx[b->id]];
      if (bw.len == b->succs.n)
        for (u32 k = 0; k < bw.len; k++)
          cb->weight.push(f.edgeWeights[bw.off + k]);
    }
    cb->rem = b->rem;
  }
  // a return block that only sibling calls reached is left empty
  if (anyTail)
    for (Block* r : f.blocks) {
      bool gone = r->preds.n > 0;
      for (Block* p : r->preds)
        gone &= tailEnd[p->id] != 0;
      if (gone) {
        mf.blocks[r->id].insts.clear();
        mf.blocks[r->id].succs.clear();
        mf.blocks[r->id].weight.clear();
      }
    }
  // a value that never got a vreg is unavailable
  if (hasDbgPending)
    for (MBlock& mb : mf.blocks)
      for (MInst& m : mb.insts) {
        if (!(m.flags & MF_DBG))
          continue;
        for (u32 k = 0; k < dbgPieces(m); k++)
          if (dbgKind(m, k) == DK_REG && (m.r[k] & PENDING)) {
            m.r[k] = vr[m.r[k] & ~PENDING];
            if (!m.r[k])
              setDbgKind(m, k, DK_NONE);
          }
      }
}

u32 ISel::abiMoveArgs(Inst* i, u32 first, const Vec<u32>& av, const Vec<ArgLoc>& al, bool tail) {
  u32 aux = 0;
  if (abiSortArgs()) {
    Vec<u32> regs;
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack)
        regs.push(k);
    msort(regs, [&](u32 x, u32 y) { return abiArgOrder(al[x]) < abiArgOrder(al[y]); });
    for (u32 k : regs) {
      abiMoveArg(al[k], av[k], i->args[k + first]->ty, tail);
      aux |= abiArgBit(al[k]);
    }
  } else {
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        abiMoveArg(al[k], av[k], i->args[k + first]->ty, tail);
        aux |= abiArgBit(al[k]);
      }
  }
  return aux;
}

void ISel::stdSyscall(Inst* i, u16 op, u16 mvOp, u32 nrReg, u32 retReg, const u32* sysRegs, u32 nRegs, u32 lastReg) {
  Vec<u32> av;
  for (Inst* a : i->args)
    av.push(abiReg(a));
  if (av.n > nRegs + 1)
    fatal("system call with more than %u arguments", nRegs);
  u32 lastIdx = ~0u;
  for (u32 k = 1; k < av.n; k++) {
    u32 r = sysRegs ? sysRegs[k - 1] : retReg + k - 1;
    if (r == lastReg) {
      lastIdx = k;
      continue;
    }
    putI(mvOp, r, av[k]);
  }
  putI(mvOp, nrReg, av[0]);
  if (lastIdx != ~0u)
    putI(mvOp, lastReg, av[lastIdx]);
  MInst& c = putP(op);
  c.aux = av.n - 1;
  if (hasRealUser(i))
    putI(mvOp, v(i), retReg);
}

u32 Target::poolEntry(IRModule& M, u64 bits, u32 size) {
  if (poolMod != &M || (pool.n && pool.back().second >= M.globals.n)) {
    pool.clear();
    poolMod = &M;
  }
  for (auto& p : pool)
    if (p.first == bits && M.globals[p.second].data.n == size)
      return p.second;
  Global& g = M.globals.add();
  char nm[32];
  snprintf(nm, sizeof nm, ".Lfp%u", M.globals.n - 1);
  g.name = strtab.intern(nm);
  g.align = size;
  for (u32 k = 0; k < size; k++)
    g.data.push((u8)(bits >> (8 * (M.bigEndian ? size - 1 - k : k))));
  pool.push(makePair(bits, M.globals.n - 1));
  return M.globals.n - 1;
}
