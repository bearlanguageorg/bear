// rivr - algebraic simplification and value numbering keys, shared by IR
// construction and the optimizer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "simplify.h"

static bool isC(Inst* i) { return i->op == Op::Const; }
static bool isK(Inst* i, i64 v) { return isC(i) && !isFloatTy(i->ty) && i->imm == v; }

static u32 trailingOnes(u64 m) { return ~m ? (u32)__builtin_ctzll(~m) : 64; }

// conservative mask of bits known to be zero in integer value i
RIVR_NOINLINE static u64 knownZeroBits(Inst* i, u32 wordBits, u32 depth = 0) {
  if (!i || depth >= 6)
    return 0;
  u64 wmask = wordBits >= 64 ? ~0ull : (1ull << wordBits) - 1;
  switch (i->op) {
  case Op::Const:
    return ~(u64)i->imm & wmask;
  case Op::And:
    return (knownZeroBits(i->args[0], wordBits, depth + 1) | knownZeroBits(i->args[1], wordBits, depth + 1)) & wmask;
  case Op::Or:
  case Op::Xor:
    return knownZeroBits(i->args[0], wordBits, depth + 1) & knownZeroBits(i->args[1], wordBits, depth + 1);
  case Op::Shl:
    if (isC(i->args[1]) && (u64)i->args[1]->imm < wordBits) {
      u32 c = (u32)i->args[1]->imm;
      u64 lo = c ? (1ull << c) - 1 : 0;
      return ((knownZeroBits(i->args[0], wordBits, depth + 1) << c) | lo) & wmask;
    }
    return 0;
  case Op::ShrL:
    if (isC(i->args[1]) && (u64)i->args[1]->imm < wordBits) {
      u32 c = (u32)i->args[1]->imm;
      u64 hi = c ? (~0ull << (wordBits - c)) & wmask : 0;
      return ((knownZeroBits(i->args[0], wordBits, depth + 1) >> c) | hi) & wmask;
    }
    return 0;
  case Op::ZExt: {
    u64 hi = (u64)i->imm < wordBits ? (~0ull << (u32)i->imm) & wmask : 0;
    return (knownZeroBits(i->args[0], wordBits, depth + 1) | hi) & wmask;
  }
  case Op::Mul: {
    u32 z = trailingOnes(knownZeroBits(i->args[0], wordBits, depth + 1)) +
            trailingOnes(knownZeroBits(i->args[1], wordBits, depth + 1));
    return z >= wordBits ? wmask : z ? (1ull << z) - 1
                                     : 0;
  }
  case Op::Sub: {
    Inst *a = i->args[0], *b = i->args[1];
    // a - (a & (k - 1)) or a - (a % k) clears the low log2(k) bits
    if (b->op == Op::And && b->args.n == 2) {
      Inst* mc = b->args[0] == a ? b->args[1] : b->args[1] == a ? b->args[0]
                                                                : nullptr;
      if (mc && isC(mc)) {
        u64 m = (u64)mc->imm & wmask;
        if (m && (m & (m + 1)) == 0)
          return m;
      }
    }
    if ((b->op == Op::RemU || b->op == Op::RemS) && b->args[0] == a && isC(b->args[1]) && b->args[1]->imm > 0) {
      u64 k = (u64)b->args[1]->imm;
      if ((k & (k - 1)) == 0)
        return (k - 1) & wmask;
    }
    u32 z = trailingOnes(knownZeroBits(a, wordBits, depth + 1) & knownZeroBits(b, wordBits, depth + 1));
    return z >= wordBits ? wmask : z ? (1ull << z) - 1
                                     : 0;
  }
  case Op::Add: {
    u32 z = trailingOnes(knownZeroBits(i->args[0], wordBits, depth + 1) & knownZeroBits(i->args[1], wordBits, depth + 1));
    return z >= wordBits ? wmask : z ? (1ull << z) - 1
                                     : 0;
  }
  case Op::Select:
    return knownZeroBits(i->args[1], wordBits, depth + 1) & knownZeroBits(i->args[2], wordBits, depth + 1);
  case Op::Phi: {
    if (!i->args.n)
      return 0;
    u64 z = wmask;
    for (Inst* a : i->args)
      z &= knownZeroBits(a, wordBits, depth + 1);
    return z;
  }
  default: return 0;
  }
}

