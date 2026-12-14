// rivr - affine induction-variable analysis and alias disambiguation helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "scev.h"

#ifndef RIVR_NOINLINE
#if defined(__GNUC__) && !defined(__clang__)
#define RIVR_NOINLINE __attribute__((noinline, noclone))
#elif defined(__GNUC__)
#define RIVR_NOINLINE __attribute__((noinline))
#else
#define RIVR_NOINLINE
#endif
#endif

static bool isConst(const Inst* i) { return i->op == Op::Const; }

bool sameAddr(Inst* a, Inst* b) {
  return a == b || (fixedAddr(a) && a->op == b->op && a->imm == b->imm && a->aux == b->aux && a->ty == b->ty);
}

bool constScale(const Inst* e, Inst*& inner, i64& fac, u32 maxSh, bool commMul, bool maskSh) {
  if ((e->op != Op::Shl && e->op != Op::Mul) || e->args.n != 2)
    return false;
  Inst *a = e->args[0], *b = e->args[1];
  if (commMul && e->op == Op::Mul && isConst(a))
    std::swap(a, b);
  if (!isConst(b) || (!maskSh && e->op == Op::Shl && (u64)b->imm >= maxSh))
    return false;
  inner = a;
  fac = e->op == Op::Shl ? (i64)(1ull << (maskSh ? (b->imm & 31) : b->imm)) : b->imm;
  return true;
}

RIVR_NOINLINE Inst* peelConst(Inst* x, i64& off) {
  for (u32 d = 0; d < 8 && x->op == Op::Add; d++)
    if (isConst(x->args[1])) {
      off += x->args[1]->imm;
      x = x->args[0];
    } else if (isConst(x->args[0])) {
      off += x->args[0]->imm;
      x = x->args[1];
    } else
      break;
  return x;
}

RIVR_NOINLINE ScaledAddr decomposeScaledAddr(Inst* a, bool allowUnscaled) {
  ScaledAddr r;
  a = peelConst(a, r.off);
  if (a->op == Op::Add) {
    u32 s = a->args[0]->op == Op::Shl && a->args[1]->op != Op::Shl ? 1 : 0;
    Inst *b = a->args[s], *ix = a->args[1 - s];
    u32 sh = 0;
    i64 extra = 0;
    bool ok = !allowUnscaled || (r.off >= -(1ll << 28) && r.off <= (1ll << 28));
    for (u32 d = 0; d < 4 && ok; d++)
      if (ix->op == Op::Shl && isConst(ix->args[1]) && ix->args[1]->imm >= 0 && sh + ix->args[1]->imm <= 8) {
        sh += (u32)ix->args[1]->imm;
        i64 c = 0;
        ix = peelConst(ix->args[0], c);
        if (allowUnscaled && (c < -(1ll << 20) || c > (1ll << 20))) {
          ok = false;
          break;
        }
        extra += (i64)((u64)c << sh);
      } else
        break;
    if (ok && !sh && allowUnscaled) {
      i64 c = 0;
      ix = peelConst(ix, c);
      if (c < -(1ll << 20) || c > (1ll << 20))
        ok = false;
      else
        extra += c;
    }
    if (ok && (sh || allowUnscaled)) {
      r.base = b;
      r.idx = ix;
      r.sh = sh;
      r.off += extra;
      return r;
    }
  }
  r.base = a;
  return r;
}

namespace {

enum AffineFlags : u8 {
  AF_NONE = 0,
  AF_ALLOW_BASE = 1 << 0,      // allow at most one invariant base with s == 1
  AF_CHECK_OVERFLOW = 1 << 1,  // bound |s| <= 1<<24, |fac| < 1<<16, overflow-check offset
  AF_COMM_MUL = 1 << 2,        // allow Const * x as well as x * Const
  AF_ALLOW_NEG = 1 << 3,       // allow unary Op::Neg
  AF_SINGLE_IV = 1 << 4,       // iv may appear at most once
  AF_INLOOP_ONLY = 1 << 5,     // only descend into in-loop expressions
};

struct AffineSpec {
  Inst* iv = nullptr;
  Inst* step = nullptr;
  const Vec<u8>* inLoop = nullptr;
  bool (*pred)(Inst*, void*) = nullptr;  // inLoop (AF_INLOOP_ONLY) or invariant (!AF_INLOOP_ONLY)
  void* ctx = nullptr;
  Vec<SymTerm>* sym = nullptr;
  Vec<u8>* role = nullptr;
  u32 maxSh = 0;
  u8 flags = AF_NONE;

