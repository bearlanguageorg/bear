// rivr - RISC-V 64 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "riscv.h"
#include "codegen/isel.h"

namespace riscv {

RIVR_NOINLINE static void liSeq(Vec<MInst>& out, u32 rd, i64 v, bool zbs, bool zba) {
  if (fits12(v)) {
    pushI(out, ADDI, rd, ZERO, v);
    return;
  }
  // Zbs: a single bit neither lui nor addi gives (as LLVM's RISCVMatInt)
  if (zbs && isPow2((u64)v) && ((u64)v > INT32_MAX || v == 2048)) {
    pushI(out, BSETI, rd, ZERO, log2u((u64)v));
    return;
  }
  if (v >= INT32_MIN && v <= INT32_MAX) {
    i64 hi = (v + 0x800) >> 12, lo = v - (hi << 12);
    pushU(out, LUI, rd, hi & 0xfffff);
    if (lo)
      pushI(out, ADDIW, rd, rd, lo);
    return;
  }
  // Zba: unsigned 32-bit constant in [0x80000000, 0xffffffff] via lui [+ addiw] + zext.w
  if (zba && (u64)v >= 0x80000000ull && (u64)v <= 0xffffffffull) {
    liSeq(out, rd, (i64)(i32)v, zbs, false);
    pushR(out, ADDUW, rd, rd, ZERO);
    return;
  }
  // upper bits recursively, then shift and add the low 12 bits
  i64 lo = (i64)((u64)v << 52) >> 52;
  i64 hi = (i64)((u64)v - (u64)lo) >> 12;
  u32 sh = 12;
  while (!(hi & 1)) {
    hi >>= 1;
    sh++;
  }
  liSeq(out, rd, hi, zbs, zba);
  pushI(out, SLLI, rd, rd, sh);
  if (lo)
    pushI(out, ADDI, rd, rd, lo);
}

void li(Vec<MInst>& out, u32 rd, i64 v, bool zbs, bool zba) {
  u32 from = out.n;
  liSeq(out, rd, v, zbs, zba);
  // Zbs, as LLVM's RISCVMatInt: a 32-bit value (lui, addiw) with the bits
  // above bit 30 set by bseti or cleared by bclri, where that is shorter
  for (u32 clr = 0; zbs && clr < 2 && out.n - from > 2; clr++) {
    u64 lo = clr ? (u64)v | 0xffffffff80000000ull : (u64)v & 0x7fffffff, hi = (u64)v ^ lo;
    Vec<MInst> t;
    if (lo)
      liSeq(t, rd, (i64)lo, zbs, zba);
    if (t.n + __builtin_popcountll(hi) >= out.n - from)
      continue;
    for (; hi; hi &= hi - 1)
      pushI(t, clr ? BCLRI : BSETI, rd, t.n ? rd : ZERO, __builtin_ctzll(hi));
    out.resize(from);
    for (const MInst& m : t)
      out.push(m);
  }
}

// vv forms; a splat operand takes the vx forms of vxForms
static const VecForm vecForms[] = {
    {::Op::Add, VL_INT, VS_BIN, VADD_VV},
    {::Op::UAddSat, VL_INT, VS_BIN, VSADDU_VV},
    {::Op::SMin, VL_INT, VS_BIN, VMIN_VV},
    {::Op::SMax, VL_INT, VS_BIN, VMAX_VV},
    {::Op::UMin, VL_INT, VS_BIN, VMINU_VV},
    {::Op::UMax, VL_INT, VS_BIN, VMAXU_VV},
    {::Op::Sub, VL_INT, VS_BIN, VSUB_VV},
    {::Op::And, VL_INT | VL_FLOAT | VL_F16, VS_BIN, VAND_VV},
    {::Op::Or, VL_INT | VL_FLOAT | VL_F16, VS_BIN, VOR_VV},
    {::Op::Xor, VL_INT | VL_FLOAT | VL_F16, VS_BIN, VXOR_VV},
    {::Op::Mul, VL_INT, VS_BIN, VMUL_VV},
    {::Op::Not, VL_INT | VL_FLOAT | VL_F16, VS_IMM, VXOR_VI, -1},
    {::Op::Neg, VL_INT, VS_IMM, VRSUB_VI, 0},
    {::Op::Shl, VL_INT, VS_SHIFT, VSLL_VI},
    {::Op::ShrL, VL_INT, VS_SHIFT, VSRL_VI},
    {::Op::ShrA, VL_INT, VS_SHIFT, VSRA_VI},
    {::Op::RotL, VL_INT, VS_ROTR, VROR_VI},
    {::Op::RotR, VL_INT, VS_ROTR, VROR_VI},
    {::Op::FAdd, VL_FLOAT | VL_F16, VS_BIN, VFADD_VV},
    {::Op::FSub, VL_FLOAT | VL_F16, VS_BIN, VFSUB_VV},
    {::Op::FMul, VL_FLOAT | VL_F16, VS_BIN, VFMUL_VV},
    {::Op::FDiv, VL_FLOAT | VL_F16, VS_BIN, VFDIV_VV},
    {::Op::FMin, VL_FLOAT | VL_F16, VS_BIN, VFMIN_VV},
    {::Op::FMax, VL_FLOAT | VL_F16, VS_BIN, VFMAX_VV},
    {::Op::FNeg, VL_FLOAT | VL_F16, VS_SELF, VFSGNJN_VV},
    {::Op::FAbs, VL_FLOAT | VL_F16, VS_SELF, VFSGNJX_VV},
    {::Op::FSqrt, VL_FLOAT | VL_F16, VS_UN, VFSQRT_V},
};
// with the scalar of a splat right operand, and of a left one (commutative or reversed)
struct VxForm {
  ::Op op;
  u16 vx, rvx, vi;
  bool commut, fl;
};
static const VxForm vxForms[] = {
    {::Op::Add, VADD_VX, 0, VADD_VI, true, false},
    {::Op::UAddSat, VSADDU_VX, 0, VSADDU_VI, true, false},
    {::Op::SMin, VMIN_VX, 0, 0, true, false},
    {::Op::SMax, VMAX_VX, 0, 0, true, false},
    {::Op::UMin, VMINU_VX, 0, 0, true, false},
    {::Op::UMax, VMAXU_VX, 0, 0, true, false},
    {::Op::Sub, VSUB_VX, VRSUB_VX, 0, false, false},
    {::Op::And, VAND_VX, 0, VAND_VI, true, false},
    {::Op::Or, VOR_VX, 0, VOR_VI, true, false},
    {::Op::Xor, VXOR_VX, 0, VXOR_VI, true, false},
    {::Op::Mul, VMUL_VX, 0, 0, true, false},
    {::Op::FAdd, VFADD_VF, 0, 0, true, true},
    {::Op::FSub, VFSUB_VF, VFRSUB_VF, 0, false, true},
    {::Op::FMul, VFMUL_VF, 0, 0, true, true},
    {::Op::FDiv, VFDIV_VF, VFRDIV_VF, 0, false, true},
    {::Op::FMin, VFMIN_VF, 0, 0, true, true},
    {::Op::FMax, VFMAX_VF, 0, 0, true, true},
};

static bool fits5(i64 v) { return v >= -16 && v <= 15; }

RIVR_NOINLINE static bool splatFolded(Inst* s) {
  auto isSplat = [](Inst* x) { return x->op == ::Op::VSplat; };
  bool sfl = isFloatTy(s->args[0]->ty);
  for (Inst* u : s->users) {
    if (u->op == ::Op::DbgValue)
      continue;
    bool ok = false;
    for (const VxForm& x : vxForms) {
      if (x.op != u->op || x.fl != sfl)
        continue;
      if (u->args[1] == s || (u->args[0] == s && !isSplat(u->args[1]) && (x.commut || x.rvx)))
        ok = true;
      break;
    }
    if (!ok && u->op == ::Op::FMA && isVecTy(u->ty) && sfl)
      ok = u->args[2] != s && (u->args[0] == s || (u->args[1] == s && !isSplat(u->args[0])));
    if (!ok && isVecTy(u->ty) && sfl && (u->op == ::Op::FEq || u->op == ::Op::FNe || u->op == ::Op::FLt || u->op == ::Op::FLe))
      ok = u->args[1] == s || (u->args[0] == s && !isSplat(u->args[1]));
    if (!ok && isVecTy(u->ty) && !isVecFloat(u->ty) && !sfl) {
      if (u->op == ::Op::Eq) {
        ok = u->args[1] == s || (u->args[0] == s && !isSplat(u->args[1]));
      } else if (u->op == ::Op::LtS || u->op == ::Op::LtU) {
        if (u->args[0] == s && !isSplat(u->args[1])) {
          ok = true;
        } else if (u->args[1] == s) {
          // stopMask without Not only folds args[0] (VMSLE_VX), not args[1]
          bool allNot = true, fused = true;
          for (Inst* uu : u->users) {
            if (uu->op == ::Op::DbgValue)
              continue;
            if (uu->op != ::Op::Not)
              allNot = false;
            if (uu->op != ::Op::VAll && uu->op != ::Op::VFirst) {
              if (uu->op != ::Op::Not)
                fused = false;
              else
                for (Inst* nu : uu->users)
                  if (nu->op != ::Op::DbgValue && nu->op != ::Op::VAll && nu->op != ::Op::VFirst)
                    fused = false;
            }
          }
          ok = !fused || allNot;
        }
      }
    }
    if (!ok)
      return false;
  }
  return true;
}

namespace {

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out, u32 e) : ISel(m, fn, out), exts(e) {
    vec = vecForms;
    nvec = countof(vecForms);
    foldsData = true;
    findLoops();
    if (f.nextId) {
      vmacMul.resize(f.nextId);
      vmulFused.resize(f.nextId);
      vwidenMul.resize(f.nextId);
      vwidenAdd.resize(f.nextId);
      vloadNarrow.resize(f.nextId);
      vnarrowNot.resize(f.nextId);
      auto narrowLoad = [](Inst* x, u32 halfBytes) {
        return x->op == ::Op::VLoad && !isVecFloat(x->ty) && x->imm < 2 && x->size == halfBytes &&
               laneBytes(x->ty) == halfBytes * 2;
      };
      auto narrowNot = [&](Inst* x, u32 hb) -> Inst* {
        if (x->op != ::Op::Xor || !isVecTy(x->ty) || isVecFloat(x->ty) || laneBytes(x->ty) != hb * 2)
          return nullptr;
        u64 mask = (1ull << (8 * hb)) - 1;
        for (u32 k = 0; k < 2; k++) {
          Inst *ld = x->args[k], *sp = x->args[1 - k];
          if (narrowLoad(ld, hb) && !ld->sign && splat(sp) && isC(sp->args[0]) && (u64)sp->args[0]->imm == mask)
            return ld;
        }
        return nullptr;
      };
      auto fitsNarrow = [](Inst* x, u32 halfBytes, bool sgn) {
        if (!splat(x) || !isC(x->args[0]))
          return false;
        i64 c = x->args[0]->imm;
        u32 bits = halfBytes * 8;
        if (sgn)
          return c >= -(1ll << (bits - 1)) && c < (1ll << (bits - 1));
        return c >= 0 && (u64)c < (1ull << bits);
      };
      auto canWidenPair = [&](Inst* mul, Block* useBB) -> u8 {
        if (xthead() || mul->op != ::Op::Mul || !isVecTy(mul->ty) || isVecFloat(mul->ty))
          return 0;
        u32 lb = laneBytes(mul->ty);
        if (lb < 2)
          return 0;
        u32 hb = lb / 2;
        Inst *ma = mul->args[0], *mb = mul->args[1];
        auto narrowOp = [&](Inst* x, Inst*& ld, bool& sgn) {
          if (narrowLoad(x, hb) && x->bb == useBB) {
            ld = x;
            sgn = x->sign;
            return true;
          }
          if (Inst* l = narrowNot(x, hb)) {
            if (x->bb == useBB && l->bb == useBB && realUsers(x) == 1) {
              ld = l;
              sgn = false;
              return true;
            }
          }
          return false;
        };
        Inst *lda = nullptr, *ldb = nullptr;
        bool sa = false, sb = false;
        bool la = narrowOp(ma, lda, sa), lb_ = narrowOp(mb, ldb, sb);
        if (!la && !lb_)
          return 0;
        if (la && lb_)
          return sa == sb ? (u8)(sa ? 2 : 1) : 0;
        Inst* ot = la ? mb : ma;
        bool s = la ? sa : sb;
        return fitsNarrow(ot, hb, s) ? (u8)(s ? 2 : 1) : 0;
      };
      Vec<Inst*> mulCands;
      for (Block* b : f.blocks) {
        for (Inst* i : b->insts) {
          if (i->dead || !isVecTy(i->ty) || isVecFloat(i->ty))
            continue;
          if (i->op == ::Op::Add) {
            Inst *a = i->args[0], *b0 = i->args[1];
            auto okMul = [&](Inst* mul, Inst* acc) {
              return mul->op == ::Op::Mul && mul->bb == b && realUsers(mul) == 1 && !vmulFused[mul->id] && !splat(acc);
            };
            Inst* mul = okMul(b0, a) ? b0 : okMul(a, b0) ? a
                                                         : nullptr;
            if (mul) {
              vmacMul[i->id] = mul;
              vmulFused[mul->id] = 1;
              if (u8 w = canWidenPair(mul, b)) {
                vwidenMul[mul->id] = w;
                mulCands.push(mul);
              }
            }
          } else if (i->op == ::Op::Sub) {
            Inst *acc = i->args[0], *mul = i->args[1];
            if (mul->op == ::Op::Mul && mul->bb == b && realUsers(mul) == 1 && !vmulFused[mul->id] && !splat(acc)) {
              vmacMul[i->id] = mul;
              vmulFused[mul->id] = 1;
            }
          }
        }
      }
      for (Block* b : f.blocks) {
        for (Inst* i : b->insts) {
          if (i->dead || i->op != ::Op::Mul || vmulFused[i->id])
            continue;
          if (u8 w = canWidenPair(i, b)) {
            vwidenMul[i->id] = w;
            mulCands.push(i);
          }
        }
      }
      auto okLoad = [&](Inst* x, u32 hb, Block* useBB) {
        Inst* ld = narrowLoad(x, hb) ? x : narrowNot(x, hb);
        if (!ld)
          return true;
        for (Inst* u : ld->users) {
          if (u->dead || u->op == ::Op::DbgValue)
            continue;
          if (u->bb != useBB)
            return false;
          if (vwidenMul[u->id])
            continue;
          if (narrowNot(u, hb) == ld && realUsers(u) == 1) {
            Inst* nu = realUser(u);
            if (nu && nu->bb == useBB && vwidenMul[nu->id])
              continue;
          }
          return false;
        }
        return true;
      };
      for (bool ch = true; ch;) {
        ch = false;
        for (Inst* i : mulCands) {
          if (!vwidenMul[i->id])
            continue;
          u32 hb = laneBytes(i->ty) / 2;
          if (!okLoad(i->args[0], hb, i->bb) || !okLoad(i->args[1], hb, i->bb)) {
            vwidenMul[i->id] = 0;
            ch = true;
          }
        }
      }
      for (Inst* i : mulCands) {
        if (!vwidenMul[i->id])
          continue;
        u32 hb = laneBytes(i->ty) / 2;
        for (u32 k = 0; k < 2; k++) {
          Inst* a = i->args[k];
          if (narrowLoad(a, hb))
            vloadNarrow[a->id] = 1;
          else if (Inst* ld = narrowNot(a, hb)) {
            vnarrowNot[a->id] = 1;
            vloadNarrow[ld->id] = 1;
          }
        }
      }
      // RVV 1.0 widening add/sub when both operands are narrow loads whose real
      // users are all widening adds/subs in the same block
      if (!xthead()) {
        Vec<Inst*> cands;
        for (Block* b : f.blocks) {
          for (Inst* i : b->insts) {
            if (i->dead || (i->op != ::Op::Add && i->op != ::Op::Sub) || vmacMul[i->id] ||
                !isVecTy(i->ty) || isVecFloat(i->ty) || laneBytes(i->ty) < 2)
              continue;
            u32 hb = laneBytes(i->ty) / 2;
            Inst *la = i->args[0], *lb = i->args[1];
            if (narrowLoad(la, hb) && narrowLoad(lb, hb) && la->bb == b && lb->bb == b && la->sign == lb->sign &&
                !vloadNarrow[la->id] && !vloadNarrow[lb->id]) {
              vwidenAdd[i->id] = la->sign ? 2 : 1;
              cands.push(i);
            }
          }
        }
        auto allWiden = [&](Inst* ld) {
          for (Inst* u : ld->users)
            if (u->op != ::Op::DbgValue && (!vwidenAdd[u->id] || u->bb != ld->bb))
              return false;
          return true;
        };
        for (bool ch = true; ch;) {
          ch = false;
          for (Inst* i : cands) {
            if (vwidenAdd[i->id] && (!allWiden(i->args[0]) || !allWiden(i->args[1]))) {
              vwidenAdd[i->id] = 0;
              ch = true;
            }
          }
        }
        for (Inst* i : cands) {
          if (vwidenAdd[i->id]) {
            vloadNarrow[i->args[0]->id] = 1;
            vloadNarrow[i->args[1]->id] = 1;
          }
        }
      }
    }
  }

