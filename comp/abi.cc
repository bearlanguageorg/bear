// rivr - C calling conventions of the targets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Where every argument and result goes, scalars and aggregates, after the
// psABI of each target: System V x86-64 (eightbyte classes INTEGER, SSE,
// MEMORY), AAPCS64 (homogeneous float aggregates, composites up to 16 bytes
// in registers, larger by reference, x8 for indirect results), RISC-V
// LP64D (flattened structs of one or two fields in float registers, the
// integer convention otherwise, half in a register and half on the stack
// at the end), 64-bit PowerPC ELFv2 (the parameter save area, doubleword k
// in r3+k, homogeneous float aggregates in f1-f13) and 32-bit PowerPC
// System V (aggregates by reference and returned through memory), IA-64
// software conventions (eight argument slots in out0-7, floats and
// homogeneous float aggregates in f8-f15 taking their slots, the rest at
// 16(sp); results in r8-r11 or f8-f15, larger ones through memory at r8),
// AAPCS32 with the VFP variant (s0-s15 back-filled for floats, doubles and
// homogeneous float aggregates, r0-r3 for words, even pairs for 8-byte
// aligned ones, composites split between r0-r3 and the stack), Alpha
// (six argument slots, $16-$21 or $f16-$f21 by the word's class, the rest at
// 0(sp); aggregates by value as words in the slots, a record of one float as
// that float, as GCC gives it the float's mode; results in $0 or $f0,
// aggregates through memory at $16), MIPS o32 (the argument words as a
// memory image with a0-a3 for the first four, at most two leading floats in
// f12 and f14, aggregates returned through memory) and n64 (eight doubleword
// slots, a float in f12+k for slot k, also an aggregate's doubles; one or two
// float fields returned in f0 and f2, up to 16 bytes in v0 and v1), SPARC V8 (all words, floats too,
// in %o0-%o5 then the stack, 64-bit pairs high word first and unaligned,
// aggregates by reference and returned through the hidden word at 64(%sp))
// and SPARC V9 (16 slots, %o0-%o5 then the stack, float scalars and struct
// fields in %f by position, struct words with other data in the integer
// slots, unions there as a whole; up to 32 bytes returned in registers),
// Linux m68k (as GCC implements it, the compatibility reference: everything
// on the stack in words, aggregates as their memory image, below a word
// right-justified; results in d0/d1 or fp0, pointers in a0 as well,
// aggregates of 1, 2, 4 or 8 bytes in d0/d1, one float field in fp0, others
// through memory at a1), the PA-RISC 32-bit runtime (four argument words in
// r26-r23, floats in fr4-fr7, aggregates up to 8 bytes right-justified,
// larger by reference, results in r28/r29 or fr4, a result address in r28),
// Linux SH-4 (as GCC implements it, the compatibility reference: words in
// r4-r7, singles in fr4-fr11 with the pair's halves swapped on little
// endian, doubles in dr4-dr10; an argument that does not fit whole into the
// rest goes on the stack, the later ones may still take registers;
// aggregates as words, a record of one float as that float; results in
// r0/r1, fr0 or dr0, aggregates of an integer mode there, others through
// memory at r2), Linux/i860 (as the i860 port's GCC implements it: words in
// r16-r27, 64-bit pairs in the next two unaligned, floats in the words
// f8-f15, doubles at an even one; an argument that does not fit goes to the
// stack aligned to its size, the class's registers counted on; aggregates
// always on the stack, results in r16/r17 or f8, aggregates through memory
// at r16), the PA-RISC 64-bit runtime (HP's 64-Bit Runtime Architecture for
// PA-RISC 2.0, 5.3 and 5.4: eight doubleword slots,
// r26-r19 or fr4-fr11 by position, aggregates left-justified in the
// integer slots from an even one when larger than a doubleword, split
// with the stack, none by reference; up to 16 bytes returned in r28/r29,
// larger through memory at r28), and avr-gcc
// (arguments of their size rounded up to even in registers from r25 down to
// r8, the first that does not fit and all after it on the stack unaligned;
// results of up to 8 bytes ending at r25 in 2, 4 or 8 bytes, larger ones
// through memory), and System V i386 (everything on the stack in 4-byte
// steps, aggregates as their memory image; results in eax, edx:eax or
// st(0), aggregates through memory at a hidden pointer that the callee
// pops and returns in eax). Union fields overlap;
// RISC-V never passes unions in float registers.
#include "abi.h"

namespace {

struct Abi {
  const IRModule& M;
  AbiSig& sig;
  u32 g = 0, fr = 0, st = 0;  // next integer and float register, stack bytes
  u32 dw = 0;                 // ELFv2 parameter save area doubleword, MIPS argument word or slot
  bool anyStack = false;
  bool gpr = false;   // o32: a non-float argument came first
  bool full = false;  // AVR: the rest goes on the stack
  u32 csize = 0;      // the C size of the scalar being placed, 0 unknown

  // Microsoft x64: stack arguments follow the home space of the four in registers
  Abi(const IRModule& m, AbiSig& s) : M(m), sig(s) {
    if (M.cc == CC_MS_X64)
      st = 32;
  }

  u32 ngpr() const { return M.cc == CC_SYSV_X64 ? 6 : M.cc == CC_MS_X64 ? 4
                                                                        : 8; }
  u32 nfpr() const { return M.cc == CC_ELFV2 ? 13 : 8; }
  static u32 words(u32 size) { return (size + 7) / 8; }
  // the words of an IR value after legalization
  u32 pieceWords(u8 ty) const {
    u32 b = ty == IT_I64 ? 64 : ty == IT_I32 ? 32
                                             : 0;
    return b > M.wordBits ? b / M.wordBits : 1;
  }

  RIVR_NOINLINE void loc(Vec<ArgLoc>& out, bool stack, bool fp, u32 reg, i32 off) {
    ArgLoc l;
    l.stack = stack;
    l.fp = fp;
    l.reg = (u16)reg;
    l.off = off;
    out.push(l);
    anyStack |= stack;
  }
  RIVR_NOINLINE void stackSlot(u32 bytes, bool fp) {
    loc(sig.locs, true, fp, 0, (i32)st);
    st += bytes;
  }
  static AbiPiece piece(u8 ty, u8 size, bool sign, u32 off) { return AbiPiece{ty, size, sign, 0, off}; }

  // --- aggregates ---

