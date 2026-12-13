// rivr - 32-bit ARM instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "arm32.h"
#include "codegen/isel.h"

namespace arm32 {

// the 8-bit VFP immediate of a float, or -1: +-(16..31) / 16 * 2^(-3..4)
static i32 vfpImm(u64 bits, bool dbl) {
  u32 sign = (u32)(bits >> (dbl ? 63 : 31)) & 1;
  u32 ebits = dbl ? 11 : 8, fbits = dbl ? 52 : 23;
  u64 frac = bits & ((1ull << fbits) - 1);
  u32 e = (u32)(bits >> fbits) & ((1u << ebits) - 1);
  if (frac & ((1ull << (fbits - 4)) - 1))
    return -1;
  // exponent bits: NOT(b), then b repeated ebits - 2 times, then cd
  u32 b = e >> (ebits - 2) & 1, rep = (e >> 2) & ((1u << (ebits - 3)) - 1);
  if ((e >> (ebits - 1) & 1) == b || rep != (b ? (1u << (ebits - 3)) - 1 : 0))
    return -1;
  return (i32)(sign << 7 | b << 6 | (e & 3) << 4 | (u32)(frac >> (fbits - 4)));
}

// NEON, lane sizes from vecPut (ARM DDI 0406C, A8.8); no 64-bit integer
// lanes on 32-bit words, no vmul.i64 or vneg.s64 in ARMv7
const u8 VL_W = VL_8 | VL_16 | VL_32;
static const VecForm neonForms[] = {
    {::Op::Add, VL_W, VS_BIN, NADD},
    {::Op::Sub, VL_W, VS_BIN, NSUB},
    {::Op::Mul, VL_W, VS_BIN, NMUL},
    {::Op::And, VL_W, VS_BIN, NAND},
    {::Op::Or, VL_W, VS_BIN, NORR},
    {::Op::Xor, VL_W, VS_BIN, NEOR},
    {::Op::Eq, VL_W, VS_BIN, NCEQ},
    {::Op::Not, VL_W, VS_UN, NMVN},
    {::Op::Neg, VL_W, VS_UN, NNEG},
    {::Op::Shl, VL_W, VS_SHIFT, NSHL},
    {::Op::ShrL, VL_W, VS_SHIFT, NSHRU},
    {::Op::ShrA, VL_W, VS_SHIFT, NSHRS},
    {::Op::FAdd, VL_F32, VS_BIN, NFADD},
    {::Op::FSub, VL_F32, VS_BIN, NFSUB},
    {::Op::FMul, VL_F32, VS_BIN, NFMUL},
    {::Op::FNeg, VL_F32, VS_UN, NFNEG},
    {::Op::FAbs, VL_F32, VS_UN, NFABS},
};

struct Shrn {
  Inst* src = nullptr;
  u8 shift = 0, round = 0;
};

struct Sel : ISel {
  ARM32& T;
  Vec<Shrn> vshrn;
  Vec<Inst*> vabs, vminA, vminB, vqmovun;
  Vec<u8> vskip, vnarrow, wmul, wadd, wshl, invMask;
  Sel(IRModule& m, IRFunc& fn, MFunc& out, ARM32& t) : ISel(m, fn, out), T(t) {
    tgt = &t;
    vec = neonForms;
    nvec = countof(neonForms);
    if (T.ext & EXT_NEON)
      analyzeNeon();
  }