  RIVR_NOINLINE bool isInvariant(Inst* e) const {
    if (pred)
      return (flags & AF_INLOOP_ONLY) ? !pred(e, ctx) : pred(e, ctx);
    return inLoop && !(*inLoop)[e->bb->id];
  }
};

RIVR_NOINLINE static bool affineRec(const AffineSpec& sp, Inst* e, i64 s, Affine& out, u32 rem) {
  if ((sp.flags & AF_CHECK_OVERFLOW) && (s > (1 << 24) || s < -(1 << 24)))
    return false;
  if (e == sp.iv) {
    if ((sp.flags & AF_SINGLE_IV) && out.scale)
      return false;
    out.scale = (i64)((u64)out.scale + (u64)s);
    return true;
  }
  if (sp.step && e == sp.step) {
    out.scale = (i64)((u64)out.scale + (u64)s);
    if (isConst(sp.step->args[1])) {
      out.offset = (i64)((u64)out.offset + (u64)s * (u64)sp.step->args[1]->imm);
      return true;
    }
    if (!sp.sym)
      return false;
    sp.sym->push(SymTerm{sp.step->args[1], s});
    return true;
  }
  if (isConst(e)) {
    if (isFloatTy(e->ty) || ((sp.flags & AF_CHECK_OVERFLOW) && e->ty != IT_W))
      return false;
    if (sp.flags & AF_CHECK_OVERFLOW) {
      i64 p;
      if (__builtin_mul_overflow(s, e->imm, &p) || __builtin_add_overflow(out.offset, p, &out.offset))
        return false;
    } else
      out.offset = (i64)((u64)out.offset + (u64)s * (u64)e->imm);
    out.extra = true;
    return true;
  }
  if (sp.flags & AF_ALLOW_BASE) {
    bool inv = sp.pred ? sp.isInvariant(e) : (e->ty == IT_W && (fixedAddr(e) || sp.isInvariant(e)));
    if (inv) {
      if (s != 1 || out.base)
        return false;
      out.base = e;
      return true;
    }
  } else if (sp.sym && e->ty == IT_W && sp.isInvariant(e)) {
    sp.sym->push(SymTerm{e, s});
    out.extra = true;
    return true;
  }
  if (!rem || ((sp.flags & AF_INLOOP_ONLY) && sp.isInvariant(e)))
    return false;
  if (!(sp.flags & AF_SINGLE_IV) && e->ty != IT_W)
    return false;
  bool ok = false;
  if (e->op == Op::Neg && (sp.flags & AF_ALLOW_NEG)) {
    ok = affineRec(sp, e->args[0], (i64)(0 - (u64)s), out, rem - 1);
  } else if (e->args.n == 2 && (e->op == Op::Add || e->op == Op::Sub)) {
    i64 s2 = e->op == Op::Add ? s : (i64)(0 - (u64)s);
    ok = affineRec(sp, e->args[0], s, out, rem - 1) && affineRec(sp, e->args[1], s2, out, rem - 1);
  } else if (sp.maxSh) {
    Inst* inner;
    i64 fac;
    if (constScale(e, inner, fac, sp.maxSh, (sp.flags & AF_COMM_MUL) != 0) &&
        (!(sp.flags & AF_CHECK_OVERFLOW) || e->op == Op::Shl || (fac > -(1 << 16) && fac < (1 << 16))))
      ok = affineRec(sp, inner, (i64)((u64)s * (u64)fac), out, rem - 1);
  }
  if (ok && sp.role && (*sp.role)[e->id] != 3)
    (*sp.role)[e->id] = 2;
  return ok;
}

}  // namespace

bool decomposeAffine(Inst* e, Inst* iv, const Vec<u8>& inLoop, Affine& out, u32 maxDepth) {
  out = Affine{nullptr, iv, 0, 0, 0, false};
  AffineSpec sp;
  sp.iv = iv;
  sp.inLoop = &inLoop;
  sp.maxSh = 16;
  sp.flags = AF_ALLOW_BASE | AF_CHECK_OVERFLOW | AF_COMM_MUL;
  return affineRec(sp, e, 1, out, maxDepth + 1);
}

bool decomposeLinear(Inst* e, Inst* iv, Inst* step, Affine& out, const Vec<u8>* inLoop, Vec<SymTerm>* sym, u32 depth) {
  out = Affine{nullptr, iv, 0, 0, 0, false};
  if (depth > 6)
    return false;
  AffineSpec sp;
  sp.iv = iv;
  sp.step = step;
  sp.inLoop = inLoop;
  sp.sym = sym;
  sp.maxSh = 32;
  return affineRec(sp, e, 1, out, 7 - depth);
}

