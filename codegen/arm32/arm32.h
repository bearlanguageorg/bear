// rivr - 32-bit ARM target: ARMv7-A, A32 encoding, VFPv3-D16, AAPCS-VFP
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace arm32 {

// d0-d15 hold doubles, and singles in their low half (s0, s2, ...); the odd
// singles exist only as calling convention locations. NEON vectors are q8-q15
// (d16-d31, which only NEON's D32 register file has)
enum Reg : u32 {
  R0 = 0,
  R7 = 7,
  R12 = 12,
  SP = 13,
  LR = 14,
  PC = 15,
  D0 = 64,
  D8 = 72,
  D14 = 78,
  D15 = 79,
  S0 = 96,  // S0 + k for odd k: s1, s3, ..., s31
  Q0 = 128,
  Q8 = 136,
};
inline bool isSOdd(u32 r) { return r >= S0 && r < S0 + 32; }
inline u32 dOf(u32 r) { return isSOdd(r) ? D0 + (r - S0) / 2 : r; }
inline bool isQ(u32 r) { return r >= Q0 && r < Q0 + 16; }
// the low d register of q register r
inline u32 qLow(u32 r) { return D0 + 2 * (r - Q0); }

enum Ext : u32 { EXT_IDIV = 1u << 0,
                 EXT_VFPV4 = 1u << 1,
                 EXT_NEON = 1u << 2,
                 EXT_V6 = 1u << 3 };

enum Cond : u8 { EQ,
                 NE,
                 HS,
                 LO,
                 MI,
                 PL,
                 VS,
                 VC,
                 HI,
                 LS,
                 GE,
                 LT,
                 GT,
                 LE,
                 AL };

// shifted register operands: imm = type | amount << 2
enum Shift : u8 { LSL,
                  LSR,
                  ASR,
                  ROR };

enum Op : u16 {
  // d, a, b (b shifted by imm)
  ANDR,
  EORR,
  SUBR,
  RSBR,
  ADDR,
  ORRR,
  BICR,
  // d, a, imm (an encodable immediate; ADDI/SUBI of SP take any)
  ANDI,
  EORI,
  SUBI,
  RSBI,
  ADDI,
  ORRI,
  BICI,
  MVNR,  // d, a (shifted by imm)
  LSLI,
  LSRI,
  ASRI,
  RORI,  // d, a, imm
  LSLR,
  LSRR,
  ASRR,
  RORR,  // d, a, count
  CMPR,
  CMPI,
  CMNI,  // a, b (shifted by imm) / a, imm
  MUL,
  MULHU,
  SDIV,
  UDIV,  // d, a, b (mulhu: umull into a scratch low word)
  MLA,   // d, a, b, c: d = c + a * b
  MLS,   // d, a, b, c: d = c - a * b
  SXTB,
  SXTH,
  UXTB,
  UXTH,
  REV,  // d, a
  UBFX,
  SBFX,  // d, a, imm = width | lsb << 8
  BFI,   // d, d, a, imm = width | lsb << 8: a's low bits into d's field
  BFC,   // d, d, imm: d's field cleared
  // loads: d, base [, index << shift]; stores: base, value [, index]; imm displacement
  LDR,
  LDRB,
  LDRH,
  LDRSB,
  LDRSH,
  STR,
  STRB,
  STRH,
  VLDRS,
  VLDRD,
  VSTRS,
  VSTRD,
  // VFP, imm 1 for double precision
  VADD,
  VSUB,
  VMUL,
  VDIV,
  VFMA,  // d, a, b (vfma: d, a, b, c, d = c + a * b)
  VMLA,
  VMLS,
  VNMLS,  // d, a, b, d: d + a * b, d - a * b, a * b - d, the product rounded (VFPv3)
  VNEG,
  VABS,
  VSQRT,  // d, a
  VCMP,   // a, b, then vmrs into the flags
  VCVTDS,
  VCVTSD,  // d, a: single to double, double to single
  VCVTSH,
  VCVTHS,  // VFPv4, half in the low 16 bits of a single
  VCVTFI,
  VCVTIF,  // d, a: to float, to integer (in a single); imm |= 2 unsigned
  VMOVSR,
  VMOVRS,   // d, a: single from core register, core register from single
  VMOVDRR,  // d, lo, hi
  VMOVI,    // d, imm = the 8-bit immediate
  // NEON on q registers; imm = lane size (0 8, 1 16, 2 32 bits)
  NADD,
  NSUB,
  NMUL,
  NAND,
  NORR,
  NEOR,
  NCEQ,
  NCGT,  // d, a, b: signed a > b
  NFADD,
  NFSUB,
  NFMUL,  // d, a, b: f32 lanes
  NMLA,
  NMLS,
  NMULL,
  NMLAL,
  NMLSL,  // d, a, b [, d]: widening mul/mla/mls of low d halves; imm = size | unsigned << 2
  NADDL,
  NADDW,
  NSUBL,
  NSUBW,  // d, a, b: widening add/sub (L: d+d, W: q+d); imm = size | unsigned << 2
  NFMLA,
  NFMLS,  // d, a, b, d: d + a * b, d - a * b (f32: the product rounded)
  NMVN,
  NNEG,
  NABS,
  NFNEG,
  NFABS,  // d, a
  NMIN,
  NMAX,
  NMINU,
  NMAXU,  // d, a, b: signed/unsigned lane min/max
  NCEQZ,  // d, a: lane masks of a's zero lanes
  NCLTZ,  // d, a: lane masks of a's negative lanes (vclt #0)
  NSHL,
  NSHRU,
  NSHRS,  // d, a; imm = count, aux = lane bits
  NSRI,   // d, d, a: shift right (as NSHRU) and insert
  NDUP,   // d, core register a
  NDUPS,  // d, the single in a's low half
  NLD1,
  NST1,     // d, address / address, val: vld1.8 and vst1.8 of the two d registers, of aux 8
            // bytes one d register, of 4 its first word (vld1.32/vst1.32 lane 0)
  NMOVL,    // d, a: vmovl of a's low d register, imm = log2 source lane bytes, aux 1 signed
  NMOVN,    // d, a: d's low d register = vmovn of a, imm = log2 narrowed lane bytes
  NQMOVUN,  // d, a: d's low d register = vqmovun.s of a, imm = log2 narrowed lane bytes
  NFOLD,    // d, a: d's low d register = a's halves or'ed
  NSHRN,    // d, a: d's low d register = a's halves shifted right by 4, narrowed to bytes
  VMOVRRD,  // lo, hi, a: the core registers of q a's low d register
  CLZ,
  RBIT,  // d, a
  SEL,
  FSEL,   // d, x, y, imm = condition (| double << 4): d = cond ? x : y
  SETCC,  // d, imm = condition
  BCC,    // imm = condition, sym = block
  SVC,    // aux = argument count
  PUSH,
  POP,  // imm = register mask
  VPUSH,
  VPOP,  // imm = first d register | count << 8
  ADDSR,
  SUBSR,
  ADCR,
  SBCR,  // d, a, b (shifted by imm): adds and subs set the carry, adc and sbc read it
  ADDSI,
  SUBSI,
  ADCI,
  SBCI,  // d, a, imm (encodable)
  P_MV,
  P_FMV,  // d, a; P_FMV imm 1 for a single
  P_LI,   // d, imm: any 32-bit constant
  P_LA,
  P_LAF,
  P_LAB,  // d = address of data, function, block sym (PC-relative)
  P_JR,
  P_CALLR,  // a: bx, blx
  P_J,
  P_CALL,
  P_TAIL,
  P_RET,
  P_ENTRY,  // P_RET imm 1: the epilogue's pop returned
  P_CFI,    // no code, call frame information only
  OP_COUNT
};

const u32 DWARF_D0 = 256;
// aux of ldr, str, ldrh, ...: post-indexed [rn], #c and pre-indexed [rn, #c]!;
// UREG: by the register of the last use, [rn], rm and [rn, rm]!
const u32 AUX_POST = 1u << 30, AUX_PRE = 1u << 29, AUX_UREG = 1u << 28;
enum RelKind : u16 { REL_CALL,
                     REL_JUMP,
                     REL_MOVWT,
                     REL_MOVWT_ABS,
                     REL_WORD,
                     REL_WORD_ABS };

// an encodable modified immediate: rotation << 8 | imm8, or -1
inline i32 armImm(u32 v) {
  for (u32 r = 0; r < 16; r++) {
    u32 x = r ? v << (2 * r) | v >> (32 - 2 * r) : v;
    if (x <= 0xff)
      return (i32)(r << 8 | x);
  }
  return -1;
}

struct ARM32 : Target {
  ARM32();
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  u32 flagsRes() override { return RES0; }
  bool addImm(const MInst& m, u32& r, i64& k) override;
  bool dispFits(const MInst& m, i64 d) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  u32 spillSize(u8 cls) override {
    return cls == RC_INT ? 4 : cls == RC_VEC ? 16
                                             : 8;
  }
  u32 spillAlign(u8 cls) override { return cls == RC_INT ? 4 : 8; }
  bool vecSpills() override { return true; }
  bool reloadCopy(u32 d, u32 s, MInst& m) override {
    if (ri.cls[d] != ri.cls[s] || isSOdd(d) || isSOdd(s))
      return false;
    setI(m, ri.cls[d] == RC_FP ? P_FMV : P_MV, d, s, 0);
    return true;
  }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool earlyDef(const MInst& m) override { return (m.aux & (AUX_POST | AUX_PRE)) && m.op >= STR && m.op <= STRH; }
  bool remat(const MInst& m) override { return (m.op == P_LI || m.op == P_LA || m.op == P_LAF) && m.nd == 1; }
  // constants, addresses, float constants from integer registers
  bool invariant(const MInst& m) override {
    return remat(m) || m.op == VMOVI || m.op == VMOVSR || m.op == VMOVDRR || m.op == NDUP || m.op == NDUPS ||
           (m.op == ADDI && (m.flags & MF_FRAME));
  }
  // movw, movt (plus add pc when PIC)
  u32 rematCost(const MInst& m) override { return m.op == P_LA || m.op == P_LAF ? (pic ? 3 : 2) : 1; }
  MInst addIndex(u32 d, u32 base, u32 index, u32 shift) override;
  bool enableExt(std::string_view name) override;
  void afterAlloc(MFunc& f) override;
  void finalize(MFunc& f) override;
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  void relAddend(u32 type, u8* p, i64 addend, u32 size) override;
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override;
};

}  // namespace arm32