  // n members of s bytes: all leaves floats of one size, covering the
  // aggregate without padding, at most max members (union members overlap,
  // the largest counts, as in clang's isHomogeneousAggregate)
  RIVR_NOINLINE static u32 homogeneous(const AbiArg& a, u32 max, u32& s) {
    if (!a.leaves.n || a.leaves[0].kind != AK_FLOAT)
      return 0;
    s = a.leaves[0].size;
    u32 n = a.size / s;
    if (n > max || n * s != a.size)
      return 0;
    u64 covered = 0;
    for (const AbiLeaf& l : a.leaves) {
      if (l.kind != AK_FLOAT || l.size != s || l.off % s)
        return 0;
      covered |= 1ull << (l.off / s);
    }
    return covered == (1ull << n) - 1 ? n : 0;
  }
  RIVR_NOINLINE void floatPieces(u32 n, u32 s, AbiPart& p) {
    for (u32 k = 0; k < n; k++)
      p.pieces.push(piece(floatTy(s), (u8)s, false, k * s));
  }
  static u8 floatTy(u32 size) { return size == 2 ? (u8)IT_F16 : size == 4 ? (u8)IT_F32
                                                                          : (u8)IT_F64; }
  // the memory image as words, the last one partial
  RIVR_NOINLINE void imageWords(const AbiArg& a, AbiPart& p) {
    u32 n = words(a.size);
    for (u32 k = 0; k < n; k++) {
      AbiPiece x = piece(IT_W, 8, false, 8 * k);
      // big-endian ELFv2 aggregates below a doubleword are right-justified
      if (M.cc == CC_ELFV2 && M.bigEndian && a.size < 8)
        x.shift = (u8)(8 * (8 - a.size));
      p.pieces.push(x);
    }
  }
  // x86-64 eightbyte classes: SSE when only floats are in it, a float when
  // nothing follows one at its start
  RIVR_NOINLINE void x64Classes(const AbiArg& a, AbiPart& p, u32& ni, u32& nf) {
    ni = nf = 0;
    for (u32 e = 0; e < words(a.size); e++) {
      bool any = false, intg = false;
      u32 bytes = 0, first = ~0u;
      for (const AbiLeaf& l : a.leaves) {
        if (l.off < 8 * e || l.off >= 8 * e + 8)
          continue;
        any = true;
        intg |= l.kind != AK_FLOAT;
        if (l.off + l.size - 8 * e > bytes)
          bytes = l.off + l.size - 8 * e;
        if (l.off < first)
          first = l.off;
      }
      if (!any || intg) {
        p.pieces.push(piece(IT_W, 8, false, 8 * e));
        ni++;
        continue;
      }
      p.pieces.push(piece(bytes <= 4 && first == 8 * e ? (u8)IT_F32 : (u8)IT_F64, bytes <= 4 && first == 8 * e ? 4 : 8, false, 8 * e));
      nf++;
    }
  }
  // RISC-V: one float field, two floats, or a float and an integer; never
  // with a union
  RIVR_NOINLINE bool lp64dFlat(const AbiArg& a, AbiPart& p, u32 gfree, u32 ffree) {
    u32 n = a.leaves.n, nf = 0;
    if (!n || n > 2 || a.unions)
      return false;
    for (const AbiLeaf& l : a.leaves) {
      if (l.kind == AK_FLOAT)
        nf++;
      if (l.size > 8)
        return false;
    }
    if (!nf || nf > ffree || n - nf > gfree)
      return false;
    for (const AbiLeaf& l : a.leaves)
      if (l.kind == AK_FLOAT)
        p.pieces.push(piece(floatTy(l.size), l.size, false, l.off));
      else
        p.pieces.push(piece(IT_W, l.size, l.kind == AK_INT, l.off));
    return true;
  }

  // --- parameters ---

