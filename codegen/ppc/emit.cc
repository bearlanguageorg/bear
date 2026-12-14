// rivr - PowerPC frame layout, branch relaxation and binary encoding (32/64-bit, BE/LE)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "ppc.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace ppc {

static constexpr char names[] =
    "add\0"
    "subf\0"
    "mulld\0"
    "divd\0"
    "divdu\0"
    "modsd\0"
    "modud\0"
    "and\0"
    "or\0"
    "xor\0"
    "nor\0"
    "andc\0"
    "orc\0"
    "eqv\0"
    "nand\0"
    "sld\0"
    "srd\0"
    "srad\0"
    "neg\0"
    "extsb\0"
    "extsh\0"
    "extsw\0"
    "addi\0"
    "addis\0"
    "andi.\0"
    "ori\0"
    "oris\0"
    "li\0"
    "lis\0"
    "sldi\0"
    "srdi\0"
    "sradi\0"
    "clrldi\0"
    "cmpd\0"
    "cmpld\0"
    "cmpdi\0"
    "cmpldi\0"
    "setcr\0"
    "isel\0"
    "lbz\0"
    "lhz\0"
    "lha\0"
    "lwz\0"
    "lwa\0"
    "ld\0"
    "stb\0"
    "sth\0"
    "stw\0"
    "std\0"
    "bc\0"
    "sc\0"
    "mflr\0"
    "mtlr\0"
    "stdu\0"
    "lfs\0"
    "lfd\0"
    "stfs\0"
    "stfd\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "fdiv\0"
    "fneg\0"
    "frsp\0"
    "fsqrt\0"
    "fabs\0"
    "fri\0"
    "fmadd\0"
    "fcmpu\0"
    "fcfid\0"
    "fctidz\0"
    "mtvsrd\0"
    "mfvsrd\0"
    "mullw\0"
    "mulli\0"
    "divw\0"
    "divwu\0"
    "modsw\0"
    "moduw\0"
    "mulhwu\0"
    "mulhw\0"
    "slw\0"
    "srw\0"
    "sraw\0"
    "mulhdu\0"
    "mulhd\0"
    "slwi\0"
    "srwi\0"
    "srawi\0"
    "clrlwi\0"
    "rlwinm\0"
    "clrrdi\0"
    "cmpw\0"
    "cmplw\0"
    "cmpwi\0"
    "cmplwi\0"
    "xoris\0"
    "fctiwz\0"
    "stwu\0"
    "rotlw\0"
    "rotld\0"
    "rotlwi\0"
    "rotldi\0"
    "rlwimi\0"
    "rldimi\0"
    "lhbrx\0"
    "lwbrx\0"
    "ldbrx\0"
    "sthbrx\0"
    "stwbrx\0"
    "stdbrx\0"
    "vaddubm\0"
    "vadduhm\0"
    "vadduwm\0"
    "vaddudm\0"
    "vsububm\0"
    "vsubuhm\0"
    "vsubuwm\0"
    "vsubudm\0"
    "vand\0"
    "vor\0"
    "vxor\0"
    "vnor\0"
    "vmuluwm\0"
    "vslb\0"
    "vslh\0"
    "vslw\0"
    "vsld\0"
    "vsrb\0"
    "vsrh\0"
    "vsrw\0"
    "vsrd\0"
    "vsrab\0"
    "vsrah\0"
    "vsraw\0"
    "vsrad\0"
    "vrlb\0"
    "vrlh\0"
    "vrlw\0"
    "vrld\0"
    "vmrghb\0"
    "vmrghh\0"
    "vmrghw\0"
    "vmrglb\0"
    "vmrglh\0"
    "vmrglw\0"
    "vpkuhum\0"
    "vpkuwum\0"
    "vpkudum\0"
    "vmulouh\0"
    "vmulosh\0"
    "vaddubs\0"
    "vadduhs\0"
    "vadduws\0"
    "vminsb\0"
    "vminsh\0"
    "vminsw\0"
    "vminsd\0"
    "vmaxsb\0"
    "vmaxsh\0"
    "vmaxsw\0"
    "vmaxsd\0"
    "vminub\0"
    "vminuh\0"
    "vminuw\0"
    "vminud\0"
    "vmaxub\0"
    "vmaxuh\0"
    "vmaxuw\0"
    "vmaxud\0"
    "vcmpequb\0"
    "vcmpequh\0"
    "vcmpequw\0"
    "vcmpequd\0"
    "vcmpgtsb\0"
    "vcmpgtsh\0"
    "vcmpgtsw\0"
    "vcmpgtsd\0"
    "vcmpgtub\0"
    "vcmpgtuh\0"
    "vcmpgtuw\0"
    "vcmpgtud\0"
    "vbpermq\0"
    "vsum4ubs\0"
    "vsumsws\0"
    "vupkhsb\0"
    "vupkhsh\0"
    "vupkhsw\0"
    "vupklsb\0"
    "vupklsh\0"
    "vupklsw\0"
    "vspltisb\0"
    "vspltish\0"
    "vspltisw\0"
    "vspltb\0"
    "vsplth\0"
    "vspltw\0"
    "lxvw4x\0"
    "lxvd2x\0"
    "lxv\0"
    "stxvw4x\0"
    "stxvd2x\0"
    "stxv\0"
    "xvaddsp\0"
    "xvsubsp\0"
    "xvmulsp\0"
    "xvdivsp\0"
    "xvadddp\0"
    "xvsubdp\0"
    "xvmuldp\0"
    "xvdivdp\0"
    "xvnegsp\0"
    "xvnegdp\0"
    "xvabssp\0"
    "xvabsdp\0"
    "xvsqrtsp\0"
    "xvsqrtdp\0"
    "xscvdpspn\0"
    "xscvspdpn\0"
    "xvmadda\0"
    "xxspltw\0"
    "xxspltib\0"
    "xxpermdi\0"
    "mtvsrwz\0"
    "lvx\0"
    "stvx\0"
    "stvewx\0"
    "vaddfp\0"
    "vsubfp\0"
    "vmaddfp\0"
    "vmladduhm\0"
    "vmsumuhm\0"
    "vperm\0"
    "vsel\0"
    "lvsl\0"
    "lvsr\0"
    "cntlzw\0"
    "cntlzd\0"
    "popcntw\0"
    "popcntd\0"
    "subfc\0"
    "subfe\0"
    "adde\0"
    "addic\0"
    "subfic\0"
    "addze\0"
    "addc\0"
    "addme\0"
    "xori\0"
    "dcbt\0"
    "mr\0"
    "la\0"
    "b\0"
    "bl\0"
    "blr\0"
    "entry\0"
    "fmr\0"
    "lab\0"
    "jr\0"
    "callr\0"
    "laf\0"
    "mtctr\0"
    "tail\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

static bool fits16(i64 v) { return v >= -32768 && v <= 32767; }

PPC::PPC(bool be, bool word32, bool krnl) : w32(word32), krnl(krnl) {
  froundModes = 0x0f;  // frin rounds halves away from zero, none to even
  name = w32 ? (krnl ? "ppc-krnl" : "ppc") : be ? (krnl ? "ppc64-krnl" : "ppc64be")
                                                : "ppc64";
  dwarfSP = R1;
  dwarfRA = LR_DWARF;
  bigEndian = be;
  is64 = !w32;
  elfMachine = w32 ? 20 : 21;  // EM_PPC, EM_PPC64
  // 64-bit rotates of 32-bit PowerPC become word pairs in legalization;
  // isel, fsqrt and direct moves are extensions (enableExt); fmadd on all
  features = FT_MUL | FT_DIV | FT_ROT32 | (w32 ? 0u : (u32)(FT_ROT64 | FT_CMP32 | FT_DIV32)) | FT_BSWAP_MEM | FT_MISALIGNED | FT_FMA |
             FT_FDIV | FT_INDEXED | FT_CLOOP | FT_CLZ | FT_MULHS | (w32 ? (u64)FT_CARRY : 0ull);
  // X-form indexed accesses: the index unscaled
  addr.index(1);
  // update forms (lwzu, stfdu): pre-increments by 16 bits or a register
  addr.pre = addr.preReg = 0xff;
  addr.updLo = -32768;
  addr.updHi = 32767;
  // counted loops in ctr, bdnz decrements before its test (ctr 0 counts
  // 2^64, 32-bit: 2^32); calls, system calls and bctr of jump tables change it
  cloop = CL_DEC | CL_NOCALL | CL_NOJUMP;
  mulImm = 16;
  elfAbs32 = 1;               // R_PPC_ADDR32, R_PPC64_ADDR32
  elfAbsWord = w32 ? 1 : 38;  // R_PPC64_ADDR64
  elfRelative = 22;           // R_PPC_RELATIVE, R_PPC64_RELATIVE (32-bit: with pic)
  elfFlags = w32 ? 0 : 2;     // ELFv2 ABI for 64-bit
  gpSym = w32 ? nullptr : ".TOC.";
  pageSize = krnl ? 4096 : 0x10000;
  // cache lines of the 603e and 7400 (their user's manuals), of POWER4 and
  // its successors (POWER4 Redbook table 2-3); the e5500 and e6500 models' 64 bytes
  prefetchLine = w32 ? 32 : 128;
  prefetchAhead = 256;
  cc = w32 ? CC_PPC32 : CC_ELFV2;
  baseAddr = (!w32 && krnl) ? 0x1000000000ULL : 0x10000000ULL;
  // the 64-bit baseline (POWER4 level) scheduled for the 970, 32-bit for the 7400 (README.md, CPU models)
  schedModel = w32 ? "7400" : "970";
  for (u32 r = 10; r >= 3; r--) {
    ri.order[RC_INT].push(r);
    ri.allocatable.set(r);
  }
  for (u32 r = 14; r <= 31; r++) {
    ri.order[RC_INT].push(r);
    ri.allocatable.set(r);
  }
  ri.callerSaved.set(0);
  for (u32 r = 3; r <= 12; r++)
    ri.callerSaved.set(r);
  for (u32 r = 14; r <= 31; r++)
    ri.calleeSaved.set(r);
  ri.scratch[RC_INT][0] = R11;
  ri.scratch[RC_INT][1] = R12;
  // f1..f13 volatile arguments, f14..f31 callee saved; f0 and f31 are spill scratch
  for (u32 r = 13; r >= 1; r--)
    ri.order[RC_FP].push(F0 + r);
  for (u32 r = 14; r <= 30; r++)
    ri.order[RC_FP].push(F0 + r);
  for (u32 r = 0; r < 32; r++) {
    ri.cls[F0 + r] = RC_FP;
    if (r >= 1 && r <= 30)
      ri.allocatable.set(F0 + r);
    if (r <= 13)
      ri.callerSaved.set(F0 + r);
    else
      ri.calleeSaved.set(F0 + r);
  }
  ri.scratch[RC_FP][0] = F0;
  ri.scratch[RC_FP][1] = F31;
  // ppc64: r12 holds the global entry's address and the high part of TOC-relative accesses
  ri.scratchFree[RC_INT] = w32 ? 3 : 1;
  ri.scratchFree[RC_FP] = 3;
  // v0..v19 volatile, v20..v31 callee saved (stvx, lvx); v2..v31 for
  // vectors, v0 and v1 for their spill code
  ri.scratch[RC_VEC][0] = V0;
  ri.scratch[RC_VEC][1] = V0 + 1;
  ri.scratchFree[RC_VEC] = 3;
  for (u32 r = 0; r < 32; r++) {
    ri.cls[V0 + r] = RC_VEC;
    if (r < 20)
      ri.callerSaved.set(V0 + r);
    else
      ri.calleeSaved.set(V0 + r);
    if (r >= 2) {
      ri.allocatable.set(V0 + r);
      ri.order[RC_VEC].push(V0 + r);
    }
  }
}