  Vec<Inst*> vmacMul;
  Vec<u8> vmulFused, vwidenMul, vwidenAdd, vloadNarrow, vnarrowNot;

  u32 exts;  // Ext bits
  u32 fmaNegs(u8 ty) override { return 3; }
  bool zba() const { return exts & EXT_ZBA; }
  bool zbb() const { return exts & EXT_ZBB; }
  bool zbs() const { return exts & EXT_ZBS; }
  bool xthead() const { return exts & EXT_XTHEADVECTOR; }

  static bool cImm(Inst* i) { return isC(i) && !isFloatTy(i->ty) && fits12(i->imm); }
  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= F0 && r < V0; }
  RIVR_NOINLINE MInst& putMov(u32 d, u32 s) { return putI(fp(d) ? (u16)P_FMV : (u16)P_MV, d, s); }

  // Zfa's fli constants (RISC-V Zfa 1.0, table 25): the entry of bits v, or -1
  RIVR_NOINLINE static i32 fliIndex(u8 ty, i64 v) {
    static const double tab[32] = {-1.0, 0, 0x1p-16, 0x1p-15, 0x1p-8, 0x1p-7, 0.0625, 0.125, 0.25, 0.3125, 0.375,
                                   0.4375, 0.5, 0.625, 0.75, 0.875, 1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0, 4.0, 8.0,
                                   16.0, 128.0, 256.0, 0x1p15, 0x1p16};
    bool d = ty == IT_F64;
    if (!d && ty != IT_F32)
      return -1;
    for (u32 k = 0; k < countof(tab); k++) {
      u64 b;
      if (k == 1)
        b = d ? 0x0010000000000000ull : 0x00800000u;  // the smallest normal
      else if (k == 30)
        b = d ? 0x7ff0000000000000ull : 0x7f800000u;
      else if (k == 31)
        b = d ? 0x7ff8000000000000ull : 0x7fc00000u;  // canonical NaN
      else if (d)
        memcpy(&b, &tab[k], sizeof b);
      else {
        float f = (float)tab[k];
        u32 w;
        memcpy(&w, &f, sizeof w);
        b = w;
      }
      if (b == (d ? (u64)v : (u64)v & 0xffffffffu))
        return (i32)k;
    }
    return -1;
  }

  // float constants: fli, else through an integer register
  RIVR_NOINLINE void fconst(u32 d, Inst* c) {
    i32 k = exts & EXT_ZFA ? fliIndex(c->ty, c->imm) : -1;
    if (k >= 0) {
      MInst& m = putP(FLI);
      m.nd = 1;
      m.r[0] = d;
      m.imm = fpFmt(c->ty) | k << 8;
      return;
    }
    u32 t = ZERO;
    if (c->imm) {
      t = newV();
      li(cb->insts, t, c->imm, zbs(), zba());
    }
    putI(FMV_FX, d, t, fpFmt(c->ty));
  }

  // constants and addresses are rematerialized at each use
  RIVR_NOINLINE u32 reg(Inst* i) {
    switch (i->op) {
    case ::Op::Const: {
      if (isFloatTy(i->ty)) {
        u32 d = newV(RC_FP);
        fconst(d, i);
        return d;
      }
      if (!i->imm)
        return ZERO;
      u32 t = newV();
      li(cb->insts, t, i->imm, zbs(), zba());
      return t;
    }
    case ::Op::Slot: {
      u32 t = newV();
      MInst& m = putI(ADDI, t, SP, 0);
      m.flags = MF_FRAME;
      m.sym = (u32)i->imm;
      return t;
    }
    case ::Op::Global:
    case ::Op::Func: {
      if (u32 s = dataReg(i))
        return s;
      u32 t = newV();
      MInst m;
      m.op = i->op == ::Op::Func ? P_LAF : P_LA;
      m.nd = 1;
      m.r[0] = t;
      m.sym = (u32)i->imm;
      put(m);
      dataDef(i, t);
      return t;
    }
    default: return v(i);
    }
  }

  void copyTo(u32 dst, Inst* a) override {
    if (isVecTy(a->ty)) {
      putI(VMV1R_V, dst, reg(a), (1 << lmul) - 1);
      return;
    }
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a))
      li(cb->insts, dst, a->imm, zbs(), zba());
    else
      putMov(dst, reg(a));
  }

  // aux bits 0-7 for a0-a7, 8-15 for fa0-fa7
  static u32 argBit(u32 r) { return r >= FA0 ? 1u << (8 + r - FA0) : 1u << (r - A0); }
  // arguments and results in a0-a7, fa0-fa7; P_RET aux bits like argBit
  static u32 argReg(const ArgLoc& l) { return l.fp ? FA0 + l.reg : A0 + l.reg; }

  RIVR_NOINLINE void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u8 fmt = fpFmt(a->ty);
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {FADD, FSUB, FMUL, FDIV};
      u32 ra = reg(a), rb = reg(b);
      putRI(ops[(int)i->op - (int)::Op::FAdd], v(i), ra, rb, fmt);
      break;
    }
    case ::Op::FNeg:
    case ::Op::FAbs: {
      u32 ra = reg(a);
      putRI(i->op == ::Op::FNeg ? FSGNJN : FSGNJX, v(i), ra, ra, fmt);
      break;
    }
    case ::Op::FSqrt: putI(FSQRT, v(i), reg(a), fmt); break;
    // Zfa fround (no inexact) with the static mode: RTZ, RDN, RUP, RMM, RNE
    case ::Op::FRound: {
      static const u8 rm[] = {1, 2, 3, 4, 0};
      putI(FROUND, v(i), reg(a), fmt | rm[i->imm] << 4);
      break;
    }
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      MInst& m = putR(FMADD, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = rc;
      m.imm = fmt | neg << 4;
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      u32 ra = reg(a), rb = reg(b);
      u16 op = i->op == ::Op::FLt ? FLT : i->op == ::Op::FLe ? FLE
                                                             : FEQ;
      putRI(op, v(i), ra, rb, fmt);
      if (i->op == ::Op::FNe)
        putI(XORI, v(i), v(i), 1);
      break;
    }
    case ::Op::IToF: putI(FCVT_FI, v(i), reg(a), fpFmt(i->ty) | (i->sign ? 0 : 0x10)); break;
    case ::Op::FToI: putI(FCVT_IF, v(i), reg(a), fmt | (i->sign ? 0 : 0x10)); break;
    case ::Op::FConv: putI(FCVT_FF, v(i), reg(a), fpFmt(i->ty) | fmt << 4); break;
    default: fatal("internal: bad float operation");
    }
  }

  RIVR_NOINLINE void rri(u16 opr, u16 opi, Inst* d, Inst* a, Inst* b, bool commut) {
    if (cImm(b)) {
      putI(opi, v(d), reg(a), b->imm);
      return;
    }
    if (commut && cImm(a)) {
      putI(opi, v(d), reg(b), a->imm);
      return;
    }
    u32 ra = reg(a), rb = reg(b);
    putR(opr, v(d), ra, rb);
  }

  RIVR_NOINLINE void setcc(Inst* d, ::Op op, Inst* a, Inst* b) {
    u32 rd = v(d);
    switch (op) {
    case ::Op::LtS: rri(SLT, SLTI, d, a, b, false); break;
    case ::Op::LtU: rri(SLTU, SLTIU, d, a, b, false); break;
    case ::Op::LeS:
    case ::Op::LeU: {
      if (isC(b)) {
        bool sgn = op == ::Op::LeS;
        bool maxv = sgn ? b->imm == INT64_MAX : (u64)b->imm == UINT64_MAX;
        i64 p1 = (i64)((u64)b->imm + 1);
        if (!maxv && fits12(p1)) {
          putI(sgn ? SLTI : SLTIU, rd, reg(a), p1);
          break;
        }
      }
      u32 ra = reg(a), rb = reg(b);
      putR(op == ::Op::LeS ? SLT : SLTU, rd, rb, ra);
      putI(XORI, rd, rd, 1);
      break;
    }
    case ::Op::Eq:
    case ::Op::Ne: {
      u32 t;
      bool zero = isC(b) && b->imm == 0;
      if (zero && op == ::Op::Ne && bitTest(a, true, rd))
        break;
      if (zero && op == ::Op::Eq && (t = bitTest(a, false))) {
        putI(XORI, rd, t, 1);
        break;
      }
      if (zero)
        t = reg(a);
      else if (cImm(b)) {
        t = newV();
        putI(XORI, t, reg(a), b->imm);
      } else {
        u32 ra = reg(a), rb = reg(b);
        t = newV();
        putR(XOR, t, ra, rb);
      }
      if (op == ::Op::Eq)
        putI(SLTIU, rd, t, 1);
      else
        putR(SLTU, rd, ZERO, t);
      break;
    }
    default: fatal("internal: bad compare");
    }
  }

  // n for a constant of n low ones (2^n - 1), else 0
  RIVR_NOINLINE static u32 lowOnes(Inst* c) {
    if (!isC(c) || c->ty != IT_W || !c->imm)
      return 0;
    u64 v = (u64)c->imm;
    if (v & (v + 1))
      return 0;
    u32 n = 0;
    while (v) {
      v >>= 1;
      n++;
    }
    return n;
  }
  RIVR_NOINLINE static Inst* zext32Of(Inst* x) {
    if (x->op == ::Op::ZExt && x->imm == 32)
      return x->args[0];
    if (x->op == ::Op::And && lowOnes(x->args[1]) == 32)
      return x->args[0];
    return nullptr;
  }
  RIVR_NOINLINE void zext32(u32 rd, u32 ra) {
    if (zba()) {
      putR(ADDUW, rd, ra, ZERO);
      return;
    }
    u32 t = newV();
    putI(SLLI, t, ra, 32);
    putI(SRLI, rd, t, 32);
  }

  RIVR_NOINLINE void ext(Inst* d, Inst* a, bool sign) {
    u32 bits = (u32)d->imm, rd = v(d);
    if (!sign && bits == 16 && !zbb() && (a->op == ::Op::ShrL || a->op == ::Op::ShrA) && isC(a->args[1])) {
      u32 s = (u32)a->args[1]->imm & 63;
      if (s && s + 16 <= 64) {
        u32 rx = reg(a->args[0]);
        if (s == 48) {
          putI(SRLI, rd, rx, 48);
        } else {
          u32 t = newV();
          putI(SLLI, t, rx, 48 - s);
          putI(SRLI, rd, t, 48);
        }
        return;
      }
    }
    u32 ra = reg(a);
    if (sign && bits == 32) {
      putI(ADDIW, rd, ra, 0);
      return;
    }
    if (!sign && bits == 8) {
      putI(ANDI, rd, ra, 255);
      return;
    }
    if (!sign && bits == 32) {
      zext32(rd, ra);
      return;
    }
    if (zbb() && (bits == 16 || sign)) {
      putI(bits == 16 ? (sign ? SEXTH : ZEXTH) : SEXTB, rd, ra, 0);
      return;
    }
    u32 t = newV();
    putI(SLLI, t, ra, 64 - bits);
    putI(sign ? SRAI : SRLI, rd, t, 64 - bits);
  }

  // Zbb and-not, or-not, xnor: the operand of a Not
  Inst* notOf(Inst* x) { return zbb() && x->op == ::Op::Not ? x->args[0] : nullptr; }
  RIVR_NOINLINE bool logicNot(u16 op, Inst* d, Inst* a, Inst* b) {
    Inst* y = notOf(b);
    if (!y && (y = notOf(a)))
      std::swap(a, b);
    if (!y)
      return false;
    u32 ra = reg(a), ry = reg(y);
    putR(op, v(d), ra, ry);
    return true;
  }

  // --- Zbs: bit n & 63 of x set, cleared, inverted, extracted, tested;
  // exact for every n, the IR's word shifts take their counts modulo 64 ---
  static Inst* bitOf(Inst* s) { return s->op == ::Op::Shl && isC(s->args[0]) && s->args[0]->imm == 1 ? s->args[1] : nullptr; }
  // k of a constant 2^k (~2^k for inv), else -1
  RIVR_NOINLINE static i32 oneBit(Inst* c, bool inv) {
    if (!isC(c) || isFloatTy(c->ty))
      return -1;
    u64 v = inv ? ~(u64)c->imm : (u64)c->imm;
    return isPow2(v) ? (i32)log2u(v) : -1;
  }
  // the register of a count; extensions and masks that keep bits 0..lg-1 are left out
  RIVR_NOINLINE u32 count(Inst* n, u32 bits = 64) {
    Inst* orig = n;
    u32 mask = bits - 1, lg = bits == 32 ? 5 : 6;
    for (;;)
      if ((n->op == ::Op::ZExt || n->op == ::Op::SExt) && (u32)n->imm >= lg)
        n = n->args[0];
      else if (n->op == ::Op::And && isC(n->args[1]) && ((u64)n->args[1]->imm & mask) == mask)
        n = n->args[0];
      else
        return reg(inReg(n) ? n : orig);
  }
  // x | (1 << n), x & ~(1 << n), x ^ (1 << n), and constants of one bit (all
  // but one for inv) beyond the 12-bit immediates
  RIVR_NOINLINE bool bitOp(Inst* d, Inst* a, Inst* b, u16 rr, u16 ri, bool inv) {
    if (!zbs())
      return false;
    for (u32 k = 0; k < 2; k++, std::swap(a, b)) {
      Inst* n = !inv ? bitOf(b) : b->op == ::Op::Not ? bitOf(b->args[0])
                                                     : nullptr;
      i32 bit = oneBit(b, inv);
      if (n) {
        u32 ra = reg(a), rn = count(n);
        putR(rr, v(d), ra, rn);
        return true;
      }
      if (bit >= 0 && !fits12(b->imm)) {
        putI(ri, v(d), reg(a), bit);
        return true;
      }
    }
    return false;
  }
  // (x >> n) & 1, logical or arithmetic; a constant n below an extension's
  // width reads the bit of the extended value
  RIVR_NOINLINE bool bitExt(Inst* d, Inst* a, Inst* b) {
    if (!zbs())
      return false;
    if (isC(a))
      std::swap(a, b);
    if (!isC(b) || b->imm != 1 || (a->op != ::Op::ShrL && a->op != ::Op::ShrA))
      return false;
    Inst *x = a->args[0], *n = a->args[1];
    if (!isC(n)) {
      u32 rx = reg(x), rn = count(n);
      putR(BEXT, v(d), rx, rn);
      return true;
    }
    i64 k = n->imm & 63;
    while ((x->op == ::Op::ZExt || x->op == ::Op::SExt) && k < x->imm)
      x = x->args[0];
    putI(BEXTI, v(d), reg(x), k);
    return true;
  }
  // a compare with zero of x & (1 << n) or of x & 2^k, the and's only use:
  // bit n (k) of x into d (a new vreg for 0), for constants beyond andi's
  // unless small; 0 if a is no such test
  RIVR_NOINLINE u32 bitTest(Inst* a, bool small, u32 d = 0) {
    if (!zbs() || a->op != ::Op::And || realUsers(a) != 1)
      return 0;
    for (u32 k = 0; k < 2; k++) {
      Inst *x = a->args[k], *b = a->args[1 - k], *n = bitOf(b);
      i32 bit = oneBit(b, false);
      if (!n && (bit < 0 || (!small && fits12(b->imm))))
        continue;
      u32 rx = reg(x), rn = n ? count(n) : 0;
      if (!d)
        d = newV();
      if (n)
        putR(BEXT, d, rx, rn);
      else
        putI(BEXTI, d, rx, bit);
      return d;
    }
    return 0;
  }

  // base + imm12 only, no indexed mode
  bool dispOk(i64 d) override { return fits12(d); }
  // auipc and the access with %pcrel_lo: any offset
  bool dataFold(Inst*, i64, u32) override { return !curInLoop(); }

  RIVR_NOINLINE void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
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

  RIVR_NOINLINE void load(Inst* i) {
    static const u16 ops[][4] = {{LBU, LHU, LWU, LD}, {LB, LH, LW, LD}};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    u16 op = isFloatTy(i->ty) ? (u16)(i->size == 2 ? FLH : i->size == 4 ? FLW
                                                                        : FLD)
                              : ops[i->sign][k];
    MInst m = mI(op, v(i), 0, 0);
    addrMode(i->args[0], m, 1, i->size);
    put(m);
  }

  RIVR_NOINLINE void store(Inst* i) {
    static const u16 ops[] = {SB, SH, SW, SD};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 2 ? FSH : i->size == 4 ? FSW
                                                             : FSD)
                   : ops[k],
                 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    addrMode(i->args[0], m, 0, i->size);
    put(m);
  }

  u32 abiArgBit(const ArgLoc& l) override { return argBit(argReg(l)); }
  u32 abiReg(Inst* a) override { return reg(a); }
  void abiStoreArg(const ArgLoc& l, u32 val, u8, bool inarg) override {
    MInst& s = putS(fp(val) ? FSD : SD, SP, val, l.off);
    if (inarg)
      s.flags = MF_INARG;
  }
  void abiMoveArg(const ArgLoc& l, u32 val, u8, bool) override { putMov(argReg(l), val); }
  void abiMoveRet(u32 dst, const ArgLoc& l, u8) override { putMov(dst, argReg(l)); }
  u32 abiRetReg(const ArgLoc& l) override { return argReg(l); }
  void call(Inst* i) { stdCall(i, P_CALL, P_CALLR); }

  bool tailOk(Inst* i) override { return true; }
  bool tailStack() override { return true; }
  void tailCall(Inst* i) override { stdTailCall(i, P_TAIL); }

  RIVR_NOINLINE void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      putI(P_MV, A0 + k - 1, av[k]);
    putI(P_MV, A7, av[0]);
    MInst& c = putP(ECALL);
    c.aux = av.n - 1;
    if (hasRealUser(i))
      putI(P_MV, v(i), A0);
  }

  bool foldsBranch(Inst* c) override { return isCmp(c->op) || c->op == ::Op::VAll || c->op == ::Op::FNe; }
  bool foldsSelect(Inst* c) override {
    return c->op == ::Op::Eq || c->op == ::Op::Ne || c->op == ::Op::LeS || c->op == ::Op::LeU;
  }
  RIVR_NOINLINE void branch(Inst* t) {
    Inst* c = t->args[0];
    u32 tb = t->tgt[0]->id, fb = t->tgt[1]->id;
    if (folded[c->id] && c->op == ::Op::VAll) {
      putBr2(BEQ, stopLanes(c), ZERO, tb);
    } else if (folded[c->id] && c->op == ::Op::FNe) {
      u32 ra = reg(c->args[0]), rb = reg(c->args[1]), r = newV();
      putRI(FEQ, r, ra, rb, fpFmt(c->args[0]->ty));
      putBr2(BEQ, r, ZERO, tb);
    } else if (folded[c->id]) {
      Inst *a = c->args[0], *b = c->args[1];
      u32 ra = 0;
      if ((c->op == ::Op::Eq || c->op == ::Op::Ne) && isC(b) && b->imm == 0)
        ra = bitTest(a, false);
      if (!ra)
        ra = reg(a);
      u32 rb = reg(b);
      static const struct {
        u16 op;
        bool swap;
      } brTbl[] = {
          {BEQ, false},
          {BNE, false},
          {BLT, false},
          {BGE, true},
          {BLTU, false},
          {BGEU, true},
      };
      if (c->op < ::Op::Eq || c->op > ::Op::LeU)
        fatal("internal: bad folded compare");
      const auto& br = brTbl[(int)c->op - (int)::Op::Eq];
      putBr2(br.op, br.swap ? rb : ra, br.swap ? ra : rb, tb);
    } else {
      putBr2(BNE, reg(c), ZERO, tb);
    }
    putBr(P_J, fb);
  }

  // the W forms sign extend their 32-bit result
  ::Op ext32() override { return ::Op::SExt; }
  bool w32(MInst& m, bool last) override {
    switch (m.op) {
    case ADD: m.op = ADDW; return true;
    case SUB: m.op = SUBW; return true;
    case MUL: m.op = MULW; return true;
    case ADDI: m.op = ADDIW; return true;
    case SLL: m.op = SLLW; return true;
    case SLLI: m.op = SLLIW; return true;
    case ADDW:
    case SUBW:
    case MULW:
    case ADDIW:
    case SLLW:
    case SLLIW:
    case SRLW:
    case SRLIW:
    case SRAW:
    case SRAIW:
    case ROLW:
    case RORW:
    case RORIW:
    case DIVW:
    case DIVUW:
    case REMW:
    case REMUW: return true;
    case P_MV: return !last;
    default: return false;
    }
  }

  // --- V: register groups of lmul registers (vtype code), vl from VLen ---
  u32 lmul = 0, vecNeed = 0;
  u32 maskZeroPre = ~0u, maskZeroV = 0;
  MBlock* slpBlk = nullptr;
  i32 slpSew = -1;
  u32 slpVl = 0;
  RIVR_NOINLINE void resetSlp() {
    slpSew = -1;
    slpVl = 0;
  }
  void selectAsm(Inst* i) override {
    resetSlp();
    ISel::selectAsm(i);
  }
  RIVR_NOINLINE void setSlpVl(u32 L, u32 n) {
    if (cb != slpBlk) {
      slpBlk = cb;
      resetSlp();
    }
    if ((i32)L == slpSew && n == slpVl)
      return;
    u32 avl = newV();
    putI(ADDI, avl, ZERO, (i64)n);
    putI(VSETVLI, T1, avl, vtype(L, (i32)lmul));
    slpSew = (i32)L;
    slpVl = n;
  }
  bool wideSeg = false;
  static u32 lg(u32 bytes) { return bytes == 1 ? 0 : bytes == 2 ? 1
                                                 : bytes == 4   ? 2
                                                                : 3; }
  static bool splat(Inst* x) { return x->op == ::Op::VSplat; }

  // a binary operation of a splat operand in its vi, vx or vf form
  RIVR_NOINLINE bool vxForm(Inst* i) {
    bool fl = isVecFloat(i->ty);
    for (const VxForm& x : vxForms) {
      if (x.op != i->op || x.fl != fl)
        continue;
      Inst *a = i->args[0], *b = i->args[1];
      if (splat(b) && isFloatTy(b->args[0]->ty) == fl) {
        Inst* s = b->args[0];
        if (!fl && isC(s)) {
          if (x.vi && (x.vi == VSADDU_VI ? s->imm >= 0 && s->imm <= 15 : fits5(s->imm))) {
            putI(x.vi, v(i), reg(a), s->imm);
            return true;
          }
          if (x.op == ::Op::Sub && fits5(-s->imm)) {
            putI(VADD_VI, v(i), reg(a), -s->imm);
            return true;
          }
        }
        u32 ra = reg(a), rs = reg(s);
        putR(x.vx, v(i), ra, rs);
        return true;
      }
      if (splat(a) && isFloatTy(a->args[0]->ty) == fl && (x.commut || x.rvx)) {
        Inst* s = a->args[0];
        if (!fl && isC(s)) {
          if (x.commut && x.vi && (x.vi == VSADDU_VI ? s->imm >= 0 && s->imm <= 15 : fits5(s->imm))) {
            putI(x.vi, v(i), reg(b), s->imm);
            return true;
          }
          if (x.op == ::Op::Sub && fits5(s->imm)) {
            putI(VRSUB_VI, v(i), reg(b), s->imm);
            return true;
          }
        }
        u32 rb = reg(b), rs = reg(s);
        putR(x.commut ? x.vx : x.rvx, v(i), rb, rs);
        return true;
      }
      return false;
    }
    return false;
  }
  // counts beyond the 5-bit immediates from a register (vsll.vx)
  void vecPut(MInst& m, const VecForm& f, Inst* i) override {
    if (f.shape == VS_SHIFT && m.imm >= 32) {
      m.op = (u16)(m.op - VSLL_VI + VSLL_VX);
      m.nu = 2;
      m.r[2] = reg(i->args[1]);
      m.imm = 0;
    }
    put(m);
  }

  // an integer lane compare that only VAll and VFirst take (also through
  // a not): each compares into v0 again, no vector mask
  RIVR_NOINLINE static bool tests(Inst* x) {
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst)
        return false;
    return true;
  }
  RIVR_NOINLINE bool fusedMaskAcc(Inst* e) const {
    if ((e->op != ::Op::Eq && e->op != ::Op::LtS && e->op != ::Op::LtU) || !isVecTy(e->ty) || isVecFloat(e->ty))
      return false;
    Inst* u = nullptr;
    u32 nu = 0;
    for (Inst* x : e->users)
      if (!x->dead && x->op != ::Op::DbgValue) {
        u = x;
        nu++;
      }
    if (nu != 1 || u->bb != e->bb || u->ty != e->ty)
      return false;
    if ((vmacMul.n && vmacMul[u->id]) || (vwidenAdd.n && vwidenAdd[u->id]))
      return false;
    if (u->op == ::Op::Sub)
      return u->args[1] == e && u->args[0] != e;
    if (u->op == ::Op::Add)
      return (u->args[0] == e && u->args[1] != e) ||
             (u->args[1] == e && u->args[0] != e && !fusedMaskAcc(u->args[0]));
    return false;
  }
  RIVR_NOINLINE void emitCmpMask(Inst* e) {
    Inst *a = e->args[0], *b = e->args[1];
    if (e->op == ::Op::LtS || e->op == ::Op::LtU) {
      bool uns = e->op == ::Op::LtU;
      if (splat(b)) {
        Inst* s = b->args[0];
        if (isC(s) && (uns ? (u64)s->imm >= 1 && (u64)s->imm <= 16 : fits5(s->imm - 1)))
          putI(uns ? VMSLEU_VI : VMSLE_VI, V0, reg(a), s->imm - 1);
        else
          putR(uns ? VMSLTU_VX : VMSLT_VX, V0, reg(a), reg(s));
      } else if (splat(a)) {
        Inst* s = a->args[0];
        if (isC(s) && (uns ? (u64)s->imm <= 15 : fits5(s->imm)))
          putI(uns ? VMSGTU_VI : VMSGT_VI, V0, reg(b), s->imm);
        else
          putR(uns ? VMSGTU_VX : VMSGT_VX, V0, reg(b), reg(s));
      } else
        putR(uns ? VMSLTU_VV : VMSLT_VV, V0, reg(a), reg(b));
    } else if (splat(b) || splat(a)) {
      Inst *x = splat(b) ? a : b, *s = (splat(b) ? b : a)->args[0];
      if (isC(s) && fits5(s->imm))
        putI(VMSEQ_VI, V0, reg(x), s->imm);
      else {
        u32 rx = reg(x), rs = reg(s);
        putR(VMSEQ_VX, V0, rx, rs);
      }
    } else {
      u32 ra = reg(a), rb = reg(b);
      putR(VMSEQ_VV, V0, ra, rb);
    }
  }
  RIVR_NOINLINE static bool fusedEq(Inst* e) {
    if ((e->op != ::Op::Eq && e->op != ::Op::LtS && e->op != ::Op::LtU) || !isVecTy(e->ty) || isVecFloat(e->ty))
      return false;
    for (Inst* u : e->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst && !(u->op == ::Op::Not && tests(u)))
        return false;
    return true;
  }
  // v0 = the lanes that stop mask x: for a fused compare (or its not) the
  // compare again (eq: ne/eq; lts: le/lt), else the zero lanes of x
  // (nonzero ones of a not's operand)
  RIVR_NOINLINE void stopMask(Inst* x) {
    bool nx = x->op == ::Op::Not;
    Inst* e = nx ? x->args[0] : x;
    if (fusedEq(e)) {
      Inst *a = e->args[0], *b = e->args[1];
      if (e->op == ::Op::LtS || e->op == ::Op::LtU) {
        bool uns = e->op == ::Op::LtU;
        if (nx) {
          if (splat(b)) {
            Inst* s = b->args[0];
            if (isC(s) && (uns ? (u64)s->imm >= 1 && (u64)s->imm <= 16 : fits5(s->imm - 1)))
              putI(uns ? VMSLEU_VI : VMSLE_VI, V0, reg(a), s->imm - 1);
            else
              putR(uns ? VMSLTU_VX : VMSLT_VX, V0, reg(a), reg(s));
          } else if (splat(a)) {
            Inst* s = a->args[0];
            if (isC(s) && (uns ? (u64)s->imm <= 15 : fits5(s->imm)))
              putI(uns ? VMSGTU_VI : VMSGT_VI, V0, reg(b), s->imm);
            else
              putR(uns ? VMSGTU_VX : VMSGT_VX, V0, reg(b), reg(s));
          } else
            putR(uns ? VMSLTU_VV : VMSLT_VV, V0, reg(a), reg(b));
        } else if (splat(a)) {
          Inst* s = a->args[0];
          if (isC(s) && (uns ? (u64)s->imm <= 15 : fits5(s->imm)))
            putI(uns ? VMSLEU_VI : VMSLE_VI, V0, reg(b), s->imm);
          else
            putR(uns ? VMSLEU_VX : VMSLE_VX, V0, reg(b), reg(s));
        } else {
          putR(uns ? VMSLEU_VV : VMSLE_VV, V0, reg(b), reg(a));
        }
        return;
      }
      if (splat(a))
        std::swap(a, b);
      if (splat(b) && isC(b->args[0]) && fits5(b->args[0]->imm)) {
        putI(nx ? VMSEQ_VI : VMSNE_VI, V0, reg(a), b->args[0]->imm);
        return;
      }
      u32 ra = reg(a), rb = reg(splat(b) ? b->args[0] : b);
      putR(splat(b) ? (nx ? VMSEQ_VX : VMSNE_VX) : (nx ? VMSEQ_VV : VMSNE_VV), V0, ra, rb);
      return;
    }
    putI(nx ? VMSNE_VI : VMSEQ_VI, V0, reg(e), 0);
  }
  // VAll(m): the number of lanes that stop m
  RIVR_NOINLINE u32 stopLanes(Inst* c) {
    stopMask(c->args[0]);
    u32 n = newV();
    putI(VCPOP_M, n, V0, 0);
    return n;
  }
  // a vector not only VAll tests, which tests its operand instead
  RIVR_NOINLINE static bool notTested(Inst* x) {
    if (x->op != ::Op::Not || !isVecTy(x->ty) || realUsers(x) != 1)
      return false;
    for (Inst* u : x->users)
      if (u->op == ::Op::VAll && u->bb == x->bb)
        return true;
    return false;
  }
  // Zvfh widening f16 -> f32 FMA: both factors are f16 loads in this block
  // whose only user is this FMA
  bool isF16Load(Inst* x) {
    return x->op == ::Op::VLoad && x->ty == IT_VF32 && x->size == 2 && x->imm < 2;
  }
  RIVR_NOINLINE bool widenFma(Inst* fma) {
    if (!(exts & EXT_ZVFH) || fma->op != ::Op::FMA || fma->ty != IT_VF32)
      return false;
    u32 neg = 0;
    Inst *fa = fmaArg(fma, 0, neg), *fb = fmaArg(fma, 1, neg);
    return isF16Load(fa) && isF16Load(fb) && fa->bb == fma->bb && fb->bb == fma->bb &&
           (fa == fb ? fa->users.n == 2 && fa->users[0] == fma && fa->users[1] == fma
                     : fa->users.n == 1 && fb->users.n == 1);
  }
  RIVR_NOINLINE bool widenFmul(Inst* m) {
    if (!(exts & EXT_ZVFH) || m->op != ::Op::FMul || m->ty != IT_VF32)
      return false;
    Inst *fa = m->args[0], *fb = m->args[1];
    return isF16Load(fa) && isF16Load(fb) && fa->bb == m->bb && fb->bb == m->bb &&
           (fa == fb ? fa->users.n == 2 && fa->users[0] == m && fa->users[1] == m
                     : fa->users.n == 1 && fb->users.n == 1);
  }
  // vtype of SEW 8 << sew and LMUL 2^l (RVV 1.0: ta/mu and fractional LMUL; 0.7.1: vsew[4:2] | vlmul[1:0])
  RIVR_NOINLINE i64 vtype(u32 sew, i32 l, bool ta = true) const {
    if (xthead())
      return (i64)(sew << 2 | (u32)l);
    return (i64)((ta ? 0x40u : 0x00u) | sew << 3 | (u32)(l >= 0 ? l : 8 + l));
  }
  // VLoaded only taken by a VLen of the same lanes: vl is already that
  static bool loadedLen(Inst* x) {
    return x->op == ::Op::VLoaded && x->users.n == 1 && x->users[0]->op == ::Op::VLen && x->users[0]->imm == x->imm &&
           x->users[0]->bb == x->bb;
  }

  // interleaved structures of imm fields (VLoad, VStore): a strided access
  // per field (vlse, vsse) of the fields VField takes, extended into the
  // lanes (an EMUL fraction, then vzext/vsext) or narrowed as VStore does
  RIVR_NOINLINE u32 segField(Inst* i, u32 k, u32& stride) {
    if (!stride) {
      stride = newV();
      putI(ADDI, stride, ZERO, (i64)i->imm * i->size);
    }
    u32 a = reg(i->args[0]);
    if (!k)
      return a;
    u32 t = newV();
    putI(ADDI, t, a, (i64)k * i->size);
    return t;
  }
  RIVR_NOINLINE void segLoad(Inst* i) {
    u32 L = lg(laneBytes(i->ty)), s = lg(i->size), bytes = (u32)i->imm * i->size;
    // unit-stride load + shift/mask for power-of-2 interleaved unsigned structures
    // of 2, 4 or 8 bytes when W = lg(bytes) is L or L + 1 (0 vsetvli switches)
    if (!xthead() && (bytes == 2 || bytes == 4 || bytes == 8)) {
      u32 W = lg(bytes);
      bool allU = true;
      for (Inst* f : i->users)
        if (f->op == ::Op::VField && f->sign)
          allU = false;
      if (allU && (W == L || (W == L + 1 && wideSeg))) {
        u32 vw = newV(RC_VEC), mask = 0;
        putI((u16)(VLE8 + W), vw, reg(i->args[0]), 0);
        u32 bits = 8u * i->size, loadBits = 8u << W;
        for (Inst* f : i->users) {
          if (f->op != ::Op::VField)
            continue;
          u32 k = (u32)f->imm, sh = k * bits, vd = v(f);
          bool needMask = loadBits - sh > bits;
          u32 src = vw;
          if (W == L + 1) {
            if (sh < 32) {
              putI(VNSRL_WI, vd, vw, (i64)sh);
            } else {
              u32 rs = newV();
              putI(ADDI, rs, ZERO, (i64)sh);
              putR(VNSRL_WX, vd, vw, rs);
            }
            src = vd;
          } else if (sh) {
            if (sh < 32) {
              putI(VSRL_VI, vd, vw, (i64)sh);
            } else {
              u32 rs = newV();
              putI(ADDI, rs, ZERO, (i64)sh);
              putR(VSRL_VX, vd, vw, rs);
            }
            src = vd;
          }
          if (needMask) {
            if (!mask) {
              mask = newV();
              li(cb->insts, mask, (i64)((1ull << bits) - 1), zbs(), zba());
            }
            putR(VAND_VX, vd, src, mask);
          } else if (src == vw) {
            putI(VMV1R_V, vd, vw, (1 << lmul) - 1);
          }
        }
        return;
      }
    }
    u32 stride = 0;
    for (Inst* f : i->users) {
      if (f->op != ::Op::VField)
        continue;
      u32 a = segField(i, (u32)f->imm, stride);
      if (xthead()) {
        MInst& m = putR((u16)(VLSE8 + s), v(f), a, stride);
        if (s < L && f->sign)
          m.imm = 1;
        continue;
      }
      u32 t = s == L ? v(f) : newV(RC_VEC);
      putR((u16)(VLSE8 + s), t, a, stride);
      if (s < L)
        putI((u16)((f->sign ? VSEXT_VF2 : VZEXT_VF2) + L - s - 1), v(f), t, 0);
    }
  }
  // single-user vector ShrL (or ShrA whose low stored bits are below sign bits)
  // by 1..31 feeding a narrowing VStore -> vnsrl.wi shift
  RIVR_NOINLINE bool fusedNarrowShr(Inst* x) const {
    if (xthead() || (x->op != ::Op::ShrL && x->op != ::Op::ShrA) || !isVecTy(x->ty) || isVecFloat(x->ty) ||
        !isC(x->args[1]) || x->args[1]->imm < 1 || x->args[1]->imm > 31 ||
        x->args[1]->imm >= (i64)(8 * laneBytes(x->ty)) || realUsers(x) != 1)
      return false;
    Inst* u = realUser(x);
    if (!u || u->op != ::Op::VStore || u->bb != x->bb || u->size >= laneBytes(x->ty))
      return false;
    return x->op == ::Op::ShrL || x->args[1]->imm + (i64)(8 * u->size) <= (i64)(8 * laneBytes(x->ty));
  }
  // single-user vector UMin(x, splat(max)) feeding a narrowing VStore -> vnclipu.wi
  RIVR_NOINLINE bool fusedNarrowClip(Inst* x, Inst*& src) const {
    if (xthead() || x->op != ::Op::UMin || !isVecTy(x->ty) || isVecFloat(x->ty) || realUsers(x) != 1)
      return false;
    Inst* u = realUser(x);
    if (!u || u->op != ::Op::VStore || u->imm >= 2 || u->bb != x->bb || u->size >= laneBytes(x->ty))
      return false;
    u32 lb = laneBytes(x->ty);
    u64 lim = (1ull << (8u * u->size)) - 1;
    u64 lmask = lb == 8 ? ~0ull : (1ull << (8u * lb)) - 1;
    auto isLim = [&](Inst* y) { return splat(y) && isC(y->args[0]) && ((u64)y->args[0]->imm & lmask) == lim; };
    if (isLim(x->args[1])) {
      src = x->args[0];
      return true;
    }
    if (isLim(x->args[0])) {
      src = x->args[1];
      return true;
    }
    return false;
  }
  RIVR_NOINLINE void segStore(Inst* i) {
    u32 n = (u32)i->imm, L = lg(laneBytes(i->args[1]->ty)), s = lg(i->size), stride = 0;
    Vec<u32> rv;
    Vec<i64> sh;
    for (u32 k = 0; k < n; k++) {
      Inst* x = i->args[1 + k];
      if (fusedNarrowShr(x)) {
        sh.push(x->args[1]->imm);
        rv.push(reg(x->args[0]));
      } else {
        sh.push(0);
        rv.push(reg(x));
      }
    }
    if (!xthead()) {
      for (u32 w = L; w > s; w--) {
        putI(VSETVLI, ZERO, ZERO, vtype(w - 1, (i32)lmul - (i32)(L - w + 1)));
        for (u32 k = 0; k < n; k++) {
          u32 t = newV(RC_VEC);
          putI(VNSRL_WI, t, rv[k], w == L ? sh[k] : 0);
          rv[k] = t;
        }
      }
    }
    for (u32 k = 0; k < n; k++) {
      u32 a = segField(i, k, stride);
      MInst& m = putS((u16)(VSSE8 + s), a, rv[k], 0);
      m.nu = 3;
      m.r[2] = stride;
    }
    if (!xthead() && L > s)
      putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
  }

  // VRed aux 1: the exact sum of lanes of SEW 8 << s by vwredsumu.vs (2 *
  // SEW: at most 2^15 lanes of 16 bits for VLEN 65536); bytes as 16-bit
  // lanes of their pairs' sums, the lanes past vl zero (tail undisturbed);
  // vl and vtype restored after (RVV 1.0 14.2, 3.4.3)
  RIVR_NOINLINE void exactSum(Inst* i, u32 s) {
    u32 x = reg(i->args[0]), vl = newV(), zz = newV(RC_VEC);
    putI(CSRR_VL, vl, ZERO, (i64)0xC20 - 4096);
    auto zero = [&](u32 d) {
      MInst& z = putP(VMV_V_I);
      z.nd = 1;
      z.r[0] = d;
    };
    if (!s) {
      u32 p = newV(RC_VEC), h = newV(RC_VEC), m = newV();
      putI(VSETVLI, T1, ZERO, vtype(0, (i32)lmul));
      zero(p);
      putI(VSETVLI, ZERO, vl, vtype(0, (i32)lmul, false));
      putR(VADD_VV, p, p, x);
      putI(VSETVLI, T1, ZERO, vtype(1, (i32)lmul));
      putI(VSRL_VI, h, p, 8);
      putI(ADDI, m, ZERO, 255);
      putR(VAND_VX, p, p, m);
      putR(VADD_VV, p, p, h);
      zero(zz);
      putR(VWREDSUMU_VS, zz, p, zz);
      s = 1;
    } else {
      putI(VSETVLI, T1, ZERO, vtype(s + 1, 0));
      putI(VMV_S_X, zz, ZERO, 0);
      putI(VSETVLI, ZERO, vl, vtype(s, (i32)lmul));
      putR(VWREDSUMU_VS, zz, x, zz);
    }
    putI(VSETVLI, T1, ZERO, vtype(s + 1, 0));
    putI(VMV_X_S, v(i), zz, 0);
    putI(VSETVLI, ZERO, vl, vtype(lg(laneBytes(i->args[0]->ty)), (i32)lmul));
  }

  RIVR_NOINLINE void vinst(Inst* i) {
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    if (i->op == ::Op::Mul && vmulFused.n && vmulFused[i->id])
      return;
    if (i->op == ::Op::Xor && vnarrowNot.n && vnarrowNot[i->id]) {
      u32 L = lg(laneBytes(i->ty));
      u32 ra = reg(a->op == ::Op::VLoad ? a : b);
      putI(VSETVLI, ZERO, ZERO, vtype(L - 1, (i32)lmul - 1));
      putI(VXOR_VI, v(i), ra, -1);
      putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
      return;
    }
    if (i->op == ::Op::Mul && vwidenMul.n && vwidenMul[i->id]) {
      bool sgn = vwidenMul[i->id] == 2;
      u32 L = lg(laneBytes(i->ty));
      Inst *ma = a, *mb = b;
      bool vx = splat(mb) || splat(ma);
      if (vx && splat(ma))
        std::swap(ma, mb);
      u32 ra = reg(ma), rb = reg(vx ? mb->args[0] : mb);
      putI(VSETVLI, ZERO, ZERO, vtype(L - 1, (i32)lmul - 1));
      putR(vx ? (sgn ? VWMUL_VX : VWMULU_VX) : (sgn ? VWMUL_VV : VWMULU_VV), v(i), ra, rb);
      putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
      return;
    }
    if ((i->op == ::Op::Add || i->op == ::Op::Sub) && vmacMul.n && vmacMul[i->id]) {
      Inst* mul = vmacMul[i->id];
      Inst* acc = a == mul ? b : a;
      Inst *ma = mul->args[0], *mb = mul->args[1];
      bool vx = splat(mb) || splat(ma);
      if (splat(mb))
        std::swap(ma, mb);
      u32 ra = reg(vx ? ma->args[0] : ma), rb = reg(mb), rc = reg(acc);
      putI(VMV1R_V, v(i), rc, (1 << lmul) - 1);
      if (u8 w = vwidenMul[mul->id]) {
        bool sgn = w == 2;
        u32 L = lg(laneBytes(i->ty));
        putI(VSETVLI, ZERO, ZERO, vtype(L - 1, (i32)lmul - 1));
        MInst& m = putR(vx ? (sgn ? VWMACC_VX : VWMACCU_VX) : (sgn ? VWMACC_VV : VWMACCU_VV), v(i), v(i), ra);
        m.nu = 3;
        m.r[3] = rb;
        putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
      } else {
        bool sub = i->op == ::Op::Sub;
        MInst& m = putR(sub ? (vx ? VNMSAC_VX : VNMSAC_VV) : (vx ? VMACC_VX : VMACC_VV), v(i), v(i), ra);
        m.nu = 3;
        m.r[3] = rb;
      }
      return;
    }
    if ((i->op == ::Op::Add || i->op == ::Op::Sub) && vwidenAdd.n && vwidenAdd[i->id]) {
      bool sgn = vwidenAdd[i->id] == 2, sub = i->op == ::Op::Sub;
      u32 L = lg(laneBytes(i->ty)), ra = reg(a), rb = reg(b);
      putI(VSETVLI, ZERO, ZERO, vtype(L - 1, (i32)lmul - 1));
      putR(sub ? (sgn ? VWSUB_VV : VWSUBU_VV) : (sgn ? VWADD_VV : VWADDU_VV), v(i), ra, rb);
      putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
      return;
    }
    if (widenFmul(i)) {
      u32 ra = reg(a), rb = reg(b);
      putI(VSETVLI, ZERO, ZERO, vtype(1, (i32)lmul - 1));
      putR(VFWMUL_VV, v(i), ra, rb);
      putI(VSETVLI, ZERO, ZERO, vtype(2, (i32)lmul));
      return;
    }
    if (cb != slpBlk) {
      slpBlk = cb;
      resetSlp();
    }
    if (slpSew >= 0 && isVecTy(i->ty) && i->op != ::Op::VLoad && i->op != ::Op::VSplat &&
        i->op != ::Op::VPack && i->op != ::Op::VSwap && i->op != ::Op::VField) {
      u32 L = lg(laneBytes(i->ty));
      if ((i32)L != slpSew) {
        putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
        slpSew = (i32)L;
      }
    }
    if ((i->op == ::Op::Sub || i->op == ::Op::Add) && isVecTy(i->ty) && !isVecFloat(i->ty)) {
      Inst* c = i->op == ::Op::Sub ? (fusedMaskAcc(b) ? b : nullptr)
                                   : (fusedMaskAcc(a) ? a : fusedMaskAcc(b) ? b
                                                                            : nullptr);
      if (c) {
        u32 racc = reg(c == a ? b : a);
        putI(VMV1R_V, v(i), racc, (1 << lmul) - 1);
        emitCmpMask(c);
        putI(VADD_VIM, v(i), v(i), i->op == ::Op::Sub ? 1 : -1);
        return;
      }
    }
    // a not tested by VAll or compared again by VAll and VFirst, or a shift/clip fused into narrowing VStore
    Inst* clipDummy = nullptr;
    if ((i->op == ::Op::Not && (notTested(i) || fusedEq(a))) || fusedNarrowShr(i) || fusedNarrowClip(i, clipDummy) ||
        vxForm(i) || vecForm(i))
      return;
    u8 t = i->op == ::Op::VStore ? b->ty : i->op == ::Op::VAll || i->op == ::Op::VFirst || i->op == ::Op::VRed ? a->ty
                                                                                                               : i->ty;
    auto emitMaskVec = [&](Inst* dst) {
      if (vecNeed < mf.order[RC_VEC].n) {
        Block* bb = dst->bb;
        u32 pre = ~0u;
        bool hasBack = false, ok = true;
        for (Block* p : bb->preds)
          if (p == bb || (p->preds.n == 1 && p->preds[0] == bb && p->insts.n == 1 && p->term() && p->term()->op == ::Op::Br)) {
            hasBack = true;
          } else {
            if (pre != ~0u || p->succs.n != 1 || !mf.blocks[p->id].insts.n)
              ok = false;
            pre = p->id;
          }
        if (ok && hasBack && pre != ~0u) {
          bool sawVLen = false;
          for (Inst* x : bb->insts) {
            if (x->dead)
              continue;
            if (x->op == ::Op::Call || x->op == ::Op::CallInd || x->op == ::Op::Asm) {
              ok = false;
              break;
            }
            if (x->op == ::Op::VLen && !loadedLen(x->args[0]))
              sawVLen = true;
            else if (!sawVLen && (isVecTy(x->ty) || x->op == ::Op::VStore || x->op == ::Op::VAll ||
                                  x->op == ::Op::VFirst || x->op == ::Op::VRed || x->op == ::Op::VLen))
              ok = false;
            if (x == dst && !sawVLen)
              ok = false;
          }
          if (ok && sawVLen) {
            if (maskZeroPre != pre) {
              MBlock& pb = mf.blocks[pre];
              u32 at = pb.insts.n;
              while (at && !(pb.insts[at - 1].flags & MF_DBG) && pb.insts[at - 1].op == P_J)
                at--;
              maskZeroV = newV(RC_VEC);
              MInst vs = mI(VSETVLI, T1, ZERO, vtype(0, (i32)lmul));
              MInst zv = mP(VMV_V_I);
              zv.nd = 1;
              zv.r[0] = maskZeroV;
              pb.insts.insert(at, vs);
              pb.insts.insert(at + 1, zv);
              maskZeroPre = pre;
            }
            putI(VMERGE_VIM, v(dst), maskZeroV, -1);
            return;
          }
        }
      }
      MInst z = mP(VMV_V_I);
      z.nd = 1;
      z.r[0] = v(dst);
      put(z);
      putI(VMERGE_VIM, v(dst), v(dst), -1);
    };
    switch (i->op) {
    case ::Op::VLen:
      resetSlp();
      if (loadedLen(a)) {
        putI(CSRR_VL, v(i), ZERO, (i64)0xC20 - 4096);
        break;
      }
      {
        // vl only set for loads, stores and VLoaded: rd t1, a physical def so it stays
        bool read = false;
        for (Inst* u : i->users)
          read |= u->op != ::Op::VLoad && u->op != ::Op::VStore && u->op != ::Op::VLoaded;
        // AVL of at least 2 * VLMAX: rs1 zero, VLMAX (RVV 1.0 6.3)
        u32 avl = a->op == ::Op::Const && a->imm >= 1 << 17 ? ZERO : reg(a);
        putI(VSETVLI, read ? v(i) : T1, avl, vtype(lg((u32)i->imm), (i32)lmul));
        break;
      }
    case ::Op::VField: break;  // by its VLoad
    case ::Op::VLoad: {
      if (i->imm >= 2) {
        segLoad(i);
        break;
      }
      if (isC(b))
        setSlpVl(lg(laneBytes(i->ty)), (u32)b->imm);
      // narrower elements (EEW of the load, EMUL a fraction) extended;
      // f16 loads feeding Zvfh vfwmacc.vv stay narrow
      u32 L = lg(laneBytes(i->ty)), s = lg(i->size);
      if (s == L || (vloadNarrow.n && vloadNarrow[i->id]) ||
          (isF16Load(i) && i->users.n > 0 && (widenFma(i->users[0]) || widenFmul(i->users[0])))) {
        putI((u16)((i->aux == 1 ? VLE8FF : VLE8) + s), v(i), reg(a), 0);
        break;
      }
      if (xthead()) {
        putI((u16)(VLE8 + s), v(i), reg(a), i->sign ? 1 : 0);
        break;
      }
      u32 t = newV(RC_VEC);
      putI((u16)(VLE8 + s), t, reg(a), 0);
      // f16 elements: widened under SEW 16 (Zvfhmin)
      if (isVecFloat(i->ty)) {
        putI(VSETVLI, ZERO, ZERO, vtype(1, (i32)lmul - 1));
        putI(VFWCVT_F_F, v(i), t, 0);
        putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
        break;
      }
      putI((u16)((i->sign ? VSEXT_VF2 : VZEXT_VF2) + L - s - 1), v(i), t, 0);
      break;
    }
    case ::Op::VLoaded:
      if (!loadedLen(i))
        putI(CSRR_VL, v(i), ZERO, (i64)0xC20 - 4096);
      break;
    // the mask into v0, then all ones lanes where it is set
    // the identity into element 0, the active lanes reduced onto it
    case ::Op::VRed: {
      if (i->aux == 1 && laneBytes(t) < 8) {
        exactSum(i, lg(laneBytes(t)));
        break;
      }
      // float sums: vfredosum.vs onto acc (aux 2, ordered IEEE-754) or vfredusum.vs onto +0.0
      if (isVecFloat(t)) {
        u32 x = reg(a), z = newV(RC_VEC), r = newV(RC_VEC);
        if (i->aux == 2) {
          putI(VFMV_S_F, z, reg(i->args[2]), 0);
          putR(VFREDOSUM_VS, r, x, z);
        } else {
          putI(VMV_S_X, z, ZERO, 0);
          putR(VFREDUSUM_VS, r, x, z);
        }
        putI(VFMV_F_S, v(i), r, 0);
        break;
      }
      bool and_ = i->imm == (i64)::Op::And;
      u16 op = and_ ? VREDAND_VS : i->imm == (i64)::Op::Or ? VREDOR_VS
                               : i->imm == (i64)::Op::Xor  ? VREDXOR_VS
                                                           : VREDSUM_VS;
      u32 x = reg(a), id = ZERO, z = newV(RC_VEC), r = newV(RC_VEC);
      if (and_) {
        id = newV();
        putI(ADDI, id, ZERO, -1);
      }
      putI(VMV_S_X, z, id, 0);
      putR(op, r, x, z);
      putI(VMV_X_S, v(i), r, 0);
      break;
    }
    // the mask into v0, then all ones lanes where it is set
    case ::Op::LtS:
    case ::Op::LtU:
    case ::Op::Eq: {
      if (fusedEq(i) || fusedMaskAcc(i))
        break;  // compared again by VAll, VFirst or masked vadd.vi
      emitCmpMask(i);
      emitMaskVec(i);
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      static const struct {
        u16 vv, vf, rvf;
      } fcmp[] = {
          {VMFEQ_VV, VMFEQ_VF, VMFEQ_VF},
          {VMFNE_VV, VMFNE_VF, VMFNE_VF},
          {VMFLT_VV, VMFLT_VF, VMFGT_VF},
          {VMFLE_VV, VMFLE_VF, VMFGE_VF},
      };
      const auto& fc = fcmp[(int)i->op - (int)::Op::FEq];
      if (splat(b)) {
        u32 ra = reg(a), rs = reg(b->args[0]);
        putR(fc.vf, V0, ra, rs);
      } else if (splat(a)) {
        u32 rb = reg(b), rs = reg(a->args[0]);
        putR(fc.rvf, V0, rb, rs);
      } else {
        u32 ra = reg(a), rb = reg(b);
        putR(fc.vv, V0, ra, rb);
      }
      emitMaskVec(i);
      break;
    }
    case ::Op::IToF: putI(i->sign ? VFCVT_F_X : VFCVT_F_XU, v(i), reg(a), 0); break;
    case ::Op::FToI: putI(i->sign ? VFCVT_RTZ_X_F : VFCVT_RTZ_XU_F, v(i), reg(a), 0); break;
    case ::Op::VAll:
      if (!folded[i->id]) {
        u32 n = stopLanes(i);
        putI(SLTIU, v(i), n, 1);
      }
      break;
    // the active lanes before the first zero one: all of them without one
    case ::Op::VFirst: {
      stopMask(a);
      u32 m = newV(RC_VEC);
      putI(VMSBF_M, m, V0, 0);
      putI(VCPOP_M, v(i), m, 0);
      break;
    }
    // the whole register group, whatever vl is
    // the addend copied into d: vfmacc d, a, b (or a negated form)
    case ::Op::FMA: {
      u32 neg = 0;
      Inst *fa = fmaArg(i, 0, neg), *fb = fmaArg(i, 1, neg), *fc = fmaArg(i, 2, neg);
      if (widenFma(i)) {
        u32 ra = reg(fa), rb = reg(fb), rc = reg(fc);
        putI(VMV1R_V, v(i), rc, (1 << lmul) - 1);
        putI(VSETVLI, ZERO, ZERO, vtype(1, (i32)lmul - 1));
        MInst& m = putR(VFWMACC_VV, v(i), v(i), ra);
        m.nu = 3;
        m.r[3] = rb;
        m.imm = neg;
        putI(VSETVLI, ZERO, ZERO, vtype(2, (i32)lmul));
        break;
      }
      bool vf = splat(fa) || splat(fb);
      if (vf && !splat(fa))
        std::swap(fa, fb);
      u32 ra = reg(vf ? fa->args[0] : fa), rb = reg(fb), rc = reg(fc);
      putI(VMV1R_V, v(i), rc, (1 << lmul) - 1);
      MInst& m = putR(vf ? VFMACC_VF : VFMACC_VV, v(i), v(i), ra);
      m.nu = 3;
      m.r[3] = rb;
      m.imm = neg;
      break;
    }
    case ::Op::VStore: {
      if (i->imm >= 2) {
        segStore(i);
        break;
      }
      i64 sh = 0;
      bool clip = false;
      Inst* clipSrc = nullptr;
      if (fusedNarrowShr(b)) {
        sh = b->args[1]->imm;
        b = b->args[0];
      } else if (fusedNarrowClip(b, clipSrc)) {
        clip = true;
        b = clipSrc;
      }
      u32 ra = reg(a), rv = reg(b), L = lg(laneBytes(b->ty)), s = lg(i->size);
      if (isC(i->args[2]))
        setSlpVl(L, (u32)i->args[2]->imm);
      // narrower elements: RVV 0.7.1 truncates in the store; 1.0 narrows by
      // vnsrl.wi (or vnclipu.wi for unsigned saturation) under half the SEW
      // and LMUL (vsetvli x0, x0 keeps vl)
      if (!xthead()) {
        for (u32 w = L; w > s; w--) {
          putI(VSETVLI, ZERO, ZERO, vtype(w - 1, (i32)lmul - (i32)(L - w + 1)));
          u32 t = newV(RC_VEC);
          if (isVecFloat(b->ty))
            putI(VFNCVT_F_F, t, rv, 0);
          else
            putI(clip ? VNCLIPU_WI : VNSRL_WI, t, rv, w == L ? sh : 0);
          rv = t;
        }
      }
      putS((u16)(VSE8 + s), ra, rv, 0);
      if (!xthead() && L > s)
        putI(VSETVLI, ZERO, ZERO, vtype(L, (i32)lmul));
      break;
    }
    // vid.v under the body's vl and vtype, plus x
    case ::Op::VIota: {
      bool zero = isC(a) && a->imm == 0;
      u32 d = zero ? v(i) : newV(RC_VEC);
      MInst& m = putP(VID_V);
      m.nd = 1;
      m.r[0] = d;
      if (!zero) {
        u32 rs = reg(a);
        putR(VADD_VX, v(i), d, rs);
      }
      break;
    }
    // splats come before the loop's first VLen: vl = VLMAX (rs1 zero, rd t1,
    // a physical def so it stays), vtype valid for the lane width
    case ::Op::VSplat: {
      if (splatFolded(i))
        break;
      u32 rs = reg(a), L = lg(laneBytes(t));
      putI(VSETVLI, T1, ZERO, vtype(L, (i32)lmul));
      putI(isVecFloat(t) ? VFMV_V_F : VMV_V_X, v(i), rs, 0);
      if (slpSew >= 0) {
        slpSew = (i32)L;
        slpVl = 0;
      }
      break;
    }
    case ::Op::VPack: {
      bool fl = isVecFloat(t);
      u32 n = i->args.n, L = lg(laneBytes(t));
      setSlpVl(L, n);
      u32 cur = newV(RC_VEC);
      putI(fl ? VFMV_V_F : VMV_V_X, cur, reg(i->args[n - 1]), 0);
      for (u32 k = n - 1; k-- > 0;) {
        u32 dst = k ? newV(RC_VEC) : v(i);
        putR(fl ? VFSLIDE1UP_VF : VSLIDE1UP_VX, dst, cur, reg(i->args[k]));
        cur = dst;
      }
      break;
    }
    case ::Op::VSwap: {
      bool fl = isVecFloat(t);
      u32 L = lg(laneBytes(t));
      setSlpVl(L, 2);
      u32 ra = reg(a), hi = newV(RC_VEC), s1 = newV(fl ? RC_FP : RC_INT);
      putI(VSLIDEDOWN_VI, hi, ra, 1);
      putI(fl ? VFMV_F_S : VMV_X_S, s1, hi, 0);
      putR(fl ? VFSLIDE1UP_VF : VSLIDE1UP_VX, v(i), ra, s1);
      break;
    }
    default: fatal("internal: no RVV form of vector '%s'", opName(i->op));
    }
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VLen || i->op == ::Op::VStore || i->op == ::Op::VAll ||
        i->op == ::Op::VFirst || i->op == ::Op::VLoaded || i->op == ::Op::VRed) {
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
    case ::Op::CallRes: putMov(v(i), argReg(callSig(i->args[0]).rets[(u32)i->imm])); break;
    case ::Op::Sp: putMov(v(i), SP); break;
    case ::Op::Arg: {
      const ArgLoc& l = paramLoc(i);
      if (!l.stack)
        putMov(v(i), argReg(l));
      else {
        MInst& m = putI(isFloatTy(i->ty) ? FLD : LD, v(i), SP, l.off);
        m.flags = MF_INARG;
      }
      break;
    }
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
    // fmv.x.w sign extends: zero extended unless only the low word is read
    case ::Op::Bitcast:
      if (isFloatTy(i->ty)) {
        putI(FMV_FX, v(i), reg(a), fpFmt(i->ty));
        break;
      }
      if (a->ty == IT_F32 && (!i->lowBits || i->lowBits > 32)) {
        u32 t = newV();
        putI(FMV_XF, t, reg(a), fpFmt(a->ty));
        zext32(v(i), t);
      } else if (a->ty == IT_F16 && (!i->lowBits || i->lowBits > 16)) {
        u32 t = newV(), u = zbb() ? t : newV();
        putI(FMV_XF, t, reg(a), FMT_H);
        if (zbb())
          putI(ZEXTH, v(i), t, 0);
        else {
          putI(SLLI, u, t, 48);
          putI(SRLI, v(i), u, 48);
        }
      } else {
        putI(FMV_XF, v(i), reg(a), fpFmt(a->ty));
      }
      break;
    case ::Op::Add: {
      if ((a->op == ::Op::Slot && isC(b)) || (b->op == ::Op::Slot && isC(a))) {
        Inst *s = a->op == ::Op::Slot ? a : b, *c = s == a ? b : a;
        if (c->imm >= -(1LL << 30) && c->imm <= (1LL << 30)) {
          MInst& m = putI(ADDI, v(i), SP, c->imm);
          m.flags = MF_FRAME;
          m.sym = (u32)s->imm;
          break;
        }
      }
      // Zba: (x << 1, 2 or 3) + y, .uw forms for zero-extended 32-bit x
      Inst *x = b->op == ::Op::Shl ? b : a, *y = x == b ? a : b;
      if (zba() && x->op == ::Op::Shl && isC(x->args[1]) && x->args[1]->imm >= 1 && x->args[1]->imm <= 3) {
        Inst* zx = zext32Of(x->args[0]);
        u32 rx = reg(zx ? zx : x->args[0]), ry = reg(y);
        putR((u16)((zx ? SH1ADDUW : SH1ADD) + x->args[1]->imm - 1), v(i), rx, ry);
      } else if (zba() && !cImm(a) && !cImm(b) && (zext32Of(a) || zext32Of(b))) {
        Inst *zx = zext32Of(a) ? zext32Of(a) : zext32Of(b), *o = zext32Of(a) ? b : a;
        u32 rx = reg(zx), ro = reg(o);
        putR(ADDUW, v(i), rx, ro);
      } else {
        rri(ADD, ADDI, i, a, b, true);
      }
      break;
    }
    case ::Op::Sub:
      if (isC(b) && fits12(-b->imm))
        putI(ADDI, v(i), reg(a), -b->imm);
      else {
        u32 ra = reg(a), rb = reg(b);
        putR(SUB, v(i), ra, rb);
      }
      break;
    case ::Op::Mul:
    case ::Op::DivS:
    case ::Op::DivU:
    case ::Op::RemS:
    case ::Op::RemU: {
      static const u16 ops[] = {MUL, DIV, DIVU, REM, REMU}, ops32[] = {MULW, DIVW, DIVUW, REMW, REMUW};
      u32 ra = reg(a), rb = reg(b), k = (u32)i->op - (u32)::Op::Mul;
      bool w = (i->op != ::Op::Mul && i->imm == 32) || (i->op == ::Op::Mul && i->lowBits && i->lowBits <= 32);
      // the W forms sign extend: an unsigned result read in full is zero extended
      if (w && (i->op == ::Op::DivU || i->op == ::Op::RemU) && !(i->lowBits && i->lowBits <= 32)) {
        u32 t = newV();
        putR(ops32[k], t, ra, rb);
        zext32(v(i), t);
      } else {
        putR(w ? ops32[k] : ops[k], v(i), ra, rb);
      }
      break;
    }
    case ::Op::MulHU:
    case ::Op::MulHS: {
      u32 ra = reg(a), rb = reg(b);
      putR(i->op == ::Op::MulHS ? MULH : MULHU, v(i), ra, rb);
      break;
    }
    // Zicond: a ? b : y as czero.eqz b, a | czero.nez y, a (one of them for a 0 side)
    case ::Op::Select: {
      Inst* y = i->args[2];
      u32 c = 0;
      if (folded[a->id]) {
        Inst *ca = a->args[0], *cb2 = a->args[1];
        if (a->op == ::Op::Eq || a->op == ::Op::Ne) {
          if (isK0(cb2) || isK0(ca)) {
            c = reg(isK0(cb2) ? ca : cb2);
          } else {
            c = newV();
            if (isC(cb2) && fits12(cb2->imm))
              putI(XORI, c, reg(ca), cb2->imm);
            else if (isC(ca) && fits12(ca->imm))
              putI(XORI, c, reg(cb2), ca->imm);
            else {
              u32 ra = reg(ca), rb = reg(cb2);
              putR(XOR, c, ra, rb);
            }
          }
          if (a->op == ::Op::Eq)
            std::swap(b, y);
        } else {
          // LeS / LeU: use slti/sltiu when imm+1 fits, else slt/sltu(b, a) and swap arms
          bool sgn = a->op == ::Op::LeS;
          bool maxv = isC(cb2) && (sgn ? cb2->imm == INT64_MAX : (u64)cb2->imm == UINT64_MAX);
          i64 p1 = isC(cb2) ? (i64)((u64)cb2->imm + 1) : 0;
          c = newV();
          if (isC(cb2) && !maxv && fits12(p1)) {
            putI(sgn ? SLTI : SLTIU, c, reg(ca), p1);
          } else {
            u32 ra = reg(ca), rb = reg(cb2);
            putR(sgn ? SLT : SLTU, c, rb, ra);
            std::swap(b, y);
          }
        }
      } else {
        Inst* cond = a;
        if ((a->op == ::Op::Eq || a->op == ::Op::Ne) && (isK0(a->args[1]) || isK0(a->args[0]))) {
          cond = isK0(a->args[1]) ? a->args[0] : a->args[1];
          if (a->op == ::Op::Eq)
            std::swap(b, y);
        }
        c = reg(cond);
      }
      u32 d = v(i);
      if (isK0(y)) {
        putR(CZERO_EQZ, d, reg(b), c);
      } else if (isK0(b)) {
        putR(CZERO_NEZ, d, reg(y), c);
      } else if (isC(b) && isC(y) && (fits12(y->imm) || fits12(b->imm))) {
        bool useY = fits12(y->imm);
        i64 kbase = useY ? y->imm : b->imm;
        i64 diff = (i64)((u64)(useY ? b->imm : y->imm) - (u64)kbase);
        u32 t = newV(), z = newV();
        li(cb->insts, t, diff, zbs(), zba());
        putR(useY ? CZERO_EQZ : CZERO_NEZ, z, t, c);
        putI(ADDI, d, z, kbase);
      } else {
        auto tryDelta = [&](Inst* arm, Inst* base, u16 cz) {
          if (arm->op == ::Op::Add && (arm->args[0] == base || arm->args[1] == base)) {
            u32 rb = reg(base), rk = reg(arm->args[0] == base ? arm->args[1] : arm->args[0]), t = newV();
            putR(cz, t, rk, c);
            putR(ADD, d, rb, t);
            return true;
          }
          if (arm->op == ::Op::Sub && arm->args[0] == base) {
            u32 rb = reg(base), rk = reg(arm->args[1]), t = newV();
            putR(cz, t, rk, c);
            putR(SUB, d, rb, t);
            return true;
          }
          return false;
        };
        if (!tryDelta(b, y, CZERO_EQZ) && !tryDelta(y, b, CZERO_NEZ)) {
          u32 t = newV(), u = newV();
          putR(CZERO_EQZ, t, reg(b), c);
          putR(CZERO_NEZ, u, reg(y), c);
          putR(OR, d, t, u);
        }
      }
      break;
    }
    case ::Op::And: {
      if (bitExt(i, a, b) || bitOp(i, a, b, BCLR, BCLRI, true) || logicNot(ANDN, i, a, b))
        break;
      // a low mask beyond andi's immediate: zero extension by zext.h / add.uw / shifts
      u32 lo = lowOnes(b);
      if (lo == 16 && zbb()) {
        putI(ZEXTH, v(i), reg(a), 0);
        break;
      }
      if (lo == 32 && zba()) {
        zext32(v(i), reg(a));
        break;
      }
      if (lo > 11 && lo < 64) {
        if ((a->op == ::Op::ShrL || a->op == ::Op::ShrA) && isC(a->args[1]) && inReg(a->args[0])) {
          u32 s = (u32)(a->args[1]->imm & 63);
          if (s && lo + s <= 64) {
            u32 r = reg(a->args[0]);
            if (lo + s < 64) {
              u32 t = newV();
              putI(SLLI, t, r, 64 - lo - s);
              r = t;
            }
            putI(SRLI, v(i), r, 64 - lo);
            break;
          }
        }
        u32 t = newV();
        putI(SLLI, t, reg(a), 64 - lo);
        putI(SRLI, v(i), t, 64 - lo);
        break;
      }
      rri(AND, ANDI, i, a, b, true);
      break;
    }
    case ::Op::Or:
    case ::Op::Xor: {
      static const u16 logOps[2][5] = {
          {BSET, BSETI, ORN, OR, ORI},
          {BINV, BINVI, XNOR, XOR, XORI},
      };
      const u16* ops = logOps[i->op == ::Op::Xor];
      if (!bitOp(i, a, b, ops[0], ops[1], false) && !logicNot(ops[2], i, a, b))
        rri(ops[3], ops[4], i, a, b, true);
      break;
    }
    // Zbb only, the generic expansion handles the others
    case ::Op::RotL:
    case ::Op::RotR: {
      u32 bits = (u32)i->imm;
      // the W forms sign extend, RotL and RotR zero extend unless only the
      // low 32 bits are read
      bool w = bits == 32, left = i->op == ::Op::RotL, fix = w && !(i->lowBits && i->lowBits <= 32);
      u32 d = fix ? newV() : v(i);
      if (isC(b)) {
        u32 s = (u32)b->imm & (bits - 1);
        if (left)
          s = (bits - s) & (bits - 1);
        putI(w ? RORIW : RORI, d, reg(a), s);
      } else {
        u32 ra = reg(a), rb = count(b, bits);
        putR(w ? (left ? ROLW : RORW) : (left ? ROL : ROR), d, ra, rb);
      }
      if (fix)
        zext32(v(i), d);
      break;
    }
    case ::Op::Bswap: {
      u32 t = (u32)i->imm == 64 ? v(i) : newV();
      putI(REV8, t, reg(a), 0);
      if (i->imm < 64)
        putI(SRLI, v(i), t, 64 - i->imm);
      break;
    }
    case ::Op::Clz: {
      u32 n = (u32)i->imm, ra = reg(a);
      if (n == 64 || n == 32) {
        putI(n == 64 ? CLZ : CLZW, v(i), ra, 0);
      } else {
        u32 t = ra, c = newV();
        if (!a->zeroAbove || a->zeroAbove > n) {
          t = newV();
          if (n == 8)
            putI(ANDI, t, ra, 255);
          else
            putI(ZEXTH, t, ra, 0);
        }
        putI(CLZW, c, t, 0);
        putI(ADDI, v(i), c, -(i64)(32 - n));
      }
      break;
    }
    case ::Op::Ctz: {
      u32 n = (u32)i->imm, ra = reg(a);
      if (n == 64 || n == 32 || i->sign) {
        putI(n == 64 ? CTZ : CTZW, v(i), ra, 0);
      } else {
        u32 t = newV();
        if (n == 8) {
          putI(ORI, t, ra, 0x100);
        } else if (zbs()) {
          putI(BSETI, t, ra, 16);
        } else {
          u32 k = newV();
          putU(LUI, k, 16);
          putR(OR, t, ra, k);
        }
        putI(CTZW, v(i), t, 0);
      }
      break;
    }
    case ::Op::Popcnt: {
      u32 n = (u32)i->imm, ra = reg(a);
      if (n == 64 || n == 32 || (a->zeroAbove && a->zeroAbove <= n)) {
        putI(n == 64 ? CPOP : CPOPW, v(i), ra, 0);
      } else {
        u32 t = newV();
        put(n == 8 ? mI(ANDI, t, ra, 255) : mI(ZEXTH, t, ra, 0));
        putI(CPOPW, v(i), t, 0);
      }
      break;
    }
    case ::Op::Clmul:
    case ::Op::ClmulH: {
      u32 n = (u32)i->imm, ra = reg(a), rb = reg(b);
      if (n == 64) {
        putR(i->op == ::Op::Clmul ? CLMUL : CLMULH, v(i), ra, rb);
      } else {
        u32 za = newV(), zb = newV(), p = newV();
        zext32(za, ra);
        zext32(zb, rb);
        putR(CLMUL, p, za, zb);
        if (i->op == ::Op::Clmul)
          zext32(v(i), p);
        else
          putI(SRLI, v(i), p, 32);
      }
      break;
    }
    case ::Op::Abs: {
      u32 ra = reg(a), t = newV();
      putR(SUB, t, ZERO, ra);
      putR(MAX, v(i), ra, t);
      break;
    }
    case ::Op::SMin:
    case ::Op::SMax:
    case ::Op::UMin:
    case ::Op::UMax: {
      static const u16 ops[] = {MIN, MAX, MINU, MAXU};
      u32 ra = reg(a), rb = reg(b);
      putR(ops[(u32)i->op - (u32)::Op::SMin], v(i), ra, rb);
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      static const u16 rr[] = {SLL, SRL, SRA}, ri[] = {SLLI, SRLI, SRAI};
      int k = (int)i->op - (int)::Op::Shl;
      if (zbs() && bitOf(i) && !isC(b)) {
        u32 rn = count(b);
        putR(BSET, v(i), ZERO, rn);
        break;
      }
      // a 32-bit zero/sign extended value shifted right by 1 to 31: srliw/sraiw of the value
      if (i->op == ::Op::ShrL && isC(b) && b->imm >= 1 && b->imm <= 31) {
        if (Inst* x = zext32Of(a)) {
          putI(SRLIW, v(i), reg(x), b->imm);
          break;
        }
      }
      if (i->op == ::Op::ShrA && isC(b) && b->imm >= 1 && b->imm <= 31 && a->op == ::Op::SExt && a->imm == 32) {
        putI(SRAIW, v(i), reg(a->args[0]), b->imm);
        break;
      }
      if (!isC(b) && b->zeroAbove && b->zeroAbove <= 5) {
        if (i->op == ::Op::ShrA && a->op == ::Op::SExt && a->imm == 32) {
          u32 rx = reg(a->args[0]), rb = count(b, 32);
          putR(SRAW, v(i), rx, rb);
          break;
        }
        if (i->op == ::Op::ShrL && i->lowBits && i->lowBits <= 32) {
          if (Inst* x = zext32Of(a)) {
            u32 rx = reg(x), rb = count(b, 32);
            putR(SRLW, v(i), rx, rb);
            break;
          }
        }
        if (i->op == ::Op::Shl && i->lowBits && i->lowBits <= 32) {
          u32 ra = reg(a), rb = count(b, 32);
          putR(SLLW, v(i), ra, rb);
          break;
        }
      }
      if (i->op == ::Op::Shl && zba() && isC(b)) {
        if (Inst* zx = zext32Of(a)) {
          putI(SLLIUW, v(i), reg(zx), b->imm & 63);
          break;
        }
      }
      if (isC(b))
        putI(ri[k], v(i), reg(a), b->imm & 63);
      else {
        u32 ra = reg(a), rb = count(b);
        putR(rr[k], v(i), ra, rb);
      }
      break;
    }
    case ::Op::Neg: putR(SUB, v(i), ZERO, reg(a)); break;
    case ::Op::Not:
      if (zbb() && a->op == ::Op::Xor) {
        u32 ra = reg(a->args[0]), rb = reg(a->args[1]);
        putR(XNOR, v(i), ra, rb);
      } else {
        putI(XORI, v(i), reg(a), -1);
      }
      break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id])
        setcc(i, i->op, a, b);
      break;
    case ::Op::SExt: ext(i, a, true); break;
    case ::Op::ZExt: ext(i, a, false); break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Prefetch: {
      // the offset field holds multiples of 32 only
      Addr r = address(a, 1);
      MInst m = mP(PREFETCH);
      m.nu = 1;
      bool fold = r.slot < 0 && !r.index && !(r.disp & 31);
      m.r[0] = fold ? reg(r.base) : reg(a);
      m.imm = (fold ? r.disp : 0) | (i->imm ? 3 : 1);
      put(m);
      break;
    }
    case ::Op::Call:
    case ::Op::CallInd:
      resetSlp();
      call(i);
      break;
    case ::Op::Syscall:
      resetSlp();
      syscall(i);
      break;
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
      if (zba())
        putR(SH2ADD, p, reg(a), t);
      else {
        u32 s = newV();
        putI(SLLI, s, reg(a), 2);
        putR(ADD, p, t, s);
      }
      putI(LW, e, p, 0);
      putR(ADD, q, t, e);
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

