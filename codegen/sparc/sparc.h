// rivr - SPARC targets: V7 and V8 (32-bit SysV ABI) and V9 (64-bit, stack bias 2047)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace sparc {

// integer registers by hardware number; the FPRs as their 16 double
// registers %d0-%d30, F0 + k is %f2k:%f2k+1, a single in the even half
enum Reg : u32 {
  G0 = 0,
  G1 = 1,
  G2 = 2,
  G3 = 3,
  G4 = 4,
  O0 = 8,
  SP = 14,
  O7 = 15,
  L0 = 16,
  I0 = 24,
  FP = 30,
  I7 = 31,
  F0 = 32,
  F14 = 46,
  F15 = 47,
};

// argument and result registers %o0-%o5, argument doubles %d0-%d30 (a bit
// each in the aux of P_ENTRY, P_CALL and P_RET), result doubles %d0-%d14
constexpr u32 ARG_GPRS = 6, ARG_FPRS = 16, RET_FPRS = 8;
// V8: instructions after wr %y before its value may be read
constexpr u32 WRY_DELAY = 3;

// r[0] is the destination, r[1], r[2] the sources; ALU forms with nu 1
// take imm (simm13) as their second operand
enum Op : u16 {
  ADD,
  SUB,
  AND,
  OR,
  XOR,
  ANDN,
  ORN,
  XNOR,  // d, a, b|imm
  SLL,
  SRL,
  SRA,
  SLLX,
  SRLX,
  SRAX,  // d, a, b|imm (V9: SRL, SRA of the low word, extended)
  UMUL,
  SMUL,
  MULX,
  UDIVX,
  SDIVX,   // d, a, b|imm
  UDIV,    // d, a, b: V8, %y = 0
  SDIV,    // d, a, b, s: V8, %y = s (the dividend's sign)
  MULHU,   // d, a, b: V8 umul, rd %y
  MULSCC,  // d, a, b: V7 multiply step by %y and icc (N ^ V)
  WRY,     // a: wr a, %g0, %y
  RDY,     // d: rd %y
  MOVI,    // d, imm (simm13)
  SETHI,   // d, imm: bits 31:10 of d
  CMP,     // a, b|imm: subcc into icc and xcc
  ADDCC,
  SUBCC,  // d, a, b|imm: setting icc's carry for ADDX, SUBX
  ADDX,
  SUBX,    // d, a, b|imm: with the carry of icc
  SETCC,   // d, imm = condition (see cc below)
  MOVCC,   // d, x, y, imm = condition (MOV_IMM: d, y, aux = simm11) (V9)
  MOVR,    // d, rs1, y [, x], imm = rcond | MOV_IMM (aux = simm10) (V9)
  FMOVCC,  // d, x, y, imm = condition | single << 8 (V9)
  LDUB,
  LDSB,
  LDUH,
  LDSH,
  LDUW,
  LDSW,
  LDX,  // d, base [, index], imm
  STB,
  STH,
  STW,
  STX,  // base, val [, index], imm
  LDF,
  LDDF,
  STF,
  STDF,  // like the integer loads and stores
  BICC,  // imm = condition, sym = block
  BPR,   // rs1, imm = rcond, sym = block (V9)
  FADD,
  FSUB,
  FMUL,
  FDIV,
  FMADD,  // d, a, b, c: d = +-a * b +- c; imm: single | (neg << 1) (FMAF)
  FNEG,
  FABS,
  FSQRT,  // d, a; imm 1 single
  FCMP,   // a, b into fcc0; imm 1 single
  FITO,
  FXTO,  // d, a: the word (V9 doubleword) in an FPR; imm 1 single result
  FTOI,
  FTOX,  // d, a: truncated into an FPR; imm 1 single operand
  FSTOD,
  FDTOS,     // d, a
  TA,        // Linux system call, aux arguments
  FLUSHW,    // the register windows to the stack (V8: Linux trap 3)
  SAVE,      // imm = -frame size
  PREFETCH,  // base [, index], imm; aux = fcn (V9: 0 several reads, 2 several writes)
  P_MV,
  P_FMV,  // copies; P_FMV imm: 1 single, 2 odd source, 4 odd destination
  P_LA,
  P_LAF,  // d [, temp]: address of global / function sym
  P_LAB,  // d [, temp]: address of the jump table block sym
  P_J,
  P_JR,  // jump to block sym / to register r[0]
  P_CALL,
  P_CALLR,  // call function sym / register r[0]; imm: V8 result size (unimp)
  P_TAIL,   // sibling tail call to function sym; imm: RET_LEAF
  P_RET,
  P_ENTRY,  // imm: 1 leaf (no window), 2 V8 aggregate result (return + 12)
  // VIS 1 (V9): d, a, b of doubles; FNOT1 d, a; FZERO d; FPCMP d (an
  // integer), a, b with imm the opf; ALIGNADDR a sets GSR.align (alignaddr
  // a, %g0, %g0); FALIGNDATA d, a, b by it; FMOVRZ d, x, y, k: k ? x : y (V9 fmovr)
  FPADD16,
  FPADD32,
  FPSUB16,
  FPSUB32,
  FAND,
  FOR,
  FXOR,
  FANDNOT2,
  FORNOT2,
  FXNOR,
  FNOT1,
  FZERO,
  FPCMP,
  ALIGNADDR,
  FALIGNDATA,
  FMOVRZ,
  WRGSR,    // wr %g0, imm, %gsr (GSR.scale_factor for fpack16)
  FEXPAND,  // d (double), a (single; imm: 1 odd half)
  FPACK16,  // d (single; imm: 1 odd half, merges into d), a (double)
  FPMERGE,  // d (double), a (single), b (single): interleave bytes of a and b
  // VIS 3 (UltraSPARC T4): lane shifts d, a by the counts in b's lanes;
  // MOVXTOD, MOVWTOS d (an FPR), x; MOVDTOX, MOVSTOUW d, f; LZCNT d, a;
  // UMULXHI d, a, b
  FSLL16,
  FSRL16,
  FSRA16,
  FSLL32,
  FSRL32,
  FSRA32,
  MOVXTOD,
  MOVWTOS,
  MOVDTOX,
  MOVSTOUW,
  LZCNT,
  UMULXHI,
  // VIS 2: BMASK a sets GSR.mask (bmask a, %g0, %g0); BSHUFFLE d, a, b by it
  BMASK,
  BSHUFFLE,
  // CBcond (SPARC T4, Oracle SPARC Architecture 2011): a, b|aux (simm5),
  // imm = condition (CC_X: cxb, 64-bit), sym = block; no delay slot
  CBCOND,
  POPC,  // V9: popc rs2, rd (population count of 64-bit rs2)
  OP_COUNT
};