void PPC::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  for (u32 j = 0; j < m.nd; j++)
    defs.push(m.r[j]);
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    if (m.r[j] != R0 || m.op != ISEL || j != 1)
      uses.push(m.r[j]);
  // aux: bits 0-7 for r3-r10, bits 8-20 for f1-f13; call results: r3-r10, f1-f8
  static constexpr u8 regs[] = {R3, R3 + 1, R3 + 2, R3 + 3, R3 + 4, R3 + 5, R3 + 6, R3 + 7,
                                F1, F1 + 1, F1 + 2, F1 + 3, F1 + 4, F1 + 5, F1 + 6, F1 + 7,
                                F1 + 8, F1 + 9, F1 + 10, F1 + 11, F1 + 12};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0xffffu};
  if (stdOperands(m, co, uses, defs, clobber, false))
    return;
  if (m.op == SC) {
    // the kernel may clobber all volatile registers
    for (u32 k = 0; k < m.aux; k++)
      uses.push(R3 + k);
    defs.push(R3);
    clobber = true;
  }
}

// CR0 as the scheduler's implicit resource (compares, andi., setcr's cror;
// isel and setcr read it); transfers and frame operations are barriers
bool PPC::addImm(const MInst& m, u32& r, i64& k) {
  if (m.op != ADDI || m.r[0] != m.r[1] || !m.r[0] || m.flags)
    return false;
  r = m.r[0];
  k = m.imm;
  return true;
}

// D and DS forms (ld, std, lwa: multiples of 4), not the update or indexed ones
bool PPC::dispFits(const MInst& m, i64 d) {
  if (m.flags || m.index || (m.aux & (AUX_UPD | AUX_UREG)) || !fits16(d))
    return false;
  switch (m.op) {
  case LD:
  case STD:
  case LWA: return !(d & 3);
  case LXV:
  case STXV: return !(d & 15);
  case LBZ:
  case LHZ:
  case LHA:
  case LWZ:
  case STB:
  case STH:
  case STW:
  case LFS:
  case LFD:
  case STFS:
  case STFD: return true;
  default: return false;
  }
}

static bool ppcRecordable(u16 op) {
  switch (op) {
  case ADD:
  case SUBF:
  case MULLD:
  case MULLW:
  case MULHWU:
  case MULHW:
  case MULHDU:
  case MULHD:
  case AND:
  case OR:
  case XOR:
  case NOR:
  case ANDC:
  case ORC:
  case EQV:
  case NAND:
  case NEG:
  case EXTSB:
  case EXTSH:
  case EXTSW:
  case CNTLZW:
  case CNTLZD:
  case SUBFC:
  case SUBFE:
  case ADDE:
  case ADDZE:
  case ADDC:
  case ADDME:
  case ADDIC:
  case SLD:
  case SRD:
  case SRAD:
  case SLDI:
  case SRDI:
  case SRADI:
  case CLRLDI:
  case CLRRDI:
  case SLW:
  case SRW:
  case SRAW:
  case SLWI:
  case SRWI:
  case SRAWI:
  case CLRLWI:
  case RLWINM:
  case ROTLW:
  case ROTLD:
  case ROTLWI:
  case ROTLDI:
  case RLWIMI:
  case RLDIMI:
  case P_MV: return true;
  default: return false;
  }
}

