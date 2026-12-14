// rivr - IA-64 (Itanium) target: register stack, predication, bundles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace ia64 {

// static general registers r0..r31, the stacked ones by their role (in
// the frame layout of alloc, renamed to r32.. by finalize), f0..f127;
// predicates and branch registers are fixed inside instruction sequences
enum Reg : u32 {
  R0 = 0,
  GP = 1,
  R2 = 2,
  R3 = 3,
  R8 = 8,
  R10 = 10,
  SP = 12,
  TP = 13,
  R14 = 14,
  R15 = 15,
  R30 = 30,
  R31 = 31,
  IN0 = 32,
  LOC0 = 40,
  OUT0 = 120,  // 8 inputs, 80 locals, 8 outputs
  F0 = 128,
  F1 = 129,
  F6 = 134,
  F7 = 135,
  F8 = 136,
  F9 = 137,
  F10 = 138,
  F11 = 139,
  F12 = 140,
  F13 = 141,
  F14 = 142,
  F16 = 144,
  F31 = 159,
  F32 = 160,
};
const u32 NIN = 8, NLOC = 80, NOUT = 8;
const u32 SLOTS = 3;  // instruction slots of a bundle
// Itanium 2's dispersal of a cycle's two bundles: M, I (movl too), F, B units
const u32 DISP_M = 4, DISP_I = 2, DISP_F = 2, DISP_B = 3, ISSUE = 2 * SLOTS;
const u32 INS_RES = 8;  // resources one instruction reads or writes at most

// r[0] is the destination, r[1], r[2] the sources; memory operands are
// one register (the address), imm a displacement only for frame accesses
enum Op : u16 {
  ADD,
  SUB,
  AND,
  OR,
  XOR,
  ANDCM,  // d, a, b (andcm: a & ~b)
  ADDS,   // d, a, imm (any: large ones by movl)
  SUBI,
  ANDI,
  ORI,
  XORI,    // d, b, imm8: imm op b
  SHLADD,  // d, a, b, imm: (a << imm) + b
  MOVI,    // d, imm
  CMP,     // a, b or imm: p6 = cond, p7 = !cond; aux CmpKind
  SHL,
  SHR,
  SHRU,  // d, a, b: variable counts
  DEPZ,
  EXTR,
  EXTRU,    // d, a, imm = pos | len << 8: dep.z, extr, extr.u
  SHRP,     // d, a, b, imm: (a:b) >> imm
  MUX1REV,  // d, a: byte reversal
  UNPACKL,  // d, a, b, imm: unpack{1,2,4}.l (k = 0, 1, 2)
  UNPACKH,  // d, a, b, imm: unpack{1,2,4}.h (k = 0, 1, 2)
  FMIN,
  FMAX,  // d, a, b: a < b ? a : b, a > b ? a : b
  // vectors of 8 bytes: integer lanes in general registers (imm: lane
  // bytes log2), f32 pairs in float registers
  PADD,
  PADDUS,    // d, a, b: unsigned saturating add (padd{1,2}.uuu)
  PSUB,      // d, a, b
  PMPY2,     // d, a, b: 16-bit lanes' low products
  PMPYU16,   // d, a, b: their high halves, unsigned
  PMPY2R,    // d, a, b: signed 16-bit lanes' 32-bit products (pmpy2.r)
  DEP,       // d, a, b, imm = pos | len << 8: a's low bits into b
  MIX2R,     // d, a, b: even 16-bit lanes of a above those of b
  PACK2USS,  // d, a, b: saturate 16-bit lanes to unsigned 8-bit (pack2.uss)
  MUX2,      // d, a, imm: 16-bit lanes permuted (mux2)
  PSHLI,
  PSHRI,
  PSHRUI,  // d, a, imm = count | lane log2 << 8 (16, 32-bit)
  PSPLAT,  // d, a: the low lane in every lane
  LDF8,
  STF8,  // f32 pairs: d, address / address, val
  FPMA,
  FPMS,  // d, a, b, c: a * b + c, a * b - c
  FPNEG,
  FPACK,  // d, a / d, a, b
  SETP,   // d = p6 ? 1 : 0
  SEL,    // d, x, y: p6 ? x : y
  ADDP,   // d, a, imm: p6 ? a + imm : a
  LD1,
  LD2,
  LD4,
  LD8,
  LDFS,
  LDFD,
  LDFF,    // d, address (+ imm in frames); ldf.fill
  LFETCH,  // address; imm 1: lfetch.excl
  ST1,
  ST2,
  ST4,
  ST8,
  STFS,
  STFD,
  STFSP,  // address, val (+ imm); stf.spill
  FMA,
  FMS,
  FNMA,  // d, a, b, c: a * b + c, a * b - c, c - a * b; imm FpPc
  FMERGES,
  FMERGENS,  // d, a, b: sign of a (negated), the rest of b
  FCMP,      // a, b: p6 = cond, p7 = !cond; aux 0 eq, 1 lt, 2 le
  FCVTFX,
  FCVTFXU,
  FCVTXF,  // d, a: trunc to signed, unsigned; signed to float
  XMAL,
  XMAHU,  // d, a, b: low and high unsigned product
  SETFSIG,
  SETFD,
  SETFS,  // float d from general a
  GETFSIG,
  GETFD,
  GETFS,  // general d from float a
  BRC,    // (p imm) branch to block sym
  FDIVD,
  FDIVS,
  FSQRTD,
  FSQRTS,  // f8 = f8 / f9, sqrt(f8): Intel's sequences
  IDIVS,
  IDIVU,
  IREMS,
  IREMU,  // d, a, b: word division by f8-f14
  ALLOC,  // d = ar.pfs; imm = sof | sol << 8
  MOVFB0,
  MOVTB0,
  MOVTPFS,  // d = b0 / b0 = a / ar.pfs = a
  MOVFLC,
  MOVTLC,
  CLOOP,  // d = ar.lc / ar.lc = a / br.cloop to block sym
  // software pipelining: d = pr / pr = a (p16-p63), ar.ec = imm,
  // pr.rot = imm, clrrrb, br.ctop to block sym
  MOVFPR,
  MOVTPR,
  MOVTEC,
  MOVPRROT,
  CLRRRB,
  CTOP,
  WTOP,
  BSP,      // d = ar.bsp after flushrs
  SYSCALL,  // r15, out0..: break, -errno in r8
  P_MV,
  P_FMV,
  P_LA,
  P_LAF,
  P_LAB,
  P_J,
  P_JR,
  P_CALL,
  P_CALLR,
  P_TAIL,
  P_RET,
  P_ENTRY,
  OP_COUNT
};

