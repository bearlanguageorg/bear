// rivr - PowerPC 64 little endian target (ELFv2 ABI)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace ppc {

enum Reg : u32 {
  R0 = 0,
  R1 = 1,
  R2 = 2,
  R3 = 3,
  R11 = 11,
  R12 = 12,
  R14 = 14,
  R31 = 31,
  F0 = 64,
  F1 = 65,
  F31 = 95,  // FPRs as their own class, singles in double format
  V0 = 96,   // VMX v0..v31 (VSX vs32..vs63), the vector class
};

// r[0] is always the destination, r[1], r[2] the sources
enum Op : u16 {
  ADD,
  SUBF,
  MULLD,
  DIVD,
  DIVDU,
  MODSD,
  MODUD,  // d, a, b (subf: d = b - a; mod*: ISA 3.0)
  AND,
  OR,
  XOR,
  NOR,
  ANDC,
  ORC,
  EQV,
  NAND,  // d, a, b (andc, orc: a op ~b)
  SLD,
  SRD,
  SRAD,  // d, a, b
  NEG,
  EXTSB,
  EXTSH,
  EXTSW,  // d, a
  ADDI,
  ADDIS,
  ANDI,  // d, a, imm
  ORI,
  ORIS,  // d, d, uimm
  LI,
  LIS,  // d, imm
  SLDI,
  SRDI,
  SRADI,
  CLRLDI,  // d, a, imm
  CMPD,
  CMPLD,
  CMPDI,
  CMPLDI,  // a, b / a, imm (cr0)
  SETCR,   // d, imm = cr0 bit | invert << 4 | (lt or eq) << 5
  ISEL,    // d, a, b, imm = cr0 bit: d = bit ? a : b (POWER7)
  LBZ,
  LHZ,
  LHA,
  LWZ,
  LWA,
  LD,  // d, base, imm
  STB,
  STH,
  STW,
  STD,  // base, val, imm
  BC,   // imm = cr0 bit | if-true << 4, sym = block; 0x40: bdnz (if-true) / bdz on ctr
  SC,
  MFLR,
  MTLR,
  STDU,  // prologue/epilogue helpers
  LFS,
  LFD,
  STFS,
  STFD,  // like the integer loads and stores
  FADD,
  FSUB,
  FMUL,
  FDIV,  // d, a, b; imm = 1 for single precision
  FNEG,
  FRSP,  // d, a
  FSQRT,
  FABS,   // d, a; FSQRT imm = 1 for single (POWER)
  FRI,    // d, a: frin, friz, frip, frim by imm 0 to 3
  FMADD,  // d, a, b, c: d = a * b + c rounded once; imm = single, aux 1: a * b - c (fmsub)
  FCMPU,  // a, b into cr0
  FCFID,
  FCTIDZ,  // d, a in FPRs; imm = single | unsigned << 1
  MTVSRD,
  MFVSRD,  // bit moves between register files (POWER8)
  // 32-bit words (classic 32-bit PowerPC)
  MULLW,
  MULLI,  // d, a, imm: the low product with a 16-bit immediate (also 64-bit)
  DIVW,
  DIVWU,
  MODSW,
  MODUW,
  MULHWU,
  MULHW,
  SLW,
  SRW,
  SRAW,    // d, a, b
  MULHDU,  // d, a, b
  MULHD,   // d, a, b
  SLWI,
  SRWI,
  SRAWI,
  CLRLWI,  // d, a, imm
  RLWINM,  // d, a, imm = mb | me << 8: a & the mask of bits mb to me (rotate 0)
  CLRRDI,  // d, a, imm: a with its low imm bits cleared (rldicr)
  CMPW,
  CMPLW,
  CMPWI,
  CMPLWI,  // a, b / a, imm
  XORIS,   // d, a, uimm
  FCTIWZ,  // d, a in FPRs
  STWU,    // frame allocation
  ROTLW,
  ROTLD,  // d, a, b (rlwnm, rldcl), rotlw zero extends
  ROTLWI,
  ROTLDI,  // d, a, imm (rlwinm, rldicl)
  // d, d, s, imm = sh | mb << 8 | me << 16 (rlwimi), sh | mb << 8 (rldimi):
  // s rotated left by sh into d under the mask
  RLWIMI,
  RLDIMI,
  LHBRX,
  LWBRX,
  LDBRX,  // d, address: byte-reversed loads
  STHBRX,
  STWBRX,
  STDBRX,  // address, val: byte-reversed stores
  // VMX, VX-form d, a, b (vector table order)
  VADDUBM,
  VADDUHM,
  VADDUWM,
  VADDUDM,
  VSUBUBM,
  VSUBUHM,
  VSUBUWM,
  VSUBUDM,
  VAND,
  VOR,
  VXOR,
  VNOR,
  VMULUWM,
  VSLB,
  VSLH,
  VSLW,
  VSLD,
  VSRB,
  VSRH,
  VSRW,
  VSRD,
  VSRAB,
  VSRAH,
  VSRAW,
  VSRAD,
  VRLB,
  VRLH,
  VRLW,
  VRLD,
  VMRGHB,
  VMRGHH,
  VMRGHW,
  VMRGLB,
  VMRGLH,
  VMRGLW,
  VPKUHUM,
  VPKUWUM,
  VPKUDUM,
  VMULOUH,
  VMULOSH,
  VADDUBS,
  VADDUHS,
  VADDUWS,
  VMINSB,
  VMINSH,
  VMINSW,
  VMINSD,
  VMAXSB,
  VMAXSH,
  VMAXSW,
  VMAXSD,
  VMINUB,
  VMINUH,
  VMINUW,
  VMINUD,
  VMAXUB,
  VMAXUH,
  VMAXUW,
  VMAXUD,
  // lane compares, aux 1 the record form (CR6: bit 0 all lanes true, bit 2 none)
  VCMPEQUB,
  VCMPEQUH,
  VCMPEQUW,
  VCMPEQUD,
  VCMPGTSB,
  VCMPGTSH,
  VCMPGTSW,
  VCMPGTSD,
  VCMPGTUB,
  VCMPGTUH,
  VCMPGTUW,
  VCMPGTUD,
  VBPERMQ,
  VUPKHSB,
  VUPKHSH,
  VUPKHSW,
  VUPKLSB,
  VUPKLSH,
  VUPKLSW,  // d, b
  VSPLTISB,
  VSPLTISH,
  VSPLTISW,  // d, imm
  VSPLTB,
  VSPLTH,
  VSPLTW,  // d, b, imm = element
  // VSX, on vector class registers (VSRs 32-63) or FPRs (VSRs 0-31)
  LXVW4X,
  LXVD2X,
  LXV,  // d, base [, index] (LXV: ISA 3.0 DQ-form / X-form lxvx)
  STXVW4X,
  STXVD2X,
  STXV,  // base, val [, index] (STXV: ISA 3.0 DQ-form / X-form stxvx)
  XVADDSP,
  XVSUBSP,
  XVMULSP,
  XVDIVSP,
  XVADDDP,
  XVSUBDP,
  XVMULDP,
  XVDIVDP,  // d, a, b
  XVNEGSP,
  XVNEGDP,
  XVABSSP,
  XVABSDP,
  XVSQRTSP,
  XVSQRTDP,
  XSCVDPSPN,
  XSCVSPDPN,  // d, b
  XVMADDA,    // d, d, a, b: d = a * b + d; imm: doubles, aux 1: a * b - d (xvmsuba)
  XXSPLTW,
  XXSPLTIB,
  XXPERMDI,  // d, b, imm / d, imm8 (ISA 3.0) / d, a, b, imm = dm
  MTVSRWZ,   // vector d from general a, the word in element 1
  LVX,
  STVX,    // AltiVec, 16-byte aligned: like LXVW4X / STXVW4X
  STVEWX,  // base, val [, index]: the word element of the address
  VADDFP,
  VSUBFP,     // d, a, b (AltiVec f32)
  VMADDFP,    // d, a, c, b: a * c + b
  VMLADDUHM,  // d, a, b, c: a * b + c in 16-bit lanes
  VMSUMUHM,   // d, a, b, c: the words of c plus their halves' products of a and b
  VPERM,      // d, a, b, c: the bytes of a:b that c's bytes select
  VSEL,       // d, a, b, c: b where c is set, else a
  LVSL,
  LVSR,  // d, b: the permute controls of address b
  // 0/1 values without mfcr: leading zeros d, a; the carry (CA) forms
  // subfc d = b - a, subfe d = ~a + b + CA and adde d = a + b + CA (d, a, b),
  // addic d = a + imm, addze d = a + CA, addc d = a + b setting CA,
  // addme d = a - 1 + CA; xori d, a, uimm
  CNTLZW,
  CNTLZD,
  POPCNTW,
  POPCNTD,
  SUBFC,
  SUBFE,
  ADDE,
  ADDIC,
  SUBFIC,
  ADDZE,
  ADDC,
  ADDME,
  XORI,
  DCBT,  // base [, index]: dcbt (aux 1: dcbtst) at base + index, or base alone
  P_MV,
  P_LA,
  P_J,
  P_CALL,
  P_RET,
  P_ENTRY,  // imm 1: the ELFv2 global entry sets up r2 from r12
  P_FMV,
  P_LAB,
  P_JR,  // d = address of block sym (32-bit: bcl, uses LR) / mtctr s, bctr
  P_CALLR,
  P_LAF,   // call s (ELFv2: in r12, r2 kept) / d = address of function sym
  MTCTR,   // ctr = a, the count of a counted loop
  P_TAIL,  // b to function sym: a sibling call (aux as P_CALL's)
  OP_COUNT
};