void PPC::schedInfo(const MInst& m, SchedInfo& s) {
  // RES0: CR0 (1), RES0+1: CTR (2), RES0+2: CA (4)
  const u32 CR0 = RES0, CTR = RES0 + 1;
  static constexpr SchedTable<OP_COUNT> tbl = {
      {ADD, scOp(OC_ALU)},
      {SUBF, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {NOR, scOp(OC_ALU)},
      {ANDC, scOp(OC_ALU)},
      {ORC, scOp(OC_ALU)},
      {EQV, scOp(OC_ALU)},
      {NAND, scOp(OC_ALU)},
      {NEG, scOp(OC_ALU)},
      {EXTSB, scOp(OC_ALU)},
      {EXTSH, scOp(OC_ALU)},
      {EXTSW, scOp(OC_ALU)},
      {ADDI, scOp(OC_ALU)},
      {ADDIS, scOp(OC_ALU)},
      {ORI, scOp(OC_ALU)},
      {ORIS, scOp(OC_ALU)},
      {XORI, scOp(OC_ALU)},
      {XORIS, scOp(OC_ALU)},
      {LI, scOp(OC_ALU)},
      {LIS, scOp(OC_ALU)},
      {CLRLDI, scOp(OC_ALU)},
      {CLRLWI, scOp(OC_ALU)},
      {RLWINM, scOp(OC_ALU)},
      {CLRRDI, scOp(OC_ALU)},
      {CNTLZW, scOp(OC_ALU)},
      {CNTLZD, scOp(OC_ALU)},
      {POPCNTW, scOp(OC_ALU)},
      {POPCNTD, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {ANDI, scOp(OC_ALU, 0, 1)},
      {CMPD, scOp(OC_ALU, 0, 1)},
      {CMPLD, scOp(OC_ALU, 0, 1)},
      {CMPDI, scOp(OC_ALU, 0, 1)},
      {CMPLDI, scOp(OC_ALU, 0, 1)},
      {CMPW, scOp(OC_ALU, 0, 1)},
      {CMPLW, scOp(OC_ALU, 0, 1)},
      {CMPWI, scOp(OC_ALU, 0, 1)},
      {CMPLWI, scOp(OC_ALU, 0, 1)},
      {SETCR, scOp(OC_ALU, 1, 1)},
      {ISEL, scOp(OC_ALU, 1, 0)},
      {MTCTR, scOp(OC_ALU, 0, 2)},
      {SC, scOp(OC_NONE, 0, 1)},
      {SUBFC, scOp(OC_ALU, 0, 4)},
      {ADDIC, scOp(OC_ALU, 0, 4)},
      {SUBFIC, scOp(OC_ALU, 0, 4)},
      {ADDC, scOp(OC_ALU, 0, 4)},
      {SUBFE, scOp(OC_ALU, 4, 4)},
      {ADDE, scOp(OC_ALU, 4, 4)},
      {ADDZE, scOp(OC_ALU, 4, 4)},
      {ADDME, scOp(OC_ALU, 4, 4)},
      {SRAD, scOp(OC_SHIFT, 0, 4)},
      {SRADI, scOp(OC_SHIFT, 0, 4)},
      {SRAW, scOp(OC_SHIFT, 0, 4)},
      {SRAWI, scOp(OC_SHIFT, 0, 4)},
      {SLD, scOp(OC_SHIFT)},
      {SRD, scOp(OC_SHIFT)},
      {SLDI, scOp(OC_SHIFT)},
      {SRDI, scOp(OC_SHIFT)},
      {SLW, scOp(OC_SHIFT)},
      {SRW, scOp(OC_SHIFT)},
      {SLWI, scOp(OC_SHIFT)},
      {SRWI, scOp(OC_SHIFT)},
      {ROTLW, scOp(OC_SHIFT)},
      {ROTLD, scOp(OC_SHIFT)},
      {ROTLWI, scOp(OC_SHIFT)},
      {ROTLDI, scOp(OC_SHIFT)},
      {RLWIMI, scOp(OC_SHIFT)},
      {RLDIMI, scOp(OC_SHIFT)},
      {MULLI, scOp(OC_MULI)},
      {MULLW, scOp(OC_MUL)},
      {MULHWU, scOp(OC_MUL)},
      {MULHW, scOp(OC_MUL)},
      {MULLD, scOp(OC_MUL64)},
      {MULHDU, scOp(OC_MUL64)},
      {MULHD, scOp(OC_MUL64)},
      {DIVW, scOp(OC_DIV)},
      {DIVWU, scOp(OC_DIV)},
      {MODSW, scOp(OC_DIV)},
      {MODUW, scOp(OC_DIV)},
      {DIVD, scOp(OC_DIV64)},
      {DIVDU, scOp(OC_DIV64)},
      {MODSD, scOp(OC_DIV64)},
      {MODUD, scOp(OC_DIV64)},
      {LBZ, scLd(OC_LOAD, 1)},
      {LHZ, scLd(OC_LOAD, 2)},
      {LHA, scLd(OC_LOAD, 2)},
      {LHBRX, scLd(OC_LOAD, 2)},
      {LWZ, scLd(OC_LOAD, 3)},
      {LWA, scLd(OC_LOAD, 3)},
      {LWBRX, scLd(OC_LOAD, 3)},
      {LD, scLd(OC_LOAD, 4)},
      {LDBRX, scLd(OC_LOAD, 4)},
      {STB, scSt(OC_STORE, 1)},
      {STH, scSt(OC_STORE, 2)},
      {STHBRX, scSt(OC_STORE, 2)},
      {STW, scSt(OC_STORE, 3)},
      {STWBRX, scSt(OC_STORE, 3)},
      {STFS, scSt(OC_STORE, 3)},
      {STD, scSt(OC_STORE, 4)},
      {STDBRX, scSt(OC_STORE, 4)},
      {STFD, scSt(OC_STORE, 4)},
      {LFS, scLd(OC_FLOAD, 3)},
      {LFD, scLd(OC_FLOAD, 4)},
      {LXVW4X, scLd(OC_FLOAD, 5)},
      {LXVD2X, scLd(OC_FLOAD, 5)},
      {LXV, scLd(OC_FLOAD, 5)},
      {LVX, scLd(OC_FLOAD, 0)},
      {STXVW4X, scSt(OC_STORE, 5)},
      {STXVD2X, scSt(OC_STORE, 5)},
      {STXV, scSt(OC_STORE, 5)},
      {STVX, scSt(OC_STORE, 0)},
      {STVEWX, scSt(OC_STORE, 0)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FNEG, scOp(OC_FADD)},
      {FABS, scOp(OC_FADD)},
      {FRSP, scOp(OC_FADD)},
      {FCFID, scOp(OC_FADD)},
      {FCTIDZ, scOp(OC_FADD)},
      {FCTIWZ, scOp(OC_FADD)},
      {FRI, scOp(OC_FADD)},
      {P_FMV, scOp(OC_FADD)},
      {FCMPU, scOp(OC_FADD, 0, 1)},
      {FMUL, scOp(OC_FMUL)},
      {FMADD, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
      {XVDIVSP, scOp(OC_FDIV)},
      {XVDIVDP, scOp(OC_FDIV)},
      {XVSQRTSP, scOp(OC_FDIV)},
      {XVSQRTDP, scOp(OC_FDIV)},
      {MTVSRD, scOp(OC_VALU)},
      {MFVSRD, scOp(OC_VALU)},
      {MTVSRWZ, scOp(OC_VALU)},
      {XVNEGSP, scOp(OC_VALU)},
      {XVNEGDP, scOp(OC_VALU)},
      {XVABSSP, scOp(OC_VALU)},
      {XVABSDP, scOp(OC_VALU)},
      {XSCVDPSPN, scOp(OC_VALU)},
      {XSCVSPDPN, scOp(OC_VALU)},
      {XXSPLTW, scOp(OC_VALU)},
      {XXSPLTIB, scOp(OC_VALU)},
      {XXPERMDI, scOp(OC_VALU)},
      {VSPLTISB, scOp(OC_VALU)},
      {VSPLTISH, scOp(OC_VALU)},
      {VSPLTISW, scOp(OC_VALU)},
      {VSPLTB, scOp(OC_VALU)},
      {VSPLTH, scOp(OC_VALU)},
      {VSPLTW, scOp(OC_VALU)},
      {VPERM, scOp(OC_VALU)},
      {VSEL, scOp(OC_VALU)},
      {LVSL, scOp(OC_VALU)},
      {LVSR, scOp(OC_VALU)},
      {VMULUWM, scOp(OC_VMUL)},
      {VMULOUH, scOp(OC_VMUL)},
      {VMULOSH, scOp(OC_VMUL)},
      {VMSUMUHM, scOp(OC_VMUL)},
      {VMLADDUHM, scOp(OC_VMUL)},
      {XVADDSP, scOp(OC_VFP)},
      {XVSUBSP, scOp(OC_VFP)},
      {XVMULSP, scOp(OC_VFP)},
      {XVADDDP, scOp(OC_VFP)},
      {XVSUBDP, scOp(OC_VFP)},
      {XVMULDP, scOp(OC_VFP)},
      {VADDFP, scOp(OC_VFP)},
      {VSUBFP, scOp(OC_VFP)},
      {VMADDFP, scOp(OC_VFP)},
      {XVMADDA, scOp(OC_VFP)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT)) {
    if ((s.load || s.store) && (m.aux & AUX_UREG))
      s.bytes = 0;
  } else if (m.op == BC) {
    if (m.imm & 0x40) {
      s.uses.push(CTR);
      s.defs.push(CTR);
    } else
      s.uses.push(CR0);
  } else if (m.op == DCBT) {
    s.cls = OC_LOAD;
    s.addr = (u8)(1 | (m.index ? 1 << m.index : 0));
  } else {
    if (m.op >= VADDUBM && m.op <= VUPKLSW)
      s.cls = OC_VALU;
    if (m.op >= VCMPEQUB && m.op <= VCMPGTUD && m.aux)
      s.defs.push(CR0);
  }
  if ((m.aux & 1) && ppcRecordable(m.op))
    s.defs.push(CR0);
  // dispatch groups (970FX User's Manual 2.2.7.3, 6.1, 6.2): cracked update
  // forms, X-form integer stores, algebraic loads, andi., divides, addc and
  // subfc; divides, addc, subfc, mtspr, mfspr and CR logicals first in a
  // group; mfcr microcoded; addis before TOC-relative accesses, lis and ori
  // of large displacements
  bool acc = s.load || s.store || m.op == STDU || m.op == STWU;
  bool upd = acc && ((m.aux & (AUX_UPD | AUX_UREG)) || m.op == STDU || m.op == STWU);
  // an update form's new base is its add's result (loads define the value first)
  if (upd && (s.load || s.store)) {
    if (s.load)
      s.defCls.push(OC_NONE);
    s.defCls.push(OC_ALU);
  }
  bool far = acc && !upd && !m.index && !(m.flags & MF_DATA) && !fits16(m.imm);
  bool xst = (m.op == STB || m.op == STH || m.op == STW || m.op == STD) && (m.index || far);
  if (m.flags & MF_DATA)
    s.slots++;
  if (far || (m.op == ADDI && !fits16(m.imm)))
    s.slots += 2;
  switch (m.op) {
  case DIVW:
  case DIVWU:
  case DIVD:
  case DIVDU:
  case ADDC:
  case SUBFC: s.group = GF_FIRST | GF_CRACK; break;
  case LHA:
  case LWA:
  case ANDI:
  case STHBRX:
  case STWBRX:
  case STDBRX: s.group = GF_CRACK; break;
  case MTCTR:
  case MTLR:
  case MFLR: s.group = GF_FIRST; break;
  case SETCR:
    s.slots = (m.imm & 0x20 ? 3 : 2) + (m.imm & 0x10 ? 1 : 0);
    s.group = w32 ? GF_ALONE : m.imm & 0x20 ? GF_FIRST
                                            : 0;
    break;
  case P_LA:
  case P_LAF:
  case P_LAB: s.slots = 2; break;
  case BC:
  case SC:
  case P_J:
  case P_JR:
  case P_CALL:
  case P_CALLR:
  case P_RET:
  case P_TAIL: s.group = GF_END; break;
  default: break;
  }
  if (upd || xst)
    s.group |= GF_CRACK;
  if (s.group & GF_CRACK)
    s.slots++;
}

void PPC::afterAlloc(MFunc& f) {
  const u32 CR0 = RES0, CA = RES0 + 2;
  struct Fold : CmpFold {
    PPC& T;
    u16 cmpOp;
    SchedInfo si;
    Fold(PPC& t, u16 c) : T(t), cmpOp(c) {}
    bool isCmp(const MBlock& mb, u32 k, u32& r0, u32&) override {
      const MInst& m = mb.insts[k];
      if (m.op != cmpOp || m.imm != 0)
        return false;
      r0 = m.r[0];
      return true;
    }
    bool isBarrier(u16 op) override {
      return op == P_CALL || op == P_CALLR || op == SC || op == P_TAIL || op == P_RET || op == P_J || op == BC ||
             op == P_JR;
    }
    int tryFold(MBlock& mb, const Vec<u8>& kill, u32 j, u32 k, bool defsFlags) override {
      MInst& p = mb.insts[j];
      const MInst& m = mb.insts[k];
      if (p.op == ANDI && p.nd == 1 && p.r[0] == m.r[0] && !(p.flags & MF_FRAME))
        return 1;
      if (defsFlags)
        return -1;
      if (p.nd == 1 && p.r[0] == m.r[0] && !(p.flags & MF_FRAME)) {
        if (ppcRecordable(p.op)) {
          p.aux |= 1;
          return 1;
        }
        if (p.op == ADDI && p.r[1] != R0 && fits16(p.imm)) {
          bool caDead = true;
          for (u32 t = j + 1; t < mb.insts.n; t++) {
            const MInst& u = mb.insts[t];
            if (kill[t] || (u.flags & MF_DBG))
              continue;
            si = SchedInfo{};
            T.schedInfo(u, si);
            if (hasSchedRes(si.uses, CA)) {
              caDead = false;
              break;
            }
            if (hasSchedRes(si.defs, CA))
              break;
          }
          if (caDead) {
            p.op = ADDIC;
            p.aux |= 1;
            return 1;
          }
        }
      }
      return 0;
    }
  } cf(*this, w32 ? CMPWI : CMPDI);
  foldCmpZero(*this, f, CR0, cf);
}

MInst PPC::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_VEC ? (ext & EXT_ISA3 ? LXV : LVX) : cls == RC_FP ? LFD
                                                          : w32            ? LWZ
                                                                           : LD,
               reg, R1, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst PPC::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_VEC ? (ext & EXT_ISA3 ? STXV : STVX) : cls == RC_FP ? STFD
                                                            : w32            ? STW
                                                                             : STD,
               R1, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

// indexed forms take no shift
MInst PPC::addIndex(u32 d, u32 base, u32 index, u32 shift) {
  if (shift)
    fatal("internal: shifted index");
  return mR(ADD, d, base, index);
}

// AltiVec (G4, 970): aligned accesses, integer lanes up to 32 bits, 16- and
// 32-bit multiplication; f32 add, sub and mul (vmaddfp with -0), no division;
// AltiVec may flush denormals. POWER8's VMX and VSX: misaligned accesses,
// 64-bit lanes, 32-bit multiplication, f32 and f64 with division. Both:
// integer lane compares, extending loads and truncating stores (VC_WIDEN).
// The 32-bit target has only AltiVec.
bool PPC::enableExt(std::string_view name) {
  static constexpr ExtEntry exts32[] = {
      {"altivec", EXT_ALTIVEC, 0},
      {"prefetch", 0, FT_PREFETCH},
  };
  static constexpr ExtEntry exts64[] = {
      {"altivec", EXT_ALTIVEC, 0},
      {"vsx", EXT_VSX | EXT_ALTIVEC, FT_FMOVE},
      {"isel", EXT_ISEL, FT_SELECT},
      {"fpcvt", EXT_FPCVT, FT_POPCNT},
      {"ldbrx", EXT_LDBRX, 0},
      {"fsqrt", EXT_FSQRT, FT_FSQRT},
      {"fprnd", EXT_FPRND, FT_FROUND},
      {"isa3", EXT_ISA3, FT_REM},
      {"prefetch", 0, FT_PREFETCH},
  };
  if (!enableExtTable(name, w32 ? exts32 : exts64, w32 ? countof(exts32) : countof(exts64)))
    return false;
  if (!(ext & EXT_ALTIVEC))
    return true;
  features |= FT_VEC;
  vec = VecUnit();
  vec.bytes = 16;
  // AltiVec and VSX: 28 of v2..v31 (v20..v31 saved by the callees)
  vec.regs = 28;
  if (ext & EXT_VSX) {
    for (u32 k = 0; k < 4; k++)
      vec.caps[k] = VC_INT | VC_ROT | VC_CMP | VC_LT | VC_LTU | VC_SMIN | VC_UMIN | (k < 3 ? (u32)VC_USAT : 0u) | (k == 1 || k == 2 ? (u32)VC_MUL : 0u) | (k ? (u32)VC_WIDEN : (u32)VC_RED);
    vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_FMA;
    // vperm of 16 bytes, misaligned loads (lxvd2x) of the blocks
    vec.perm = 16;
    vec.permPart = vec.unpack = vec.earlyUnroll = vec.slp = true;
    return true;
  }
  vec.align = 16;
  vec.realign = vec.unpack = true;
  for (u32 k = 0; k < 3; k++)
    vec.caps[k] = VC_INT | VC_ROT | VC_CMP | VC_LT | VC_LTU | VC_USAT | VC_SMIN | VC_UMIN | (k ? (u32)(VC_MUL | VC_WIDEN) : (u32)VC_RED) | (k < 2 ? (u32)VC_NARROW : 0u);
  vec.caps[4] = VC_FADD | VC_FMUL;
  return true;
}

bool PPC::reloadCopy(u32 d, u32 s, MInst& m) {
  if (ri.cls[d] != ri.cls[s])
    return false;
  m = ri.cls[d] == RC_VEC ? mR(VOR, d, s, s) : mMV(d, s);
  if (ri.cls[d] == RC_FP)
    m.op = P_FMV;
  return true;
}

bool PPC::fullCopy(const MInst& m) {
  return m.op == P_FMV || (m.op == VOR && m.r[1] == m.r[2]);
}

bool PPC::isCopy(const MInst& m, u32& d, u32& s) {
  // vector moves: vor of a register with itself
  if (!(m.op == P_MV || m.op == P_FMV || (m.op == VOR && m.r[1] == m.r[2])))
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// ELFv2 frame: back chain, CR, LR (written by callees), TOC save, then
// the parameter save area, locals and saved registers
void PPC::finalize(MFunc& f) {
  // the callee saved f31 doubles as spill scratch
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts)
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        if (m.r[j] == F31)
          f.usedRegs.set(F31);
  FrameSpec spec;
  spec.sp = R1;
  spec.nPhys = NPHYS;
  spec.baseOff = w32 ? 8 : 32;
  spec.intSize = w32 ? 4 : 8;
  spec.raSize = 0;
  spec.leafZero = true;
  spec.patch = w32;
  spec.keepFlags = MF_HERE | MF_DBG;
  FrameResult fr;
  layoutFrame(f, spec, fr);
  i64 F = fr.F;
  if (!w32) {
    // TOC-relative addresses and direct calls (to local entry points) need r2:
    // the global entry point (the leading P_ENTRY) sets it up from r12
    bool toc = false;
    for (MBlock& b : f.blocks)
      for (MInst& m : b.insts) {
        if (m.flags & MF_FRAME)
          m.imm += f.slots[m.sym].offset;
        else if (m.flags & MF_INARG)
          m.imm += F;
        toc |= !(m.flags & MF_DBG) && ((m.flags & MF_DATA) || m.op == P_LA || m.op == P_LAF || m.op == P_LAB || m.op == P_CALL || m.op == P_TAIL);
        m.flags &= MF_HERE | MF_DBG | MF_DATA;
      }
    if (f.blocks[0].insts[0].op != P_ENTRY)
      fatal("internal: '%s' does not start with its entry", S(f.name));
    f.blocks[0].insts[0].imm = toc;
  }
  if (!F)
    return;
  i64 lrOff = w32 ? 4 : 16;
  Vec<MInst> pro, epi;
  if (f.hasCalls) {
    MInst& mf = pushP(pro, MFLR);
    mf.nd = 1;
    mf.r[0] = R0;
    // the LR save word is in the caller's frame, above the CFA
    markCfiSave(pushS(pro, w32 ? STW : STD, R1, R0, lrOff), LR_DWARF, lrOff);
  }
  markCfiDef(pushS(pro, w32 ? STWU : STDU, R1, R1, -F), F);
  for (auto& s : fr.saved)
    saveReg(pro, s.first, s.second, F, false);
  for (auto& s : fr.saved)
    saveReg(epi, s.first, s.second, F, true);
  markCfiDef(pushI(epi, ADDI, R1, R1, F), 0);
  if (f.hasCalls) {
    pushI(epi, w32 ? LWZ : LD, R0, R1, lrOff);
    MInst& mt = pushP(epi, MTLR);
    mt.nu = 1;
    mt.r[0] = R0;
    markCfiRestore(mt, LR_DWARF);
  }
  insertFrame(f, pro, epi, P_RET, P_TAIL, fr.need);
}

// a callee saved register at r1 + off of a frame of F bytes stored or
// restored (vector registers by stvx and lvx, their offset in r0)
void PPC::saveReg(Vec<MInst>& out, u32 r, i64 off, i64 F, bool restore) {
  u8 c = ri.cls[r];
  if (restore)
    out.push(cfiRestore(mI(c == RC_VEC ? (ext & EXT_ISA3 ? LXV : LVX) : c == RC_FP ? LFD
                                                                    : w32          ? LWZ
                                                                                   : LD,
                           r, R1, off),
                        dwarfReg(r)));
  else
    out.push(cfiSave(mS(c == RC_VEC ? (ext & EXT_ISA3 ? STXV : STVX) : c == RC_FP ? STFD
                                                                   : w32          ? STW
                                                                                  : STD,
                        R1, r, off),
                     dwarfReg(r), off - F));
}

// r0..r31 are 0..31, f0..f31 32..63, the link register 65
// v0..v31 are DWARF 77..108
u32 PPC::dwarfReg(u32 r) { return r >= V0 ? 77 + r - V0 : r >= F0 ? 32 + r - F0
                                                                  : r; }

// SysV 32-bit frame: back chain and the LR save word of callees, the
// outgoing argument area, locals and saved registers (words, FPRs 8 bytes)
static u32 dform(u32 op, u32 rt, u32 ra, i64 d) { return op << 26 | rt << 21 | ra << 16 | ((u32)d & 0xffff); }
static u32 xform(u32 rt, u32 ra, u32 rb, u32 xo) { return 31u << 26 | rt << 21 | ra << 16 | rb << 11 | xo << 1; }
static u32 rlwinm(u32 rs, u32 ra, u32 sh, u32 mb, u32 me) {
  return 21u << 26 | rs << 21 | ra << 16 | (sh & 31) << 11 | (mb & 31) << 6 | (me & 31) << 1;
}
static u32 rld(u32 xo, u32 rs, u32 ra, u32 sh, u32 mb) {
  return 30u << 26 | rs << 21 | ra << 16 | (sh & 31) << 11 | ((mb & 31) << 1 | ((mb >> 5) & 1)) << 5 | xo << 2 |
         ((sh >> 5) & 1) << 1;
}

// the VSX register number of a v register or an FPR
static u32 vsr(u32 r) { return r >= V0 ? 32 + r - V0 : r - F0; }

namespace {
struct PpcEmitter : Emitter {
  bool w32, pic;   // 32-bit: absolute addresses, with pic from the PC
  bool obj, krnl;  // a relocatable object / krnl microkernel
  PpcEmitter(MFunc& fn, Obj& ob, bool bigEndian, bool word32, bool p, bool object, bool k)
      : Emitter(fn, ob, bigEndian), w32(word32), pic(p), obj(object), krnl(k) {}
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 4)
      b32(0x60000000);
  }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BC; }
  void invert(MInst& m) override { m.imm ^= 0x10; }
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == P_J) {
      if (d < -(1 << 25) || d >= (1 << 25))
        fatal("branch out of range in '%s'", S(f.name));
      return 0;
    }
    return fits16(d) ? 0 : 1;
  }

  // r0 = v for a signed 32-bit v
  RIVR_NOINLINE void loadR0(i64 v) {
    b32(dform(15, R0, 0, v >> 16));
    b32(dform(24, R0, R0, v & 0xffff));
  }

  // BO 12/4: cr0 bit set/clear; 16/18: ctr - 1 nonzero/zero (bdnz, bdz)
  RIVR_NOINLINE void bc(u32 imm, i64 d) {
    u32 bo = imm & 0x40 ? (imm & 0x10 ? 16 : 18) : imm & 0x10 ? 12
                                                              : 4;
    b32(16u << 26 | bo << 21 | (imm & 0x40 ? 0 : crBit(imm)) << 16 | ((u32)d & 0xfffc));
  }

  // D or DS form, indexed through r0 for large or misaligned offsets
  // the index register of the access being encoded, NONE without
  static const u32 NONE = ~0u;
  u32 xreg = NONE;
  const MInst* cur = nullptr;
  RIVR_NOINLINE void mem(u32 dop, bool ds, u32 dsxo, u32 xxo, u32 rt, u32 ra, i64 d) {
    // a global (MF_DATA): addis of r2 into an integer load's destination,
    // else r12, the access at the low part
    if (cur->flags & MF_DATA) {
      bool gpr = dop == 32 || dop == 34 || dop == 40 || dop == 42 || dop == 58;
      u32 t = gpr ? rt : R12;
      reloc(ds ? REL_TOC_HA_DS : REL_TOC_HA_LO, RS_DATA, cur->sym, d);
      b32(dform(15, t, R2, 0));
      b32(dop << 26 | rt << 21 | t << 16 | dsxo);
      return;
    }
    // update forms: the D or DS form's update opcode, X forms' 32 above
    if (cur->aux & AUX_UREG) {
      b32(xform(rt, ra, cur->r[cur->nd + cur->nu - 1], xxo + 32));
      return;
    }
    if (cur->aux & AUX_UPD) {
      b32(ds ? dop << 26 | rt << 21 | ra << 16 | ((u32)d & 0xfffc) | 1 : dform(dop + 1, rt, ra, d));
      return;
    }
    if (xreg != NONE) {
      b32(xform(rt, ra, xreg, xxo));
      return;
    }
    if (fits16(d) && (!ds || !(d & 3))) {
      if (ds)
        b32(dop << 26 | rt << 21 | ra << 16 | ((u32)d & 0xfffc) | dsxo);
      else
        b32(dform(dop, rt, ra, d));
      return;
    }
    loadR0(d);
    b32(xform(rt, ra, R0, xxo));
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    u32 d = m.r[0], a = m.r[1], b = m.r[2];
    xreg = m.index ? m.r[m.index] : NONE;
    cur = &m;
    // an update form's store: the value after the base
    if ((m.aux & AUX_UPD) && (m.op == STB || m.op == STH || m.op == STW || m.op == STD || m.op == STFS || m.op == STFD))
      a = m.r[2];
    u32 rc = m.aux & 1u;
    enum : u8 { EF_X = 1,
                EF_MEM,
                EF_D,
                EF_DSWAP,
                EF_DI,
                EF_DCMP,
                EF_FP1,
                EF_VX };
    auto px = [](u32 xo, u32 fl) constexpr -> u32 { return xo | fl << 10; };
    auto pm = [](u32 xop, u32 dop, u32 ds, u32 lo, u32 fl) constexpr -> u32 {
      return xop | dop << 10 | ds << 16 | lo << 17 | fl << 19;
    };
    static constexpr EncTable<OP_COUNT> encTab = {
        {ADD, px(266, 1), EF_X},
        {SUBF, px(40, 1), EF_X},
        {MULLD, px(233, 1), EF_X},
        {DIVD, px(489, 0), EF_X},
        {DIVDU, px(457, 0), EF_X},
        {MODSD, px(777, 0), EF_X},
        {MODUD, px(265, 0), EF_X},
        {AND, px(28, 3), EF_X},
        {OR, px(444, 3), EF_X},
        {XOR, px(316, 3), EF_X},
        {NOR, px(124, 3), EF_X},
        {ANDC, px(60, 3), EF_X},
        {ORC, px(412, 3), EF_X},
        {EQV, px(284, 3), EF_X},
        {NAND, px(476, 3), EF_X},
        {SLD, px(27, 3), EF_X},
        {SRD, px(539, 3), EF_X},
        {SRAD, px(794, 3), EF_X},
        {NEG, px(104, 5), EF_X},
        {CNTLZW, px(26, 7), EF_X},
        {CNTLZD, px(58, 7), EF_X},
        {POPCNTW, px(378, 6), EF_X},
        {POPCNTD, px(506, 6), EF_X},
        {SUBFC, px(8, 1), EF_X},
        {SUBFE, px(136, 1), EF_X},
        {ADDE, px(138, 1), EF_X},
        {ADDZE, px(202, 5), EF_X},
        {ADDC, px(10, 1), EF_X},
        {ADDME, px(234, 5), EF_X},
        {EXTSB, px(954, 7), EF_X},
        {EXTSH, px(922, 7), EF_X},
        {EXTSW, px(986, 7), EF_X},
        {MULLW, px(235, 1), EF_X},
        {DIVW, px(491, 0), EF_X},
        {DIVWU, px(459, 0), EF_X},
        {MODSW, px(779, 0), EF_X},
        {MODUW, px(267, 0), EF_X},
        {MULHWU, px(11, 1), EF_X},
        {MULHW, px(75, 1), EF_X},
        {MULHDU, px(9, 1), EF_X},
        {MULHD, px(73, 1), EF_X},
        {SLW, px(24, 3), EF_X},
        {SRW, px(536, 3), EF_X},
        {SRAW, px(792, 3), EF_X},
        {LBZ, pm(87, 34, 0, 0, 0), EF_MEM},
        {LHZ, pm(279, 40, 0, 0, 0), EF_MEM},
        {LHA, pm(343, 42, 0, 0, 0), EF_MEM},
        {LWZ, pm(23, 32, 0, 0, 0), EF_MEM},
        {LWA, pm(341, 58, 1, 2, 0), EF_MEM},
        {LD, pm(21, 58, 1, 0, 0), EF_MEM},
        {STB, pm(215, 38, 0, 0, 1), EF_MEM},
        {STH, pm(407, 44, 0, 0, 1), EF_MEM},
        {STW, pm(151, 36, 0, 0, 1), EF_MEM},
        {STD, pm(149, 62, 1, 0, 1), EF_MEM},
        {STDU, pm(181, 62, 1, 1, 1), EF_MEM},
        {LFS, pm(535, 48, 0, 0, 2), EF_MEM},
        {LFD, pm(599, 50, 0, 0, 2), EF_MEM},
        {STFS, pm(663, 52, 0, 0, 3), EF_MEM},
        {STFD, pm(727, 54, 0, 0, 3), EF_MEM},
        {SUBFIC, 8, EF_D},
        {ADDIS, 15, EF_D},
        {MULLI, 7, EF_D},
        {XORI, 26, EF_DSWAP},
        {ANDI, 28, EF_DSWAP},
        {ORI, 24, EF_DSWAP},
        {ORIS, 25, EF_DSWAP},
        {LI, 14, EF_DI},
        {LIS, 15, EF_DI},
        {CMPDI, 11, EF_DCMP},
        {CMPLDI, 10, EF_DCMP},
        {FNEG, 40, EF_FP1},
        {FABS, 264, EF_FP1},
        {FRSP, 12, EF_FP1},
        {P_FMV, 72, EF_FP1},
        {VADDUBM, 0, EF_VX},
        {VADDUHM, 64, EF_VX},
        {VADDUWM, 128, EF_VX},
        {VADDUDM, 192, EF_VX},
        {VSUBUBM, 1024, EF_VX},
        {VSUBUHM, 1088, EF_VX},
        {VSUBUWM, 1152, EF_VX},
        {VSUBUDM, 1216, EF_VX},
        {VAND, 1028, EF_VX},
        {VOR, 1156, EF_VX},
        {VXOR, 1220, EF_VX},
        {VNOR, 1284, EF_VX},
        {VMULUWM, 137, EF_VX},
        {VSLB, 260, EF_VX},
        {VSLH, 324, EF_VX},
        {VSLW, 388, EF_VX},
        {VSLD, 1476, EF_VX},
        {VSRB, 516, EF_VX},
        {VSRH, 580, EF_VX},
        {VSRW, 644, EF_VX},
        {VSRD, 1732, EF_VX},
        {VSRAB, 772, EF_VX},
        {VSRAH, 836, EF_VX},
        {VSRAW, 900, EF_VX},
        {VSRAD, 964, EF_VX},
        {VRLB, 4, EF_VX},
        {VRLH, 68, EF_VX},
        {VRLW, 132, EF_VX},
        {VRLD, 196, EF_VX},
        {VMRGHB, 12, EF_VX},
        {VMRGHH, 76, EF_VX},
        {VMRGHW, 140, EF_VX},
        {VMRGLB, 268, EF_VX},
        {VMRGLH, 332, EF_VX},
        {VMRGLW, 396, EF_VX},
        {VPKUHUM, 14, EF_VX},
        {VPKUWUM, 78, EF_VX},
        {VPKUDUM, 1102, EF_VX},
        {VMULOUH, 72, EF_VX},
        {VMULOSH, 328, EF_VX},
        {VADDUBS, 512, EF_VX},
        {VADDUHS, 576, EF_VX},
        {VADDUWS, 640, EF_VX},
        {VMINSB, 770, EF_VX},
        {VMINSH, 834, EF_VX},
        {VMINSW, 898, EF_VX},
        {VMINSD, 962, EF_VX},
        {VMAXSB, 258, EF_VX},
        {VMAXSH, 322, EF_VX},
        {VMAXSW, 386, EF_VX},
        {VMAXSD, 450, EF_VX},
        {VMINUB, 514, EF_VX},
        {VMINUH, 578, EF_VX},
        {VMINUW, 642, EF_VX},
        {VMINUD, 706, EF_VX},
        {VMAXUB, 2, EF_VX},
        {VMAXUH, 66, EF_VX},
        {VMAXUW, 130, EF_VX},
        {VMAXUD, 194, EF_VX},
        {VBPERMQ, 1356, EF_VX},
        {VSUM4UBS, 1544, EF_VX},
        {VSUMSWS, 1928, EF_VX},
    };
    if (m.op < OP_COUNT && encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (encTab.fmt[m.op]) {
      case EF_X: {
        u32 fl = v >> 10;
        b32(xform(fl & 2 ? a : d, fl & 2 ? d : a, fl & 4 ? 0 : b, v & 1023) | (fl & 1 ? rc : 0));
        break;
      }
      case EF_MEM: {
        u32 fl = v >> 19, r = fl & 1 ? a : d;
        mem((v >> 10) & 63, (v >> 16) & 1, (v >> 17) & 3, v & 1023, fl & 2 ? r & 31 : r, fl & 1 ? d : a, m.imm);
        break;
      }
      case EF_D: b32(dform(v, d, a, m.imm)); break;
      case EF_DSWAP: b32(dform(v, a, d, m.imm)); break;
      case EF_DI: b32(dform(v, d, 0, m.imm)); break;
      case EF_DCMP: b32(dform(v, 1, d, m.imm)); break;
      case EF_FP1: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | v << 1); break;
      case EF_VX: b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | v); break;
      }
      return;
    }
    switch (m.op) {
    case ADDIC: b32(dform(rc ? 13 : 12, d, a, m.imm)); break;
    // TH (CT on Book E) 0: into the L1 cache; RA 0 reads as zero
    case DCBT: b32(31u << 26 | (m.index ? d : 0) << 16 | (m.index ? m.r[m.index] : d) << 11 | (m.aux ? 246u : 278u) << 1); break;
    case ADDI:
      if (fits16(m.imm))
        b32(dform(14, d, a, m.imm));
      else {
        loadR0(m.imm);
        b32(xform(d, a, R0, 266));
      }
      break;
    case SLDI: b32(rld(1, a, d, (u32)m.imm, 63 - (u32)m.imm) | rc); break;
    case SRDI: b32(rld(0, a, d, 64 - (u32)m.imm, (u32)m.imm) | rc); break;
    case SRADI: {
      u32 sh = (u32)m.imm;
      b32(31u << 26 | a << 21 | d << 16 | (sh & 31) << 11 | 413u << 2 | ((sh >> 5) & 1) << 1 | rc);
      break;
    }
    case CLRLDI: b32(rld(0, a, d, (u32)(m.imm >> 8) & 63, (u32)m.imm & 63) | rc); break;
    case CMPD: b32(xform(1, d, a, 0)); break;  // L=1, cr0
    case CMPLD: b32(xform(1, d, a, 32)); break;
    case SETCR:
      if (m.imm & 0x20)
        b32(19u << 26 | CR_EQ << 21 | CR_LT << 16 | CR_EQ << 11 | 449u << 1);  // cror eq, lt, eq
      // 64-bit (ISA 2.01): mfocrf of the bit's field (G5: 2 cycles, mfcr 5)
      b32(31u << 26 | d << 21 | 19u << 1 | (w32 ? 0u : 1u << 20 | (0x80u >> crBit((u32)m.imm) / 4) << 12));
      b32(21u << 26 | d << 21 | d << 16 | (crBit((u32)m.imm) + 1) << 11 | 31u << 6 | 31u << 1);  // rlwinm
      if (m.imm & 0x10)
        b32(dform(26, d, d, 1));  // xori
      break;
    case ISEL: b32(31u << 26 | d << 21 | a << 16 | (m.r[2] & 31) << 11 | (u32)m.imm << 6 | 15u << 1); break;
    case FADD:
    case FSUB:
    case FDIV: {
      static const u32 xo[] = {21, 20, 0, 18};
      b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | xo[m.op - FADD] << 1);
      break;
    }
    case FMUL: b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 6 | 25u << 1); break;
    case FSQRT: b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 11 | 22u << 1); break;
    case FRI: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | (392u + 32u * (u32)m.imm) << 1); break;
    // frD = frA * frC + frB
    case FMADD:
      b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 16 | (m.r[3] & 31) << 11 | (b & 31) << 6 | (29u - m.aux) << 1);
      break;
    case FCMPU: b32(63u << 26 | (d & 31) << 16 | (a & 31) << 11); break;  // cr0
    case FCFID: b32((m.imm & 1 ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 11 | (m.imm & 2 ? 974u : 846u) << 1); break;
    case FCTIDZ: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | (m.imm & 2 ? 943u : 815u) << 1); break;
    case MTVSRD: {
      u32 t = vsr(d);
      b32(31u << 26 | (t & 31) << 21 | a << 16 | 179u << 1 | t >> 5);
      break;
    }
    case MFVSRD: b32(31u << 26 | (a & 31) << 21 | d << 16 | 51u << 1 | vsr(a) >> 5); break;
    case SLWI: b32(rlwinm(a, d, (u32)m.imm, 0, 31 - (u32)m.imm) | rc); break;
    case SRWI: b32(rlwinm(a, d, 32 - (u32)m.imm, (u32)m.imm, 31) | rc); break;
    case SRAWI: b32(xform(a, d, (u32)m.imm & 31, 824) | rc); break;
    case CLRLWI: b32(rlwinm(a, d, 0, (u32)m.imm, 31) | rc); break;
    case RLWINM: b32(rlwinm(a, d, (u32)(m.imm >> 16) & 31, (u32)m.imm & 31, (u32)(m.imm >> 8) & 31) | rc); break;
    case CLRRDI: b32(rld(1, a, d, 0, 63 - (u32)m.imm) | rc); break;
    case ROTLW: b32(23u << 26 | a << 21 | d << 16 | b << 11 | 31u << 1 | rc); break;
    case ROTLD: b32(30u << 26 | a << 21 | d << 16 | b << 11 | 8u << 1 | rc); break;
    case ROTLWI: b32(rlwinm(a, d, (u32)m.imm, 0, 31) | rc); break;
    case ROTLDI: b32(rld(0, a, d, (u32)m.imm, 0) | rc); break;
    case RLWIMI: b32(20u << 26 | b << 21 | d << 16 | ((u32)m.imm & 31) << 11 | ((u32)m.imm >> 8 & 31) << 6 | ((u32)m.imm >> 16 & 31) << 1 | rc); break;
    case RLDIMI: b32(rld(3, b, d, (u32)m.imm & 63, (u32)m.imm >> 8 & 63) | rc); break;
    // indexed with RA = 0: the address register is RB
    case LHBRX:
    case LWBRX:
    case LDBRX: {
      static const u32 xo[] = {790, 534, 532};
      b32(xform(d, m.index ? a : 0, m.index ? m.r[m.index] : a, xo[m.op - LHBRX]));
      break;
    }
    // VC-form, Rc (bit 21) for the record form
    case VCMPEQUB:
    case VCMPEQUH:
    case VCMPEQUW:
    case VCMPEQUD:
    case VCMPGTSB:
    case VCMPGTSH:
    case VCMPGTSW:
    case VCMPGTSD:
    case VCMPGTUB:
    case VCMPGTUH:
    case VCMPGTUW:
    case VCMPGTUD: {
      static const u16 xo[] = {6, 70, 134, 199, 774, 838, 902, 967, 518, 582, 646, 711};
      b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | (m.aux ? 1024u : 0u) | xo[m.op - VCMPEQUB]);
      break;
    }
    case VUPKHSB:
    case VUPKHSH:
    case VUPKHSW:
    case VUPKLSB:
    case VUPKLSH:
    case VUPKLSW: {
      static const u16 xo[] = {526, 590, 1614, 654, 718, 1742};
      b32(4u << 26 | (d & 31) << 21 | (a & 31) << 11 | xo[m.op - VUPKHSB]);
      break;
    }
    case VSPLTISB:
    case VSPLTISH:
    case VSPLTISW: {
      static const u16 xo[] = {780, 844, 908};
      b32(4u << 26 | (d & 31) << 21 | ((u32)m.imm & 31) << 16 | xo[m.op - VSPLTISB]);
      break;
    }
    case VSPLTB:
    case VSPLTH:
    case VSPLTW: {
      static const u16 xo[] = {524, 588, 652};
      b32(4u << 26 | (d & 31) << 21 | ((u32)m.imm & 31) << 16 | (a & 31) << 11 | xo[m.op - VSPLTB]);
      break;
    }
    // VSX: 6-bit VSR numbers, v registers are VSRs 32-63, FPRs 0-31
    case LXVW4X:
    case LXVD2X:
    case STXVW4X:
    case STXVD2X: {
      static const u16 xo[] = {780, 844, 0, 908, 972};
      bool st = m.op >= STXVW4X;
      u32 t = vsr(st ? a : d), base = st ? d : a;
      // indexed: RA base, RB index; else RA 0, RB the address
      u32 ra = m.index ? base : 0, rb = m.index ? m.r[m.index] : base;
      b32(31u << 26 | (t & 31) << 21 | ra << 16 | rb << 11 | (u32)xo[m.op - LXVW4X] << 1 | t >> 5);
      break;
    }
    // ISA 3.0: DQ-form lxv/stxv (16-byte aligned disp), X-form lxvx/stxvx
    case LXV:
    case STXV: {
      bool st = m.op == STXV;
      u32 t = vsr(st ? a : d), base = st ? d : a;
      if (m.index) {
        b32(31u << 26 | (t & 31) << 21 | base << 16 | m.r[m.index] << 11 | (st ? 396u : 268u) << 1 | t >> 5);
      } else if (fits16(m.imm) && !(m.imm & 15)) {
        b32(61u << 26 | (t & 31) << 21 | base << 16 | ((u32)m.imm & 0xfff0) | (t >> 5) << 3 | (st ? 5u : 1u));
      } else {
        if (fits16(m.imm))
          b32(dform(14, R0, 0, m.imm));
        else
          loadR0(m.imm);
        b32(31u << 26 | (t & 31) << 21 | base << 16 | R0 << 11 | (st ? 396u : 268u) << 1 | t >> 5);
      }
      break;
    }
    case XVADDSP:
    case XVSUBSP:
    case XVMULSP:
    case XVDIVSP:
    case XVADDDP:
    case XVSUBDP:
    case XVMULDP:
    case XVDIVDP: {
      u32 t = vsr(d), xa = vsr(a), xb = vsr(b), xo = 64 + 8 * (m.op - XVADDSP);
      b32(60u << 26 | (t & 31) << 21 | (xa & 31) << 16 | (xb & 31) << 11 | xo << 3 | (xa >> 5) << 2 | (xb >> 5) << 1 | t >> 5);
      break;
    }
    // xvmaddasp 65, xvmsubasp 81, xvmaddadp 97, xvmsubadp 113: XT = XA * XB +- XT
    case XVMADDA: {
      u32 t = vsr(d), xa = vsr(m.r[2]), xb = vsr(m.r[3]), xo = 65 + 32 * (u32)m.imm + 16 * m.aux;
      b32(60u << 26 | (t & 31) << 21 | (xa & 31) << 16 | (xb & 31) << 11 | xo << 3 | (xa >> 5) << 2 | (xb >> 5) << 1 | t >> 5);
      break;
    }
    case XVNEGSP:
    case XVNEGDP:
    case XVABSSP:
    case XVABSDP:
    case XVSQRTSP:
    case XVSQRTDP:
    case XSCVDPSPN:
    case XSCVSPDPN: {
      static const u16 xo[] = {441, 505, 409, 473, 139, 203, 267, 331};
      u32 t = vsr(d), xb = vsr(a);
      b32(60u << 26 | (t & 31) << 21 | (xb & 31) << 11 | (u32)xo[m.op - XVNEGSP] << 2 | (xb >> 5) << 1 | t >> 5);
      break;
    }
    case XXSPLTW: {
      u32 t = vsr(d), xb = vsr(a);
      b32(60u << 26 | (t & 31) << 21 | ((u32)m.imm & 3) << 16 | (xb & 31) << 11 | 164u << 2 | (xb >> 5) << 1 | t >> 5);
      break;
    }
    case XXSPLTIB: {
      u32 t = vsr(d);
      b32(60u << 26 | (t & 31) << 21 | ((u32)m.imm & 0xff) << 11 | 360u << 1 | t >> 5);
      break;
    }
    case XXPERMDI: {
      u32 t = vsr(d), xa = vsr(a), xb = vsr(b);
      b32(60u << 26 | (t & 31) << 21 | (xa & 31) << 16 | (xb & 31) << 11 | ((u32)m.imm & 3) << 8 | 10u << 3 |
          (xa >> 5) << 2 | (xb >> 5) << 1 | t >> 5);
      break;
    }
    case MTVSRWZ: {
      u32 t = vsr(d);
      b32(31u << 26 | (t & 31) << 21 | (a & 31) << 16 | 243u << 1 | t >> 5);
      break;
    }
    case VADDFP:
    case VSUBFP: b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | (m.op == VADDFP ? 10u : 74u)); break;
    // VA-form: vmaddfp computes A * C + B, vmladduhm A * B + C
    case VMADDFP: b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (m.r[3] & 31) << 11 | (b & 31) << 6 | 46u); break;
    case VMLADDUHM:
    case VMSUMUHM: b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | (m.r[3] & 31) << 6 | (m.op == VMSUMUHM ? 38u : 34u)); break;
    case VPERM:
    case VSEL: b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | (m.r[3] & 31) << 6 | (m.op == VPERM ? 43u : 42u)); break;
    case LVSL:
    case LVSR: b32(31u << 26 | (d & 31) << 21 | (a & 31) << 11 | (m.op == LVSL ? 6u : 38u) << 1); break;
    case LVX:
    case STVX:
    case STVEWX: {
      static const u16 xo[] = {103, 231, 199};
      bool st = m.op != LVX;
      u32 vt = (st ? a : d) & 31, base = st ? d : a;
      u32 ra = m.index ? base : 0, rb = m.index ? m.r[m.index] : base;
      // a displacement (stack slots): base + r0
      if (!m.index && m.imm) {
        if (fits16(m.imm))
          b32(dform(14, R0, 0, m.imm));
        else
          loadR0(m.imm);
        ra = base;
        rb = R0;
      }
      b32(31u << 26 | vt << 21 | ra << 16 | rb << 11 | (u32)xo[m.op - LVX] << 1);
      break;
    }
    case STHBRX:
    case STWBRX:
    case STDBRX: {
      static const u32 xo[] = {918, 662, 660};
      b32(xform(a, m.index ? d : 0, m.index ? m.r[m.index] : d, xo[m.op - STHBRX]));
      break;
    }
    case CMPW: b32(xform(0, d, a, 0)); break;  // L=0, cr0
    case CMPLW: b32(xform(0, d, a, 32)); break;
    case CMPWI: b32(dform(11, 0, d, m.imm)); break;
    case CMPLWI: b32(dform(10, 0, d, m.imm)); break;
    case XORIS: b32(dform(27, a, d, m.imm)); break;
    case FCTIWZ: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | 15u << 1); break;
    case STWU: mem(37, false, 0, 183, a, d, m.imm); break;
    case BC: {
      i64 dd = dest(m) - here;
      if (st == 0) {
        bc((u32)m.imm, dd);
        break;
      }
      // inverted condition skips an unconditional branch
      bc((u32)m.imm ^ 0x10, 8);
      b32(18u << 26 | ((u32)(dd - 4) & 0x3fffffc));
      break;
    }
    case SC:
      // Keep the number out of r0 until after spills using r0 for offsets.
      b32(xform(d, R0, d, 444));  // mr r0, d
      b32(0x44000002);
      if (!krnl) {
        bc(CR_SO, 8);  // bns: errors return -errno like on other targets
        b32(xform(R3, R3, 0, 104));
      }
      break;
    case MFLR: b32(0x7C0802A6 | d << 21); break;
    case MTCTR: b32(0x7C0903A6 | d << 21); break;
    case MTLR: b32(0x7C0803A6 | d << 21); break;
    case P_MV: b32(xform(a, d, a, 444) | rc); break;
    // ELFv2: the callee may set up its TOC from r12 and change r2 (in objects/PIC)
    case P_CALLR:
      if (w32) {
        b32(0x7C0903A6 | d << 21);
        b32(0x4E800421);
        break;
      }  // mtctr, bctrl
      if (d != R12)
        b32(xform(d, R12, d, 444));  // mr r12, d
      b32(0x7C0903A6 | R12 << 21);   // mtctr r12
      if (obj || pic)
        b32(62u << 26 | R2 << 21 | R1 << 16 | 24);  // std r2, 24(r1)
      b32(0x4E800421);                              // bctrl
      if (obj || pic)
        b32(58u << 26 | R2 << 21 | R1 << 16 | 24);  // ld r2, 24(r1)
      break;
    case P_LA:
    case P_LAF:
      if (w32 && !pic) {
        reloc(REL_ADDR_HA_LO, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
        b32(dform(15, d, 0, 0));
        b32(dform(14, d, d, 0));
        break;
      }
      if (!w32) {
        reloc(REL_TOC_HA_LO, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
        b32(dform(15, d, R2, 0));
        b32(dform(14, d, d, 0));
        break;
      }
      // PC-relative: bcl 20,31 gets the address of the next instruction
      b32(0x429F0005);
      b32(0x7C0802A6 | d << 21);  // mflr d
      reloc(REL_PCREL_HA_LO, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
      b32(dform(15, d, d, 0));
      b32(dform(14, d, d, 0));
      break;
    case P_J: b32(18u << 26 | ((u32)(dest(m) - here) & 0x3fffffc)); break;
    case P_LAB: {
      if (!w32) {
        reloc(REL_TOC_HA_LO, RS_FUNC, f.index, dest(m));
        b32(dform(15, d, R2, 0));
        b32(dform(14, d, d, 0));
        break;
      }
      i64 off = dest(m) - (here + 4);
      b32(0x429F0005);            // bcl 20,31: LR = the next instruction
      b32(0x7C0802A6 | d << 21);  // mflr d
      b32(dform(15, d, d, (off + 0x8000) >> 16));
      b32(dform(14, d, d, off));
      break;
    }
    case P_JR:
      b32(0x7C0903A6 | d << 21);
      b32(0x4E800420);
      break;  // mtctr, bctr
    // an object's call of a global function may go through the linker's
    // PLT stub, which saves r2: the nop becomes ld r2, 24(r1) (ELFv2)
    case P_CALL:
      reloc(REL_REL24, RS_FUNC, m.sym);
      b32(18u << 26 | 1);
      if (!w32 && obj && o.ir->funcs[m.sym]->exported)
        b32(0x60000000);
      break;
    case P_TAIL:
      reloc(REL_REL24, RS_FUNC, m.sym);
      b32(18u << 26);
      break;
    case P_RET: b32(0x4E800020); break;
    // ELFv2 global entry point: r2 = r12 + .TOC. - the function
    case P_ENTRY:
      if (!m.imm)
        break;
      if (here)
        fatal("internal: '%s': global entry point not first", S(f.name));
      reloc(REL_PCREL_HA_LO, RS_LAYOUT, LS_GP, -4);
      b32(dform(15, R2, R12, 0));
      b32(dform(14, R2, R2, 0));
      break;
    }
  }
};
}  // namespace

