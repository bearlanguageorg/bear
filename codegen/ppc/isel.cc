// rivr - PowerPC 64 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "ppc.h"
#include "codegen/isel.h"

namespace ppc {

static bool fits16(i64 v) { return v >= -32768 && v <= 32767; }
static bool fitsU16(i64 v) { return v >= 0 && v <= 0xffff; }

void li(Vec<MInst>& out, u32 rd, i64 v) {
  auto orImm = [&](u16 op, u32 imm) {
    MInst m = mI(op, rd, rd, imm);
    out.push(m);
  };
  if (fits16(v)) {
    MInst m = mI(LI, rd, 0, v);
    m.nu = 0;
    out.push(m);
    return;
  }
  if (v >= INT32_MIN && v <= INT32_MAX) {
    MInst m = mI(LIS, rd, 0, (i16)(v >> 16));
    m.nu = 0;
    out.push(m);
    if (v & 0xffff)
      orImm(ORI, (u32)(v & 0xffff));
    return;
  }
  if ((u64)v >= 0xffff8000ull && (u64)v <= 0xffffffffull) {
    MInst m = mI(LI, rd, 0, (i16)v);
    m.nu = 0;
    out.push(m);
    out.push(mI(CLRLDI, rd, rd, 32));
    return;
  }
  li(out, rd, (i32)(v >> 32));
  if (v >> 32)
    out.push(mI(SLDI, rd, rd, 32));
  if ((v >> 16) & 0xffff)
    orImm(ORIS, (u32)((v >> 16) & 0xffff));
  if (v & 0xffff)
    orImm(ORI, (u32)(v & 0xffff));
}

// VSX's floats and 32-bit products, the integer rows, AltiVec's floats:
// POWER8 takes the first two parts, AltiVec (32-bit) the last two
static constexpr VecForm vecForms[] = {
    {::Op::Mul, VL_32, VS_BIN, VMULUWM},
    {::Op::FAdd, VL_F32, VS_BIN, XVADDSP},
    {::Op::FAdd, VL_F64, VS_BIN, XVADDDP},
    {::Op::FSub, VL_F32, VS_BIN, XVSUBSP},
    {::Op::FSub, VL_F64, VS_BIN, XVSUBDP},
    {::Op::FMul, VL_F32, VS_BIN, XVMULSP},
    {::Op::FMul, VL_F64, VS_BIN, XVMULDP},
    {::Op::FDiv, VL_F32, VS_BIN, XVDIVSP},
    {::Op::FDiv, VL_F64, VS_BIN, XVDIVDP},
    {::Op::FNeg, VL_F32, VS_UN, XVNEGSP},
    {::Op::FNeg, VL_F64, VS_UN, XVNEGDP},
    {::Op::FAbs, VL_F32, VS_UN, XVABSSP},
    {::Op::FAbs, VL_F64, VS_UN, XVABSDP},
    {::Op::FSqrt, VL_F32, VS_UN, XVSQRTSP},
    {::Op::FSqrt, VL_F64, VS_UN, XVSQRTDP},
    {::Op::Add, VL_8, VS_BIN, VADDUBM},
    {::Op::Add, VL_16, VS_BIN, VADDUHM},
    {::Op::Add, VL_32, VS_BIN, VADDUWM},
    {::Op::Add, VL_64, VS_BIN, VADDUDM},
    {::Op::UAddSat, VL_8, VS_BIN, VADDUBS},
    {::Op::UAddSat, VL_16, VS_BIN, VADDUHS},
    {::Op::UAddSat, VL_32, VS_BIN, VADDUWS},
    {::Op::SMin, VL_8, VS_BIN, VMINSB},
    {::Op::SMin, VL_16, VS_BIN, VMINSH},
    {::Op::SMin, VL_32, VS_BIN, VMINSW},
    {::Op::SMin, VL_64, VS_BIN, VMINSD},
    {::Op::SMax, VL_8, VS_BIN, VMAXSB},
    {::Op::SMax, VL_16, VS_BIN, VMAXSH},
    {::Op::SMax, VL_32, VS_BIN, VMAXSW},
    {::Op::SMax, VL_64, VS_BIN, VMAXSD},
    {::Op::UMin, VL_8, VS_BIN, VMINUB},
    {::Op::UMin, VL_16, VS_BIN, VMINUH},
    {::Op::UMin, VL_32, VS_BIN, VMINUW},
    {::Op::UMin, VL_64, VS_BIN, VMINUD},
    {::Op::UMax, VL_8, VS_BIN, VMAXUB},
    {::Op::UMax, VL_16, VS_BIN, VMAXUH},
    {::Op::UMax, VL_32, VS_BIN, VMAXUW},
    {::Op::UMax, VL_64, VS_BIN, VMAXUD},
    {::Op::Sub, VL_8, VS_BIN, VSUBUBM},
    {::Op::Sub, VL_16, VS_BIN, VSUBUHM},
    {::Op::Sub, VL_32, VS_BIN, VSUBUWM},
    {::Op::Sub, VL_64, VS_BIN, VSUBUDM},
    {::Op::Neg, VL_8, VS_NEG, VSUBUBM},
    {::Op::Neg, VL_16, VS_NEG, VSUBUHM},
    {::Op::Neg, VL_32, VS_NEG, VSUBUWM},
    {::Op::Neg, VL_64, VS_NEG, VSUBUDM},
    {::Op::And, VL_INT, VS_BIN, VAND},
    {::Op::Or, VL_INT, VS_BIN, VOR},
    {::Op::Xor, VL_INT, VS_BIN, VXOR},
    {::Op::Not, VL_INT, VS_SELF, VNOR},
    {::Op::FAdd, VL_F32, VS_BIN, VADDFP},
    {::Op::FSub, VL_F32, VS_BIN, VSUBFP},
};
static constexpr u32 rowOf(u16 mop) {
  u32 k = 0;
  while (vecForms[k].mop != mop)
    k++;
  return k;
}
// the VSX part ends at the first integer row, AltiVec's floats follow the last
constexpr u32 NVEC = countof(vecForms), NVSXF = rowOf(VADDUBM), NVMXF = NVEC - rowOf(VADDFP);

struct Sel : ISel {
  bool w32, be, pic;
  u32 ext;
  PPC& T;
  bool sx, sr;  // Target::slowSextLoad, slowRecord
  Sel(IRModule& m, IRFunc& fn, MFunc& out, PPC& t, bool p)
      : ISel(m, fn, out), w32(t.w32), be(t.bigEndian), pic(p), ext(t.ext), T(t), sx(t.slowSextLoad), sr(t.slowRecord) {
    tgt = &t;
    vec = vsx() ? vecForms : vecForms + NVSXF;
    nvec = vsx() ? NVEC - NVMXF : NVEC - NVSXF;
    foldsData = true;
    // combine adjacent VSX truncating stores (2x 8B or 4x 4B) into a single
    // 16-byte vector pack + store, and keep POWER8 LE doubleword-unswapped when
    // only VUnpack and paired packs are used
    vstoreGid.resize(f.nextId);
    vstoreGpos.resize(f.nextId);
    vstoreGlen.resize(f.nextId);
    if (vsx()) {
      auto splitOff = [](Inst* a, i64& off) {
        off = 0;
        while (a->op == ::Op::Add && isC(a->args[1])) {
          off += a->args[1]->imm;
          a = a->args[0];
        }
        return a;
      };
      struct Open {
        Inst* base;
        i64 off0;
        u32 size, L, want;
        Inst* st[4];
        u8 cnt;
      };
      for (Block* b : f.blocks) {
        Vec<Open> open;
        for (Inst* i : b->insts) {
          if (i->dead)
            continue;
          if (i->op == ::Op::VStore && i->aux != 4 && narrow(i) && !isVecFloat(i->args[1]->ty)) {
            u32 L = lg(laneBytes(i->args[1]->ty)), s = lg(i->size);
            if (L == s + 1 || L == s + 2) {
              u32 want = L == s + 1 ? 2u : 4u, step = 16u / want;
              i64 off;
              Inst* base = splitOff(i->args[0], off);
              for (u32 k = open.n; k-- > 0;) {
                Open& o = open[k];
                if (o.base == base)
                  continue;
                bool disj = (o.base->op == ::Op::Slot || o.base->op == ::Op::Global) &&
                            (base->op == ::Op::Slot || base->op == ::Op::Global) &&
                            (o.base->op != base->op || o.base->imm != base->imm);
                if (!disj)
                  open[k] = open[--open.n];
              }
              bool matched = false;
              for (u32 k = 0; k < open.n; k++) {
                Open& o = open[k];
                if (o.base != base)
                  continue;
                if (o.size == i->size && o.L == L && o.st[0]->args[1]->ty == i->args[1]->ty &&
                    off == o.off0 + (i64)o.cnt * (i64)step) {
                  o.st[o.cnt++] = i;
                  if (o.cnt == o.want) {
                    u32 gid = vstoreGrps.n + 1;
                    vstoreGrps.push(StoreGrp{o.st[0], {}});
                    for (u32 m = 0; m < o.want; m++) {
                      vstoreGid[o.st[m]->id] = gid;
                      vstoreGpos[o.st[m]->id] = (u8)m;
                      vstoreGlen[o.st[m]->id] = (u8)o.want;
                    }
                    open[k] = open[--open.n];
                  }
                  matched = true;
                } else {
                  open[k] = open[--open.n];
                }
                break;
              }
              if (!matched)
                open.push(Open{base, off, i->size, L, want, {i, nullptr, nullptr, nullptr}, 1});
              continue;
            }
            open.clear();
          } else if (i->op == ::Op::VLoad) {
            i64 loff;
            Inst* lbase = splitOff(i->args[0], loff);
            i64 lbytes = (i64)(16u >> (lg(laneBytes(i->ty)) - lg(i->size)));
            for (u32 k = open.n; k-- > 0;) {
              Open& o = open[k];
              bool disj = (o.base->op == ::Op::Slot || o.base->op == ::Op::Global) &&
                          (lbase->op == ::Op::Slot || lbase->op == ::Op::Global) &&
                          (o.base->op != lbase->op || o.base->imm != lbase->imm);
              if (o.base == lbase ? (loff < o.off0 + 16 && loff + lbytes > o.off0) : !disj)
                open[k] = open[--open.n];
            }
          } else if (i->op == ::Op::VStore || i->op == ::Op::Load || i->op == ::Op::Store ||
                     i->op == ::Op::Call || i->op == ::Op::CallInd || i->op == ::Op::Syscall) {
            open.clear();
          }
        }
      }
    }
    // POWER8 little endian: lane order matters to byte permutes, partial stores,
    // and when narrow accesses mix with full-vector loads (not feeding VUnpack),
    // full-vector stores or VFirst; lanes in memory order then (lxvd2x + xxswapd)
    if (vsx() && !isa3() && !be) {
      bool hasNarrow = false, hasFull = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts) {
          if (i->dead)
            continue;
          if (i->op == ::Op::VPerm || (i->op == ::Op::VStore && i->aux == 4 && i->size < 16))
            swapLE = true;
          if (i->op == ::Op::VUnpack || narrow(i))
            hasNarrow = true;
          if ((i->op == ::Op::VStore && !narrow(i) && i->aux != 4) || i->op == ::Op::VFirst)
            hasFull = true;
          if (i->op == ::Op::VLoad && !narrow(i))
            for (Inst* u : i->users)
              if (u->op != ::Op::DbgValue && u->op != ::Op::VUnpack)
                hasFull = true;
        }
      if (hasNarrow && hasFull)
        swapLE = true;
    }
  }
  struct StoreGrp {
    Inst* st0;
    u32 vals[4];
  };
  Vec<u32> vstoreGid;
  Vec<u8> vstoreGpos, vstoreGlen;
  Vec<StoreGrp> vstoreGrps;
  bool swapLE = false;
  static bool narrow(Inst* i) {
    return (i->op == ::Op::VLoad || i->op == ::Op::VStore) &&
           i->size < laneBytes(i->op == ::Op::VLoad ? i->ty : i->args[1]->ty);
  }
  // fmsub, xvmsuba (fnmadd and fnmsub negate the rounded result: other signed zeros)
  u32 fmaNegs(u8 ty) override { return 2; }
  bool notForms() override { return true; }
  // x & ~y, x | ~y, x ^ ~y as andc, orc, eqv
  bool notOperand(Inst* i) {
    Inst *x = i->args[0], *y = i->args[1];
    if (folded[x->id] == F_NOT && x->op == ::Op::Not)
      std::swap(x, y);
    if (folded[y->id] != F_NOT || y->op != ::Op::Not)
      return false;
    put(mR(i->op == ::Op::And ? ANDC : i->op == ::Op::Or ? ORC
                                                         : EQV,
           v(i), reg(x), reg(y->args[0])));
    return true;
  }

