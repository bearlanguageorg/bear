// rivr - RISC-V target (RV64IMFD; RV32 planned on the same code)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace riscv {

enum Reg : u32 {
  ZERO = 0,
  RA = 1,
  SP = 2,
  GP = 3,
  TP = 4,
  T0 = 5,
  T1 = 6,
  T2 = 7,
  S0 = 8,
  S1 = 9,
  A0 = 10,
  A7 = 17,
  S2 = 18,
  S11 = 27,
  T3 = 28,
  T6 = 31,
  F0 = 64,
  FA0 = 74,
  FT10 = 94,
  FT11 = 95,  // f0..f31 as their own class
  V0 = 96,    // RVV v0..v31, the vector class
};

enum Op : u16 {
  ADD,
  SUB,
  SLL,
  SLT,
  SLTU,
  XOR,
  SRL,
  SRA,
  OR,
  AND,
  MUL,
  MULH,
  MULHU,
  DIV,
  DIVU,
  REM,
  REMU,
  ADDI,
  SLTI,
  SLTIU,
  XORI,
  ORI,
  ANDI,
  ADDIW,
  SLLI,
  SRLI,
  SRAI,
  LB,
  LH,
  LW,
  LD,
  LBU,
  LHU,
  LWU,
  SB,
  SH,
  SW,
  SD,
  BEQ,
  BNE,
  BLT,
  BGE,
  BLTU,
  BGEU,
  LUI,
  AUIPC,
  JAL,
  JALR,
  ECALL,
  PREFETCH,  // Zicbop prefetch.r/.w: base; imm = the ORI immediate (offset | 1 or 3)
  // F/D (and later Zfh/Q): imm holds the fmt field, conversions add flags
  FLW,
  FLD,
  FSW,
  FSD,
  FLH,
  FSH,  // Zfhmin
  FADD,
  FSUB,
  FMUL,
  FDIV,
  FSGNJN,
  FSQRT,
  FSGNJX,  // d, a / d, a, a (fabs)
  FMADD,   // d, a, b, c: d = a * b + c rounded once (R4); imm >> 4: negated product (1), addend (2)
  FEQ,
  FLT,
  FLE,      // int rd
  FCVT_FF,  // imm = dst fmt | src fmt << 4
  FCVT_FI,
  FCVT_IF,  // float from int, int from float; imm = fmt | unsigned << 4
  FMV_FX,
  FMV_XF,  // bit moves between register files
  FLI,     // Zfa: d = table entry; imm = fmt | index << 8
  FROUND,  // Zfa: d, a rounded to an integral value; imm = fmt | static rounding mode << 4
  ADDW,
  SUBW,
  MULW,
  SLLIW,
  SRLIW,
  SRAIW,
  SLLW,
  SRLW,
  SRAW,
  DIVW,
  DIVUW,
  REMW,
  REMUW,  // RV64 32-bit forms, sign extending
  // Zbb: rotates (W forms sign extend), and-not, or-not, xnor, byte
  // reversal and narrow extensions
  ROL,
  ROR,
  RORI,
  ROLW,
  RORW,
  RORIW,
  ANDN,
  CZERO_EQZ,
  CZERO_NEZ,  // Zicond: d = a unless b is zero / nonzero, else 0
  ORN,
  XNOR,
  REV8,
  SEXTB,
  SEXTH,
  ZEXTH,
  CLZ,
  CLZW,
  CTZ,
  CTZW,
  CPOP,
  CPOPW,
  // Zbc: carry-less multiplication
  CLMUL,
  CLMULH,
  MIN,
  MINU,
  MAX,
  MAXU,
  // Zba: add.uw (zext.w with zero), rd = (rs1 << n) + rs2, .uw forms
  ADDUW,
  SH1ADD,
  SH2ADD,
  SH3ADD,
  SH1ADDUW,
  SH2ADDUW,
  SH3ADDUW,
  SLLIUW,
  // Zbs: rd = rs1 with bit rs2 & 63 (imm) set, cleared, inverted / rd = that bit
  BSET,
  BCLR,
  BINV,
  BEXT,
  BSETI,
  BCLRI,
  BINVI,
  BEXTI,
  // V: vsetvli rd, rs1, imm = vtype; loads d, base and stores base, value
  VSETVLI,
  VLE8,
  VLE16,
  VLE32,
  VLE64,
  VSE8,
  VSE16,
  VSE32,
  VSE64,
  // d, vs2, vs1 / rs1 / imm (vi forms): the operation is vs2 op src
  VADD_VV,
  VSUB_VV,
  VAND_VV,
  VOR_VV,
  VXOR_VV,
  VMUL_VV,
  VSADDU_VV,
  VMIN_VV,
  VMAX_VV,
  VMINU_VV,
  VMAXU_VV,
  VADD_VX,
  VSUB_VX,
  VRSUB_VX,
  VAND_VX,
  VOR_VX,
  VXOR_VX,
  VMUL_VX,
  VSADDU_VX,
  VMIN_VX,
  VMAX_VX,
  VMINU_VX,
  VMAXU_VX,
  VSLL_VX,
  VSRL_VX,
  VSRA_VX,
  VADD_VI,
  VAND_VI,
  VOR_VI,
  VXOR_VI,
  VSADDU_VI,
  VRSUB_VI,
  VSLL_VI,
  VSRL_VI,
  VSRA_VI,
  VROR_VI,
  VFADD_VV,
  VFSUB_VV,
  VFMUL_VV,
  VFDIV_VV,
  VFMIN_VV,
  VFMAX_VV,
  VFSGNJN_VV,
  VFSGNJX_VV,
  VFSQRT_V,
  VFADD_VF,
  VFSUB_VF,
  VFRSUB_VF,
  VFMUL_VF,
  VFDIV_VF,
  VFRDIV_VF,
  VFMIN_VF,
  VFMAX_VF,
  VFMACC_VV,   // d, d, a, b: d += a * b; imm: negated product (1), addend (2)
  VFMACC_VF,   // d, d, rs1 (fp), vs2: d += rs1 * vs2; imm: same
  VFWMACC_VV,  // Zvfh widening f16->f32: d, d, a, b under SEW 16; imm: same
  VFWMUL_VV,   // Zvfh widening f16->f32: d, vs2, vs1 under SEW 16 (early def)
  VMACC_VV,    // d, d, vs1, vs2: d += vs1 * vs2
  VMACC_VX,    // d, d, rs1, vs2: d += rs1 * vs2
  VNMSAC_VV,   // d, d, vs1, vs2: d -= vs1 * vs2
  VNMSAC_VX,   // d, d, rs1, vs2: d -= rs1 * vs2
  VWADDU_VV,   // d, vs2, vs1: widening unsigned add (early def)
  VWADD_VV,    // d, vs2, vs1: widening signed add (early def)
  VWSUBU_VV,   // d, vs2, vs1: widening unsigned sub (early def)
  VWSUB_VV,    // d, vs2, vs1: widening signed sub (early def)
  VWMULU_VV,   // d, vs2, vs1: widening unsigned mul (early def)
  VWMULU_VX,   // d, vs2, rs1: widening unsigned mul (early def)
  VWMUL_VV,    // d, vs2, vs1: widening signed mul (early def)
  VWMUL_VX,    // d, vs2, rs1: widening signed mul (early def)
  VWMACCU_VV,  // d, d, vs1, vs2: widening unsigned mac
  VWMACCU_VX,  // d, d, rs1, vs2: widening unsigned mac
  VWMACC_VV,   // d, d, vs1, vs2: widening signed mac
  VWMACC_VX,   // d, d, rs1, vs2: widening signed mac
  VMV_V_X,
  VFMV_V_F,  // d, scalar
  VMV1R_V,   // d, s; imm = registers - 1 (whole group, any vl)
  // lane masks: compares into the mask register v0 (d), vector masks by
  // vmv.v.i and vmerge.vim under v0; mask counts and set-before-first
  VMSEQ_VV,
  VMSEQ_VX,
  VMSEQ_VI,
  VMSNE_VI,
  VMSNE_VV,
  VMSNE_VX,
  VMV_V_I,
  VMERGE_VIM,  // d, imm / d, d, imm
  VADD_VIM,    // d, d, imm under v0.t (masked accumulate)
  VCPOP_M,
  VMSBF_M,  // d, mask s
  VID_V,    // d: lane j is j
  VLE8FF,
  VLE16FF,
  VLE32FF,
  VLE64FF,  // fault-only-first loads, like VLE8
  CSRR_VL,  // d = vl
  // narrower elements in lanes: vzext/vsext.vf2, vf4, vf8 d, s (early defs:
  // no overlap with the narrower source), vnsrl.wi d, s, imm
  VZEXT_VF2,
  VZEXT_VF4,
  VZEXT_VF8,
  VSEXT_VF2,
  VSEXT_VF4,
  VSEXT_VF8,
  VFWCVT_F_F,
  VFNCVT_F_F,  // Zvfhmin: d, s under the narrower SEW
  VNSRL_WI,
  VNSRL_WX,
  VNCLIPU_WI,
  VMSLT_VV,  // v0 = lanes vs2 < vs1 (signed)
  VMSLT_VX,
  VMSLTU_VV,  // v0 = lanes vs2 < vs1 (unsigned)
  VMSLTU_VX,
  VMSLE_VV,
  VMSLE_VX,
  VMSLE_VI,
  VMSLEU_VV,
  VMSLEU_VX,
  VMSLEU_VI,
  VMSGT_VX,
  VMSGT_VI,
  VMSGTU_VX,
  VMSGTU_VI,
  VMFEQ_VV,
  VMFEQ_VF,
  VMFNE_VV,
  VMFNE_VF,
  VMFLT_VV,
  VMFLT_VF,
  VMFLE_VV,
  VMFLE_VF,
  VMFGT_VF,
  VMFGE_VF,
  VFCVT_F_X,
  VFCVT_F_XU,
  VFCVT_RTZ_X_F,
  VFCVT_RTZ_XU_F,
  // reductions: vd[0] = vs1[0] op the active lanes of vs2; element 0 to and
  // from a general register
  VREDSUM_VS,
  VREDAND_VS,
  VREDOR_VS,
  VREDXOR_VS,
  VWREDSUMU_VS,  // vd[0] (2 * SEW) = vs1[0] + the zero-extended lanes of vs2
  VMV_S_X,
  VMV_X_S,
  VFREDUSUM_VS,  // unordered float sum
  VFREDOSUM_VS,  // ordered IEEE-754 float sum
  VFMV_S_F,
  VFMV_F_S,
  VSLIDE1UP_VX,
  VFSLIDE1UP_VF,
  VSLIDEDOWN_VI,
  // strided: d, base, stride / base, value, stride
  VLSE8,
  VLSE16,
  VLSE32,
  VLSE64,
  VSSE8,
  VSSE16,
  VSSE32,
  VSSE64,
  // pseudo instructions
  P_MV,
  P_LA,
  P_J,
  P_CALL,
  P_RET,
  P_ENTRY,
  P_FMV,
  P_LAB,
  P_JR,  // d = address of block sym (auipc, addi) / jr s
  P_CALLR,
  P_LAF,   // jalr s / d = address of function sym
  P_TAIL,  // tail call to function sym (auipc t1, jr t1): a sibling call (aux as P_CALL's)
  OP_COUNT
};

