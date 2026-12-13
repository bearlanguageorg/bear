// rivr - PowerPC frame layout, branch relaxation and binary encoding (32/64-bit, BE/LE)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "ppc.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace ppc {

static const char* names[] = {
    "add",
    "subf",
    "mulld",
    "divd",
    "divdu",
    "modsd",
    "modud",
    "and",
    "or",
    "xor",
    "nor",
    "andc",
    "orc",
    "eqv",
    "nand",
    "sld",
    "srd",
    "srad",
    "neg",
    "extsb",
    "extsh",
    "extsw",
    "addi",
    "addis",
    "andi.",
    "ori",
    "oris",
    "li",
    "lis",
    "sldi",
    "srdi",
    "sradi",
    "clrldi",
    "cmpd",
    "cmpld",
    "cmpdi",
    "cmpldi",
    "setcr",
    "isel",
    "lbz",
    "lhz",
    "lha",
    "lwz",
    "lwa",
    "ld",
    "stb",
    "sth",
    "stw",
    "std",
    "bc",
    "sc",
    "mflr",
    "mtlr",
    "stdu",
    "lfs",
    "lfd",
    "stfs",
    "stfd",
    "fadd",
    "fsub",
    "fmul",
    "fdiv",
    "fneg",
    "frsp",
    "fsqrt",
    "fabs",
    "fri",
    "fmadd",
    "fcmpu",
    "fcfid",
    "fctidz",
    "mtvsrd",
    "mfvsrd",
    "mullw",
    "mulli",
    "divw",
    "divwu",
    "modsw",
    "moduw",
    "mulhwu",
    "slw",
    "srw",
    "sraw",
    "mulhdu",
    "slwi",
    "srwi",
    "srawi",
    "clrlwi",
    "rlwinm",
    "clrrdi",
    "cmpw",
    "cmplw",
    "cmpwi",
    "cmplwi",
    "xoris",
    "fctiwz",
    "stwu",
    "rotlw",
    "rotld",
    "rotlwi",
    "rotldi",
    "rlwimi",
    "rldimi",
    "lhbrx",
    "lwbrx",
    "ldbrx",
    "sthbrx",
    "stwbrx",
    "stdbrx",
    "vaddubm",
    "vadduhm",
    "vadduwm",
    "vaddudm",
    "vsububm",
    "vsubuhm",
    "vsubuwm",
    "vsubudm",
    "vand",
    "vor",
    "vxor",
    "vnor",
    "vmuluwm",
    "vslb",
    "vslh",
    "vslw",
    "vsld",
    "vsrb",
    "vsrh",
    "vsrw",
    "vsrd",
    "vsrab",
    "vsrah",
    "vsraw",
    "vsrad",
    "vrlb",
    "vrlh",
    "vrlw",
    "vrld",
    "vmrghb",
    "vmrghh",
    "vmrghw",
    "vmrglb",
    "vmrglh",
    "vmrglw",
    "vpkuhum",
    "vpkuwum",
    "vpkudum",
    "vmulouh",
    "vmulosh",
    "vaddubs",
    "vadduhs",
    "vadduws",
    "vminsb",
    "vminsh",
    "vminsw",
    "vminsd",
    "vmaxsb",
    "vmaxsh",
    "vmaxsw",
    "vmaxsd",
    "vminub",
    "vminuh",
    "vminuw",
    "vminud",
    "vmaxub",
    "vmaxuh",
    "vmaxuw",
    "vmaxud",
    "vcmpequb",
    "vcmpequh",
    "vcmpequw",
    "vcmpequd",
    "vcmpgtsb",
    "vcmpgtsh",
    "vcmpgtsw",
    "vcmpgtsd",
    "vcmpgtub",
    "vcmpgtuh",
    "vcmpgtuw",
    "vcmpgtud",
    "vbpermq",
    "vupkhsb",
    "vupkhsh",
    "vupkhsw",
    "vupklsb",
    "vupklsh",
    "vupklsw",
    "vspltisb",
    "vspltish",
    "vspltisw",
    "vspltb",
    "vsplth",
    "vspltw",
    "lxvw4x",
    "lxvd2x",
    "lxv",
    "stxvw4x",
    "stxvd2x",
    "stxv",
    "xvaddsp",
    "xvsubsp",
    "xvmulsp",
    "xvdivsp",
    "xvadddp",
    "xvsubdp",
    "xvmuldp",
    "xvdivdp",
    "xvnegsp",
    "xvnegdp",
    "xvabssp",
    "xvabsdp",
    "xvsqrtsp",
    "xvsqrtdp",
    "xscvdpspn",
    "xscvspdpn",
    "xvmadda",
    "xxspltw",
    "xxspltib",
    "xxpermdi",
    "mtvsrwz",
    "lvx",
    "stvx",
    "stvewx",
    "vaddfp",
    "vsubfp",
    "vmaddfp",
    "vmladduhm",
    "vmsumuhm",
    "vperm",
    "vsel",
    "lvsl",
    "lvsr",
    "cntlzw",
    "cntlzd",
    "popcntw",
    "popcntd",
    "subfc",
    "subfe",
    "adde",
    "addic",
    "addze",
    "addc",
    "addme",
    "xori",
    "dcbt",
    "mr",
    "la",
    "b",
    "bl",
    "blr",
    "entry",
    "fmr",
    "lab",
    "jr",
    "callr",
    "laf",
    "mtctr",
    "tail",
};