RIVR_NOINLINE static void collectVecDefs(Inst* i, const Vec<i32>& vid, u64* dst) {
  if (i->op == ::Op::VLoad && i->imm >= 2) {
    for (Inst* u : i->users)
      if (u->op == ::Op::VField && vid[u->id] >= 0) {
        u32 k = (u32)vid[u->id];
        dst[k / 64] |= 1ull << (k % 64);
      }
  } else if (i->op != ::Op::VField && vid[i->id] >= 0) {
    u32 k = (u32)vid[i->id];
    dst[k / 64] |= 1ull << (k % 64);
  }
}

RIVR_NOINLINE static void collectVecUses(Inst* i, const Sel& sel, const Vec<i32>& vid, u64* dst, const u64* skip) {
  if (i->op == ::Op::DbgValue || i->op == ::Op::Phi || i->op == ::Op::VField || sel.vmulFused[i->id])
    return;
  if (i->op == ::Op::VSplat && splatFolded(i))
    return;
  if (i->op == ::Op::Not && (Sel::notTested(i) || Sel::fusedEq(i->args[0])))
    return;
  if ((i->op == ::Op::Eq || i->op == ::Op::LtS || i->op == ::Op::LtU) && (Sel::fusedEq(i) || sel.fusedMaskAcc(i)))
    return;
  auto addArg = [&](Inst* a) {
    if (vid[a->id] >= 0) {
      u32 k = (u32)vid[a->id];
      if (!skip || !(skip[k / 64] >> (k % 64) & 1))
        dst[k / 64] |= 1ull << (k % 64);
    }
  };
  auto stopUses = [&](Inst* x) {
    bool nx = x->op == ::Op::Not;
    Inst* e = nx ? x->args[0] : x;
    if (Sel::fusedEq(e)) {
      addArg(e->args[0]);
      addArg(e->args[1]);
    } else {
      addArg(e);
    }
  };
  if (i->op == ::Op::VAll || i->op == ::Op::VFirst) {
    stopUses(i->args[0]);
    return;
  }
  if (i->op == ::Op::CondBr && i->args[0]->op == ::Op::VAll) {
    stopUses(i->args[0]->args[0]);
    return;
  }
  if ((i->op == ::Op::Sub || i->op == ::Op::Add) && isVecTy(i->ty) && !isVecFloat(i->ty)) {
    Inst *a = i->args[0], *b = i->args[1];
    Inst* c = i->op == ::Op::Sub ? (sel.fusedMaskAcc(b) ? b : nullptr)
                                 : (sel.fusedMaskAcc(a) ? a : sel.fusedMaskAcc(b) ? b
                                                                                  : nullptr);
    if (c) {
      addArg(c->args[0]);
      addArg(c->args[1]);
    }
  }
  // A fused multiply has no result register. Its inputs live until
  // the multiply-accumulate, across the copy of the accumulator.
  if (Inst* mul = sel.vmacMul[i->id])
    for (Inst* a : mul->args)
      addArg(a);
  for (Inst* a : i->args)
    addArg(a);
}

