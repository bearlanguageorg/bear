// rivr - Intel i860XR target, Linux/i860 ABI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace i860 {

// r0 reads zero, r1 holds the return address, r2 is sp, r30 the thread
// pointer, r31 the encoder's temporary. f0/f1 read zero; F0 + k is fk:
// doubles and singles live in even registers (a pair), odd ones are only
// calling convention locations and the high words of pairs
enum Reg : u32 {
  R0 = 0,
  R1 = 1,
  SP = 2,
  R16 = 16,
  R28 = 28,
  R29 = 29,
  R30 = 30,
  R31 = 31,
  F0 = 32,
  F8 = 40,
};
inline bool isFOdd(u32 r) { return r >= F0 && r < F0 + 32 && ((r - F0) & 1); }
inline bool isFP(u32 r) { return r >= F0 && r < F0 + 32; }

// compare instructions setting CC, a and b in operand order: CK_XOR (CC:
// a == b), CK_SUBS (a < b signed), CK_SUBSR (a > b), CK_SUBU (a >= b
// unsigned), CK_SUBUR (a <= b), CK_AND ((a & b) == 0); the FP ones pfeq
// (a == b), pfgt (a > b), pfgtr (a < b), and CK_PFLE (a <= b) as pfgt b, a or
// pfeq: the kernel emulates pfle of NaNs like pfgt, the hardware sets CC
enum CmpKind : u8 { CK_XOR,
                    CK_SUBS,
                    CK_SUBSR,
                    CK_SUBU,
                    CK_SUBUR,
                    CK_AND,
                    CK_PFEQ,
                    CK_PFGT,
                    CK_PFGTR,
                    CK_PFLE };

// r[0] is the destination, r[1], r[2] the sources
enum Op : u16 {
  ADDU,
  SUBU,
  AND,
  OR,
  XOR,
  ANDNOT,
  SHL,
  SHR,
  SHRA,  // d, a, b (ANDNOT: ~b & a)
  ADDI,
  ANDI,
  ORI,
  XORI,   // d, a, imm: any 32-bit constant
  SUBFI,  // d, a, imm: d = imm - a
  SHLI,
  SHRI,
  SHRAI,
  ROTRI,  // d, a, imm (1..31)
  ROTR,   // d, a, b: rotate right by b (mod 32)
  LI,     // d, imm
  // loads d, base, imm (any displacement), or d, base, index (MInst
  // index); MF_DATA: base is P_HA's of global sym + imm, the field its low
  // half; LDLX d, base, index
  LDB,
  LDS,
  LDL,
  LDBU,
  LDSU,
  FLDL,
  FLDD,
  FLDQ,
  LDLX,
  STB,
  STS,
  STL,
  FSTL,
  FSTD,
  FSTQ,  // base, value, imm (FP: or index)
  MUL,   // d (FP pair), a, b: fmlow.dd of the low words
  IXFR,
  FXFR,   // d, a: a word between the register files
  IXFRH,  // d, a, d: the high word of pair d
  FXFRH,  // d, a: the high word of pair a
  FADD,
  FSUB,
  FMUL,  // d, a, b; imm 1 single
  // pipelined (pipe.cc): d gets the result of the operation the unit took
  // its depth earlier, a and b go in (imm 1 single)
  PFADD,
  PFSUB,
  PFMUL,
  PFAM,
  PFSM,
  P_KR,
  FNEG,
  FABS,  // d, a; imm 1 single (the sign bit through r31)
  FCVTSD,
  FCVTDS,  // d, a: single to double, double to single
  // vectors of two lanes in a pair, each half on its own: words by the
  // graphics unit (fiadd.ss, fisub.ss), singles by the adder and
  // multiplier; imm 1 the high half (then d also a use, as its low stays)
  VADD32,
  VSUB32,
  VFADD,
  VFSUB,
  VFMUL,    // d, a, b
  VSPLATF,  // d, a: a single into the half
  VFNEG,    // d, a: both lanes negated
  FZCHKS,   // d, a, b: 4x16-bit unsigned min (graphics unit)
  FZCHKL,   // d, a, b: 2x32-bit unsigned min (graphics unit)
  FISUB64,  // d, a, b: 64-bit integer sub (fisub.dd)
  FTRUNC,   // d (pair), a; imm 1 single: the integer in d's low word
  // compare and branch to sym: a, b (or imm with nu 1), imm2 = aux:
  // CmpKind | branch when CC set << 4 | single << 5
  CMPBR,
  // counted loops: d = count, a = step (-1), d again; bla adds the step
  // and branches on LCC, which it sets from the count before: BLA to block
  // sym, BLAP sets LCC first, going on after its slot
  BLA,
  BLAP,
  SETCC,    // d, a, b / imm: 1 when the compare's CC is as aux says
  SYSCALL,  // aux = arguments
  P_MV,
  P_FMV,  // d, a; P_FMV imm 1 single
  P_LA,
  P_LAF,
  P_LAB,  // d = address of data, function, block sym
  P_HA,   // d = the high half of global sym + imm, adjusted for the low one
  P_J,
  P_JR,
  P_CALL,
  P_CALLR,
  P_TAIL,
  P_RET,
  P_ENTRY,
  P_CFI,  // no code, call frame information only
  // dual-instruction mode (emit.cc): a core nop, fnop, the entry d.fnop
  // and nop; an FP half with AUX_D carries the D bit, a BLA with it goes to
  // its loop's first pair
  P_NOP,
  P_FNOP,
  P_DIN,
  OP_COUNT
};

// call; orh and or of an address; orh of the adjusted high half; the low
// half in a load's field (keeping its low 0 to 3 bits) or st.x's split one
enum RelKind : u16 { REL_PC26,
                     REL_ABS,
                     REL_HA,
                     REL_LO0,
                     REL_LO1,
                     REL_LO2,
                     REL_LO3,
                     REL_SPLIT0,
                     REL_SPLIT1,
                     REL_PC_HL };

inline bool fits16(i64 v) { return v >= -32768 && v <= 32767; }
const u32 AUX_D = 1u << 30, AUX_UPD = 1u << 29, AUX_UREG = 1u << 28;

struct I860 : Target {
  I860();
  const char* helpers() override;
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  u32 spillSize(u8 cls) override { return cls == RC_INT ? 4 : 8; }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool earlyDef(const MInst& m) override { return m.op >= PFADD && m.op <= PFSM; }
  bool branchDef(const MInst& m) override { return m.op == BLA; }
  // pic addresses come from call .+8 (r1)
  bool writesRA(const MInst& m) override { return pic && (m.op == P_LA || m.op == P_LAF || m.op == P_LAB); }
  MInst addIndex(u32 d, u32 base, u32 index, u32 shift) override { return mR(ADDU, d, base, index); }
  bool remat(const MInst& m) override { return (m.op == LI || m.op == P_LA || m.op == P_LAF || m.op == P_HA) && m.nd == 1 && !m.nu; }
  // constants, addresses, float constants from integer registers
  bool invariant(const MInst& m) override {
    return remat(m) || m.op == IXFR || m.op == IXFRH || (m.op == ADDI && (m.flags & MF_FRAME));
  }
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

// software pipelining of the counted loops of a function (pipe.cc)
void pipelineLoops(MFunc& f, I860& T);

}  // namespace i860
