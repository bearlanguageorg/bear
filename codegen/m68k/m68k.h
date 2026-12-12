// rivr - Motorola 68k target: 68020 with a 68881/68882 FPU, Linux ABI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace m68k {

// data registers d0-d7 (RC_INT), address registers a0-a7 (RC_ADDR, a7 the
// stack pointer), floating-point registers fp0-fp7 (RC_FP)
enum Reg : u32 { D0 = 0,
                 D1 = 1,
                 D6 = 6,
                 D7 = 7,
                 A0 = 8,
                 A1 = 9,
                 A5 = 13,
                 A6 = 14,
                 SP = 15,
                 FP0 = 16,
                 FP1 = 17,
                 FP6 = 22,
                 FP7 = 23 };
constexpr u32 NFILE = 8;  // the registers of each file
// trap #0: the number in d0, arguments in d1-d5 and a0, the result in d0
inline constexpr u32 sysRegs[] = {D0 + 1, D0 + 2, D0 + 3, D0 + 4, D0 + 5, A0};
inline bool isD(u32 r) { return r < 8; }
inline bool isA(u32 r) { return r >= 8 && r < 16; }

// Memory operands: loads r[0] = d, r[1] = base; stores r[0] = base, r[1] =
// value; MF_DATA has no base register (absolute global sym + imm), the
// operands after it move up; an index r[m.index] << shift is the last use.
// Two-address operations have r[0] = def and r[1] = use of the same vreg.
enum Op : u16 {
  ADD,
  SUB,
  AND,
  OR,
  EOR,
  MULS,
  DIVS,
  DIVU,  // d, d, s
  ADDI,
  SUBI,
  ANDI,
  ORI,
  EORI,
  MULSI,  // d, d, imm
  ADDIX,
  SUBIX,  // d, d, imm: addi.l, subi.l (addq, subq) into a data register, X the carry
  ADDX,
  SUBX,  // d, d, s: addx.l, subx.l of data registers
  NEGX,  // d, d: negx.l, 0 - d - X
  NEG,
  NOT,
  EXTB,
  EXTW,
  ZEXTB,
  ZEXTW,  // d, d: neg.l, not.l, extb.l, ext.l, and.l #$ff / #$ffff
  BSWAP16,
  BSWAP32,  // d, d: the low 16 bits zero extended, the word
  LSL,
  LSR,
  ASR,
  ROL,
  ROR,  // d, d, count register (modulo 64)
  LSLI,
  LSRI,
  ASRI,
  ROLI,
  RORI,  // d, d, imm 1..31
  // 68020 bit fields, imm = offset from bit 31 | width << 8
  BFINS,   // d, d, s: s's low bits into d's field
  BFEXTU,  // d, s
  BFEXTS,
  DIVSL,
  DIVUL,  // r, q, q, s: remainder and quotient of q / s
  MULUL,  // h, l, l, s: the 64-bit unsigned product l * s
  CMP,
  CMPI,
  TST,    // a, b / a, imm / a: the flags of a - b
  SCC,    // d, imm = condition: 1 where it holds, else 0
  BCC,    // imm = condition, sym = block
  MOVEI,  // d, imm
  LEA,    // d, memory: address register d
  LD8U,
  LD8S,
  LD16U,
  LD16S,
  LD32,  // d, memory
  ST8,
  ST16,
  ST32,  // memory, value
  STI8,
  STI16,
  STI32,  // memory; aux = immediate
  // 68881
  FLDS,
  FLDD,
  FSTS,
  FSTD,    // like the integer loads and stores
  FMOVEI,  // d, imm = bits; aux = 1 for single
  FADD,
  FSUB,
  FMUL,
  FDIV,  // d, d, s
  FNEG,
  FABS,
  FSQRT,
  FINTRZ,  // d, s
  FRND,    // d, d, SP: rounded to imm bytes (4, 8) through slot sym
  FFIX,    // d, d, b: -mieee double d = a op b rounded once (slot sym: d, a); aux = product
  FCMP,    // a, b
  FBCC,
  FSCC,  // FBCC imm = predicate, sym = block / FSCC d, imm
  FFROMI,
  FTOI,     // fp d from data s (fmove.l), data d from fp s
  FADDU32,  // d, d, s: + 2^32 where the integer s is negative
  TRAP,     // trap #0; aux = arguments
  LEAB,
  JMPX,  // d = address of block sym / jmp (a, x)
  MOVEM_ST,
  MOVEM_LD,
  FMOVEM_ST,
  FMOVEM_LD,  // aux = register mask, imm = sp offset
  // memory operands (ISel::memSource) after the registers as in the loads:
  // long words, floats of msize bytes
  ADDM,
  SUBM,
  ANDM,
  ORM,
  MULSM,
  DIVSM,
  DIVUM,  // d, d, mem (adda.l, suba.l into An)
  FADDM,
  FSUBM,
  FMULM,
  FDIVM,  // d, d, mem
  CMPM,
  FCMPM,  // a, mem: the flags of a - [m]
  // as the stores (mem, value; MF_DATA: value), msize bytes: tst, cmpi
  // #aux; read-modify-write (ISel::memUpdate) [m] op= Dn / #aux
  TSTM,
  CMPIM,
  ADDMR,
  SUBMR,
  ANDMR,
  ORMR,
  EORMR,
  ADDMI,
  SUBMI,
  ANDMI,
  ORMI,
  EORMI,
  P_MV,
  P_FMV,
  P_LA,
  P_LAF,
  P_J,
  P_CALL,
  P_CALLR,
  P_TAIL,
  P_RET,
  P_ENTRY,
  P_CFI,  // no code: call frame information of a frame save or restore
  OP_COUNT
};