  void analyzeNeon() {
    bool any = false;
    for (Block* b : f.blocks)
      for (Inst* i : b->insts)
        if (!i->dead && (isVecTy(i->ty) || i->op == ::Op::VStore))
          any = true;
    if (!any)
      return;
    vshrn.resize(f.nextId);
    vabs.resize(f.nextId);
    vminA.resize(f.nextId);
    vminB.resize(f.nextId);
    vqmovun.resize(f.nextId);
    vskip.resize(f.nextId);
    vnarrow.resize(f.nextId);
    wmul.resize(f.nextId);
    wadd.resize(f.nextId);
    wshl.resize(f.nextId);
    invMask.resize(f.nextId);
    auto splatConst = [](Inst* x, u32 bytes, u64 val) {
      if (x->op != ::Op::VSplat || !isC(x->args[0]))
        return false;
      u64 mask = bytes >= 8 ? ~0ull : (1ull << (8 * bytes)) - 1;
      return ((u64)x->args[0]->imm & mask) == val;
    };
    // 0. signed vector abs: sub(xor(x, s), s) with s = shra(x, bits - 1)
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || i->op != ::Op::Sub || !isVecTy(i->ty) || isVecFloat(i->ty))
          continue;
        Inst *t = i->args[0], *s = i->args[1];
        if (s->op != ::Op::ShrA || s->bb != b || realUsers(s) != 2 || !isC(s->args[1]) ||
            s->args[1]->imm != (i64)(8 * laneBytes(i->ty) - 1))
          continue;
        Inst* x = s->args[0];
        if (t->op == ::Op::Xor && t->bb == b && realUsers(t) == 1 &&
            ((t->args[0] == x && t->args[1] == s) || (t->args[1] == x && t->args[0] == s))) {
          vskip[s->id] = vskip[t->id] = 1;
          vabs[i->id] = x;
        }
      }
    // signed vector min: xor(y, and(xor(x, y), lts(x, y)))
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || i->op != ::Op::Xor || !isVecTy(i->ty) || isVecFloat(i->ty) || vskip[i->id])
          continue;
        for (u32 k = 0; k < 2; k++) {
          Inst *y = i->args[k], *an = i->args[1 - k];
          if (an->op != ::Op::And || an->bb != b || realUsers(an) != 1)
            continue;
          for (u32 j = 0; j < 2; j++) {
            Inst *xr = an->args[j], *cm = an->args[1 - j];
            if (cm->op != ::Op::LtS || cm->bb != b || realUsers(cm) != 1 || cm->args[1] != y)
              continue;
            Inst* x = cm->args[0];
            if (xr->op == ::Op::Xor && xr->bb == b && realUsers(xr) == 1 &&
                ((xr->args[0] == x && xr->args[1] == y) || (xr->args[1] == x && xr->args[0] == y))) {
              vskip[cm->id] = vskip[xr->id] = vskip[an->id] = 1;
              vminA[i->id] = x;
              vminB[i->id] = y;
              goto nextMin;
            }
          }
        }
      nextMin:;
      }
    // upper bound on |x| and non-negativity for sound vqmovun folding
    auto absBound = [&](auto&& self, Inst* x, u32 d) -> i64 {
      const i64 UNK = 1ll << 40;
      if (d > 10)
        return UNK;
      if (x->op == ::Op::VLoad && x->size <= 2)
        return x->sign ? (1ll << (8 * x->size - 1)) : (1ll << (8 * x->size)) - 1;
      if (vabs[x->id])
        return self(self, vabs[x->id], d + 1);
      if (x->op == ::Op::Shl && isC(x->args[1]) && x->args[1]->imm >= 0 && x->args[1]->imm <= 4) {
        i64 b0 = self(self, x->args[0], d + 1);
        return b0 >= UNK ? UNK : b0 << x->args[1]->imm;
      }
      if (x->op == ::Op::Add || x->op == ::Op::Sub) {
        i64 b0 = self(self, x->args[0], d + 1), b1 = self(self, x->args[1], d + 1);
        return b0 >= UNK || b1 >= UNK ? UNK : b0 + b1;
      }
      return UNK;
    };
    auto isNonNeg = [&](auto&& self, Inst* x, i64 lim) -> bool {
      if (x->op == ::Op::VLoad && !x->sign && x->size < laneBytes(x->ty))
        return absBound(absBound, x, 0) <= lim;
      if (vabs[x->id])
        return absBound(absBound, vabs[x->id], 0) <= lim;
      if (x->op == ::Op::Add)
        return self(self, x->args[0], lim) && self(self, x->args[1], lim) &&
               absBound(absBound, x->args[0], 0) + absBound(absBound, x->args[1], 0) <= lim;
      return false;
    };
    // 1. narrowing shifts (vshrn / vrshrn) and saturating narrow (vqmovun) absorbed into narrowing stores
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || i->op != ::Op::VStore)
          continue;
        Inst* val = i->args[1];
        if (!isVecTy(val->ty) || isVecFloat(val->ty) || i->size >= laneBytes(val->ty))
          continue;
        u32 nb = laneBytes(val->ty) / 2;
        if (vminA[val->id] && val->bb == b && realUsers(val) == 1) {
          Inst *ma = vminA[val->id], *mb = vminB[val->id];
          u64 sat = (1ull << (8 * nb)) - 1;
          i64 lim = (1ll << (16 * nb - 1)) - 1;
          Inst* src = splatConst(mb, 2 * nb, sat) ? ma : splatConst(ma, 2 * nb, sat) ? mb
                                                                                     : nullptr;
          if (src && isNonNeg(isNonNeg, src, lim)) {
            vskip[val->id] = 1;
            vqmovun[val->id] = src;
            continue;
          }
        }
        if ((val->op == ::Op::ShrL || val->op == ::Op::ShrA) && val->bb == b && realUsers(val) == 1 &&
            isC(val->args[1]) && val->args[1]->imm >= 1 && val->args[1]->imm <= (i64)(8 * nb)) {
          Inst* src = val->args[0];
          u8 sh = (u8)val->args[1]->imm, rnd = 0;
          if (src->op == ::Op::Add && src->bb == b && realUsers(src) == 1)
            for (u32 j = 0; j < 2; j++)
              if (splatConst(src->args[j], 2 * nb, 1ull << (sh - 1))) {
                vskip[src->id] = 1;
                src = src->args[1 - j];
                rnd = 1;
                break;
              }
          vskip[val->id] = 1;
          vshrn[val->id] = Shrn{src, sh, rnd};
        }
      }
    // 2. widening mul/add/sub (vmull/vmlal/vmlsl, vaddl/vaddw/vsubl/vsubw) and u8/u16 255-a -> vmvn
    auto narrowLoad = [](Inst* x) { return x->op == ::Op::VLoad && x->size < laneBytes(x->ty); };
    auto narrowNot = [&](Inst* x) {
      if (x->op != ::Op::Sub || (x->ty != IT_V16 && x->ty != IT_V32) || vskip[x->id] || vabs[x->id])
        return false;
      Inst* v = x->args[1];
      u32 nb = laneBytes(x->ty) / 2;
      return v->op == ::Op::VLoad && !v->sign && v->size == nb &&
             splatConst(x->args[0], 2 * nb, (1ull << (8 * nb)) - 1);
    };
    auto narrowFit = [&](Inst* x, u32 L, bool sgn) {
      u32 nb = 8u << (L - 1);
      if (vnarrow[x->id] == 2)
        return !sgn;
      if (x->op == ::Op::VLoad)
        return x->size < (1u << (L - 1)) ? (!x->sign || sgn) : (bool)x->sign == sgn;
      i64 k = x->args[0]->imm;
      return sgn ? k >= -(1ll << (nb - 1)) && k < (1ll << (nb - 1)) : (u64)k < (1ull << nb);
    };
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || (i->ty != IT_V16 && i->ty != IT_V32) || !realUsers(i))
          continue;
        if (narrowNot(i))
          vnarrow[i->id] = 2;
        else if (narrowLoad(i) || (i->op == ::Op::VSplat && isC(i->args[0])))
          vnarrow[i->id] = 1;
      }
    auto isMulAcc = [&](Inst* s) { return vecFused(s, s->args[1]) || vecFused(s, s->args[0]); };
    for (bool chg = true; chg;) {
      chg = false;
      wmul.fill(0);
      wadd.fill(0);
      wshl.fill(0);
      for (Block* b : f.blocks)
        for (Inst* u : b->insts) {
          if (u->dead || (u->ty != IT_V16 && u->ty != IT_V32) || vskip[u->id] || vabs[u->id] || vnarrow[u->id] == 2)
            continue;
          u32 L = lanes(u->ty);
          if (u->op == ::Op::Mul) {
            Inst *a = u->args[0], *c = u->args[1];
            if (!vnarrow[a->id] || !vnarrow[c->id] || (a->op == ::Op::VSplat && c->op == ::Op::VSplat))
              continue;
            if (narrowFit(a, L, false) && narrowFit(c, L, false))
              wmul[u->id] = 1;
            else if (narrowFit(a, L, true) && narrowFit(c, L, true))
              wmul[u->id] = 2;
          } else if ((u->op == ::Op::Add || u->op == ::Op::Sub) && !isMulAcc(u)) {
            Inst *a = u->args[0], *c = u->args[1];
            bool na = vnarrow[a->id] && a->op != ::Op::VSplat, nc = vnarrow[c->id] && c->op != ::Op::VSplat;
            if (na && nc) {
              if (narrowFit(a, L, false) && narrowFit(c, L, false))
                wadd[u->id] = 1;
              else if (narrowFit(a, L, true) && narrowFit(c, L, true))
                wadd[u->id] = 2;
            } else if (nc || (na && u->op == ::Op::Add)) {
              Inst* x = nc ? c : a;
              if (narrowFit(x, L, false))
                wadd[u->id] = 3;
              else if (narrowFit(x, L, true))
                wadd[u->id] = 4;
            }
          } else if (u->op == ::Op::Shl && isC(u->args[1]) && vnarrow[u->args[0]->id] && u->args[0]->op != ::Op::VSplat) {
            u32 nb = 8u << (L - 1);
            if (u->args[1]->imm >= 1 && u->args[1]->imm < (i64)nb) {
              if (narrowFit(u->args[0], L, false))
                wshl[u->id] = 1;
              else if (narrowFit(u->args[0], L, true))
                wshl[u->id] = 2;
            }
          }
        }
      for (Block* b : f.blocks)
        for (Inst* i : b->insts) {
          if (!vnarrow[i->id])
            continue;
          bool ok = vnarrow[i->id] != 2 || vnarrow[i->args[1]->id] == 1;
          for (Inst* u : i->users) {
            if (u->op == ::Op::DbgValue)
              continue;
            bool used = wmul[u->id] || wshl[u->id] || (vnarrow[u->id] == 2 && u->args[1] == i) ||
                        (wadd[u->id] && i->op != ::Op::VSplat &&
                         (wadd[u->id] <= 2 || u->op == ::Op::Add || u->args[1] == i));
            if (!used)
              ok = false;
          }
          if (!ok) {
            vnarrow[i->id] = 0;
            chg = true;
          }
        }
    }
    // 3. -1 < x (x >= 0) only feeding VAll/VFirst (directly or through Phis):
    // store the inverted mask x < 0 directly via vclt #0, skipping vdup -1 and vceq #0
    for (Block* b : f.blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == ::Op::LtS && isVecTy(i->ty) && !isVecFloat(i->ty) && realUsers(i) &&
            splatConst(i->args[0], laneBytes(i->ty), (1ull << (8 * laneBytes(i->ty))) - 1))
          invMask[i->id] = 1;
    for (bool c = true; c;) {
      c = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts)
          if (!i->dead && (i->op == ::Op::Phi || i->op == ::Op::And) && isVecTy(i->ty) && !invMask[i->id] && realUsers(i)) {
            bool all = true;
            for (Inst* a : i->args)
              if (!invMask[a->id])
                all = false;
            if (all) {
              invMask[i->id] = 1;
              c = true;
            }
          }
    }
    for (bool c = true; c;) {
      c = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts)
          if (invMask[i->id]) {
            bool ok = true;
            for (Inst* u : i->users)
              if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst &&
                  !((u->op == ::Op::Phi || u->op == ::Op::And) && invMask[u->id]))
                ok = false;
            if (!ok) {
              invMask[i->id] = 0;
              c = true;
            }
          }
    }
    // defer vclt #0 past And trees: (a < 0) | (b < 0) == (a | b) < 0
    for (Block* b : f.blocks)
      for (Inst* i : b->insts)
        if (invMask[i->id] == 1 && (i->op == ::Op::LtS || i->op == ::Op::And))
          invMask[i->id] = 2;
    for (bool c = true; c;) {
      c = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts)
          if (invMask[i->id] == 2) {
            bool ok = i->op != ::Op::And || (invMask[i->args[0]->id] == 2 && invMask[i->args[1]->id] == 2);
            for (Inst* u : i->users)
              if (u->op == ::Op::Phi || (u->op == ::Op::And && invMask[u->id] != 2))
                ok = false;
            if (!ok) {
              invMask[i->id] = 1;
              c = true;
            }
          }
    }
    Vec<u8> vkept;
    vkept.resize(f.nextId);
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (vshrn[i->id].src)
          vkept[vshrn[i->id].src->id] = 1;
        if (vqmovun[i->id])
          vkept[vqmovun[i->id]->id] = 1;
        if (invMask[i->id] && i->op == ::Op::LtS)
          vkept[i->args[1]->id] = 1;
        if (vskip[i->id])
          continue;
        if (vminA[i->id]) {
          vkept[vminA[i->id]->id] = 1;
          vkept[vminB[i->id]->id] = 1;
        }
        if (vabs[i->id])
          vkept[vabs[i->id]->id] = 1;
      }
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || i->op != ::Op::VSplat || !realUsers(i) || vkept[i->id])
          continue;
        bool all = true;
        for (Inst* u : i->users)
          if (u->op != ::Op::DbgValue && !vskip[u->id] && !invMask[u->id] &&
              !(vnarrow[u->id] == 2 && u->args[0] == i))
            all = false;
        if (all)
          vskip[i->id] = 1;
      }
  }

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : dOf(r) >= D0; }
  MInst mov(u32 d, u32 s, bool single) {
    MInst m = mI(P_MV, d, s, 0);
    if (fp(d)) {
      m.op = P_FMV;
      m.imm = single;
    }
    return m;
  }
  void li(u32 d, i64 v) {
    MInst m = mI(P_LI, d, 0, (i32)(u32)v);
    m.nu = 0;
    put(m);
  }

  void fconst(u32 d, Inst* c) {
    bool dbl = c->ty == IT_F64;
    u64 bits = dbl ? (u64)c->imm : (u32)c->imm;
    i32 e = c->ty == IT_F16 || (T.ext & EXT_V6) ? -1 : vfpImm(bits, dbl);
    if (e >= 0) {
      MInst m = mI(VMOVI, d, 0, e | (dbl ? 0x100 : 0));
      m.nu = 0;
      put(m);
      return;
    }
    u32 lo = newV();
    li(lo, (i64)(u32)bits);
    if (!dbl) {
      put(mI(VMOVSR, d, lo, 0));
      return;
    }
    u32 hi = lo;
    if ((u32)(bits >> 32) != (u32)bits) {
      hi = newV();
      li(hi, (i64)(u32)(bits >> 32));
    }
    MInst m = mR(VMOVDRR, d, lo, hi);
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
      MInst m = mI(ADDI, t, SP, 0);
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
    if (isC(a) && isFloatTy(a->ty) && isVreg(dst))
      fconst(dst, a);
    else if (isC(a) && !isFloatTy(a->ty))
      li(dst, a->imm);
    else
      put(mov(dst, reg(a), a->ty != IT_F64));
  }

  // the product of a sum or difference that mla or mls takes: a
  // multiplication only it uses, in its block, not beside an immediate
  Inst* fusedProduct(Inst* s) {
    if ((T.ext & EXT_V6) && s->op == ::Op::Sub)
      return nullptr;
    if (s->ty != IT_W || (s->op != ::Op::Add && s->op != ::Op::Sub) || carryUser(s))
      return nullptr;
    for (u32 k = s->op == ::Op::Sub ? 1 : 0; k < 2; k++) {
      Inst *m = s->args[k], *o = s->args[1 - k];
      if (m->op != ::Op::Mul || m->ty != IT_W || m->bb != s->bb || realUsers(m) != 1)
        continue;
      if (isC(o) && (armImm((u32)o->imm) >= 0 || armImm((u32)-o->imm) >= 0))
        continue;
      return m;
    }
    return nullptr;
  }
  bool fusedMul(Inst* m) {
    Inst* u = realUser(m);
    return m->op == ::Op::Mul && u && fusedProduct(u) == m;
  }
  // the product of a float sum or difference that vmla, vmls or vnmls takes
  // (VFPv3 rounds their product: the bits of vmul and vadd, ARM DDI 0406C
  // A8.8.337): a multiplication of its type only it uses, in its block
  static Inst* floatProduct(Inst* s) {
    if ((s->ty != IT_F32 && s->ty != IT_F64) || (s->op != ::Op::FAdd && s->op != ::Op::FSub))
      return nullptr;
    for (u32 k = 2; k-- > 0;) {
      Inst* m = s->args[k];
      if (m->op == ::Op::FMul && m->ty == s->ty && m->bb == s->bb && realUsers(m) == 1)
        return m;
    }
    return nullptr;
  }
  bool floatMul(Inst* m) {
    Inst* u = realUser(m);
    return m->op == ::Op::FMul && u && floatProduct(u) == m;
  }
  // NEON's vmla and vmls (integer lanes, f32 with the product rounded): a
  // vector product only the sum or difference (its subtrahend) uses
  bool vecFused(Inst* s, Inst* m) {
    bool f = s->ty == IT_VF32;
    return !(vskip.n && vskip[s->id]) && (f || s->ty == IT_V8 || s->ty == IT_V16 || s->ty == IT_V32) &&
           (f ? s->op == ::Op::FAdd || s->op == ::Op::FSub : s->op == ::Op::Add || s->op == ::Op::Sub) &&
           m->op == (f ? ::Op::FMul : ::Op::Mul) && m->ty == s->ty && m->bb == s->bb && realUsers(m) == 1 &&
           (m == s->args[1] || (m == s->args[0] && (s->op == ::Op::Add || s->op == ::Op::FAdd)));
  }
  bool vecMulAcc(Inst* i) {
    Inst* u = realUser(i);
    if ((i->op == ::Op::Mul || i->op == ::Op::FMul) && u && (vecFused(u, u->args[1]) ? u->args[1] : vecFused(u, u->args[0]) ? u->args[0]
                                                                                                                            : nullptr) == i)
      return true;
    Inst* m = vecFused(i, i->args[1]) ? i->args[1] : vecFused(i, i->args[0]) ? i->args[0]
                                                                             : nullptr;
    if (!m)
      return false;
    bool f = i->ty == IT_VF32, add = i->op == ::Op::Add || i->op == ::Op::FAdd;
    u32 ra = v(m->args[0]), rb = v(m->args[1]), rx = v(i->args[m == i->args[0] ? 1 : 0]);
    u8 wm = wmul.n ? wmul[m->id] : 0;
    put(mov(v(i), rx, false));
    MInst x = mR(f ? (add ? NFMLA : NFMLS) : wm ? (add ? NMLAL : NMLSL)
                                         : add  ? NMLA
                                                : NMLS,
                 v(i), ra, rb);
    x.nu = 3;
    x.r[3] = v(i);
    x.imm = wm ? (lanes(i->ty) - 1) | (wm == 1) << 2 : lanes(i->ty);
    put(x);
    return true;
  }
  bool absorbed(Inst* x) override { return fusedMul(x) || floatMul(x); }
  // d = x + a * b, x - a * b, a * b - x accumulating into d
  bool mulAcc(Inst* d) {
    Inst* m = floatProduct(d);
    if (!m)
      return false;
    bool dbl = d->ty == IT_F64, first = m == d->args[0];
    Inst* x = d->args[first ? 1 : 0];
    u32 ra = reg(m->args[0]), rb = reg(m->args[1]);
    put(mov(v(d), reg(x), !dbl));
    MInst a = mR(d->op == ::Op::FAdd ? VMLA : first ? VNMLS
                                                    : VMLS,
                 v(d), ra, rb);
    a.nu = 3;
    a.r[3] = v(d);
    a.imm = dbl;
    put(a);
    return true;
  }
  bool mulAdd(Inst* d) {
    Inst* m = fusedProduct(d);
    if (!m)
      return false;
    Inst* o = m == d->args[1] ? d->args[0] : d->args[1];
    u32 rn = reg(m->args[0]), rm = reg(m->args[1]), ro = reg(o);
    MInst x = mR(d->op == ::Op::Sub ? MLS : MLA, v(d), rn, rm);
    x.nu = 3;
    x.r[3] = ro;
    put(x);
    return true;
  }

  // a shift or rotate by a constant only x uses: x takes it as its shifted
  // register operand (the shift's own instruction is then dead)
  bool shifted(Inst* b, Inst* x) {
    if (b->op != ::Op::Shl && b->op != ::Op::ShrL && b->op != ::Op::ShrA &&
        b->op != ::Op::RotL && b->op != ::Op::RotR)
      return false;
    return isC(b->args[1]) && ((u32)b->args[1]->imm & 31) && realUsers(b) == 1 && realUser(b) == x && b->bb == x->bb;
  }
  // the register and shift of operand b of x
  u32 operand(Inst* b, Inst* x, i64& sh) {
    if (!shifted(b, x)) {
      sh = 0;
      return reg(b);
    }
    u32 amt = (u32)b->args[1]->imm & 31;
    if (b->op == ::Op::RotL)
      amt = 32 - amt;
    sh = (b->op == ::Op::Shl ? LSL : b->op == ::Op::ShrL ? LSR
                                 : b->op == ::Op::ShrA   ? ASR
                                                         : ROR) |
         amt << 2;
    return reg(b->args[0]);
  }
  // d = a op b, b an immediate, a shifted or a plain register
  void alu(u16 rop, u16 iop, Inst* i, Inst* a, Inst* b) {
    if (isC(b) && armImm((u32)b->imm) >= 0) {
      put(mI(iop, v(i), reg(a), (u32)b->imm));
      return;
    }
    u32 ra = reg(a);
    MInst m = mR(rop, v(i), ra, 0);
    m.r[2] = operand(b, i, m.imm);
    put(m);
  }
  // adds and subs setting the carry of the AddC or SubC after them (kept
  // though nothing else reads them), adc and sbc: a + k + c is a - ~k - !c
  void carry(u16 rop, u16 iop, Inst* i, Inst* a, Inst* b) {
    if (isC(a) && (rop == ADDSR || rop == ADCR))
      std::swap(a, b);
    i64 k = isC(b) ? (i64)(u32)b->imm : 0;
    if (isC(b) && armImm((u32)k) < 0 && (rop == ADCR || rop == SBCR) && armImm(~(u32)k) >= 0) {
      iop = rop == ADCR ? SBCI : ADCI;
      k = ~(u32)k;
    }
    u32 ra = reg(a);
    MInst m = isC(b) && armImm((u32)k) >= 0 ? mI(iop, v(i), ra, k) : mR(rop, v(i), ra, reg(b));
    if (rop == ADDSR || rop == SUBSR)
      m.flags |= MF_VOL;
    put(m);
  }
  // commutative: a constant or a shifted operand second
  void comm(u16 rop, u16 iop, Inst* i, Inst* a, Inst* b) {
    if (isC(a) || (!isC(b) && !shifted(b, i) && shifted(a, i)))
      std::swap(a, b);
    alu(rop, iop, i, a, b);
  }

  static Cond cond(::Op op, bool swapped) {
    switch (op) {
    case ::Op::Eq: return EQ;
    case ::Op::Ne: return NE;
    case ::Op::LtS: return swapped ? GT : LT;
    case ::Op::LeS: return swapped ? GE : LE;
    case ::Op::LtU: return swapped ? HI : LO;
    case ::Op::LeU: return swapped ? HS : LS;
    // vcmp: unordered sets C and V, so LS and MI are false then, NE true
    case ::Op::FEq: return EQ;
    case ::Op::FNe: return NE;
    case ::Op::FLt: return MI;
    case ::Op::FLe: return LS;
    default: fatal("internal: bad compare");
    }
  }
  // the compare c into the flags, the condition for c to hold
  Cond cmp(Inst* c) {
    u8 cc;
    if (flagsHold(c, cc))
      return (Cond)cc;
    Inst *a = c->args[0], *b = c->args[1];
    if (isFCmp(c->op)) {
      MInst m = mP(VCMP);
      m.nu = 2;
      m.r[0] = reg(a);
      m.r[1] = reg(b);
      m.imm = a->ty == IT_F64;
      put(m);
      Cond res = cond(c->op, false);
      flagsSet(c, res);
      return res;
    }
    bool sw = isC(a) && !isC(b);
    if (sw)
      std::swap(a, b);
    MInst m = mP(CMPR);
    m.nu = 2;
    m.r[0] = reg(a);
    if (isC(b) && armImm((u32)b->imm) >= 0) {
      m.op = CMPI;
      m.nu = 1;
      m.imm = (u32)b->imm;
    } else if (isC(b) && armImm((u32)-b->imm) >= 0) {
      m.op = CMNI;
      m.nu = 1;
      m.imm = (u32)-b->imm;
    } else
      m.r[1] = operand(b, c, m.imm);
    put(m);
    Cond res = cond(c->op, sw);
    flagsSet(c, res);
    return res;
  }
  Cond test(Inst* c) {
    u8 cc;
    if (flagsHold(c, cc))
      return (Cond)cc;
    if (folded[c->id])
      return c->op == ::Op::VAll ? allLanes(c) : cmp(c);
    MInst m = mP(CMPI);
    m.nu = 1;
    m.r[0] = reg(c);
    put(m);
    return NE;
  }
  bool foldsBranch(Inst* c) override { return isCmp(c->op) || isFCmp(c->op) || c->op == ::Op::VAll; }
  bool foldsSelect(Inst* c) override { return isCmp(c->op) || isFCmp(c->op); }

  // a 32-bit count, unless the shift amount is known to be below 32
  u32 count(Inst* b) {
    u32 rb = reg(b);
    if ((b->zeroAbove && b->zeroAbove <= 5) || (b->op == ::Op::And && isC(b->args[1]) && (u64)b->args[1]->imm < 32))
      return rb;
    u32 t = newV();
    put(mI(ANDI, t, rb, 31));
    return t;
  }

  // load and store forms: W ldr/ldrb/str/strb (12-bit offsets, shifted
  // index), H ldrh/ldrsh/ldrsb/strh (8-bit offsets, plain index), V vldr/vstr
  enum Form { FW,
              FH,
              FV };
  bool dispOk(i64 d) override { return d >= -4095 && d <= 4095; }
  void addrMode(Inst* a, MInst& m, u32 bi, u32 size, Form form) {
    Addr r = address(a, form == FV ? 8 : size);
    if (r.slot >= 0) {
      m.r[bi] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
      m.imm = r.disp;
      return;
    }
    u32 base = reg(r.base), x = 0, sh = r.shift;
    if (r.index) {
      x = reg(r.index);
      // the halfword forms take no shift
      if (form == FH && sh) {
        u32 t = newV();
        MInst ad = mR(ADDR, t, base, x);
        ad.imm = LSL | sh << 2;
        put(ad);
        base = t;
        x = 0;
      }
    } else {
      i64 d = r.disp;
      i64 lim = form == FW ? 4095 : form == FH ? 255
                                               : 1020;
      m.imm = d;
      if (d >= -lim && d <= lim && (form != FV || !(d & 3))) {
        m.r[bi] = base;
        return;
      }
      m.imm = 0;
      x = newV();
      li(x, d);
      sh = 0;
      if (form == FV) {
        u32 t = newV();
        put(mR(ADDR, t, base, x));
        base = t;
        x = 0;
      }
    }
    m.r[bi] = base;
    if (!x)
      return;
    u32 k = m.nd + m.nu++;
    m.r[k] = x;
    m.base = (u8)bi;
    m.index = (u8)k;
    m.shift = (u8)sh;
  }

  bool updateForm(MInst& m, Inst* i, bool store) {
    Update up = update(i);
    if (!up.u || (store && (i->args[1] == up.p || i->args[1] == up.u)))
      return false;
    updateRegs(m, up, store);
    m.imm = up.c;
    m.aux |= (up.pre ? AUX_PRE : AUX_POST) | (up.s ? AUX_UREG : 0);
    return true;
  }

  void load(Inst* i) {
    bool half = i->ty == IT_F16;
    MInst m = mI(LDR, half ? newV() : v(i), 0, 0);
    Form form = FW;
    if (!half && isFloatTy(i->ty)) {
      m.op = i->size == 4 ? VLDRS : VLDRD;
      form = FV;
    } else if (i->size == 1) {
      m.op = i->sign ? LDRSB : LDRB;
      form = i->sign ? FH : FW;
    } else if (i->size == 2) {
      m.op = i->sign ? LDRSH : LDRH;
      form = FH;
    }
    if (!updateForm(m, i, false))
      addrMode(i->args[0], m, 1, i->size, form);
    put(m);
    if (half)
      put(mI(VMOVSR, v(i), m.r[0], 0));
  }
  void store(Inst* i) {
    Inst* x = i->args[1];
    u32 val = reg(x);
    if (x->ty == IT_F16) {
      u32 t = newV();
      put(mI(VMOVRS, t, val, 0));
      val = t;
    }
    MInst m = mS(STR, 0, val, 0);
    Form form = FW;
    if (isFloatTy(x->ty) && x->ty != IT_F16) {
      m.op = i->size == 4 ? VSTRS : VSTRD;
      form = FV;
    } else if (i->size == 1)
      m.op = STRB;
    else if (i->size == 2) {
      m.op = STRH;
      form = FH;
    }
    if (!updateForm(m, i, true))
      addrMode(i->args[0], m, 0, i->size, form);
    put(m);
  }

  // P_ENTRY, P_CALL and P_RET aux: bits 0-3 r0-r3, 4-19 s0-s15
  static u32 argBit(const ArgLoc& l) { return l.fp ? 1u << (4 + l.reg) : 1u << l.reg; }
  static u32 argReg(const ArgLoc& l) {
    if (!l.fp)
      return R0 + l.reg;
    return l.single && (l.reg & 1) ? S0 + l.reg : D0 + l.reg / 2;
  }
  static u16 stackOp(u8 ty, bool load) {
    return ty == IT_F32 || ty == IT_F16 ? (load ? VLDRS : VSTRS) : ty == IT_F64 ? (load ? VLDRD : VSTRD)
                                                               : load           ? LDR
                                                                                : STR;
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
    for (u32 k = 0; k < av.n; k++)
      if (!al[k].stack) {
        put(mov(argReg(al[k]), av[k], i->args[k + first]->ty != IT_F64));
        c.aux |= argBit(al[k]);
      }
    if (first) {
      c.nu = 1;
      c.r[0] = tgt;
    } else
      c.sym = (u32)i->imm;
    put(c);
    mf.hasCalls = true;
    if (i->ty != IT_VOID && hasRealUser(i))
      put(mov(v(i), argReg(g.rets[0]), i->ty != IT_F64));
  }

  bool tailOk(Inst* i) override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    MInst c = mP(P_TAIL);
    for (u32 k = 0; k < av.n; k++) {
      put(mov(argReg(g.locs[k]), av[k], i->args[k]->ty != IT_F64));
      c.aux |= argBit(g.locs[k]);
    }
    c.sym = (u32)i->imm;
    put(c);
  }

  // the number in r7, arguments in r0-r5
  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mI(P_MV, R0 + k - 1, av[k], 0));
    put(mI(P_MV, R7, av[0], 0));
    MInst c = mP(SVC);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mI(P_MV, v(i), R0, 0));
  }

  // fold condbr of And/Or trees of integer compares (including 64-bit
  // legalized Or(c1, And(c2, c3))) into sequential cmp + b.cc
  bool isIntCmp(Inst* c, Block* b) {
    return isCmp(c->op) && c->bb == b && !isVecTy(c->args[0]->ty) && realUsers(c) == 1 && !folded[c->id];
  }
  bool canFoldBool(Inst* c, Block* b, u32 depth = 0) {
    if (isIntCmp(c, b))
      return true;
    if (depth >= 2 || (c->op != ::Op::And && c->op != ::Op::Or) || c->bb != b || isVecTy(c->ty) || realUsers(c) != 1 || folded[c->id])
      return false;
    Inst *c1 = c->args[0], *c2 = c->args[1];
    if (c1 == c2)
      return false;
    return (isIntCmp(c1, b) && canFoldBool(c2, b, depth + 1)) ||
           (isIntCmp(c2, b) && canFoldBool(c1, b, depth + 1));
  }
  void markFoldBool(Inst* c) {
    folded[c->id] = F_COND;
    if (c->op == ::Op::And || c->op == ::Op::Or) {
      markFoldBool(c->args[0]);
      markFoldBool(c->args[1]);
    }
  }
  void prepare(Block* b) override {
    Inst* t = b->term();
    if (t && t->op == ::Op::CondBr) {
      Inst* c = t->args[0];
      if ((c->op == ::Op::And || c->op == ::Op::Or) && canFoldBool(c, b))
        markFoldBool(c);
    }
  }

  static bool sameCmp(Inst* x, Inst* y) {
    if (!x || isFCmp(x->op) || isFCmp(y->op))
      return false;
    Inst *xa = x->args[0], *xb = x->args[1], *ya = y->args[0], *yb = y->args[1];
    if (isC(xa) && !isC(xb))
      std::swap(xa, xb);
    if (isC(ya) && !isC(yb))
      std::swap(ya, yb);
    return xa == ya && (xb == yb || (isC(xb) && isC(yb) && (u32)xb->imm == (u32)yb->imm));
  }
  Cond emitCmp(Inst* c, Inst*& last) {
    if (sameCmp(last, c))
      return cond(c->op, isC(c->args[0]) && !isC(c->args[1]));
    last = c;
    return cmp(c);
  }
  void branch(Inst* t) {
    Inst* c = t->args[0];
    u32 tBlk = t->tgt[0]->id, fBlk = t->tgt[1]->id;
    if (folded[c->id] && (c->op == ::Op::And || c->op == ::Op::Or)) {
      Inst* last = nullptr;
      while (c->op == ::Op::And || c->op == ::Op::Or) {
        bool isOr = c->op == ::Op::Or;
        Inst *c1 = c->args[0], *c2 = c->args[1];
        if (!isCmp(c1->op))
          std::swap(c1, c2);
        Cond cc = emitCmp(c1, last);
        MInst b1 = mP(BCC);
        b1.imm = isOr ? cc : (Cond)(cc ^ 1);
        b1.sym = isOr ? tBlk : fBlk;
        put(b1);
        c = c2;
      }
      MInst b = mP(BCC);
      b.imm = emitCmp(c, last);
      b.sym = tBlk;
      put(b);
    } else {
      MInst b = mP(BCC);
      b.imm = test(c);
      b.sym = tBlk;
      put(b);
    }
    MInst j = mP(P_J);
    j.sym = fBlk;
    put(j);
  }

  // the table holds the targets' offsets from its start
  void jumpTable(Inst* i) {
    u32 t = newV(), e = newV(), q = newV();
    MInst l = mP(P_LAB);
    l.nd = 1;
    l.r[0] = t;
    l.sym = table(i->bb);
    put(l);
    MInst ld = mR(LDR, e, t, reg(i->args[0]));
    ld.base = 1;
    ld.index = 2;
    ld.shift = 2;
    put(ld);
    put(mR(ADDR, q, t, e));
    MInst j = mP(P_JR);
    j.nu = 1;
    j.r[0] = q;
    put(j);
  }

  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 dbl = a->ty == IT_F64;
    if (floatMul(i) || mulAcc(i))
      return;
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {VADD, VSUB, VMUL, VDIV};
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(ops[(int)i->op - (int)::Op::FAdd], v(i), ra, rb);
      m.imm = dbl;
      put(m);
      break;
    }
    case ::Op::FNeg: put(mI(VNEG, v(i), reg(a), dbl)); break;
    case ::Op::FAbs: put(mI(VABS, v(i), reg(a), dbl)); break;
    case ::Op::FSqrt: put(mI(VSQRT, v(i), reg(a), dbl)); break;
    // vfma accumulates into its destination
    case ::Op::FMA: {
      u32 ra = reg(a), rb = reg(b), rc = reg(i->args[2]);
      put(mov(v(i), rc, !dbl));
      MInst m = mR(VFMA, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = v(i);
      m.imm = dbl;
      put(m);
      break;
    }
    // a < b ? a : b and a > b ? a : b: MI and GT are false when unordered
    case ::Op::FMin:
    case ::Op::FMax: {
      u32 ra = reg(a), rb = reg(b);
      MInst c = mP(VCMP);
      c.nu = 2;
      c.r[0] = ra;
      c.r[1] = rb;
      c.imm = dbl;
      put(c);
      MInst s = mR(FSEL, v(i), ra, rb);
      s.imm = (i->op == ::Op::FMin ? MI : GT) | dbl << 4;
      put(s);
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe:
      if (!folded[i->id]) {
        Cond cc = cmp(i);
        MInst s = mP(SETCC);
        s.nd = 1;
        s.r[0] = v(i);
        s.imm = cc;
        put(s);
      }
      break;
    // through a single: the integer moves in, the conversion works there
    case ::Op::IToF: {
      u32 t = newV(RC_FP);
      put(mI(VMOVSR, t, reg(a), 0));
      put(mI(VCVTFI, v(i), t, (i->ty == IT_F64) | (i->sign ? 0 : 2)));
      break;
    }
    case ::Op::FToI: {
      u32 t = newV(RC_FP);
      put(mI(VCVTIF, t, reg(a), dbl | (i->sign ? 0 : 2)));
      put(mI(VMOVRS, v(i), t, 0));
      break;
    }
    case ::Op::FConv:
      if (i->ty == a->ty)
        put(mov(v(i), reg(a), !dbl));
      else if (a->ty == IT_F16) {
        u32 t = i->ty == IT_F64 ? newV(RC_FP) : v(i);
        put(mI(VCVTSH, t, reg(a), 0));
        if (i->ty == IT_F64)
          put(mI(VCVTDS, v(i), t, 0));
      } else if (i->ty == IT_F16)
        put(mI(VCVTHS, v(i), reg(a), 0));
      else
        put(mI(i->ty == IT_F64 ? VCVTDS : VCVTSD, v(i), reg(a), 0));
      break;
    default: fatal("internal: bad float operation");
    }
  }

  // --- NEON ---
  static u32 lanes(u8 ty) {
    u32 lb = laneBytes(ty);
    return lb == 1 ? 0 : lb == 2 ? 1
                                 : 2;
  }
  // the lane size in imm; shifts: lane bits in aux, a right shift by 0 as vshl #0
  void vecPut(MInst m, const VecForm& f, Inst* i) override {
    if (f.shape != VS_SHIFT)
      m.imm = lanes(i->ty);
    else {
      m.aux = 8 * laneBytes(i->ty);
      if (!m.imm)
        m.op = NSHL;
    }
    put(m);
  }
  // the core register pair of q register x's low half
  void movrrd(u32 lo, u32 hi, u32 x) {
    MInst m = mP(VMOVRRD);
    m.nd = 2;
    m.nu = 1;
    m.r[0] = lo;
    m.r[1] = hi;
    m.r[2] = x;
    put(m);
  }
  // a not of a lane mask that only VAll or VFirst takes: its zero lanes are
  // the mask's set ones
  bool notMask(Inst* x) {
    if (x->op != ::Op::Not || !isVecTy(x->ty) || x->args[0]->op != ::Op::Eq || realUsers(x) != 1)
      return false;
    Inst* u = realUser(x);
    return (u->op == ::Op::VAll || u->op == ::Op::VFirst) && u->bb == x->bb;
  }
  u32 invReg(Inst* x) { return invMask.n && invMask[x->id] == 2 && x->op == ::Op::LtS ? reg(x->args[1]) : reg(x); }
  // the lane masks of x's zero lanes
  u32 zeroLanes(Inst* x) {
    if (notMask(x))
      return reg(x->args[0]);
    if (invMask.n && invMask[x->id]) {
      if (invMask[x->id] == 1)
        return reg(x);
      u32 z = newV(RC_VEC);
      put(mI(NCLTZ, z, invReg(x), lanes(x->ty)));
      return z;
    }
    u32 z = newV(RC_VEC);
    put(mI(NCEQZ, z, reg(x), lanes(x->ty)));
    return z;
  }
  // VAll: no zero lane, EQ when the words of the zero lanes' masks or to 0
  Cond allLanes(Inst* c) {
    u32 z = zeroLanes(c->args[0]), h = newV(RC_VEC), lo = newV(), hi = newV(), o = newV();
    put(mI(NFOLD, h, z, 0));
    movrrd(lo, hi, h);
    put(mR(ORRR, o, lo, hi));
    MInst m = mP(CMPI);
    m.nu = 1;
    m.r[0] = o;
    put(m);
    return EQ;
  }
  void vinst(Inst* i) {
    if (vskip.n && vskip[i->id])
      return;
    if (vecMulAcc(i) || notMask(i))
      return;
    if (vabs.n && vabs[i->id]) {
      put(mI(NABS, v(i), reg(vabs[i->id]), lanes(i->ty)));
      return;
    }
    if (vminA.n && vminA[i->id]) {
      MInst x = mR(NMIN, v(i), reg(vminA[i->id]), reg(vminB[i->id]));
      x.imm = lanes(i->ty);
      put(x);
      return;
    }
    if (vnarrow.n && vnarrow[i->id] == 2) {
      put(mI(NMVN, v(i), reg(i->args[1]), 0));
      return;
    }
    if (wmul.n && i->op == ::Op::Mul && wmul[i->id]) {
      MInst x = mR(NMULL, v(i), reg(i->args[0]), reg(i->args[1]));
      x.imm = (lanes(i->ty) - 1) | (wmul[i->id] == 1) << 2;
      put(x);
      return;
    }
    if (wadd.n && wadd[i->id]) {
      u8 w = wadd[i->id];
      bool wide = w > 2, uns = w & 1, sub = i->op == ::Op::Sub;
      Inst *la = i->args[0], *lb = i->args[1];
      if (wide && !sub && vnarrow[la->id])
        std::swap(la, lb);
      MInst x = mR(sub ? (wide ? NSUBW : NSUBL) : (wide ? NADDW : NADDL), v(i), reg(la), reg(lb));
      x.imm = (lanes(i->ty) - 1) | uns << 2;
      put(x);
      return;
    }
    if (wshl.n && wshl[i->id]) {
      MInst x = mI(NMOVL, v(i), reg(i->args[0]), lanes(i->ty) - 1);
      x.aux = (wshl[i->id] == 2 ? 1u : 0u) | (u32)i->args[1]->imm << 1;
      put(x);
      return;
    }
    if (invMask.n && invMask[i->id] && i->op == ::Op::And) {
      put(mR(NORR, v(i), invReg(i->args[0]), invReg(i->args[1])));
      return;
    }
    if (vecForm(i))
      return;
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u8 t = i->op == ::Op::VStore ? b->ty : i->op == ::Op::VAll || i->op == ::Op::VFirst ? a->ty
                                                                                        : i->ty;
    switch (i->op) {
    case ::Op::VLoad: {
      u32 s = (u32)__builtin_ctz(i->size), L = lanes(t), end = vnarrow.n && vnarrow[i->id] ? L - 1 : L;
      u32 cur = s < end ? newV(RC_VEC) : v(i);
      MInst m = mI(NLD1, cur, reg(a), 0);
      m.aux = 16u >> (L - s);
      put(m);
      for (u32 w = s; w < end; w++) {
        u32 d = w + 1 == end ? v(i) : newV(RC_VEC);
        MInst x = mI(NMOVL, d, cur, w);
        x.aux = i->sign;
        put(x);
        cur = d;
      }
      break;
    }
    // narrower elements: vqmovun, vshrn/vrshrn, or vmovn a lane width at a time
    case ::Op::VStore: {
      Shrn sh = vshrn.n ? vshrn[b->id] : Shrn{};
      Inst* qm = vqmovun.n ? vqmovun[b->id] : nullptr;
      u32 ra = reg(a), rv = qm ? reg(qm) : sh.shift ? reg(sh.src)
                                                    : reg(b);
      u32 s = (u32)__builtin_ctz(i->size), L = lanes(t);
      for (u32 w = L; w > s; w--) {
        u32 d = newV(RC_VEC);
        if (w == L && qm) {
          put(mI(NQMOVUN, d, rv, w - 1));
        } else if (w == L && sh.shift) {
          MInst x = mI(NSHRN, d, rv, sh.shift);
          x.aux = (4u << L) | (u32)sh.round << 6;
          put(x);
        } else {
          put(mI(NMOVN, d, rv, w - 1));
        }
        rv = d;
      }
      MInst m = mS(NST1, ra, rv, 0);
      m.aux = 16u >> (L - s);
      put(m);
      break;
    }
    // -1 < b (inverted for VAll/VFirst) or a < 0 as vclt #0; a < b as b > a
    case ::Op::LtS: {
      if (invMask.n && invMask[i->id]) {
        if (invMask[i->id] == 1)
          put(mI(NCLTZ, v(i), reg(b), lanes(t)));
        break;
      }
      if (b->op == ::Op::VSplat && isC(b->args[0]) && !b->args[0]->imm) {
        put(mI(NCLTZ, v(i), reg(a), lanes(t)));
        break;
      }
      MInst m = mR(NCGT, v(i), reg(b), reg(a));
      m.imm = lanes(t);
      put(m);
      break;
    }
    // a float from the low half of its d register
    case ::Op::VSplat:
      put(mI(isVecFloat(t) ? NDUPS : NDUP, v(i), reg(a), vnarrow.n && vnarrow[i->id] ? lanes(t) - 1 : lanes(t)));
      break;
    case ::Op::VAll:
      if (!folded[i->id]) {
        Cond cc = allLanes(i);
        MInst s = mP(SETCC);
        s.nd = 1;
        s.r[0] = v(i);
        s.imm = cc;
        put(s);
      }
      break;
    // the zero lanes' masks narrowed to 4 bits per byte, their lowest set
    // bit (rbit, clz of each word) over 4 bits per lane byte
    case ::Op::VFirst: {
      u32 z = zeroLanes(a), n = newV(RC_VEC), lo = newV(), hi = newV(), rl = newV(), cl = newV(), rh = newV(), ch = newV();
      u32 c = newV(), s = newV();
      MInst sh = mI(NSHRN, n, z, 4);
      sh.aux = 8;
      put(sh);
      movrrd(lo, hi, n);
      put(mI(RBIT, rl, lo, 0));
      put(mI(CLZ, cl, rl, 0));
      put(mI(RBIT, rh, hi, 0));
      put(mI(CLZ, ch, rh, 0));
      put(mI(ADDI, c, ch, 32));
      MInst m = mP(CMPI);
      m.nu = 1;
      m.r[0] = lo;
      put(m);
      MInst sel = mR(SEL, s, c, cl);
      sel.imm = EQ;
      put(sel);
      put(mI(LSRI, v(i), s, 2 + lanes(t)));
      break;
    }
    // vshl, then shift right and insert the high bits
    case ::Op::RotL:
    case ::Op::RotR: {
      u32 bits = 8 * laneBytes(t), l = (u32)b->imm & (bits - 1);
      if (i->op == ::Op::RotR)
        l = (bits - l) & (bits - 1);
      u32 ra = reg(a);
      MInst s = mI(NSHL, v(i), ra, l);
      s.aux = bits;
      put(s);
      MInst r = mR(NSRI, v(i), v(i), ra);
      r.imm = bits - l;
      r.aux = bits;
      put(r);
      break;
    }
    default: fatal("internal: no NEON form of vector '%s'", opName(i->op));
    }
  }

  // bfi of y's low bits, a field of y elsewhere extracted first (ubfx); a
  // constant one only where orr takes no immediate of it
  bool hasInsert() override { return !(T.ext & EXT_V6); }
  bool insertOk(const Insert& r) override { return !(T.ext & EXT_V6) && (r.y || armImm((u32)r.k << r.lsb) < 0); }
  void insert(Inst* i, const Insert& r) {
    u32 s = r.y ? reg(r.y) : newV();
    if (!r.y)
      li(s, r.k);
    if (r.off) {
      u32 t = newV();
      put(mI(UBFX, t, s, r.width | r.off << 8));
      s = t;
    }
    put(mov(v(i), reg(r.x), false));
    put(mR(BFI, v(i), v(i), s));
    cb->insts.back().imm = r.width | r.lsb << 8;
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VStore || i->op == ::Op::VAll || i->op == ::Op::VFirst) {
      vinst(i);
      return;
    }
    Inst *a = i->args.n > 0 ? i->args[0] : nullptr, *x;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 lsb, w;
    bool sgn;
    if (!(T.ext & EXT_V6) && bitField(i, 32, x, lsb, w, sgn)) {
      put(mI(sgn ? SBFX : UBFX, v(i), reg(x), w | lsb << 8));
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
        put(mov(v(i), argReg(l), i->ty != IT_F64));
        break;
      }
      MInst m = mI(stackOp(i->ty, true), v(i), SP, l.off);
      m.flags = MF_INARG;
      put(m);
      break;
    }
    case ::Op::CallRes: put(mov(v(i), argReg(callSig(i->args[0]).rets[(u32)i->imm]), i->ty != IT_F64)); break;
    case ::Op::Sp: put(mov(v(i), SP, false)); break;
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
        put(mI(VMOVSR, v(i), reg(a), 0));
      else if (a->ty == IT_F16) {
        u32 t = newV();
        put(mI(VMOVRS, t, reg(a), 0));
        put(mI(UXTH, v(i), t, 0));
      } else
        put(mI(VMOVRS, v(i), reg(a), 0));
      break;
    case ::Op::Add:
      if (carryUser(i)) {
        carry(ADDSR, ADDSI, i, a, b);
        break;
      }
      if (mulAdd(i))
        break;
      if (isC(a))
        std::swap(a, b);
      if (isC(b) && armImm((u32)b->imm) < 0 && armImm((u32)-b->imm) >= 0)
        put(mI(SUBI, v(i), reg(a), (u32)-b->imm));
      else
        comm(ADDR, ADDI, i, a, b);
      break;
    case ::Op::Sub:
      if (carryUser(i)) {
        carry(SUBSR, SUBSI, i, a, b);
        break;
      }
      if (mulAdd(i))
        break;
      if (isC(b) && armImm((u32)b->imm) < 0 && armImm((u32)-b->imm) >= 0)
        put(mI(ADDI, v(i), reg(a), (u32)-b->imm));
      else if ((isC(a) && armImm((u32)a->imm) >= 0) || (!isC(b) && !shifted(b, i) && shifted(a, i)))
        alu(RSBR, RSBI, i, b, a);
      else
        alu(SUBR, SUBI, i, a, b);
      break;
    case ::Op::AddC: carry(ADCR, ADCI, i, a, b); break;
    case ::Op::SubC: carry(SBCR, SBCI, i, a, b); break;
    case ::Op::Mul: {
      if (fusedMul(i))
        break;  // in the sum's mla or mls
      if (isC(a))
        std::swap(a, b);
      u32 c = isC(b) ? (u32)b->imm : 0;
      // 2^k, 2^k + 1, 2^k - 1: a shift, or a sum with the shifted operand
      if (c > 1 && !(c & (c - 1))) {
        u32 s = 0;
        while ((1u << s) != c)
          s++;
        put(mI(LSLI, v(i), reg(a), s));
        break;
      }
      if (c > 2 && !((c - 1) & (c - 2))) {
        u32 s = 0, ra = reg(a);
        while ((1u << s) != c - 1)
          s++;
        MInst m = mR(ADDR, v(i), ra, ra);
        m.imm = LSL | s << 2;
        put(m);
        break;
      }
      if (c == ~0u) {
        put(mI(RSBI, v(i), reg(a), 0));
        break;
      }
      if (c > 2 && !((c + 1) & c)) {
        u32 s = 0, ra = reg(a);
        while ((1u << s) != c + 1)
          s++;
        MInst m = mR(RSBR, v(i), ra, ra);
        m.imm = LSL | s << 2;
        put(m);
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
    case ::Op::DivS:
    case ::Op::DivU: {
      u32 ra = reg(a), rb = reg(b);
      put(mR(i->op == ::Op::DivS ? SDIV : UDIV, v(i), ra, rb));
      break;
    }
    case ::Op::RemS:
    case ::Op::RemU: {
      u32 ra = reg(a), rb = reg(b), q = newV();
      put(mR(i->op == ::Op::RemS ? SDIV : UDIV, q, ra, rb));
      MInst m = mR(MLS, v(i), q, rb);
      m.nu = 3;
      m.r[3] = ra;
      put(m);
      break;
    }
    case ::Op::And: {
      if (folded[i->id])
        break;
      if (isC(a))
        std::swap(a, b);
      u32 c = isC(b) ? (u32)b->imm : 0;
      if (isC(b) && armImm(c) < 0 && armImm(~c) >= 0) {
        put(mI(BICI, v(i), reg(a), ~c));
        break;
      }
      if (isC(b) && c == 0xff) {
        put(mI(UXTB, v(i), reg(a), 0));
        break;
      }
      if (isC(b) && c == 0xffff) {
        put(mI(UXTH, v(i), reg(a), 0));
        break;
      }
      if (!(T.ext & EXT_V6) && isC(b) && armImm(c) < 0 && c && !(c & (c + 1))) {
        u32 w = 0;
        while (w < 32 && (c >> w & 1))
          w++;
        put(mI(UBFX, v(i), reg(a), w));
        break;
      }
      // a field of zeros no immediate takes: bfc
      if (u32 f = ~c, l = f ? __builtin_ctz(f) : 0; !(T.ext & EXT_V6) && isC(b) && armImm(c) < 0 && f && !((f >> l) & ((f >> l) + 1))) {
        put(mov(v(i), reg(a), false));
        put(mI(BFC, v(i), v(i), (32 - __builtin_clz(f) - l) | l << 8));
        break;
      }
      // a & ~b: bic
      Inst* n = nullptr;
      if (b->op == ::Op::Not && realUsers(b) == 1)
        n = b;
      else if (a->op == ::Op::Not && realUsers(a) == 1) {
        n = a;
        a = b;
      }
      if (n) {
        u32 ra = reg(a), rn = reg(n->args[0]);
        put(mR(BICR, v(i), ra, rn));
        break;
      }
      comm(ANDR, ANDI, i, a, b);
      break;
    }
    case ::Op::Or:
      if (!folded[i->id])
        comm(ORRR, ORRI, i, a, b);
      break;
    case ::Op::Xor: comm(EORR, EORI, i, a, b); break;
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      int k = (int)i->op - (int)::Op::Shl;
      if (isC(b)) {
        u32 s = (u32)b->imm & 31;
        if (!s)
          put(mI(P_MV, v(i), reg(a), 0));
        else
          put(mI((u16)(LSLI + k), v(i), reg(a), s));
      } else {
        u32 ra = reg(a), rb = count(b);
        put(mR((u16)(LSLR + k), v(i), ra, rb));
      }
      break;
    }
    // ror by the low byte of a count rotates by it modulo 32; a left
    // rotate is a right one by the negated count
    case ::Op::RotL:
    case ::Op::RotR: {
      if (isC(b)) {
        u32 s = (u32)b->imm & 31;
        if (i->op == ::Op::RotL)
          s = (32 - s) & 31;
        if (!s)
          put(mI(P_MV, v(i), reg(a), 0));
        else
          put(mI(RORI, v(i), reg(a), s));
      } else {
        u32 ra = reg(a), rb = reg(b);
        if (i->op == ::Op::RotL) {
          u32 t = newV();
          put(mI(RSBI, t, rb, 0));
          rb = t;
        }
        put(mR(RORR, v(i), ra, rb));
      }
      break;
    }
    case ::Op::Neg: put(mI(RSBI, v(i), reg(a), 0)); break;
    case ::Op::Not: put(mI(MVNR, v(i), reg(a), 0)); break;
    case ::Op::Bswap:
      if (i->imm == 16) {
        u32 t = newV();
        put(mI(REV, t, reg(a), 0));
        put(mI(LSRI, v(i), t, 16));
      } else
        put(mI(REV, v(i), reg(a), 0));
      break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id]) {
        Cond cc = cmp(i);
        MInst s = mP(SETCC);
        s.nd = 1;
        s.r[0] = v(i);
        s.imm = cc;
        put(s);
      }
      break;
    // conditional moves after the condition's compare
    case ::Op::Select: {
      u32 rx = reg(b), ry = reg(i->args[2]);
      Cond cc = test(a);
      MInst m = mR(SEL, v(i), rx, ry);
      m.imm = cc;
      put(m);
      break;
    }
    case ::Op::SExt:
    case ::Op::ZExt: {
      bool s = i->op == ::Op::SExt;
      u32 w = (u32)i->imm;
      if (w >= 32)
        put(mI(P_MV, v(i), reg(a), 0));
      else if (w == 8)
        put(mI(s ? SXTB : UXTB, v(i), reg(a), 0));
      else if (w == 16)
        put(mI(s ? SXTH : UXTH, v(i), reg(a), 0));
      else if (T.ext & EXT_V6) {
        u32 t = newV();
        put(mI(LSLI, t, reg(a), 32 - w));
        put(mI(s ? ASRI : LSRI, v(i), t, 32 - w));
      } else
        put(mI(s ? SBFX : UBFX, v(i), reg(a), w));
      break;
    }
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
    case ::Op::JumpTable: jumpTable(i); break;
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        const ArgLoc& l = f.abi.rets[k];
        copyTo(argReg(l), i->args[k]);
        r.aux |= argBit(l);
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
        e.aux |= argBit(l);
    put(e);
  }
};

void ARM32::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  Sel s(m, f, mf, *this);
  s.run();
}

}  // namespace arm32
