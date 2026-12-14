// rivr - affine induction-variable analysis and alias disambiguation helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "ir.h"

// symbolic invariant term f * v in a linear IV expression
struct SymTerm {
  Inst* v;
  i64 f;
};

// affine expression: base + scale * iv + offset (with optional IV stride)
struct Affine {
  Inst* base = nullptr;
  Inst* iv = nullptr;
  i64 stride = 0;
  i64 scale = 0;
  i64 offset = 0;
  bool extra = false;
};

// address decomposed into base + (idx << sh) + off
struct ScaledAddr {
  Inst* base = nullptr;
  Inst* idx = nullptr;
  u32 sh = 0;
  i64 off = 0;
};

// constant or fixed object address, valid anywhere in the function
inline bool fixedAddr(Inst* v) { return v->op == Op::Const || v->op == Op::Global || v->op == Op::Slot; }
inline bool isObject(Inst* x) { return x && (x->op == Op::Slot || x->op == Op::Global); }
inline bool sameObject(Inst* a, Inst* b) {
  return a == b || (isObject(a) && isObject(b) && a->op == b->op && a->imm == b->imm);
}
inline bool distinctObjects(Inst* a, Inst* b) { return a && b && (a->op != b->op || a->imm != b->imm); }
bool sameAddr(Inst* a, Inst* b);
inline bool sameBase(Inst* a, Inst* b) { return a == b || (a && b && sameAddr(a, b)); }

// whether [offA, offA + szA) and [offB, offB + szB) overlap (0: unknown size)
inline bool constOffsetsOverlap(i64 offA, u32 szA, i64 offB, u32 szB) {
  return !szA || !szB || ((__int128)offA < (__int128)offB + szB && (__int128)offB < (__int128)offA + szA);
}

// whether accesses of sizes szA and szB at offset difference dk = offA - offB
// are provably disjoint modulo period > 0
inline bool modDisjoint(i64 dk, u64 period, u32 szA, u32 szB) {
  if (!szA || !szB || !period || period > (u64)INT64_MAX || period < (u64)szA + szB)
    return false;
  i64 r = dk % (i64)period;
  u64 rd = (period & (period - 1)) == 0 ? (u64)dk & (period - 1) : (u64)(r < 0 ? r + (i64)period : r);
  return rd >= szB && period - rd >= szA;
}

// peel a constant Mul/Shl scale factor from e into inner * fac
bool constScale(const Inst* e, Inst*& inner, i64& fac, u32 maxSh, bool commMul, bool maskSh = false);
// peel constant Add terms from x into off
Inst* peelConst(Inst* x, i64& off);
// decompose a into base + (idx << sh) + off
ScaledAddr decomposeScaledAddr(Inst* a, bool allowUnscaled = false);

// decompose e as base + scale * iv + offset (at most one invariant base, overflow-checked offset)
bool decomposeAffine(Inst* e, Inst* iv, const Vec<u8>& inLoop, Affine& out, u32 maxDepth = 8);
// decompose e as scale * iv + offset + sum(f * v) where step is iv + stepVal
bool decomposeLinear(Inst* e, Inst* iv, Inst* step, Affine& out, const Vec<u8>* inLoop = nullptr, Vec<SymTerm>* sym = nullptr,
                     u32 depth = 0);
// decompose e as an index term of iv with scale > 0 and canonicalized invariant terms sym
bool decomposeIVTerm(Inst* e, Inst* iv, Inst* step, const Vec<u8>& inLoop, Affine& out, Vec<SymTerm>& sym);
// decompose t as scale * iv + offset for strided vector addresses, optionally marking role[t->id] = 2
bool decomposeStridedIndex(Inst* t, Inst* iv, bool (*inLoop)(Inst*, void*), void* ctx, Affine& out, Vec<u8>* role = nullptr,
                           u32 depth = 8);
// decompose t as (+/-iv) + offset + optional invariant base, marking role[t->id] = 2
bool decomposeUnitIndex(Inst* t, Inst* iv, i32 sign, bool (*isInv)(Inst*, void*), void* ctx, Affine& out, Vec<u8>* role = nullptr,
                        u32 depth = 4);
// constant byte stride of a pointer phi or inv + scale * iv in loop header H (0 if none)
i64 loopStride(Inst* x, Block* H, const Vec<u8>& inLoop);

// alias disambiguation helpers
bool noSlotRef(Inst* x);
bool derivedFromArg(Inst* a, u32 depth = 0);
// false when bases a and b are provably disjoint objects (or b is read-only when bReadOnlyOk)
bool mayAliasBase(const IRModule& M, Inst* a, Inst* b, bool bReadOnlyOk = false);
// largest power-of-2 factor (up to 64) known to divide x
u64 pow2Align(Inst* x, u32 depth = 4);
// decompose p = root + align * K + modOff (mod align) for GCD non-aliasing in block B
void modAddrInfo(Inst* p, Block* B, Inst*& root, i64& modOff, u64& align, u32 depth = 6);
// whether accesses of sizes szA, szB and TBAA classes tcA, tcB at addresses a, b in block B may alias
bool mayAliasBlock(const IRModule& M, Block* B, Inst* a, u32 szA, u8 tcA, Inst* b, u32 szB, u8 tcB);