enum CrBit : u8 { CR_LT = 0,
                  CR_GT = 1,
                  CR_EQ = 2,
                  CR_SO = 3 };
// a condition's bit in cr0, or with CR_6 in cr6 (the vector compares' record)
const u32 CR_6 = 0x80;
inline u32 crBit(u32 imm) { return (imm & 3) + (imm & CR_6 ? 24 : 0); }
const u32 LR_DWARF = 65;  // link register column
// aux of a load or store: the update form (lwzu, stfdu): rA += d, the access at rA;
// UREG: rA += the register of the last use (lwzux, stfdux)
const u32 AUX_UPD = 1u << 30, AUX_UREG = 1u << 29;
// ELFv2: addis of the TOC pointer r2 and a D-form or DS-form low part
enum RelKind : u16 { REL_REL24,
                     REL_ADDR_HA_LO,
                     REL_PCREL_HA_LO,
                     REL_TOC_HA_LO,
                     REL_TOC_HA_DS };

inline MInst mMV(u32 d, u32 s) { return mI(P_MV, d, s, 0); }

// argument registers r3-r10 and f1-f13 (a bit each in the aux of P_ENTRY,
// P_CALL, P_TAIL and P_RET), result registers r3-r10 and f1-f8
constexpr u32 ARG_GPRS = 8, ARG_FPRS = 13, RET_GPRS = 8, RET_FPRS = 8;