bool simplifyBinary(Op op, Inst* a, Inst* b, u32 wordBits, Simplified& s, u32 imm) {
  if (op == Op::RotL || op == Op::RotR) {
    if (isC(a) && isC(b)) {
      i64 r = foldRot(op, a->imm, b->imm, imm);
      s.k = canonTy(r, a->ty, wordBits);
      s.known = true;
      return true;
    }
    // a full-width rotate by a multiple of the width keeps the value
    if (isC(b) && !(b->imm & (imm - 1)) && imm == intBits(a->ty, wordBits)) {
      s.value = a;
      return true;
    }
    return false;
  }
  if (isC(a) && isC(b) && foldBinary(op, a->ty, a->imm, b->imm, wordBits, s.k, imm)) {
    s.known = true;
    return true;
  }
  // float identities do not hold for NaN and signed zeros; wide and vector
  // ops do not fold to word constants
  if (a->ty != IT_W)
    return false;
  Inst* v = nullptr;
  switch (op) {
  case Op::Add:
  case Op::Or:
  case Op::Xor:
    if (isK(b, 0))
      v = a;
    else if (isK(a, 0))
      v = b;
    break;
  case Op::Sub:
  case Op::Shl:
  case Op::ShrL:
  case Op::ShrA:
    if (isK(b, 0))
      v = a;
    break;
  case Op::Mul:
    if (isK(b, 1))
      v = a;
    else if (isK(a, 1))
      v = b;
    break;
  // (not of 32-bit divisions: their operands may not be extended)
  case Op::DivS:
  case Op::DivU:
    if (isK(b, 1) && !imm)
      v = a;
    break;
  case Op::And:
    if (isK(b, -1) || a == b)
      v = a;
    else if (isK(a, -1))
      v = b;
    break;
  case Op::UAddSat:
    if (imm == intBits(a->ty, wordBits)) {
      if (isK(b, 0))
        v = a;
      else if (isK(a, 0))
        v = b;
    }
    break;
  case Op::SMin:
  case Op::SMax:
  case Op::UMin:
  case Op::UMax: {
    if (a == b) {
      v = a;
      break;
    }
    i64 wmin = wordBits >= 64 ? INT64_MIN : -(1ll << (wordBits - 1));
    i64 wmax = wordBits >= 64 ? INT64_MAX : (1ll << (wordBits - 1)) - 1;
    i64 id = op == Op::SMin ? wmax : op == Op::SMax ? wmin
                                 : op == Op::UMin   ? -1
                                                    : 0;
    if (isK(b, id))
      v = a;
    else if (isK(a, id))
      v = b;
    break;
  }
  default: break;
  }
  if (op == Op::SMin || op == Op::SMax || op == Op::UMin || op == Op::UMax) {
    i64 wmin = wordBits >= 64 ? INT64_MIN : -(1ll << (wordBits - 1));
    i64 wmax = wordBits >= 64 ? INT64_MAX : (1ll << (wordBits - 1)) - 1;
    i64 ab = op == Op::SMin ? wmin : op == Op::SMax ? wmax
                                 : op == Op::UMin   ? 0
                                                    : -1;
    if (isK(a, ab) || isK(b, ab)) {
      s.known = true;
      s.k = ab;
      return true;
    }
  }
  if (op == Op::UAddSat) {
    u64 m = imm >= 64 ? ~0ull : (1ull << imm) - 1;
    if ((isC(a) && ((u64)a->imm & m) == m) || (isC(b) && ((u64)b->imm & m) == m)) {
      s.known = true;
      s.k = canonTy((i64)m, a->ty, wordBits);
      return true;
    }
  }
  if (op == Op::Xor) {
    if (a->op == Op::Xor && a->args.n == 2) {
      if (a->args[0] == b)
        v = a->args[1];
      else if (a->args[1] == b)
        v = a->args[0];
    } else if (b->op == Op::Xor && b->args.n == 2) {
      if (b->args[0] == a)
        v = b->args[1];
      else if (b->args[1] == a)
        v = b->args[0];
    }
  }
  if (op == Op::Or && a == b)
    v = a;
  // ((x - 1) | (k - 1)) + 1 -> x when k is a power of two and x is a multiple of k
  if (op == Op::Add && !v) {
    Inst* o = isK(b, 1) ? a : isK(a, 1) ? b
                                        : nullptr;
    if (o && o->op == Op::Or && o->args.n == 2) {
      Inst* d = isC(o->args[1]) ? o->args[0] : isC(o->args[0]) ? o->args[1]
                                                               : nullptr;
      Inst* mc = d ? (d == o->args[0] ? o->args[1] : o->args[0]) : nullptr;
      u64 m = mc ? (u64)mc->imm : 0;
      if (d && m > 0 && (m & (m + 1)) == 0) {
        Inst* x = nullptr;
        if (d->op == Op::Sub && isK(d->args[1], 1))
          x = d->args[0];
        else if (d->op == Op::Add && isK(d->args[1], -1))
          x = d->args[0];
        else if (d->op == Op::Add && isK(d->args[0], -1))
          x = d->args[1];
        if (x && (knownZeroBits(x, wordBits) & m) == m)
          v = x;
      }
    }
  }
  if (v) {
    s.value = v;
    return true;
  }
  // results that do not depend on the operands
  if ((op == Op::Mul || op == Op::And) && (isK(a, 0) || isK(b, 0))) {
    s.known = true;
    s.k = 0;
    return true;
  }
  if ((op == Op::Sub || op == Op::Xor) && a == b) {
    s.known = true;
    s.k = 0;
    return true;
  }
  if (isCmp(op) && a == b) {
    s.known = true;
    s.k = op == Op::Eq || op == Op::LeS || op == Op::LeU;
    return true;
  }
  return false;
}