  RIVR_NOINLINE void param(const AbiArg& a, AbiPart& p) {
    if (a.ty != IT_VOID) {
      csize = a.size;
      scalar(a.ty, p);
      return;
    }
    switch (M.cc) {
    // 1, 2, 4 or 8 bytes in an integer register, others as a pointer to a copy
    case CC_MS_X64:
      if (a.size > 8 || (a.size & (a.size - 1))) {
        indirect(p);
        return;
      }
      if (a.size) {
        p.pieces.push(piece(IT_W, (u8)a.size, false, 0));
        place(false);
      }
      return;
    case CC_SYSV_X64: {
      u32 ni = 0, nf = 0;
      if (a.size <= 16)
        x64Classes(a, p, ni, nf);
      if (a.size > 16 || g + ni > 6 || fr + nf > 8) {
        p.pieces.clear();
        imageWords(a, p);
        for (u32 k = 0; k < p.pieces.n; k++)
          stackSlot(8, false);
        return;
      }
      for (AbiPiece& x : p.pieces)
        place(isFloatTy(x.ty));
      return;
    }
    case CC_AAPCS64: {
      u32 s;
      if (u32 n = homogeneous(a, 4, s)) {
        if (fr + n <= 8) {
          floatPieces(n, s, p);
          for (u32 k = 0; k < n; k++)
            place(true);
          return;
        }
        fr = 8;
        imageWords(a, p);
        for (u32 k = 0; k < p.pieces.n; k++)
          stackSlot(8, false);
        return;
      }
      if (a.size > 16) {
        indirect(p);
        return;
      }
      imageWords(a, p);
      if (g + p.pieces.n <= 8) {
        for (u32 k = 0; k < p.pieces.n; k++)
          place(false);
        return;
      }
      g = 8;
      for (u32 k = 0; k < p.pieces.n; k++)
        stackSlot(8, false);
      return;
    }
    case CC_LP64D:
      if (lp64dFlat(a, p, 8 - (g < 8 ? g : 8), 8 - (fr < 8 ? fr : 8))) {
        for (AbiPiece& x : p.pieces)
          place(isFloatTy(x.ty));
        return;
      }
      if (a.size > 16) {
        indirect(p);
        return;
      }
      imageWords(a, p);
      for (u32 k = 0; k < p.pieces.n; k++)
        place(false);
      return;
    case CC_ELFV2: {
      u32 s, n = homogeneous(a, 8, s), dw0 = dw;
      if (n) {
        // members beyond f13 go to their place in the save area
        floatPieces(n, s, p);
        for (u32 k = 0; k < n; k++) {
          if (fr < 13)
            loc(sig.locs, false, true, fr++, 0);
          else {
            loc(sig.locs, true, true, 0, (i32)(32 + 8 * dw0 + k * s));
            sig.locs.back().single = s == 4;
          }
        }
        dw += words(a.size);
        return;
      }
      imageWords(a, p);
      for (u32 k = 0; k < p.pieces.n; k++) {
        if (dw < 8)
          loc(sig.locs, false, false, dw, 0);
        else
          loc(sig.locs, true, false, 0, (i32)(32 + 8 * dw));
        dw++;
      }
      return;
    }
    case CC_IA64: {
      u32 s, n = homogeneous(a, 8, s), w = words(a.size);
      if (n && fr + n <= 8 && dw + w <= 8) {
        floatPieces(n, s, p);
        for (u32 k = 0; k < n; k++)
          loc(sig.locs, false, true, fr++, 0);
        dw += w;
        return;
      }
      imageWords(a, p);
      for (u32 k = 0; k < p.pieces.n; k++)
        ia64Slot(false);
      return;
    }
    case CC_AAPCS32: {
      u32 s, n = homogeneous(a, 4, s);
      if (n) {
        floatPieces(n, s, p);
        i32 r = vfpAlloc(n, s);
        u32 w = (s + 3) / 4;
        for (u32 k = 0; k < n; k++) {
          if (r >= 0) {
            vfpLoc(sig.locs, (u32)r + k * w, s);
            continue;
          }
          if (!k)
            st = (u32)alignUp(st, s);
          loc(sig.locs, true, true, 0, (i32)st);
          sig.locs.back().single = s <= 4;
          st += s;
        }
        return;
      }
      u32 w = (a.size + 3) / 4;
      for (u32 k = 0; k < w; k++)
        p.pieces.push(piece(IT_W, 4, false, 4 * k));
      aapcsCore(w, a.align >= 8);
      return;
    }
    case CC_ALPHA: {
      u32 s;
      if (!a.unions && homogeneous(a, 1, s)) {
        floatPieces(1, s, p);
        alphaSlot(true);
        return;
      }
      imageWords(a, p);
      for (u32 k = 0; k < p.pieces.n; k++)
        alphaSlot(false);
      return;
    }
    case CC_O32: {
      // the memory image's words, an 8-byte aligned aggregate at an even one
      dw = (u32)alignUp(dw, a.align >= 8 ? 2 : 1);
      gpr = true;
      for (u32 k = 0; k < (a.size + 3) / 4; k++) {
        p.pieces.push(piece(IT_W, 4, false, 4 * k));
        o32Word(false);
      }
      return;
    }
    case CC_N64:
      // doubles filling a doubleword in the float register of their slot
      for (u32 k = 0; k < words(a.size); k++) {
        bool d = false;
        for (const AbiLeaf& l : a.leaves)
          d |= !a.unions && l.field && l.kind == AK_FLOAT && l.size == 8 && l.off == 8 * k;
        p.pieces.push(piece(d ? (u8)IT_F64 : (u8)IT_W, 8, false, 8 * k));
        n64Slot(d);
      }
      return;
    case CC_SPARC64:
      if (a.size > 16) {
        indirect(p);
        return;
      }
      sparc64Agg(a, p, dw, 16, true);
      dw += words(a.size);
      return;
    case CC_M68K:
      m68kImage(a, p);
      for (u32 k = 0; k < p.pieces.n; k++) {
        loc(sig.locs, true, false, 0, (i32)st);
        st += 4;
      }
      return;
    // PA-RISC 32-bit: up to 8 bytes right-justified in a word or an
    // aligned word pair, larger ones by reference
    case CC_PA32: {
      if (!a.size || a.size > 8) {
        indirect(p);
        return;
      }
      u32 n = a.size > 4 ? 8 : 4;
      AbiPiece x = piece(n == 8 ? (u8)IT_I64 : (u8)IT_W, (u8)n, false, 0);
      x.shift = (u8)(8 * (n - a.size));
      p.pieces.push(x);
      pa32(x.ty);
      return;
    }
    case CC_SH4: {
      // gcc gives a record of one float that float's mode
      u32 s;
      if (!a.unions && homogeneous(a, 1, s)) {
        floatPieces(1, s, p);
        sh4Float(s == 4);
        return;
      }
      u32 w = (a.size + 3) / 4;
      for (u32 k = 0; k < w; k++)
        p.pieces.push(piece(IT_W, 4, false, 4 * k));
      sh4Words(w);
      return;
    }
    // the memory image, aligned to at least a word and at most 16 bytes
    case CC_I860: {
      st = (u32)alignUp(st, a.align < 4 ? 4 : a.align > 16 ? 16
                                                           : a.align);
      for (u32 k = 0; k < (a.size + 3) / 4; k++) {
        p.pieces.push(piece(IT_W, 4, false, 4 * k));
        loc(sig.locs, true, false, 0, (i32)st);
        st += 4;
      }
      return;
    }
    // PA-RISC 64-bit: the doublewords in the integer slots, more than one
    // from an even slot
    case CC_PA64:
      if (!a.size) {
        indirect(p);
        return;
      }
      imageWords(a, p);
      if (p.pieces.n > 1)
        dw += dw & 1;
      for (u32 k = 0; k < p.pieces.n; k++)
        pa64Slot(false);
      return;
    case CC_AVR:
      avrImage(a.size, p);
      avr(a.size);
      return;
    case CC_I386:
      for (u32 k = 0; k < (a.size + 3) / 4; k++) {
        p.pieces.push(piece(IT_W, 4, false, 4 * k));
        loc(sig.locs, true, false, 0, (i32)st);
        st += 4;
      }
      return;
    case CC_BFIN:
      for (u32 k = 0; k < (a.size + 3) / 4; k++) {
        p.pieces.push(piece(IT_W, a.size < 4 ? (u8)a.size : 4, false, 4 * k));
        bfinWord(g++);
      }
      return;
    default:  // CC_PPC32, CC_SPARC32
      indirect(p);
      return;
    }
  }
  // PA-RISC 64-bit: slot dw in r26-dw or fr4+dw, then the stack; off is the
  // byte offset in the argument block (its first 64 bytes the slots' home)
  RIVR_NOINLINE void pa64Slot(bool fp) {
    if (dw < 8)
      loc(sig.locs, false, fp, dw, 0);
    else
      loc(sig.locs, true, fp, 0, (i32)(8 * dw));
    dw++;
  }
  // Blackfin: first 3 words in R0-R2, rest on stack past the 12-byte home area
  RIVR_NOINLINE void bfinWord(u32 k) {
    if (k < 3)
      loc(sig.locs, false, false, k, 0);
    else
      loc(sig.locs, true, false, 0, (i32)(4 * k));
  }
  // AAPCS32 with the VFP variant: the s registers s0-s15 taken so far
  // (d0-d7 their pairs), back-filled; a candidate that finds no room takes
  // all of them and goes on the stack (rules C.1, C.2)
  u32 vfp = 0;
  RIVR_NOINLINE i32 vfpAlloc(u32 n, u32 s) {
    u32 w = (s + 3) / 4, mask = (1u << (n * w)) - 1;
    for (u32 r = 0; r + n * w <= 16; r += w)
      if (!(vfp & mask << r)) {
        vfp |= mask << r;
        return (i32)r;
      }
    vfp = 0xffff;
    return -1;
  }
  // a float location: reg is the s register (of a double the even one)
  RIVR_NOINLINE void vfpLoc(Vec<ArgLoc>& out, u32 r, u32 s) {
    loc(out, false, true, r, 0);
    out.back().single = s <= 4;
  }
  // n words in r0-r3 from the NCRN (an even one for 8-byte alignment),
  // split with the stack while nothing is on it, else on the stack (C.3-C.8)
  RIVR_NOINLINE void aapcsCore(u32 n, bool align8) {
    if (align8)
      g += g & 1;
    if (g + n <= 4) {
      for (u32 k = 0; k < n; k++)
        loc(sig.locs, false, false, g++, 0);
      return;
    }
    u32 k = 0;
    if (g < 4 && !st)
      for (; g < 4; k++)
        loc(sig.locs, false, false, g++, 0);
    g = 4;
    if (align8 && !k)
      st = (u32)alignUp(st, 8);
    for (; k < n; k++) {
      loc(sig.locs, true, false, 0, (i32)st);
      st += 4;
    }
  }
  RIVR_NOINLINE void aapcs32(u8 t) {
    if (!isFloatTy(t)) {
      aapcsCore(t == IT_I64 ? 2 : 1, t == IT_I64);
      return;
    }
    u32 s = t == IT_F32 || t == IT_F16 ? 4 : 8;
    i32 r = vfpAlloc(1, s);
    if (r >= 0) {
      vfpLoc(sig.locs, (u32)r, s);
      return;
    }
    st = (u32)alignUp(st, s);
    loc(sig.locs, true, true, 0, (i32)st);
    sig.locs.back().single = s == 4;
    st += s;
  }
  // the next of the six argument slots, then the stack words
  RIVR_NOINLINE void alphaSlot(bool fp) {
    if (dw < 6)
      loc(sig.locs, false, fp, dw, 0);
    else
      loc(sig.locs, true, fp, 0, (i32)(8 * (dw - 6)));
    dw++;
  }
  // o32: argument word dw, a0-a3 or the stack above their 16-byte home area
  RIVR_NOINLINE void o32Word(bool fp) {
    if (dw < 4)
      loc(sig.locs, false, fp, dw, 0);
    else
      loc(sig.locs, true, fp, 0, (i32)(4 * dw));
    dw++;
  }
  // n64: slot dw, a0-a7 or f12-f19 by position, then the stack
  RIVR_NOINLINE void n64Slot(bool fp) {
    if (dw < 8)
      loc(sig.locs, false, fp, dw, 0);
    else
      loc(sig.locs, true, fp, 0, (i32)(8 * (dw - 8)));
    dw++;
  }
  // o32 scalars: up to two leading floats in f12 and f14 (reg 0 and 2), the
  // others in their words; 64-bit values in an aligned pair, in memory order
  RIVR_NOINLINE void o32(u8 t, AbiPiece& x) {
    bool fp = isFloatTy(t), wide = t == IT_I64 || t == IT_F64;
    if (wide)
      dw = (u32)alignUp(dw, 2);
    if (fp && !gpr && fr < 2) {
      loc(sig.locs, false, true, 2 * fr++, 0);
      dw += wide ? 2 : 1;
      return;
    }
    gpr = true;
    if (fp && dw < 4)
      x.ty = wide ? (u8)IT_I64 : (u8)IT_W;
    if (x.ty != IT_I64) {
      o32Word(fp && dw >= 4);
      dw += x.ty == IT_F64;
      return;
    }
    u32 lo = M.bigEndian ? 1 : 0;
    if (dw < 4) {
      loc(sig.locs, false, false, dw + lo, 0);
      loc(sig.locs, false, false, dw + 1 - lo, 0);
    } else {
      loc(sig.locs, true, false, 0, (i32)(4 * (dw + lo)));
      loc(sig.locs, true, false, 0, (i32)(4 * (dw + 1 - lo)));
    }
    dw += 2;
  }
  // SPARC V9: a float field of a struct (not within an array or union)
  // in the float register of its offset in slots below 16; the words with
  // any other data, or past those slots, in the integer slots; slot s0 on
  // (results from 0, none on the stack); integer words first, the float
  // fields stored over them
  static bool sparcFloat(const AbiLeaf& l) { return l.kind == AK_FLOAT && l.size >= 4 && !l.in && !(l.off % l.size); }
  RIVR_NOINLINE void sparc64Agg(const AbiArg& a, AbiPart& p, u32 s0, u32 fpSlots, bool arg) {
    u32 n = words(a.size);
    for (u32 k = 0; k < n; k++) {
      bool any = false;
      for (const AbiLeaf& l : a.leaves)
        if (l.off / 8 == k)
          any |= !sparcFloat(l) || s0 + k >= fpSlots;
      if (!any)
        continue;
      p.pieces.push(piece(IT_W, 8, false, 8 * k));
      if (arg)
        sparc64Int(s0 + k);
    }
    for (const AbiLeaf& l : a.leaves) {
      if (!sparcFloat(l) || s0 + l.off / 8 >= fpSlots)
        continue;
      p.pieces.push(piece(floatTy(l.size), l.size, false, l.off));
      if (arg)
        loc(sig.locs, false, true, 2 * s0 + l.off / 4, 0);
    }
  }
  void sparc64Int(u32 s) {
    if (s < 6)
      loc(sig.locs, false, false, s, 0);
    else
      loc(sig.locs, true, false, 0, (i32)(128 + 8 * s));
  }
  // SPARC V8 argument words: %o0-%o5, then 68(%sp) + 4 * word
  RIVR_NOINLINE void sparc32Word(u32 w) {
    if (w < 6)
      loc(sig.locs, false, false, w, 0);
    else
      loc(sig.locs, true, false, 0, (i32)(68 + 4 * w));
  }
  // m68k: an aggregate's memory image in words, one below a word
  // right-justified (gcc's padding downward on big-endian targets)
  RIVR_NOINLINE void m68kImage(const AbiArg& a, AbiPart& p) {
    for (u32 k = 0; k < (a.size + 3) / 4; k++) {
      AbiPiece x = piece(IT_W, 4, false, 4 * k);
      if (a.size < 4)
        x.shift = (u8)(8 * (4 - a.size));
      p.pieces.push(x);
    }
  }
  // m68k: words, singles and doubles on the stack in 4-byte steps, a
  // 64-bit pair high word first (two locations, low word first)
  RIVR_NOINLINE void m68k(u8 t) {
    if (t == IT_I64) {
      loc(sig.locs, true, false, 0, (i32)st + 4);
      loc(sig.locs, true, false, 0, (i32)st);
      st += 8;
      return;
    }
    loc(sig.locs, true, isFloatTy(t), 0, (i32)st);
    st += t == IT_F64 ? 8 : 4;
  }
  // SH-4: n words in r4 + g on, all of them, else on the stack (a later
  // argument may still take the registers left); reg is the register
  RIVR_NOINLINE void sh4Words(u32 n) {
    if (g + n <= 4) {
      for (u32 k = 0; k < n; k++)
        loc(sig.locs, false, false, 4 + g++, 0);
      return;
    }
    for (u32 k = 0; k < n; k++) {
      loc(sig.locs, true, false, 0, (i32)st);
      st += 4;
    }
  }
  // SH-4 floats, fr counts singles: a single in fr4 + (fr ^ 1), a double in
  // the next even pair (sh_round_reg while below fr12), else on the stack
  RIVR_NOINLINE void sh4Float(bool single) {
    if (single && fr < 8) {
      loc(sig.locs, false, true, 4 + (fr++ ^ 1), 0);
      sig.locs.back().single = true;
      return;
    }
    u32 r = fr < 8 ? fr + (fr & 1) : fr;
    if (!single && r + 2 <= 8) {
      loc(sig.locs, false, true, 4 + r, 0);
      fr = r + 2;
      return;
    }
    loc(sig.locs, true, true, 0, (i32)st);
    sig.locs.back().single = single;
    st += single ? 4 : 8;
  }
  // i860: n words in the class's next registers (f8-f15 by words, doubles
  // even), else on the stack aligned to the size; a pair low word first
  RIVR_NOINLINE void i860(u8 t) {
    bool fp = isFloatTy(t);
    u32 n = t == IT_I64 || t == IT_F64 ? 2 : 1, &c = fp ? fr : g;
    u32 at = fp ? (u32)alignUp(c, n) : c;
    c = at + n;
    if (at + n <= (fp ? 8u : 12u)) {
      for (u32 k = 0; k < (fp ? 1 : n); k++)
        loc(sig.locs, false, fp, at + k, 0);
      return;
    }
    st = (u32)alignUp(st, 4 * n);
    for (u32 k = 0; k < (fp ? 1 : n); k++)
      loc(sig.locs, true, fp, 0, (i32)st + 4 * k);
    st += 4 * n;
  }
  // AVR: the memory image in words of two bytes, the last one partial
  RIVR_NOINLINE void avrImage(u32 size, AbiPart& p) {
    for (u32 k = 0; k < size; k += 2)
      p.pieces.push(piece(IT_W, size - k >= 2 ? 2 : 1, false, k));
  }
  // AVR: size bytes in a word per register pair, low first, from r(26 - g
  // - size rounded up) of the 18 argument bytes r8-r25; else on the stack
  RIVR_NOINLINE void avr(u32 size) {
    u32 n = (size + 1) & ~1u;
    if (!full && g + n <= 18) {
      for (u32 k = 0; k < n / 2; k++)
        loc(sig.locs, false, false, (26 - g - n) / 2 + k, 0);
      g += n;
      full = g == 18;
      return;
    }
    full = true;
    for (u32 k = 0; k < size; k += 2) {
      loc(sig.locs, true, false, 0, (i32)(st + k));
      sig.locs.back().byte = size - k == 1;
    }
    st += size;
  }
  // the next argument slot: out0-7 (floats in the next of f8-f15), then
  // the stack words after the 16-byte scratch area
  RIVR_NOINLINE void ia64Slot(bool fp) {
    if (dw < 8)
      loc(sig.locs, false, fp, fp ? fr++ : dw, 0);
    else
      loc(sig.locs, true, fp, 0, (i32)(8 * (dw - 8)));
    dw++;
  }
  // a pointer to a copy
  RIVR_NOINLINE void indirect(AbiPart& p) {
    p.indirect = true;
    scalar(IT_W, p);
  }
  // the next register of a class, else a stack word
  RIVR_NOINLINE void place(bool fp) {
    // Microsoft x64: an argument's position selects the register of either class
    if (M.cc == CC_MS_X64) {
      if (g < ngpr())
        loc(sig.locs, false, fp, g++, 0);
      else
        stackSlot(8, fp);
      return;
    }
    if (fp ? fr < nfpr() : g < ngpr()) {
      loc(sig.locs, false, fp, fp ? fr++ : g++, 0);
      return;
    }
    stackSlot(8, fp);
  }
  RIVR_NOINLINE void scalar(u8 ty, AbiPart& p) {
    bool fp = isFloatTy(ty);
    AbiPiece x = piece(ty, ty == IT_F16 ? 2 : ty == IT_F32 ? 4
                                                           : 8,
                       false, 0);
    switch (M.cc) {
    case CC_LP64D:
      // floats past the float registers take integer registers
      if (fp && fr >= 8 && g < 8) {
        x.ty = IT_W;
        p.pieces.push(x);
        place(false);
        return;
      }
      p.pieces.push(x);
      place(fp);
      return;
    case CC_ELFV2:
      p.pieces.push(x);
      if (fp ? fr < 13 : dw < 8)
        loc(sig.locs, false, fp, fp ? fr++ : dw, 0);
      else {
        loc(sig.locs, true, fp, 0, (i32)(32 + 8 * dw + (M.bigEndian && ty == IT_F32 ? 4 : 0)));
        sig.locs.back().single = ty == IT_F32;
      }
      dw++;
      return;
    case CC_PPC32:
      p.pieces.push(x);
      ppc32(ty);
      return;
    case CC_M68K:
      p.pieces.push(x);
      m68k(ty);
      return;
    case CC_SH4:
      p.pieces.push(x);
      if (fp)
        sh4Float(ty == IT_F32 || ty == IT_F16);
      else
        sh4Words(ty == IT_I64 ? 2 : 1);
      return;
    case CC_I860:
      p.pieces.push(x);
      i860(ty);
      return;
    // a pair low word first, doubles at 4-byte alignment
    case CC_I386:
      p.pieces.push(x);
      for (u32 k = 0; k < (ty == IT_I64 ? 2u : 1u); k++)
        loc(sig.locs, true, fp, 0, (i32)st + 4 * k);
      st += ty == IT_I64 || ty == IT_F64 ? 8 : 4;
      return;
    case CC_BFIN:
      if (fp)
        x.ty = ty == IT_F32 || ty == IT_F16 ? (u8)IT_W : (u8)IT_I64;
      p.pieces.push(x);
      if (x.ty == IT_I64) {
        bfinWord(g);
        bfinWord(g + 1);
        g += 2;
      } else
        bfinWord(g++);
      return;
    case CC_AVR: {
      p.pieces.push(x);
      u32 s = csize ? csize : ty == IT_I64 || ty == IT_F64 ? 8
                          : ty == IT_I32 || ty == IT_F32   ? 4
                                                           : 2;
      csize = 0;
      avr(s);
      return;
    }
    case CC_IA64:
      p.pieces.push(x);
      ia64Slot(fp);
      return;
    case CC_AAPCS32:
      p.pieces.push(x);
      aapcs32(ty);
      return;
    case CC_ALPHA:
      p.pieces.push(x);
      alphaSlot(fp);
      return;
    case CC_O32:
      if (ty == IT_W || ty == IT_F32)
        x.size = 4;
      o32(ty, x);
      p.pieces.push(x);
      return;
    case CC_N64:
      p.pieces.push(x);
      n64Slot(fp);
      return;
    // floats as their bits, 64-bit pairs high word first
    case CC_SPARC32:
      if (fp)
        x.ty = ty == IT_F32 || ty == IT_F16 ? (u8)IT_W : (u8)IT_I64;
      p.pieces.push(x);
      if (x.ty == IT_I64) {
        sparc32Word(g + 1);
        sparc32Word(g);
        g += 2;
      } else
        sparc32Word(g++);
      return;
    // singles right-justified in their slot, %f2s+1
    case CC_SPARC64: {
      p.pieces.push(x);
      u32 s = dw++;
      if (!fp)
        sparc64Int(s);
      else if (s < 16)
        loc(sig.locs, false, true, 2 * s + (ty == IT_F32 || ty == IT_F16), 0);
      else {
        loc(sig.locs, true, true, 0, (i32)(128 + 8 * s + (ty == IT_F32 || ty == IT_F16 ? 4 : 0)));
        sig.locs.back().single = ty == IT_F32 || ty == IT_F16;
      }
      return;
    }
    case CC_PA32:
      p.pieces.push(x);
      pa32(ty);
      return;
    // singles right-justified in a stack slot
    case CC_PA64:
      p.pieces.push(x);
      if (ty == IT_F32 && dw >= 8) {
        loc(sig.locs, true, true, 0, (i32)(8 * dw++ + 4));
        sig.locs.back().single = true;
        return;
      }
      pa64Slot(fp);
      return;
    default:
      p.pieces.push(x);
      place(fp);
    }
  }
  // words in r3-r10, 64-bit pairs in an aligned register pair with the
  // high word first, floats in f1-f8; the rest at 8(r1), pairs and doubles
  // 8-byte aligned; a pair gives two locations, low word first
  RIVR_NOINLINE void ppc32(u8 t) {
    if (t == IT_I64) {
      g += g & 1;
      if (g + 1 < 8) {
        loc(sig.locs, false, false, g + 1, 0);
        loc(sig.locs, false, false, g, 0);
        g += 2;
      } else {
        g = 8;
        st = (u32)alignUp(st, 8);
        loc(sig.locs, true, false, 0, (i32)(8 + st + 4));
        loc(sig.locs, true, false, 0, (i32)(8 + st));
        st += 8;
      }
    } else if (isFloatTy(t)) {
      u32 sz = t == IT_F32 ? 4 : 8;
      if (fr < 8)
        loc(sig.locs, false, true, fr++, 0);
      else {
        st = (u32)alignUp(st, sz);
        loc(sig.locs, true, true, 0, (i32)(8 + st));
        st += sz;
      }
    } else if (g < 8) {
      loc(sig.locs, false, false, g++, 0);
    } else {
      loc(sig.locs, true, false, 0, (i32)(8 + st));
      st += 4;
    }
  }

