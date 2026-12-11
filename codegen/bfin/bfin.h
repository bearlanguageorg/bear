// rivr - Analog Devices Blackfin (ADSP-BF5xx) target, Linux ELF32 ABI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace bfin {

// Data registers R0-R7 (RC_INT), pointer registers P0-P5, SP and FP (RC_ADDR):
// register groups 0 and 1 of the Programming Reference's table C-4.
enum Reg : u32 {
  R0 = 0,
  R1 = 1,
  R2 = 2,
  R3 = 3,
  R4 = 4,
  R5 = 5,
  R6 = 6,
  R7 = 7,
  P0 = 8,
  P1 = 9,
  P2 = 10,
  P3 = 11,
  P4 = 12,
  P5 = 13,
  SP = 14,
  FP = 15,
};
constexpr u32 NFILE = 8;
// DWARF numbers as GCC's for bfin-elf (Analog Devices' compiler writes no call frames)
constexpr u32 DWARF_RETS = 35;

// Workarounds of silicon anomalies (the processors' anomaly lists, by their
// numbers 05000nnn) as extensions wannn of the baseline, removed by --cpu -wannn.
// 05000312 (no interrupted load of LC0, LT0 or LB0) needs none: only LSETUP
// writes the loop registers, which Analog Devices' compiler, library sources
// and assembler (its anomaly detection) leave as it is
enum Ext : u32 {
  WA_245 = 1,  // no load of an unknown address in a conditional branch's shadow
  WA_371 = 2,  // no RTS within four instructions of a function's start
  WA_426 = 4,  // no indirect jump or call in a conditional branch's shadow
  WA_506 = 8,  // after a loop with a conditional jump to its last instruction, no LSETUP one instruction on
};

// Linux Blackfin syscall ABI (EXCPT 0): number in P0, args in R0-R5, result in R0
inline constexpr u32 sysRegs[] = {R0, R1, R2, R3, R4, R5};
inline constexpr u32 argRegs[] = {R0, R1, R2, P0};
inline bool isR(u32 r) { return r < 8; }
inline bool isP(u32 r) { return r >= 8 && r < 16; }

// Condition codes for CCflag (imm)
enum CcOp : u8 {
  CC_EQ = 0,   // a == b
  CC_LT = 1,   // a < b (signed)
  CC_LE = 2,   // a <= b (signed)
  CC_LTU = 3,  // a < b (unsigned)
  CC_LEU = 4,  // a <= b (unsigned)
};

// Relocations; the ELF types are those of Analog Devices' assembler (easmblkfn),
// at the instruction's second halfword as GNU as places them (easmblkfn: its first)
enum RelKind : u16 {
  RK_PCREL24 = 1,  // CALL (R_BFIN_PCREL24 = 0x0a)
  RK_LUIMM16 = 2,  // reg.L = sym (R_BFIN_LUIMM16 = 0x06)
  RK_HUIMM16 = 3,  // reg.H = sym (R_BFIN_HUIMM16 = 0x07)
  RK_ABS32 = 4,    // 32-bit absolute word (R_BFIN_BYTE4_DATA = 0x12)
};
constexpr u32 ELF_PCREL24 = 0x0a, ELF_LUIMM16 = 0x06, ELF_HUIMM16 = 0x07, ELF_BYTE4_DATA = 0x12;

