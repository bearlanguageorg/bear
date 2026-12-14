// rivr - algebraic simplification and value numbering keys, shared by IR
// construction and the optimizer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "fold.h"

u64 knownZeroBits(Inst* i, u32 wordBits, u32 depth = 0);

// a binary operation that needs no instruction: an existing value or a constant
struct Simplified {
  Inst* value = nullptr;
  bool known = false;
  i64 k = 0;
};
// imm is the width of RotL and RotR
bool simplifyBinary(Op op, Inst* a, Inst* b, u32 wordBits, Simplified& s, u32 imm = 0);
bool commutative(Op o);
// x and the constant k when op a, b is x op k by reassociation
bool reassociate(Op op, Inst* a, Inst* b, u32 wordBits, Inst*& x, i64& k);
bool associative(Op o);
// x in y out x in z is x in (y out z)
bool distributes(Op in, Op out);

// pure instructions without memory access, equal ones compute the same value
inline bool numberable(Inst* i) {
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
inline u64 valueArgKey(Inst* a) {
  return a->op == Op::Const ? ((u64)a->imm * 0x9E3779B97F4A7C15ull) ^ a->ty
                            : ((u64)(uintptr_t)a >> 3) * 0xC2B2AE3D27D4EB4Full;
}

inline u32 valueEffAux(const Inst* i) {
  if (i->op == Op::Crc32 || i->op == Op::FMA)
    return i->aux;
  if (i->op == Op::Add && i->args.n == 2 && i->args[0]->op != Op::Const && i->args[1]->op != Op::Const)
    return i->aux;
  return 0;
}

inline u64 valueHash(Inst* i) {
  u64 h = (u64)i->op * 1000003u ^ (u64)i->ty * 7919u ^ (u64)i->imm * 31u ^ (u64)i->size << 8 ^ (u64)i->sign ^
          (u64)valueEffAux(i) * 131u;
  if (!i->args.n)
    return h;
  if (i->args.n > 2) {
    for (Inst* a : i->args)
      h = h * 31 + valueArgKey(a);
    return h;
  }
  u64 a0 = valueArgKey(i->args[0]), a1 = i->args.n > 1 ? valueArgKey(i->args[1]) : 0;
  if (i->args.n > 1 && a1 < a0 && commutative(i->op))
    std::swap(a0, a1);
  return h ^ a0 ^ (a1 * 31);
}
bool valueEqual(Inst* x, Inst* y);
