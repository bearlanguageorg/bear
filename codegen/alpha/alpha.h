// rivr - DEC Alpha target (Linux, EV56 with BWX; FIX, CIX, MVI optional)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace alpha {

// $0..$31 are 0..31, $f0..$f31 32..63 (also their DWARF numbers)
enum Reg : u32 {
  V0 = 0,
  T0 = 1,
  S0 = 9,
  S6 = 15,
  A0 = 16,
  A3 = 19,
  A5 = 21,
  T8 = 22,
  T9 = 23,
  RA = 26,
  PV = 27,
  AT = 28,
  GP = 29,
  SP = 30,
  ZERO = 31,
  F0 = 32,
  F1 = 33,
  FA0 = 48,
  FTMP = 60,
  FS0 = 61,
  FS1 = 62,
  FZERO = 63,
};

enum Op : u16 {
  // memory format: loads r[0] = Ra, r[1] = base; stores r[0] = base, r[1] = Ra
  LDA,
  LDAH,
  LDBU,
  LDWU,
  LDL,
  LDQ,
  LDQ_U,
  LDS,
  LDT,
  STB,
  STW,
  STL,
  STQ,
  STS,
  STT,
  // integer operate: r[0] = Rc, r[1] = Ra, r[2] = Rb, or nu 1 with the 8-bit literal imm
  ADDL,
  S4ADDL,
  S8ADDL,
  SUBL,
  S4SUBL,
  S8SUBL,
  ADDQ,
  S4ADDQ,
  S8ADDQ,
  SUBQ,
  S4SUBQ,
  S8SUBQ,
  CMPEQ,
  CMPLT,
  CMPLE,
  CMPULT,
  CMPULE,
  AND,
  BIC,
  BIS,
  ORNOT,
  XOR,
  EQV,
  SLL,
  SRL,
  SRA,
  ZAPNOT,
  EXTQL,
  EXTQH,
  MULL,
  MULQ,
  UMULH,
  SEXTB,
  SEXTW,
  FTOIT,
  FTOIS,
  CTLZ,  // Ra $31 (FTOI: Rb $31, Ra the float)
  // MVI: 8x8 and 4x16 integer vector min/max (opcode 0x1C)
  MINSB8,
  MINSW4,
  MINUB8,
  MINUW4,
  MAXUB8,
  MAXUW4,
  MAXSB8,
  MAXSW4,
  // conditional moves: r[0] = Rc, r[1] = Ra (tested), r[2] = Rb or the
  // literal, Rc again as the last use (two-address); inverse pairs adjacent
  CMOVEQ,
  CMOVNE,
  CMOVLT,
  CMOVGE,
  CMOVLE,
  CMOVGT,
  CMOVLBS,
  CMOVLBC,
  // float operate: r[0] = Fc, r[1] = Fa, r[2] = Fb ($f31 for unary ones);
  // IEEE ones with /SU (/SVC, /S) for software completion
  ADDS,
  SUBS,
  MULS,
  DIVS,
  ADDT,
  SUBT,
  MULT,
  DIVT,
  CMPTEQ,
  CMPTLT,
  CMPTLE,
  CVTTQ,
  CVTQS,
  CVTQT,
  CVTTS,
  CVTST,
  SQRTS,
  SQRTT,
  CPYS,
  CPYSN,
  ITOFS,
  ITOFT,  // Fa: the integer register
  // branches on Ra against zero, inverse pairs adjacent
  BEQ,
  BNE,
  BLT,
  BGE,
  BLE,
  BGT,
  BLBC,
  BLBS,
  FBEQ,
  FBNE,
  TRAPB,
  // pseudo instructions
  P_MV,
  P_FMV,
  P_ENTRY,
  P_RET,
  P_J,
  P_CALL,
  P_CALLR,  // jsr through $27 (r[0])
  P_TAIL,   // br to function sym: a sibling call (aux as P_CALL's)
  P_JR,     // jmp through r[0]
  P_LA,
  P_LAF,     // d = address of global / function sym: ldah, lda from gp (r[1])
  P_GP,      // d = gp: br, ldah, lda (GPDISP)
  P_LAB,     // d = address of block sym: br, ldah, lda
  P_SYS,     // callsys, the error in a3 to -errno in v0; aux = argument count
  P_FSET,    // d = (r[1] != 0.0), imm 1; (r[1] == 0.0), imm 0: by a float branch
  P_UFLOAT,  // r[0] = r[0] * 2 when r[1] < 0 (unsigned conversion), r[2] tied; imm 1 for f32
  P_KEEP,    // reads the sources of the trapping operation before it, until finalize
  PREFETCH,  // base, imm (MF_DATA from gp): ldl $31, aux 1 lds $f31 (modify intent)
  OP_COUNT
};