enum Op : u16 {
  // 3-address ALU (Rdst = Rsrc0 op Rsrc1)
  ADD,
  SUB,
  AND,
  OR,
  XOR,
  // Pointer 3-address ALU (Pdst = Psrc0 + (Psrc1 << s))
  PADD,
  PADD1,
  PADD2,
  // 2-address ALU (r[0] = def, r[1] = tied use, r[2] = src)
  ADDI,  // dst += imm (R or P)
  MUL,   // Rdst *= Rsrc
  // Rdst = half of r[1] * half of r[2], the 32-bit product in one cycle (*= takes
  // three, EE-197): imm bit 0 the high half of r[1], bit 1 of r[2]; aux 1 signed
  MUL16,
  // Rdst = the high word of the unsigned product r[1] * r[2]: six
  // instructions that sum the halves' products in an accumulator
  MULHU,
  // both accumulators take the product of the low halves of two registers:
  // imm 0 as their value, 1 added, 2 subtracted; aux bit 0 signed, bit 1 the
  // high half of the second. With a destination it gets the sum, saturated
  // to 32 bits
  MAC,
  SHL,
  SHRL,
  SHRA,
  SHLI,  // shifts by imm; r[1] another register than r[0]: Rdst = Rsrc << imm (prepare)
  SHRLI,
  SHRAI,
  PSUB,  // Pdst -= Psrc
  // Unary (Rdst = op Rsrc)
  NEG,
  NOT,
  SEXTB,
  ZEXTB,
  SEXTW,
  ZEXTW,
  SIGNBITS,  // Rdst.L = the sign bits of Rsrc less one, the high half kept
  // Immediate and address materialization
  LI,   // d = imm
  LA,   // d = global sym + imm
  LAF,  // d = func sym
  LAB,  // d = block sym (within function)
  LEA,  // d = frame slot sym + imm (MF_FRAME / MF_INARG)
  // Conditions and conditional move
  CMP,    // CC = r[0] op r[1] (imm = CcOp)
  CMPI,   // CC = r[0] op imm3 (aux = CcOp, imm = imm3)
  CC2D,   // Rdst = CC
  CCNOT,  // CC = !CC
  CCMV,   // r[0] = def, r[1] = tied use (false val), r[2] = true val; imm = 1 (IF CC) or 0 (IF !CC)
  // Branches and calls
  BRCC,   // IF CC / IF !CC JUMP sym; imm = 1 (IF CC) or 0 (IF !CC), aux = 1 + its permille probability or 0
  JMPX,   // JUMP (Preg)
  CALL,   // CALL sym; aux = arg reg mask
  CALLR,  // CALL (Preg); aux = arg reg mask
  EXCPT,  // EXCPT 0 (syscall); aux = arg count
  // Hardware loop (FT_CLOOP)
  LC0_SET,  // count = Psrc; LSETUP (...) LC0 = Psrc when aux = 1 (sym = loop end block, imm = first)
  LC0_BR,   // count down, branch to sym while > 0 (0 bytes when aux = 1)
  // Memory loads (r[0] = dst, r[1] = base Preg; imm = byte offset). aux 1:
  // [Preg++], the base stepped by the access size, defined and read by the
  // access as ISel::updateRegs lays it out (stores: the value in r[2])
  LD8U,
  LD8S,
  LD16U,
  LD16S,
  LD32,
  // Memory stores (r[0] = base Preg, r[1] = val; imm = byte offset)
  ST8,
  ST16,
  ST32,
  // Prologue / epilogue
  PUSH,
  POP,
  PUSHM,  // aux = (D<<7)|(P<<6)|(dr<<3)|pr
  POPM,
  LINK,  // imm = frame bytes (multiple of 4)
  UNLINK,
  SPADD,  // SP += imm
  // 2x16-bit DSP SIMD (Rdst = op(Rsrc0, Rsrc1))
  VADD16,
  VSUB16,
  VMIN16,
  VMAX16,
  VABS16,
  VPACKLL,
  // Pseudos
  P_MV,
  P_J,
  P_RET,
  P_ENTRY,
  P_CFI,
  P_NOP,
  OP_COUNT
};

inline MInst m2(Op op, u32 d, u32 s) { return mI(op, d, s, 0); }
inline MInst m2T(Op op, u32 d, u32 s) { return mR(op, d, d, s); }
inline MInst mLI(u32 d, i64 imm) {
  MInst m;
  m.op = LI;
  m.nd = 1;
  m.r[0] = d;
  m.imm = imm;
  return m;
}
inline MInst mMV(u32 d, u32 s) { return mI(P_MV, d, s, 0); }

struct BFIN : Target {
  u32 ext = 0;
  BFIN();
  bool enableExt(std::string_view name) override;
  u32 constCost(i64 v) const override;
  u32 immCost(::Op op, i64 v) const override;
  u32 mulHighCost() const override { return 6; }
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  bool addImm(const MInst& m, u32& r, i64& k) override;
  bool dispFits(const MInst& m, i64 d) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool reloadCopy(u32 d, u32 s, MInst& m) override;
  u32 spillSize(u8 cls) override { return 4; }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool remat(const MInst& m) override;
  u32 rematCost(const MInst& m) override;
  void finalize(MFunc& f) override;
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override;
};

}  // namespace bfin
