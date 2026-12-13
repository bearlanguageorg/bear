// rivr - AArch64 instruction selection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "arm.h"
#include "codegen/isel.h"

namespace arm {

void li(Vec<MInst>& out, u32 rd, i64 v) {
  // a bitmask immediate in one orr from xzr where movz and movk take more
  u32 n = 0;
  liGen((u64)v, [&](u16, u32, u32) { n++; });
  i32 e = n > 1 ? logImm((u64)v, false) : -1;
  if (e >= 0) {
    MInst m;
    m.op = ORRI;
    m.nd = 1;
    m.r[0] = rd;
    m.imm = e;
    out.push(m);
    return;
  }
  liGen((u64)v, [&](u16 op, u32 imm, u32 hw) {
    MInst m;
    m.op = op;
    m.nd = 1;
    m.r[0] = rd;
    m.imm = imm | hw << 16;
    if (op == MOVK) {
      m.nu = 1;
      m.r[1] = rd;
    }
    out.push(m);
  });
}

static bool addImm(i64 v) {
  if (v == INT64_MIN)
    return false;
  u64 a = v < 0 ? (u64)(-v) : (u64)v;
  return a < 4096 || (!(a & 0xfff) && (a >> 12) < 4096);
}

// lane sizes from vecPut; SVE multiplies and divides under p0 (movprfx)
static const VecForm neonForms[] = {
    {::Op::Add, VL_INT, VS_BIN, VADD},
    {::Op::UAddSat, VL_INT, VS_BIN, VUQADD},
    {::Op::Abs, VL_INT, VS_UN, VABS},
    {::Op::SMin, VL_8 | VL_16 | VL_32, VS_BIN, VSMIN},
    {::Op::SMax, VL_8 | VL_16 | VL_32, VS_BIN, VSMAX},
    {::Op::UMin, VL_8 | VL_16 | VL_32, VS_BIN, VUMIN},
    {::Op::UMax, VL_8 | VL_16 | VL_32, VS_BIN, VUMAX},
    {::Op::Sub, VL_INT, VS_BIN, VSUB},
    {::Op::Mul, VL_8 | VL_16 | VL_32, VS_BIN, VMUL},
    {::Op::And, VL_INT | VL_FLOAT | VL_F16, VS_BIN, VAND},
    {::Op::Or, VL_INT | VL_FLOAT | VL_F16, VS_BIN, VORR},
    {::Op::Xor, VL_INT | VL_FLOAT | VL_F16, VS_BIN, VEOR},
    {::Op::FAdd, VL_FLOAT | VL_F16, VS_BIN, VFADD},
    {::Op::FSub, VL_FLOAT | VL_F16, VS_BIN, VFSUB},
    {::Op::FMul, VL_FLOAT | VL_F16, VS_BIN, VFMUL},
    {::Op::FDiv, VL_FLOAT | VL_F16, VS_BIN, VFDIV},
    {::Op::FMax, VL_FLOAT | VL_F16, VS_BIN, VFMAX},
    {::Op::FMin, VL_FLOAT | VL_F16, VS_BIN, VFMIN},
    {::Op::Not, VL_INT | VL_FLOAT | VL_F16, VS_UN, VNOT},
    {::Op::Neg, VL_INT, VS_UN, VNEG},
    {::Op::FNeg, VL_FLOAT | VL_F16, VS_UN, VFNEG},
    {::Op::FAbs, VL_FLOAT | VL_F16, VS_UN, VFABS},
    {::Op::FSqrt, VL_FLOAT | VL_F16, VS_UN, VFSQRT},
    {::Op::FToI, VL_32, VS_UN, VFCVTZS},
    {::Op::Shl, VL_INT, VS_SHIFT, VSHL},
    {::Op::ShrL, VL_INT, VS_SHIFT, VUSHR},
    {::Op::ShrA, VL_INT, VS_SHIFT, VSSHR},
};
static const VecForm sveForms[] = {
    {::Op::Add, VL_INT, VS_BIN, ZADD},
    {::Op::UAddSat, VL_INT, VS_BIN, ZUQADD},
    {::Op::Abs, VL_INT, VS_UN, ZABS},
    {::Op::Sub, VL_INT, VS_BIN, ZSUB},
    {::Op::And, VL_INT, VS_BIN, ZAND},
    {::Op::Or, VL_INT, VS_BIN, ZORR},
    {::Op::Xor, VL_INT, VS_BIN, ZEOR},
    {::Op::FAdd, VL_FLOAT | VL_F16, VS_BIN, ZFADD},
    {::Op::FSub, VL_FLOAT | VL_F16, VS_BIN, ZFSUB},
    {::Op::FMul, VL_FLOAT | VL_F16, VS_BIN, ZFMUL},
    {::Op::Not, VL_INT, VS_UN, ZNOT},
    {::Op::Neg, VL_INT, VS_UN, ZNEG},
    {::Op::FNeg, VL_FLOAT | VL_F16, VS_UN, ZFNEG},
    {::Op::FAbs, VL_FLOAT | VL_F16, VS_UN, ZFABS},
    {::Op::Shl, VL_INT, VS_SHIFT, ZLSL},
    {::Op::ShrL, VL_INT, VS_SHIFT, ZLSR},
    {::Op::ShrA, VL_INT, VS_SHIFT, ZASR},
};

struct Sel : ISel {
  Sel(IRModule& m, IRFunc& fn, MFunc& out, u32 ext)
      : ISel(m, fn, out), sve(ext & EXT_SVE), sve2(ext & EXT_SVE2), fhm(ext & EXT_FHM) {
    vec = sve ? sveForms : neonForms;
    nvec = sve ? countof(sveForms) : countof(neonForms);
    foldsData = true;
    findLoops();
  }

  bool sve, sve2, fhm;  // SVE instead of NEON, SVE2, FEAT_FHM
  struct Shrn {
    Inst* src = nullptr;
    u8 shift = 0, round = 0, sat = 0;
  };
  struct StoreGrp {
    Inst* first = nullptr;
    u32 regs[4] = {};
    u32 tmp[4] = {};
  };
  Vec<u8> vnarrow, wmul, wadd, vmulFused, vshrnSkip, vstoreGpos, vstoreGlen, vqSkip, vfhm;
  Vec<Inst*> vmlaMul, vqPair;
  Vec<u32> vstoreGid;
  Vec<StoreGrp> vstoreGrps;
  Vec<Shrn> vshrnInfo;

  struct XtlEntry {
    u32 src, dst;
    u8 w, sign, q;
  };
  MBlock* xtlBlock = nullptr;
  Vec<XtlEntry> xtlCache;