// maximum simultaneously live RVV register groups across f, accounting for
// folded splats/compares, segment fields, narrowing/widening temps and phis
RIVR_NOINLINE static u32 vecMaxLive(IRFunc& f, const Sel& sel) {
  auto isVecVal = [&](Inst* i) {
    if (!isVecTy(i->ty) || sel.vmulFused[i->id])
      return false;
    if (i->op == ::Op::VLoad && i->imm >= 2)
      return false;
    if (i->op == ::Op::VSplat && splatFolded(i))
      return false;
    if (i->op == ::Op::Not && (Sel::notTested(i) || Sel::fusedEq(i->args[0])))
      return false;
    if ((i->op == ::Op::Eq || i->op == ::Op::LtS || i->op == ::Op::LtU) && (Sel::fusedEq(i) || sel.fusedMaskAcc(i)))
      return false;
    return true;
  };
  Vec<i32> vid;
  vid.assign(f.nextId, -1);
  u32 nv = 0;
  for (Block* b : f.blocks)
    for (Inst* i : b->insts)
      if (isVecVal(i))
        vid[i->id] = (i32)nv++;
  if (!nv)
    return 0;

  u32 nb = f.blocks.n, W = (nv + 63) / 64;
  auto setBit = [&](Vec<u64>& v, u32 row, u32 bit) { v[row * W + bit / 64] |= 1ull << (bit % 64); };

  Vec<u64> use, def, phiDef, liveIn, liveOut;
  use.resize(nb * W);
  def.resize(nb * W);
  phiDef.resize(nb * W);
  liveIn.resize(nb * W);
  liveOut.resize(nb * W);
  for (Block* b : f.blocks) {
    u32 bi = b->id;
    for (Inst* i : b->insts) {
      if (i->op == ::Op::Phi) {
        if (vid[i->id] >= 0) {
          setBit(def, bi, (u32)vid[i->id]);
          setBit(phiDef, bi, (u32)vid[i->id]);
        }
        continue;
      }
      collectVecUses(i, sel, vid, &use[bi * W], &def[bi * W]);
      collectVecDefs(i, vid, &def[bi * W]);
    }
  }

  for (bool ch = true; ch;) {
    ch = false;
    for (u32 bi = nb; bi-- > 0;) {
      Block* b = f.blocks[bi];
      for (Block* s : b->succs) {
        u32 si = s->id;
        for (u32 w = 0; w < W; w++) {
          u64 v = liveIn[si * W + w] & ~phiDef[si * W + w];
          if ((liveOut[bi * W + w] | v) != liveOut[bi * W + w]) {
            liveOut[bi * W + w] |= v;
            ch = true;
          }
        }
        for (Inst* p : s->insts) {
          if (p->op != ::Op::Phi)
            break;
          if (vid[p->id] < 0)
            continue;
          for (u32 k = 0; k < s->preds.n && k < p->args.n; k++)
            if (s->preds[k] == b && vid[p->args[k]->id] >= 0) {
              u32 idx = (u32)vid[p->args[k]->id];
              u64 bit = 1ull << (idx % 64);
              if (!(liveOut[bi * W + idx / 64] & bit)) {
                liveOut[bi * W + idx / 64] |= bit;
                ch = true;
              }
            }
        }
      }
      for (u32 w = 0; w < W; w++) {
        u64 v = use[bi * W + w] | (liveOut[bi * W + w] & ~def[bi * W + w]);
        if (v != liveIn[bi * W + w]) {
          liveIn[bi * W + w] = v;
          ch = true;
        }
      }
    }
  }

  auto pop = [&](const Vec<u64>& v) {
    u32 n = 0;
    for (u64 w : v)
      n += (u32)__builtin_popcountll(w);
    return n;
  };
  u32 best = 0;
  Vec<u64> live, dmask, umask, tmp;
  live.resize(W);
  dmask.resize(W);
  umask.resize(W);
  tmp.resize(W);
  for (Block* b : f.blocks) {
    u32 bi = b->id;
    for (u32 w = 0; w < W; w++)
      live[w] = liveOut[bi * W + w];
    u32 phiTmp = 0;
    for (Block* s : b->succs) {
      u32 k = 0;
      for (Inst* p : s->insts) {
        if (p->op != ::Op::Phi)
          break;
        if (vid[p->id] >= 0)
          k++;
      }
      if (k > phiTmp)
        phiTmp = k;
    }
    u32 exitLive = pop(live) + phiTmp;
    if (exitLive > best)
      best = exitLive;
    for (u32 j = b->insts.n; j-- > 0;) {
      Inst* i = b->insts[j];
      if (i->op == ::Op::Phi)
        break;
      dmask.fill(0);
      umask.fill(0);
      collectVecDefs(i, vid, dmask.p);
      collectVecUses(i, sel, vid, umask.p, nullptr);
      u32 extra = 0;
      if (i->op == ::Op::VLoad) {
        if (Sel::lg(laneBytes(i->ty)) > Sel::lg(i->size))
          extra = 1;
      } else if (i->op == ::Op::VStore) {
        u32 L = Sel::lg(laneBytes(i->args[1]->ty)), s = Sel::lg(i->size);
        if (L > s)
          extra = i->imm >= 2 ? (u32)i->imm + (L - s > 1 ? 1u : 0u) : (L - s > 1 ? 2u : 1u);
      } else if (i->op == ::Op::VRed) {
        extra = i->aux == 1 && laneBytes(i->args[0]->ty) < 8 ? (laneBytes(i->args[0]->ty) == 1 ? 3u : 1u) : 2u;
      } else if (i->op == ::Op::VFirst) {
        extra = 1;
      } else if (i->op == ::Op::VIota && !(i->args[0]->op == ::Op::Const && i->args[0]->imm == 0)) {
        extra = 1;
      } else if (i->op == ::Op::VPack || i->op == ::Op::VSwap) {
        extra = 1;
      }
      bool overlap = i->op == ::Op::FMA || sel.vmacMul[i->id] || (i->op == ::Op::VLoad && i->imm >= 2) ||
                     (i->op == ::Op::FMul && i->ty == IT_VF32);
      u32 cur = 0;
      if (overlap) {
        for (u32 w = 0; w < W; w++)
          tmp[w] = live[w] | dmask[w] | umask[w];
        cur = pop(tmp);
      } else {
        for (u32 w = 0; w < W; w++)
          tmp[w] = live[w] | dmask[w];
        u32 after = pop(tmp);
        for (u32 w = 0; w < W; w++)
          tmp[w] = (live[w] & ~dmask[w]) | umask[w];
        u32 before = pop(tmp);
        cur = after > before ? after : before;
      }
      if (cur + extra > best)
        best = cur + extra;
      for (u32 w = 0; w < W; w++)
        live[w] = (live[w] & ~dmask[w]) | umask[w];
    }
  }
  return best;
}