  // PA-RISC 32-bit runtime: argument word k in r26-k, at -36-4k(sp) in
  // the caller's frame from k = 4 on (the stack grows upward); 64-bit
  // values in an even word pair (k, k+1), the low word in r26-k, doubles
  // in fr5 or fr7, singles in fr4+k; no back-filling
  RIVR_NOINLINE void pa32(u8 t) {
    bool fp = isFloatTy(t);
    if (t == IT_I64 || t == IT_F64) {
      g += g & 1;
      if (g + 1 < 4 && fp)
        loc(sig.locs, false, true, g + 1, 0);
      else if (g + 1 < 4) {
        loc(sig.locs, false, false, g, 0);
        loc(sig.locs, false, false, g + 1, 0);
      } else if (fp)
        loc(sig.locs, true, true, 0, -40 - 4 * (i32)g);
      else {
        loc(sig.locs, true, false, 0, -36 - 4 * (i32)g);
        loc(sig.locs, true, false, 0, -40 - 4 * (i32)g);
      }
      g += 2;
    } else {
      if (g < 4)
        loc(sig.locs, false, fp, g, 0);
      else
        loc(sig.locs, true, fp, 0, -36 - 4 * (i32)g);
      g++;
    }
  }

  // --- results ---

  // registers of a returned aggregate, false for memory (sret)
  RIVR_NOINLINE bool retAggregate(const AbiArg& a, AbiPart& p) {
    switch (M.cc) {
    case CC_SYSV_X64: {
      if (a.size > 16)
        return false;
      u32 ni, nf;
      x64Classes(a, p, ni, nf);
      return true;
    }
    // Microsoft: 1, 2, 4 or 8 bytes in rax, on i386 in eax and edx
    case CC_MS_X64:
    case CC_I386:
      if ((M.cc == CC_I386 && !M.pe) || !a.size || a.size > 8 || (a.size & (a.size - 1)))
        return false;
      for (u32 k = 0; k < (a.size + M.wordBits / 8 - 1) / (M.wordBits / 8); k++)
        p.pieces.push(piece(IT_W, a.size < M.wordBits / 8 ? (u8)a.size : (u8)(M.wordBits / 8), false, k * (M.wordBits / 8)));
      return true;
    case CC_AAPCS64: {
      u32 s;
      if (u32 n = homogeneous(a, 4, s)) {
        floatPieces(n, s, p);
        return true;
      }
      if (a.size > 16)
        return false;
      imageWords(a, p);
      return true;
    }
    case CC_LP64D:
      if (lp64dFlat(a, p, 2, 2))
        return true;
      if (a.size > 16)
        return false;
      imageWords(a, p);
      return true;
    case CC_ELFV2: {
      u32 s;
      if (u32 n = homogeneous(a, 8, s)) {
        floatPieces(n, s, p);
        return true;
      }
      if (a.size > 16)
        return false;
      imageWords(a, p);
      return true;
    }
    case CC_IA64: {
      u32 s;
      if (u32 n = homogeneous(a, 8, s)) {
        floatPieces(n, s, p);
        return true;
      }
      if (a.size > 32)
        return false;
      imageWords(a, p);
      return true;
    }
    // AAPCS32: up to four floats in s0-s3 or d0-d3, composites of a word in r0
    case CC_AAPCS32: {
      u32 s;
      if (u32 n = homogeneous(a, 4, s)) {
        floatPieces(n, s, p);
        return true;
      }
      if (a.size > 4)
        return false;
      p.pieces.push(piece(IT_W, 4, false, 0));
      return true;
    }
    // one or two float fields in f0 and f2, else up to 16 bytes in v0, v1
    // (GCC and clang look at the struct's own fields only, as for arguments)
    case CC_N64: {
      if (a.size > 16)
        return false;
      bool fl = !a.unions && a.leaves.n && a.leaves.n <= 2;
      for (const AbiLeaf& l : a.leaves)
        fl &= l.kind == AK_FLOAT && l.field;
      if (!fl) {
        imageWords(a, p);
        return true;
      }
      for (const AbiLeaf& l : a.leaves)
        p.pieces.push(piece(floatTy(l.size), l.size, false, l.off));
      return true;
    }
    // %o0-%o3 and %f0-%f7
    case CC_SPARC64:
      if (a.size > 32)
        return false;
      sparc64Agg(a, p, 0, 4, false);
      return true;
    case CC_M68K:
      // gcc's modes: a record of one float in its float mode, else an
      // integer mode of the size or memory (BLKmode)
      if (!a.unions && a.leaves.n == 1 && a.leaves[0].kind == AK_FLOAT && a.leaves[0].size == a.size &&
          a.size <= 8) {
        floatPieces(1, a.size, p);
        return true;
      }
      if (a.size != 1 && a.size != 2 && a.size != 4 && a.size != 8)
        return false;
      m68kImage(a, p);
      return true;
    // up to 16 bytes left-justified in r28 and r29
    case CC_PA64:
      if (!a.size || a.size > 16)
        return false;
      imageWords(a, p);
      return true;
    // right-justified in r28 or r28 (high) and r29
    case CC_PA32: {
      if (!a.size || a.size > 8)
        return false;
      u32 n = a.size > 4 ? 8 : 4;
      AbiPiece x = piece(n == 8 ? (u8)IT_I64 : (u8)IT_W, (u8)n, false, 0);
      x.shift = (u8)(8 * (n - a.size));
      p.pieces.push(x);
      return true;
    }
    // gcc's modes: one float's, or an integer mode of the size that the
    // alignment allows (STRICT_ALIGNMENT), in r0/r1; BLKmode in memory
    case CC_SH4: {
      u32 s;
      if (!a.unions && homogeneous(a, 1, s)) {
        floatPieces(1, s, p);
        return true;
      }
      if (a.size != 1 && !(a.size == 2 && a.align >= 2) && !((a.size == 4 || a.size == 8) && a.align >= 4))
        return false;
      for (u32 k = 0; k < (a.size + 3) / 4; k++)
        p.pieces.push(piece(IT_W, a.size < 4 ? (u8)a.size : 4, false, 4 * k));
      return true;
    }
    case CC_AVR:
      if (a.size > 8)
        return false;
      avrImage(a.size, p);
      return true;
    case CC_BFIN:
      if (!a.size || a.size > 8)
        return false;
      for (u32 k = 0; k < (a.size + 3) / 4; k++)
        p.pieces.push(piece(IT_W, a.size < 4 ? (u8)a.size : 4, false, 4 * k));
      return true;
    default:
      return false;
    }
  }
  // several results (rivr's own): each in the next result register, the
  // integers after the C ones in the further argument registers (x86-64
  // rax, rdx, rdi, rsi, rcx, r8, r9; AArch64 x0-x7, RISC-V a0-a7, PowerPC
  // r3-r10, IA-64 r8-r11, Alpha $0 and a0-a5, m68k d0, d1, SH-4 r0, r1,
  // i860 r16-r27), floats in the float argument registers (IA-64 f8-f15,
  // Alpha $f0, $f1, $f16-$f21, m68k fp0, fp1, SH-4 dr0, dr2, i860 f8, f10,
  // f12, f14); more, or 64-bit integers of 32-bit targets, through memory
  RIVR_NOINLINE bool retMulti(const AbiArg& a, AbiPart& p) {
    bool sparc = M.cc == CC_SPARC32 || M.cc == CC_SPARC64, m68k = M.cc == CC_M68K || M.cc == CC_SH4;
    bool i860 = M.cc == CC_I860, avr = M.cc == CC_AVR, i386 = M.cc == CC_I386, bfin = M.cc == CC_BFIN;
    u32 ni = 0, nf = 0, maxi = M.cc == CC_SYSV_X64 || M.cc == CC_ALPHA ? 7 : M.cc == CC_IA64 || M.cc == CC_AAPCS32 || avr ? 4
                                                                         : sparc                                          ? 6
                                                                         : m68k                                           ? 2
                                                                         : i860                                           ? 12
                                                                         : i386 || bfin                                   ? 3
                                                                                                                          : 8;
    // Microsoft x64: rax, rdx, rcx, r8, r9 and xmm0-xmm3
    u32 maxf = M.cc == CC_MS_X64 ? 4 : 8;
    if (M.cc == CC_MS_X64)
      maxi = 5;
    bool vfpOk = true, fits = true;
    for (const AbiLeaf& l : a.leaves) {
      if (l.kind == AK_FLOAT) {
        nf++;
        p.pieces.push(piece(floatTy(l.size), l.size, false, l.off));
        // AAPCS32: the floats back-filled into s0-s15
        if (M.cc == CC_AAPCS32 && vfpAlloc(1, l.size) < 0)
          vfpOk = false;
        continue;
      }
      fits &= l.size <= M.wordBits / 8;
      ni++;
      p.pieces.push(piece(IT_W, l.size, l.kind == AK_INT, l.off));
    }
    vfp = 0;
    return fits && ni <= maxi && nf <= (m68k ? 2u : i860      ? 4u
                                                : avr || bfin ? 0u
                                                : i386        ? 1u
                                                              : maxf) &&
           vfpOk;
  }
  void run(const Vec<AbiArg>& params, const AbiArg& ret) {
    // the result's registers, or a hidden pointer to its memory first
    if (ret.ty == IT_VOID && ret.size) {
      if (!(ret.multi ? retMulti(ret, sig.ret) : retAggregate(ret, sig.ret))) {
        sig.ret.pieces.clear();
        sig.sret = true;
        sig.retPtr = M.cc == CC_SYSV_X64 || M.cc == CC_MS_X64 || M.cc == CC_O32 || M.cc == CC_N64 || M.cc == CC_I860 || M.cc == CC_I386;
        if (M.cc == CC_I386)
          sig.pop = 4;
        sig.locFirst.push(sig.locs.n);
        // AAPCS64 and IA-64 pass it in x8 and r8, outside the argument registers
        if (M.cc == CC_AAPCS64 || M.cc == CC_IA64)
          loc(sig.locs, false, false, 8, 0);
        // SPARC V8: the word at 64(%sp), its reg the result size (the caller's unimp)
        else if (M.cc == CC_SPARC32)
          loc(sig.locs, true, false, ret.size & 0xfff, 64);
        else if (M.cc == CC_M68K)
          loc(sig.locs, false, false, 0, 0);  // a1
        // PA-RISC 32-bit: in r28 (register index 4 after the argument words)
        else if (M.cc == CC_PA32)
          loc(sig.locs, false, false, 4, 0);
        else if (M.cc == CC_SH4)
          loc(sig.locs, false, false, 2, 0);  // r2
        else if (M.cc == CC_PA64)
          loc(sig.locs, false, false, 8, 0);
        else if (M.cc == CC_BFIN)
          loc(sig.locs, false, false, 3, 0);  // P0
        else {
          AbiPart tmp;
          scalar(IT_W, tmp);
        }
      }
    } else if (ret.ty != IT_VOID) {
      sig.ret.pieces.push(piece(ret.ty, ret.ty == IT_F16 ? 2 : ret.ty == IT_F32 ? 4
                                                                                : 8,
                                false, 0));
    }
    for (const AbiArg& a : params) {
      AbiPart& p = sig.params.add();
      u32 at = sig.locs.n;
      param(a, p);
      // a location per word of each piece
      u32 k = at;
      for (AbiPiece& x : p.pieces) {
        sig.locFirst.push(k);
        k += pieceWords(x.ty);
      }
    }
    if (M.cc == CC_ELFV2)
      sig.argStack = anyStack ? 8 * dw : 0;
    else if (M.cc == CC_PPC32)
      sig.argStack = (u32)alignUp(st, 8);
    else if (M.cc == CC_IA64 || M.cc == CC_N64)
      sig.argStack = dw > 8 ? 8 * (dw - 8) : 0;
    else if (M.cc == CC_AAPCS32)
      sig.argStack = (u32)alignUp(st, 8);
    else if (M.cc == CC_ALPHA)
      sig.argStack = dw > 6 ? 8 * (dw - 6) : 0;
    // o32 callers always provide the 16-byte home area of a0-a3
    else if (M.cc == CC_O32)
      sig.argStack = dw > 4 ? 4 * dw : 16;
    // SPARC: the words past the six of the register dump area
    else if (M.cc == CC_SPARC32)
      sig.argStack = g > 6 ? 4 * (g - 6) : 0;
    else if (M.cc == CC_SPARC64)
      sig.argStack = dw > 6 ? 8 * (dw - 6) : 0;
    else if (M.cc == CC_PA32)
      sig.argStack = g > 4 ? (u32)alignUp(4 * (g - 4), 8) : 0;
    // PA-RISC 64-bit: the whole block, the slots' 64-byte home at least
    else if (M.cc == CC_PA64)
      sig.argStack = (u32)alignUp(8 * (dw > 8 ? dw : 8), 16);
    else if (M.cc == CC_BFIN)
      sig.argStack = g > 3 ? 4 * g : 12;
    else
      sig.argStack = st;
    // i386 Windows: stdcall, the callee pops its arguments (as MSVC's /Gz)
    if (M.cc == CC_I386 && M.pe)
      sig.pop = sig.argStack;
    // result words: integers and floats in their result registers; a pair's
    // low word first, in the higher register on big endian; SPARC numbers
    // singles (doubles in even pairs), V9 aggregates by offset; SH-4 too
    // (registers are numbered, not counted, see sh4Words)
    u32 ri = 0, rf = 0;
    vfp = 0;
    bool sparc = M.cc == CC_SPARC32 || M.cc == CC_SPARC64, at = M.cc == CC_SPARC64 && !ret.multi;
    if (sig.retPtr)
      loc(sig.rets, false, false, ri++, 0);
    // AVR: rivr's several results in r24, r22, r20, r18, the others' words
    // in 2, 4, 6 or 8 bytes ending at r25
    if (M.cc == CC_AVR) {
      u32 n = 0;
      for (AbiPiece& x : sig.ret.pieces)
        n += pieceWords(x.ty);
      u32 b = 2 * n;
      for (u32 k = 0; k < n; k++)
        loc(sig.rets, false, false, ret.multi ? 12 - k : (26 - b) / 2 + k, 0);
      return;
    }
    for (AbiPiece& x : sig.ret.pieces) {
      if ((x.ty == IT_I64 || (M.cc == CC_BFIN && x.ty == IT_F64)) && M.wordBits == 32) {
        loc(sig.rets, false, false, M.bigEndian ? ri + 1 : ri, 0);
        loc(sig.rets, false, false, M.bigEndian ? ri : ri + 1, 0);
        ri += 2;
        continue;
      }
      bool fp = isFloatTy(x.ty) && M.cc != CC_BFIN;
      if (fp && M.cc == CC_AAPCS32) {
        vfpLoc(sig.rets, (u32)vfpAlloc(1, x.size), x.size);
        continue;
      }
      u32 r = fp ? rf++ : ri++;
      if (at)
        r = fp ? x.off / 4 : x.off / 8;
      else if ((sparc || M.cc == CC_SH4) && fp)
        r *= 2;
      loc(sig.rets, false, fp, r, 0);
      sig.rets.back().ptr = ret.ptr;
    }
  }
};

}  // namespace