enum Fmt : u8 { F_MEM,
                F_OPR,
                F_CMOV,
                F_FOP,
                F_BR,
                F_MISC,
                F_P };
// optional extensions of EV6 and later
enum Ext : u32 { EXT_FIX = 1u << 0,
                 EXT_CIX = 1u << 1,
                 EXT_MVI = 1u << 2 };

struct OpInfo {
  const char* name;
  u8 fmt, opc;
  u16 fn;
};
extern const OpInfo info[OP_COUNT];

inline bool fits16(i64 v) { return v >= -32768 && v <= 32767; }
inline bool fitsLit(i64 v) { return v >= 0 && v <= 255; }
// v = hi << 16 + lo with signed 16-bit halves, false beyond them
inline bool hiLo(i64 v, i64& hi, i64& lo) {
  lo = (i64)(i16)v;
  hi = (v - lo) >> 16;
  return fits16(hi);
}
// a float operation with a trap qualifier (software completion)
inline bool traps(u16 op) { return (op >= ADDS && op <= CVTTQ) || op == CVTTS || op == CVTST || op == SQRTS || op == SQRTT; }

// aux masks of argument and result registers: a0-a5 bits 0-5, v0 6,
// $f16-$f21 8-13, $f0 14, $f1 15
inline u32 maskBit(u32 r) { return r == V0 ? 6 : r == F0 ? 14
                                             : r == F1   ? 15
                                             : r >= FA0  ? 8 + r - FA0
                                                         : r - A0; }
inline u32 maskReg(u32 k) { return k < 6 ? A0 + k : k == 6 ? V0
                                                : k < 14   ? FA0 + k - 8
                                                           : F0 + k - 14; }

inline MInst mB(u16 op, u32 a, u32 blk) {
  MInst m;
  m.op = op;
  m.nu = 1;
  m.r[0] = a;
  m.sym = blk;
  return m;
}
inline MInst mMV(u32 d, u32 s) { return mI(P_MV, d, s, 0); }

enum RelKind : u16 { REL_GPDISP,
                     REL_GPREL_PAIR,
                     REL_BRADDR };

void li(Vec<MInst>& out, u32 rd, i64 v);

struct Alpha : Target {
  Alpha();
  u32 constCost(i64 v) const override {
    Vec<MInst> t;
    li(t, 0, v);
    return t.n;
  }
  // 8-bit literals, of the complement through bic, ornot, eqv
  u32 immCost(::Op op, i64 v) const override { return fitsLit(v) || fitsLit(op == ::Op::Add ? -v : ~v) ? 0 : constCost(v); }
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  // gp is the same wherever P_GP computes it
  bool remat(const MInst& m) override {
    return m.nd == 1 && ((m.nu == 1 && (m.op == LDA || m.op == LDAH) && m.r[1] == ZERO) || (m.op == P_GP && !m.nu));
  }
  u32 rematCost(const MInst& m) override {
    return m.op == P_LA || m.op == P_LAF || (m.flags & MF_DATA) ? 2 : 1;
  }
  // li sequences, addresses, constants (aux 1: a load from the pool)
  bool invariant(const MInst& m) override {
    switch (m.op) {
    case LDA:
    case LDAH:
    case SLL:
    case P_GP:
    case P_LA:
    case P_LAF:
    case ITOFT: return true;
    case LDQ:
    case LDS:
    case LDT: return m.aux == 1;
    default: return false;
    }
  }
  bool enableExt(std::string_view name) override;
  // -mieee: IEEE floats by software completion (/SU qualifiers, trap
  // shadows), else GCC's default: no qualifiers, special operands trap
  bool ieee = false;
  bool machineOption(std::string_view name) override;
  void finalize(MFunc& f) override;
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override { return r; }
  void trapShadows(MFunc& f);
};

}  // namespace alpha