// forward dataflow elimination of redundant VLMAX vsetvli t1, zero, vt
static void elimRedundantVsetvli(MFunc& mf) {
  u32 nb = mf.blocks.n;
  if (!nb)
    return;
  struct VlState {
    u8 kind = 0;  // 0 unvisited, 1 VLMAX(vt), 2 unknown
    u32 vt = 0;
  };
  auto meet = [](VlState a, VlState b) -> VlState {
    if (!a.kind)
      return b;
    if (!b.kind)
      return a;
    if (a.kind == 1 && b.kind == 1 && a.vt == b.vt)
      return a;
    return {2, 0};
  };
  Vec<VlState> in, out;
  in.resize(nb);
  out.resize(nb);
  in[0] = {2, 0};
  auto step = [](const MInst& m, VlState& st, u32& vlReg, u32& vlVt) -> bool {
    if (m.flags & MF_DBG)
      return false;
    if (m.op == CSRR_VL) {
      if (st.kind == 1) {
        vlReg = m.r[0];
        vlVt = st.vt;
      } else {
        vlReg = 0;
      }
      return false;
    }
    if (m.op == VSETVLI) {
      u32 rd = m.r[0], rs1 = m.r[1], vt = (u32)m.imm;
      if (rs1 == ZERO && rd != ZERO) {
        bool red = rd == T1 && st.kind == 1 && st.vt == vt;
        st = {1, vt};
        return red;
      }
      if (rs1 == ZERO && rd == ZERO) {
        if (!(st.kind == 1 && st.vt == vt))
          st = {2, 0};
        return false;
      }
      if (vlReg && rs1 == vlReg && vt == vlVt)
        st = {1, vt};
      else
        st = {2, 0};
      return false;
    }
    if ((m.op >= VLE8FF && m.op <= VLE64FF) || m.op == P_CALL || m.op == P_CALLR || m.op == P_TAIL || m.op == ECALL ||
        m.op == OP_ASM) {
      st = {2, 0};
      vlReg = 0;
      return false;
    }
    if (vlReg)
      for (u32 d = 0; d < m.nd; d++)
        if (m.r[d] == vlReg)
          vlReg = 0;
    return false;
  };
  for (bool ch = true; ch;) {
    ch = false;
    for (u32 bi = 0; bi < nb; bi++) {
      if (!in[bi].kind)
        continue;
      VlState st = in[bi];
      u32 vlReg = 0, vlVt = 0;
      for (const MInst& m : mf.blocks[bi].insts)
        step(m, st, vlReg, vlVt);
      if (st.kind != out[bi].kind || st.vt != out[bi].vt) {
        out[bi] = st;
        for (u32 su : mf.blocks[bi].succs) {
          VlState m = meet(in[su], st);
          if (m.kind != in[su].kind || m.vt != in[su].vt) {
            in[su] = m;
            ch = true;
          }
        }
      }
    }
  }
  for (u32 bi = 0; bi < nb; bi++) {
    if (!in[bi].kind)
      continue;
    MBlock& b = mf.blocks[bi];
    VlState st = in[bi];
    u32 vlReg = 0, vlVt = 0, w = 0;
    for (u32 j = 0; j < b.insts.n; j++)
      if (!step(b.insts[j], st, vlReg, vlVt))
        b.insts[w++] = b.insts[j];
    b.insts.n = w;
  }
}

}  // namespace

