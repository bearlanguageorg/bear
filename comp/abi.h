// rivr - C calling conventions of the targets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "ir.h"

// A parameter or result: a scalar of IR type ty (and C size bytes), or an aggregate (ty
// IT_VOID) of size bytes with its scalar fields (leaves) in order; those of
// unions overlap.
enum AbiKind : u8 { AK_INT,
                    AK_UINT,
                    AK_FLOAT };
// field: one of the aggregate's own fields, not in an inner struct or array;
// in: within an array (1) or a union (2), integers to SPARC V9
struct AbiLeaf {
  u32 off;
  u8 size;
  u8 kind;
  bool field = true;
  u8 in = 0;
};
struct AbiArg {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  u8 ty = IT_VOID;
  u32 size = 0;
  u32 align = 0;        // of the aggregate (AAPCS32 places 8-byte aligned ones at even registers)
  bool unions = false;  // holds a union
  bool multi = false;   // several results: each in its own register, like arguments
  bool ptr = false;     // a pointer scalar
  Vec<AbiLeaf> leaves;
};

// How it passes: as IR values (pieces) of type ty, loaded from offset off
// of an aggregate with size bytes (sign extended), shifted right by shift
// bits (big-endian aggregates right-justified in a register); or by
// reference, one pointer piece to a copy.
struct AbiPiece {
  u8 ty;
  u8 size;
  bool sign;
  u8 shift;
  u32 off;
};
struct AbiPart {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  bool indirect = false;
  Vec<AbiPiece> pieces;
};

// The signature as IR values: the hidden result pointer (sret) first,
// then the parameters' pieces; a result through sret is the pointer
// (retPtr, x86-64) or nothing. Locations are per word after
// legalization (a 64-bit piece on a 32-bit target has two, low first),
// locFirst the first of each piece; argStack the stack argument bytes.
struct AbiSig {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  bool sret = false, retPtr = false;
  Vec<AbiPart> params;
  AbiPart ret;
  Vec<ArgLoc> locs, rets;
  Vec<u32> locFirst;
  u32 argStack = 0, pop = 0;
};

void abiSignature(const IRModule& M, const Vec<AbiArg>& params, const AbiArg& ret, AbiSig& sig);
// internal non-escaping i386 functions: up to 3 integer words in eax, edx, ecx
void i386Regparm(IRModule& M);
