// rivr - PA-RISC targets: PA-RISC 1.1 with the 32-bit Linux hppa ABI, and
// PA 2.0 wide mode with the 64-bit runtime (hppa64)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace hppa {

enum Reg : u32 {
  R0 = 0,
  R1 = 1,
  RP = 2,
  R3 = 3,
  R18 = 18,
  R19 = 19,
  R20 = 20,
  R21 = 21,
  R22 = 22,
  R23 = 23,
  R26 = 26,
  DP = 27,
  RET0 = 28,
  RET1 = 29,
  SP = 30,
  R31 = 31,
  F0 = 64,
  FR4 = 68,
  FR30 = 94,
  FR31 = 95,  // fr0..fr31 as their own class (fr0-fr3: status)
};

// r[0] is the destination of instructions that have one. hppa64: words are
// doublewords, field positions count big-endian bits 0-63, singles live in
// the right halves of the float registers (the 64-bit runtime's)
enum Op : u16 {
  ADD,
  SUB,
  AND,
  OR,
  XOR,
  ANDCM,  // d, a, b: d = a op b, andcm a & ~b
  SH1ADD,
  SH2ADD,
  SH3ADD,  // d, a, b: d = (a << n) + b
  LDO,     // d, a, imm: d = a + imm (any 32-bit imm)
  LI,      // d, imm
  SUBI,    // d, a, imm: d = imm - a (11 bits)
  ADDI,    // d, a, imm: d = a + imm (11 bits), setting the carry
  ADDC,
  SUBB,  // d, a, b: add,c a + b + C and sub,b a + ~b + C (32-bit)
  SHLI,
  SHRLI,
  SHRAI,  // d, a, imm: zdep, extru, extrs (hppa64: of doublewords)
  EXTRU,
  EXTRS,  // d, a, imm = pos | len << 8: the field ending at big-endian bit pos
  DEPI0,
  DEPI1,  // d, a, imm = pos | len << 8: a with the field cleared or set
  DEP,    // d, d, a, imm = pos | len << 8: a's low len bits into d's field
  DEPI,   // d, d, imm = pos | len << 8 | i5 << 16: the 5-bit immediate's
  ROTRI,  // d, a, imm = count | 64 << 8 for doublewords: shd a, a, imm
  SHLV,
  SHRLV,
  SHRAV,
  ROTRV,
  ROTLV,  // d, a, b: by the shift amount register, r1 temporary; aux 1 doublewords
  BSWAP16,
  BSWAP32,
  BSWAP64,  // d, a
  // halfword lanes (MAX-1, MAX-2): d, a, b: hadd and hsub, modular; d, a,
  // imm: hshl, hshr (imm the count | 16 signed), permh (imm the digits
  // c0 << 6 | c1 << 4 | c2 << 2 | c3); d, a: a's right halfword in every lane
  HADD,
  HSUB,
  HSHL,
  HSHR,
  PERMH,
  HSPLAT,
  // compares: aux = Cond | C_DW for doublewords (hppa64), else of words
  SETC,   // d, a, b: d = a cond b
  SETCI,  // d, a, imm: d = a cond imm (11 bits)
  SEL,    // d, a[, b][, x][, y]: d = cond ? x : y (aux: Cond | C_DW | SelFlag, imm: packed 16-bit imms)
  ABS,    // d, a: d = |a| (or,>= a, r0, d; sub r0, d, d)
  CMPB,   // a, b; sym = block: branch if a cond b
  CMPIB,  // a, imm; sym = block: branch if a cond imm (5 bits)
  ADDIB,  // a (both), imm; aux = c | f << 3 (add conditions), sym = block
  LDB,
  LDH,
  LDW,
  LDD,  // d, base, imm (zero extending)
  STB,
  STH,
  STW,
  STD,  // base, val, imm
        // aux 1 (also float ones): post-modify (,ma), r[1] (loads) or r[0] (stores) the
        // base, defined and used, plus imm (5 bits) after the access
  FLDW,
  FLDD,
  FSTW,
  FSTD,  // like the integer loads and stores
  FADD,
  FSUB,
  FMPY,
  FDIV,  // d, a, b; imm = 1 for double precision
  FABS,
  FSQRT,
  FNEG,  // d, a; imm = 1 for double precision (fneg: PA 2.0)
  // d, a, b, c: d = a * b + c and -(a * b) + c rounded once; imm as FADD (PA 2.0)
  FMPYFADD,
  FMPYNFADD,
  FCNV,   // d, a; imm = sub | sf << 4 | df << 6 (formats 0 word/sgl, 1 dword/dbl)
  XMPYU,  // d, a, b; imm: bit 0 a's right half, bit 1 b's: the 64-bit product
  DIVS,
  DIVU,
  REMS,
  REMU,      // r28 = r26 op r25 by divide steps, r29 clobbered
  FSET,      // d, a, b; aux = float condition: d = a cond b
  FBR,       // a, b; aux = float condition, sym = block
  PREFETCH,  // base [, index], imm: ldw (aux 1: ldd) into r0, PA 2.0
  P_MV,
  P_FMV,
  P_LA,
  P_LAF,
  P_LAB,  // copies; d = address of data, function, block sym
  P_J,
  P_JR,
  P_CALL,
  P_CALLR,
  P_TAIL,
  P_RET,
  P_ENTRY,
  P_SC,
  OP_COUNT
};