// condition codes of Bcc, Scc
enum Cond : u8 { CT = 0,
                 CF = 1,
                 CHI = 2,
                 CLS = 3,
                 CCC = 4,
                 CCS = 5,
                 CNE = 6,
                 CEQ = 7,
                 CGE = 12,
                 CLT = 13,
                 CGT = 14,
                 CLE = 15 };
// 68881 predicates, the inverse is pred ^ 0xf
enum FCond : u8 { FEQ = 1,
                  FOGT = 2,
                  FOGE = 3,
                  FOLT = 4,
                  FOLE = 5,
                  FNE = 14 };
// implicit register bits of P_ENTRY, P_CALL and P_RET (aux)
enum : u32 { B_D0 = 1,
             B_D1 = 2,
             B_A0 = 4,
             B_FP0 = 8,
             B_FP1 = 16,
             B_A1 = 32 };
enum RelKind : u16 { REL_ABS32,
                     REL_PC32 };
const u32 RA_DWARF = 24;
// aux of a load or store: (an)+ and -(an), the address register stepped by the size
const u32 AUX_POST = 1u << 30, AUX_PRE = 1u << 29;

inline MInst m2(u16 op, u32 d, u32 s) { return mR(op, d, d, s); }
inline MInst m2i(u16 op, u32 d, i64 imm) { return ::mI(op, d, d, imm); }
inline MInst m1(u16 op, u32 d, u32 s) { return ::mI(op, d, s, 0); }
inline MInst mI(u32 d, i64 imm) {
  MInst m;
  m.op = MOVEI;
  m.nd = 1;
  m.r[0] = d;
  m.imm = imm;
  return m;
}
inline MInst mLd(u16 op, u32 d, u32 base, i64 disp) {
  MInst m = m1(op, d, base);
  m.imm = disp;
  m.base = 1;
  return m;
}
inline MInst mSt(u16 op, u32 base, u32 val, i64 disp) { return mS(op, base, val, disp); }
inline MInst mMV(u32 d, u32 s) { return m1(P_MV, d, s); }

struct M68K : Target {
  M68K();
  u32 spillSize(u8 cls) override { return cls == RC_FP ? 8 : 4; }
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  // -mieee: subnormal double products and quotients rounded once
  bool ieee = false;
  bool machineOption(std::string_view name) override {
    if (name == "ieee")
      ieee = true;
    else if (name == "no-ieee")
      ieee = false;
    else
      return false;
    return true;
  }
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool foldSpill(const MFunc& f, MInst& m, u32 j, u32 slot) override;
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool remat(const MInst& m) override {
    return (m.op == MOVEI || m.op == FMOVEI || m.op == P_LA || m.op == P_LAF) && m.nd == 1 && m.nu == 0;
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

// read-modify-write: the Dn,<ea> word and the immediate one (addi, subi,
// andi, ori, eori); size bits 6-7 added by the emitter
inline constexpr RmwForm rmwForms[] = {
    {::Op::Add, true, ADDMR, ADDMI, 0xD000, 0x0600},
    {::Op::Sub, false, SUBMR, SUBMI, 0x9000, 0x0400},
    {::Op::And, true, ANDMR, ANDMI, 0xC000, 0x0200},
    {::Op::Or, true, ORMR, ORMI, 0x8000, 0x0000},
    {::Op::Xor, true, EORMR, EORMI, 0xB000, 0x0A00},
};

}  // namespace m68k