bool decomposeIVTerm(Inst* e, Inst* iv, Inst* step, const Vec<u8>& inLoop, Affine& out, Vec<SymTerm>& sym) {
  sym.clear();
  if (!decomposeLinear(e, iv, step, out, &inLoop, &sym) || out.scale <= 0)
    return false;
  msort(sym, [](const SymTerm& a, const SymTerm& b) { return a.v->id < b.v->id; });
  u32 n = 0;
  for (u32 j = 0; j < sym.n; j++)
    if (n && sym[n - 1].v == sym[j].v)
      sym[n - 1].f = (i64)((u64)sym[n - 1].f + (u64)sym[j].f);
    else
      sym[n++] = sym[j];
  u32 z = 0;
  for (u32 j = 0; j < n; j++)
    if (sym[j].f)
      sym[z++] = sym[j];
  sym.n = z;
  return true;
}

bool decomposeStridedIndex(Inst* t, Inst* iv, bool (*inLoop)(Inst*, void*), void* ctx, Affine& out, Vec<u8>* role, u32 depth) {
  out = Affine{nullptr, iv, 0, 0, 0, false};
  AffineSpec sp;
  sp.iv = iv;
  sp.pred = inLoop;
  sp.ctx = ctx;
  sp.role = role;
  sp.maxSh = 9;
  sp.flags = AF_COMM_MUL | AF_INLOOP_ONLY;
  return affineRec(sp, t, 1, out, depth);
}

bool decomposeUnitIndex(Inst* t, Inst* iv, i32 sign, bool (*isInv)(Inst*, void*), void* ctx, Affine& out, Vec<u8>* role, u32 depth) {
  out = Affine{nullptr, iv, 0, 0, 0, false};
  AffineSpec sp;
  sp.iv = iv;
  sp.pred = isInv;
  sp.ctx = ctx;
  sp.role = role;
  sp.flags = AF_ALLOW_BASE | AF_ALLOW_NEG | AF_SINGLE_IV;
  return affineRec(sp, t, sign, out, depth);
}

i64 loopStride(Inst* x, Block* H, const Vec<u8>& inLoop) {
  i64 scale = 1;
  Inst* t = x;
  if (t->op == Op::Add) {
    Inst *a = t->args[0], *b = t->args[1];
    if (!inLoop[a->bb->id])
      t = b;
    else if (!inLoop[b->bb->id])
      t = a;
    else
      return 0;
    Inst* inner;
    if (constScale(t, inner, scale, 32, false, true))
      t = inner;
    if ((t->op == Op::SExt || t->op == Op::ZExt) && t->imm == 32)
      t = t->args[0];
  }
  if (t->op != Op::Phi || t->bb != H)
    return 0;
  i64 step = 0;
  bool have = false;
  for (Inst* v : t->args) {
    if (!inLoop[v->bb->id])
      continue;
    Inst* s = (v->op == Op::SExt || v->op == Op::ZExt) && v->imm == 32 ? v->args[0] : v;
    if (s->op != Op::Add || s->args[0] != t || !isConst(s->args[1]) || !s->args[1]->imm ||
        (have && step != s->args[1]->imm))
      return 0;
    step = s->args[1]->imm;
    have = true;
  }
  return have ? step * scale : 0;
}

RIVR_NOINLINE bool noSlotRef(Inst* x) {
  Vec<Inst*> work, seen;
  work.push(x);
  while (work.n) {
    Inst* v = work.back();
    work.pop();
    if (v->op == Op::Slot || v->op == Op::Load || v->op == Op::VLoad || isCall(v->op) || v->op == Op::CallRes || v->op == Op::Asm || isMemOp(v->op))
      return false;
    if (v->op == Op::Const || v->op == Op::Arg || v->op == Op::Global || v->op == Op::Func)
      continue;
    bool dup = false;
    for (Inst* s2 : seen)
      dup |= s2 == v;
    if (dup)
      continue;
    if (seen.n >= 64)
      return false;
    seen.push(v);
    for (Inst* a : v->args)
      work.push(a);
  }
  return true;
}

RIVR_NOINLINE bool derivedFromArg(Inst* a, u32 depth) {
  if (depth >= 16)
    return false;
  if (a->op == Op::Arg)
    return true;
  if (a->op == Op::Phi && a->args.n == 2)
    for (u32 k = 0; k < 2; k++) {
      Inst* step = a->args[k];
      if (step->op == Op::Add && step->args[0] == a && isConst(step->args[1]))
        return derivedFromArg(a->args[1 - k], depth + 1);
    }
  if (a->op == Op::Sub)
    return noSlotRef(a->args[1]) && derivedFromArg(a->args[0], depth + 1);
  if (a->op == Op::Add && a->args[0] != a->args[1])
    return (noSlotRef(a->args[1]) && derivedFromArg(a->args[0], depth + 1)) ||
           (noSlotRef(a->args[0]) && derivedFromArg(a->args[1], depth + 1));
  return false;
}