void RISCV::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, ext);
  // the largest register groups the function's simultaneous live vector values fit in
  u32 need = vecMaxLive(f, s);
  if (need) {
    static const u32 groups[] = {31, 15, 7, 3};
    u32 l = countof(groups) - 1;
    while (l && groups[l] < need)
      l--;
    // cap LMUL where high register-group width hurts non-renamed RVV pipes:
    // narrow strided loads/stores (m2) and 64-bit float loops (m4)
    u32 cap = l;
    bool wideSeg = false, hasVLen = false;
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (i->op == ::Op::VLen)
          hasVLen = true;
        if ((i->op == ::Op::VLoad || i->op == ::Op::VStore) && i->imm >= 2) {
          u8 vt = i->op == ::Op::VLoad ? i->ty : i->args[1]->ty;
          if (laneBytes(vt) <= 2 && cap > 1)
            cap = 1;
          if (!s.xthead() && i->op == ::Op::VLoad) {
            u32 bytes = (u32)i->imm * i->size;
            if ((bytes == 2 || bytes == 4 || bytes == 8) && Sel::lg(bytes) == Sel::lg(laneBytes(vt)) + 1) {
              bool allU = true;
              for (Inst* u : i->users)
                if (u->op == ::Op::VField && u->sign)
                  allU = false;
              if (allU)
                wideSeg = true;
            }
          }
        }
        if (i->ty == IT_VF64 && cap > 2)
          cap = 2;
      }
    if (!hasVLen)
      cap = 0;
    if (wideSeg && need <= 15) {
      if (cap > 2)
        cap = 2;
      while (cap && groups[cap + 1] < need)
        cap--;
    } else {
      wideSeg = false;
    }
    l = cap;
    s.lmul = l;
    s.vecNeed = need;
    s.wideSeg = wideSeg;
    u32 step = 1u << (l + (wideSeg ? 1u : 0u));
    for (u32 r = step; r < 32; r += step)
      mf.order[RC_VEC].push(V0 + r);
  }
  s.run();
  if (need)
    elimRedundantVsetvli(mf);
}

}  // namespace riscv