// integer conditions of compares, branches and compare-and-clear
enum Cond : u8 { C_EQ,
                 C_NE,
                 C_LT,
                 C_GE,
                 C_LE,
                 C_GT,
                 C_LTU,
                 C_GEU,
                 C_LEU,
                 C_GTU };
const u32 C_DW = 16;  // with a Cond: a doubleword compare (the * conditions)
// SEL aux flags above Cond | C_DW: register-register compare (cmpclr), and
// 2-bit source tags for the true (X) and false (Y) arms: register in r[],
// 14-bit signed immediate in imm (bits 16..31 / 32..47), or compare operand a / b
const u32 SEL_RR = 32;
const u32 SEL_X_SHIFT = 6, SEL_Y_SHIFT = 8;
enum SelArm : u32 { SA_REG = 0,
                    SA_IMM = 1,
                    SA_A = 2,
                    SA_B = 3 };
// float compare conditions: the relations that satisfy them (fcmp's c field,
// quiet forms): greater 16, less 8, equal 4, unordered 2
enum FCond : u8 { FC_EQ = 4,
                  FC_LT = 8,
                  FC_LE = 12,
                  FC_NE = 26 };

// argument words in r26..r23 and fr4..fr7 (hppa64: r26..r19, fr4..fr11)
const u32 NARG = 4, NARG64 = 8;
// sp offset of the frame marker's scratch area: a doubleword at -16 (32-bit,
// as GCC), the 32 bytes from -48 (64-bit, below rp at -16)
inline i64 scratchAt(bool w64) { return w64 ? -48 : -16; }

// REL_PCREL22: b,l; REL_PCREL_LR: the addil of mfia, addil L', and an R'
// field of 14 bits, relative to the mfia before it (hppa64)
enum RelKind : u16 { REL_PCREL17,
                     REL_ABS_LR,
                     REL_PCREL22,
                     REL_PCREL_LR };

inline MInst mMV(u32 d, u32 s) { return mI(P_MV, d, s, 0); }

// optional extensions of the 32-bit target (hppa64: all in PA 2.0): PA 2.0
// instructions in narrow mode (a PA-8000 or later), fmpyfadd, MAX-1 and MAX-2
enum Ext : u32 { EXT_PA20 = 1u << 0,
                 EXT_FMA = 1u << 1,
                 EXT_MAX1 = 1u << 2,
                 EXT_MAX2 = 1u << 3 };

struct HPPA : Target {
  explicit HPPA(bool wide);
  bool w64;  // PA 2.0 wide mode, the 64-bit runtime
  bool enableExt(std::string_view name) override;
  // wide mode: four xmpyu through memory and the carries (Sel::mul64)
  u32 mulHighCost() const override { return w64 ? 20 : 1; }
  u32 spillSize(u8 cls) override { return cls == RC_INT && !w64 ? 4 : 8; }
  const char* helpers() override;
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  MInst addIndex(u32 d, u32 base, u32 index, u32 shift) override;
  bool remat(const MInst& m) override { return m.op == LI && m.nd == 1 && m.nu == 0; }
  bool invariant(const MInst& m) override {
    return m.op == LI || m.op == P_LA || (m.op == P_LAF && !(m.flags & MF_HERE)) || (m.op == LDO && (m.flags & MF_FRAME));
  }
  // ldil, ldo; mfia or the PC base, addil, ldo
  u32 rematCost(const MInst& m) override { return m.op == P_LA || m.op == P_LAF ? (w64 || pic ? 3 : 2) : 1; }
  void finalize(MFunc& f) override;
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void finishText(Obj& o) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override;
};

// the argument and result registers of aux masks: the integer ones, then
// fr4-fr11 (32-bit: r26-r23, r28, r29, r22, r21; 64-bit: r26-r19, r28, r29)
inline constexpr u32 maskRegs32[] = {26, 25, 24, 23, RET0, RET1, R22, R21};
inline constexpr u32 maskRegs64[] = {26, 25, 24, 23, 22, 21, 20, 19, RET0, RET1};
constexpr u32 MASK_FPRS = 8;
inline u32 maskInts(bool w64) { return w64 ? countof(maskRegs64) : countof(maskRegs32); }
inline u32 maskReg(bool w64, u32 k) {
  u32 n = maskInts(w64);
  return k < n ? (w64 ? maskRegs64[k] : maskRegs32[k]) : FR4 + k - n;
}
inline u32 maskBit(bool w64, u32 r) {
  if (r >= F0)
    return 1u << (maskInts(w64) + r - FR4);
  for (u32 k = 0; k < maskInts(w64); k++)
    if (maskReg(w64, k) == r)
      return 1u << k;
  fatal("internal: r%u is no argument register", r);
}

}  // namespace hppa