void li(Vec<MInst>& out, u32 rd, i64 v);
// c a run of ones (or on 32 bits, a wrap-around run whose complement is one)
// that one rotate and mask selects: rlwinm, rldicl or rldicr
inline bool maskRun(u64 c, bool w32, u32& n, u32& len) {
  if (w32)
    c &= 0xffffffffull;
  if (!c)
    return false;
  auto run = [](u64 x, u32& a, u32& b) {
    a = (u32)__builtin_ctzll(x);
    b = (u32)__builtin_popcountll(x);
    return ((x >> a) & ((x >> a) + 1)) == 0;
  };
  if (run(c, n, len) && (n + len <= 32 || !n || n + len == 64))
    return true;
  if (w32 && run((u32)~c, n, len)) {
    n += len;
    len = 32 - len;
    return true;
  }
  return false;
}
inline bool fitsU16Sh(i64 v, bool w32) {
  u64 u = w32 ? (u32)v : (u64)v;
  return u && !(u & ~0xffff0000ull);
}

// optional ISA extensions (Target::ext); the 64-bit baseline is 64-bit
// PowerPC of ISA 2.01 (POWER4) without its optional fsqrt
enum Ext : u32 {
  EXT_ALTIVEC = 1u << 0,  // VMX (the 970, the G4 on 32-bit)
  EXT_VSX = 1u << 1,      // POWER8's VSX and VMX of ISA 2.07, direct moves
  EXT_ISEL = 1u << 2,     // isel (POWER7, e500 family)
  EXT_FPCVT = 1u << 3,    // fcfids, fcfidu, fcfidus, fctiduz (ISA 2.06, POWER7)
  EXT_LDBRX = 1u << 4,    // ldbrx, stdbrx (ISA 2.06, POWER7)
  EXT_FSQRT = 1u << 5,    // fsqrt, fsqrts (POWER4 and later servers, not the e500 family)
  EXT_FPRND = 1u << 6,    // frin, friz, frip, frim (ISA 2.02, POWER5+)
  EXT_ISA3 = 1u << 7,     // ISA 3.0 (POWER9+): lxv/stxv/lxvx/stxvx, mod*, xxspltib
};