enum FpFmt : u8 { FMT_S = 0,
                  FMT_D = 1,
                  FMT_H = 2,
                  FMT_Q = 3 };
inline u8 fpFmt(u8 ty) { return ty == IT_F32 ? FMT_S : ty == IT_F64 ? FMT_D
                                                   : ty == IT_F16   ? FMT_H
                                                                    : FMT_Q; }

// F_R1: R-type with one source and a fixed rs2 field
// F_VSET vsetvli, F_VL/F_VS vector loads and stores, F_V OP-V arithmetic, F_VU splats
// F_VM a mask unary (vs1 field fixed in rs2), F_VLS/F_VSS strided loads and stores (stride rs2 last)
enum Fmt : u8 { F_R,
                F_I,
                F_SH,
                F_LD,
                F_S,
                F_B,
                F_U,
                F_JAL,
                F_JALR,
                F_SYS,
                F_FP,
                F_P,
                F_R1,
                F_VSET,
                F_VL,
                F_VS,
                F_V,
                F_VU,
                F_VM,
                F_R4,
                F_VLS,
                F_VSS };
// optional extensions
enum Ext : u32 { EXT_ZBA = 1u << 0,
                 EXT_ZBB = 1u << 1,
                 EXT_V = 1u << 2,
                 EXT_ZVBB = 1u << 3,
                 EXT_C = 1u << 4,
                 EXT_ZBS = 1u << 5,
                 EXT_ZICOND = 1u << 6,
                 EXT_ZICBOP = 1u << 7,
                 EXT_ZFA = 1u << 8,
                 EXT_ZVFHMIN = 1u << 9,
                 EXT_ZVFH = 1u << 10,
                 EXT_XTHEADVECTOR = 1u << 11,
                 EXT_ZBC = 1u << 12 };

