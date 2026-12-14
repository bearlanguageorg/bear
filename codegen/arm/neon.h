// rivr - shared NEON widening/narrowing pattern recognition (arm and arm32)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/isel.h"

struct NeonShrn {
  static constexpr bool zeroInit = true;
  Inst* src = nullptr;
  u8 shift = 0, round = 0, sat = 0;
};

RIVR_NOINLINE inline bool neonSplatConst(Inst* x, u32 bits, u64 want) {
  if (x->op != ::Op::VSplat || !ISel::isC(x->args[0]))
    return false;
  u64 mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
  return ((u64)x->args[0]->imm & mask) == (want & mask);
}

// match shrn / rshrn: right shift (with optional rounding add) feeding a narrowing store
RIVR_NOINLINE inline bool neonMatchShrn(Inst* val, Block* b, u32 nbBits, Vec<u8>& skip, NeonShrn& out) {
  if ((val->op != ::Op::ShrL && val->op != ::Op::ShrA) || val->bb != b || ISel::realUsers(val) != 1 ||
      !ISel::isC(val->args[1]))
    return false;
  i64 sh = val->args[1]->imm;
  if (sh < 1 || sh > (i64)nbBits)
    return false;
  Inst* src = val->args[0];
  u8 rnd = 0;
  if (src->op == ::Op::Add && src->bb == b && ISel::realUsers(src) == 1) {
    u64 half = 1ull << (sh - 1);
    for (u32 j = 0; j < 2; j++)
      if (neonSplatConst(src->args[j], 2 * nbBits, half)) {
        skip[src->id] = 1;
        src = src->args[1 - j];
        rnd = 1;
        break;
      }
  }
  skip[val->id] = 1;
  out = NeonShrn{src, (u8)sh, rnd, 0};
  return true;
}

// match UMin (or SMin when allowSMin) clamping a value to (1 << dstBits) - 1
RIVR_NOINLINE inline Inst* neonMatchClamp(Inst* val, Block* b, u32 dstBits, bool allowSMin = false) {
  if ((val->op != ::Op::UMin && (!allowSMin || val->op != ::Op::SMin)) || val->bb != b || ISel::realUsers(val) != 1)
    return nullptr;
  u64 lim = (1ull << dstBits) - 1;
  u32 srcBits = 8 * laneBytes(val->ty);
  for (u32 j = 0; j < 2; j++)
    if (neonSplatConst(val->args[j], srcBits, lim))
      return val->args[1 - j];
  return nullptr;
}

// whether x (a narrow load, field, unpack, or constant splat) fits in narrow
// width N = 8 << (L - 1) with signedness sgn (0 unsigned, 1 signed)
RIVR_NOINLINE inline bool neonNarrowFit(Inst* x, u32 L, bool sgn) {
  u32 N = 8u << (L - 1);
  if (x->op == ::Op::VLoad || x->op == ::Op::VField || x->op == ::Op::VUnpack) {
    u32 s = (u32)__builtin_ctz(x->size);
    if (s >= L)
      return false;
    return s < L - 1 ? (sgn || !x->sign) : (bool)x->sign == sgn;
  }
  if (x->op == ::Op::VSplat && ISel::isC(x->args[0])) {
    u64 mask = 2 * N >= 64 ? ~0ull : (1ull << (2 * N)) - 1;
    u64 v = (u64)x->args[0]->imm & mask;
    if (!sgn)
      return v < (1ull << N);
    i64 sv = (i64)(v << (64 - 2 * N)) >> (64 - 2 * N);
    return sv >= -(1ll << (N - 1)) && sv < (1ll << (N - 1));
  }
  return false;
}
