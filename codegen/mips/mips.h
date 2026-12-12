// rivr - MIPS targets: o32 (MIPS II) and n64 (MIPS IV), both byte orders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace mips {

enum Reg : u32 {
  ZERO = 0,
  AT = 1,
  V0 = 2,
  V1 = 3,
  A0 = 4,
  A3 = 7,
  T8 = 24,
  T9 = 25,
  GP = 28,
  SP = 29,
  S8 = 30,
  RA = 31,
  HI = 32,
  LO = 33,  // never allocated: written by mult and div, read by mfhi and mflo
  F0 = 64,
  F12 = 76,  // FPRs as their own class
};

// r[0] is the destination, r[1], r[2] the sources; on n64 the word
// operations are the doubleword ones (addu is daddu, sll dsll, ...)
enum Op : u16 {
  ADDU,
  SUBU,
  AND,
  OR,
  XOR,
  NOR,
  SLT,
  SLTU,
  SLLV,
  SRLV,
  SRAV,  // d, a, b
  ADDIU,
  SLTI,
  SLTIU,
  ANDI,
  ORI,
  XORI,  // d, a, imm
  SLL,
  SRL,
  SRA,    // d, a, imm (0 .. word bits - 1)
  SLL32,  // d, a, imm: n64 32-bit sll, sign extending
  LUI,    // d, imm
  MULT,
  MULTU,
  DIV,
  DIVU,  // HI, LO, a, b (n64: dmult, ...)
  MFHI,
  MFLO,  // d, HI or LO
  LB,
  LBU,
  LH,
  LHU,
  LW,
  LWU,
  LD,  // d, base, imm
  SB,
  SH,
  SW,
  SD,  // base, val, imm
  LWC1,
  LDC1,
  SWC1,
  SDC1,  // FPR loads and stores, like the integer ones
  LWXC1,
  LDXC1,  // d, base, index (MIPS IV)
  SWXC1,
  SDXC1,  // base, val, index
  BEQ,
  BNE,  // a, b, sym = block
  BLEZ,
  BGTZ,
  BLTZ,
  BGEZ,  // a, sym
  BC1T,
  BC1F,  // sym: on FCC0
  FADD,
  FSUB,
  FMUL,
  FDIV,  // d, a, b; imm = 1 for single
  FMADD,
  FMSUB,
  FNMADD,
  FNMSUB,  // d, a, b, c: a * b + c, a * b - c and their negations (MIPS IV); imm = single
  FNEG,
  FABS,
  FSQRT,  // d, a; imm = single
  FCMP,   // a, b; imm = c.cond code | single << 4
  FSET,   // d, a, b: 0 or 1 by c.cond (imm as FCMP, invert << 5)
  CVT,    // d, a; imm = to fmt | from fmt << 8 (FMT_*)
  TRUNC,  // d (FPR), a; imm = from fmt | to 64-bit << 8
  MTC1,
  MFC1,
  DMTC1,
  DMFC1,  // d, a: moves between register files
  MOVN,
  MOVZ,     // d, a, c, d: d = a if c != 0 (== 0), MIPS IV
  FMOVN,    // d, a, c, d: FPRs moved if GPR c != 0; imm = single
  MOVT,     // d, a, d: d = a if FCC0 is set
  SYSCALL,  // aux = arguments; -errno on errors
  PREF,     // base, imm; aux = hint (MIPS IV: 0 load, 1 store)
  // MIPS32r2 / MIPS64r2 (--cpu +r2)
  MUL,  // d, a, b: 32-bit GPR product (clobbers HI/LO)
  CLZ,  // d, a; aux = 1 for 32-bit clz on n64
  ROTR,
  ROTRV,
  ROTR32,
  ROTRV32,  // d, a, imm / b; the 32 forms are n64's word rotates
  SEB,
  SEH,
  WSBH,
  DSBH,
  DSHD,  // d, a
  DEXT,  // d, a, imm = pos | size << 8 (n64; ext on o32)
  DINS,  // d, a, d, imm = pos | size << 8 (n64; ins on o32)
  P_MV,
  P_FMV,
  P_LA,
  P_LAF,
  P_LAB,
  P_J,
  P_JR,
  P_CALL,
  P_CALLR,
  P_TAIL,  // j to function sym: a sibling call (aux as P_CALL's)
  P_RET,
  P_ENTRY,
  P_NOP,  // a hazard's nop (or only CFI, imm 1: no code)
  OP_COUNT
};

enum Fmt : u8 { FMT_S = 16,
                FMT_D = 17,
                FMT_W = 20,
                FMT_L = 21 };
// c.cond.fmt condition codes: ordered quiet compares
enum Cond : u8 { C_EQ = 2,
                 C_OLT = 4,
                 C_OLE = 6 };
enum RelKind : u16 { REL_26,
                     REL_ABS,
                     REL_PCHL };  // jal; the address by lui, addiu (n64: 6 instructions)
enum Ext : u32 { EXT_R1 = 1u << 0,
                 EXT_R2 = 1u << 1 };

inline bool fits16(i64 v) { return v >= -32768 && v <= 32767; }
inline bool fitsU16(i64 v) { return v >= 0 && v <= 0xffff; }

inline MInst mMV(u32 d, u32 s) { return mI(P_MV, d, s, 0); }

// registers per file in the aux masks of P_ENTRY, P_CALL and P_RET: the
// argument registers $4-$11 and f12-f19, the result registers
constexpr u32 AUX_REGS = 8;

void li(Vec<MInst>& out, u32 rd, i64 v, bool w64);

struct MIPS : Target {
  MIPS(bool bigEndian, bool n64, bool krnl = false);
  bool w64;           // n64 (MIPS IV), else o32 (MIPS II)
  bool krnl = false;  // krnl microkernel IoRing ABI
  u32 constCost(i64 v) const override {
    Vec<MInst> t;
    li(t, 0, v, w64);
    return t.n;
  }
  u32 immCost(::Op op, i64 v) const override { return (op == ::Op::Add ? fits16(v) : fitsU16(v)) ? 0 : constCost(v); }
  u32 spillSize(u8 cls) override { return cls == RC_INT && !w64 ? 4 : 8; }
  bool enableExt(std::string_view name) override;
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool remat(const MInst& m) override {
    return m.nd == 1 && ((m.nu == 1 && m.r[1] == ZERO && (m.op == ADDIU || m.op == ORI)) || (m.op == LUI && m.nu == 0));
  }
  // li sequences, addresses, float constants (aux 1: a load from the pool)
  bool invariant(const MInst& m) override {
    switch (m.op) {
    case ADDIU:
    case ORI:
    case LUI:
    case SLL:
    case P_LA:
    case P_LAF:
    case MTC1:
    case DMTC1:
    case CVT: return true;
    case LDC1: return m.aux == 1;
    default: return false;
    }
  }
  // P_LA, P_LAF: lui, addiu (n64 lui, then daddiu and dsll by 16 twice and
  // daddiu); pic lui, addiu, addu from the function's address
  u32 rematCost(const MInst& m) override { return m.op == P_LA || m.op == P_LAF ? (m.nu ? 3 : w64 ? 6
                                                                                                  : 2)
                                                                                : 1; }
  void finalize(MFunc& f) override;
  u32 hazard(const MInst* a, const MInst* b) override;
  void hazards(MFunc& f);
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  u64 elfRelInfo(u32 sym, u32 type) override;
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override;
};

}  // namespace mips