struct PPC : Target {
  PPC(bool bigEndian, bool word32, bool krnl = false);
  bool w32;           // classic 32-bit PowerPC with the SysV ABI
  bool krnl = false;  // krnl microkernel IoRing ABI
  u32 constCost(i64 v) const override {
    Vec<MInst> t;
    li(t, 0, v);
    return t.n;
  }
  u32 immCost(::Op op, i64 v) const override {
    u32 n, len;
    bool imm = op == ::Op::Add                     ? v >= -32768 && v <= 32767
               : op == ::Op::And                   ? (v >= 0 && v <= 0xffff) || maskRun((u64)v, w32, n, len)
               : op == ::Op::Or || op == ::Op::Xor ? (v >= 0 && v <= 0xffff) || fitsU16Sh(v, w32)
                                                   : v >= 0 && v <= 0xffff;
    return imm ? 0 : constCost(v);
  }
  u32 spillSize(u8 cls) override { return cls == RC_VEC ? 16 : cls == RC_INT && w32 ? 4
                                                                                    : 8; }
  bool vecSpills() override { return true; }
  void finalize32(MFunc& f);
  void saveReg(Vec<MInst>& out, u32 r, i64 off, i64 F, bool restore);
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void afterAlloc(MFunc& f) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  u32 flagsRes() override { return RES0; }
  bool addImm(const MInst& m, u32& r, i64& k) override;
  bool dispFits(const MInst& m, i64 d) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool reloadCopy(u32 d, u32 s, MInst& m) override;
  bool fullCopy(const MInst& m) override;
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  // 32-bit: bcl 20,31 of jump tables and PC-relative addresses (pic);
  // 64-bit addresses are TOC-relative
  bool writesRA(const MInst& m) override { return w32 && (m.op == P_LAB || (pic && (m.op == P_LA || m.op == P_LAF))); }
  bool remat(const MInst& m) override {
    if (m.nd != 1)
      return false;
    if (!m.nu && (m.op == LI || m.op == LIS || (!w32 && (m.op == P_LA || m.op == P_LAF))))
      return true;
    if (m.nu == 1 && m.r[1] == R1 &&
        ((m.op == ADDI && (m.flags & MF_FRAME)) ||
         ((m.flags & MF_INARG) && (m.op == LD || m.op == LWZ || m.op == LFS || m.op == LFD))))
      return true;
    return false;
  }
  u32 rematCost(const MInst& m) override { return m.op == P_LA || m.op == P_LAF ? 2 : 1; }
  // li sequences, addresses, float constants (aux 1: a load from the pool),
  // vector splats of immediates
  bool invariant(const MInst& m) override {
    switch (m.op) {
    case LI:
    case LIS:
    case ORI:
    case ORIS:
    case SLDI:
    case CLRLDI:
    case P_LA:
    case P_LAF:
    case MTVSRD:
    case MTVSRWZ:
    case XSCVDPSPN:
    case XXSPLTW:
    case XXPERMDI:
    case VSPLTB:
    case VSPLTH:
    case VSPLTW:
    case VSPLTISB:
    case VSPLTISH:
    case VSPLTISW:
    case XXSPLTIB:
    case FNEG:
    case XVNEGSP:
    case XVNEGDP: return true;
    case ADDI: return m.flags & MF_FRAME;
    case LFS:
    case LFD: return m.aux == 1;
    default: return false;
    }
  }
  bool enableExt(std::string_view name) override;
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

}  // namespace ppc