void abiSignature(const IRModule& M, const Vec<AbiArg>& params, const AbiArg& ret, AbiSig& sig) {
  Abi a(M, sig);
  a.run(params, ret);
}

void i386Regparm(IRModule& M) {
  Vec<u8> esc;
  esc.resize(M.funcs.n);
  for (const Global& g : M.globals)
    for (const GlobalRef& r : g.refs)
      if (r.func && r.index < M.funcs.n)
        esc[r.index] = 1;
  for (IRFunc* fn : M.funcs)
    for (Block* b : fn->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Func && (u32)i->imm < M.funcs.n)
          esc[(u32)i->imm] = 1;
  for (IRFunc* f : M.funcs) {
    if (f->exported || !f->blocks.n || (M.hasMain && f->index == M.mainIdx) || esc[f->index] || f->sret || (f->abi.pop && !M.pe) || !f->abi.locs.n)
      continue;
    CallSig& sig = f->abi;
    Vec<u32> sz;
    for (u32 k = 0; k < sig.locs.n; k++)
      sz.push((k + 1 < sig.locs.n ? (u32)sig.locs[k + 1].off : sig.argStack) - (u32)sig.locs[k].off);
    u32 reg = 0, st = 0;
    for (u32 k = 0; k < sig.locs.n; k++) {
      ArgLoc& l = sig.locs[k];
      if (!l.fp && sz[k] == 4 && reg < 3) {
        l.stack = false;
        l.reg = reg++;
        l.off = 0;
      } else {
        l.stack = true;
        l.off = (i32)st;
        st += sz[k];
      }
    }
    sig.argStack = st;
    sig.pop = 0;
  }
}