bool associative(Op o) {
  return o == Op::Add || o == Op::Mul || o == Op::And || o == Op::Or || o == Op::Xor ||
         o == Op::SMin || o == Op::SMax || o == Op::UMin || o == Op::UMax;
}

bool distributes(Op in, Op out) {
  return (in == Op::And && (out == Op::Xor || out == Op::Or)) || (in == Op::Or && out == Op::And) || (in == Op::Mul && out == Op::Add);
}

// (x op c1) op c2 is x op (c1 op c2) for an associative and commutative op
bool reassociate(Op op, Inst* a, Inst* b, u32 wordBits, Inst*& x, i64& k) {
  if (!associative(op))
    return false;
  if (isC(a))
    std::swap(a, b);
  if (!isC(b) || isC(a) || a->op != op || a->ty != IT_W)
    return false;
  Inst *y = a->args[0], *c = a->args[1];
  if (isC(y))
    std::swap(y, c);
  if (!isC(c) || isC(y))
    return false;
  x = y;
  return foldBinary(op, IT_W, c->imm, b->imm, wordBits, k);
}

bool numberable(Inst* i) {
  if (i->dead)
    return false;
  Op o = i->op;
  if (o == Op::Select || o == Op::FMA)
    return i->args.n == 3;
  if (i->args.n > 2)
    return false;
  if (o == Op::Const || o == Op::Slot || o == Op::Global || o == Op::Func)
    return true;
  if (!i->args.n)
    return false;
  return (o >= Op::Add && o <= Op::ZExt) || (o >= Op::FAdd && o <= Op::Bitcast) || o == Op::Ext64 ||
         o == Op::Trunc64 || o == Op::MulHU || o == Op::MulHS;
}

bool commutative(Op o) {
  switch (o) {
  case Op::Add:
  case Op::Mul:
  case Op::And:
  case Op::Or:
  case Op::Xor:
  case Op::Eq:
  case Op::Ne:
  case Op::UAddSat:
  case Op::SMin:
  case Op::SMax:
  case Op::UMin:
  case Op::UMax:
  case Op::MulHU:
  case Op::MulHS:
  case Op::Clmul:
  case Op::ClmulH:
  case Op::FAdd:
  case Op::FMul:
  case Op::FEq:
  case Op::FNe:
    return true;
  default: return false;
  }
}

// constant operands compare by value, others by identity
static bool sameArg(Inst* a, Inst* b) {
  if (a == b)
    return true;
  return isC(a) && isC(b) && a->ty == b->ty && a->imm == b->imm;
}
static u64 argKey(Inst* a) {
  return isC(a) ? ((u64)a->imm * 0x9E3779B97F4A7C15ull) ^ a->ty : (u64)(uintptr_t)a * 0xC2B2AE3D27D4EB4Full;
}

static u32 effAux(const Inst* i) {
  if (i->op == Op::Crc32 || i->op == Op::FMA)
    return i->aux;
  if (i->op == Op::Add && i->args.n == 2 && !isC(i->args[0]) && !isC(i->args[1]))
    return i->aux;
  return 0;
}

u64 valueHash(Inst* i) {
  u64 h = (u64)i->op * 1000003u ^ (u64)i->ty * 7919u ^ (u64)i->imm * 31u ^ (u64)i->size << 8 ^ (u64)i->sign ^
          (u64)effAux(i) * 131u;
  if (!i->args.n)
    return h;
  if (i->args.n > 2) {
    for (Inst* a : i->args)
      h = h * 31 + argKey(a);
    return h;
  }
  u64 a0 = argKey(i->args[0]), a1 = i->args.n > 1 ? argKey(i->args[1]) : 0;
  if (commutative(i->op) && a1 < a0)
    std::swap(a0, a1);
  return h ^ a0 ^ (a1 * 31);
}

bool valueEqual(Inst* x, Inst* y) {
  if (x->op != y->op || x->ty != y->ty || x->imm != y->imm || x->size != y->size || x->sign != y->sign ||
      effAux(x) != effAux(y) || x->args.n != y->args.n)
    return false;
  if (!x->args.n)
    return true;
  if (x->args.n == 1)
    return sameArg(x->args[0], y->args[0]);
  if (x->args.n > 2) {
    for (u32 k = 0; k < x->args.n; k++)
      if (!sameArg(x->args[k], y->args[k]))
        return false;
    return true;
  }
  if (sameArg(x->args[0], y->args[0]) && sameArg(x->args[1], y->args[1]))
    return true;
  return commutative(x->op) && sameArg(x->args[0], y->args[1]) && sameArg(x->args[1], y->args[0]);
}