RIVR_NOINLINE bool mayAliasBase(const IRModule& M, Inst* a, Inst* b, bool bReadOnlyOk) {
  Inst *oa = addrObject(a), *ob = addrObject(b);
  if (bReadOnlyOk && readOnlyObject(M, ob))
    return false;
  if (distinctObjects(oa, ob))
    return false;
  if ((oa && oa->op == Op::Slot && derivedFromArg(b)) || (ob && ob->op == Op::Slot && derivedFromArg(a)))
    return false;
  return true;
}

RIVR_NOINLINE u64 pow2Align(Inst* x, u32 depth) {
  if (!depth)
    return 1;
  if (isConst(x)) {
    u64 v = (u64)x->imm;
    u64 a = v ? (v & -v) : 64;
    return a > 64 ? 64 : a;
  }
  if (x->op == Op::Shl && isConst(x->args[1]) && x->args[1]->imm >= 0 && x->args[1]->imm < 64) {
    u64 s = (u32)x->args[1]->imm >= 6 ? 64 : (1ull << (u32)x->args[1]->imm);
    u64 p = s * pow2Align(x->args[0], depth - 1);
    return p > 64 ? 64 : p;
  }
  if (x->op == Op::Mul) {
    u64 p = pow2Align(x->args[0], depth - 1) * pow2Align(x->args[1], depth - 1);
    return p > 64 ? 64 : p;
  }
  if (x->op == Op::Add || x->op == Op::Sub) {
    u64 a = pow2Align(x->args[0], depth - 1), b = pow2Align(x->args[1], depth - 1);
    return a < b ? a : b;
  }
  return 1;
}

RIVR_NOINLINE void modAddrInfo(Inst* p, Block* B, Inst*& root, i64& modOff, u64& align, u32 depth) {
  while (depth--) {
    p = peelConst(p, modOff);
    if (p->op == Op::Add) {
      u64 a0 = pow2Align(p->args[0]), a1 = pow2Align(p->args[1]);
      if (a1 >= 16) {
        if (a1 < align)
          align = a1;
        p = p->args[0];
        continue;
      }
      if (a0 >= 16) {
        if (a0 < align)
          align = a0;
        p = p->args[1];
        continue;
      }
      ScaledAddr ad = decomposeScaledAddr(p);
      if (ad.sh && ad.idx) {
        u64 g = (1ull << ad.sh) * pow2Align(ad.idx);
        if (g >= 16) {
          if (g < align)
            align = g;
          modOff += ad.off;
          p = ad.base;
          continue;
        }
      }
    }
    if (B && p->op == Op::Phi && p->bb == B && p->args.n == 2) {
      bool step = false;
      for (u32 k = 0; k < 2; k++) {
        Inst* arg = p->args[k];
        if (arg->op == Op::Add && (arg->args[0] == p || arg->args[1] == p)) {
          Inst* st = arg->args[0] == p ? arg->args[1] : arg->args[0];
          u64 g = pow2Align(st);
          if (g >= 16) {
            if (g < align)
              align = g;
            p = p->args[1 - k];
            step = true;
            break;
          }
        }
      }
      if (step)
        continue;
    }
    break;
  }
  root = p;
}

bool mayAliasBlock(const IRModule& M, Block* B, Inst* a, u32 szA, u8 tcA, Inst* b, u32 szB, u8 tcB) {
  ScaledAddr da = decomposeScaledAddr(a), db = decomposeScaledAddr(b);
  if (sameObject(da.base, db.base) && da.idx == db.idx && da.sh == db.sh)
    return constOffsetsOverlap(da.off, szA, db.off, szB);
  Inst *ra = nullptr, *rb = nullptr;
  i64 oa = 0, ob = 0;
  u64 ga = 64, gb = 64;
  modAddrInfo(a, B, ra, oa, ga);
  modAddrInfo(b, B, rb, ob, gb);
  if (isObject(ra) && isObject(rb) && !sameObject(ra, rb))
    return false;
  u64 g = ga < gb ? ga : gb;
  if (sameObject(ra, rb) && modDisjoint(oa - ob, g, szA, szB))
    return false;
  if (!mayAliasBase(M, a, b))
    return false;
  return classesAlias(M, tcA, tcB);
}