void PPC::emit(MFunc& f, Obj& o) {
  PpcEmitter e(f, o, bigEndian, w32, w32 && pic, object, krnl);
  e.run();
  // st_other 3: the local entry point 8 bytes after the global one
  if (!w32 && f.blocks[0].insts[0].imm)
    o.funcs[f.index].other = 3 << 5;
}

void PPC::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  bool mainRet = mainTy != IT_VOID;
  o.startOff = o.text.n;
  if (krnl) {
    auto put = [&](u32 w) { putN(o.text, w, 4, bigEndian); };
    if (args) {
      put(dform(w32 ? 32 : 58, R3, R1, 0));     // lwz/ld r3, 0(r1)
      put(dform(14, R3 + 1, R1, w32 ? 4 : 8));  // addi r4, r1, 4/8
    }
    if (w32) {
      put(dform(37, R1, R1, -16));  // stwu r1, -16(r1)
    } else {
      put(0x429F0005u);
      put(0x7C0802A6u | R2 << 21);  // mflr r2
      o.relocs.push(Reloc{o.text.n, REL_PCREL_HA_LO, RS_LAYOUT, LS_GP, 0});
      put(dform(15, R2, R2, 0));
      put(dform(14, R2, R2, 0));
      put(dform(62, R1, R1, -32) | 1);  // stdu r1, -32(r1)
    }
    o.relocs.push(Reloc{o.text.n, REL_REL24, RS_FUNC, mainIdx, 0});
    put(18u << 26 | 1);  // bl main
    if (mainRet) {
      u32 src = (w32 && mainTy == IT_I64) ? 4u : 3u;
      put(31u << 26 | src << 21 | 30u << 16 | src << 11 | 444u << 1);  // mr r30, r3/r4
    } else {
      put(dform(14, 30, 0, 0));  // li r30, 0
    }
    // Align r1 to 64 bytes (rlwinm for 32-bit, rldicr r1, r1, 0, 57 for 64-bit), allocate & zero 1344-byte abi::IoRing
    put(w32 ? 0x54210032u : 0x78210064u);
    put(dform(14, R1, R1, -1344));                                   // addi r1, r1, -1344
    put(dform(14, 5, 0, 0));                                         // li r5, 0
    put(dform(14, 6, 0, 0));                                         // li r6, 0
    put(dform(14, 7, 0, 1344));                                      // li r7, 1344
    put(31u << 26 | 5u << 21 | 1u << 16 | 6u << 11 | 151u << 1);     // stwx r5, r1, r6
    put(dform(14, 6, 6, 4));                                         // addi r6, r6, 4
    put(31u << 26 | 6u << 16 | 7u << 11);                            // cmpw r6, r7
    put(16u << 26 | 12u << 21 | 0u << 16 | ((u32)(-12) & 0xFFFCu));  // blt -12
    put(dform(14, 5, 0, 1));
    put(dform(36, 5, R1, 4));  // stw r5, 4(r1)  (sq_tail = 1)
    put(dform(14, 5, 0, 16));
    put(dform(36, 5, R1, 16));  // stw r5, 16(r1) (capacity = 16)
    put(dform(14, 5, 0, 15));
    put(dform(36, 5, R1, 20));  // stw r5, 20(r1) (mask = 15)
    put(dform(14, 5, 0, 5));
    put(dform(38, 5, R1, 64));                                    // stb r5, 64(r1) (sq[0].opcode = kExit)
    put(dform(36, 30, R1, 92));                                   // stw r30, 92(r1) (sq[0].op_flags = exit_code)
    put(31u << 26 | 1u << 21 | 3u << 16 | 1u << 11 | 444u << 1);  // mr r3, r1 (ring)
    put(dform(14, 4, 0, 0));                                      // li r4, 0 (flags)
    put(dform(14, R0, 0, 1));                                     // li r0, 1 (kRingEnter)
    put(0x44000002u);                                             // sc
    put(0x48000000u);                                             // b .
    o.startSize = o.text.n - o.startOff;
    return;
  }
  // argc the word at r1, argv above it
  if (args) {
    putN(o.text, dform(w32 ? 32 : 58, R3, R1, 0), 4, bigEndian);     // lwz/ld r3, 0(r1)
    putN(o.text, dform(14, R3 + 1, R1, w32 ? 4 : 8), 4, bigEndian);  // addi r4, r1, 4/8
  }
  // a frame for main to save its LR in
  if (w32)
    putN(o.text, dform(37, R1, R1, -16), 4, bigEndian);  // stwu r1, -16(r1)
  else {
    // r2 the TOC pointer, from the address bcl 20,31 leaves in LR; main at its local entry
    putN(o.text, 0x429F0005, 4, bigEndian);
    putN(o.text, 0x7C0802A6 | R2 << 21, 4, bigEndian);  // mflr r2
    o.relocs.push(Reloc{o.text.n, REL_PCREL_HA_LO, RS_LAYOUT, LS_GP, 0});
    putN(o.text, dform(15, R2, R2, 0), 4, bigEndian);
    putN(o.text, dform(14, R2, R2, 0), 4, bigEndian);
    putN(o.text, dform(62, R1, R1, -32) | 1, 4, bigEndian);  // stdu r1, -32(r1)
  }
  o.relocs.push(Reloc{o.text.n, REL_REL24, RS_FUNC, mainIdx, 0});
  putN(o.text, 18u << 26 | 1, 4, bigEndian);
  if (w32 && mainTy == IT_I64)
    putN(o.text, 31u << 26 | 4 << 21 | 3 << 16 | 4 << 11 | 444 << 1, 4, bigEndian);  // mr r3, r4: low word
  if (!mainRet)
    putN(o.text, dform(14, R3, 0, 0), 4, bigEndian);
  putN(o.text, dform(14, R0, 0, 1), 4, bigEndian);  // li r0, exit
  putN(o.text, 0x44000002, 4, bigEndian);
  o.startSize = o.text.n - o.startOff;
}