// condition: the Bicc/FBfcc code | CC_X (64-bit compare, xcc) | CC_F (fcc0);
// CB_NOP: a CBcond the emitter follows by a nop (a transfer after it)
const u32 CC_X = 0x10, CC_F = 0x20, CB_NOP = 0x40;
enum Cond : u8 { C_NEVER = 0,
                 C_E = 1,
                 C_LE = 2,
                 C_L = 3,
                 C_LEU = 4,
                 C_CS = 5,
                 C_ALWAYS = 8,
                 C_NE = 9,
                 C_G = 10,
                 C_GE = 11,
                 C_GU = 12,
                 C_CC = 13 };
enum FCond : u8 { FC_NE = 1,
                  FC_L = 4,
                  FC_UGE = 12,
                  FC_E = 9,
                  FC_GE = 11,
                  FC_LE = 13 };
enum RCond : u8 { RC_Z = 1,
                  RC_LEZ = 2,
                  RC_LZ = 3,
                  RC_NZ = 5,
                  RC_GZ = 6,
                  RC_GEZ = 7 };
const u32 MOV_IMM = 0x100;
// P_FMV flags
const u32 FMV_SINGLE = 1, FMV_ODDSRC = 2, FMV_ODDDST = 4, FMV_MERGE = 8;
// P_RET and P_ENTRY flags
const u32 RET_LEAF = 1, RET_AGG = 2, RET_MV = 4, RET_IMM = 8;
const i64 BIAS64 = 2047;

enum RelKind : u16 { REL_WDISP30,
                     REL_HI22_LO10,
                     REL_PC22_PC10,
                     REL_H44,
                     REL_HH };