struct OpInfo {
  const char* name;
  u8 fmt, opc, f3, f7, rs2 = 0;
};  // rs2: fixed for F_R1, F_VM; lumop of F_VL
extern const OpInfo info[];

inline bool fits12(i64 v) { return v >= -2048 && v <= 2047; }

inline MInst mB(u16 op, u32 a, u32 b, u32 blk) {
  MInst m;
  m.op = op;
  m.nu = 2;
  m.r[0] = a;
  m.r[1] = b;
  m.sym = blk;
  return m;
}
inline MInst mU(u16 op, u32 rd, i64 imm) {
  MInst m;
  m.op = op;
  m.nd = 1;
  m.r[0] = rd;
  m.imm = imm;
  return m;
}
inline MInst mMV(u32 rd, u32 rs) { return mI(P_MV, rd, rs, 0); }

// auipc and addi, jalr, a load (I-type low part) or a store (S-type), or a 4-byte jal
enum RelKind : u16 { REL_PCREL_PAIR,
                     REL_CALL_PAIR,
                     REL_PCREL_LD,
                     REL_PCREL_ST,
                     REL_JAL };

void li(Vec<MInst>& out, u32 rd, i64 v, bool zbs, bool zba = false);

struct RISCV : Target {
  bool krnl = false;
  explicit RISCV(bool krnl = false);
  u32 constCost(i64 v) const override {
    Vec<MInst> t;
    li(t, 0, v, ext & EXT_ZBS, ext & EXT_ZBA);
    return t.n;
  }
  u32 immCost(::Op op, i64 v) const override { return fits12(v) ? 0 : constCost(v); }
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  bool addImm(const MInst& m, u32& r, i64& k) override {
    if (m.op != ADDI || m.r[0] != m.r[1] || !m.r[0] || (m.flags & (MF_FRAME | MF_INARG | MF_DATA)))
      return false;
    r = m.r[0];
    k = m.imm;
    return true;
  }
  bool dispFits(const MInst& m, i64 d) override {
    if ((m.flags & (MF_FRAME | MF_INARG | MF_DATA)) || !fits12(d))
      return false;
    u8 fmt = info[m.op].fmt;
    return fmt == F_LD || fmt == F_S;
  }
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool reloadCopy(u32 d, u32 s, MInst& m) override;
  bool fullCopy(const MInst& m) override;
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool earlyDef(const MInst& m) override {
    return (m.op >= VZEXT_VF2 && m.op <= VNCLIPU_WI) || (m.op >= VWADDU_VV && m.op <= VWMUL_VX) ||
           m.op == VFWMUL_VV || m.op == VSLIDE1UP_VX || m.op == VFSLIDE1UP_VF;
  }
  bool remat(const MInst& m) override {
    if (m.nd != 1)
      return false;
    if (!m.nu && (m.op == LUI || m.op == P_LA || m.op == P_LAF || m.op == FLI))
      return true;
    if (m.nu == 1 && m.r[1] == ZERO && (m.op == ADDI || m.op == BSETI))
      return true;
    if (m.nu == 1 && m.r[1] == SP &&
        ((m.op == ADDI && (m.flags & MF_FRAME)) || ((m.flags & MF_INARG) && (m.op == LD || m.op == FLD))))
      return true;
    return false;
  }
  u32 rematCost(const MInst& m) override { return m.op == P_LA || m.op == P_LAF ? 2 : 1; }
  // li sequences, addresses, float constants from integer registers
  bool invariant(const MInst& m) override {
    switch (m.op) {
    case LUI:
    case ADDI:
    case ADDIW:
    case ADDUW:
    case SLLI:
    case BSETI:
    case BCLRI:
    case P_LA:
    case P_LAF:
    case FMV_FX:
    case FLI: return true;
    default: return false;
    }
  }
  bool enableExt(std::string_view name) override;
  void afterAlloc(MFunc& f) override;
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

}  // namespace riscv