void PPC::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u32 a;
  a = (u32)getN(&o.text[r.off], 4, bigEndian);
  if (r.kind == REL_REL24) {
    // calls enter at the local entry point (ELFv2 st_other)
    if (r.skind == RS_FUNC)
      S += (1u << (o.funcs[r.sym].other >> 5 & 7)) >> 2 << 2;
    i64 d = (i64)(S - P);
    if (d < -(1 << 25) || d >= (1 << 25))
      fatal("call relocation out of range");
    a |= (u32)d & 0x3fffffc;
  } else {
    // absolute 32-bit addresses wrap, PC-relative ones are from the mflr,
    // TOC-relative ones from the TOC pointer, the start of the text (LS_GP)
    u64 v = S;
    if (r.kind != REL_ADDR_HA_LO) {
      i64 d = (i64)(S - (r.kind == REL_PCREL_HA_LO ? P - 4 : P - r.off));
      if (d < INT32_MIN || d > INT32_MAX - 0x8000)
        fatal("data relocation out of range");
      if (r.kind == REL_TOC_HA_DS && (d & 3))
        fatal("internal: TOC-relative DS-form offset not a multiple of 4");
      v = (u64)d;
    }
    u32 b;
    b = (u32)getN(&o.text[r.off + 4], 4, bigEndian);
    a |= (u32)((v + 0x8000) >> 16) & 0xffff;
    b |= (u32)v & (r.kind == REL_TOC_HA_DS ? 0xfffc : 0xffff);
    setN(&o.text[r.off + 4], b, 4, bigEndian);
  }
  setN(&o.text[r.off], a, 4, bigEndian);
}