// address forms of the 64-bit ABI's absolute code models (SPARC Compliance
// Definition 2.4.1, 3P-29 to 3P-31, figure 3.35b; GCC's -mcmodel names):
// medlow below 4 GB (sethi %hi, or %lo), medmid below 2^44 (sethi %h44, or
// %m44, sllx 12, or %l44), medany anywhere (sethi %hh, sethi %lm, or %hm,
// sllx 32, or, or %lo, a temporary); position-independent code PC-relative
enum AddrModel : u8 { AM_LOW,
                      AM_MID,
                      AM_ANY,
                      AM_PC };

inline bool fits13(i64 v) { return v >= -4096 && v <= 4095; }
inline bool fits11(i64 v) { return v >= -1024 && v <= 1023; }
inline bool fits10(i64 v) { return v >= -512 && v <= 511; }

struct SPARC : Target {
  explicit SPARC(bool v9, bool krnl = false);
  bool enableExt(std::string_view name) override;
  u32 constCost(i64 v) const override;
  u32 immCost(::Op op, i64 v) const override { return fits13(v) ? 0 : constCost(v); }
  u32 mulHighCost() const override { return v9 && !vis3 ? 16 : 1; }  // V9: four mulx (Sel::mulhu64)
  // v9: the 64-bit ABI; v8: the V8 multiply and divide instructions (V9
  // has them; V7 multiplies by steps in its own helpers); v8plus: V9
  // instructions in the 32-bit ABI, its registers' values 32-bit words
  bool v9, v8, krnl = false, v8plus = false, vis2 = false, vis3 = false, cbcond = false, prefetch = false;
  bool isa9() const { return v9 || v8plus; }
  void visUnit();
  const char* helpers() override;
  u32 hazard(const MInst* a, const MInst* b) override;
  // V9 has no rd %pc outside --pic: it flushes the UltraSPARC pipeline
  AddrModel addrModel() const {
    if (pic)
      return AM_PC;
    if (!v9 || loadAddr < 1ull << 32)
      return AM_LOW;
    return loadAddr < 1ull << 44 ? AM_MID : AM_ANY;
  }
  // a temporary of the address forms
  bool laTemp() const { return v9 && (addrModel() == AM_PC || addrModel() == AM_ANY); }
  // the instructions of the address forms (V8 pic: call .+8, sethi, or, add)
  u32 rematCost(const MInst& m) override {
    static const u8 n[] = {2, 4, 6, 5};
    return m.op == P_LA || m.op == P_LAF ? (!v9 && pic ? 4 : n[addrModel()]) : 1;
  }
  // Sel::maskTable's tables of the module being compiled
  const IRModule* tabMod = nullptr;
  u32 tabGlobal[2] = {};
  // V8+: whole registers, the 64-bit values of %g and %o (mulx, udivx)
  u32 spillSize(u8 cls) override { return cls == RC_INT && !isa9() ? 4 : 8; }
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  u32 flagsRes() override { return RES0; }
  bool addImm(const MInst& m, u32& r, i64& k) override {
    if (m.op != ADD || m.nu != 1 || m.r[0] != m.r[1] || !m.r[0] || m.flags)
      return false;
    r = m.r[0];
    k = m.imm;
    return true;
  }
  bool dispFits(const MInst& m, i64 d) override {
    if (m.flags || m.index || m.aux == 0x88 || !fits13(d))
      return false;
    return (m.op >= LDUB && m.op <= STDF) || m.op == PREFETCH;
  }
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool reloadCopy(u32 d, u32 s, MInst& m) override {
    if (ri.cls[d] != ri.cls[s])
      return false;
    setI(m, ri.cls[d] == RC_FP ? P_FMV : P_MV, d, s, 0);
    return true;
  }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool remat(const MInst& m) override { return (m.op == MOVI || m.op == SETHI || m.op == FZERO) && m.nd == 1 && m.nu == 0; }
  // li sequences, addresses, float constants (aux 1: a load from the pool)
  bool invariant(const MInst& m) override {
    switch (m.op) {
    case MOVI:
    case SETHI:
    case OR:
    case XOR:
    case SLLX:
    case P_LA:
    case P_LAF:
    case FZERO: return true;
    case ADD: return m.flags & MF_FRAME;
    case LDF:
    case LDDF: return m.aux == 1;
    default: return false;
    }
  }
  MInst addIndex(u32 d, u32 base, u32 index, u32 shift) override;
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

}  // namespace sparc