// CMP aux: the relation, of the low 32 bits, an immediate first operand,
// the predicates exchanged (the negated condition in p6), tbit, parallel
// .or.andcm mode (bits 6..7: 1 sets (pb,pb+1)=(1,0) on true, 2 sets
// (pb+1,pb)=(1,0) on true for De Morgan AND), and predicate pair index
// (bits 8..10: 0..4 for p6/p7 .. p14/p15)
enum CmpKind : u32 { CMP_EQ = 0,
                     CMP_LT = 1,
                     CMP_LTU = 2,
                     CMP_W32 = 1u << 2,
                     CMP_IMM = 1u << 3,
                     CMP_NOT = 1u << 4,
                     CMP_BIT = 1u << 5,
                     CMP_PAR_OR = 1u << 6,
                     CMP_PAR_AND = 2u << 6,
                     CMP_PAR = 3u << 6,
                     CMP_PAIR_SHIFT = 8,
                     CMP_UNC = 1u << 11,
                     CMP_WTOP = 1u << 12 };
// FMA precision: the register format (status field 1), single, double
enum FpPc : u8 { PC_EXT = 0,
                 PC_S = 1,
                 PC_D = 2 };

enum RelKind : u16 { REL_IMM64,
                     REL_PCREL21B,
                     REL_GPREL64,
                     REL_GPREL22 };  // REL_PCREL21B, REL_GPREL22 | slot << 4

struct IA64 : Target {
  IA64();
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  u32 spillSize(u8 cls) override { return cls == RC_FP ? 16 : 8; }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool remat(const MInst& m) override { return m.op == MOVI && m.nd == 1 && m.nu == 0; }
  u32 rematCost(const MInst& m) override {
    return m.op == P_LA || m.op == P_LAF || (m.op == MOVI && (m.imm < -(1ll << 21) || m.imm >= (1ll << 21))) ? 2 : 1;
  }
  // constants, addresses, float constants from general registers
  bool invariant(const MInst& m) override {
    return m.op == MOVI || m.op == P_LA || m.op == P_LAF || m.op == SETFS || m.op == SETFD || (m.op == ADDS && (m.flags & MF_FRAME));
  }
  const char* helpers() override;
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

}  // namespace ia64