static_assert(countof(names) == OP_COUNT, "a name per operation");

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
             FT_FDIV | FT_INDEXED | FT_CLOOP | FT_CLZ | (w32 ? (u64)FT_CARRY : 0ull);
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
  clobber = false;
  for (u32 j = 0; j < m.nd; j++)
    defs.push(m.r[j]);
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    if (m.r[j] != R0 || m.op != ISEL || j != 1)
      uses.push(m.r[j]);
  switch (m.op) {
  // aux: bits 0-7 for r3-r10, bits 8-20 for f1-f13
  case P_ENTRY:
    for (u32 k = 0; k < ARG_GPRS + ARG_FPRS; k++)
      if (m.aux >> k & 1)
        defs.push(k < ARG_GPRS ? R3 + k : F1 + k - ARG_GPRS);
    break;
  case P_TAIL:
  case P_CALL:
  case P_CALLR:
    for (u32 k = 0; k < ARG_GPRS + ARG_FPRS; k++)
      if (m.aux >> k & 1)
        uses.push(k < ARG_GPRS ? R3 + k : F1 + k - ARG_GPRS);
    if (m.op == P_TAIL)
      break;
    // results: r3-r10, f1-f8
    for (u32 k = 0; k < RET_GPRS; k++)
      defs.push(R3 + k);
    for (u32 k = 0; k < RET_FPRS; k++)
      defs.push(F1 + k);
    clobber = true;
    break;
  case SC:
    // the kernel may clobber all volatile registers
    for (u32 k = 0; k < m.aux; k++)
      uses.push(R3 + k);
    defs.push(R3);
    clobber = true;
    break;
  case P_RET:
    for (u32 k = 0; k < ARG_GPRS + ARG_FPRS; k++)
      if (m.aux >> k & 1)
        uses.push(k < ARG_GPRS ? R3 + k : F1 + k - ARG_GPRS);
    break;
  default: break;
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
  case MULHDU:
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
  const u32 CR0 = RES0, CTR = RES0 + 1, CA = RES0 + 2;
  auto mem = [&](u8 cls, bool st, u8 bytes) {
    s.cls = cls;
    s.load = !st;
    s.store = st;
    s.base = st ? 0 : 1;
    s.bytes = (m.aux & AUX_UREG) ? 0 : bytes;
    s.addr = (u8)(1 << s.base | (m.index ? 1 << m.index : 0));
  };
  switch (m.op) {
  case ADD:
  case SUBF:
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
  case ADDI:
  case ADDIS:
  case ORI:
  case ORIS:
  case XORIS:
  case LI:
  case LIS:
  case CLRLDI:
  case CLRLWI:
  case RLWINM:
  case CLRRDI:
  case P_MV:
  case P_LA:
  case P_LAF:
    s.cls = OC_ALU;
    break;
  case ANDI:
  case CMPD:
  case CMPLD:
  case CMPDI:
  case CMPLDI:
  case CMPW:
  case CMPLW:
  case CMPWI:
  case CMPLWI:
    s.cls = OC_ALU;
    s.defs.push(CR0);
    break;
  case SETCR:
    s.cls = OC_ALU;
    s.uses.push(CR0);
    s.defs.push(CR0);
    break;
  case ISEL:
    s.cls = OC_ALU;
    s.uses.push(CR0);
    break;
  case BC:
    if (m.imm & 0x40) {
      s.uses.push(CTR);
      s.defs.push(CTR);
    } else
      s.uses.push(CR0);
    break;
  case MTCTR:
    s.cls = OC_ALU;
    s.defs.push(CTR);
    break;
  case SC: s.defs.push(CR0); break;
  case CNTLZW:
  case CNTLZD:
  case POPCNTW:
  case POPCNTD:
  case XORI: s.cls = OC_ALU; break;
  case DCBT:
    s.cls = OC_LOAD;
    s.addr = (u8)(1 | (m.index ? 1 << m.index : 0));
    break;
  case SUBFC:
  case ADDIC:
  case SUBFE:
  case ADDE:
  case ADDZE:
  case ADDC:
  case ADDME:
    s.cls = OC_ALU;
    if (m.op == SUBFE || m.op == ADDE || m.op == ADDZE || m.op == ADDME)
      s.uses.push(CA);
    s.defs.push(CA);
    break;
  // the algebraic shifts set CA
  case SRAD:
  case SRADI:
  case SRAW:
  case SRAWI:
    s.cls = OC_SHIFT;
    s.defs.push(CA);
    break;
  case SLD:
  case SRD:
  case SLDI:
  case SRDI:
  case SLW:
  case SRW:
  case SLWI:
  case SRWI:
  case ROTLW:
  case ROTLD:
  case ROTLWI:
  case ROTLDI:
  case RLWIMI:
  case RLDIMI:
    s.cls = OC_SHIFT;
    break;
  case MULLI: s.cls = OC_MULI; break;
  case MULLW:
  case MULHWU: s.cls = OC_MUL; break;
  case MULLD:
  case MULHDU: s.cls = OC_MUL64; break;
  case DIVW:
  case DIVWU:
  case MODSW:
  case MODUW: s.cls = OC_DIV; break;
  case DIVD:
  case DIVDU:
  case MODSD:
  case MODUD: s.cls = OC_DIV64; break;
  case LBZ: mem(OC_LOAD, false, 1); break;
  case LHZ:
  case LHA:
  case LHBRX: mem(OC_LOAD, false, 2); break;
  case LWZ:
  case LWA:
  case LWBRX: mem(OC_LOAD, false, 4); break;
  case LD:
  case LDBRX: mem(OC_LOAD, false, 8); break;
  case STB: mem(OC_STORE, true, 1); break;
  case STH:
  case STHBRX: mem(OC_STORE, true, 2); break;
  case STW:
  case STWBRX:
  case STFS: mem(OC_STORE, true, 4); break;
  case STD:
  case STDBRX:
  case STFD: mem(OC_STORE, true, 8); break;
  case LFS: mem(OC_FLOAD, false, 4); break;
  case LFD: mem(OC_FLOAD, false, 8); break;
  // lvx and stvx ignore the low address bits: their bytes are unknown
  case LXVW4X:
  case LXVD2X:
  case LXV: mem(OC_FLOAD, false, 16); break;
  case LVX: mem(OC_FLOAD, false, 0); break;
  case STXVW4X:
  case STXVD2X:
  case STXV: mem(OC_STORE, true, 16); break;
  case STVX:
  case STVEWX: mem(OC_STORE, true, 0); break;
  case FADD:
  case FSUB:
  case FNEG:
  case FABS:
  case FRSP:
  case FCFID:
  case FCTIDZ:
  case FCTIWZ:
  case P_FMV:
    s.cls = OC_FADD;
    break;
  case FCMPU:
    s.cls = OC_FADD;
    s.defs.push(CR0);
    break;
  case FMUL:
  case FMADD: s.cls = OC_FMUL; break;
  case FRI: s.cls = OC_FADD; break;
  case FDIV:
  case FSQRT:
  case XVDIVSP:
  case XVDIVDP:
  case XVSQRTSP:
  case XVSQRTDP: s.cls = OC_FDIV; break;
  case MTVSRD:
  case MFVSRD:
  case MTVSRWZ:
  case XVNEGSP:
  case XVNEGDP:
  case XVABSSP:
  case XVABSDP:
  case XSCVDPSPN:
  case XSCVSPDPN:
  case XXSPLTW:
  case XXSPLTIB:
  case XXPERMDI:
  case VSPLTISB:
  case VSPLTISH:
  case VSPLTISW:
  case VSPLTB:
  case VSPLTH:
  case VSPLTW:
    s.cls = OC_VALU;
    break;
  case VMULUWM:
  case VMULOUH:
  case VMULOSH:
  case VMSUMUHM:
  case VMLADDUHM: s.cls = OC_VMUL; break;
  case VPERM:
  case VSEL:
  case LVSL:
  case LVSR: s.cls = OC_VALU; break;
  case XVADDSP:
  case XVSUBSP:
  case XVMULSP:
  case XVADDDP:
  case XVSUBDP:
  case XVMULDP:
  case VADDFP:
  case VSUBFP:
  case VMADDFP:
  case XVMADDA:
    s.cls = OC_VFP;
    break;
  default:
    if (m.op >= VADDUBM && m.op <= VUPKLSW)
      s.cls = OC_VALU;
    if (m.op >= VCMPEQUB && m.op <= VCMPGTUD && m.aux)
      s.defs.push(CR0);
    break;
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
  const u16 cmpOp = w32 ? CMPWI : CMPDI;
  Vec<u32> uses, defs;
  SchedInfo si;
  auto hasRes = [](const Vec<u32>& v, u32 r) {
    for (u32 x : v)
      if (x == r)
        return true;
    return false;
  };
  auto isBranchOrCall = [](u16 op) {
    return op == P_CALL || op == P_CALLR || op == SC || op == P_TAIL || op == P_RET || op == P_J || op == BC ||
           op == P_JR;
  };
  for (MBlock& mb : f.blocks) {
    Vec<u8> kill;
    kill.resize(mb.insts.n);
    kill.fill(0);
    bool any = false;
    for (u32 k = 0; k < mb.insts.n; k++) {
      MInst& m = mb.insts[k];
      if (m.op != cmpOp || m.imm != 0 || (m.flags & MF_DBG))
        continue;
      for (u32 j = k; j-- > 0;) {
        MInst& p = mb.insts[j];
        if (kill[j] || (p.flags & MF_DBG))
          continue;
        if (isBranchOrCall(p.op))
          break;
        si = SchedInfo{};
        schedInfo(p, si);
        if (hasRes(si.uses, CR0))
          break;
        if (p.op == ANDI && p.nd == 1 && p.r[0] == m.r[0] && !(p.flags & MF_FRAME)) {
          kill[k] = 1;
          any = true;
          break;
        }
        if (hasRes(si.defs, CR0))
          break;
        if (p.nd == 1 && p.r[0] == m.r[0] && !(p.flags & MF_FRAME)) {
          if (ppcRecordable(p.op)) {
            p.aux |= 1;
            kill[k] = 1;
            any = true;
            break;
          }
          if (p.op == ADDI && p.r[1] != R0 && fits16(p.imm)) {
            bool caDead = true;
            for (u32 t = j + 1; t < mb.insts.n; t++) {
              const MInst& u = mb.insts[t];
              if (kill[t] || (u.flags & MF_DBG))
                continue;
              si = SchedInfo{};
              schedInfo(u, si);
              if (hasRes(si.uses, CA)) {
                caDead = false;
                break;
              }
              if (hasRes(si.defs, CA))
                break;
            }
            if (caDead) {
              p.op = ADDIC;
              p.aux |= 1;
              kill[k] = 1;
              any = true;
              break;
            }
          }
        }
        uses.clear();
        defs.clear();
        bool clob = false;
        operands(p, uses, defs, clob);
        bool hit = clob;
        for (u32 d : defs)
          if (d == m.r[0])
            hit = true;
        if (hit)
          break;
      }
    }
    if (any) {
      u32 w = 0;
      for (u32 k = 0; k < mb.insts.n; k++)
        if (!kill[k])
          mb.insts[w++] = mb.insts[k];
      mb.insts.n = w;
    }
  }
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
  static const struct {
    const char* name;
    u32 ext;
  } exts[] = {{"altivec", EXT_ALTIVEC}, {"vsx", EXT_VSX | EXT_ALTIVEC}, {"isel", EXT_ISEL}, {"fpcvt", EXT_FPCVT}, {"ldbrx", EXT_LDBRX}, {"fsqrt", EXT_FSQRT}, {"fprnd", EXT_FPRND}, {"isa3", EXT_ISA3}};
  // dcbt, dcbtst (all PowerPC) for the -O3 prefetching
  if (name == "all" || name == "prefetch")
    features |= FT_PREFETCH;
  if (name == "prefetch")
    return true;
  u32 e = 0;
  for (auto& x : exts)
    if ((name == "all" || name == x.name) && (!w32 || x.ext == EXT_ALTIVEC))
      e |= x.ext;
  if (!e)
    return false;
  ext |= e;
  features |= (ext & EXT_ISEL ? (u32)FT_SELECT : 0u) | (ext & EXT_FSQRT ? (u32)FT_FSQRT : 0u) |
              (ext & EXT_VSX ? (u32)FT_FMOVE : 0u) | (ext & EXT_FPRND ? (u32)FT_FROUND : 0u) |
              (ext & EXT_FPCVT ? (u64)FT_POPCNT : 0ull) | (ext & EXT_ISA3 ? (u64)FT_REM : 0ull);
  if (!(ext & EXT_ALTIVEC))
    return true;
  features |= FT_VEC;
  vec = VecUnit();
  vec.bytes = 16;
  // AltiVec and VSX: 28 of v2..v31 (v20..v31 saved by the callees)
  vec.regs = 28;
  if (ext & EXT_VSX) {
    for (u32 k = 0; k < 4; k++)
      vec.caps[k] = VC_INT | VC_ROT | VC_CMP | VC_LT | VC_SMIN | VC_UMIN | (k < 3 ? (u32)VC_USAT : 0u) | (k == 1 || k == 2 ? (u32)VC_MUL : 0u) | (k ? (u32)VC_WIDEN : 0u);
    vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_FMA;
    // vperm of 16 bytes, misaligned loads (lxvd2x) of the blocks
    vec.perm = 16;
    vec.permPart = vec.unpack = vec.earlyUnroll = vec.slp = true;
    return true;
  }
  vec.align = 16;
  vec.realign = vec.unpack = true;
  for (u32 k = 0; k < 3; k++)
    vec.caps[k] = VC_INT | VC_ROT | VC_CMP | VC_LT | VC_USAT | VC_SMIN | VC_UMIN | (k ? (u32)(VC_MUL | VC_WIDEN) : 0u) | (k < 2 ? (u32)VC_NARROW : 0u);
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
  if (w32) {
    finalize32(f);
    return;
  }
  i64 off = 32 + alignUp(f.outArgs, 8);
  for (MSlot& s : f.slots) {
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
  }
  off = alignUp(off, 8);
  // the callee saved f31 doubles as spill scratch
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts)
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        if (m.r[j] == F31)
          f.usedRegs.set(F31);
  Vec<std::pair<u32, i64>> saved;
  for (u32 r = 0; r < NPHYS; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      u32 sz = ri.cls[r] == RC_VEC ? 16 : 8;
      off = alignUp(off, sz);
      saved.push(std::make_pair(r, off));
      off += sz;
    }
  bool leaf = !f.hasCalls && !f.slots.n && !saved.n;
  i64 F = leaf ? 0 : alignUp(off, 16);
  if (F > INT32_MAX - 0x10000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F) {
    RegSet regs;
    regs.set(R1);
    for (auto& s : saved)
      regs.set(s.first);
    frameNeed(f, *this, regs, need);
  }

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
  if (!F)
    return;
  Vec<MInst> pro;
  if (f.hasCalls) {
    MInst mf = mP(MFLR);
    mf.nd = 1;
    mf.r[0] = R0;
    pro.push(mf);
    // the LR save word is in the caller's frame, above the CFA
    pro.push(cfiSave(mS(STD, R1, R0, 16), LR_DWARF, 16));
  }
  pro.push(cfiDef(mS(STDU, R1, R1, -F), F));
  for (auto& s : saved)
    saveReg(pro, s.first, s.second, F, false);
  insertFrame(f, pro, P_RET, P_TAIL, need, [&](Vec<MInst>& epi) {
    for (auto& s : saved)
      saveReg(epi, s.first, s.second, F, true);
    epi.push(cfiDef(mI(ADDI, R1, R1, F), 0));
    if (f.hasCalls) {
      epi.push(mI(LD, R0, R1, 16));
      MInst mt = mP(MTLR);
      mt.nu = 1;
      mt.r[0] = R0;
      epi.push(cfiRestore(mt, LR_DWARF));
    }
  });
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
void PPC::finalize32(MFunc& f) {
  i64 off = 8 + alignUp(f.outArgs, 8);
  for (MSlot& s : f.slots) {
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
  }
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts)
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        if (m.r[j] == F31)
          f.usedRegs.set(F31);
  Vec<std::pair<u32, i64>> saved;
  for (u32 r = 0; r < NPHYS; r++) {
    if (!ri.calleeSaved.has(r) || !f.usedRegs.has(r))
      continue;
    u32 sz = ri.cls[r] == RC_VEC ? 16 : ri.cls[r] == RC_FP ? 8
                                                           : 4;
    off = alignUp(off, sz);
    saved.push(std::make_pair(r, off));
    off += sz;
  }
  bool leaf = !f.hasCalls && !f.slots.n && !saved.n;
  i64 F = leaf ? 0 : alignUp(off, 16);
  if (F > INT32_MAX - 0x10000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F) {
    RegSet regs;
    regs.set(R1);
    for (auto& s : saved)
      regs.set(s.first);
    frameNeed(f, *this, regs, need);
  }

  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_FRAME)
        m.imm += f.slots[m.sym].offset;
      else if (m.flags & MF_INARG)
        m.imm += F;
      m.flags &= MF_HERE | MF_DBG;
    }
  if (!F)
    return;
  Vec<MInst> pro;
  if (f.hasCalls) {
    MInst mf = mP(MFLR);
    mf.nd = 1;
    mf.r[0] = R0;
    pro.push(mf);
    pro.push(cfiSave(mS(STW, R1, R0, 4), LR_DWARF, 4));
  }
  pro.push(cfiDef(mS(STWU, R1, R1, -F), F));
  for (auto& s : saved)
    saveReg(pro, s.first, s.second, F, false);
  insertFrame(f, pro, P_RET, P_TAIL, need, [&](Vec<MInst>& epi) {
    for (auto& s : saved)
      saveReg(epi, s.first, s.second, F, true);
    epi.push(cfiDef(mI(ADDI, R1, R1, F), 0));
    if (f.hasCalls) {
      epi.push(mI(LWZ, R0, R1, 4));
      MInst mt = mP(MTLR);
      mt.nu = 1;
      mt.r[0] = R0;
      epi.push(cfiRestore(mt, LR_DWARF));
    }
  });
}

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
  void loadR0(i64 v) {
    b32(dform(15, R0, 0, v >> 16));
    b32(dform(24, R0, R0, v & 0xffff));
  }

  // BO 12/4: cr0 bit set/clear; 16/18: ctr - 1 nonzero/zero (bdnz, bdz)
  void bc(u32 imm, i64 d) {
    u32 bo = imm & 0x40 ? (imm & 0x10 ? 16 : 18) : imm & 0x10 ? 12
                                                              : 4;
    b32(16u << 26 | bo << 21 | (imm & 0x40 ? 0 : crBit(imm)) << 16 | ((u32)d & 0xfffc));
  }

  // D or DS form, indexed through r0 for large or misaligned offsets
  // the index register of the access being encoded, NONE without
  static const u32 NONE = ~0u;
  u32 xreg = NONE;
  const MInst* cur = nullptr;
  void mem(u32 dop, bool ds, u32 dsxo, u32 xxo, u32 rt, u32 ra, i64 d) {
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
    switch (m.op) {
    case ADD: b32(xform(d, a, b, 266) | rc); break;
    case SUBF: b32(xform(d, a, b, 40) | rc); break;
    case MULLD: b32(xform(d, a, b, 233) | rc); break;
    case DIVD: b32(xform(d, a, b, 489)); break;
    case DIVDU: b32(xform(d, a, b, 457)); break;
    case MODSD: b32(xform(d, a, b, 777)); break;
    case MODUD: b32(xform(d, a, b, 265)); break;
    // logical forms take the destination in the RA field
    case AND: b32(xform(a, d, b, 28) | rc); break;
    case OR: b32(xform(a, d, b, 444) | rc); break;
    case XOR: b32(xform(a, d, b, 316) | rc); break;
    case NOR: b32(xform(a, d, b, 124) | rc); break;
    case ANDC: b32(xform(a, d, b, 60) | rc); break;
    case ORC: b32(xform(a, d, b, 412) | rc); break;
    case EQV: b32(xform(a, d, b, 284) | rc); break;
    case NAND: b32(xform(a, d, b, 476) | rc); break;
    case SLD: b32(xform(a, d, b, 27) | rc); break;
    case SRD: b32(xform(a, d, b, 539) | rc); break;
    case SRAD: b32(xform(a, d, b, 794) | rc); break;
    case NEG: b32(xform(d, a, 0, 104) | rc); break;
    case CNTLZW: b32(xform(a, d, 0, 26) | rc); break;
    case CNTLZD: b32(xform(a, d, 0, 58) | rc); break;
    case POPCNTW: b32(xform(a, d, 0, 378)); break;
    case POPCNTD: b32(xform(a, d, 0, 506)); break;
    case SUBFC: b32(xform(d, a, b, 8) | rc); break;
    case SUBFE: b32(xform(d, a, b, 136) | rc); break;
    case ADDE: b32(xform(d, a, b, 138) | rc); break;
    case ADDZE: b32(xform(d, a, 0, 202) | rc); break;
    case ADDC: b32(xform(d, a, b, 10) | rc); break;
    case ADDME: b32(xform(d, a, 0, 234) | rc); break;
    case ADDIC: b32(dform(rc ? 13 : 12, d, a, m.imm)); break;
    case XORI: b32(dform(26, a, d, m.imm)); break;
    // TH (CT on Book E) 0: into the L1 cache; RA 0 reads as zero
    case DCBT: b32(31u << 26 | (m.index ? d : 0) << 16 | (m.index ? m.r[m.index] : d) << 11 | (m.aux ? 246u : 278u) << 1); break;
    case EXTSB: b32(xform(a, d, 0, 954) | rc); break;
    case EXTSH: b32(xform(a, d, 0, 922) | rc); break;
    case EXTSW: b32(xform(a, d, 0, 986) | rc); break;
    case ADDI:
      if (fits16(m.imm))
        b32(dform(14, d, a, m.imm));
      else {
        loadR0(m.imm);
        b32(xform(d, a, R0, 266));
      }
      break;
    case ADDIS: b32(dform(15, d, a, m.imm)); break;
    case ANDI: b32(dform(28, a, d, m.imm)); break;
    case ORI: b32(dform(24, a, d, m.imm)); break;
    case ORIS: b32(dform(25, a, d, m.imm)); break;
    case LI: b32(dform(14, d, 0, m.imm)); break;
    case LIS: b32(dform(15, d, 0, m.imm)); break;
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
    case CMPDI: b32(dform(11, 1, d, m.imm)); break;
    case CMPLDI: b32(dform(10, 1, d, m.imm)); break;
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
    case LBZ: mem(34, false, 0, 87, d, a, m.imm); break;
    case LHZ: mem(40, false, 0, 279, d, a, m.imm); break;
    case LHA: mem(42, false, 0, 343, d, a, m.imm); break;
    case LWZ: mem(32, false, 0, 23, d, a, m.imm); break;
    case LWA: mem(58, true, 2, 341, d, a, m.imm); break;
    case LD: mem(58, true, 0, 21, d, a, m.imm); break;
    case STB: mem(38, false, 0, 215, a, d, m.imm); break;
    case STH: mem(44, false, 0, 407, a, d, m.imm); break;
    case STW: mem(36, false, 0, 151, a, d, m.imm); break;
    case STD: mem(62, true, 0, 149, a, d, m.imm); break;
    case STDU: mem(62, true, 1, 181, a, d, m.imm); break;
    // FPRs at 64..95, register fields take the low 5 bits
    case LFS: mem(48, false, 0, 535, d & 31, a, m.imm); break;
    case LFD: mem(50, false, 0, 599, d & 31, a, m.imm); break;
    case STFS: mem(52, false, 0, 663, a & 31, d, m.imm); break;
    case STFD: mem(54, false, 0, 727, a & 31, d, m.imm); break;
    case FADD:
    case FSUB:
    case FDIV: {
      static const u32 xo[] = {21, 20, 0, 18};
      b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | xo[m.op - FADD] << 1);
      break;
    }
    case FMUL: b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 6 | 25u << 1); break;
    case FNEG: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | 40u << 1); break;
    case FSQRT: b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 11 | 22u << 1); break;
    case FABS: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | 264u << 1); break;
    case FRI: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | (392u + 32u * (u32)m.imm) << 1); break;
    // frD = frA * frC + frB
    case FMADD:
      b32((m.imm ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 16 | (m.r[3] & 31) << 11 | (b & 31) << 6 | (29u - m.aux) << 1);
      break;
    case FRSP: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | 12u << 1); break;
    case FCMPU: b32(63u << 26 | (d & 31) << 16 | (a & 31) << 11); break;  // cr0
    case FCFID: b32((m.imm & 1 ? 59u : 63u) << 26 | (d & 31) << 21 | (a & 31) << 11 | (m.imm & 2 ? 974u : 846u) << 1); break;
    case FCTIDZ: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | (m.imm & 2 ? 943u : 815u) << 1); break;
    case MTVSRD: {
      u32 t = vsr(d);
      b32(31u << 26 | (t & 31) << 21 | a << 16 | 179u << 1 | t >> 5);
      break;
    }
    case MFVSRD: b32(31u << 26 | (a & 31) << 21 | d << 16 | 51u << 1 | vsr(a) >> 5); break;
    case P_FMV: b32(63u << 26 | (d & 31) << 21 | (a & 31) << 11 | 72u << 1); break;
    case MULLW: b32(xform(d, a, b, 235) | rc); break;
    case MULLI: b32(dform(7, d, a, m.imm)); break;
    case DIVW: b32(xform(d, a, b, 491)); break;
    case DIVWU: b32(xform(d, a, b, 459)); break;
    case MODSW: b32(xform(d, a, b, 779)); break;
    case MODUW: b32(xform(d, a, b, 267)); break;
    case MULHWU: b32(xform(d, a, b, 11) | rc); break;
    case MULHDU: b32(xform(d, a, b, 9) | rc); break;
    case SLW: b32(xform(a, d, b, 24) | rc); break;
    case SRW: b32(xform(a, d, b, 536) | rc); break;
    case SRAW: b32(xform(a, d, b, 792) | rc); break;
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
    // VMX: VX-form 4 | d | a | b | xo on v registers
    case VADDUBM:
    case VADDUHM:
    case VADDUWM:
    case VADDUDM:
    case VSUBUBM:
    case VSUBUHM:
    case VSUBUWM:
    case VSUBUDM:
    case VAND:
    case VOR:
    case VXOR:
    case VNOR:
    case VMULUWM:
    case VSLB:
    case VSLH:
    case VSLW:
    case VSLD:
    case VSRB:
    case VSRH:
    case VSRW:
    case VSRD:
    case VSRAB:
    case VSRAH:
    case VSRAW:
    case VSRAD:
    case VRLB:
    case VRLH:
    case VRLW:
    case VRLD:
    case VMRGHB:
    case VMRGHH:
    case VMRGHW:
    case VMRGLB:
    case VMRGLH:
    case VMRGLW:
    case VPKUHUM:
    case VPKUWUM:
    case VPKUDUM:
    case VMULOUH:
    case VMULOSH:
    case VADDUBS:
    case VADDUHS:
    case VADDUWS:
    case VMINSB:
    case VMINSH:
    case VMINSW:
    case VMINSD:
    case VMAXSB:
    case VMAXSH:
    case VMAXSW:
    case VMAXSD:
    case VMINUB:
    case VMINUH:
    case VMINUW:
    case VMINUD:
    case VMAXUB:
    case VMAXUH:
    case VMAXUW:
    case VMAXUD:
    case VBPERMQ: {
      static const u16 xo[] = {0, 64, 128, 192, 1024, 1088, 1152, 1216, 1028, 1156, 1220, 1284, 137, 260, 324,
                               388, 1476, 516, 580, 644, 1732, 772, 836, 900, 964, 4, 68, 132, 196, 12, 76,
                               140, 268, 332, 396, 14, 78, 1102, 72, 328, 512, 576, 640,
                               770, 834, 898, 962, 258, 322, 386, 450, 514, 578, 642, 706, 2, 66, 130, 194};
      b32(4u << 26 | (d & 31) << 21 | (a & 31) << 16 | (b & 31) << 11 | (m.op == VBPERMQ ? 1356u : xo[m.op - VADDUBM]));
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

const char* PPC::opName(u16 op) { return names[op]; }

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