const char* PPC::opName(u16 op) { return nthStr(names, op); }

const char* PPC::regName(u32 r, char* buf) {
  if (r >= F0 && r < F0 + 32)
    snprintf(buf, REG_NAME_SIZE, "f%u", r - F0);
  else if (r >= V0 && r < V0 + 32)
    snprintf(buf, REG_NAME_SIZE, "vr%u", r - V0);
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "r%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 PPC::symKind(u16 op) {
  if (op == P_J || op == BC || op == P_LAB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace ppc

Target* targetPPC64() { return new ppc::PPC(false, false); }
Target* targetPPC64BE() { return new ppc::PPC(true, false, false); }
Target* targetPPC64Krnl() { return new ppc::PPC(true, false, true); }
Target* targetPPC32() { return new ppc::PPC(true, true, false); }
Target* targetPPC32Krnl() { return new ppc::PPC(true, true, true); }

// the 16-bit fields are the second halfword on big endian; the PC-relative
// pair is relative to the mflr, 4 and 8 bytes before addis and addi, and
// REL16 is relative to the field
void ppc::PPC::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  u32 h = bigEndian ? 2 : 0;
  if (r.kind == REL_REL24) {
    out.push(ElfReloc{r.off, 10, 0, false});
    return;
  }
  if (r.kind == REL_PCREL_HA_LO) {
    out.push(ElfReloc{r.off + h, 252, 4 + (i64)h, false});      // R_PPC64_REL16_HA
    out.push(ElfReloc{r.off + 4 + h, 250, 8 + (i64)h, false});  // R_PPC64_REL16_LO
    return;
  }
  if (r.kind == REL_TOC_HA_LO || r.kind == REL_TOC_HA_DS) {
    out.push(ElfReloc{r.off + h, 50, 0, false});                                       // R_PPC64_TOC16_HA
    out.push(ElfReloc{r.off + 4 + h, r.kind == REL_TOC_HA_DS ? 64u : 48u, 0, false});  // R_PPC64_TOC16_LO_DS, _LO
    return;
  }
  out.push(ElfReloc{r.off + h, 6, 0, false});      // R_PPC_ADDR16_HA
  out.push(ElfReloc{r.off + 4 + h, 4, 0, false});  // R_PPC_ADDR16_LO
}