  // whether x (a narrow load, field, unpack, or constant splat) fits in narrow
  // width N = 8 << (L - 1) with signedness sgn (0 unsigned, 1 signed)
  static bool narrowFit(Inst* x, u32 L, bool sgn) {
    u32 N = 8u << (L - 1);
    if (x->op == ::Op::VLoad || x->op == ::Op::VField || x->op == ::Op::VUnpack) {
      u32 s = lg(x->size);
      if (s >= L)
        return false;
      return s < L - 1 ? (sgn || !x->sign) : (bool)x->sign == sgn;
    }
    if (x->op == ::Op::VSplat && isC(x->args[0])) {
      u64 mask = (1ull << (2 * N)) - 1, v = (u64)x->args[0]->imm & mask;
      if (!sgn)
        return v < (1ull << N);
      i64 sv = (i64)(v << (64 - 2 * N)) >> (64 - 2 * N);
      return sv >= -(1ll << (N - 1)) && sv < (1ll << (N - 1));
    }
    return false;
  }
  static bool isNarrowSrc(Inst* x) {
    return (x->op == ::Op::VLoad && x->imm < 2 && x->size < laneBytes(x->ty)) ||
           (x->op == ::Op::VField && x->size < laneBytes(x->ty)) ||
           (x->op == ::Op::VUnpack && x->size < laneBytes(x->ty));
  }
  static u32 narrowQ(Inst* x) { return x->op == ::Op::VUnpack ? (u32)x->imm & 1u : 0u; }
  static bool isSplatConst(Inst* x, u32 bits, u64 want) {
    if (x->op != ::Op::VSplat || !isC(x->args[0]))
      return false;
    u64 mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    return ((u64)x->args[0]->imm & mask) == (want & mask);
  }
  void analyzeNeon() {
    vnarrow.resize(f.nextId);
    wmul.resize(f.nextId);
    wadd.resize(f.nextId);
    vmulFused.resize(f.nextId);
    vshrnSkip.resize(f.nextId);
    vmlaMul.resize(f.nextId);
    vstoreGid.resize(f.nextId);
    vstoreGpos.resize(f.nextId);
    vstoreGlen.resize(f.nextId);
    vqSkip.resize(f.nextId);
    vfhm.resize(f.nextId);
    vqPair.resize(f.nextId);
    vshrnInfo.resize(f.nextId);
    // 1. shrn / rshrn / uqxtn: right shift or unsigned clamp feeding a truncating vector store
    for (Block* b : f.blocks)
      for (Inst* st : b->insts) {
        if (st->dead || st->op != ::Op::VStore)
          continue;
        u32 n = st->imm >= 2 ? (u32)st->imm : 1;
        for (u32 k = 0; k < n; k++) {
          Inst* val = st->args[1 + k];
          if (isVecFloat(val->ty) || st->size >= laneBytes(val->ty))
            continue;
          u32 L = lg(laneBytes(val->ty)), nb = 4u << L;
          if (val->op == ::Op::UMin && val->bb == b && realUsers(val) == 1) {
            u64 lim = (1ull << (8 * st->size)) - 1;
            for (u32 j = 0; j < 2; j++)
              if (isSplatConst(val->args[j], 8 * laneBytes(val->ty), lim)) {
                vshrnSkip[val->id] = 1;
                vshrnInfo[val->id] = Shrn{val->args[1 - j], 0, 0, 1};
                break;
              }
            continue;
          }
          if ((val->op != ::Op::ShrL && val->op != ::Op::ShrA) || val->bb != b || realUsers(val) != 1 || !isC(val->args[1]))
            continue;
          i64 sh = val->args[1]->imm;
          if (sh < 1 || sh > (i64)nb)
            continue;
          Inst* src = val->args[0];
          u8 rnd = 0;
          if (src->op == ::Op::Add && src->bb == b && realUsers(src) == 1) {
            u64 half = 1ull << (sh - 1);
            for (u32 j = 0; j < 2; j++)
              if (isSplatConst(src->args[j], 2 * nb, half)) {
                vshrnSkip[src->id] = 1;
                src = src->args[1 - j];
                rnd = 1;
                break;
              }
          }
          vshrnSkip[val->id] = 1;
          vshrnInfo[val->id] = Shrn{src, (u8)sh, rnd, 0};
        }
      }
    // skip splats whose only real users were absorbed into rshrn / uqxtn
    // (the rounding and clamp constants, not a splat that is narrowed itself)
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || i->op != ::Op::VSplat || !realUsers(i))
          continue;
        bool all = true;
        for (Inst* u : i->users) {
          if (u->op == ::Op::DbgValue)
            continue;
          all &= vshrnSkip[u->id] && vshrnInfo[u->id].src != i;
          for (Inst* w : u->users)
            all &= vshrnInfo[w->id].src != i;
        }
        if (all)
          vshrnSkip[i->id] = 1;
      }
    // 2. widening multiplies (umull / smull) on v16/v32 and widening add/sub
    // (uaddl/saddl/usubl/ssubl/uaddw/saddw/usubw/ssubw) on v16/v32/v64
    for (Block* b : f.blocks)
      for (Inst* i : b->insts) {
        if (i->dead || !isVecTy(i->ty) || isVecFloat(i->ty) || laneBytes(i->ty) < 2)
          continue;
        bool ns = isNarrowSrc(i);
        if (!ns && !(i->op == ::Op::VSplat && isC(i->args[0])))
          continue;
        if (!realUsers(i))
          continue;
        bool ok = true;
        for (Inst* u : i->users) {
          if (u->op == ::Op::DbgValue)
            continue;
          bool mulOk = u->op == ::Op::Mul && u->ty == i->ty && (i->ty == IT_V16 || i->ty == IT_V32);
          bool addOk = ns && (u->op == ::Op::Add || u->op == ::Op::Sub) && u->ty == i->ty && !vshrnSkip[u->id];
          if (!mulOk && !addOk)
            ok = false;
        }
        if (ok)
          vnarrow[i->id] = 1;
      }
    for (Block* b : f.blocks)
      for (Inst* m : b->insts) {
        if (m->dead || m->op != ::Op::Mul || (m->ty != IT_V16 && m->ty != IT_V32))
          continue;
        Inst *a = m->args[0], *c = m->args[1];
        if (!vnarrow[a->id] || !vnarrow[c->id] || (!isNarrowSrc(a) && !isNarrowSrc(c)))
          continue;
        if (isNarrowSrc(a) && isNarrowSrc(c) && narrowQ(a) != narrowQ(c))
          continue;
        u32 L = lg(laneBytes(m->ty)), q = isNarrowSrc(a) ? narrowQ(a) : narrowQ(c);
        if (narrowFit(a, L, false) && narrowFit(c, L, false))
          wmul[m->id] = (u8)(1 | q << 2);
        else if (narrowFit(a, L, true) && narrowFit(c, L, true))
          wmul[m->id] = (u8)(2 | q << 2);
      }
    // 3. integer mla / mls (and umlal / smlal / umlsl / smlsl) on v8, v16, v32
    for (Block* b : f.blocks)
      for (Inst* s : b->insts) {
        if (s->dead || vshrnSkip[s->id] || (s->op != ::Op::Add && s->op != ::Op::Sub))
          continue;
        if (!isVecTy(s->ty) || isVecFloat(s->ty) || laneBytes(s->ty) > 4)
          continue;
        Inst* pick = nullptr;
        for (u32 k = s->op == ::Op::Sub ? 1 : 0; k < 2; k++) {
          Inst* m = s->args[k];
          if (m->op != ::Op::Mul || m->ty != s->ty || m->bb != b || realUsers(m) != 1 || vmulFused[m->id])
            continue;
          if (!pick || (wmul[m->id] && !wmul[pick->id]))
            pick = m;
        }
        if (pick) {
          vmulFused[pick->id] = 1;
          vmlaMul[s->id] = pick;
        }
      }
    auto pickWadd = [&](Inst* s) -> u8 {
      Inst *a = s->args[0], *c = s->args[1];
      u32 L = lg(laneBytes(s->ty));
      bool na = isNarrowSrc(a) && vnarrow[a->id], nc = isNarrowSrc(c) && vnarrow[c->id];
      if (na && nc && narrowQ(a) == narrowQ(c)) {
        if (narrowFit(a, L, false) && narrowFit(c, L, false))
          return (u8)(1 | 4 | narrowQ(a) << 3);
        if (narrowFit(a, L, true) && narrowFit(c, L, true))
          return (u8)(1 | narrowQ(a) << 3);
      }
      if (nc && a != c) {
        bool uns = narrowFit(c, L, false);
        if (uns || narrowFit(c, L, true))
          return (u8)(2 | (u32)uns << 2 | narrowQ(c) << 3);
      }
      if (na && a != c && s->op == ::Op::Add) {
        bool uns = narrowFit(a, L, false);
        if (uns || narrowFit(a, L, true))
          return (u8)(3 | (u32)uns << 2 | narrowQ(a) << 3);
      }
      return 0;
    };
    for (Block* b : f.blocks)
      for (Inst* s : b->insts)
        if (!s->dead && !vshrnSkip[s->id] && !vmlaMul[s->id] && (s->op == ::Op::Add || s->op == ::Op::Sub) &&
            isVecTy(s->ty) && !isVecFloat(s->ty) && laneBytes(s->ty) >= 2)
          wadd[s->id] = pickWadd(s);
    bool chg = true;
    while (chg) {
      chg = false;
      for (Block* b : f.blocks)
        for (Inst* i : b->insts) {
          if (!vnarrow[i->id])
            continue;
          bool ok = true;
          for (Inst* u : i->users) {
            if (u->op == ::Op::DbgValue)
              continue;
            if (wmul[u->id])
              continue;
            u8 wa = wadd[u->id];
            u32 kind = wa & 3;
            bool usedNarrow = kind == 1 || (kind == 2 && u->args[1] == i && u->args[0] != i) ||
                              (kind == 3 && u->args[0] == i && u->args[1] != i);
            if (!usedNarrow)
              ok = false;
          }
          if (!ok) {
            vnarrow[i->id] = 0;
            for (Inst* u : i->users) {
              if (u->op == ::Op::DbgValue)
                continue;
              wmul[u->id] = 0;
              if (wadd[u->id])
                wadd[u->id] = pickWadd(u);
            }
            chg = true;
          }
        }
    }
    // 2b. FEAT_FHM: widening f16 -> f32 FMA (fmlal / fmlal2 / fmlsl / fmlsl2)
    if (fhm) {
      auto isF16Src = [](Inst* x) {
        return x->ty == IT_VF32 && x->size == 2 &&
               (x->op == ::Op::VUnpack || (x->op == ::Op::VLoad && x->imm < 2));
      };
      auto fmaMulArg = [&](Inst* fma, u32 k) -> Inst* {
        Inst* x = fma->args[k];
        if (M.level && x->op == ::Op::FNeg && x->bb == fma->bb && realUsers(x) == 1)
          return x->args[0];
        return x;
      };
      for (Block* b : f.blocks)
        for (Inst* i : b->insts) {
          if (i->dead || i->op != ::Op::FMA || i->ty != IT_VF32)
            continue;
          Inst *fa = fmaMulArg(i, 0), *fb = fmaMulArg(i, 1);
          if (!isF16Src(fa) || !isF16Src(fb) || narrowQ(fa) != narrowQ(fb))
            continue;
          vfhm[i->id] = (u8)(1u | narrowQ(fa) << 1);
        }
      auto usedByVfhm = [&](Inst* x) {
        if (!realUsers(x))
          return false;
        for (Inst* u : x->users) {
          if (u->dead || u->op == ::Op::DbgValue)
            continue;
          if (u->op == ::Op::FMA && vfhm[u->id] && (u->args[0] == x || u->args[1] == x) && u->args[2] != x)
            continue;
          if (M.level && u->op == ::Op::FNeg && realUsers(u) == 1) {
            Inst* fma = realUser(u);
            if (fma && fma->op == ::Op::FMA && fma->bb == u->bb && vfhm[fma->id] &&
                (fma->args[0] == u || fma->args[1] == u) && fma->args[2] != u)
              continue;
          }
          return false;
        }
        return true;
      };
      bool chg2 = true;
      while (chg2) {
        chg2 = false;
        for (Block* b : f.blocks)
          for (Inst* i : b->insts) {
            if (i->dead || !vfhm[i->id])
              continue;
            Inst *fa = fmaMulArg(i, 0), *fb = fmaMulArg(i, 1);
            if (!usedByVfhm(fa) || !usedByVfhm(fb)) {
              vfhm[i->id] = 0;
              chg2 = true;
            }
          }
      }
      for (Block* b : f.blocks)
        for (Inst* i : b->insts)
          if (!i->dead && vfhm[i->id]) {
            vnarrow[fmaMulArg(i, 0)->id] = 1;
            vnarrow[fmaMulArg(i, 1)->id] = 1;
          }
    }
    // 4. combine adjacent narrowing stores (2-way 8B or 4-way 4B) into 16B str q or st2-4.16b/8h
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
      u32 size, n, L, want;
      Inst* st[4];
      u8 cnt;
    };
    for (Block* b : f.blocks) {
      Vec<Open> open;
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (i->op == ::Op::VStore) {
          u32 n = i->imm >= 2 ? (u32)i->imm : 1;
          u32 L = lg(laneBytes(i->args[1]->ty)), s = lg(i->size);
          if (L == s + 1 || L == s + 2) {
            u32 want = L == s + 1 ? 2u : 4u, step = (16u / want) * n;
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
              bool ok = o.size == i->size && o.n == n && o.L == L && o.st[0]->args[1]->ty == i->args[1]->ty &&
                        off == o.off0 + (i64)o.cnt * (i64)step;
              if (ok && want == 4)
                for (u32 f0 = 0; f0 < n; f0++)
                  if (vshrnInfo[i->args[1 + f0]->id].sat != vshrnInfo[o.st[0]->args[1 + f0]->id].sat)
                    ok = false;
              if (ok) {
                o.st[o.cnt++] = i;
                if (o.cnt == o.want) {
                  u32 gid = vstoreGrps.n + 1;
                  vstoreGrps.push(StoreGrp{o.st[0]});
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
            if (!matched) {
              Open o{base, off, i->size, n, L, want, {i, nullptr, nullptr, nullptr}, 1};
              open.push(o);
            }
            continue;
          }
          open.clear();
        } else if (i->op == ::Op::VLoad) {
          i64 loff;
          Inst* lbase = splitOff(i->args[0], loff);
          u32 ln = i->imm >= 2 ? (u32)i->imm : 1;
          i64 lbytes = (i64)((16u >> (lg(laneBytes(i->ty)) - lg(i->size))) * ln);
          for (u32 k = open.n; k-- > 0;) {
            Open& o = open[k];
            i64 sbytes = (i64)((16u / o.want) * o.n * o.cnt);
            bool disj = (o.base->op == ::Op::Slot || o.base->op == ::Op::Global) &&
                        (lbase->op == ::Op::Slot || lbase->op == ::Op::Global) &&
                        (o.base->op != lbase->op || o.base->imm != lbase->imm);
            if (o.base == lbase ? (loff < o.off0 + sbytes && loff + lbytes > o.off0) : !disj)
              open[k] = open[--open.n];
          }
        } else if (i->op == ::Op::Load || i->op == ::Op::Store || i->op == ::Op::Call ||
                   i->op == ::Op::CallInd || i->op == ::Op::Syscall) {
          open.clear();
        }
      }
    }
    // 5. pair full 16-byte NEON VLoad/VStore from the same base at [off, off+16] into ldp/stp q
    struct QOpen {
      Inst *base, *inst;
      i64 off;
      bool st, noAlias;
    };
    for (Block* b : f.blocks) {
      Vec<QOpen> qopen;
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        bool isLd = i->op == ::Op::VLoad && i->imm < 2 && i->size == laneBytes(i->ty) && realUsers(i) > 0;
        bool isSt = i->op == ::Op::VStore && i->imm < 2 && i->size == laneBytes(i->args[1]->ty);
        if (isLd || isSt) {
          i64 off;
          Inst* base = splitOff(i->args[0], off);
          // invalidate open stores overlapped by this load, or open loads whose second half [off+16, off+32) is overlapped by this store
          for (u32 k = qopen.n; k-- > 0;) {
            QOpen& o = qopen[k];
            i64 lo = o.st ? o.off : o.off + 16;
            bool disj = (o.noAlias && i->ptr) ||
                        ((o.base->op == ::Op::Slot || o.base->op == ::Op::Global) &&
                         (base->op == ::Op::Slot || base->op == ::Op::Global) &&
                         (o.base->op != base->op || o.base->imm != base->imm));
            if ((o.st != isSt && (o.base == base ? (off < lo + 16 && off + 16 > lo) : !disj)) ||
                (o.st && isSt && o.base != base && !disj))
              qopen[k] = qopen[--qopen.n];
          }
          if (base->op != ::Op::Slot && base->op != ::Op::Global) {
            bool matched = false;
            for (u32 k = 0; k < qopen.n; k++) {
              QOpen& o = qopen[k];
              if (o.base == base && o.st == isSt) {
                if (off == o.off + 16 && !(o.off & 15) && o.off >= -1024 && o.off <= 1008) {
                  if (isSt) {
                    vqSkip[o.inst->id] = 1;
                    vqPair[i->id] = o.inst;
                  } else {
                    vqPair[o.inst->id] = i;
                    vqSkip[i->id] = 1;
                  }
                  qopen[k] = qopen[--qopen.n];
                  matched = true;
                } else {
                  qopen[k] = qopen[--qopen.n];
                }
                break;
              }
            }
            if (!matched && !(off & 15) && off >= -1024 && off <= 1008)
              qopen.push(QOpen{base, i, off, isSt, i->ptr});
          }
        } else if (i->op == ::Op::VLoad || i->op == ::Op::VStore || i->op == ::Op::Load || i->op == ::Op::Store ||
                   i->op == ::Op::Call || i->op == ::Op::CallInd || i->op == ::Op::Syscall) {
          qopen.clear();
        }
      }
    }
  }
  // fmsub, fnmadd, fnmsub; NEON fmls, SVE fmls, fnmla, fnmls
  u32 fmaNegs(u8 ty) override { return isVecTy(ty) && !sve ? 1 : 3; }
  bool ffr = false;  // setffr done for the first-faulting loads since the last VLen

  bool fp(u32 r) { return isVreg(r) ? mf.vregClass(r) == RC_FP : r >= V0; }
  MInst mov(u32 d, u32 s) {
    MInst m = mMV(d, s);
    if (fp(d))
      m.op = P_FMV;
    return m;
  }

  // float constants go through an integer register, or the constant pool for multi-movk f64
  void fconst(u32 d, Inst* c) {
    if (u32 k = fpImm8((u64)c->imm, c->ty)) {
      MInst m = mP(FMOVI);
      m.nd = 1;
      m.r[0] = d;
      m.imm = (k & 0xff) | ftype(c->ty) << 8;
      put(m);
      return;
    }
    if (c->ty == IT_F64 && c->imm) {
      u32 n = 0;
      liGen((u64)c->imm, [&](u16, u32, u32) { n++; });
      if (n >= 3 && logImm((u64)c->imm, false) < 0) {
        u32 sym = static_cast<ARM*>(tgt)->poolEntry(M, (u64)c->imm, 8), base = newV();
        MInst h;
        h.op = P_ADRP;
        h.nd = 1;
        h.r[0] = base;
        h.sym = sym;
        put(h);
        MInst m = mI(LDRD, d, base, 0);
        m.flags = MF_DATA;
        m.sym = sym;
        m.aux = 4;
        put(m);
        return;
      }
    }
    u32 t = XZR;
    if (c->imm) {
      t = newV();
      li(cb->insts, t, c->imm);
    }
    put(mI(FMOV_FX, d, t, ftype(c->ty)));
  }

  // P_ENTRY and P_CALL aux: bits 0-7 x0-x7, 8-15 v0-v7, 16 x8 (indirect result)
  static u32 argBit(u32 r) { return r >= V0 ? 1u << (8 + r - V0) : 1u << (r == X8 ? 16 : r - X0); }
  // arguments and results: x0-x7 (x8), v0-v7; P_RET aux bits 0-1 x, 8-11 v
  static u32 argReg(const ArgLoc& l) { return l.fp ? V0 + l.reg : X0 + l.reg; }
  static u32 retBit(const ArgLoc& l) { return l.fp ? 1u << (8 + l.reg) : 1u << l.reg; }

  void fop(Inst* i) {
    Inst* a = i->args[0];
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 t = ftype(a->ty);
    switch (i->op) {
    case ::Op::FAdd:
    case ::Op::FSub:
    case ::Op::FMul:
    case ::Op::FDiv: {
      static const u16 ops[] = {FADD, FSUB, FMUL, FDIV};
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(ops[(int)i->op - (int)::Op::FAdd], v(i), ra, rb);
      m.imm = t;
      put(m);
      break;
    }
    case ::Op::FNeg: put(mI(FNEG, v(i), reg(a), t)); break;
    case ::Op::FSqrt: put(mI(FSQRT, v(i), reg(a), t)); break;
    case ::Op::FAbs: put(mI(FABS, v(i), reg(a), t)); break;
    // frintz, frintm, frintp, frinta, frintn (Arm ARM C7.2)
    case ::Op::FRound: {
      static const u8 op[] = {11, 10, 9, 12, 8};
      put(mI(FRINT, v(i), reg(a), t | op[i->imm] << 4));
      break;
    }
    // fcmp and fcsel: MI and GT are false for unordered operands, as a < b and a > b
    case ::Op::FMin:
    case ::Op::FMax: {
      u32 ra = reg(a), rb = reg(b);
      MInst c = mP(FCMP);
      c.nu = 2;
      c.r[0] = ra;
      c.r[1] = rb;
      c.imm = t;
      put(c);
      MInst s = mR(FCSEL, v(i), ra, rb);
      s.imm = t | (u32)(i->op == ::Op::FMin ? MI : GT) << 4;
      put(s);
      break;
    }
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      MInst m = mR(FMADD, v(i), ra, rb);
      m.nu = 3;
      m.r[3] = rc;
      m.imm = t | neg << 4;
      put(m);
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      u8 cc = fcmp(i);
      MInst s = mP(CSET);
      s.nd = 1;
      s.r[0] = v(i);
      s.imm = cc;
      put(s);
      break;
    }
    case ::Op::IToF: put(mI(i->sign ? SCVTF : UCVTF, v(i), reg(a), ftype(i->ty))); break;
    case ::Op::FToI: put(mI(i->sign ? FCVTZS : FCVTZU, v(i), reg(a), t)); break;
    case ::Op::FConv: put(mI(FCVT, v(i), reg(a), ftype(i->ty) | t << 4)); break;
    default: fatal("internal: bad float operation");
    }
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
        return XZR;
      u32 t = newV();
      li(cb->insts, t, i->imm);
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

  // operand positions where encoding 31 means SP must not get XZR
  u32 regN(Inst* i) {
    u32 r = reg(i);
    if (r != XZR)
      return r;
    u32 t = newV();
    li(cb->insts, t, 0);
    return t;
  }

  void copyTo(u32 dst, Inst* a) override {
    if (isVecTy(a->ty)) {
      vmove(dst, reg(a));
      return;
    }
    if (isC(a) && isFloatTy(a->ty))
      fconst(dst, a);
    else if (isC(a))
      li(cb->insts, dst, a->imm);
    else
      put(mov(dst, reg(a)));
  }

  // only the low 32 bits of i are read: W forms of multiplications (faster)
  static bool low32(Inst* i) { return i->lowBits && i->lowBits <= 32; }
  // a signed 32-bit division's W form result (zero extended) sign extended
  // where its users read more than the low half
  void sext32(Inst* i) {
    if (i->imm == 32 && (i->op == ::Op::DivS || i->op == ::Op::RemS) && !(i->lowBits && i->lowBits <= 32))
      put(mI(SBFM, v(i), v(i), 31 << 8));
  }

  // bfi and bfxil (bfm), the W forms clearing the upper half; a field of y
  // elsewhere is extracted first (ubfx), a constant one inserted only where
  // no logical immediate takes it
  bool hasInsert() override { return true; }
  bool insertOk(const Insert& r) override {
    return (r.bits == 64 || r.up0) && (r.y || logImm((u64)r.k << r.lsb, false) < 0);
  }
  void insert(Inst* i, const Insert& r) {
    u32 s = r.y ? reg(r.y) : XZR, off = r.off, n = r.bits;
    if (!r.y && r.k) {
      s = newV();
      li(cb->insts, s, r.k);
    }
    if (off && r.lsb) {
      u32 t = newV();
      put(mI(UBFM, t, s, off | (off + r.width - 1) << 8));
      s = t;
      off = 0;
    }
    put(mov(v(i), reg(r.x)));
    MInst m = mR(BFM, v(i), v(i), s);
    m.imm = off ? off | (off + r.width - 1) << 8 : ((n - r.lsb) & (n - 1)) | (r.width - 1) << 8;
    m.aux = n == 32;
    put(m);
  }

  // W register forms clear the upper half
  ::Op ext32() override { return ::Op::ZExt; }
  bool w32(MInst& m, bool last) override {
    switch (m.op) {
    case ADD:
    case SUB:
    case AND:
    case ORR:
    case EOR:
    case ORN:
    case BIC:
      if (m.imm && ((m.imm >> 8) || (m.imm & 63) >= 32))
        return false;
      m.aux = 1;
      return true;
    case ADDLSL:
      if (m.imm >= 32)
        return false;
      m.aux = 1;
      return true;
    case MUL:
    case ADDI:
    case SUBI:
    case MADD:
    case MSUB:
    case SDIV:
    case UDIV:
    case LSLV:
    case CSEL:
    case CSINC:
    case CSINV:
    case CSNEG:
      m.aux = 1;
      return true;
    // an element of at most 32 bits (N 0): the low half's pattern
    case ANDI:
    case ORRI:
    case EORI:
      if (m.imm >> 12 & 1)
        return false;
      m.aux = 1;
      return true;
    case UBFM: {
      // lsl #s is ubfm immr = -s mod 64, imms = 63 - s
      u32 s = (64 - (u32)(m.imm & 63)) & 63;
      if ((u32)(m.imm >> 8) != 63 - s || s >= 32)
        return false;
      m.imm = ((32 - s) & 31) | (31 - s) << 8;
      m.aux = 1;
      return true;
    }
    // bfi of a field below bit 32 (immr 64 - lsb), bfxil of one
    case BFM: {
      u32 r = m.imm & 63, s = m.imm >> 8 & 63;
      if (!m.aux && (s < r ? 64 - r + s >= 32 : s >= 32))
        return false;
      if (!m.aux && s < r)
        m.imm = (r - 32) | s << 8;
      m.aux = 1;
      return true;
    }
    case P_MV: return !last;
    default: return false;
    }
  }

  // the product of a sum, difference or negation that madd or msub takes: a word
  // multiplication only it uses, in its block, not beside an immediate
  Inst* fusedProduct(Inst* s) const {
    if (s->ty != IT_W)
      return nullptr;
    if (s->op == ::Op::Neg) {
      if (fusedSelOp(s) || (s->id < folded.n && folded[s->id]))
        return nullptr;
      Inst* m = s->args[0];
      return m->op == ::Op::Mul && m->ty == IT_W && m->bb == s->bb && realUsers(m) == 1 ? m : nullptr;
    }
    if (s->op != ::Op::Add && s->op != ::Op::Sub)
      return nullptr;
    // a sum takes the product on either side, a difference as its subtrahend
    for (u32 k = s->op == ::Op::Sub ? 1 : 0; k < 2; k++) {
      Inst *m = s->args[k], *o = s->args[1 - k];
      if (m->op != ::Op::Mul || m->ty != IT_W || m->bb != s->bb || realUsers(m) != 1)
        continue;
      if (isC(o) && addImm(o->imm))
        continue;
      return m;
    }
    return nullptr;
  }
  bool fusedMul(Inst* m) {
    Inst* u = realUser(m);
    return m->op == ::Op::Mul && u && fusedProduct(u) == m;
  }
  // a logical op with a single-use Not operand -> bic / orn / eon
  Inst* fusedNot(Inst* i) {
    if (i->ty != IT_W || (i->op != ::Op::And && i->op != ::Op::Or && i->op != ::Op::Xor) ||
        (i->id < folded.n && folded[i->id]) || (i->id < insAt.n && insAt[i->id]))
      return nullptr;
    for (u32 k = 0; k < 2; k++) {
      Inst *n = i->args[k], *o = i->args[1 - k];
      if (n->op != ::Op::Not || n->ty != IT_W || n->bb != i->bb || realUsers(n) != 1 ||
          (n->id < folded.n && folded[n->id]) || isC(o))
        continue;
      return n;
    }
    return nullptr;
  }
  bool fusedNotOf(Inst* n) {
    Inst* u = realUser(n);
    return n->op == ::Op::Not && u && fusedNot(u) == n;
  }
  // shift count b without extensions/masks that keep bits 0..lg-1
  Inst* shiftCount(Inst* b, u32 bits = 64) {
    Inst* n = bits == 64 ? bitNum(b) : b;
    if (bits == 32) {
      for (;;)
        if ((n->op == ::Op::ZExt || n->op == ::Op::SExt) && (u32)n->imm >= 5)
          n = n->args[0];
        else if (n->op == ::Op::And && isC(n->args[1]) && ((u64)n->args[1]->imm & 31) == 31)
          n = n->args[0];
        else
          break;
    }
    return inReg(n) ? n : b;
  }
  // (lo >> k) | (hi << (64 - k)) -> extr d, hi, lo, #k
  bool funnelShift(Inst* s, Inst*& hi, Inst*& lo, u32& k) {
    if (s->op != ::Op::Or || s->ty != IT_W || (s->id < folded.n && folded[s->id]) || (s->id < insAt.n && insAt[s->id]))
      return false;
    Inst *a = s->args[0], *b = s->args[1];
    if (a->op == ::Op::Shl && b->op == ::Op::ShrL)
      std::swap(a, b);
    if (a->op != ::Op::ShrL || b->op != ::Op::Shl || !isC(a->args[1]) || !isC(b->args[1]))
      return false;
    u32 kr = (u32)(a->args[1]->imm & 63), kl = (u32)(b->args[1]->imm & 63);
    if (!kr || kr + kl != 64)
      return false;
    lo = a->args[0];
    hi = b->args[0];
    k = kr;
    return true;
  }
  // the shift by a constant of an add, sub, logical, neg or not op (shifted register)
  Inst* fusedShift(Inst* s) {
    if (s->ty != IT_W || (s->id < folded.n && folded[s->id]) || (s->id < insAt.n && insAt[s->id]))
      return nullptr;
    if (s->op == ::Op::Neg || s->op == ::Op::Not) {
      if (fusedSelOp(s))
        return nullptr;
      Inst* m = s->args[0];
      bool rot = m->op == ::Op::RotL || m->op == ::Op::RotR;
      if (rot) {
        if (s->op == ::Op::Neg || (m->imm != 64 && !(m->imm == 32 && low32(s))))
          return nullptr;
      } else if (m->op != ::Op::Shl && m->op != ::Op::ShrL && m->op != ::Op::ShrA)
        return nullptr;
      u32 bits = rot ? (u32)m->imm : 64u;
      if (!isC(m->args[1]) || !(m->args[1]->imm & (bits - 1)) || m->bb != s->bb || realUsers(m) != 1 ||
          (m->id < folded.n && folded[m->id]))
        return nullptr;
      return m;
    }
    if (s->op != ::Op::Add && s->op != ::Op::Sub && s->op != ::Op::And && s->op != ::Op::Or && s->op != ::Op::Xor)
      return nullptr;
    if (fusedProduct(s) || fusedNot(s) || fusedSelOp(s))
      return nullptr;
    Inst *fhi, *flo;
    u32 fk;
    if (funnelShift(s, fhi, flo, fk))
      return nullptr;
    Inst* bx;
    u32 blsb, bw;
    bool bsgn;
    if (bitField(s, 64, bx, blsb, bw, bsgn))
      return nullptr;
    for (u32 k = s->op == ::Op::Sub ? 1 : 0; k < 2; k++) {
      Inst *m = s->args[k], *o = s->args[1 - k];
      bool rot = m->op == ::Op::RotL || m->op == ::Op::RotR;
      if (rot) {
        if (s->op == ::Op::Add || s->op == ::Op::Sub ||
            (m->imm != 64 && !(m->imm == 32 && (low32(s) || s->op == ::Op::And || (o->zeroAbove && o->zeroAbove <= 32)))))
          continue;
      } else if (m->op != ::Op::Shl && m->op != ::Op::ShrL && m->op != ::Op::ShrA)
        continue;
      u32 bits = rot ? (u32)m->imm : 64u;
      if (!isC(m->args[1]) || !(m->args[1]->imm & (bits - 1)) || m->bb != s->bb ||
          (realUsers(m) != 1 && (m->op != ::Op::Shl || s->op != ::Op::Add || o == m || condUser(s))) ||
          (m->id < folded.n && folded[m->id]))
        continue;
      if (isC(o)) {
        if (s->op == ::Op::Add) {
          if (addImm(o->imm))
            continue;
        } else if (s->op != ::Op::Sub &&
                   (logImm((u64)o->imm, false) >= 0 ||
                    ((low32(s) || (s->zeroAbove && s->zeroAbove <= 32)) && logImm((u64)o->imm, true) >= 0)))
          continue;
      }
      return m;
    }
    return nullptr;
  }
  Inst* fusedCmpShift(Inst* c) {
    if (!isCmp(c->op) || c->args[0]->ty != IT_W)
      return nullptr;
    if (Inst* t = tested(c); t && t->id < folded.n && folded[t->id] == F_AND)
      return nullptr;
    if ((isC(c->args[0]) && addImm(c->args[0]->imm)) || (isC(c->args[1]) && addImm(c->args[1]->imm)))
      return nullptr;
    for (u32 k = 0; k < 2; k++) {
      Inst* m = c->args[k];
      if ((m->op != ::Op::Shl && m->op != ::Op::ShrL && m->op != ::Op::ShrA) || !isC(m->args[1]) ||
          !(m->args[1]->imm & 63) || m->bb != c->bb || realUsers(m) != 1 || (m->id < folded.n && folded[m->id]))
        continue;
      if (c->imm && !(c->imm == 32 && m->op == ::Op::Shl && (u32)(m->args[1]->imm & 63) < 32))
        continue;
      return m;
    }
    return nullptr;
  }
  bool fusedShl(Inst* m) {
    Inst* u = realUser(m);
    Inst *fhi, *flo;
    u32 fk;
    if (u && (m->op == ::Op::Shl || m->op == ::Op::ShrL) && m->bb == u->bb && realUsers(m) == 1 &&
        !(m->id < folded.n && folded[m->id]) && funnelShift(u, fhi, flo, fk))
      return true;
    // A shared index needs no register if every use takes the shifted operand.
    if (m->op == ::Op::Shl && realUsers(m) > 1) {
      for (Inst* user : m->users)
        if (user->op != ::Op::DbgValue && fusedShift(user) != m)
          return false;
      return true;
    }
    return (m->op == ::Op::Shl || m->op == ::Op::ShrL || m->op == ::Op::ShrA ||
            m->op == ::Op::RotL || m->op == ::Op::RotR) &&
           u && (fusedShift(u) == m || fusedCmpShift(u) == m);
  }
  bool fusedShrZExt(Inst* z) {
    if (z->op != ::Op::ZExt || z->imm != 32 || realUsers(z) != 1 || (z->id < folded.n && folded[z->id]))
      return false;
    Inst* s = realUser(z);
    if (!s || s->op != ::Op::ShrL || s->args[0] != z || s->bb != z->bb || !isC(s->args[1]) ||
        ((u32)s->args[1]->imm & 63) >= 32)
      return false;
    Inst* u = realUser(s);
    return u && (u->op == ::Op::And || u->op == ::Op::Or || u->op == ::Op::Xor) && low32(u) && fusedShift(u) == s;
  }
  static u16 selFoldOp(Inst* op, Inst*& src) {
    if (op->ty != IT_W)
      return 0;
    if (op->op == ::Op::Add) {
      if (isC(op->args[1]) && op->args[1]->imm == 1) {
        src = op->args[0];
        return CSINC;
      }
      if (isC(op->args[0]) && op->args[0]->imm == 1) {
        src = op->args[1];
        return CSINC;
      }
    }
    if (op->op == ::Op::Neg) {
      src = op->args[0];
      return CSNEG;
    }
    if (op->op == ::Op::Not) {
      src = op->args[0];
      return CSINV;
    }
    return 0;
  }
  u16 selFolded(Inst* u, Inst*& finst, Inst*& src, Inst*& other, bool& inv) const {
    auto ok = [&](Inst* x) {
      return x->ty == IT_W && x->bb == u->bb && x != u->args[0] && realUsers(x) == 1 &&
             !(x->id < folded.n && folded[x->id]);
    };
    Inst *b = u->args[1], *y = u->args[2];
    if (ok(b))
      if (u16 fop = selFoldOp(b, src); fop && !(src->id < folded.n && folded[src->id])) {
        finst = b;
        other = y;
        inv = true;
        return fop;
      }
    if (ok(y))
      if (u16 fop = selFoldOp(y, src); fop && !(src->id < folded.n && folded[src->id])) {
        finst = y;
        other = b;
        inv = false;
        return fop;
      }
    return 0;
  }
  bool fusedSelOp(Inst* x) const {
    if (x->ty != IT_W || (x->op != ::Op::Add && x->op != ::Op::Neg && x->op != ::Op::Not))
      return false;
    if (realUsers(x) != 1 || (x->id < folded.n && folded[x->id]))
      return false;
    Inst* u = realUser(x);
    if (!u || u->op != ::Op::Select || u->bb != x->bb || u->args[0] == x)
      return false;
    Inst *finst = nullptr, *src = nullptr, *other = nullptr;
    bool inv = false;
    return selFolded(u, finst, src, other, inv) && finst == x;
  }
  bool absorbed(Inst* x) override {
    return fusedMul(x) || fusedShl(x) || fusedNotOf(x) || fusedShrZExt(x) || fusedSelOp(x);
  }
  void addSub(Inst* d, Inst* a, Inst* b, bool sub) {
    // madd / msub: the other operand plus or minus the product
    if (Inst* m = fusedProduct(d)) {
      Inst* o = m == b ? a : b;
      u32 rn = reg(m->args[0]), rm = reg(m->args[1]), ro = reg(o);
      MInst x = mR(sub ? MSUB : MADD, v(d), rn, rm);
      x.nu = 3;
      x.aux = low32(d);
      x.r[3] = ro;
      put(x);
      return;
    }
    if (Inst* s = fusedShift(d)) {
      Inst* o = s == b ? a : b;
      u32 rn = reg(o), rm = reg(s->args[0]);
      u32 sh = s->op == ::Op::Shl ? 0u : s->op == ::Op::ShrL ? 1u
                                                             : 2u;
      MInst x = mR(!sub && !sh ? ADDLSL : sub ? SUB
                                              : ADD,
                   v(d), rn, rm);
      x.imm = (s->args[1]->imm & 63) | sh << 8;
      put(x);
      return;
    }
    if (isC(b) && addImm(b->imm)) {
      i64 c = sub ? -b->imm : b->imm;
      put(mI(c < 0 ? SUBI : ADDI, v(d), regN(a), c < 0 ? -c : c));
      return;
    }
    if (!sub && isC(a) && addImm(a->imm)) {
      put(mI(a->imm < 0 ? SUBI : ADDI, v(d), regN(b), a->imm < 0 ? -a->imm : a->imm));
      return;
    }
    u32 ra = reg(a), rb = reg(b);
    put(mR(sub ? SUB : ADD, v(d), ra, rb));
  }

  void testAnd(Inst* t, bool w) {
    Inst *x = t->args[0], *y = t->args[1];
    if (isC(x) && !isC(y))
      std::swap(x, y);
    MInst m = mP(isC(y) ? TSTI : TST);
    m.nu = 1;
    m.r[0] = reg(x);
    m.aux = w;
    if (isC(y))
      m.imm = logImm((u64)y->imm, w);
    else
      m.r[m.nu++] = reg(y);
    put(m);
  }
  static bool isFZero(Inst* x) {
    return isC(x) && isFloatTy(x->ty) && ((u64)x->imm == 0 || (u64)x->imm == (1ull << (floatBits(x->ty) - 1)));
  }
  u8 fcmp(Inst* c) {
    Inst *a = c->args[0], *b = c->args[1];
    bool swap = isFZero(a) && !isFZero(b);
    if (swap)
      std::swap(a, b);
    MInst m = mP(FCMP);
    if (isFZero(b)) {
      m.nu = 1;
      m.r[0] = reg(a);
    } else {
      m.nu = 2;
      m.r[0] = reg(a);
      m.r[1] = reg(b);
    }
    m.imm = ftype(a->ty);
    put(m);
    // MI/LS and GT/GE are false for unordered operands, NE is true
    if (c->op == ::Op::FEq)
      return EQ;
    if (c->op == ::Op::FNe)
      return NE;
    return c->op == ::Op::FLt ? (swap ? GT : MI) : (swap ? GE : LS);
  }
  // the flags of compare c (fcmp for floats), their w registers for imm 32
  // (aux 1); its condition, of the operands swapped when a constant comes
  // first; (x & y) == 0 as tst
  u8 cmp(Inst* c) {
    Inst *a = c->args[0], *b = c->args[1];
    bool w = c->imm == 32;
    if (isFCmp(c->op))
      return fcmp(c);
    u8 cc = cond(c->op);
    if (Inst* t = tested(c); t && folded[t->id] == F_AND) {
      testAnd(t, w);
      return cc;
    }
    if (isC(a) && !isC(b)) {
      std::swap(a, b);
      cc = swapped(cc);
    }
    if (isC(b) && addImm(b->imm)) {
      MInst m;
      m.op = CMPI;
      m.nu = 1;
      m.r[0] = regN(a);
      m.imm = b->imm;
      m.aux = w;
      put(m);
      return cc;
    }
    if (Inst* s = fusedCmpShift(c)) {
      if (s == a) {
        std::swap(a, b);
        cc = swapped(cc);
      }
      u32 sh = s->op == ::Op::Shl ? 0u : s->op == ::Op::ShrL ? 1u
                                                             : 2u;
      MInst m;
      m.op = CMP;
      m.nu = 2;
      m.r[0] = reg(a);
      m.r[1] = reg(s->args[0]);
      m.imm = (s->args[1]->imm & 63) | sh << 8;
      m.aux = w;
      put(m);
      return cc;
    }
    MInst m;
    m.op = CMP;
    m.nu = 2;
    m.r[0] = reg(a);
    m.r[1] = reg(b);
    m.aux = w;
    put(m);
    return cc;
  }
  // == or != 0 of a value (cbz, cbnz), one bit of a mask tested, or sign bit
  // of a < 0 / >= 0 compare (tbz, tbnz)
  bool zeroTest(Inst* c) {
    if ((c->op == ::Op::LtS && isK0(c->args[1]) && !isC(c->args[0])) ||
        (c->op == ::Op::LeS && isK0(c->args[0]) && !isC(c->args[1])))
      return true;
    if (c->op != ::Op::Eq && c->op != ::Op::Ne)
      return false;
    Inst *x = c->args[0], *z = c->args[1];
    if (isC(x))
      std::swap(x, z);
    if (!isC(z) || z->imm || isC(x))
      return false;
    Inst* a = tested(c);
    if (!a || folded[a->id] != F_AND)
      return true;
    Inst* k = isC(a->args[1]) ? a->args[1] : isC(a->args[0]) ? a->args[0]
                                                             : nullptr;
    u64 m = k ? (u64)k->imm : 0;
    return m && !(m & (m - 1)) && (c->imm != 32 || m < 1ull << 32);
  }
  static u8 swapped(u8 cc) {
    switch (cc) {
    case LT: return GT;
    case LE: return GE;
    case LO: return HI;
    case LS: return HS;
    default: return cc;
    }
  }
  static bool bitImm(i64 v, bool w) {
    return logImm((u64)v, w) >= 0;
  }

  static u8 cond(::Op op) {
    switch (op) {
    case ::Op::Eq: return EQ;
    case ::Op::Ne: return NE;
    case ::Op::LtS: return LT;
    case ::Op::LeS: return LE;
    case ::Op::LtU: return LO;
    case ::Op::LeU: return LS;
    default: fatal("internal: bad compare");
    }
  }

  // adrp and the access with :lo12:, scaled: the address aligned to the size
  // (Mach-O ARM64_RELOC_ADDEND is 24-bit signed; ELF ADRP has ±4 GiB range)
  bool dataFold(Inst* g, i64 d, u32 size) override {
    i64 lim = tgt->macho ? 1ll << 23 : 1ll << 31;
    return !curInLoop() && d >= -lim && d < lim && M.globals[(u32)g->imm].align >= size && !(d & (size - 1));
  }
  bool dataNear(i64 d, u32 size) override { return (d >= 0 && !(d & (size - 1)) && d / size < 4096) || (d >= -256 && d < 256); }

  void addrMode(Inst* a, MInst& m, u32 baseIdx, u32 size) {
    Addr r = address(a, size);
    if (r.slot >= 0) {
      m.r[baseIdx] = SP;
      m.flags = MF_FRAME;
      m.sym = (u32)r.slot;
    } else if (!r.index && r.base->op == ::Op::Global && dataFolded(r.base, r.disp, size)) {
      MInst h;
      h.op = P_ADRP;
      h.nd = 1;
      h.r[0] = m.r[baseIdx] = newV();
      h.sym = (u32)r.base->imm;
      h.imm = r.disp;
      put(h);
      m.flags = MF_DATA;
      m.sym = (u32)r.base->imm;
    } else {
      m.r[baseIdx] = regN(r.base);
    }
    m.imm = r.disp;
    if (!r.index)
      return;
    u32 opt = 0;
    Inst* idx = r.index;
    if (idx->op == ::Op::SExt && idx->imm == 32 && inReg(idx->args[0])) {
      idx = idx->args[0];
      opt = 6;  // SXTW
    } else if (idx->op == ::Op::ZExt && idx->imm == 32 && inReg(idx->args[0])) {
      idx = idx->args[0];
      opt = 2;  // UXTW
    } else if (idx->op == ::Op::And && isC(idx->args[1]) && (u64)idx->args[1]->imm == 0xffffffffull && inReg(idx->args[0])) {
      idx = idx->args[0];
      opt = 2;  // UXTW
    }
    u32 x = m.nd + m.nu++;
    m.r[x] = reg(idx);
    m.base = (u8)baseIdx;
    m.index = (u8)x;
    m.shift = (u8)(r.shift | (opt << 3));
  }

  // post-index [xn], #c (aux 1) and pre-index [xn, #c]! (aux 2)
  bool updateForm(MInst& m, Inst* i, bool store) {
    Update up = update(i);
    if (!up.u)
      return false;
    updateRegs(m, up, store);
    m.imm = up.c;
    m.aux = up.pre ? 2 : 1;
    return true;
  }

  void load(Inst* i) {
    static const u16 ops[][4] = {{LDRB, LDRH, LDRW, LDRX}, {LDRSB, LDRSH, LDRSW, LDRX}};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    u16 op = isFloatTy(i->ty) ? (u16)(i->size == 2 ? LDRHF : i->size == 4 ? LDRS
                                                                          : LDRD)
                              : ops[i->sign][k];
    MInst m = mI(op, v(i), 0, 0);
    if (!updateForm(m, i, false))
      addrMode(i->args[0], m, 1, i->size);
    put(m);
  }

  void store(Inst* i) {
    static const u16 ops[] = {STRB, STRH, STRW, STRX};
    u32 k = i->size == 1 ? 0 : i->size == 2 ? 1
                           : i->size == 4   ? 2
                                            : 3;
    bool f = isFloatTy(i->args[1]->ty);
    MInst m = mS(f ? (u16)(i->size == 2 ? STRHF : i->size == 4 ? STRS
                                                               : STRD)
                   : ops[k],
                 0, 0, 0);
    m.r[1] = reg(i->args[1]);
    if (!updateForm(m, i, true))
      addrMode(i->args[0], m, 0, i->size);
    put(m);
  }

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
        put(mS(fp(av[k]) ? STRD : STRX, SP, av[k], al[k].off));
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

  bool tailOk(Inst* i) override { return true; }
  bool tailStack() override { return true; }
  void tailCall(Inst* i) override {
    const CallSig& g = callSig(i);
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 0; k < av.n; k++)
      if (g.locs[k].stack) {
        MInst s = mS(fp(av[k]) ? STRD : STRX, SP, av[k], g.locs[k].off);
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

  void syscall(Inst* i) {
    Vec<u32> av;
    for (Inst* a : i->args)
      av.push(reg(a));
    for (u32 k = 1; k < av.n; k++)
      put(mMV(X0 + k - 1, av[k]));
    put(mMV(tgt->macho ? X16 : X8, av[0]));
    MInst c = mP(SVC);
    c.aux = av.n - 1;
    put(c);
    if (hasRealUser(i))
      put(mMV(v(i), X0));
  }

  bool foldsBranch(Inst* c) override { return isCmp(c->op) || scalarFCmp(c) || c->op == ::Op::VAll; }
  bool foldsSelect(Inst* c) override { return isCmp(c->op) || scalarFCmp(c); }
  bool scalarFCmp(Inst* c) { return isFCmp(c->op) && !isVecTy(c->args[0]->ty); }
  bool testsAnd(Inst* a) override {
    if (isC(a->args[0]) && isC(a->args[1]))
      return false;
    Inst* k = isC(a->args[1]) ? a->args[1] : isC(a->args[0]) ? a->args[0]
                                                             : nullptr;
    // either compare width: the mask's 64-bit and 32-bit encodings
    return !k || (bitImm(k->imm, false) && bitImm(k->imm, true));
  }
  void prepare(Block* b) override {
    // an And only a select or branch of b takes as its condition: tst / tbnz
    for (Inst* i : b->insts) {
      Inst* a = i->dead || (i->op != ::Op::Select && i->op != ::Op::CondBr) ? nullptr : i->args[0];
      if (a && a->op == ::Op::And && a->ty == IT_W && a->bb == b && !folded[a->id] && realUsers(a) == 1 &&
          !(isC(a->args[0]) && isC(a->args[1])) &&
          (i->op == ::Op::CondBr || (i->args[1] != a && i->args[2] != a))) {
        Inst* k = isC(a->args[1]) ? a->args[1] : isC(a->args[0]) ? a->args[0]
                                                                 : nullptr;
        if (!k || bitImm(k->imm, false))
          folded[a->id] = F_AND;
      }
    }
  }
  // x + c as cinc (csinc d, x, x, !cc), -c as csetm (csinv d, xzr, xzr, !cc),
  // x - (a <u b) as cmp + sbc (sbc d, x, xzr)
  bool hasFoldsUse() override { return true; }
  bool foldsUse(Inst* c, Inst* u) override {
    if ((!isCmp(c->op) && !scalarFCmp(c)) || u->ty != IT_W)
      return false;
    if (fusedSelOp(u))
      return false;
    if ((u->op == ::Op::Add || u->op == ::Op::Sub) && (fusedProduct(u) || fusedShift(u)))
      return false;
    if (u->op == ::Op::Sub)
      return u->args[1] == c && u->args[0] != c && c->op == ::Op::LtU && (!isC(c->args[0]) || isC(c->args[1]));
    return (u->op == ::Op::Add && u->args[0] != u->args[1]) || u->op == ::Op::Neg;
  }
  void condOp(Inst* d, Inst* x, Inst* c) {
    u32 rx = x ? reg(x) : XZR;
    u8 cc = cmp(c);
    MInst m = mR(x ? CSINC : CSINV, v(d), rx, rx);
    m.imm = cc ^ 1;
    put(m);
  }
  void condSub(Inst* d, Inst* x, Inst* c) {
    u32 rx = reg(x);
    cmp(c);
    put(mR(SBC, v(d), rx, XZR));
  }
  // SVE: an integer lane compare that only VAll and VFirst take (also
  // through a not): each compares into p1 again, no vector mask
  static bool tests(Inst* x) {
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst)
        return false;
    return true;
  }
  static bool invPhi(Inst* p) {
    if (p->op != ::Op::Phi || !p->args.n || !tests(p))
      return false;
    for (Inst* x : p->args)
      if (x->op != ::Op::Not)
        return false;
    return true;
  }
  static bool neonNotFused(Inst* x) {
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst && !invPhi(u))
        return false;
    return true;
  }
  static bool neonSignLts(Inst* x) {
    if (x->op != ::Op::LtS || !isVecTy(x->ty) || isVecFloat(x->ty))
      return false;
    u32 sz = lg(laneBytes(x->ty));
    return sz < 3 && isSplatConst(x->args[0], 8 * laneBytes(x->ty), ~0ull);
  }
  static bool signPhi(Inst* p) {
    if (p->op != ::Op::Phi || !p->args.n || !tests(p))
      return false;
    for (Inst* x : p->args) {
      if (!neonSignLts(x))
        return false;
      for (Inst* u : x->users)
        if (u != p && u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst)
          return false;
    }
    return true;
  }
  static bool neonSignFused(Inst* x) {
    for (Inst* u : x->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst && !signPhi(u))
        return false;
    return true;
  }
  bool fusedEq(Inst* e) {
    if (!sve || (e->op != ::Op::Eq && e->op != ::Op::LtS) || !isVecTy(e->ty) || isVecFloat(e->ty))
      return false;
    for (Inst* u : e->users)
      if (u->op != ::Op::DbgValue && u->op != ::Op::VAll && u->op != ::Op::VFirst && !(u->op == ::Op::Not && tests(u)))
        return false;
    return true;
  }
  // for mask x (a fused compare or its not): the compare of the lanes that
  // stop x (eq: ne/eq; lts: ge/gt with swapped operands)
  MInst stopCompare(u16 op, Inst* x) {
    bool nx = x->op == ::Op::Not;
    Inst* e = nx ? x->args[0] : x;
    MInst m = mP(op);
    m.imm = lg(laneBytes(e->ty));
    u32 ra = reg(e->args[0]), rb = reg(e->args[1]);
    if (e->op == ::Op::LtS) {
      m.aux = nx ? 3 : 2;
      m.r[m.nd] = nx ? rb : ra;
      m.r[m.nd + 1] = nx ? ra : rb;
    } else {
      m.aux = !nx;
      m.r[m.nd] = ra;
      m.r[m.nd + 1] = rb;
    }
    m.nu = 2;
    return m;
  }
  bool fusedMask(Inst* x) { return fusedEq(x->op == ::Op::Not ? x->args[0] : x); }
  void branch(Inst* t) {
    Inst* c = t->args[0];
    if (folded[c->id] && c->op == ::Op::VAll && fusedMask(c->args[0])) {
      put(stopCompare(ZTEST, c->args[0]));
      MInst b = mP(BCC);
      b.imm = EQ;
      b.sym = t->tgt[0]->id;
      put(b);
    } else if (folded[c->id] && c->op == ::Op::VAll) {
      if (sve) {
        MInst z = mP(ZALL);
        z.nu = 1;
        z.r[0] = reg(c->args[0]);
        z.imm = lg(laneBytes(c->args[0]->ty));
        put(z);
        MInst b = mP(BCC);
        b.imm = EQ;
        b.sym = t->tgt[0]->id;
        put(b);
      } else {
        Inst* a = c->args[0];
        u32 sz = lg(laneBytes(a->ty)), bits = 8 * laneBytes(a->ty);
        u32 vt = newV(RC_VEC), rt = newV();
        if (neonSignLts(a) || signPhi(a)) {
          put(vu(VUMAXV, vt, reg(neonSignLts(a) ? a->args[1] : a), sz));
          put(mI(FMOV_XF, rt, vt, 0));
          MInst b = mP(TBZ);
          b.nu = 1;
          b.r[0] = rt;
          b.imm = bits - 1;
          b.sym = t->tgt[0]->id;
          put(b);
        } else if (a->op == ::Op::Not || invPhi(a)) {
          put(vu(VUMAXV, vt, reg(a->op == ::Op::Not ? a->args[0] : a), 0));
          put(mI(FMOV_XF, rt, vt, 0));
          MInst b = mP(CBZ);
          b.nu = 1;
          b.aux = 1;
          b.r[0] = rt;
          b.sym = t->tgt[0]->id;
          put(b);
        } else {
          put(vu(VUMINV, vt, reg(a), 0));
          put(mI(FMOV_XF, rt, vt, 0));
          MInst b = mP(CBNZ);
          b.nu = 1;
          b.aux = 1;
          b.r[0] = rt;
          b.sym = t->tgt[0]->id;
          put(b);
        }
      }
    } else if (folded[c->id] && zeroTest(c)) {
      // cbz, cbnz; tbz, tbnz for one bit of a mask or sign test
      MInst b = mP(CBZ);
      b.nu = 1;
      b.aux = c->imm == 32;
      Inst* x;
      if (c->op == ::Op::LtS || c->op == ::Op::LeS) {
        bool lt = c->op == ::Op::LtS;
        b.op = lt ? TBNZ : TBZ;
        b.imm = c->imm == 32 ? 31 : 63;
        x = c->args[lt ? 0 : 1];
      } else {
        x = isC(c->args[0]) ? c->args[1] : c->args[0];
        Inst* a = tested(c);
        bool ne = c->op == ::Op::Ne;
        b.op = ne ? CBNZ : CBZ;
        if (a && folded[a->id] == F_AND) {
          Inst *y = a->args[0], *k = a->args[1];
          if (isC(y) && !isC(k))
            std::swap(y, k);
          b.op = ne ? TBNZ : TBZ;
          b.imm = __builtin_ctzll((u64)k->imm);
          x = y;
        }
      }
      b.r[0] = reg(x);
      b.sym = t->tgt[0]->id;
      put(b);
    } else if (folded[c->id] == F_AND) {
      Inst *y = c->args[0], *k = c->args[1];
      if (isC(y) && !isC(k))
        std::swap(y, k);
      u64 m = isC(k) ? (u64)k->imm : 0;
      if (m && !(m & (m - 1))) {
        MInst b = mP(TBNZ);
        b.nu = 1;
        b.r[0] = reg(y);
        b.imm = __builtin_ctzll(m);
        b.sym = t->tgt[0]->id;
        put(b);
      } else {
        testAnd(c, false);
        MInst b = mP(BCC);
        b.imm = NE;
        b.sym = t->tgt[0]->id;
        put(b);
      }
    } else if (u8 cc; flagsHold(c, cc) || folded[c->id]) {
      MInst b = mP(BCC);
      b.imm = flagsHold(c, cc) ? cc : cmp(c);
      b.sym = t->tgt[0]->id;
      put(b);
    } else {
      MInst b = mP(CBNZ);
      b.nu = 1;
      b.r[0] = reg(c);
      b.sym = t->tgt[0]->id;
      put(b);
    }
    MInst j = mP(P_J);
    j.sym = t->tgt[1]->id;
    put(j);
  }

  // --- vectors: NEON (128 bits) or SVE (scalable, predicate p0) ---
  static u32 lg(u32 bytes) { return bytes == 1 ? 0 : bytes == 2 ? 1
                                                 : bytes == 4   ? 2
                                                                : 3; }
  MInst vm(u16 op, u32 d, u32 n, u32 m, u32 size) {
    MInst x = mR(op, d, n, m);
    x.imm = size;
    return x;
  }
  MInst vu(u16 op, u32 d, u32 n, u32 size) {
    MInst x = mI(op, d, n, size);
    return x;
  }

  // an SVE access: [xn, xm, lsl #size] when the address has that form, else [xn]
  void zmem(MInst& m, Inst* a, u32 bytes, u32 baseIdx) {
    Addr r = address(a, bytes);
    if (r.base && r.index && r.shift == lg(bytes) && !r.disp) {
      m.r[baseIdx] = reg(r.base);
      u32 x = m.nd + m.nu++;
      m.r[x] = reg(r.index);
      m.base = (u8)baseIdx;
      m.index = (u8)x;
      m.shift = (u8)r.shift;
    } else {
      m.r[baseIdx] = reg(a);
    }
  }

  // NEON narrower elements: ldr b, h, s or d, then ushll/sshll #0 a lane
  // width at a time; stores shrn/rshrn or xtn a width at a time, then str
  void neonExtLoad(Inst* i, Inst* a, u32 L) {
    u32 s = lg(i->size), bytes = 16u >> (L - s), end = vnarrow.n && vnarrow[i->id] ? L - 1 : L;
    u32 cur = s == end ? v(i) : newV(RC_VEC);
    MInst m = mI(VLDN, cur, 0, 0);
    m.aux = bytes;
    addrMode(a, m, 1, bytes);
    put(m);
    if (isVecFloat(i->ty)) {
      if (s < end)
        put(mI(VFCVTL, v(i), cur, 0));
      return;
    }
    for (u32 w = s; w < end; w++) {
      u32 d = w + 1 == end ? v(i) : newV(RC_VEC);
      MInst x = mI(VXTL, d, cur, w);
      x.aux = i->sign;
      put(x);
      cur = d;
    }
  }
  u32 neonNarrowOne(Inst* val, u32 L, u32 dstFinal, bool hi) {
    bool f = isVecFloat(val->ty);
    Shrn sh = vshrnInfo.n ? vshrnInfo[val->id] : Shrn{};
    u32 rv = (sh.shift || sh.sat) ? reg(sh.src) : reg(val);
    u32 d = dstFinal ? dstFinal : newV(RC_VEC);
    if (sh.shift) {
      MInst x = hi ? mR(VSHRN, d, d, rv) : vu(VSHRN, d, rv, sh.shift);
      x.imm = sh.shift;
      x.aux = (4u << L) | (u32)sh.round << 6;
      put(x);
    } else {
      u16 op = f ? VFCVTN : sh.sat ? VUQXTN
                                   : VXTN;
      MInst x = hi ? mR(op, d, d, rv) : mI(op, d, rv, f ? 0 : (i64)(L - 1));
      x.imm = f ? 0 : (i64)(L - 1);
      put(x);
    }
    return d;
  }
  u32 neonNarrow(Inst* val, u32 L, u32 s, u32 dstFinal, bool hi = false) {
    bool f = isVecFloat(val->ty);
    Shrn sh = vshrnInfo.n ? vshrnInfo[val->id] : Shrn{};
    u32 rv = (sh.shift || sh.sat) ? reg(sh.src) : reg(val);
    for (u32 w = L; w > s; w--) {
      u32 d = w - 1 == s && dstFinal ? dstFinal : newV(RC_VEC);
      bool q = hi && w - 1 == s;
      if (w == L && sh.shift) {
        MInst x = q ? mR(VSHRN, d, d, rv) : vu(VSHRN, d, rv, sh.shift);
        x.imm = sh.shift;
        x.aux = (4u << L) | (u32)sh.round << 6;
        put(x);
      } else {
        u16 op = f ? VFCVTN : sh.sat ? VUQXTN
                                     : VXTN;
        MInst x = q ? mR(op, d, d, rv) : mI(op, d, rv, f ? 0 : (i64)(w - 1));
        x.imm = f ? 0 : (i64)(w - 1);
        put(x);
      }
      rv = d;
    }
    return rv;
  }
  void neonNarrowGrp(Inst* i) {
    u32 gid = vstoreGid[i->id] - 1, pos = vstoreGpos[i->id], len = vstoreGlen[i->id];
    StoreGrp& g = vstoreGrps[gid];
    u32 n = i->imm >= 2 ? (u32)i->imm : 1;
    u32 L = lg(laneBytes(i->args[1]->ty)), s = lg(i->size);
    for (u32 k = 0; k < n; k++) {
      Inst* val = i->args[1 + k];
      if (len == 2) {
        if (pos == 0)
          g.regs[k] = neonNarrow(val, L, s, 0);
        else
          neonNarrow(val, L, s, g.regs[k], true);
      } else {
        bool hi1 = (pos & 1) != 0, hi2 = (pos >> 1) != 0;
        if (!hi1) {
          g.tmp[k] = neonNarrowOne(val, L, 0, false);
        } else {
          neonNarrowOne(val, L, g.tmp[k], true);
          u8 sat = vshrnInfo.n ? vshrnInfo[val->id].sat : 0;
          u16 op = sat ? VUQXTN : VXTN;
          if (!hi2) {
            g.regs[k] = newV(RC_VEC);
            put(mI(op, g.regs[k], g.tmp[k], (i64)s));
          } else {
            MInst x = mR(op, g.regs[k], g.regs[k], g.tmp[k]);
            x.imm = (i64)s;
            put(x);
          }
        }
      }
    }
    if (pos + 1 < len)
      return;
    if (n == 1) {
      MInst m = mS(STRQ, 0, g.regs[0], 0);
      addrMode(g.first->args[0], m, 0, 16);
      put(m);
    } else {
      for (u32 k = 0; k < n; k++)
        vmove(V0 + 28 + k, g.regs[k]);
      MInst m = mP(VSTSEG);
      m.nu = 1;
      m.r[0] = reg(g.first->args[0]);
      m.imm = n;
      m.aux = s | 4u;
      put(m);
    }
  }
  void neonTruncStore(Inst* i, Inst* a, Inst* val, u32 L) {
    u32 s = lg(i->size), bytes = 16u >> (L - s);
    if (vstoreGid.n && vstoreGid[i->id]) {
      neonNarrowGrp(i);
      return;
    }
    u32 rv = neonNarrow(val, L, s, 0);
    MInst m = mS(VSTN, 0, rv, 0);
    m.aux = bytes;
    addrMode(a, m, 0, bytes);
    put(m);
  }
  // interleaved structures of imm fields (VLoad, VStore) in v28.. (z28..):
  // ld2-4 and st2-4 of whole vectors, NEON vectors of fields under 8 bytes
  // structure by structure; SVE fields narrower than the lanes governed by
  // p1 of the same count. Each field is extended (ushll, uunpklo) into the
  // lanes of the VField that takes it, or narrowed (xtn, uzp1) from them.
  u32 segPred(Inst* vl, u32 s, u32 L) {
    if (s == L)
      return 0;
    MInst w = mP(WHILELT);
    w.nu = 1;
    w.r[0] = reg(vl);
    w.imm = s;
    w.aux = 1;
    put(w);
    return 1;
  }
  void segAccess(Inst* i, bool st, u32 n, u32 s, u32 L) {
    Inst* a = i->args[0];
    if (sve) {
      u32 pg = segPred(i->args[st ? n + 1 : 1], s, L);
      MInst m = mP(st ? ZSTSEG : ZLDSEG);
      m.nu = 1;
      m.imm = n;
      m.aux = s | pg << 2;
      zmem(m, a, i->size, 0);
      put(m);
      return;
    }
    u32 bytes = 16u >> (L - s);
    if (bytes >= 8) {
      MInst m = mP(st ? VSTSEG : VLDSEG);
      m.nu = 1;
      m.r[0] = reg(a);
      m.imm = n;
      m.aux = s | (bytes == 16 ? 4u : 0u);
      put(m);
      return;
    }
    u32 t = newV();
    put(mMV(t, reg(a)));
    for (u32 k = 0; k < bytes >> s; k++) {
      MInst m = mI(st ? VSTSEGL : VLDSEGL, t, t, n);
      m.aux = s | k << 2;
      put(m);
    }
  }
  void segLoad(Inst* i) {
    u32 n = (u32)i->imm, s = lg(i->size), L = lg(laneBytes(i->ty));
    segAccess(i, false, n, s, L);
    for (Inst* f : i->users) {
      if (f->op != ::Op::VField)
        continue;
      u32 cur = V0 + 28 + (u32)f->imm, end = !sve && vnarrow.n && vnarrow[f->id] ? L - 1 : L;
      if (s == end) {
        vmove(v(f), cur);
        continue;
      }
      for (u32 w = s; w < end; w++) {
        u32 d = w + 1 == end ? v(f) : newV(RC_VEC);
        MInst x = sve ? mI(ZUNPK, d, cur, w + 1) : mI(VXTL, d, cur, w);
        x.aux = f->sign;
        put(x);
        cur = d;
      }
    }
  }
  void segStore(Inst* i) {
    if (!sve && vstoreGid.n && vstoreGid[i->id]) {
      neonNarrowGrp(i);
      return;
    }
    u32 n = (u32)i->imm, s = lg(i->size), L = lg(laneBytes(i->args[1]->ty));
    for (u32 k = 0; k < n; k++) {
      Inst* val = i->args[1 + k];
      if (s == L) {
        vmove(V0 + 28 + k, reg(val));
        continue;
      }
      if (!sve) {
        neonNarrow(val, L, s, V0 + 28 + k);
        continue;
      }
      u32 cur = reg(val);
      for (u32 w = L; w > s; w--) {
        u32 d = w - 1 == s ? V0 + 28 + k : newV(RC_VEC);
        put(mI(ZUZP1, d, cur, w - 1));
        cur = d;
      }
    }
    segAccess(i, true, n, s, L);
  }
  // VLoaded only taken by a VLen of the same lanes: p0 from FFR there
  static bool loadedLen(Inst* x) {
    return x->op == ::Op::VLoaded && x->users.n == 1 && x->users[0]->op == ::Op::VLen && x->users[0]->imm == x->imm &&
           x->users[0]->bb == x->bb;
  }
  // an SVE2 vector xor whose only user rotates it: one xar
  bool xarOf(Inst* x) {
    if (!sve2 || x->op != ::Op::Xor || !isVecTy(x->ty) || x->users.n != 1)
      return false;
    Inst* u = x->users[0];
    return (u->op == ::Op::RotL || u->op == ::Op::RotR) && u->args[0] == x && u->bb == x->bb;
  }
  // a vector register copy: orr of the source with itself
  void vmove(u32 d, u32 s) { put(vm(sve ? ZORR : VORR, d, s, s, 0)); }
  // the lane size in imm (NEON floats: 0 S, 1 D), lane bits of shifts in aux
  void vecPut(MInst m, const VecForm& f, Inst* i) override {
    u32 sz = lg(laneBytes(i->ty));
    if (f.shape == VS_SHIFT)
      m.aux = 8 * laneBytes(i->ty);
    else
      m.imm = isVecFloat(i->ty) && !sve ? (sz == 1 ? 3 : sz - 2) : sz;
    put(m);
  }
  void vinst(Inst* i) {
    Inst* a = i->args.n > 0 ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    // in the rotate's xar, compared again by VAll and VFirst, or fused in NEON
    if (xarOf(i) || (i->op == ::Op::Not && fusedEq(a)))
      return;
    if (!sve && i->op == ::Op::Not && neonNotFused(i)) {
      u32 ra = reg(a);
      if (!vr[i->id])
        vr[i->id] = ra;
      else if (vr[i->id] != ra)
        vmove(vr[i->id], ra);
      return;
    }
    if (!sve && neonSignLts(i) && neonSignFused(i)) {
      u32 rb = reg(b);
      if (!vr[i->id])
        vr[i->id] = rb;
      else if (vr[i->id] != rb)
        vmove(vr[i->id], rb);
      return;
    }
    if (!sve && vshrnSkip.n && (vshrnSkip[i->id] || vmulFused[i->id]))
      return;
    if (!sve && wmul.n && i->op == ::Op::Mul && wmul[i->id]) {
      u32 sz = lg(laneBytes(i->ty)), uns = (wmul[i->id] & 3) == 1 ? 1u : 0u, q = wmul[i->id] >> 2 & 1;
      put(vm(VMULL, v(i), reg(a), reg(b), (sz - 1) | uns << 2 | q << 3));
      return;
    }
    if (!sve && vmlaMul.n && vmlaMul[i->id]) {
      Inst* m = vmlaMul[i->id];
      Inst* o = m == b ? a : b;
      u32 sz = lg(laneBytes(i->ty));
      bool sub = i->op == ::Op::Sub;
      vmove(v(i), reg(o));
      u32 wm = wmul[m->id], uns = (wm & 3) == 1 ? 1u : 0u, q = wm >> 2 & 1;
      MInst x = wm ? vm(VMLAL, v(i), v(i), reg(m->args[0]), (sz - 1) | uns << 2 | (u32)sub << 3 | q << 4)
                   : vm(VMLA, v(i), v(i), reg(m->args[0]), sz | (u32)sub << 4);
      x.nu = 3;
      x.r[3] = reg(m->args[1]);
      put(x);
      return;
    }
    if (!sve && wadd.n && wadd[i->id]) {
      u8 wa = wadd[i->id];
      u32 sz = lg(laneBytes(i->ty)), kind = wa & 3, uns = wa >> 2 & 1, q = wa >> 3 & 1;
      u32 sub = i->op == ::Op::Sub ? 1u : 0u;
      u32 rn = reg(kind == 3 ? b : a), rm = reg(kind == 3 ? a : b);
      put(vm(kind == 1 ? VADDL : VADDW, v(i), rn, rm, (sz - 1) | uns << 2 | sub << 3 | q << 4));
      return;
    }
    auto shlUnpack = [&](Inst* u) -> Inst* {
      if (sve || u->op != ::Op::VUnpack || isVecFloat(u->ty) || (vnarrow.n && vnarrow[u->id]))
        return nullptr;
      Inst* sh = nullptr;
      for (Inst* x : u->users) {
        if (x->op == ::Op::DbgValue)
          continue;
        if (sh || x->op != ::Op::Shl || x->args[0] != u || x->bb != u->bb || !isC(x->args[1]))
          return nullptr;
        sh = x;
      }
      if (!sh)
        return nullptr;
      u32 s = lg(u->size), L = lg(laneBytes(u->ty));
      i64 k = sh->args[1]->imm;
      return s + 1 == L && k > 0 && k < (i64)(8u << s) ? sh : nullptr;
    };
    if (i->op == ::Op::Shl && shlUnpack(a) == i) {
      u32 s = lg(a->size), q = (u32)a->imm & 1u, k = (u32)b->imm;
      MInst x = mI(VXTL, v(i), reg(a->args[0]), s | q << 2 | k << 3);
      x.aux = a->sign;
      put(x);
      return;
    }
    if (vecForm(i))
      return;
    u8 t = i->op == ::Op::VStore ? b->ty : i->op == ::Op::VAll || i->op == ::Op::VFirst || i->op == ::Op::VRed ? a->ty
                                                                                                               : i->ty;
    u32 sz = lg(laneBytes(t)), bits = 8 * laneBytes(t);
    bool fl = isVecFloat(t);
    // NEON float size: 0 S, 1 D; SVE: the lane size
    u32 fsz = sve ? sz : sz == 1 ? 3
                                 : sz - 2;  // NEON 3: H (FP16)
    switch (i->op) {
    case ::Op::VLen: {
      // lanes of imm bytes; of the lanes first-faulting loads read: those of FFR
      sz = lg((u32)i->imm);
      ffr = false;
      // at least the 256 lanes of the largest SVE vector: all of them
      if (loadedLen(a)) {
        put(mP(ZRDFFR));
      } else if (a->op == ::Op::Const && a->imm >= 256) {
        MInst p = mP(PTRUE);
        p.imm = sz;
        put(p);
      } else {
        MInst w = mP(WHILELT);
        w.nu = 1;
        w.r[0] = reg(a);
        w.imm = sz;
        put(w);
      }
      MInst c = mP(CNTP);
      c.nd = 1;
      c.r[0] = v(i);
      c.imm = sz;
      put(c);
      break;
    }
    case ::Op::VField: break;  // by its VLoad
    case ::Op::VUnpack: {
      if (shlUnpack(i))
        break;  // fused into its Shl as ushll/sshll #k
      if (isVecFloat(i->ty)) {
        if (vnarrow.n && vnarrow[i->id]) {
          u32 cur = reg(a);
          if (!vr[i->id])
            vr[i->id] = cur;
          else if (vr[i->id] != cur)
            vmove(vr[i->id], cur);
          break;
        }
        put(mI(VFCVTL, v(i), reg(a), i->imm & 1));
        break;
      }
      u32 s = lg(i->size), end = vnarrow.n && vnarrow[i->id] ? sz - 1 : sz, part = (u32)i->imm;
      u32 cur = reg(a);
      if (xtlBlock != cb) {
        xtlBlock = cb;
        xtlCache.clear();
      }
      for (u32 w = s; w < end; w++) {
        u32 q = (part >> (sz - 1 - w)) & 1u, hit = 0;
        for (const XtlEntry& e : xtlCache)
          if (e.src == cur && e.w == w && e.sign == i->sign && e.q == q) {
            hit = e.dst;
            break;
          }
        if (hit) {
          cur = hit;
          continue;
        }
        u32 d = w + 1 == end && !vr[i->id] ? v(i) : newV(RC_VEC);
        MInst x = mI(VXTL, d, cur, w | q << 2);
        x.aux = i->sign;
        put(x);
        xtlCache.push(XtlEntry{cur, d, (u8)w, i->sign, (u8)q});
        cur = d;
      }
      if (!vr[i->id])
        vr[i->id] = cur;
      else if (vr[i->id] != cur)
        vmove(vr[i->id], cur);
      break;
    }
    case ::Op::VLoad:
      if (i->imm >= 2) {
        segLoad(i);
      } else if (sve && i->aux == 1) {
        if (!ffr)
          put(mP(SETFFR));
        ffr = true;
        MInst m = mI(ZLDFF1, v(i), 0, lg(i->size));
        zmem(m, a, i->size, 1);
        put(m);
      } else if (sve) {
        bool narrow = i->size < laneBytes(t);
        MInst m = mI(ZLD1, v(i), 0, lg(i->size) | sz << 2 | (narrow && i->sign ? 16u : 0u));
        zmem(m, a, i->size, 1);
        put(m);
      } else if (i->size < laneBytes(t)) {
        neonExtLoad(i, a, sz);
      } else if (vqSkip.n && vqSkip[i->id]) {
        break;
      } else if (vqPair.n && vqPair[i->id]) {
        i64 off = 0;
        Inst* base = a;
        while (base->op == ::Op::Add && isC(base->args[1])) {
          off += base->args[1]->imm;
          base = base->args[0];
        }
        MInst m = mP(LDPQ);
        m.nd = 2;
        m.nu = 1;
        m.r[0] = v(i);
        m.r[1] = v(vqPair[i->id]);
        m.r[2] = regN(base);
        m.imm = off;
        put(m);
      } else {
        MInst m = mI(LDRQ, v(i), 0, 0);
        addrMode(a, m, 1, 16);
        put(m);
      }
      break;
    case ::Op::VStore: {
      if (i->imm >= 2) {
        segStore(i);
        break;
      }
      if (!sve && i->size < laneBytes(t)) {
        neonTruncStore(i, a, b, sz);
        break;
      }
      if (!sve && vqSkip.n && vqSkip[i->id])
        break;
      if (!sve && vqPair.n && vqPair[i->id]) {
        Inst* lo = vqPair[i->id];
        i64 off = 0;
        Inst* base = lo->args[0];
        while (base->op == ::Op::Add && isC(base->args[1])) {
          off += base->args[1]->imm;
          base = base->args[0];
        }
        MInst m = mP(STPQ);
        m.nu = 3;
        m.r[0] = regN(base);
        m.r[1] = reg(lo->args[1]);
        m.r[2] = reg(b);
        m.imm = off;
        put(m);
        break;
      }
      u32 rv = reg(b);
      if (sve) {
        MInst m = mS(ZST1, 0, rv, lg(i->size) | sz << 2);
        zmem(m, a, i->size, 0);
        put(m);
      } else {
        MInst m = mS(STRQ, 0, rv, 0);
        addrMode(a, m, 0, 16);
        put(m);
      }
      break;
    }
    case ::Op::VSplat: {
      u32 dsz = !sve && !fl && vnarrow.n && vnarrow[i->id] ? sz - 1 : sz;
      // SVE dup takes SP for encoding 31
      put(vu(fl ? (sve ? ZDUPE : VDUPE) : (sve ? ZDUPR : VDUPR), v(i), sve && !fl ? regN(a) : reg(a), fl ? fsz : dsz));
      break;
    }
    case ::Op::VPack: put(vm(VZIP1, v(i), reg(a), reg(b), sz)); break;
    case ::Op::VExtract: put(mI(VUMOV, v(i), reg(a), (2 * i->imm + 1) * i->size)); break;
    case ::Op::VReverse:
    case ::Op::VSwap: {
      u32 ra = reg(a);
      if (sz < 3) {
        u32 t = newV(RC_VEC);
        put(vu(VREV64, t, ra, sz));
        ra = t;
      }
      put(vm(VEXT, v(i), ra, ra, 8));
      break;
    }
    case ::Op::VIota: put(vu(ZINDEX, v(i), reg(a), sz)); break;
    case ::Op::VLanes: {
      MInst m = mP(CNTV);
      m.nd = 1;
      m.r[0] = v(i);
      m.imm = lg((u32)i->imm);
      put(m);
      break;
    }
    case ::Op::VLoaded: {
      if (loadedLen(i))
        break;
      MInst m = mP(ZLOADED);
      m.nd = 1;
      m.r[0] = v(i);
      m.imm = lg((u32)i->imm);
      put(m);
      ffr = false;
      break;
    }
    case ::Op::Eq: {
      if (fusedEq(i))
        break;  // compared again by VAll and VFirst
      u32 ra = reg(a), rb = reg(b);
      put(vm(sve ? ZCMPEQ : VCMEQ, v(i), ra, rb, sz));
      break;
    }
    // a < b as b > a
    case ::Op::LtS: {
      if (fusedEq(i))
        break;  // compared again by VAll and VFirst
      u32 ra = reg(a), rb = reg(b);
      put(vm(sve ? ZCMPGT : VCMGT, v(i), rb, ra, sz));
      break;
    }
    case ::Op::FEq:
    case ::Op::FNe:
    case ::Op::FLt:
    case ::Op::FLe: {
      u32 ra = reg(a), rb = reg(b);
      if (i->op == ::Op::FEq) {
        put(vm(VFCMEQ, v(i), ra, rb, fsz));
      } else if (i->op == ::Op::FNe) {
        u32 eq = newV(RC_VEC);
        put(vm(VFCMEQ, eq, ra, rb, fsz));
        put(vu(VNOT, v(i), eq, 0));
      } else {
        put(vm(i->op == ::Op::FLt ? VFCMGT : VFCMGE, v(i), rb, ra, fsz));
      }
      break;
    }
    // SVE: the active lanes reduced into a SIMD register, then moved;
    // NEON: pairwise faddp for floats, addv/uaddlv/addp for integer sums
    case ::Op::VRed: {
      if (!sve) {
        if (isVecFloat(t)) {
          u32 cur = reg(a), steps = t == IT_VF64 ? 1 : t == IT_VF32 ? 2
                                                                    : 3;
          for (u32 k = 0; k < steps; k++) {
            u32 d = k + 1 == steps ? v(i) : newV(RC_VEC);
            put(vm(VFADDP, d, cur, cur, fsz));
            cur = d;
          }
          break;
        }
        if (i->imm != (i64)::Op::Add)
          fatal("internal: NEON vector reduction of this operation");
        u32 t2 = newV(RC_VEC);
        if (sz == 3)
          put(vu(VADDP, t2, reg(a), 0));
        else if (i->aux)
          put(vu(VUADDLV, t2, reg(a), sz));
        else
          put(vu(VADDV, t2, reg(a), sz | 4));
        put(mI(FMOV_XF, v(i), t2, sz == 3 || (sz == 2 && i->aux) ? 1 : 0));
        break;
      }
      if (isVecFloat(t)) {
        put(mI(ZFADDV, v(i), reg(a), sz));
        break;
      }
      u32 t2 = newV(RC_VEC), z = reg(a);
      MInst r = mI(ZRED, t2, z, sz);
      r.aux = i->imm == (i64)::Op::Add ? 0 : i->imm == (i64)::Op::Xor ? 1
                                         : i->imm == (i64)::Op::Or    ? 2
                                                                      : 3;
      put(r);
      put(mI(FMOV_XF, v(i), t2, 1));
      break;
    }
    // SVE: no zero lane among the active ones; NEON: the smallest byte, 0xff or 0
    case ::Op::VAll: {
      if (folded[i->id])
        break;
      if (fusedMask(a)) {
        put(stopCompare(ZTEST, a));
        MInst c = mP(CSET);
        c.nd = 1;
        c.r[0] = v(i);
        c.imm = EQ;
        put(c);
        break;
      }
      if (sve) {
        put(vu(ZALL, v(i), reg(a), sz));
        break;
      }
      u32 t = newV(RC_VEC);
      if (neonSignLts(a) || signPhi(a)) {
        u32 rt = newV();
        put(vu(VUMAXV, t, reg(neonSignLts(a) ? a->args[1] : a), sz));
        put(mI(FMOV_XF, rt, t, 0));
        MInst s = mI(UBFM, rt, rt, (8 * laneBytes(a->ty) - 1) | 31 << 8);
        s.aux = 1;
        put(s);
        MInst cm = mP(CMPI);
        cm.nu = 1;
        cm.r[0] = rt;
        cm.aux = 1;
        put(cm);
        MInst c = mP(CSET);
        c.nd = 1;
        c.r[0] = v(i);
        c.imm = EQ;
        put(c);
        break;
      }
      if (a->op == ::Op::Not || invPhi(a)) {
        u32 rt = newV();
        put(vu(VUMAXV, t, reg(a->op == ::Op::Not ? a->args[0] : a), 0));
        put(mI(FMOV_XF, rt, t, 0));
        MInst cm = mP(CMPI);
        cm.nu = 1;
        cm.r[0] = rt;
        cm.aux = 1;
        put(cm);
        MInst c = mP(CSET);
        c.nd = 1;
        c.r[0] = v(i);
        c.imm = EQ;
        put(c);
        break;
      }
      put(vu(VUMINV, t, reg(a), 0));
      put(mI(FMOV_XF, v(i), t, 0));
      MInst s = mI(UBFM, v(i), v(i), 7 | 31 << 8);
      s.aux = 1;
      put(s);
      break;
    }
    // NEON: 4 bits per byte of the mask, the lowest clear ones counted
    case ::Op::VFirst: {
      if (fusedMask(a)) {
        MInst m = stopCompare(ZFIRSTC, a);
        m.nd = 1;
        m.r[2] = m.r[1];
        m.r[1] = m.r[0];
        m.r[0] = v(i);
        put(m);
        break;
      }
      if (sve) {
        put(vu(ZFIRST, v(i), reg(a), sz));
        break;
      }
      bool inv = a->op == ::Op::Not || invPhi(a);
      bool sign = (neonSignLts(a) && neonSignFused(a)) || signPhi(a);
      u32 ra = reg(a->op == ::Op::Not ? a->args[0] : sign && neonSignLts(a) ? a->args[1]
                                                                            : a);
      if (sign) {
        u32 m1 = newV(), vm1 = newV(RC_VEC), mc = newV(RC_VEC);
        li(cb->insts, m1, -1);
        put(vu(VDUPR, vm1, m1, sz));
        put(vm(VCMGT, mc, ra, vm1, sz));
        ra = mc;
      }
      u32 t = newV(RC_VEC), d = v(i);
      MInst sr = vu(VSHRN, t, ra, 4);
      sr.aux = 8;
      put(sr);
      put(mI(FMOV_XF, d, t, 1));
      if (!inv)
        put(mR(ORN, d, XZR, d));
      put(mI(RBIT, d, d, 0));
      put(mI(CLZ, d, d, 0));
      u32 sh = 2 + sz;
      put(mI(UBFM, d, d, sh | 63 << 8));
      break;
    }
    // the addend copied into d (coalesced where it dies): fmla d, n, m (SVE under p0)
    case ::Op::FMA: {
      u32 neg = 0, ra = reg(fmaArg(i, 0, neg)), rb = reg(fmaArg(i, 1, neg)), rc = reg(fmaArg(i, 2, neg));
      vmove(v(i), rc);
      bool fmlal = !sve && vfhm.n && vfhm[i->id];
      MInst m = vm(fmlal ? VFMLAL : sve ? ZFMLA
                                        : VFMLA,
                   v(i), v(i), ra,
                   fmlal ? ((u32)(vfhm[i->id] >> 1) | neg << 4) : (fsz | neg << 4));
      m.nu = 3;
      m.r[3] = rb;
      put(m);
      break;
    }
    // SVE: destructive under p0, movprfx d, a; op d, p0/m, d, b
    case ::Op::Mul:
    case ::Op::FDiv:
    case ::Op::SMin:
    case ::Op::SMax:
    case ::Op::UMin:
    case ::Op::UMax: {
      u32 ra = reg(a), rb = reg(b);
      put(vu(MOVPRFX, v(i), ra, 0));
      u16 op = i->op == ::Op::Mul ? ZMUL : i->op == ::Op::FDiv ? ZFDIV
                                       : i->op == ::Op::SMin   ? ZSMIN
                                       : i->op == ::Op::SMax   ? ZSMAX
                                       : i->op == ::Op::UMin   ? ZUMIN
                                                               : ZUMAX;
      put(vm(op, v(i), v(i), rb, sz));
      break;
    }
    case ::Op::RotL:
    case ::Op::RotR: {
      // NEON and SVE2: shl, then shift right and insert the high bits;
      // SVE2 rotates an xor with xar
      u32 l = (u32)b->imm & (bits - 1);
      if (i->op == ::Op::RotR)
        l = (bits - l) & (bits - 1);
      if (sve && xarOf(a)) {
        u32 x0 = reg(a->args[0]), x1 = reg(a->args[1]);
        put(vu(MOVPRFX, v(i), x0, 0));
        MInst x = mR(ZXAR, v(i), v(i), x1);
        x.imm = bits - l;  // 1..bits
        x.aux = bits;
        put(x);
        break;
      }
      u32 ra = reg(a);
      if (sve) {
        MInst s = vu(ZLSL, v(i), ra, l);
        s.aux = bits;
        put(s);
        MInst r = mR(ZSRI, v(i), v(i), ra);
        r.imm = bits - l;
        r.aux = bits;
        put(r);
        break;
      }
      MInst s = vu(VSHL, v(i), ra, l);
      s.aux = bits;
      put(s);
      MInst r = mR(VSRI, v(i), v(i), ra);
      r.imm = bits - l;
      r.aux = bits;
      put(r);
      break;
    }
    default: fatal("internal: no %s form of vector '%s'", sve ? "SVE" : "NEON", opName(i->op));
    }
  }

  void inst(Inst* i) override {
    if (isVecTy(i->ty) || i->op == ::Op::VExtract || i->op == ::Op::VLen || i->op == ::Op::VStore || i->op == ::Op::VAll ||
        i->op == ::Op::VFirst || i->op == ::Op::VLoaded || i->op == ::Op::VLanes || i->op == ::Op::VRed) {
      vinst(i);
      return;
    }
    Inst *a = i->args.n > 0 ? i->args[0] : nullptr, *x;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u32 lsb, w;
    bool sgn;
    // ubfx and sbfx: ubfm and sbfm of immr lsb, imms lsb + width - 1
    if (bitField(i, 64, x, lsb, w, sgn)) {
      put(mI(sgn ? SBFM : UBFM, v(i), reg(x), lsb | (lsb + w - 1) << 8));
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
    case ::Op::CallRes: put(mov(v(i), argReg(callSig(i->args[0]).rets[(u32)i->imm]))); break;
    case ::Op::Sp: put(mI(ADDI, v(i), SP, 0)); break;
    case ::Op::Arg: {
      const ArgLoc& l = paramLoc(i);
      if (!l.stack)
        put(mov(v(i), argReg(l)));
      else {
        MInst m = mI(isFloatTy(i->ty) ? LDRD : LDRX, v(i), SP, l.off);
        m.flags = MF_INARG;
        put(m);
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
    case ::Op::FMin:
    case ::Op::FMax:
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
    case ::Op::Bitcast:
      if (isFloatTy(i->ty))
        put(mI(FMOV_FX, v(i), reg(a), ftype(i->ty)));
      else if (a->ty == IT_F16 && (!i->lowBits || i->lowBits > 16)) {
        // the register's bits above an f16 are those a bit move put there
        u32 t = newV();
        put(mI(FMOV_XF, t, reg(a), ftype(a->ty)));
        put(mI(UBFM, v(i), t, 15 << 8));
      } else
        put(mI(FMOV_XF, v(i), reg(a), ftype(a->ty)));
      break;
    case ::Op::Add:
      if (fusedSelOp(i))
        break;
      if (folded[a->id] == F_COND || folded[b->id] == F_COND)
        condOp(i, folded[a->id] == F_COND ? b : a, folded[a->id] == F_COND ? a : b);
      else if ((a->op == ::Op::Slot && isC(b)) || (b->op == ::Op::Slot && isC(a))) {
        Inst *s = a->op == ::Op::Slot ? a : b, *c = s == a ? b : a;
        if (c->imm >= -(1LL << 30) && c->imm <= (1LL << 30)) {
          MInst m = mI(ADDI, v(i), SP, c->imm);
          m.flags = MF_FRAME;
          m.sym = (u32)s->imm;
          put(m);
        } else {
          addSub(i, a, b, false);
        }
      } else
        addSub(i, a, b, false);
      break;
    case ::Op::Sub:
      if (folded[b->id] == F_COND)
        condSub(i, a, b);
      else
        addSub(i, a, b, true);
      break;
    case ::Op::Mul:
    case ::Op::DivS:
    case ::Op::DivU:
    case ::Op::And:
    case ::Op::Or:
    case ::Op::Xor: {
      if (fusedMul(i))
        break;  // in the sum's madd or msub
      u16 op = i->op == ::Op::Mul ? MUL : i->op == ::Op::DivS ? SDIV
                                      : i->op == ::Op::DivU   ? UDIV
                                      : i->op == ::Op::And    ? AND
                                      : i->op == ::Op::Or     ? ORR
                                                              : EOR;
      // a logical immediate, of the 32-bit form (zero extending) where the
      // low half is read or the value fits it
      if (op == AND || op == ORR || op == EOR) {
        Inst *fhi, *flo;
        u32 fk;
        if (op == ORR && funnelShift(i, fhi, flo, fk)) {
          u32 rhi = reg(fhi), rlo = reg(flo);
          MInst x = mR(EXTR, v(i), rhi, rlo);
          x.imm = fk;
          put(x);
          break;
        }
        if (Inst* n = fusedNot(i)) {
          Inst* o = n == b ? a : b;
          u16 nop = op == AND ? BIC : op == ORR ? ORN
                                                : EON;
          if (Inst* s = fusedShift(n)) {
            bool rot = s->op == ::Op::RotL || s->op == ::Op::RotR;
            u32 bits = rot ? (u32)s->imm : 64u;
            u32 amt = (u32)s->args[1]->imm & (bits - 1);
            u32 rn = reg(o), rm = reg(s->args[0]);
            if (s->op == ::Op::RotL)
              amt = (bits - amt) & (bits - 1);
            u32 sh = rot ? 3u : s->op == ::Op::Shl ? 0u
                            : s->op == ::Op::ShrL  ? 1u
                                                   : 2u;
            MInst x = mR(nop, v(i), rn, rm);
            x.imm = amt | sh << 8;
            x.aux = rot && bits == 32;
            put(x);
            break;
          }
          u32 rn = reg(o), rm = reg(n->args[0]);
          put(mR(nop, v(i), rn, rm));
          break;
        }
        // x & ((1 << n) - 1) -> x & ~(-1 << n)
        if (op == AND) {
          Inst *mx = nullptr, *mn = nullptr;
          for (u32 k = 0; k < 2; k++) {
            Inst *m = i->args[k], *o = i->args[1 - k];
            if (m->ty != IT_W || realUsers(m) != 1 || (m->id < folded.n && folded[m->id]))
              continue;
            bool sub1 = (m->op == ::Op::Add && isC(m->args[1]) && m->args[1]->imm == -1) ||
                        (m->op == ::Op::Sub && isC(m->args[1]) && m->args[1]->imm == 1);
            if (!sub1)
              continue;
            Inst* sh = m->args[0];
            if (sh->op == ::Op::Shl && sh->ty == IT_W && realUsers(sh) == 1 && !(sh->id < folded.n && folded[sh->id]) &&
                isC(sh->args[0]) && sh->args[0]->imm == 1 && !isC(sh->args[1])) {
              mx = o;
              mn = sh->args[1];
              break;
            }
          }
          if (mx) {
            u32 rx = reg(mx), rn = reg(shiftCount(mn)), m1 = newV(), sh = newV();
            li(cb->insts, m1, -1);
            put(mR(LSLV, sh, m1, rn));
            put(mR(BIC, v(i), rx, sh));
            break;
          }
        }
        if (Inst* s = fusedShift(i)) {
          Inst* o = s == b ? a : b;
          bool rot = s->op == ::Op::RotL || s->op == ::Op::RotR;
          u32 bits = rot ? (u32)s->imm : 64u;
          u32 amt = (u32)s->args[1]->imm & (bits - 1);
          bool z32 = s->op == ::Op::ShrL && amt < 32 && low32(i) && fusedShrZExt(s->args[0]);
          u32 rn = reg(o), rm = reg(z32 ? s->args[0]->args[0] : s->args[0]);
          if (s->op == ::Op::RotL)
            amt = (bits - amt) & (bits - 1);
          u32 sh = rot ? 3u : s->op == ::Op::Shl ? 0u
                          : s->op == ::Op::ShrL  ? 1u
                                                 : 2u;
          MInst x = mR(op, v(i), rn, rm);
          x.imm = amt | sh << 8;
          x.aux = (rot && bits == 32) || z32;
          put(x);
          break;
        }
        if (isC(a))
          std::swap(a, b);
        i32 e = isC(b) ? logImm((u64)b->imm, false) : -1;
        bool w = e < 0 && isC(b) && (low32(i) || (i->zeroAbove && i->zeroAbove <= 32));
        if (w)
          e = logImm((u64)b->imm, true);
        if (e >= 0) {
          MInst m = mI((u16)(ANDI + (op - AND)), v(i), reg(a), e);
          m.aux = w;
          put(m);
          break;
        }
      }
      u32 ra = reg(a), rb = reg(b);
      MInst m = mR(op, v(i), ra, rb);
      m.aux = (i->imm == 32 && (i->op == ::Op::DivS || i->op == ::Op::DivU)) || (i->op == ::Op::Mul && low32(i));
      put(m);
      sext32(i);
      break;
    }
    case ::Op::MulHU: {
      u32 ra = reg(a), rb = reg(b);
      put(mR(UMULH, v(i), ra, rb));
      break;
    }
    case ::Op::RemS:
    case ::Op::RemU: {
      u32 ra = reg(a), rb = reg(b), q = newV();
      MInst d = mR(i->op == ::Op::RemS ? SDIV : UDIV, q, ra, rb);
      d.aux = i->imm == 32;
      put(d);
      MInst x = mR(MSUB, v(i), q, rb);
      x.nu = 3;
      x.r[3] = ra;
      x.aux = d.aux;
      put(x);
      sext32(i);
      break;
    }
    case ::Op::Shl:
    case ::Op::ShrL:
    case ::Op::ShrA: {
      if (fusedShl(i))
        break;  // in the sum's add (shifted register)
      if (isC(b)) {
        u32 s = (u32)(b->imm & 63);
        if (i->op == ::Op::Shl)
          put(mI(UBFM, v(i), reg(a), ((64 - s) & 63) | (63 - s) << 8));
        else
          put(mI(i->op == ::Op::ShrL ? UBFM : SBFM, v(i), reg(a), s | 63 << 8));
      } else {
        u32 ra = reg(a), rb = reg(shiftCount(b));
        put(mR(i->op == ::Op::Shl ? LSLV : i->op == ::Op::ShrL ? LSRV
                                                               : ASRV,
               v(i), ra, rb));
      }
      break;
    }
    case ::Op::RotL:
    case ::Op::RotR: {
      if (fusedShl(i))
        break;
      // only rotate right exists: a left rotate by s is a right one by -s
      u32 bits = (u32)i->imm, w32 = bits == 32;
      if (isC(b)) {
        u32 s = (u32)b->imm & (bits - 1);
        if (i->op == ::Op::RotL)
          s = (bits - s) & (bits - 1);
        put(mI(EXTR, v(i), reg(a), s | w32 << 8));
      } else {
        u32 ra = reg(a), rb = reg(shiftCount(b, bits));
        if (i->op == ::Op::RotL) {
          u32 t = newV();
          put(mR(SUB, t, XZR, rb));
          rb = t;
        }
        put(mR(w32 ? RORVW : RORV, v(i), ra, rb));
      }
      break;
    }
    // the W forms clear the upper 32 bits; 16-bit rev16 swaps both halfwords, so mask to 16 bits
    case ::Op::Bswap:
      if (i->imm == 16) {
        u32 t = newV();
        put(mI(REV16W, t, reg(a), 0));
        MInst z = mI(UBFM, v(i), t, 15 << 8);
        z.aux = 1;
        put(z);
      } else {
        put(mI(i->imm == 64 ? REV : REVW, v(i), reg(a), 0));
      }
      break;
    case ::Op::BitRev: {
      u32 bits = (u32)i->imm, ra = reg(a);
      if (bits == 64 || bits == 32) {
        MInst m = mI(RBIT, v(i), ra, 0);
        m.aux = bits == 32;
        put(m);
      } else {
        u32 t = newV();
        MInst r = mI(RBIT, t, ra, 0);
        r.aux = 1;
        put(r);
        MInst s = mI(UBFM, v(i), t, (32 - bits) | 31 << 8);
        s.aux = 1;
        put(s);
      }
      break;
    }
    case ::Op::Ctz: {
      u32 bits = (u32)i->imm, ra = reg(a);
      u32 src = ra;
      if (bits < 32 && !i->sign) {
        src = newV();
        MInst o = mI(ORRI, src, ra, logImm(1ull << bits, true));
        o.aux = 1;
        put(o);
      }
      u32 t = newV();
      MInst r = mI(RBIT, t, src, 0);
      r.aux = bits < 64;
      put(r);
      MInst c = mI(CLZ, v(i), t, 0);
      c.aux = bits < 64;
      put(c);
      break;
    }
    case ::Op::Popcnt: {
      u32 bits = (u32)i->imm, ra = reg(a);
      u32 src = ra;
      if (bits < 32 && (!a->zeroAbove || a->zeroAbove > bits)) {
        src = newV();
        MInst z = mI(UBFM, src, ra, (bits - 1) << 8);
        z.aux = 1;
        put(z);
      }
      u32 vt = newV(RC_FP), vc = newV(RC_FP), vs = newV(RC_FP);
      put(mI(FMOV_FX, vt, src, bits == 64 ? 1 : 0));
      put(mI(VCNT, vc, vt, 0));
      put(mI(VADDV, vs, vc, 0));
      put(mI(VUMOV, v(i), vs, 1));
      break;
    }
    case ::Op::Clmul:
    case ::Op::ClmulH: {
      u32 bits = (u32)i->imm, ra = reg(a), rb = reg(b);
      u32 va = newV(RC_FP), vb = newV(RC_FP), vp = newV(RC_VEC);
      u32 ft = bits == 64 ? 1 : 0;
      put(mI(FMOV_FX, va, ra, ft));
      put(mI(FMOV_FX, vb, rb, ft));
      put(mR(VPMULL, vp, va, vb));
      if (i->op == ::Op::Clmul) {
        put(mI(FMOV_XF, v(i), vp, ft));
      } else if (bits == 64) {
        MInst u = mI(VUMOV, v(i), vp, 24);
        u.aux = 1;
        put(u);
      } else {
        // umov wd, vp.s[1] (bits 63:32 of the 64-bit product, zero-extended)
        put(mI(VUMOV, v(i), vp, 12));
      }
      break;
    }
    case ::Op::Crc32: {
      MInst m = mR(CRC32, v(i), reg(a), reg(b));
      m.aux = (i->size == 8 ? 3u : i->size == 4 ? 2u
                               : i->size == 2   ? 1u
                                                : 0u) |
              (i->aux ? 4u : 0u);
      put(m);
      break;
    }
    case ::Op::Neg:
      if (fusedSelOp(i))
        break;
      if (Inst* m = fusedProduct(i)) {
        u32 rn = reg(m->args[0]), rm = reg(m->args[1]);
        MInst x = mR(MSUB, v(i), rn, rm);
        x.nu = 3;
        x.aux = low32(i);
        x.r[3] = XZR;
        put(x);
        break;
      }
      if (Inst* s = fusedShift(i)) {
        u32 sh = s->op == ::Op::Shl ? 0u : s->op == ::Op::ShrL ? 1u
                                                               : 2u;
        MInst x = mR(SUB, v(i), XZR, reg(s->args[0]));
        x.imm = (s->args[1]->imm & 63) | sh << 8;
        put(x);
        break;
      }
      if (folded[a->id] == F_COND)
        condOp(i, nullptr, a);
      else
        put(mR(SUB, v(i), XZR, reg(a)));
      break;
    case ::Op::Abs: {
      u32 ra = reg(a);
      MInst c = mP(CMPI);
      c.nu = 1;
      c.r[0] = ra;
      put(c);
      MInst m = mR(CSNEG, v(i), ra, ra);
      m.imm = GE;
      put(m);
      break;
    }
    case ::Op::Not:
      if (!fusedNotOf(i) && !fusedSelOp(i)) {
        if (Inst* s = fusedShift(i)) {
          bool rot = s->op == ::Op::RotL || s->op == ::Op::RotR;
          u32 bits = rot ? (u32)s->imm : 64u;
          u32 amt = (u32)s->args[1]->imm & (bits - 1);
          if (s->op == ::Op::RotL)
            amt = (bits - amt) & (bits - 1);
          u32 sh = rot ? 3u : s->op == ::Op::Shl ? 0u
                          : s->op == ::Op::ShrL  ? 1u
                                                 : 2u;
          MInst x = mR(ORN, v(i), XZR, reg(s->args[0]));
          x.imm = amt | sh << 8;
          x.aux = rot && bits == 32;
          put(x);
        } else {
          put(mR(ORN, v(i), XZR, reg(a)));
        }
      }
      break;
    case ::Op::Eq:
    case ::Op::Ne:
    case ::Op::LtS:
    case ::Op::LeS:
    case ::Op::LtU:
    case ::Op::LeU:
      if (!folded[i->id]) {
        u8 cc = cmp(i);
        flagsSet(i, cc);
        MInst m = mP(CSET);
        m.nd = 1;
        m.r[0] = v(i);
        m.imm = cc;
        put(m);
      }
      break;
    // csel d, x, y on the condition's compare, or on the value against 0
    case ::Op::Select: {
      // a mask of the condition: csetm (csinv of xzr), or csinc/csneg/csinv
      Inst* y = i->args[2];
      u64 low = i->lowBits && i->lowBits < 64 ? (1ull << i->lowBits) - 1 : ~0ull;
      auto all = [&](Inst* k) { return isC(k) && ((u64)k->imm & low) == low; };
      u16 op = CSEL;
      u32 rx = 0, ry = 0;
      bool inv = false;
      Inst *finst = nullptr, *src = nullptr, *other = nullptr;
      if (u16 fop = selFolded(i, finst, src, other, inv)) {
        op = fop;
        rx = isK0(other) ? XZR : reg(other);
        ry = isK0(src) ? XZR : reg(src);
      } else if (all(b)) {
        op = CSINV;
        rx = isK0(y) ? XZR : reg(y);
        ry = XZR;
        inv = true;
      } else if (all(y)) {
        op = CSINV;
        rx = isK0(b) ? XZR : reg(b);
        ry = XZR;
      } else if (isC(b) && b->imm == 1) {
        op = CSINC;
        rx = isK0(y) ? XZR : reg(y);
        ry = XZR;
        inv = true;
      } else if (isC(y) && y->imm == 1) {
        op = CSINC;
        rx = isK0(b) ? XZR : reg(b);
        ry = XZR;
      } else {
        rx = isK0(b) ? XZR : reg(b);
        ry = isK0(y) ? XZR : reg(y);
      }
      u8 cc = NE;
      // the flags of an earlier select's or cset's compare of a serve again
      if (!flagsHold(a, cc)) {
        if (folded[a->id] == F_AND) {
          testAnd(a, false);
        } else if (folded[a->id]) {
          cc = cmp(a);
        } else {
          MInst m = mP(CMPI);
          m.nu = 1;
          m.r[0] = reg(a);
          put(m);
        }
        flagsSet(a, cc);
      }
      MInst m = mR(op, v(i), rx, ry);
      m.imm = inv ? cc ^ 1 : cc;
      put(m);
      break;
    }
    case ::Op::SExt: put(mI(SBFM, v(i), reg(a), (i->imm - 1) << 8)); break;
    case ::Op::ZExt:
      if (!fusedShrZExt(i))
        put(mI(UBFM, v(i), reg(a), (i->imm - 1) << 8));
      break;
    case ::Op::Load: load(i); break;
    case ::Op::Store: store(i); break;
    case ::Op::Prefetch: {
      MInst m = mS(PRFM, 0, 0, 0);
      m.nu = 1;
      addrMode(a, m, 0, 8);
      m.aux = i->imm ? 16 : 0;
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
    // the table holds the targets' offsets from its start
    case ::Op::JumpTable: {
      u32 t = newV(), e = newV();
      MInst l = mP(ADRB);
      l.nd = 1;
      l.r[0] = t;
      l.sym = table(i->bb);
      put(l);
      MInst ld = mI(LDRSW, e, t, 0);
      ld.nu = 2;
      ld.r[2] = reg(a);
      ld.base = 1;
      ld.index = 2;
      ld.shift = 2;
      put(ld);
      put(mR(ADD, e, t, e));
      MInst j = mP(BRR);
      j.nu = 1;
      j.r[0] = e;
      put(j);
      break;
    }
    case ::Op::Ret: {
      MInst r = mP(P_RET);
      for (u32 k = 0; k < i->args.n; k++) {
        copyTo(argReg(f.abi.rets[k]), i->args[k]);
        r.aux |= retBit(f.abi.rets[k]);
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
        e.aux |= argBit(argReg(l));
    put(e);
  }
};

void ARM::isel(IRModule& m, IRFunc& f, MFunc& mf) {
  // vectors and floats share the v/z registers: vectors from v16/z16 up,
  // then v0-v7 and v8-v15 (not across calls, RegInfo::vecClobbered), floats
  // from v7 down
  bool vec = false;
  for (Block* b : f.blocks)
    for (Inst* i : b->insts)
      vec |= isVecTy(i->ty);
  if (vec) {
    for (u32 r = 0; r < 30; r++)
      mf.order[RC_VEC].push(V0 + (r + 16) % 30);
    for (u32 r = 8; r-- > 0;)
      mf.order[RC_FP].push(V0 + r);
    for (u32 r = 30; r-- > 16;)
      mf.order[RC_FP].push(V0 + r);
    for (u32 r = 8; r < 16; r++)
      mf.order[RC_FP].push(V0 + r);
  }
  Sel s(m, f, mf, ext);
  s.tgt = this;
  if (vec && !(ext & EXT_SVE))
    s.analyzeNeon();
  s.run();
}

}  // namespace arm