  // stack slots for moves between register files without fmove: one per
  // conversion of a block, so the scheduler may overlap them
  Vec<u32> cvtSlots;
  u32 cvtNext = 0;
  void prepare(Block* b) override {
    cvtNext = 0;
    // fold condbr of two integer compares (c1 & c2, c1 | c2) into two branches
    Inst* t = b->term();
    if (t && t->op == ::Op::CondBr) {
      Inst* c = t->args[0];
      if ((c->op == ::Op::And || c->op == ::Op::Or) && c->bb == b && !isVecTy(c->ty) && realUsers(c) == 1) {
        Inst *c1 = c->args[0], *c2 = c->args[1];
        if (c1 != c2 && isCmp(c1->op) && isCmp(c2->op) && c1->bb == b && c2->bb == b &&
            !isVecTy(c1->args[0]->ty) && !isVecTy(c2->args[0]->ty) &&
            realUsers(c1) == 1 && realUsers(c2) == 1) {
          folded[c->id] = F_COND;
          folded[c1->id] = F_COND;
          folded[c2->id] = F_COND;
        }
      }
    }
  }

  // POWER8 moves between the register files, else they go through memory
  bool fmove() const { return !w32 && (M.features & FT_FMOVE); }
  bool vsx() const { return !w32 && (ext & EXT_VSX); }
  bool isa3() const { return !w32 && (ext & EXT_ISA3); }
  bool fpcvt() const { return !w32 && (ext & EXT_FPCVT); }

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0; }
  MInst mov(u32 d, u32 s) {
    MInst m = mMV(d, s);
    if (fp(d))
      m.op = P_FMV;
    return m;
  }

  // FPUs before POWER8 cannot move to and from GPRs, data goes through memory
  u32 cvtSlot() {
    if (cvtNext == cvtSlots.n) {
      mf.slots.push(MSlot{8, 8, 0});
      cvtSlots.push(mf.slots.n - 1);
    }
    return cvtSlots[cvtNext++];
  }
  static MInst atSlot(MInst m, i64 off, u32 s) {
    m.flags = MF_FRAME;
    m.sym = s;
    m.imm = off;
    return m;
  }
  // a doubleword between the register files (through memory without direct moves)
  u32 toFpr(u32 x) {
    u32 t = newV(RC_FP);
    if (fmove())
      put(mI(MTVSRD, t, x, 0));
    else {
      u32 s = cvtSlot();
      put(atSlot(mS(STD, R1, x, 0), 0, s));
      put(atSlot(mI(LFD, t, R1, 0), 0, s));
    }
    return t;
  }
  u32 toGpr(u32 f, u32 t) {
    if (fmove())
      put(mI(MFVSRD, t, f, 0));
    else {
      u32 s = cvtSlot();
      put(atSlot(mS(STFD, R1, f, 0), 0, s));
      put(atSlot(mI(LD, t, R1, 0), 0, s));
    }
    return t;
  }
  // d = m ? y : x for a mask m of all zeros or ones
  void blend(u32 d, u32 x, u32 y, u32 m) {
    u32 t = newV(), u = newV();
    put(mR(XOR, t, x, y));
    put(mR(AND, u, t, m));
    put(mR(XOR, d, x, u));
  }

  // 64-bit conversions to f32 or from u64 without ISA 2.06's fcfids,
  // fcfidu and fcfidus, from the signed fcfid (POWER4, e5500)
  void itof(Inst* i) {
    u32 x = reg(i->args[0]);
    bool sg = i->ty == IT_F32;
    u32 y = x, e = 0;
    // unsigned from 2^63 on: half of it, the dropped bit kept as a sticky
    // bit, doubled after the conversion
    if (!i->sign) {
      u32 h = newV(), l = newV(), hs = newV(), m = newV();
      put(mI(SRDI, h, x, 1));
      put(mI(CLRLDI, l, x, 63));
      put(mR(OR, hs, h, l));
      put(mI(SRADI, m, x, 63));
      y = newV();
      blend(y, x, hs, m);
      e = newV();
      put(mI(SRDI, e, x, 63));
    }
    // singles: outside [-2^53, 2^53) rounded to odd at bit 11, so fcfid is
    // exact and the rounding to single the only one (rounding to odd: Boldo
    // and Melquiond, IEEE Trans. Computers 57(4), 2008)
    if (sg) {
      u32 t = newV(), t1 = newV(), t2 = newV(), t3 = newV(), m = newV();
      put(mI(SRADI, t, y, 53));
      put(mI(ADDI, t1, t, 1));
      put(mI(SRDI, t2, t1, 1));
      put(mI(NEG, t3, t2, 0));
      put(mI(SRADI, m, t3, 63));
      u32 s = newV(), s1 = newV(), s2 = newV(), s3 = newV(), s4 = newV(), z = newV();
      put(mI(CLRLDI, s, y, 53));
      put(mI(ADDI, s1, s, 2047));
      put(mR(OR, s2, s1, y));
      put(mI(SRDI, s3, s2, 11));
      put(mI(SLDI, s4, s3, 11));
      blend(z, y, s4, m);
      y = z;
    }
    u32 c = newV(RC_FP);
    put(mI(FCFID, c, toFpr(y), 0));
    if (!i->sign) {
      u32 ec = newV(RC_FP);
      put(mI(FCFID, ec, toFpr(e), 0));
      // c * e + c: doubled from 2^63 on, exact, rounded once to single
      MInst m = mR(FMADD, v(i), c, ec);
      m.nu = 3;
      m.r[3] = c;
      m.imm = sg;
      put(m);
    } else
      put(mI(FRSP, v(i), c, 0));
  }
  // unsigned: from 2^63 on fctidz saturates to 2^63 - 1, then the
  // conversion of x - 2^63 plus 2^63
  void ftou(Inst* i) {
    u32 x = reg(i->args[0]), a = newV(RC_FP), c = newV(RC_FP), s = newV(RC_FP), b = newV(RC_FP);
    put(mI(FCTIDZ, a, x, 0));
    poolLoad(c, 0x43e0000000000000ull, false);
    put(mR(FSUB, s, x, c));
    put(mI(FCTIDZ, b, s, 0));
    u32 ga = toGpr(a, newV()), gb = toGpr(b, newV()), t = newV(), m = newV(), u = newV(), u1 = newV(), u2 = newV();
    put(mI(ADDI, t, ga, 1));
    put(mI(SRADI, m, t, 63));
    put(mR(ADD, u, gb, t));
    put(mR(SUBF, u1, ga, u));
    put(mR(AND, u2, u1, m));
    put(mR(ADD, v(i), u2, ga));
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
  // the table holds the targets' offsets from its start; its address is
  // TOC-relative (64-bit) or comes from LR, saved like for calls
  void jumpTable(Inst* i) {
    u32 t = newV(), s = newV(), e = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = 1;
    l.r[0] = t;
    l.sym = table(i->bb);
    put(l);
    mf.hasCalls |= w32;
    put(mI(w32 ? SLWI : SLDI, s, reg(i->args[0]), 2));
    MInst ld = mI(w32 || sx ? LWZ : LWA, e, t, 0);
    ld.nu = 2;
    ld.r[2] = s;
    ld.base = 1;
    ld.index = 2;
    put(ld);
    if (sx && !w32)
      put(mI(EXTSW, e, e, 0));
    put(mR(ADD, q, t, e));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }
  // address of data: TOC-relative (64-bit), absolute or PC-relative (32-bit
  // pic, its bcl uses LR, saved like for calls)
  void la(u32 d, u32 sym, bool func = false) {
    MInst m;
    m.op = func ? P_LAF : P_LA;
    m.nd = 1;
    m.r[0] = d;
    m.sym = sym;
    put(m);
    if (w32 && pic)
      mf.hasCalls = true;
  }
  void poolLoad(u32 d, u64 bits, bool single) {
    u32 g = poolEntry(bits, single ? 4 : 8);
    MInst m = mI(single ? LFS : LFD, d, R2, 0);
    m.aux = 1;
    if (!w32) {
      m.flags = MF_DATA;
      m.sym = g;
      put(m);
      return;
    }
    m.r[1] = newV();
    la(m.r[1], g);
    put(m);
  }

  // FPRs hold singles in double format, so f32 constants use the double bits
  void fconst(u32 d, Inst* c) {
    if (!fmove()) {
      poolLoad(d, (u64)c->imm, c->ty == IT_F32);
      return;
    }
    u64 bits = (u64)c->imm;
    if (c->ty == IT_F32) {
      float fl;
      u32 u = (u32)bits;
      memcpy(&fl, &u, 4);
      double db = fl;
      memcpy(&bits, &db, 8);
    }
    u32 t = newV();
    li(cb->insts, t, (i64)bits);
    put(mI(MTVSRD, d, t, 0));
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
      li(cb->insts, t, i->imm);
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst m = mI(ADDI, t, R1, 0);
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
    if (isVecTy(a->ty)) {
      u32 s = reg(a);
      put(mR(VOR, dst, s, s));
      return;
    }
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a))
      li(cb->insts, dst, a->imm);
    else
      put(mov(dst, reg(a)));
  }

  void rr(u16 op, Inst* d, Inst* a, Inst* b) {
    u32 ra = reg(a), rb = reg(b);
    put(mR(op, v(d), ra, rb));
  }

  // addc, addic and subfc setting CA for the AddC or SubC after them (kept
  // though nothing else reads them); adde, and a - k - !CA as a + ~k + CA
  void carry(Inst* d, Inst* a, Inst* b) {
    if ((d->op == ::Op::Add || d->op == ::Op::AddC) && isC(a))
      std::swap(a, b);
    bool c = isC(b);
    i64 k = !c ? 0 : d->op == ::Op::SubC ? ~b->imm
                                         : b->imm;
    u32 ra = reg(a);
    MInst m;
    if (d->op == ::Op::Add)
      m = c && fits16(k) ? mI(ADDIC, v(d), ra, k) : mR(ADDC, v(d), ra, reg(b));
    else if (d->op == ::Op::Sub)
      m = c && k && fits16(-k) ? mI(ADDIC, v(d), ra, -k) : mR(SUBFC, v(d), reg(b), ra);
    else if (d->op == ::Op::SubC && !c)
      m = mR(SUBFE, v(d), reg(b), ra);
    else if (c && (k == 0 || k == -1))
      m = mI(k ? ADDME : ADDZE, v(d), ra, 0);
    else
      m = mR(ADDE, v(d), ra, c ? kreg(k) : reg(b));
    if (d->op == ::Op::Add || d->op == ::Op::Sub)
      m.flags |= MF_VOL;
    put(m);
  }
  u32 kreg(i64 k) {
    u32 t = newV();
    li(cb->insts, t, k);
    return t;
  }

  // compare into cr0, signed or unsigned
  // compare c's operands as words, or as words of 32 bits for imm 32
  // a constant first swaps the operands: lt and gt trade places in bit
  void cmp(Inst* c, bool uns, u32* bit = nullptr) {
    u8 cc;
    if (bit && flagsHold(c, cc)) {
      *bit = cc;
      return;
    }
    Inst *a = c->args[0], *b = c->args[1];
    bool w = w32 || c->imm == 32;
    if (bit && isC(a) && !isC(b)) {
      std::swap(a, b);
      *bit = *bit == CR_LT ? (u32)CR_GT : *bit == CR_GT ? (u32)CR_LT
                                                        : *bit;
    }
    u32 ra = reg(a);
    if (isK0(b) && recorded(ra)) {
      if (bit)
        flagsSet(c, (u8)*bit);
      return;
    }
    MInst m;
    m.r[0] = ra;
    if (isC(b) && (uns ? fitsU16(b->imm) : fits16(b->imm))) {
      m.op = w ? (uns ? CMPLWI : CMPWI) : (uns ? CMPLDI : CMPDI);
      m.nu = 1;
      m.imm = b->imm;
    } else {
      m.op = w ? (uns ? CMPLW : CMPW) : (uns ? CMPLD : CMPD);
      m.nu = 2;
      m.r[1] = reg(b);
    }
    put(m);
    if (bit)
      flagsSet(c, (u8)*bit);
  }

  // r from an andi. (or vector compare when vec) of this block with CR
  // unchanged since: its CR stands for the compare (PowerPC Compiler Writer's
  // Guide 3.1.1.3)
  bool recorded(u32 r, bool vec = false) {
    for (u32 k = cb->insts.n; k-- > 0;) {
      MInst& m = cb->insts[k];
      if (m.flags & MF_DBG)
        continue;
      if (vec ? (m.op >= VCMPEQUB && m.op <= VCMPGTUD && m.r[0] == r) : (m.op == ANDI && m.r[0] == r)) {
        if (vec) {
          m.aux = 1;
          flagsCond = nullptr;
        }
        m.flags |= MF_VOL;
        return true;
      }
      SchedInfo si;
      T.schedInfo(m, si);
      if (si.cls == OC_NONE)
        return false;
      for (u32 d : si.defs)
        if (d == RES0)
          return false;
      if (vec)
        for (u32 u : si.uses)
          if (u == RES0)
            return false;
      for (u32 j = 0; j < m.nd; j++)
        if (m.r[j] == r)
          return false;
    }
    return false;
  }
  // rlwimi rotates any field of y's low word into x's (on 64-bit keeping
  // x's upper half, else cleared first), rldimi y's low bits into a field
  // of the doubleword; a constant one from li where and and ori would not
  // do as well
  bool hasInsert() override { return true; }
  bool insertOk(const Insert& r) override {
    u64 K = (u64)r.k << r.lsb;
    if ((r.bits == 64 && r.off) || (r.bits == 32 && !w32 && !r.upx && !r.up0))
      return false;
    return r.y || (fits16(r.k) && (!fitsU16((i64)K) || (r.lsb && r.lsb + r.width < r.bits)));
  }
  void insert(Inst* i, const Insert& r) {
    u32 s = r.y ? reg(r.y) : newV();
    if (!r.y)
      li(cb->insts, s, r.k);
    if (r.bits == 32 && !w32 && !r.upx)
      put(mI(CLRLDI, v(i), reg(r.x), 32));
    else
      put(mov(v(i), reg(r.x)));
    MInst m = mR(r.bits == 64 ? RLDIMI : RLWIMI, v(i), v(i), s);
    m.imm = r.bits == 64 ? r.lsb | (64 - r.lsb - r.width) << 8 : ((r.lsb - r.off) & 31) | (32 - r.lsb - r.width) << 8 | (31 - r.lsb) << 16;
    put(m);
  }
  // d = a & the run of len ones from bit n: rlwinm in the low word, rldicl or rldicr
  static MInst maskRot(u32 d, u32 a, u32 n, u32 len) {
    if (n + len <= 32 || (n && n + len != 64))
      return mI(RLWINM, d, a, ((32 - n - len) & 31) | ((31 - n) & 31) << 8);
    return n ? mI(CLRRDI, d, a, n) : mI(CLRLDI, d, a, 64 - len);
  }
  bool emitShiftMask(Inst* i, Inst* a, u32 n, u32 len) {
    if ((a->op != ::Op::ShrL && a->op != ::Op::ShrA && a->op != ::Op::Shl) || !isC(a->args[1]))
      return false;
    u32 bits = w32 ? 32 : 64;
    u32 c = (u32)(a->args[1]->imm & (bits - 1));
    if (!c)
      return false;
    u32 rx = reg(a->args[0]);
    if (n + len <= 32) {
      if (a->op == ::Op::Shl) {
        if (c >= n + len)
          return false;
        if (n < c) {
          len -= c - n;
          n = c;
        }
        put(mI(RLWINM, v(i), rx, ((32 - n - len) & 31) | ((31 - n) & 31) << 8 | c << 16));
        return true;
      }
      if (n + len + c <= 32) {
        put(mI(RLWINM, v(i), rx, ((32 - n - len) & 31) | ((31 - n) & 31) << 8 | ((32 - c) & 31) << 16));
        return true;
      }
      if (w32 && a->op == ::Op::ShrL && n < 32 - c) {
        len = 32 - c - n;
        put(mI(RLWINM, v(i), rx, ((32 - n - len) & 31) | ((31 - n) & 31) << 8 | ((32 - c) & 31) << 16));
        return true;
      }
    }
    if (!w32 && !n && a->op != ::Op::Shl) {
      if (len + c <= 64) {
        put(mI(CLRLDI, v(i), rx, (64 - len) | ((64 - c) & 63) << 8));
        return true;
      }
      if (a->op == ::Op::ShrL) {
        put(mI(CLRLDI, v(i), rx, c | ((64 - c) & 63) << 8));
        return true;
      }
    }
    return false;
  }
  static bool cmpZeroInBlock(Inst* i) {
    for (Inst* u : i->users)
      if (u->bb == i->bb && (u->op == ::Op::CondBr || (isCmp(u->op) && (isK0(u->args[0]) || isK0(u->args[1])))))
        return true;
    return false;
  }

  // cr0 bit and whether it must be set for the condition to hold
  static void cond(::Op op, u32& bit, bool& t, bool& uns) {
    uns = op == ::Op::LtU || op == ::Op::LeU;
    switch (op) {
    case ::Op::Eq:
      bit = CR_EQ;
      t = true;
      break;
    case ::Op::Ne:
      bit = CR_EQ;
      t = false;
      break;
    case ::Op::LtS:
    case ::Op::LtU:
      bit = CR_LT;
      t = true;
      break;
    case ::Op::LeS:
    case ::Op::LeU:
      bit = CR_GT;
      t = false;
      break;
    default: fatal("internal: bad compare");
    }
  }

  // X-form: base + index, without shift or displacement
  bool dispOk(i64 d) override { return fits16(d); }
  // 64-bit: addis of r2 and the access at the low part, DS-form (ld, std,
  // lwa) where it is a multiple of 4
  bool dataFold(Inst* g, i64 d, u32 size) override { return !w32 && (size <= 4 || (M.globals[(u32)g->imm].align >= 4 && !(d & 3))); }

  void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
    bool ds = m.op == LWA || m.op == LD || m.op == STD;
    if (r.slot >= 0) {
      m.r[baseIdx] = R1;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (foldsData && !r.index && r.base->op == ::Op::Global &&
               (!ds || (M.globals[(u32)r.base->imm].align >= 4 && !(r.disp & 3))) &&
               dataFolded(r.base, r.disp, size)) {
      m.r[baseIdx] = R2;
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

  // update forms (pre: lwzu, stfdu): not lwa (no D form), not byte-reversed
  // accesses (no update forms), DS forms (ldu, stdu) only at multiples of 4
  bool updateOk(Inst* m, Inst* u, i64 c, bool pre) override {
    bool st = m->op == ::Op::Store;
    if (st) {
      Inst* b = m->args[1];
      if (b->op == ::Op::Bswap && !swapLoad(b) && swapStores(b))
        return false;
    } else if (Inst* ru = realUser(m); ru && ru->op == ::Op::Bswap && swapLoad(ru))
      return false;
    bool f = isFloatTy(st ? m->args[1]->ty : m->ty);
    if (!f && m->size == 8 && (c & 3))
      return false;
    if (!f && !st && !w32 && m->sign && m->size == 4 && isC(u->args[1]))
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
    static const u16 ops[][4] = {{LBZ, LHZ, LWZ, LD}, {LBZ, LHA, LWA, LD}};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    u16 op = isFloatTy(i->ty) ? (u16)(i->size == 4 ? LFS : LFD) : ops[i->sign][k];
    if (w32 && op == LWA)
      op = LWZ;
    // microcoded lwa and lha (Cell): the zero-extending load, then extsw or extsh
    u16 ext = !isFloatTy(i->ty) && i->sign ? (k == 0 ? EXTSB : sx && op == LWA ? EXTSW
                                                           : sx && op == LHA   ? EXTSH
                                                                               : 0)
                                           : 0;
    if (ext == EXTSW || ext == EXTSH)
      op = op == LWA ? LWZ : LHZ;
    MInst m = mI(op, v(i), 0, 0);
    if (!updateForm(m, i, false))
      addrMode(i->args[0], m, 1, i->size);
    put(m);
    if (ext)
      put(mI(ext, v(i), v(i), 0));
  }

  void store(Inst* i) {
    static const u16 ops[] = {STB, STH, STW, STD};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 4 ? STFS : STFD) : ops[k], 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    if (!updateForm(m, i, true))
      addrMode(i->args[0], m, 0, i->size);
    put(m);
  }

  // P_ENTRY and P_CALL aux bits 0-7 r3-r10, 8-20 f1-f13; arguments and
  // results in r3 and up, f1 and up
  static u32 argBit(u32 r) { return r >= F1 ? 1u << (ARG_GPRS + r - F1) : 1u << (r - R3); }
  static u32 argReg(const ArgLoc& l) { return l.fp ? F1 + l.reg : R3 + l.reg; }

  // stack argument store and load by type: words, singles, doubles
  static u16 stOp(u8 ty) { return ty == IT_F32 ? STFS : ty == IT_F64 ? STFD
                                                                     : STW; }
  static u16 ldOp(u8 ty) { return ty == IT_F32 ? LFS : ty == IT_F64 ? LFD
                                                                    : LWZ; }

  // a stack argument word: 32-bit words, singles and doubles, 64-bit
  // doublewords and doubles (singles of aggregate images)
  u16 stackOp(const ArgLoc& l, u8 ty, bool load) {
    if (w32)
      return load ? ldOp(ty) : stOp(ty);
    if (!isFloatTy(ty))
      return load ? LD : STD;
    return l.single ? (load ? LFS : STFS) : (load ? LFD : STFD);
  }
  // the locations are the callee's: a 32-bit pair's low word in r4 comes
  // first, CallRes takes the high word from r3
  void call(Inst* i) {
    const CallSig& g = callSig(i);
    // an indirect call's target comes first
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
        put(mS(stackOp(al[k], i->args[k + first]->ty, false), R1, av[k], al[k].off));
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        put(mov(argReg(al[k]), av[k]));
        c.aux |= argBit(argReg(al[k]));
      }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), argReg(g.rets[0])));
  }

  // ELFv2: not to a function another module may provide (a call stub
  // saves r2 for the TOC restore after the call)
  bool tailOk(Inst* i) override { return w32 || !(T.object || T.pic) || !M.funcs[(u32)i->imm]->exported; }
  bool tailStack() override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 0; k < av.n; k++)
      if (g.locs[k].stack) {
        MInst s = mS(stackOp(g.locs[k], i->args[k]->ty, false), R1, av[k], g.locs[k].off);
        s.flags = MF_INARG;
        put(s);
      }
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++) {
      if (g.locs[k].stack)
        continue;
      put(mov(argReg(g.locs[k]), av[k]));
      c.aux |= argBit(argReg(g.locs[k]));
    }
    c.sym = (u32)i->imm;
    put(c);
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
    case ::Op::FNeg: put(mI(FNEG, v(i), reg(a), 0)); break;
    case ::Op::FAbs: put(mI(FABS, v(i), reg(a), 0)); break;
    case ::Op::FSqrt: put(mI(FSQRT, v(i), reg(a), single)); break;
    // friz, frim, frip, frin (halves away from zero); no mode to even
    case ::Op::FRound: {
      static const u8 k[] = {1, 3, 2, 0};
      put(mI(FRI, v(i), reg(a), k[i->imm]));
      break;
    }
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      MInst m = mR(FMADD, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = rc;
      m.imm = single;
      m.aux = neg >> 1;
      put(m);
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      // isel of 1 or 0 on the bit (a <= b: neither gt nor unordered)
      if (M.features & FT_SELECT) {
        u32 bit, one = kreg(1), t = i->op == ::Op::FLe ? newV() : v(i);
        bool tr;
        fcmp(i, bit, tr);
        u32 ra = tr ? one : R0, rb = tr ? kreg(0) : one;
        MInst m = mR(ISEL, t, ra, rb);
        m.imm = bit;
        put(m);
        if (i->op == ::Op::FLe) {
          m = mR(ISEL, v(i), R0, t);
          m.imm = 3;
          put(m);
        }
        break;
      }
      MInst c = mP(FCMPU);
      c.nu = 2;
      c.r[0] = reg(a);
      c.r[1] = reg(b);
      put(c);
      // unordered leaves LT, GT and EQ clear; a <= b ors LT into EQ first
      MInst s = mP(SETCR);
      s.nd = 1;
      s.r[0] = v(i);
      s.imm = i->op == ::Op::FLt ? CR_LT : i->op == ::Op::FNe ? (CR_EQ | 0x10)
                                       : i->op == ::Op::FLe   ? (CR_EQ | 0x20)
                                                              : CR_EQ;
      put(s);
      break;
    }
    // 32-bit: the double 2^52 + 2^31 + x (or 2^52 + x unsigned) built in memory
    // minus the same constant without x gives x exactly
    case ::Op::IToF:
      if (w32) {
        u32 x = reg(a), lo = x, hi = newV();
        if (i->sign) {
          lo = newV();
          put(mI(XORIS, lo, x, 0x8000));
        }
        li(cb->insts, hi, 0x43300000);
        u32 sl = cvtSlot();
        put(atSlot(mS(STW, R1, hi, 0), be ? 0 : 4, sl));
        put(atSlot(mS(STW, R1, lo, 0), be ? 4 : 0, sl));
        u32 d = newV(RC_FP), c = newV(RC_FP), r = i->ty == IT_F32 ? newV(RC_FP) : v(i);
        put(atSlot(mI(LFD, d, R1, 0), 0, sl));
        poolLoad(c, i->sign ? 0x4330000080000000ull : 0x4330000000000000ull, false);
        put(mR(FSUB, r, d, c));
        if (i->ty == IT_F32)
          put(mI(FRSP, v(i), r, 0));
        break;
      } else if (!fpcvt() && (!i->sign || i->ty == IT_F32)) {
        itof(i);
        break;
      } else {
        put(mI(FCFID, v(i), toFpr(reg(a)), (i->ty == IT_F32) | (i->sign ? 0 : 2)));
        break;
      }
    // 32-bit: signed only, unsigned conversions are runtime helpers
    case ::Op::FToI:
      if (w32) {
        u32 t = newV(RC_FP), sl = cvtSlot();
        put(mI(FCTIWZ, t, reg(a), 0));
        put(atSlot(mS(STFD, R1, t, 0), 0, sl));
        put(atSlot(mI(LWZ, v(i), R1, 0), be ? 4 : 0, sl));
        break;
      } else if (!fpcvt() && !i->sign) {
        ftou(i);
        break;
      } else {
        u32 t = newV(RC_FP);
        put(mI(FCTIDZ, t, reg(a), i->sign ? 0 : 2));
        toGpr(t, v(i));
        break;
      }
    // singles already are in double format
    case ::Op::FConv:
      if (i->ty == IT_F32)
        put(mI(FRSP, v(i), reg(a), 0));
      else
        put(mov(v(i), reg(a)));
      break;
    default: fatal("internal: bad float operation");
    }
  }

  // r0 also serves as temporary for large offsets, so it is written last
  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mMV(R3 + k - 1, av[k]));
    put(mMV(R0, av[0]));
    MInst c = mP(SC);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mMV(v(i), R3));
  }

  // A compare's 0/1 value without mfcr (slow: 5 cycles on the e6500's CFX,
  // E6500RM table 10-4; 34 unpipelined on the Cell PPE, its Handbook's table
  // A-1): isel where the CPU has it; else (Hacker's Delight 2-12; the
  // PowerPC Compiler Writer's Guide, appendix D.1) == by leading zeros,
  // != and unsigned < by the carry, signed < by the sign bits and the carry,
  // tests of 0 by the sign bit, of low words by the sign of a wide difference
  void setCond(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    u32 bit, d = v(i);
    bool tr, uns, w = w32 || i->imm == 32, full = w32 || i->imm != 32;
    cond(i->op, bit, tr, uns);
    if (M.features & FT_SELECT) {
      u32 one = kreg(1);
      cmp(i, uns, &bit);
      u32 ra = tr ? one : R0, rb = tr ? kreg(0) : one;
      MInst m = mR(ISEL, d, ra, rb);
      m.imm = bit;
      put(m);
      return;
    }
    auto diff = [&]() {
      if (isC(a) && !isC(b))
        std::swap(a, b);
      if (isC(b) && !b->imm)
        return reg(a);
      u32 t = newV(), ra = reg(a);
      if (isC(b) && b->imm > 0 && b->imm < 0x10000)
        put(mI(XORI, t, ra, b->imm));
      else
        put(mR(XOR, t, ra, reg(b)));
      return t;
    };
    if (i->op == ::Op::Eq || (i->op == ::Op::Ne && !full)) {
      u32 x = diff(), z = newV();
      put(mI(w ? CNTLZW : CNTLZD, z, x, 0));
      put(mI(w32 ? SRWI : SRDI, i->op == ::Op::Ne ? z : d, z, w ? 5 : 6));
      if (i->op == ::Op::Ne)
        put(mI(XORI, d, z, 1));
      return;
    }
    if (i->op == ::Op::Ne) {
      u32 x = diff(), t = newV();
      put(mI(ADDIC, t, x, -1));
      put(mR(SUBFE, d, t, x));
      return;
    }
    // a - b borrows (CA clear) exactly for a < b: -(a < b) is CA - 1
    if (uns && full) {
      u32 t = newV(), m = newV(), ra = reg(a), rb = reg(b);
      bool lt = i->op == ::Op::LtU;
      put(mR(SUBFC, t, lt ? rb : ra, lt ? ra : rb));
      put(mR(SUBFE, m, t, t));
      put(lt ? mI(NEG, d, m, 0) : mI(ADDI, d, m, 1));
      return;
    }
    // x < 0 is its sign bit, x >= 0 its complement's (of the low word for imm 32)
    bool neg = i->op == ::Op::LtS && isK0(b) && !isC(a), nonneg = i->op == ::Op::LeS && isK0(a) && !isC(b);
    if (neg || nonneg) {
      u32 x = reg(neg ? a : b);
      if (nonneg) {
        u32 n = newV();
        put(mR(NOR, n, x, x));
        x = n;
      }
      put(mI(w ? SRWI : SRDI, d, x, w ? 31 : 63));
      return;
    }
    // a < b of low words: the sign of their extensions' difference, which
    // cannot overflow; a <= b is !(b < a)
    bool lt = i->op == ::Op::LtS || i->op == ::Op::LtU;
    if (!full) {
      u32 t = wideDiff(i), s = lt ? d : newV();
      put(mI(SRDI, s, t, 63));
      if (!lt)
        put(mI(XORI, d, s, 1));
      return;
    }
    // signed a >= b is (a >> 63) + (b >>> 63) + CA of a - b; a < b its
    // complement, a <= b is b >= a
    u32 rx = reg(lt ? a : b), ry = reg(lt ? b : a), sx = newV(), sy = newV(), t = newV(), g = lt ? newV() : d;
    put(mI(w ? SRAWI : SRADI, sx, rx, w ? 31 : 63));
    put(mI(w ? SRWI : SRDI, sy, ry, w ? 31 : 63));
    MInst s = mR(SUBFC, t, ry, rx);
    s.flags |= MF_VOL;
    put(s);
    put(mR(ADDE, g, sx, sy));
    if (lt)
      put(mI(XORI, d, g, 1));
  }
  // x + c, x - c and -c of an unsigned compare take the carry of its subfc
  // (PowerPC Compiler Writer's Guide D.5): addze adds CA, subfe gives CA - 1
  bool carryForm(Inst* c) { return (c->op == ::Op::LtU || c->op == ::Op::LeU) && (w32 || c->imm != 32); }
  // a low word's extension: none where the value is one already
  using ISel::ext32;
  u32 ext32(Inst* x, bool uns) {
    u32 r = reg(x);
    if (x->zeroAbove && x->zeroAbove <= (uns ? 32 : 31))
      return r;
    if (!uns && ((isC(x) && x->imm == (i32)x->imm) || (x->op == ::Op::SExt && x->imm <= 32) ||
                 (x->op == ::Op::Load && x->sign && x->size <= 4)))
      return r;
    u32 e = newV();
    put(uns ? mI(CLRLDI, e, r, 32) : mI(EXTSW, e, r, 0));
    return e;
  }
  // a - b of a low-word compare's extended operands (b - a for <=)
  u32 wideDiff(Inst* c) {
    bool uns = c->op == ::Op::LtU || c->op == ::Op::LeU, lt = c->op == ::Op::LtS || c->op == ::Op::LtU;
    Inst *a = c->args[lt ? 0 : 1], *b = c->args[lt ? 1 : 0];
    u32 x = ext32(a, uns), y = ext32(b, uns), t = newV();
    put(mR(SUBF, t, y, x));
    return t;
  }
  // -(a < b) of low words: the wide difference's sign mask (sradi), taken by
  // -c, x - c and x + c; -(a <= b) is its complement's
  bool signForm(Inst* c) { return !w32 && c->imm == 32 && c->op >= ::Op::LtS && c->op <= ::Op::LeU; }
  bool hasFoldsUse() override { return true; }
  bool foldsUse(Inst* c, Inst* u) override {
    if (u->ty != IT_W || carryUser(u))
      return false;
    bool neg = u->op == ::Op::Neg || (u->op == ::Op::Sub && u->args[1] == c && isK0(u->args[0]));
    if (signForm(c)) {
      if (M.features & FT_SELECT)
        return neg;
      bool lt = c->op == ::Op::LtS || c->op == ::Op::LtU;
      return neg || (lt && ((u->op == ::Op::Add && u->args[0] != u->args[1]) || (u->op == ::Op::Sub && u->args[1] == c && u->args[0] != c)));
    }
    if (!carryForm(c))
      return false;
    if (M.features & FT_SELECT)
      return neg;
    return (u->op == ::Op::Add && u->args[0] != u->args[1]) || neg ||
           (u->op == ::Op::Sub && u->args[1] == c && u->args[0] != c && c->op == ::Op::LtU);
  }
  // d = x + c, x - c (sub), -c (no x): CA is !c for a < b, c for a <= b
  void carryOp(Inst* d, Inst* x, Inst* c, bool sub) {
    if (x && sub && isK0(x))
      x = nullptr;
    if (signForm(c)) {
      bool lt = c->op == ::Op::LtS || c->op == ::Op::LtU;
      u32 m = x || !lt ? newV() : v(d);
      put(mI(SRADI, m, wideDiff(c), 63));
      if (x)
        put(sub ? mR(ADD, v(d), reg(x), m) : mR(SUBF, v(d), m, reg(x)));
      else if (!lt)
        put(mR(NOR, v(d), m, m));
      return;
    }
    u32 rx = x ? reg(x) : 0, ra = reg(c->args[0]), rb = reg(c->args[1]), t = newV();
    bool lt = c->op == ::Op::LtU;
    // its difference unused: kept for CA (MF_VOL) from dead code removal
    MInst s = mR(SUBFC, t, lt ? rb : ra, lt ? ra : rb);
    s.flags |= MF_VOL;
    put(s);
    if (x && !lt) {
      put(mI(ADDZE, v(d), rx, 0));
      return;
    }
    u32 m = x || !lt ? newV() : v(d);
    put(mR(SUBFE, m, t, t));
    if (x)
      put(sub ? mR(ADD, v(d), rx, m) : mR(SUBF, v(d), m, rx));
    else if (!lt)
      put(mR(NOR, v(d), m, m));
  }
  bool foldsSelect(Inst* c) override { return isCmp(c->op) || (isFCmp(c->op) && c->op != ::Op::FLe && isFloatTy(c->args[0]->ty)); }
  bool foldsBranch(Inst* c) override { return isCmp(c->op) || c->op == ::Op::VAll || (isFCmp(c->op) && isFloatTy(c->args[0]->ty)); }
  // fcmpu into cr0: unordered sets only SO (bit 3); a <= b is neither gt nor unordered
  void fcmp(Inst* c, u32& bit, bool& tr) {
    bit = c->op == ::Op::FLt ? CR_LT : c->op == ::Op::FLe ? CR_GT
                                                          : CR_EQ;
    tr = c->op == ::Op::FLt || c->op == ::Op::FEq;
    u8 cc;
    if (flagsHold(c, cc))
      return;
    MInst m = mP(FCMPU);
    m.nu = 2;
    m.r[0] = reg(c->args[0]);
    m.r[1] = reg(c->args[1]);
    put(m);
    flagsSet(c, (u8)bit);
  }
  void branch(Inst* t) {
    Inst* c = t->args[0];
    MInst b = mP(BC);
    b.sym = t->tgt[0]->id;
    if (folded[c->id] && c->op == ::Op::VAll) {
      b.imm = allLanes(c) | 0x10;
    } else if ((folded[c->id] || flagsCond == c) && isFCmp(c->op)) {
      u32 bit;
      bool tr;
      fcmp(c, bit, tr);
      if (c->op == ::Op::FLe) {
        MInst u = mP(BC);
        u.sym = t->tgt[1]->id;
        u.imm = 3 | 0x10;
        put(u);
      }
      b.imm = bit | (tr ? 0x10 : 0);
    } else if (folded[c->id] && (c->op == ::Op::And || c->op == ::Op::Or)) {
      bool isOr = c->op == ::Op::Or;
      u32 bit;
      bool tr, uns;
      for (u32 k = 0; k < 2; k++) {
        Inst* ck = c->args[k];
        cond(ck->op, bit, tr, uns);
        cmp(ck, uns, &bit);
        if (!k) {
          MInst b1 = mP(BC);
          b1.sym = t->tgt[isOr ? 0 : 1]->id;
          b1.imm = bit | ((tr == isOr) ? 0x10 : 0);
          put(b1);
        } else {
          b.imm = bit | (tr ? 0x10 : 0);
        }
      }
    } else if (folded[c->id] || (flagsCond == c && isCmp(c->op))) {
      u32 bit;
      bool tr, uns;
      cond(c->op, bit, tr, uns);
      cmp(c, uns, &bit);
      b.imm = bit | (tr ? 0x10 : 0);
    } else {
      u32 rc = reg(c);
      if (!recorded(rc)) {
        MInst m;
        m.op = w32 ? CMPWI : CMPDI;
        m.nu = 1;
        m.r[0] = rc;
        m.imm = 0;
        put(m);
      }
      b.imm = CR_EQ;
    }
    put(b);
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // --- POWER8 VMX/VSX vectors: element order of lxvw4x/lxvd2x is the same
  // for loads and stores, which element-wise loops need only ---
  static u32 lg(u32 bytes) { return bytes == 1 ? 0 : bytes == 2 ? 1
                                                 : bytes == 4   ? 2
                                                                : 3; }
  void vmem(MInst& m, Inst* a, u32 baseIdx) {
    Addr r = address(a, 16);
    if ((m.op == LXV || m.op == STXV) && !r.index) {
      if (r.slot >= 0) {
        m.r[baseIdx] = R1;
        m.flags = MF_FRAME;
        m.sym = (u32)r.slot;
        m.imm = r.disp;
        return;
      }
      if (r.base && !(r.disp & 15)) {
        m.r[baseIdx] = reg(r.base);
        m.imm = r.disp;
        return;
      }
    }
    if (r.slot < 0 && r.base && !(r.index && r.disp) && (r.index || r.disp)) {
      m.r[baseIdx] = reg(r.base);
      u32 x = m.nd + m.nu++;
      m.r[x] = r.index ? reg(r.index) : kreg(r.disp);
      m.base = (u8)baseIdx;
      m.index = (u8)x;
    } else {
      m.r[baseIdx] = reg(a);
    }
  }
  // vspltis, once per block and value
  u32 splatBlock = ~0u;
  Vec<MInst> splats;
  u32 vsplti(u32 k, i64 c) {
    if (splatBlock != (u32)(cb - &mf.blocks[0]))
      splats.clear();
    splatBlock = (u32)(cb - &mf.blocks[0]);
    for (const MInst& s : splats)
      if (s.op == VSPLTISB + k && s.imm == c)
        return s.r[0];
    MInst m = mI((u16)(VSPLTISB + k), newV(RC_VEC), 0, c);
    m.nu = 0;
    put(m);
    splats.push(m);
    return m.r[0];
  }
  // 0x80000000 in every word: -1 shifted by 31, the low bits of -1
  u32 signMask() {
    u32 o = vsplti(2, -1), t = newV(RC_VEC);
    put(mR(VSLW, t, o, o));
    return t;
  }
  // a shift count in every lane: vspltis with counts modulo the lane width
  u32 vcount(u32 k, u32 c) {
    if (k < 3)
      return vsplti(k, k == 2 && c >= 16 ? (i64)c - 32 : (i64)c);
    if (c < 16 || c >= 48)
      return vsplti(0, c >= 48 ? (i64)c - 64 : (i64)c);
    if (isa3()) {
      MInst m = mI(XXSPLTIB, newV(RC_VEC), 0, c);
      m.nu = 0;
      put(m);
      return m.r[0];
    }
    u32 r = kreg(c), t = newV(RC_VEC);
    put(mI(MTVSRD, t, r, 0));
    put(mR(XXPERMDI, t, t, t));
    return t;
  }

  u32 vecZero() override { return vsplti(2, 0); }

  // x ^ the lanes' sign bits: x (unsigned compares of flipped values)
  Inst* unflip(Inst* x) {
    if (x->op != ::Op::Xor)
      return nullptr;
    u64 sb = 1ull << (8 * laneBytes(x->ty) - 1);
    for (u32 k = 0; k < 2; k++) {
      Inst* s = x->args[k];
      if (s->op == ::Op::VSplat && isC(s->args[0]) && ((u64)s->args[0]->imm & (sb | (sb - 1))) == sb)
        return x->args[1 - k];
    }
    return nullptr;
  }
  bool ltU(Inst* c) { return c->op == ::Op::LtS && unflip(c->args[0]) && unflip(c->args[1]); }
  bool flipOnly(Inst* x) {
    if (x->op == ::Op::VSplat) {
      for (Inst* u : x->users)
        if (u->op != ::Op::DbgValue && (!flipOnly(u) || unflip(u) == x))
          return false;
      return true;
    }
    if (!unflip(x))
      return false;
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && !ltU(u))
        return false;
    return true;
  }
  // a lane compare that only its block's VAll tests, in the record form there;
  // an And tree of (-1 < x) (all lanes non-negative) folds to a vor tree + one vcmpgts.
  static bool isNonNeg(Inst* c) {
    return c->op == ::Op::LtS && !isVecFloat(c->ty) && c->args[0]->op == ::Op::VSplat &&
           isC(c->args[0]->args[0]) && c->args[0]->args[0]->imm == -1;
  }
  bool allNonNeg(Inst* x, Block* bb) {
    return x->bb == bb && realUsers(x) == 1 &&
           (isNonNeg(x) || (x->op == ::Op::And && allNonNeg(x->args[0], bb) && allNonNeg(x->args[1], bb)));
  }
  bool allFused(Inst* c) {
    Inst* u = realUser(c);
    if ((c->op == ::Op::Eq || c->op == ::Op::LtS) && realUsers(c) == 1 && u->op == ::Op::VAll && u->bb == c->bb)
      return true;
    if (!(c->op == ::Op::And || isNonNeg(c)))
      return false;
    Inst* top = c;
    while (realUsers(top) == 1 && (u = realUser(top))->op == ::Op::And && u->bb == c->bb)
      top = u;
    return top->op == ::Op::And && realUsers(top) == 1 && (u = realUser(top))->op == ::Op::VAll &&
           u->bb == c->bb && allNonNeg(top, c->bb);
  }
  u32 emitOrTree(Inst* x, Inst*& negOne) {
    if (isNonNeg(x)) {
      negOne = x->args[0];
      return reg(x->args[1]);
    }
    u32 a = emitOrTree(x->args[0], negOne), b = emitOrTree(x->args[1], negOne), d = newV(RC_VEC);
    put(mR(VOR, d, a, b));
    return d;
  }
  // vcmpequ, vcmpgts with the operands swapped, vcmpgtu of unflipped ones
  void vcmp(Inst* c, u32 d, bool rec) {
    u32 k = lg(laneBytes(c->ty));
    Inst *a = c->args[0], *b = c->args[1];
    u16 op = (u16)(VCMPEQUB + k);
    if (c->op == ::Op::LtS) {
      op = (u16)((ltU(c) ? VCMPGTUB : VCMPGTSB) + k);
      a = ltU(c) ? unflip(c->args[1]) : b;
      b = ltU(c) ? unflip(c->args[0]) : c->args[0];
    }
    MInst m = mR(op, d, reg(a), reg(b));
    m.aux = rec;
    m.flags |= rec ? MF_VOL : 0;
    put(m);
  }
  // VAll's condition in cr6: every lane of a fused compare true, or none of
  // the mask's lanes equal to zero (MF_VOL: the record kept for cr6 alone)
  u32 allLanes(Inst* c) {
    Inst* m = c->args[0];
    if (m->op == ::Op::And && allNonNeg(m, c->bb)) {
      Inst* negOne = nullptr;
      u32 o = emitOrTree(m, negOne);
      MInst e = mR((u16)(VCMPGTSB + lg(laneBytes(m->ty))), newV(RC_VEC), o, reg(negOne));
      e.aux = 1;
      e.flags |= MF_VOL;
      put(e);
      return CR_6 | CR_LT;
    }
    if (allFused(m)) {
      vcmp(m, newV(RC_VEC), true);
      return CR_6 | CR_LT;
    }
    u32 rm = reg(m);
    if (recorded(rm, true))
      return CR_6 | CR_LT;
    u32 z = vsplti(2, 0);
    MInst e = mR((u16)(VCMPEQUB + lg(laneBytes(m->ty))), newV(RC_VEC), rm, z);
    e.aux = 1;
    e.flags |= MF_VOL;
    put(e);
    return CR_6 | CR_EQ;
  }

  // e ^ ((t ^ e) & m), the vectorizer's blend, is vsel
  struct Blend {
    Inst *e, *t, *m, *a, *x;
  };
  bool blendOf(Inst* o, Blend& r) {
    if (o->op != ::Op::Xor || flipOnly(o))
      return false;
    for (u32 k = 0; k < 2; k++) {
      Inst *a = o->args[k], *e = o->args[1 - k];
      if (a->op != ::Op::And || a->bb != o->bb || realUsers(a) != 1)
        continue;
      for (u32 j = 0; j < 2; j++) {
        Inst* x = a->args[j];
        if (x->op != ::Op::Xor || x->bb != o->bb || realUsers(x) != 1 || (x->args[0] != e && x->args[1] != e))
          continue;
        r = Blend{e, x->args[x->args[0] == e], a->args[1 - j], a, x};
        return true;
      }
    }
    return false;
  }
  bool inBlend(Inst* x) {
    Inst* u = realUser(x);
    Blend r;
    if (!u || realUsers(x) != 1)
      return false;
    if (x->op == ::Op::And)
      return blendOf(u, r) && r.a == x;
    Inst* o = u->op == ::Op::And ? realUser(u) : nullptr;
    return x->op == ::Op::Xor && o && blendOf(o, r) && r.x == x;
  }

  // a 16-bit lane product only add x takes: vmladduhm a, b, the other addend
  Inst* mulOf(Inst* x) {
    for (u32 k = 0; x->op == ::Op::Add && x->ty == IT_V16 && k < 2; k++) {
      Inst* p = x->args[k];
      if (p->op == ::Op::Mul && p->bb == x->bb && realUsers(p) == 1)
        return p;
    }
    return nullptr;
  }
  bool inMla(Inst* p) { return p->op == ::Op::Mul && p->ty == IT_V16 && realUsers(p) == 1 && mulOf(realUser(p)) == p; }

  // lanes of 1 << s bytes extended to 1 << L into d: merges with zeros or
  // signed unpacks of the high half (big-endian numbering) or the low one,
  // the first by hi, the others where the previous left the lanes
  void widen(u32 d, u32 x, u32 s, u32 L, bool sign, bool hi) {
    u32 z = sign ? 0 : vsplti(2, 0);
    for (; s < L; s++, hi = be) {
      u32 t = s + 1 == L ? d : newV(RC_VEC);
      if (sign)
        put(mI((u16)((hi ? VUPKHSB : VUPKLSB) + s), t, x, 0));
      else
        put(mR((u16)((hi ? VMRGHB : VMRGLB) + s), t, z, x));
      x = t;
    }
  }
  // VUnpack: part j's elements of x, one half per level (big endian the
  // high one for a clear bit, little endian the low one)
  void unpack(Inst* i, u32 x) {
    u32 L = lg(laneBytes(i->ty)), s = lg(i->size), z = i->sign ? 0 : vsplti(2, 0);
    for (u32 l = s; l < L; l++) {
      bool bit = (u64)i->imm >> (L - 1 - l) & 1;
      bool hi = (be != bit) ^ (!be && !isa3() && !swapLE && l == s);
      u32 t = l + 1 == L ? v(i) : newV(RC_VEC);
      if (i->sign)
        put(mI((u16)((hi ? VUPKHSB : VUPKLSB) + l), t, x, 0));
      else
        put(mR((u16)((hi ? VMRGHB : VMRGLB) + l), t, z, x));
      x = t;
    }
  }
  // a VLoad of narrower elements, their n bytes in lane order: POWER8 loads
  // them into a general register (big endian shifted to the top); AltiVec
  // permutes the aligned vectors of the first and the last byte (one if
  // aligned to n) by lvsl (lvsr little endian)
  void extLoad(Inst* i, Inst* a) {
    u32 L = lg(laneBytes(i->ty)), s = lg(i->size), n = 16u >> (L - s), x = newV(RC_VEC);
    if (vsx()) {
      u32 g = newV();
      MInst m = mI(n == 8 ? LD : n == 4 ? LWZ
                                        : LHZ,
                   g, 0, 0);
      addrMode(a, m, 1, n);
      put(m);
      if (be && n < 8) {
        u32 h = newV();
        put(mI(SLDI, h, g, 64 - 8 * n));
        g = h;
      }
      put(mI(MTVSRD, x, g, 0));
    } else {
      u32 ra = reg(a), lo = newV(RC_VEC), hi = lo, c = newV(RC_VEC);
      put(mI(LVX, lo, ra, 0));
      if (!(i->aux & 2)) {
        u32 e = newV();
        hi = newV(RC_VEC);
        put(mI(ADDI, e, ra, n - 1));
        put(mI(LVX, hi, e, 0));
      }
      put(mI(be ? LVSL : LVSR, c, ra, 0));
      MInst m = mR(VPERM, x, be ? lo : hi, be ? hi : lo);
      m.nu = 3;
      m.r[3] = c;
      put(m);
    }
    widen(v(i), x, s, L, i->sign, be || vsx());
  }
  // a VStore of narrower elements: the lanes packed modulo with themselves
  // repeat their n bytes over the vector, stored from a general register
  // (POWER8) or as the words at the address aligned to n (AltiVec stvewx)
  void truncStore(Inst* i, Inst* a, Inst* b) {
    u32 L = lg(laneBytes(b->ty)), s = lg(i->size), n = 16u >> (L - s), x = reg(b);
    for (u32 w = L; w > s; w--) {
      u32 t = newV(RC_VEC);
      put(mR((u16)(VPKUHUM + w - 1), t, x, x));
      x = t;
    }
    if (vsx()) {
      u32 g = newV();
      put(mI(MFVSRD, g, x, 0));
      MInst m = mS(n == 8 ? STD : n == 4 ? STW
                                         : STH,
                   0, g, 0);
      addrMode(a, m, 0, n);
      put(m);
      return;
    }
    u32 ra = reg(a);
    if (!(i->aux & 2))
      fatal("internal: AltiVec truncating store not aligned to its bytes");
    for (u32 o = 0; o < n; o += 4) {
      MInst m = mS(STVEWX, ra, x, 0);
      if (o) {
        u32 c = kreg(o);
        m.nu = 3;
        m.r[2] = c;
        m.index = 2;
      }
      put(m);
    }
  }

  // a load of a permute control, which only VPerm takes as such
  static bool permCtl(Inst* c) {
    bool any = false;
    for (Inst* u : c->users) {
      if (u->op == ::Op::DbgValue)
        continue;
      if (u->op != ::Op::VPerm || u->args[1] != c || u->args[0] == c || (u->args.n > 2 && u->args[2] == c))
        return false;
      any = true;
    }
    return any;
  }
  // VStore aux 4 of size bytes (POWER8): pieces of 8, 4, 2 and 1 bytes from
  // the doubleword holding each (mfvsrd reads the first in big-endian
  // numbering, which holds the bytes 0 to 7 on big endian, 8 to 15 reversed
  // on little endian), shifted down
  void partStore(Inst* i, Inst* a, u32 x) {
    u32 ra = reg(a), sw = 0;
    u32 g[2] = {};
    for (u32 o = 0; o < i->size;) {
      u32 n = i->size - o >= 8 ? 8 : i->size - o >= 4 ? 4
                                 : i->size - o >= 2   ? 2
                                                      : 1,
          dw = o / 8, b = o % 8;
      if (!g[dw]) {
        u32 r = x;
        if ((dw == 1) == be) {
          if (!sw) {
            sw = newV(RC_VEC);
            MInst p = mR(XXPERMDI, sw, x, x);
            p.imm = 2;
            put(p);
          }
          r = sw;
        }
        g[dw] = newV();
        put(mI(MFVSRD, g[dw], r, 0));
      }
      u32 v = g[dw], sh = 8 * (be ? 8 - b - n : b);
      if (sh) {
        v = newV();
        put(mI(SRDI, v, g[dw], sh));
      }
      put(mS(n == 8 ? STD : n == 4 ? STW
                        : n == 2   ? STH
                                   : STB,
             ra, v, o));
      o += n;
    }
  }

  void vinst(Inst* i) {
    if (((i->op == ::Op::Xor || i->op == ::Op::VSplat) && flipOnly(i)) || allFused(i) || inMla(i) ||
        ((i->op == ::Op::And || i->op == ::Op::Xor) && inBlend(i)))
      return;
    if (Inst* p = mulOf(i)) {
      u32 ra = reg(p->args[0]), rb = reg(p->args[1]);
      MInst m = mR(VMLADDUHM, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = reg(i->args[i->args[0] == p]);
      put(m);
      return;
    }
    Blend bl;
    if (blendOf(i, bl)) {
      u32 re = reg(bl.e), rt = reg(bl.t);
      MInst m = mR(VSEL, v(i), re, rt);
      m.nu = 3;
      m.r[3] = reg(bl.m);
      put(m);
      return;
    }
    if (vecForm(i))
      return;
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u8 t = i->op == ::Op::VStore ? b->ty : i->op == ::Op::VAll || i->op == ::Op::VFirst ? a->ty
                                                                                        : i->ty;
    u32 k = lg(laneBytes(t)), bits = 8 * laneBytes(t);
    switch (i->op) {
    case ::Op::VLoad: {
      if (narrow(i)) {
        extLoad(i, a);
        break;
      }
      // little endian: a permute control complemented (vperm of swapped operands)
      if (!be && permCtl(i)) {
        u32 c = newV(RC_VEC);
        MInst m = mI(isa3() ? LXV : LXVD2X, isa3() ? c : newV(RC_VEC), 0, 0);
        vmem(m, a, 1);
        put(m);
        if (!isa3()) {
          MInst s = mR(XXPERMDI, c, m.r[0], m.r[0]);
          s.imm = 2;
          put(s);
        }
        put(mR(VNOR, v(i), c, c));
        break;
      }
      MInst m = mI(!vsx() ? LVX : isa3() ? LXV
                                         : LXVD2X,
                   swapLE ? newV(RC_VEC) : v(i), 0, 0);
      vmem(m, a, 1);
      put(m);
      if (swapLE) {
        MInst s = mR(XXPERMDI, v(i), m.r[0], m.r[0]);
        s.imm = 2;
        put(s);
      }
      break;
    }
    case ::Op::VStore: {
      if (vstoreGid[i->id]) {
        StoreGrp& g = vstoreGrps[vstoreGid[i->id] - 1];
        u32 pos = vstoreGpos[i->id], len = vstoreGlen[i->id];
        g.vals[pos] = reg(b);
        if (pos + 1 < len)
          break;
        u32 s = lg(i->size);
        bool firstHi = be || (!isa3() && !swapLE);
        u32 x = newV(RC_VEC);
        if (len == 2) {
          put(mR((u16)(VPKUHUM + s), x, firstHi ? g.vals[0] : g.vals[1], firstHi ? g.vals[1] : g.vals[0]));
        } else {
          u32 q01 = newV(RC_VEC), q23 = newV(RC_VEC);
          put(mR((u16)(VPKUHUM + s + 1), q01, be ? g.vals[0] : g.vals[1], be ? g.vals[1] : g.vals[0]));
          put(mR((u16)(VPKUHUM + s + 1), q23, be ? g.vals[2] : g.vals[3], be ? g.vals[3] : g.vals[2]));
          put(mR((u16)(VPKUHUM + s), x, firstHi ? q01 : q23, firstHi ? q23 : q01));
        }
        if (swapLE) {
          u32 sw = newV(RC_VEC);
          MInst p = mR(XXPERMDI, sw, x, x);
          p.imm = 2;
          put(p);
          x = sw;
        }
        MInst m = mS(isa3() ? STXV : STXVD2X, 0, x, 0);
        vmem(m, g.st0->args[0], 0);
        put(m);
        break;
      }
      if (narrow(i)) {
        truncStore(i, a, b);
        break;
      }
      if (i->aux == 4 && i->size < 16) {
        partStore(i, a, reg(b));
        break;
      }
      u32 x = reg(b);
      if (swapLE) {
        u32 s = newV(RC_VEC);
        MInst p = mR(XXPERMDI, s, x, x);
        p.imm = 2;
        put(p);
        x = s;
      }
      MInst m = mS(!vsx() ? STVX : isa3() ? STXV
                                          : STXVD2X,
                   0, x, 0);
      vmem(m, a, 0);
      put(m);
      break;
    }
    case ::Op::Eq:
    case ::Op::LtS: vcmp(i, v(i), false); break;
    case ::Op::VAll:
      if (!folded[i->id]) {
        MInst s = mP(SETCR);
        s.imm = allLanes(i);
        s.nd = 1;
        s.r[0] = v(i);
        put(s);
      }
      break;
    // POWER8: the zero lanes' byte bits gathered by vbpermq with the bit
    // numbers 8 j of the bytes in lane order j, the first by leading zeros
    case ::Op::VFirst: {
      if (!vsx())
        fatal("internal: VFirst without VSX");
      u32 z = kreg(0), c = newV(RC_VEC), p = newV(RC_VEC), n = newV(RC_VEC), g = newV(RC_VEC), r = newV(), q = newV(), ra = reg(a);
      put(mI(LVSL, c, z, 0));
      if (!be) {
        u32 f = vsplti(0, (swapLE || isa3()) ? 15 : 7), d = newV(RC_VEC);
        put(mR(VXOR, d, c, f));
        c = d;
      }
      put(mR(VSLB, p, c, vsplti(0, 3)));
      put(mR(VNOR, n, ra, ra));
      put(mR(VBPERMQ, g, n, p));
      put(mI(MFVSRD, r, g, 0));
      put(mI(CNTLZD, q, r, 0));
      u32 e = k ? newV() : v(i);
      put(mI(ADDI, e, q, -48));
      if (k)
        put(mI(SRWI, v(i), e, k));
      break;
    }
    case ::Op::VSplat: {
      if (isC(a) && t != IT_VF32 && t != IT_VF64) {
        i64 c = k == 0 ? (i8)a->imm : k == 1 ? (i16)a->imm
                                  : k == 2   ? (i32)a->imm
                                             : a->imm;
        if (k < 3 && c >= -16 && c <= 15) {
          MInst m = mI((u16)(VSPLTISB + k), v(i), 0, c);
          m.nu = 0;
          put(m);
          break;
        }
        if (k == 0 && isa3()) {
          MInst m = mI(XXSPLTIB, v(i), 0, c & 0xff);
          m.nu = 0;
          put(m);
          break;
        }
        if (k == 3 && (c == 0 || c == -1)) {
          MInst m = mI(VSPLTISW, v(i), 0, c);
          m.nu = 0;
          put(m);
          break;
        }
      }
      if ((t == IT_VF32 || t == IT_VF64) && a->op == ::Op::Const && a->imm == 0) {
        MInst m = mI(VSPLTISW, v(i), 0, 0);
        m.nu = 0;
        put(m);
        break;
      }
      u32 x = reg(a), tv = newV(RC_VEC);
      if (!vsx()) {
        // AltiVec: through an aligned stack slot, the word or single in
        // element 0 (little endian: lvx reverses the bytes, element 3)
        mf.slots.push(MSlot{16, 16, 0});
        u32 sa = newV();
        MInst ad = mI(ADDI, sa, R1, 0);
        ad.flags = MF_FRAME;
        ad.sym = mf.slots.n - 1;
        put(ad);
        put(mS(t == IT_VF32 ? STFS : STW, sa, x, 0));
        put(mI(LVX, tv, sa, 0));
        u32 e = k == 0 ? 3 : k == 1 ? 1
                                    : 0;
        put(mI((u16)(VSPLTB + k), v(i), tv, be ? e : (16u >> k) - 1));
        break;
      }
      if (t == IT_VF32) {
        put(mI(XSCVDPSPN, tv, x, 0));
        put(mI(XXSPLTW, v(i), tv, 0));
        break;
      }
      if (t == IT_VF64) {
        MInst m = mR(XXPERMDI, v(i), x, x);
        put(m);
        break;
      }
      if (k == 3) {
        put(mI(MTVSRD, tv, x, 0));
        put(mR(XXPERMDI, v(i), tv, tv));
        break;
      }
      // the word lands in element 1 (big-endian numbering): its low byte, half or word
      put(mI(MTVSRWZ, tv, x, 0));
      put(mI((u16)(VSPLTB + k), v(i), tv, k == 0 ? 7 : k == 1 ? 3
                                                              : 1));
      break;
    }
    case ::Op::VPack: {
      bool firstHi = be || (!isa3() && !swapLE);
      u32 ra = reg(a), rb = reg(b);
      put(mR(XXPERMDI, v(i), firstHi ? ra : rb, firstHi ? rb : ra));
      break;
    }
    case ::Op::VSwap: {
      u32 x = reg(a);
      MInst m = mR(XXPERMDI, v(i), x, x);
      m.imm = 2;
      put(m);
      break;
    }
    // realignment by -a (lvsr or lvsl and vperm, AltiVec PEM 3.1.6): an
    // aligned a takes all of hi;
    // little endian reverses the bytes, the control and the operands
    case ::Op::VAlignCtl: {
      u32 n = newV();
      put(mI(NEG, n, reg(a), 0));
      put(mI(be ? LVSR : LVSL, v(i), n, 0));
      break;
    }
    case ::Op::VUnpack: unpack(i, reg(a)); break;
    // vperm of a and zero by indexes into memory order; little endian (bytes
    // reversed) of zero and a by the complemented control; or'ed with the third
    case ::Op::VPerm: {
      u32 z = vsplti(2, 0), d = i->args.n > 2 ? newV(RC_VEC) : v(i), ra = reg(a);
      MInst m = mR(VPERM, d, be ? ra : z, be ? z : ra);
      m.nu = 3;
      m.r[3] = reg(b);
      put(m);
      if (i->args.n > 2)
        put(mR(VOR, v(i), d, reg(i->args[2])));
      break;
    }
    case ::Op::VNarrow: {
      u32 ra = reg(a), rb = reg(b);
      put(mR((u16)(VPKUHUM + k), v(i), be ? ra : rb, be ? rb : ra));
      break;
    }
    case ::Op::VRealign: {
      MInst m = mR(VPERM, v(i), reg(be ? a : b), reg(be ? b : a));
      m.nu = 3;
      m.r[3] = reg(i->args[2]);
      put(m);
      break;
    }
    // 16-bit products a * b + 0; AltiVec 32-bit ones lo a * lo b (vmulouh)
    // plus the cross products (vmsumuhm, b's halves rotated) shifted up by 16,
    // none where both high halves are zero
    case ::Op::Mul: {
      if (k == 2 && ((i->aux & 1) || (laneMax(a) <= 0xffff && laneMax(b) <= 0xffff))) {
        put(mR((i->aux & 1) ? VMULOSH : VMULOUH, v(i), reg(a), reg(b)));
        break;
      }
      u32 ra = reg(a), rb = reg(b), z = vsplti(2, 0), x = v(i), lo = 0, s = 0;
      if (k == 2) {
        u32 r = newV(RC_VEC);
        s = vsplti(2, -16);
        lo = newV(RC_VEC);
        x = newV(RC_VEC);
        put(mR(VMULOUH, lo, ra, rb));
        put(mR(VRLW, r, rb, s));
        rb = r;
      }
      MInst m = mR(k == 2 ? VMSUMUHM : VMLADDUHM, x, ra, rb);
      m.nu = 3;
      m.r[3] = z;
      put(m);
      if (k == 2) {
        u32 h = newV(RC_VEC);
        put(mR(VSLW, h, x, s));
        put(mR(VADDUWM, v(i), lo, h));
      }
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA:
    case ::Op::RotL:
    case ::Op::RotR: {
      u32 c = (u32)b->imm & (bits - 1);
      u16 op = i->op == ::Op::Shl ? (u16)(VSLB + k) : i->op == ::Op::ShrL ? (u16)(VSRB + k)
                                                  : i->op == ::Op::ShrA   ? (u16)(VSRAB + k)
                                                                          : (u16)(VRLB + k);
      if (i->op == ::Op::RotR)
        c = (bits - c) & (bits - 1);
      u32 ra = reg(a), cv = vcount(k, c);
      put(mR(op, v(i), ra, cv));
      break;
    }
    // VSX: the addend copied into d, xvmadda d, a, b (xvmsuba)
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      put(mR(VOR, v(i), rc, rc));
      MInst m = mR(XVMADDA, v(i), v(i), ra);
      m.nu = 3;
      m.r[3] = rb;
      m.imm = i->ty == IT_VF64;
      m.aux = neg >> 1;
      put(m);
      break;
    }
    // AltiVec: a * b + -0, a ^ -0
    case ::Op::FMul: {
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(VMADDFP, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = signMask();
      put(m);
      break;
    }
    case ::Op::FNeg: {
      u32 ra = reg(a);
      put(mR(VXOR, v(i), ra, signMask()));
      break;
    }
    case ::Op::FAbs: {
      u32 ra = reg(a), s = signMask(), m = newV(RC_VEC);
      put(mR(VNOR, m, s, s));
      put(mR(VAND, v(i), ra, m));
      break;
    }
    default: fatal("internal: no VSX form of vector '%s'", opName(i->op));
    }
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VStore || i->op == ::Op::VAll || i->op == ::Op::VFirst) {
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
      MInst m = mI(stackOp(l, i->ty, true), v(i), R1, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: put(mov(v(i), argReg(callSig(i->args[0]).rets[(u32)i->imm]))); break;
    case ::Op::Sp: put(mov(v(i), R1)); break;
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv:
    case ::Op::FNeg:
    case ::Op::FSqrt:
    case ::Op::FRound:
    case ::Op::FAbs:
    case ::Op::FMA:
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
    case ::Op::IToF:
    case ::Op::FToI:
    case ::Op::FConv:
      if (!folded[i->id])
        fop(i);
      break;
    // singles are in double format in FPRs: converted to word 0 and back
    case ::Op::Bitcast:
      if (isFloatTy(i->ty)) {
        u32 x = reg(a);
        if (i->ty == IT_F32) {
          u32 t = newV(), f = newV(RC_FP);
          put(mI(SLDI, t, x, 32));
          put(mI(MTVSRD, f, t, 0));
          put(mI(XSCVSPDPN, v(i), f, 0));
        } else
          put(mI(MTVSRD, v(i), x, 0));
      } else {
        u32 x = reg(a);
        if (a->ty == IT_F32) {
          u32 f = newV(RC_FP);
          put(mI(XSCVDPSPN, f, x, 0));
          put(mI(MFVSRD, v(i), f, 0));
          put(mI(SRDI, v(i), v(i), 32));
        } else
          put(mI(MFVSRD, v(i), x, 0));
      }
      break;
    case ::Op::Add:
      if (carryUser(i)) {
        carry(i, a, b);
        break;
      }
      if (folded[a->id] == F_COND || folded[b->id] == F_COND) {
        bool ca = folded[a->id] == F_COND;
        carryOp(i, ca ? b : a, ca ? a : b, false);
        break;
      }
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && fits16(b->imm))
        put(mI(ADDI, v(i), reg(a), b->imm));
      else if (isC(b) && !(b->imm & 0xffff) && fits16(b->imm >> 16))
        put(mI(ADDIS, v(i), reg(a), b->imm >> 16));
      else
        rr(ADD, i, a, b);
      break;
    case ::Op::AddC:
    case ::Op::SubC: carry(i, a, b); break;
    case ::Op::Sub:
      if (carryUser(i)) {
        carry(i, a, b);
        break;
      }
      if (folded[b->id] == F_COND) {
        carryOp(i, a, b, true);
        break;
      }
      if (isC(b) && fits16(-(u64)b->imm))
        put(mI(ADDI, v(i), reg(a), -(i64)(u64)b->imm));
      else if (isC(b) && !(-(u64)b->imm & 0xffff) && fits16((i64) - (u64)b->imm >> 16))
        put(mI(ADDIS, v(i), reg(a), (i64) - (u64)b->imm >> 16));
      else
        rr(SUBF, i, b, a);
      break;
    case ::Op::Mul:
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && fits16(b->imm))
        put(mI(MULLI, v(i), reg(a), b->imm));
      else
        rr(w32 || (i->lowBits && i->lowBits <= 32) ? MULLW : MULLD, i, a, b);
      break;
    case ::Op::DivS:
    case ::Op::DivU:
    case ::Op::RemS:
    case ::Op::RemU: {
      // 32-bit divides leave the upper half undefined in 64-bit mode: extended
      // where the users read it
      bool w = w32 || i->imm == 32, s = i->op == ::Op::DivS || i->op == ::Op::RemS;
      bool ext = !w32 && w && !(i->lowBits && i->lowBits <= 32);
      u32 ra = reg(a), rb = reg(b), d = ext ? newV() : v(i);
      if (i->op >= ::Op::RemS && isa3()) {
        put(mR(w ? (s ? MODSW : MODUW) : (s ? MODSD : MODUD), d, ra, rb));
      } else {
        u32 q = newV();
        put(mR(w ? (s ? DIVW : DIVWU) : (s ? DIVD : DIVDU), i->op <= ::Op::DivU ? d : q, ra, rb));
        if (i->op >= ::Op::RemS) {
          u32 p = newV();
          put(mR(w ? MULLW : MULLD, p, q, rb));
          put(mR(SUBF, d, p, ra));
        }
      }
      if (ext)
        put(s ? mI(EXTSW, v(i), d, 0) : mI(CLRLDI, v(i), d, 32));
      break;
    }
    case ::Op::MulHU: rr(w32 ? MULHWU : MULHDU, i, a, b); break;
    case ::Op::And:
      if (folded[i->id] == F_COND || notOperand(i))
        break;
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && fitsU16(b->imm) && !sr && cmpZeroInBlock(i)) {
        put(mI(ANDI, v(i), reg(a), b->imm));
        break;
      }
      if (u32 n, len; isC(b) && maskRun((u64)b->imm, w32 || (i->lowBits && i->lowBits <= 32), n, len)) {
        if (emitShiftMask(i, a, n, len))
          break;
        put(maskRot(v(i), reg(a), n, len));
        break;
      }
      if (isC(b) && fitsU16(b->imm) && !sr) {
        put(mI(ANDI, v(i), reg(a), b->imm));
        break;
      }
      rr(AND, i, a, b);
      break;
    case ::Op::Or:
      if (folded[i->id] == F_COND || notOperand(i))
        break;
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && fitsU16(b->imm))
        put(mI(ORI, v(i), reg(a), b->imm));
      else if (isC(b) && fitsU16Sh(b->imm, w32))
        put(mI(ORIS, v(i), reg(a), ((u64)b->imm >> 16) & 0xffff));
      else
        rr(OR, i, a, b);
      break;
    case ::Op::Xor:
      if (notOperand(i))
        break;
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && fitsU16(b->imm))
        put(mI(XORI, v(i), reg(a), b->imm));
      else if (isC(b) && fitsU16Sh(b->imm, w32))
        put(mI(XORIS, v(i), reg(a), ((u64)b->imm >> 16) & 0xffff));
      else
        rr(XOR, i, a, b);
      break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      int k = (int)i->op - (int)::Op::Shl;
      u32 bits = w32 ? 32 : 64;
      if (isC(b)) {
        u32 s = (u32)(b->imm & (bits - 1));
        if (!s)
          put(mMV(v(i), reg(a)));
        else
          put(mI((u16)((w32 ? SLWI : SLDI) + k), v(i), reg(a), s));
      } else {
        // shift amounts are taken modulo the word size like on the other targets
        u32 ra = reg(a), rb = reg(b), mb = w32 ? 5 : 6;
        if (!b->zeroAbove || b->zeroAbove > mb) {
          u32 t = newV();
          put(maskRot(t, rb, 0, mb));
          rb = t;
        }
        put(mR((u16)((w32 ? SLW : SLD) + k), v(i), ra, rb));
      }
      break;
    }
    case ::Op::RotL:
    case ::Op::RotR: {
      // only rotate left exists: a right rotate by s is a left one by -s
      u32 bits = (u32)i->imm;
      bool w = bits == 32;
      if (isC(b)) {
        u32 s = (u32)b->imm & (bits - 1);
        if (i->op == ::Op::RotR)
          s = (bits - s) & (bits - 1);
        put(mI(w ? ROTLWI : ROTLDI, v(i), reg(a), s));
      } else {
        u32 ra = reg(a), rb = reg(b);
        if (i->op == ::Op::RotR) {
          u32 t = newV();
          put(mI(NEG, t, rb, 0));
          rb = t;
        }
        put(mR(w ? ROTLW : ROTLD, v(i), ra, rb));
      }
      break;
    }
    case ::Op::Clz: {
      u32 n = (u32)i->imm, ra = reg(a);
      if (n == 64 || n == 32) {
        put(mI(n == 64 ? CNTLZD : CNTLZW, v(i), ra, 0));
      } else {
        u32 t = ra, c = newV();
        if (!a->zeroAbove || a->zeroAbove > n) {
          t = newV();
          put(mI(CLRLWI, t, ra, 32 - n));
        }
        put(mI(CNTLZW, c, t, 0));
        put(mI(ADDI, v(i), c, -(i64)(32 - n)));
      }
      break;
    }
    case ::Op::Popcnt: {
      u32 n = (u32)i->imm, ra = reg(a);
      if (n == 64) {
        put(mI(POPCNTD, v(i), ra, 0));
      } else if (a->zeroAbove && a->zeroAbove <= n) {
        put(mI(POPCNTW, v(i), ra, 0));
      } else {
        // popcntw counts both 32-bit halves independently, so zero-extend through clrlwi first
        u32 t = newV();
        put(mI(CLRLWI, t, ra, 32 - n));
        put(mI(POPCNTW, v(i), t, 0));
      }
      break;
    }
    case ::Op::Neg:
      if (folded[a->id] == F_COND)
        carryOp(i, nullptr, a, true);
      else
        put(mI(NEG, v(i), reg(a), 0));
      break;
    case ::Op::Not: {
      // nand, nor, eqv of the logical operation the not inverts
      if (folded[a->id] == F_NOT) {
        put(mR(a->op == ::Op::And ? NAND : a->op == ::Op::Or ? NOR
                                                             : EQV,
               v(i), reg(a->args[0]), reg(a->args[1])));
        break;
      }
      u32 ra = reg(a);
      put(mR(NOR, v(i), ra, ra));
      break;
    }
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id])
        setCond(i);
      break;
    // isel on the condition's cr0 bit (operands swapped where it must be
    // clear), or on the value's compare with 0
    case ::Op::Select: {
      Inst *x = b, *y = i->args[2];
      u32 bit = CR_EQ;
      bool tr = false, uns;
      if ((folded[a->id] || (flagsCond == a && a->op != ::Op::FLe)) && isFCmp(a->op)) {
        fcmp(a, bit, tr);
      } else if (folded[a->id] || (flagsCond == a && isCmp(a->op))) {
        cond(a->op, bit, tr, uns);
        cmp(a, uns, &bit);
      } else {
        MInst m;
        m.op = w32 ? CMPWI : CMPDI;
        m.nu = 1;
        m.r[0] = reg(a);
        m.imm = 0;
        put(m);
      }
      if (!tr)
        std::swap(x, y);
      u32 rx = isK0(x) ? R0 : reg(x), ry = reg(y);
      MInst m = mR(ISEL, v(i), rx, ry);
      m.imm = bit;
      put(m);
      break;
    }
    case ::Op::SExt:
      put(mI(i->imm == 8 ? EXTSB : i->imm == 16 ? EXTSH
                                                : EXTSW,
             v(i), reg(a), 0));
      break;
    case ::Op::ZExt:
      if (emitShiftMask(i, a, 0, (u32)i->imm))
        break;
      put(mI(w32 ? CLRLWI : CLRLDI, v(i), reg(a), (w32 ? 32 : 64) - i->imm));
      break;
    // byte swaps exist only within loads and stores (see expand.cc)
    case ::Op::Load: {
      Inst* u = nullptr;
      for (Inst* x : i->users)
        if (x->op != ::Op::DbgValue)
          u = x;
      if (!(u && u->op == ::Op::Bswap && swapLoad(u)))
        load(i);
      break;
    }
    case ::Op::Bswap: {
      u32 k = i->imm == 16 ? 0 : i->imm == 32 ? 1
                                              : 2;
      if (swapLoad(i) && k == 2 && !(ext & EXT_LDBRX)) {
        // without ldbrx: two lwbrx, the word at the lower address the high
        // half on little endian
        u32 p = reg(a->args[0]), p4 = newV(), x = newV(), y = newV(), h = newV();
        put(mI(ADDI, p4, p, 4));
        put(mI(LWBRX, x, p, 0));
        put(mI(LWBRX, y, p4, 0));
        put(mI(SLDI, h, be ? y : x, 32));
        put(mR(OR, v(i), h, be ? x : y));
      } else if (swapLoad(i)) {
        MInst m = mI((u16)(LHBRX + k), v(i), 0, 0);
        vmem(m, a->args[0], 1);
        put(m);
      } else if (!swapStores(i))
        fatal("internal: byte swap outside of a load or store");
      break;
    }
    case ::Op::Store:
      if (b->op == ::Op::Bswap && !swapLoad(b) && swapStores(b) && i->size == 8 && !(ext & EXT_LDBRX)) {
        u32 ra = reg(a), rv = reg(b->args[0]), p4 = newV(), h = newV();
        put(mI(ADDI, p4, ra, 4));
        put(mI(SRDI, h, rv, 32));
        put(mS(STWBRX, ra, be ? rv : h, 0));
        put(mS(STWBRX, p4, be ? h : rv, 0));
      } else if (b->op == ::Op::Bswap && !swapLoad(b) && swapStores(b)) {
        u32 k = i->size == 2 ? 0 : i->size == 4 ? 1
                                                : 2;
        MInst m = mS((u16)(STHBRX + k), 0, reg(b->args[0]), 0);
        vmem(m, a, 0);
        put(m);
      } else {
        store(i);
      }
      break;
    // X-form only: base + index, base + its displacement in a register
    // (invariant), or the address
    case ::Op::Prefetch: {
      Addr r = address(a, 1);
      MInst m = mS(DCBT, 0, 0, 0);
      m.nu = 1;
      m.aux = i->imm != 0;
      if (r.slot < 0 && r.base && !(r.index && r.disp)) {
        m.r[0] = reg(r.base);
        u32 x = r.index ? reg(r.index) : 0;
        if (r.disp) {
          x = newV();
          li(cb->insts, x, r.disp);
        }
        if (x) {
          m.r[1] = x;
          m.index = 1;
          m.nu = 2;
        }
      } else
        m.r[0] = reg(a);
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
    // counted loops: mtctr of the count plus one (CL_DEC), bdnz
    case ::Op::CountSet: {
      MInst m = mP(MTCTR);
      m.nu = 1;
      m.r[0] = reg(a);
      put(m);
      break;
    }
    case ::Op::CountBr: {
      MInst c = mP(BC);
      c.imm = 0x50;
      c.sym = i->tgt[0]->id;
      put(c);
      MInst j = mP(P_J);
      j.sym = i->tgt[1]->id;
      put(j);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        copyTo(argReg(f.abi.rets[k]), i->args[k]);
        r.aux |= argBit(argReg(f.abi.rets[k]));
      }
      put(r);
      break;
    }
    case ::Op::Ext64:
    case ::Op::Trunc64:
    default: fatal("internal: unexpected '%s' for this target", opName(i->op));
    }
  }

  void entry() override {
    MInst e = mP(P_ENTRY);
    for (ArgLoc& l : f.abi.locs)
      if (!l.stack)
        e.aux |= argBit(argReg(l));
    put(e);
  }
};

void PPC::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, *this, w32 && this->pic);
  s.run();
}

}  // namespace ppc
