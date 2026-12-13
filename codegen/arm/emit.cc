// rivr - AArch64 frame layout, branch relaxation and binary encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "arm.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace arm {

static const char* names[] = {
    "add",
    "sub",
    "and",
    "orr",
    "eor",
    "orn",
    "bic",
    "eon",
    "mul",
    "sdiv",
    "udiv",
    "lslv",
    "lsrv",
    "asrv",
    "rorv",
    "rorvw",
    "umulh",
    "smulh",
    "addi",
    "subi",
    "andi",
    "orri",
    "eori",
    "ubfm",
    "sbfm",
    "bfm",
    "extr",
    "rev",
    "revw",
    "rev16w",
    "rbit",
    "clz",
    "crc32",
    "addlsl",
    "madd",
    "msub",
    "movz",
    "movn",
    "movk",
    "cmp",
    "cmpi",
    "cset",
    "csel",
    "ldrb",
    "ldrh",
    "ldrw",
    "ldrx",
    "ldrsb",
    "ldrsh",
    "ldrsw",
    "strb",
    "strh",
    "strw",
    "strx",
    "ldrs",
    "ldrd",
    "strs",
    "strd",
    "ldrq",
    "strq",
    "ldrhf",
    "strhf",
    "ldpw",
    "ldpx",
    "ldps",
    "ldpd",
    "ldpq",
    "stpw",
    "stpx",
    "stps",
    "stpd",
    "stpq",
    "fadd",
    "fsub",
    "fmul",
    "fdiv",
    "fneg",
    "fsqrt",
    "fabs",
    "frint",
    "fcsel",
    "fmadd",
    "fcmp",
    "fcvt",
    "scvtf",
    "ucvtf",
    "fcvtzs",
    "fcvtzu",
    "fmov.fx",
    "fmov.xf",
    "b.cc",
    "cbnz",
    "cbz",
    "svc",
    "add.v",
    "sub.v",
    "mul.v",
    "and.v",
    "orr.v",
    "eor.v",
    "fadd.v",
    "fsub.v",
    "fmul.v",
    "fdiv.v",
    "fmax.v",
    "fmin.v",
    "faddp.v",
    "fcmeq.v",
    "fcmgt.v",
    "fcmge.v",
    "uqadd.v",
    "abs.v",
    "smin.v",
    "smax.v",
    "umin.v",
    "umax.v",
    "not.v",
    "neg.v",
    "fneg.v",
    "fabs.v",
    "fsqrt.v",
    "fcvtzs.v",
    "shl.v",
    "ushr.v",
    "sshr.v",
    "sri.v",
    "dup.v",
    "dup.ve",
    "zip1.v",
    "rev64.v",
    "ext.v",
    "cmeq.v",
    "uminv.v",
    "umaxv.v",
    "shrn.v",
    "mla.v",
    "mull.v",
    "mlal.v",
    "addl.v",
    "addw.v",
    "uqxtn.v",
    "cnt.8b",
    "addv.v",
    "uaddlv.v",
    "addp.d",
    "umov",
    "pmull",
    "bsl.v",
    "whilelt",
    "ptrue",
    "cntp",
    "cnt.v",
    "ld1",
    "st1",
    "ldr.z",
    "str.z",
    "addvl",
    "add.z",
    "sub.z",
    "and.z",
    "orr.z",
    "eor.z",
    "fadd.z",
    "fsub.z",
    "fmul.z",
    "uqadd.z",
    "abs.z",
    "smin.z",
    "smax.z",
    "umin.z",
    "umax.z",
    "not.z",
    "neg.z",
    "fneg.z",
    "fabs.z",
    "mul.z",
    "fdiv.z",
    "movprfx",
    "lsl.z",
    "lsr.z",
    "asr.z",
    "dup.z",
    "dup.ze",
    "cmpeq.z",
    "all.z",
    "first.z",
    "loaded.z",
    "rdffr",
    "test.z",
    "firstc.z",
    "setffr",
    "ldff1",
    "sri.z",
    "xar.z",
    "ldr.n",
    "str.n",
    "xtl.v",
    "xtn.v",
    "fcvtl.v",
    "fcvtn.v",
    "cmgt.v",
    "cmpgt.z",
    "red.z",
    "faddv.z",
    "index.z",
    "ldseg.v",
    "stseg.v",
    "ldsegl.v",
    "stsegl.v",
    "ldseg.z",
    "stseg.z",
    "unpk.z",
    "uzp1.z",
    "fmla.v",
    "fmlal.v",
    "fmla.z",
    "tsti",
    "tst",
    "csinc",
    "csinv",
    "csneg",
    "sbc",
    "tbz",
    "tbnz",
    "fmovi",
    "adr",
    "br",
    "prfm",
    "mops.cpy",
    "mops.set",
    "blr",
    "laf",
    "mov",
    "la",
    "adrp",
    "b",
    "bl",
    "ret",
    "entry",
    "fmov",
    "tail",
};
static_assert(countof(names) == OP_COUNT, "a name per operation");

// R-form base opcodes, rd || rm << 16
static const u32 rOps[] = {
    0x8B000000,
    0xCB000000,
    0x8A000000,
    0xAA000000,
    0xCA000000,
    0xAA200000,
    0x8A200000,
    0xCA200000,
    0x9B007C00,
    0x9AC00C00,
    0x9AC00800,
    0x9AC02000,
    0x9AC02400,
    0x9AC02800,
    0x9AC02C00,
    0x1AC02C00,
};

// load/store: unsigned scaled immediate opcode and access size
static const struct {
  u32 op, size;
} lsOps[] = {
    {0x39400000, 1},
    {0x79400000, 2},
    {0xB9400000, 4},
    {0xF9400000, 8},
    {0x39800000, 1},
    {0x79800000, 2},
    {0xB9800000, 4},
    {0x39000000, 1},
    {0x79000000, 2},
    {0xB9000000, 4},
    {0xF9000000, 8},
    {0xBD400000, 4},
    {0xFD400000, 8},
    {0xBD000000, 4},
    {0xFD000000, 8},
    {0x3DC00000, 16},
    {0x3D800000, 16},
    {0x7D400000, 2},
    {0x7D000000, 2},
};

// 5-bit register field: XZR and SP are 31, v0..v31 live at 64..95
static u32 E(u32 r) { return r == XZR ? 31 : r & 31; }
static bool isStore(u16 op) {
  return (op >= STRB && op <= STRX) || op == STRS || op == STRD || op == STRQ || (op >= STPW && op <= STPQ) || op == STRHF;
}

ARM::ARM(bool macos, bool krnl) {
  this->krnl = krnl;
  name = macos ? "arm64-macos" : krnl ? "arm64-krnl"
                                      : "arm64";
  macho = macos;
  if (macos)
    symPrefix = "_";
  dwarfSP = 31;
  dwarfRA = 30;
  elfMachine = 183;  // EM_AARCH64
  abiExt = ABI_EXT_NONE;
  cc = CC_AAPCS64;
  shAdd = ~1ull;  // add with a shifted register
  features = FT_MUL | FT_DIV | FT_ROT32 | FT_ROT64 | FT_BSWAP | FT_MISALIGNED | FT_VEC | FT_SELECT | FT_FSQRT | FT_FMA | FT_FMOVE | FT_FROUND |
             FT_FMINMAX | FT_CMP32 | FT_DIV32 | FT_FDIV | FT_INDEXED | FT_F16CVT | FT_BITREV | FT_CTZ | FT_POPCNT | FT_ABS | FT_MULHS | FT_FSELECT;
  // [xn, xm{, lsl #log2(size)}], ldur from -256, ldr up to 4095 (scaled)
  addr.index(1, true);
  addr.dispLo = -256;
  addr.dispHi = 4095;
  // post- and pre-index by 9 bits
  addr.post = addr.pre = 0xff;
  addr.updLo = -256;
  addr.updHi = 255;
  // NEON, 128 bits: no 64-bit multiplication; rotates as shl and sri
  vec.bytes = 16;
  vec.reverse = true;
  // the register file, as x86's (spill scratch, ld4/st4's v28-v31 outside them)
  vec.regs = 32;
  vec.seg = 4;  // ld2-ld4, st2-st4 into v28-v31
  vec.splatLocal = true;
  vec.unpack = true;
  vec.slp = true;
  vec.earlyUnroll = true;
  for (u32 k = 0; k < 4; k++)
    vec.caps[k] = VC_INT | VC_ROT | VC_CMP | (k < 3 ? (u32)(VC_MUL | VC_SMIN | VC_UMIN) : 0u) | VC_LT | VC_USAT | VC_ABS | VC_RED | (k ? (u32)VC_WIDEN : 0u);
  vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_FMA | VC_FMIN | VC_RED | VC_LOGIC | VC_CMP | VC_LT;
  vec.caps[4] |= VC_FTOI;
  vec.caps[1] |= VC_EXTRACT;
  vec.caps[4] |= VC_HALF;  // fcvtl, fcvtn (ARMv8.0)
  elfAbs32 = 258;          // R_AARCH64_ABS32
  elfAbsWord = 257;        // R_AARCH64_ABS64
  elfRelative = 1027;      // R_AARCH64_RELATIVE
  pageSize = krnl ? 4096 : macos ? 0x4000
                                 : 0x10000;
  prefetchAhead = 256;
  prefetchLine = 64;
  baseAddr = krnl ? 0x1000000000ull : macos ? 0x100000000ull
                                            : 0x400000ull;
  static constexpr u8 order[] = {9, 10, 11, 12, 13, 14, 8, 7, 6, 5, 4, 3, 2, 1, 0,
                                 19, 20, 21, 22, 23, 24, 25, 26, 27, 28};
  initRegs(RC_INT, order, countof(order), 0, X16, X17, 3);
  for (u32 r = 0; r <= 17; r++)
    ri.callerSaved.set(r);
  for (u32 r = 19; r <= 28; r++)
    ri.calleeSaved.set(r);
  // v16..v29 temporaries, v0..v7 arguments, d8..d15 callee saved
  static constexpr u8 forder[] = {16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
                                  7, 6, 5, 4, 3, 2, 1, 0, 8, 9, 10, 11, 12, 13, 14, 15};
  initRegs(RC_FP, forder, countof(forder), V0, V30, V31, 3);
  for (u32 r = 0; r < 32; r++) {
    ri.cls[V0 + r] = RC_FP;
    // AAPCS64 saves only d8-d15, the low halves of v8-v15
    if (r >= 8 && r <= 15) {
      ri.calleeSaved.set(V0 + r);
      ri.vecClobbered.set(V0 + r);
    } else
      ri.callerSaved.set(V0 + r);
  }
  // NEON vectors spill through the floats' pair too
  ri.scratch[RC_VEC][0] = V30;
  ri.scratch[RC_VEC][1] = V31;
  ri.scratchFree[RC_VEC] = 3;
}

u32 ARM::poolEntry(IRModule& M, u64 bits, u32 size) {
  for (const PoolEntry& p : pool)
    if (p.bits == bits && M.globals[p.sym].data.n == size)
      return p.sym;
  Global& g = M.globals.add();
  char nm[32];
  snprintf(nm, sizeof nm, ".Lfp%u", M.globals.n - 1);
  g.name = strtab.intern(nm);
  g.align = size;
  for (u32 k = 0; k < size; k++)
    g.data.push((u8)(bits >> (8 * k)));
  pool.push(PoolEntry{bits, M.globals.n - 1});
  return M.globals.n - 1;
}

void ARM::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  // aux: bits 0-7 for x0-x7, bits 8-15 for v0-v7, bit 16 for x8
  static constexpr u8 regs[] = {X0, X0 + 1, X0 + 2, X0 + 3, X0 + 4, X0 + 5, X0 + 6, X0 + 7,
                                V0, V0 + 1, V0 + 2, V0 + 3, V0 + 4, V0 + 5, V0 + 6, V0 + 7, X8};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0xffffu};
  if (stdOperands(m, co, uses, defs, clobber))
    return;
  switch (m.op) {
  // structures in v28..: loads define them (lane loads keep the other lanes), stores read them
  case VLDSEG:
  case ZLDSEG:
  case VLDSEGL:
  case VSTSEG:
  case ZSTSEG:
  case VSTSEGL:
    for (u32 k = 0; k < (u32)m.imm; k++) {
      if (m.op == VLDSEG || m.op == ZLDSEG || m.op == VLDSEGL)
        defs.push(V0 + 28 + k);
      if (m.op != VLDSEG && m.op != ZLDSEG)
        uses.push(V0 + 28 + k);
    }
    break;
  case MOPSCOPY:
    uses.push(X0 + 9);
    uses.push(X0 + 10);
    uses.push(X0 + 11);
    defs.push(X0 + 9);
    defs.push(X0 + 10);
    defs.push(X0 + 11);
    break;
  case MOPSSET:
    uses.push(X0 + 9);
    uses.push(X0 + 10);
    uses.push(X0 + 11);
    defs.push(X0 + 9);
    defs.push(X0 + 11);
    break;
  case SVC:
    for (u32 k = 0; k < m.aux; k++)
      uses.push(X0 + k);
    uses.push(macho ? X16 : X8);
    defs.push(X0);
    break;
  default: break;
  }
}

// NZCV, the governing predicate p0, the scratch predicate p1 and the FFR
// as the scheduler's implicit resources; W forms (aux 1) of multiplies and
// divides are the word classes; branches, calls and svc are barriers
void ARM::schedInfo(const MInst& m, SchedInfo& s) {
  // RES0: FLAGS (1), RES0+1: P0 (2), RES0+2: P1 (4), RES0+3: FFR
  const u32 FLAGS = RES0, P0 = RES0 + 1, P1 = RES0 + 2, FFR = RES0 + 3;
  static constexpr SchedTable<OP_COUNT> tbl = {
      {LSLV, scOp(OC_ALU)},
      {LSRV, scOp(OC_ALU)},
      {ASRV, scOp(OC_ALU)},
      {RORV, scOp(OC_ALU)},
      {RORVW, scOp(OC_ALU)},
      {ORRI, scOp(OC_ALU)},
      {EORI, scOp(OC_ALU)},
      {UBFM, scOp(OC_ALU)},
      {SBFM, scOp(OC_ALU)},
      {EXTR, scOp(OC_ALU)},
      {REV, scOp(OC_ALU)},
      {REVW, scOp(OC_ALU)},
      {REV16W, scOp(OC_ALU)},
      {RBIT, scOp(OC_ALU)},
      {CLZ, scOp(OC_ALU)},
      {MOVZ, scOp(OC_ALU)},
      {MOVN, scOp(OC_ALU)},
      {MOVK, scOp(OC_ALU)},
      {CNTV, scOp(OC_ALU)},
      {ADDVL, scOp(OC_ALU)},
      {ADRB, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_ADRP, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {BFM, scOp(OC_SHIFT)},
      {UMULH, scOp(OC_MUL64)},
      {SMULH, scOp(OC_MUL64)},
      {CRC32, scOp(OC_MUL)},
      {CMP, scOp(OC_ALU, 0, 1)},
      {CMPI, scOp(OC_ALU, 0, 1)},
      {TST, scOp(OC_ALU, 0, 1)},
      {TSTI, scOp(OC_ALU, 0, 1)},
      {CSET, scOp(OC_ALU, 1, 0)},
      {CSEL, scOp(OC_ALU, 1, 0)},
      {CSINC, scOp(OC_ALU, 1, 0)},
      {CSINV, scOp(OC_ALU, 1, 0)},
      {CSNEG, scOp(OC_ALU, 1, 0)},
      {SBC, scOp(OC_ALU, 1, 0)},
      {BCC, scOp(OC_NONE, 1, 0)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FNEG, scOp(OC_FADD)},
      {FABS, scOp(OC_FADD)},
      {FRINT, scOp(OC_FADD)},
      {FCVT, scOp(OC_FADD)},
      {SCVTF, scOp(OC_FADD)},
      {UCVTF, scOp(OC_FADD)},
      {FCVTZS, scOp(OC_FADD)},
      {FCVTZU, scOp(OC_FADD)},
      {FMOV_FX, scOp(OC_FADD)},
      {FMOV_XF, scOp(OC_FADD)},
      {FMOVI, scOp(OC_FADD)},
      {P_FMV, scOp(OC_FADD)},
      {FCMP, scOp(OC_FADD, 0, 1)},
      {FCSEL, scOp(OC_FADD, 1, 0)},
      {FMUL, scOp(OC_FMUL)},
      {FMADD, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
      {VFDIV, scOp(OC_FDIV)},
      {VFSQRT, scOp(OC_FDIV)},
      {VADD, scOp(OC_VALU)},
      {VUQADD, scOp(OC_VALU)},
      {VABS, scOp(OC_VALU)},
      {VSMIN, scOp(OC_VALU)},
      {VSMAX, scOp(OC_VALU)},
      {VUMIN, scOp(OC_VALU)},
      {VUMAX, scOp(OC_VALU)},
      {VSUB, scOp(OC_VALU)},
      {VAND, scOp(OC_VALU)},
      {VORR, scOp(OC_VALU)},
      {VEOR, scOp(OC_VALU)},
      {VNOT, scOp(OC_VALU)},
      {VBSL, scOp(OC_VALU)},
      {VNEG, scOp(OC_VALU)},
      {VSHL, scOp(OC_VALU)},
      {VUSHR, scOp(OC_VALU)},
      {VSSHR, scOp(OC_VALU)},
      {VSRI, scOp(OC_VALU)},
      {VDUPR, scOp(OC_VALU)},
      {VDUPE, scOp(OC_VALU)},
      {VZIP1, scOp(OC_VALU)},
      {VREV64, scOp(OC_VALU)},
      {VEXT, scOp(OC_VALU)},
      {VCMEQ, scOp(OC_VALU)},
      {VCMGT, scOp(OC_VALU)},
      {VUMINV, scOp(OC_VALU)},
      {VUMAXV, scOp(OC_VALU)},
      {VSHRN, scOp(OC_VALU)},
      {VXTL, scOp(OC_VALU)},
      {VXTN, scOp(OC_VALU)},
      {VUQXTN, scOp(OC_VALU)},
      {VCNT, scOp(OC_VALU)},
      {VADDV, scOp(OC_VALU)},
      {VUADDLV, scOp(OC_VALU)},
      {VADDP, scOp(OC_VALU)},
      {VUMOV, scOp(OC_VALU)},
      {VADDL, scOp(OC_VALU)},
      {VADDW, scOp(OC_VALU)},
      {ZADD, scOp(OC_VALU)},
      {ZUQADD, scOp(OC_VALU)},
      {ZSUB, scOp(OC_VALU)},
      {ZAND, scOp(OC_VALU)},
      {ZORR, scOp(OC_VALU)},
      {ZEOR, scOp(OC_VALU)},
      {ZLSL, scOp(OC_VALU)},
      {ZLSR, scOp(OC_VALU)},
      {ZASR, scOp(OC_VALU)},
      {ZDUPR, scOp(OC_VALU)},
      {ZDUPE, scOp(OC_VALU)},
      {ZINDEX, scOp(OC_VALU)},
      {ZUNPK, scOp(OC_VALU)},
      {ZUZP1, scOp(OC_VALU)},
      {ZSRI, scOp(OC_VALU)},
      {VMUL, scOp(OC_VMUL)},
      {VMLA, scOp(OC_VMUL)},
      {VMULL, scOp(OC_VMUL)},
      {VPMULL, scOp(OC_VMUL)},
      {VMLAL, scOp(OC_VMUL)},
      {VFADD, scOp(OC_VFP)},
      {VFSUB, scOp(OC_VFP)},
      {VFMUL, scOp(OC_VFP)},
      {VFMAX, scOp(OC_VFP)},
      {VFMIN, scOp(OC_VFP)},
      {VFADDP, scOp(OC_VFP)},
      {VFCMEQ, scOp(OC_VFP)},
      {VFCMGT, scOp(OC_VFP)},
      {VFCMGE, scOp(OC_VFP)},
      {VFNEG, scOp(OC_VFP)},
      {VFABS, scOp(OC_VFP)},
      {VFMLA, scOp(OC_VFP)},
      {VFMLAL, scOp(OC_VFP)},
      {VFCVTZS, scOp(OC_VFP)},
      {VFCVTL, scOp(OC_VFP)},
      {VFCVTN, scOp(OC_VFP)},
      {ZFADD, scOp(OC_VFP)},
      {ZFSUB, scOp(OC_VFP)},
      {ZFMUL, scOp(OC_VFP)},
      {ZNOT, scOp(OC_VALU, 2, 0)},
      {ZNEG, scOp(OC_VALU, 2, 0)},
      {ZABS, scOp(OC_VALU, 2, 0)},
      {ZRED, scOp(OC_VALU, 2, 0)},
      {ZFNEG, scOp(OC_VFP, 2, 0)},
      {ZFABS, scOp(OC_VFP, 2, 0)},
      {ZFMLA, scOp(OC_VFP, 2, 0)},
      {ZFADDV, scOp(OC_VFP, 2, 0)},
      {CNTP, scOp(OC_ALU, 2, 0)},
      {PTRUE, scOp(OC_VALU, 0, 2)},
      {ZCMPEQ, scOp(OC_VALU, 2, 5)},
      {ZCMPGT, scOp(OC_VALU, 2, 5)},
      {ZALL, scOp(OC_VALU, 2, 5)},
      {ZFIRST, scOp(OC_VALU, 2, 5)},
      {ZTEST, scOp(OC_VALU, 2, 5)},
      {ZFIRSTC, scOp(OC_VALU, 2, 5)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  // update forms (aux 1, 2) read the base after the value (loads) or define it first (stores)
  auto mem = [&](u8 cls, bool st, u8 bytes, u32 upd = 0) {
    s.cls = cls;
    s.load = !st;
    s.store = st;
    i8 b = (i8)((st ? 0 : 1) + (upd ? 1 : 0));
    s.bytes = upd ? 0 : bytes;
    if (upd && !st) {
      s.defCls.push(OC_NONE);
      s.defCls.push(OC_ALU);
    }
    if (b < m.nd + m.nu) {
      s.base = b;
      s.addr = (u8)(1 << b | (m.index ? 1 << m.index : 0));
    }
  };
  switch (m.op) {
  case ADD:
  case SUB:
  case AND:
  case ORR:
  case EOR:
  case ORN:
  case BIC:
  case EON:
    s.cls = (m.imm >> 8) || (m.imm & 63) > 4 ? OC_SHIFT : OC_ALU;
    if (m.aux & 2)
      s.defs.push(FLAGS);
    break;
  case ADDI:
  case SUBI:
  case ANDI:
    s.cls = OC_ALU;
    if (m.aux & 2)
      s.defs.push(FLAGS);
    break;
  // an LSL of up to 4 is a simple ALU operation (the Cortex-A76 and later)
  case ADDLSL: s.cls = m.imm > 4 ? OC_SHIFT : OC_ALU; break;
  case MUL:
  case MADD:
  case MSUB: s.cls = m.aux ? OC_MUL : OC_MUL64; break;
  case SDIV:
  case UDIV: s.cls = m.aux ? OC_DIV : OC_DIV64; break;
  case LDRB:
  case LDRSB: mem(OC_LOAD, false, 1, m.aux & 3); break;
  case LDRH:
  case LDRSH: mem(OC_LOAD, false, 2, m.aux & 3); break;
  case LDRW:
  case LDRSW: mem(OC_LOAD, false, 4, m.aux & 3); break;
  case LDRX: mem(OC_LOAD, false, 8, m.aux & 3); break;
  case LDRHF: mem(OC_FLOAD, false, 2, m.aux & 3); break;
  case LDRS: mem(OC_FLOAD, false, 4, m.aux & 3); break;
  case LDRD: mem(OC_FLOAD, false, 8, m.aux & 3); break;
  case LDRQ: mem(OC_FLOAD, false, 16, m.aux & 3); break;
  case LDPW:
  case LDPX:
  case LDPS:
  case LDPD:
  case LDPQ: {
    static const u8 bytes[] = {8, 16, 8, 16, 32};
    s.cls = m.op <= LDPX ? OC_LOAD : OC_FLOAD;
    s.load = true;
    s.bytes = bytes[m.op - LDPW];
    s.base = 2;
    s.addr = 1 << 2;
    break;
  }
  case ZLDR: mem(OC_FLOAD, false, 0); break;
  case STRB: mem(OC_STORE, true, 1, m.aux & 3); break;
  case STRH:
  case STRHF: mem(OC_STORE, true, 2, m.aux & 3); break;
  case STRW:
  case STRS: mem(OC_STORE, true, 4, m.aux & 3); break;
  case STRX:
  case STRD: mem(OC_STORE, true, 8, m.aux & 3); break;
  case STRQ: mem(OC_STORE, true, 16, m.aux & 3); break;
  case STPW:
  case STPX:
  case STPS:
  case STPD:
  case STPQ: {
    static const u8 bytes[] = {8, 16, 8, 16, 32};
    s.cls = OC_STORE;
    s.store = true;
    s.bytes = bytes[m.op - STPW];
    s.base = 0;
    s.addr = 1;
    break;
  }
  case ZSTR: mem(OC_STORE, true, 0); break;
  case VLDN: mem(OC_FLOAD, false, (u8)m.aux); break;
  case VSTN: mem(OC_STORE, true, (u8)m.aux); break;
  // structures: [n] in r[0], the lane forms' post-incremented n after d
  case VLDSEG:
  case VSTSEG:
  case VLDSEGL:
  case VSTSEGL: {
    bool st = m.op == VSTSEG || m.op == VSTSEGL;
    s.cls = st ? OC_STORE : OC_FLOAD;
    s.load = !st;
    s.store = st;
    s.base = (i8)m.nd;
    s.addr = (u8)(1 << m.nd);
    break;
  }
  case ZLD1:
  case ZST1:
  case ZLDSEG:
  case ZSTSEG: {
    bool st = m.op == ZST1 || m.op == ZSTSEG, seg = m.op == ZLDSEG || m.op == ZSTSEG;
    mem(st ? OC_STORE : OC_FLOAD, st, 0);
    // structures: [n] in r[0], governed by p1 where aux says so
    if (seg) {
      s.base = 0;
      s.addr = (u8)(1 | (m.index ? 1 << m.index : 0));
    }
    s.uses.push(seg && m.aux >> 2 ? P1 : P0);
    break;
  }
  case ZLDFF1:
    mem(OC_FLOAD, false, 0);
    s.uses.push(P0);
    s.uses.push(FFR);
    s.defs.push(FFR);
    break;
  case PRFM:
    s.cls = OC_LOAD;
    s.addr = 1;
    break;
  case WHILELT:
    s.cls = OC_ALU;
    s.defs.push(m.aux ? P1 : P0);
    s.defs.push(FLAGS);
    break;
  case SETFFR:
    s.cls = OC_VALU;
    s.defs.push(FFR);
    break;
  case ZRDFFR:
    s.cls = OC_VALU;
    s.uses.push(P0);
    s.uses.push(FFR);
    s.defs.push(P0);
    break;
  case ZLOADED:
    s.cls = OC_VALU;
    s.uses.push(P0);
    s.uses.push(FFR);
    s.defs.push(P1);
    break;
  default: break;
  }
}

MInst ARM::spillLoad(u32 reg, u32 slot, u8 cls) {
  u16 op = cls == RC_VEC ? (ext & EXT_SVE ? ZLDR : LDRQ) : cls == RC_FP ? LDRD
                                                                        : LDRX;
  MInst m = mI(op, reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst ARM::spillStore(u32 reg, u32 slot, u8 cls) {
  u16 op = cls == RC_VEC ? (ext & EXT_SVE ? ZSTR : STRQ) : cls == RC_FP ? STRD
                                                                        : STRX;
  MInst m = mS(op, SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool ARM::reloadCopy(u32 d, u32 s, MInst& m) {
  if (m.op == LDRX) {
    if (ri.cls[d] != RC_INT || ri.cls[s] != RC_INT)
      return false;
    m = mMV(d, s);
    return true;
  }
  if (ri.cls[d] != RC_FP || ri.cls[s] != RC_FP)
    return false;
  if (m.op == LDRD) {
    m = mMV(d, s);
    m.op = P_FMV;
    return true;
  }
  if (m.op == LDRQ || m.op == ZLDR) {
    m = mR(m.op == ZLDR ? ZORR : VORR, d, s, s);
    return true;
  }
  return false;
}

bool ARM::fullCopy(const MInst& m) {
  return (m.op == VORR || m.op == ZORR) && m.r[1] == m.r[2];
}

MInst ARM::addIndex(u32 d, u32 base, u32 index, u32 shift) {
  MInst m = mR(ADDLSL, d, base, index);
  m.imm = shift;
  return m;
}

// SVE: scalable, partial vectors under the governing predicate p0, lane
// compares and first-faulting loads; SVE2 adds rotates (sri, xar)
bool ARM::enableExt(std::string_view name) {
  static const ExtEntry exts[] = {
      {"prefetch", 0, FT_PREFETCH},
      {"crc", 0, FT_CRC32 | FT_CRC32C},
      {"pmull", 0, FT_CLMUL},
      {"fp16", EXT_FP16, FT_F16},
      {"fhm", EXT_FHM, 0},
      {"mops", EXT_MOPS, FT_REP_MEM | FT_ERMS},
  };
  bool hit = enableExtTable(name, exts, countof(exts));
  if (ext & EXT_FP16)
    vec.caps[6] = VC_FLOAT | VC_FSQRT | VC_FMA | VC_FMIN | VC_RED | VC_LOGIC | VC_CMP | VC_LT;
  if (hit && name != "all")
    return true;
  bool sve2 = name == "all" || name == "sve2";
  if (!sve2 && name != "sve")
    return false;
  ext |= EXT_SVE | (sve2 ? (u32)EXT_SVE2 : 0u);
  vec.bytes = 0;
  vec.reverse = false;
  vec.unpack = false;
  vec.slp = false;
  vec.earlyUnroll = false;
  vec.partial = true;
  vec.ff = true;
  vec.exact = true;
  for (u32 k = 0; k < 4; k++)
    vec.caps[k] = VC_INT | VC_MUL | VC_CMP | (ext & EXT_SVE2 ? (u32)VC_ROT : 0u) | VC_LT | VC_USAT | VC_ABS | VC_SMIN | VC_UMIN | VC_RED | VC_IOTA | (k ? (u32)VC_WIDEN : 0u);
  vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FMA | VC_RED;
  vec.caps[6] = VC_FLOAT | VC_FMA;
  return true;
}

bool ARM::isCopy(const MInst& m, u32& d, u32& s) {
  // vector moves: orr of a register with itself
  if (!(m.op == P_MV || m.op == P_FMV || ((m.op == VORR || m.op == ZORR) && m.r[1] == m.r[2])))
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

void ARM::afterAlloc(MFunc& f) {
  const u32 FLAGS = RES0;
  struct Fold : CmpFold {
    ARM& T;
    SchedInfo si;
    bool allEqNe = false, allSignedOrEq = false;
    Fold(ARM& t) : T(t) {}
    bool isCmp(const MBlock& mb, u32 k, u32& r0, u32& r1) override {
      const MInst& m = mb.insts[k];
      if (m.op != CMP && m.op != CMPI)
        return false;
      allEqNe = allSignedOrEq = true;
      for (u32 t = k + 1; t < mb.insts.n; t++) {
        const MInst& u = mb.insts[t];
        if (u.flags & MF_DBG)
          continue;
        si = SchedInfo{};
        T.schedInfo(u, si);
        if (hasSchedRes(si.uses, FLAGS)) {
          u8 cc = 0xff;
          if (u.op == BCC || u.op == CSET || u.op == CSEL || u.op == CSINC || u.op == CSINV || u.op == CSNEG)
            cc = (u8)u.imm;
          else if (u.op == FCSEL)
            cc = (u8)(u.imm >> 4);
          if (cc != EQ && cc != NE)
            allEqNe = false;
          if (cc != EQ && cc != NE && cc != MI && cc != LT && cc != GE && cc != LE && cc != GT)
            allSignedOrEq = false;
        }
        if (hasSchedRes(si.defs, FLAGS) || u.op == P_CALL || u.op == P_CALLR || u.op == SVC || u.op == P_TAIL ||
            u.op == P_RET)
          break;
      }
      r0 = m.r[0];
      if (m.op == CMP)
        r1 = m.r[1];
      return true;
    }
    bool isBarrier(u16 op) override {
      return op == P_CALL || op == P_CALLR || op == SVC || op == P_TAIL || op == P_RET || op == P_J || op == BCC ||
             op == CBZ || op == CBNZ || op == TBZ || op == TBNZ || op == BRR;
    }
    int tryFold(MBlock& mb, const Vec<u8>&, u32 j, u32 k, bool defsFlags) override {
      if (defsFlags)
        return -1;
      MInst& p = mb.insts[j];
      const MInst& m = mb.insts[k];
      u32 w32 = m.aux & 1;
      bool okReg = p.nd == 1 && (p.aux & 1) == w32 && p.r[0] != SP && p.r[0] != XZR && p.r[1] != SP &&
                   !(p.flags & MF_FRAME) && ((p.op != ADDI && p.op != SUBI) || p.r[1] != XZR);
      bool p1 = false, p2 = false;
      if (okReg && m.op == CMPI && m.imm == 0 && p.r[0] == m.r[0]) {
        if ((p.op == ADD || p.op == SUB || p.op == ADDI || p.op == SUBI) && allEqNe)
          p1 = true;
        else if ((p.op == AND || p.op == ANDI || p.op == BIC) && allSignedOrEq)
          p1 = true;
      }
      if (!p1 && okReg) {
        if (m.op == CMP && m.imm == 0 && p.op == SUB && p.imm == 0 && p.r[1] == m.r[0] && p.r[2] == m.r[1] &&
            p.r[0] != m.r[0] && p.r[0] != m.r[1])
          p2 = true;
        else if (m.op == CMPI && p.op == SUBI && p.r[1] == m.r[0] && p.imm == m.imm && p.r[0] != m.r[0])
          p2 = true;
        else if (m.op == CMPI && p.op == ADDI && p.r[1] == m.r[0] && p.imm != 0 && p.imm != INT64_MIN &&
                 p.imm == -m.imm && p.r[0] != m.r[0])
          p2 = true;
      }
      if (p1 || p2) {
        p.aux |= 2;
        return 1;
      }
      return 0;
    }
  } cf(*this);
  foldCmpZero(*this, f, FLAGS, cf);
}

void ARM::finalize(MFunc& f) {
  i64 off = alignUp(f.outArgs, 8);
  i64 nVec = 0;
  for (MSlot& s : f.slots) {
    if (!s.size) {
      if (s.align >= 16)
        s.offset = nVec++;
      continue;
    }
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
  }
  off = alignUp(off, 8);
  Vec<std::pair<u32, i64>> saved;
  for (u32 r = 0; r < NPHYS; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      saved.push(std::make_pair(r, off));
      off += 8;
    }
  i64 lrOff = -1;
  if (f.hasCalls) {
    lrOff = off;
    off += 8;
  }
  i64 F = alignUp(off, 16);
  if (F > INT32_MAX)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F || nVec)
    computeFrameNeed(f, SP, saved, need);

  if (!nVec) {
    patchFrame(f, F, MF_HERE | MF_DBG | MF_DATA | MF_VOL);
  } else {
    for (MBlock& b : f.blocks) {
      Vec<MInst> out;
      out.reserve(b.insts.n);
      for (MInst m : b.insts) {
        if (m.flags & MF_FRAME)
          m.imm += f.slots[m.sym].offset;
        else if (m.flags & MF_INARG) {
          out.push(mI(ADDI, X15, SP, F + m.imm));
          out.push(mI(ADDVL, X15, X15, nVec));
          m.r[isStore(m.op) ? 0 : 1] = X15;
          m.imm = 0;
        }
        m.flags &= MF_HERE | MF_DBG | MF_DATA | MF_VOL;
        out.push(m);
      }
      b.insts = std::move(out);
    }
  }
  // pair adjacent scalar/vector loads and stores from the same base into ldp/stp
  auto pairInfo = [](u16 op, u16& pop, i64& sz, bool& st) -> bool {
    switch (op) {
    case LDRW:
      pop = LDPW;
      sz = 4;
      st = false;
      return true;
    case LDRX:
      pop = LDPX;
      sz = 8;
      st = false;
      return true;
    case LDRS:
      pop = LDPS;
      sz = 4;
      st = false;
      return true;
    case LDRD:
      pop = LDPD;
      sz = 8;
      st = false;
      return true;
    case LDRQ:
      pop = LDPQ;
      sz = 16;
      st = false;
      return true;
    case STRW:
      pop = STPW;
      sz = 4;
      st = true;
      return true;
    case STRX:
      pop = STPX;
      sz = 8;
      st = true;
      return true;
    case STRS:
      pop = STPS;
      sz = 4;
      st = true;
      return true;
    case STRD:
      pop = STPD;
      sz = 8;
      st = true;
      return true;
    case STRQ:
      pop = STPQ;
      sz = 16;
      st = true;
      return true;
    default: return false;
    }
  };
  Vec<u32> uses, defs;
  Vec<u8> consumed;
  for (MBlock& b : f.blocks) {
    Vec<MInst> out;
    out.reserve(b.insts.n);
    consumed.resize(b.insts.n);
    consumed.fill(0);
    for (u32 j = 0; j < b.insts.n; j++) {
      if (consumed[j])
        continue;
      const MInst& a = b.insts[j];
      u16 pop;
      i64 sz;
      bool st;
      bool paired = false;
      if (pairInfo(a.op, pop, sz, st) && !a.index && !(a.aux & 3) && !a.cfi && !(a.flags & (MF_DATA | MF_VOL))) {
        u32 ba = st ? a.r[0] : a.r[1], ra = st ? a.r[1] : a.r[0];
        RegSet usedOrDef;
        i64 stOff[8];
        u8 stSz[8];
        u32 nSt = 0, scanned = 0;
        const u32 WIN = 8;
        for (u32 k = j + 1; k < b.insts.n && scanned < WIN; k++) {
          if (consumed[k] || (b.insts[k].flags & MF_DBG))
            continue;
          const MInst& c = b.insts[k];
          if (c.op == a.op && !c.index && !(c.aux & 3) && !c.cfi && !(c.flags & (MF_DATA | MF_VOL))) {
            u32 bc = st ? c.r[0] : c.r[1], rc = st ? c.r[1] : c.r[0];
            i64 lo = a.imm < c.imm ? a.imm : c.imm;
            bool ok = ba == bc && (a.imm - c.imm == sz || c.imm - a.imm == sz) && !(lo & (sz - 1)) &&
                      lo >= -64 * sz && lo <= 63 * sz && (st || (E(ra) != E(rc) && ra != ba && !usedOrDef.has(rc)));
            if (ok && !st)
              for (u32 s = 0; s < nSt; s++)
                if (!(stOff[s] + stSz[s] <= c.imm || c.imm + sz <= stOff[s])) {
                  ok = false;
                  break;
                }
            if (ok) {
              u32 r1 = a.imm < c.imm ? ra : rc, r2 = a.imm < c.imm ? rc : ra;
              MInst p = mP(pop);
              if (st) {
                p.nu = 3;
                p.r[0] = ba;
                p.r[1] = r1;
                p.r[2] = r2;
              } else {
                p.nd = 2;
                p.nu = 1;
                p.r[0] = r1;
                p.r[1] = r2;
                p.r[2] = ba;
              }
              p.imm = lo;
              p.line = a.line;
              p.file = a.file;
              p.site = a.site;
              if (st) {
                b.insts[k] = p;
              } else {
                out.push(p);
                consumed[k] = 1;
              }
              paired = true;
              break;
            }
          }
          scanned++;
          bool clob = false;
          uses.clear();
          defs.clear();
          instOperands(*this, f, c, uses, defs, clob);
          SchedInfo si;
          schedInfo(c, si);
          if (c.op == OP_ASM || c.op == OP_TABLE || clob || (c.flags & MF_VOL) || si.cls == OC_NONE || si.cls == OC_BRANCH)
            break;
          bool stop = false;
          for (u32 d : defs)
            if (d == ba || (st && d == ra))
              stop = true;
          if (stop)
            break;
          if (st) {
            if (si.load || si.store) {
              bool disjoint = si.base >= 0 && c.r[si.base] == ba && !c.index && !(c.aux & 3) && !(c.flags & MF_DATA) &&
                              si.bytes && (c.imm + si.bytes <= a.imm || a.imm + sz <= c.imm);
              if (!disjoint)
                break;
            }
          } else {
            for (u32 u : uses)
              if (u < NPHYS)
                usedOrDef.set(u);
            for (u32 d : defs)
              if (d < NPHYS)
                usedOrDef.set(d);
            if (si.store) {
              if (si.base >= 0 && c.r[si.base] == ba && !c.index && !(c.aux & 3) && !(c.flags & MF_DATA) &&
                  si.bytes && nSt < countof(stOff)) {
                stOff[nSt] = c.imm;
                stSz[nSt] = si.bytes;
                nSt++;
              } else
                break;
            }
          }
        }
      }
      if (!paired)
        out.push(a);
    }
    b.insts = std::move(out);
    // fold ldp/stp [xN] + add/sub xN, xN, #imm into post-index ldp/stp [xN], #imm
    out.clear();
    out.reserve(b.insts.n);
    consumed.resize(b.insts.n);
    consumed.fill(0);
    for (u32 j = 0; j < b.insts.n; j++) {
      if (consumed[j])
        continue;
      MInst p = b.insts[j];
      bool isLdp = p.op >= LDPW && p.op <= LDPQ, isStp = p.op >= STPW && p.op <= STPQ;
      if ((isLdp || isStp) && !p.imm && !(p.aux & 3) && !p.cfi && !(p.flags & (MF_DATA | MF_VOL))) {
        static const i64 psz[] = {4, 8, 4, 8, 16};
        i64 sz = psz[isLdp ? p.op - LDPW : p.op - STPW];
        u32 ba = isStp ? p.r[0] : p.r[2], r1 = isStp ? p.r[1] : p.r[0], r2 = isStp ? p.r[2] : p.r[1];
        if (ba != r1 && ba != r2) {
          for (u32 k = j + 1; k < b.insts.n; k++) {
            if (consumed[k] || (b.insts[k].flags & MF_DBG))
              continue;
            const MInst& c = b.insts[k];
            if ((c.op == ADDI || c.op == SUBI) && !c.aux && !c.cfi && !c.flags && c.r[0] == ba && c.r[1] == ba) {
              i64 step = c.op == SUBI ? -c.imm : c.imm;
              if (step && !(step & (sz - 1)) && step >= -64 * sz && step <= 63 * sz) {
                p.imm = step;
                p.aux = 1;
                consumed[k] = 1;
              }
              break;
            }
            bool clob = false;
            uses.clear();
            defs.clear();
            instOperands(*this, f, c, uses, defs, clob);
            SchedInfo si;
            schedInfo(c, si);
            if (c.op == OP_ASM || c.op == OP_TABLE || clob || (c.flags & MF_VOL) || si.cls == OC_NONE || si.cls == OC_BRANCH)
              break;
            bool touch = false;
            for (u32 u : uses)
              touch |= u == ba;
            for (u32 d : defs)
              touch |= d == ba;
            if (touch)
              break;
          }
        }
      }
      out.push(p);
    }
    b.insts = std::move(out);
  }
  if (!F && !nVec)
    return;
  Vec<MInst> pro, epi;
  if (nVec)
    pro.push(mI(ADDVL, SP, SP, -nVec));
  if (F)
    pro.push(cfiDef(mI(SUBI, SP, SP, F), F));
  if (lrOff >= 0)
    pro.push(cfiSave(mS(STRX, SP, X30, lrOff), dwarfReg(X30), lrOff - F));
  for (auto& s : saved)
    pro.push(cfiSave(mS(ri.cls[s.first] == RC_FP ? STRD : STRX, SP, s.first, s.second), dwarfReg(s.first), s.second - F));
  for (auto& s : saved)
    epi.push(cfiRestore(mI(ri.cls[s.first] == RC_FP ? LDRD : LDRX, s.first, SP, s.second), dwarfReg(s.first)));
  if (lrOff >= 0)
    epi.push(cfiRestore(mI(LDRX, X30, SP, lrOff), dwarfReg(X30)));
  if (F)
    epi.push(cfiDef(mI(ADDI, SP, SP, F), 0));
  if (nVec)
    epi.push(mI(ADDVL, SP, SP, nVec));
  insertFrame(f, pro, epi, P_RET, P_TAIL, need);
}

// x0..x30 and sp are 0..31, v0..v31 are 64..95
u32 ARM::dwarfReg(u32 r) { return r >= V0 ? 64 + r - V0 : r; }

static bool fits19(i64 d) { return d >= -(1 << 20) && d < (1 << 20); }
static bool fits26(i64 d) { return d >= -(1 << 27) && d < (1 << 27); }

namespace {
struct A64Emitter : Emitter {
  bool macos;
  A64Emitter(MFunc& fn, Obj& ob, bool m) : Emitter(fn, ob), macos(m) {}
  // loops start a 32-byte fetch block
  u32 loopAlign() override { return 32; }
  u32 loopPad() override { return 28; }
  // Keep short loops wholly inside one fetch block (Cortex-A76 guide, 4.9).
  u32 loopLine() override { return f.fetchBlock; }
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 4)
      b32(0xD503201F);
  }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BCC || m.op == CBNZ || m.op == CBZ || m.op == TBZ || m.op == TBNZ; }
  void invert(MInst& m) override {
    if (m.op == BCC)
      m.imm ^= 1;
    else if (m.op == TBZ || m.op == TBNZ)
      m.op = m.op == TBNZ ? TBZ : TBNZ;
    else
      m.op = m.op == CBNZ ? CBZ : CBNZ;
  }
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == P_J) {
      if (!fits26(d))
        fatal("branch out of range in '%s'", S(f.name));
      return 0;
    }
    // tbz and tbnz reach 32 KiB
    if (m.op == TBZ || m.op == TBNZ)
      return d >= -(1 << 15) && d < (1 << 15) ? 0 : 1;
    return fits19(d) ? 0 : 1;
  }

  RIVR_NOINLINE void li(u32 rd, u64 v) {
    liGen(v, [&](u16 op, u32 imm, u32 hw) {
      u32 base = op == MOVZ ? 0xD2800000 : op == MOVN ? 0x92800000
                                                      : 0xF2800000;
      b32(base | hw << 21 | imm << 5 | rd);
    });
  }

  RIVR_NOINLINE void addImm(bool sub, u32 rd, u32 rn, i64 v, bool w32 = false, bool setf = false) {
    if (v < 0) {
      v = -v;
      sub = !sub;
    }
    u32 sf = setf ? 0x20000000u : 0u;
    u32 base = ((sub ? 0xD1000000 : 0x91000000) | sf) & (w32 ? 0x7fffffffu : ~0u);
    if (v < 4096)
      b32(base | (u32)v << 10 | rn << 5 | rd);
    else if (!(v & 0xfff) && (v >> 12) < 4096)
      b32(base | 1u << 22 | (u32)(v >> 12) << 10 | rn << 5 | rd);
    else {
      li(X15, (u64)v);
      // extended register (uxtx, or uxtw for W), 31 = SP
      u32 x = (w32 ? (sub ? 0x4B204000 : 0x0B204000) : (sub ? 0xCB206000 : 0x8B206000)) | sf;
      b32(x | X15 << 16 | rn << 5 | rd);
    }
  }

  RIVR_NOINLINE void addvl(u32 rd, u32 rn, i64 n) {
    u32 s = rn;
    while (n) {
      i64 d = n > 31 ? 31 : n < -32 ? -32
                                    : n;
      b32(0x04205000u | s << 16 | ((u32)d & 0x3f) << 5 | rd);
      s = rd;
      n -= d;
    }
  }

  RIVR_NOINLINE void ldst(const MInst& m) {
    u32 op = lsOps[m.op - LDRB].op;
    bool st = isStore(m.op);
    // update forms: post-index (aux 1), pre-index (aux 2), a store's value in r[2]
    if (m.aux & 3)
      b32((op & ~0x01000000u) | ((u32)m.imm & 0x1ff) << 12 | (m.aux & 2 ? 0xC00u : 0x400u) | E(st ? m.r[0] : m.r[1]) << 5 | E(m.r[st ? 2 : 0]));
    else
      ldst(m, op, lsOps[m.op - LDRB].size, st);
  }
  // prfm: rt the prfop
  RIVR_NOINLINE void ldst(const MInst& m, u32 op, u32 sz, bool st, bool prfm = false) {
    u32 rt = prfm ? m.aux : E(st ? m.r[1] : m.r[0]), rn = E(st ? m.r[0] : m.r[1]);
    i64 v = m.imm;
    // the low 12 bits scaled off P_ADRP's page base in rn
    if (m.flags & MF_DATA) {
      reloc(REL_LO12 + log2u(sz), RS_DATA, m.sym, v);
      b32(op | rn << 5 | rt);
      return;
    }
    // register offset, shifted by the access size or not (option in m.shift >> 3: 2 UXTW, 6 SXTW, 0->3 LSL)
    if (m.index) {
      u32 opt = m.shift >> 3 ? (u32)(m.shift >> 3) : 3u;
      b32((op & ~0x01000000u) | 0x00200800 | opt << 13 | E(m.r[m.index]) << 16 | (m.shift & 7 ? 1u << 12 : 0) | rn << 5 | rt);
    } else if (v >= 0 && v % sz == 0 && v / sz < 4096)
      b32(op | (u32)(v / sz) << 10 | rn << 5 | rt);
    else if (v >= -256 && v < 256)
      b32((op & ~0x01000000u) | ((u32)v & 0x1ff) << 12 | rn << 5 | rt);
    else {
      li(X15, (u64)v);
      b32((op & ~0x01000000u) | 0x00206800 | X15 << 16 | rn << 5 | rt);
    }
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    switch (m.op) {
    case ADD:
    case SUB:
    case AND:
    case ORR:
    case EOR:
    case ORN:
    case BIC:
    case EON: {
      u32 sf = m.aux & 2 ? (m.op == AND || m.op == BIC ? 0x60000000u : 0x20000000u) : 0u;
      b32(((rOps[m.op] | sf) & (m.aux & 1 ? 0x7fffffffu : ~0u)) | (u32)(m.imm >> 8 & 3) << 22 | E(m.r[2]) << 16 |
          (u32)(m.imm & 63) << 10 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case MUL:
    case SDIV:
    case UDIV:
    case LSLV:
    case LSRV:
    case ASRV:
    case RORV:
    case RORVW:
      b32((rOps[m.op] & (m.aux ? 0x7fffffffu : ~0u)) | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case UMULH: b32(0x9BC07C00u | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case SMULH: b32(0x9B407C00u | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case CRC32: {
      u32 sz = m.aux & 3, c = m.aux >> 2 & 1;
      b32((sz == 3 ? 1u << 31 : 0u) | 0x1AC04000u | E(m.r[2]) << 16 | c << 12 | sz << 10 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case ADDI:
    case SUBI: addImm(m.op == SUBI, E(m.r[0]), E(m.r[1]), m.imm, m.aux & 1, m.aux & 2); break;
    case ANDI:
    case ORRI:
    case EORI: {
      static const u32 base[] = {0x92000000, 0xB2000000, 0xD2000000};
      u32 sf = m.op == ANDI && (m.aux & 2) ? 0x60000000u : 0u;
      b32(((base[m.op - ANDI] | sf) & (m.aux & 1 ? 0x7fffffffu : ~0u)) | (u32)m.imm << 10 | (m.nu ? E(m.r[1]) : 31u) << 5 | E(m.r[0]));
      break;
    }
    case UBFM:
    case SBFM:
      b32((m.aux ? (m.op == UBFM ? 0x53000000 : 0x13000000) : m.op == UBFM ? 0xD3400000
                                                                           : 0x93400000) |
          (u32)(m.imm & 63) << 16 | (u32)((m.imm >> 8) & 63) << 10 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case BFM: b32((m.aux ? 0x33000000 : 0xB3400000) | (u32)(m.imm & 63) << 16 | (u32)((m.imm >> 8) & 63) << 10 | E(m.r[2]) << 5 | E(m.r[0])); break;
    case MADD:
    case MSUB:
      b32(((m.op == MSUB ? 0x9B008000u : 0x9B000000u) & (m.aux ? 0x7fffffffu : ~0u)) | E(m.r[2]) << 16 | E(m.r[3]) << 10 |
          E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case ADDLSL: b32((0x8B000000 & (m.aux ? 0x7fffffffu : ~0u)) | E(m.r[2]) << 16 | (u32)(m.imm & 63) << 10 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case REV:
    case REVW:
    case REV16W: {
      static const u32 base[] = {0xDAC00C00, 0x5AC00800, 0x5AC00400};
      b32(base[m.op - REV] | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case RBIT:
    case CLZ: b32(((m.op == RBIT ? 0xDAC00000u : 0xDAC01000u) & (m.aux ? 0x7fffffffu : ~0u)) | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VCNT: b32(0x0E205800u | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VADDV:
      b32(0x0E31B800u | (u32)(m.imm >> 2 & 1) << 30 | (u32)(m.imm & 3) << 22 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case VUADDLV: b32(0x6E303800u | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VADDP: b32(0x5EF1B800u | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VUMOV: b32((m.aux ? 0x4E003C00u : 0x0E003C00u) | (u32)(m.imm & 31) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VPMULL: b32(0x0EE0E000u | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VBSL: b32(0x6E601C00u | E(m.r[3]) << 16 | E(m.r[2]) << 5 | E(m.r[0])); break;
    case EXTR: {
      u32 n = E(m.r[1]), rm = m.nu > 1 ? E(m.r[2]) : n;
      b32((m.imm >> 8 ? 0x13800000 : 0x93C00000) | rm << 16 | (u32)(m.imm & 63) << 10 | n << 5 | E(m.r[0]));
      break;
    }
    case MOVZ:
    case MOVN:
    case MOVK: {
      u32 base = m.op == MOVZ ? 0xD2800000 : m.op == MOVN ? 0x92800000
                                                          : 0xF2800000;
      b32(base | (u32)((m.imm >> 16) & 3) << 21 | (u32)(m.imm & 0xffff) << 5 | E(m.r[0]));
      break;
    }
    // aux: the 32-bit form (sf clear), imm: optional shift (amt | sh << 8)
    case CMP:
      b32((m.aux ? 0x6B00001F : 0xEB00001F) | (u32)(m.imm >> 8 & 3) << 22 | E(m.r[1]) << 16 |
          (u32)(m.imm & 63) << 10 | E(m.r[0]) << 5);
      break;
    case CMPI: {
      u64 a = m.imm < 0 ? (u64)(-m.imm) : (u64)m.imm;
      u32 sh = a >= 4096 ? 1u << 22 : 0u;
      u32 imm = (u32)(a >= 4096 ? a >> 12 : a);
      u32 base = m.imm < 0 ? (m.aux ? 0x3100001F : 0xB100001F) : (m.aux ? 0x7100001F : 0xF100001F);
      b32(base | sh | imm << 10 | E(m.r[0]) << 5);
      break;
    }
    case CSET: b32(0x9A9F07E0 | (u32)(m.imm ^ 1) << 12 | E(m.r[0])); break;
    case CSEL: b32((0x9A800000 | E(m.r[2]) << 16 | (u32)m.imm << 12 | E(m.r[1]) << 5 | E(m.r[0])) & (m.aux ? 0x7fffffffu : ~0u)); break;
    case CSINC: b32((0x9A800400 | E(m.r[2]) << 16 | (u32)m.imm << 12 | E(m.r[1]) << 5 | E(m.r[0])) & (m.aux ? 0x7fffffffu : ~0u)); break;
    case CSINV: b32((0xDA800000 | E(m.r[2]) << 16 | (u32)m.imm << 12 | E(m.r[1]) << 5 | E(m.r[0])) & (m.aux ? 0x7fffffffu : ~0u)); break;
    case CSNEG: b32((0xDA800400 | E(m.r[2]) << 16 | (u32)m.imm << 12 | E(m.r[1]) << 5 | E(m.r[0])) & (m.aux ? 0x7fffffffu : ~0u)); break;
    case SBC: b32((m.aux ? 0x5A000000 : 0xDA000000) | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    // and, orr, eor, ands (tst into xzr) of a bitmask immediate; orr without rn from xzr
    // ands into xzr
    case TSTI: b32((m.aux ? 0x7200001Fu : 0xF200001Fu) | (u32)m.imm << 10 | E(m.r[0]) << 5); break;
    case TST: b32((m.aux ? 0x6A00001F : 0xEA00001F) | E(m.r[1]) << 16 | E(m.r[0]) << 5); break;
    case LDRB:
    case LDRH:
    case LDRW:
    case LDRX:
    case LDRSB:
    case LDRSH:
    case LDRSW:
    case STRB:
    case STRH:
    case STRW:
    case STRX:
    case LDRS:
    case LDRD:
    case STRS:
    case STRD:
    case LDRQ:
    case STRQ:
    case LDRHF:
    case STRHF:
      ldst(m);
      break;
    case LDPW:
    case LDPX:
    case LDPS:
    case LDPD:
    case LDPQ: {
      static const u32 base[] = {0x29400000u, 0xA9400000u, 0x2D400000u, 0x6D400000u, 0xAD400000u};
      static const u8 sh[] = {2, 3, 2, 3, 4};
      u32 k = m.op - LDPW, b = (m.aux & 3) == 1 ? base[k] ^ 0x01800000u : base[k];
      b32(b | (((u32)(m.imm >> sh[k])) & 0x7fu) << 15 | E(m.r[1]) << 10 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    }
    case STPW:
    case STPX:
    case STPS:
    case STPD:
    case STPQ: {
      static const u32 base[] = {0x29000000u, 0xA9000000u, 0x2D000000u, 0x6D000000u, 0xAD000000u};
      static const u8 sh[] = {2, 3, 2, 3, 4};
      u32 k = m.op - STPW, b = (m.aux & 3) == 1 ? base[k] ^ 0x01800000u : base[k];
      b32(b | (((u32)(m.imm >> sh[k])) & 0x7fu) << 15 | E(m.r[2]) << 10 | E(m.r[0]) << 5 | E(m.r[1]));
      break;
    }
    // NEON, Q = 1
    case VADD:
    case VSUB:
    case VMUL:
    case VAND:
    case VORR:
    case VEOR:
    case VFADD:
    case VFSUB:
    case VFMUL:
    case VFDIV:
    case VFMAX:
    case VFMIN:
    case VFADDP:
    case VFCMEQ:
    case VFCMGT:
    case VFCMGE: {
      static const u32 base[] = {0x4E208400, 0x6E208400, 0x4E209C00, 0x4E201C00, 0x4EA01C00, 0x6E201C00,
                                 0x4E20D400, 0x4EA0D400, 0x6E20DC00, 0x6E20FC00, 0x4E20F400, 0x4EA0F400,
                                 0x6E20D400, 0x4E20E400, 0x6EA0E400, 0x6E20E400};
      // imm 3: the FP16 forms (FEAT_FP16, "three same (FP16)")
      static const u32 half[] = {0x4E401400, 0x4EC01400, 0x6E401C00, 0x6E403C00, 0x4E403400,
                                 0x4EC03400, 0x6E401400, 0x4E402400, 0x6EC02400, 0x6E402400};
      u32 k = m.op - VADD, sz = k >= 3 && k <= 5 ? 0 : (u32)m.imm << 22;
      b32((k >= 6 && m.imm == 3 ? half[k - 6] : base[k] | sz) | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case VUQADD: b32(0x6E200C00 | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VABS: b32(0x4E20B800 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VSMIN:
    case VSMAX:
    case VUMIN:
    case VUMAX: {
      static const u32 base[] = {0x4E206C00, 0x4E206400, 0x6E206C00, 0x6E206400};
      b32(base[m.op - VSMIN] | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case VNOT: b32(0x6E205800 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VNEG: b32(0x6E20B800 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VFNEG: b32((m.imm == 3 ? 0x6EF8F800 : 0x6EA0F800 | (u32)m.imm << 22) | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VFABS: b32((m.imm == 3 ? 0x4EF8F800 : 0x4EA0F800 | (u32)m.imm << 22) | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VFSQRT: b32((m.imm == 3 ? 0x6EF9F800 : 0x6EA1F800 | (u32)m.imm << 22) | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VFCVTZS: b32(0x4EA1B800u | E(m.r[1]) << 5 | E(m.r[0])); break;
    // immh:immb is lane bits + count left, 2 * lane bits - count right
    case VSHL: b32(0x4F005400 | (m.aux + (u32)m.imm) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VUSHR: b32(0x6F000400 | (2 * m.aux - (u32)m.imm) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VSSHR: b32(0x4F000400 | (2 * m.aux - (u32)m.imm) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VSRI: b32(0x6F004400 | (2 * m.aux - (u32)m.imm) << 16 | E(m.r[2]) << 5 | E(m.r[0])); break;
    case VDUPR: b32(0x4E000C00 | (1u << m.imm) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VDUPE:
      b32(0x4E000400 | (m.imm == 3 ? 2u : m.imm ? 8u
                                                : 4u)
                           << 16 |
          E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case VZIP1: b32(0x4E003800u | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VREV64: b32(0x4E200800u | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VEXT: b32(0x6E000000u | E(m.r[2]) << 16 | ((u32)m.imm & 15) << 11 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VCMEQ: b32(0x6E208C00 | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VUMINV: b32(0x6E31A800 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VUMAXV: b32(0x6E30A800 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VSHRN: {
      u32 q = m.nu == 2, nb = m.aux & 63, rnd = m.aux >> 6 & 1;
      b32(0x0F008400u | q << 30 | rnd << 11 | (2 * nb - (u32)m.imm) << 16 | E(m.r[1 + q]) << 5 | E(m.r[0]));
      break;
    }
    case VMLA:
      b32(0x4E209400u | (u32)(m.imm >> 4 & 1) << 29 | (u32)(m.imm & 3) << 22 | E(m.r[3]) << 16 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    case VMULL:
      b32(0x0E20C000u | (u32)(m.imm >> 3 & 1) << 30 | (u32)(m.imm >> 2 & 1) << 29 | (u32)(m.imm & 3) << 22 | E(m.r[2]) << 16 |
          E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case VMLAL:
      b32(0x0E208000u | (u32)(m.imm >> 4 & 1) << 30 | (u32)(m.imm >> 2 & 1) << 29 | (u32)(m.imm & 3) << 22 |
          (u32)(m.imm >> 3 & 1) << 13 | E(m.r[3]) << 16 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    case VADDL:
    case VADDW:
      b32((m.op == VADDW ? 0x0E201000u : 0x0E200000u) | (u32)(m.imm >> 4 & 1) << 30 | (u32)(m.imm >> 2 & 1) << 29 |
          (u32)(m.imm & 3) << 22 | (u32)(m.imm >> 3 & 1) << 13 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    case VUQXTN: {
      u32 q = m.nu == 2;
      b32(0x2E214800u | q << 30 | (u32)m.imm << 22 | E(m.r[1 + q]) << 5 | E(m.r[0]));
      break;
    }
    // SVE, p0 governing
    case WHILELT: b32(0x25201400 | (u32)m.imm << 22 | E(m.r[0]) << 16 | 31u << 5 | m.aux); break;  // aux 1: p1
    case PTRUE: b32(0x2518E3E0 | (u32)m.imm << 22); break;
    case CNTV: b32(0x0420E3E0 | (u32)m.imm << 22 | E(m.r[0])); break;
    case CNTP: b32(0x25208000 | (u32)m.imm << 22 | E(m.r[0])); break;
    // imm: log2 memory bytes, log2 lane bytes << 2, signed << 4; loads by
    // dtype (ld1b to ld1d, ld1sb to ld1sw), stores by both sizes
    case ZLD1:
    case ZST1: {
      static const u8 udt[][4] = {{0, 1, 2, 3}, {0, 5, 6, 7}, {0, 0, 10, 11}, {0, 0, 0, 15}};
      static const u8 sdt[][4] = {{0, 14, 13, 12}, {0, 0, 9, 8}, {0, 0, 0, 4}, {0, 0, 0, 0}};
      bool st = m.op == ZST1;
      u32 ms = (u32)m.imm & 3, es = (u32)m.imm >> 2 & 3, zt = E(st ? m.r[1] : m.r[0]), rn = E(st ? m.r[0] : m.r[1]);
      u32 f = st ? 0xE4000000u | ms << 23 | es << 21 : 0xA4000000u | (u32)(m.imm >> 4 & 1 ? sdt : udt)[ms][es] << 21;
      if (m.index)
        b32(f | 0x4000 | E(m.r[m.index]) << 16 | rn << 5 | zt);
      else
        b32(f | (st ? 0xE000u : 0xA000u) | rn << 5 | zt);
      break;
    }
    case ZLDR:
    case ZSTR: {
      bool st = m.op == ZSTR;
      u32 zt = E(st ? m.r[1] : m.r[0]), rn = E(st ? m.r[0] : m.r[1]);
      i64 k = m.imm;
      if (f.frameSize) {
        addImm(false, X15, rn, f.frameSize);
        rn = X15;
      }
      if (k < -256 || k > 255) {
        addvl(X15, rn, k);
        rn = X15;
        k = 0;
      }
      u32 imm9 = (u32)k & 0x1ff;
      b32((st ? 0xE5804000u : 0x85804000u) | (imm9 >> 3) << 16 | (imm9 & 7) << 10 | rn << 5 | zt);
      break;
    }
    case ADDVL: addvl(E(m.r[0]), E(m.r[1]), m.imm); break;
    case VLDN:
    case VSTN: {
      static const u32 ld[] = {0x3D400000, 0x7D400000, 0xBD400000, 0xFD400000};
      static const u32 sto[] = {0x3D000000, 0x7D000000, 0xBD000000, 0xFD000000};
      u32 k = m.aux == 1 ? 0 : m.aux == 2 ? 1
                           : m.aux == 4   ? 2
                                          : 3;
      ldst(m, (m.op == VSTN ? sto : ld)[k], m.aux, m.op == VSTN);
      break;
    }
    // ld2-4/st2-4 into v28..: opcodes 1000, 0100, 0000
    case VLDSEG:
    case VSTSEG: {
      static const u32 opc[] = {0, 0, 0x8000, 0x4000, 0};
      b32((m.op == VLDSEG ? 0x0C400000u : 0x0C000000u) | (m.aux >> 2 & 1) << 30 | opc[m.imm] | (m.aux & 3) << 10 | E(m.r[0]) << 5 | 28);
      break;
    }
    // one structure into lane aux >> 2, post-indexed by its bytes: opcode
    // size class << 1 | (3 or 4 fields), R for 2 or 4 fields; the lane in Q:S:size
    case VLDSEGL:
    case VSTSEGL: {
      u32 s = m.aux & 3, l = m.aux >> 2, n = (u32)m.imm, ix = l << s;
      u32 f = (m.op == VLDSEGL ? 0x0DDF0000u : 0x0D9F0000u) | (n % 2 == 0 ? 1u << 21 : 0u) | (s << 1 | (n >= 3)) << 13;
      b32(f | (ix >> 3) << 30 | (ix >> 2 & 1) << 12 | (ix & 3) << 10 | E(m.r[m.nd]) << 5 | 28);
      break;
    }
    // [xn, xm, lsl #size] (index) or [xn, #0]; governed by p0 or p1
    case ZLDSEG:
    case ZSTSEG: {
      bool st = m.op == ZSTSEG;
      u32 f = (st ? 0xE4000000u : 0xA4000000u) | (m.aux & 3) << 23 | ((u32)m.imm - 1) << 21 | (m.aux >> 2) << 10 | E(m.r[0]) << 5 | 28;
      if (m.index)
        b32(f | (st ? 0x6000u : 0xC000u) | E(m.r[m.index]) << 16);
      else
        b32(f | (st ? 0x10E000u : 0xE000u));
      break;
    }
    case ZUNPK: b32((m.aux ? 0x05303800u : 0x05323800u) | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZUZP1: b32(0x05206800u | (u32)m.imm << 22 | E(m.r[1]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VXTL: {
      u32 s = (u32)(m.imm & 3), q = (u32)(m.imm >> 2 & 1), sh = (u32)(m.imm >> 3);
      b32((m.aux ? 0x0F00A400u : 0x2F00A400u) | q << 30 | ((1u << (3 + s)) + sh) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case VXTN: {
      u32 q = m.nu == 2;
      b32(0x0E212800u | q << 30 | (u32)m.imm << 22 | E(m.r[1 + q]) << 5 | E(m.r[0]));
      break;
    }
    // Arm ARM C7.2: FCVTL/FCVTL2 Vd.4S, Vn.4H/8H; FCVTN/FCVTN2 Vd.4H/8H, Vn.4S
    case VFCVTL: b32(0x0E217800u | (u32)(m.imm & 1) << 30 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case VFCVTN: {
      u32 q = m.nu == 2;
      b32(0x0E216800u | q << 30 | E(m.r[1 + q]) << 5 | E(m.r[0]));
      break;
    }
    case ZINDEX: b32(0x04214400 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZFADDV: b32(0x65002000 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZRED: {
      static const u32 base[] = {0x04012000, 0x04192000, 0x04182000, 0x041A2000};
      b32(base[m.aux & 3] | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case VCMGT: b32(0x4E203400 | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZCMPGT:
      b32(0x24008011 | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5);
      b32(0x05111FE0 | (u32)m.imm << 22 | E(m.r[0]));
      break;
    case ZADD:
    case ZSUB:
    case ZAND:
    case ZORR:
    case ZEOR:
    case ZFADD:
    case ZFSUB:
    case ZFMUL: {
      static const u32 base[] = {0x04200000, 0x04200400, 0x04203000, 0x04603000, 0x04A03000, 0x65000000, 0x65000400, 0x65000800};
      u32 k = m.op - ZADD, sz = k >= 2 && k <= 4 ? 0 : (u32)m.imm << 22;
      b32(base[k] | sz | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case ZUQADD: b32(0x04201400 | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZABS: b32(0x0416A000 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZSMIN:
    case ZSMAX:
    case ZUMIN:
    case ZUMAX: {
      static const u32 base[] = {0x040A0000, 0x04080000, 0x040B0000, 0x04090000};
      b32(base[m.op - ZSMIN] | (u32)m.imm << 22 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    }
    case ZNOT:
    case ZNEG:
    case ZFNEG:
    case ZFABS: {
      static const u32 base[] = {0x041EA000, 0x0417A000, 0x041DA000, 0x041CA000};
      b32(base[m.op - ZNOT] | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case ZMUL:
    case ZFDIV: b32((m.op == ZMUL ? 0x04100000 : 0x658D8000) | (u32)m.imm << 22 | E(m.r[2]) << 5 | E(m.r[0])); break;
    case MOVPRFX: b32(0x0420BC00 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZLSL:
    case ZLSR:
    case ZASR: {
      static const u32 base[] = {0x04209C00, 0x04209400, 0x04209000};
      u32 v = m.op == ZLSL ? m.aux + (u32)m.imm : 2 * m.aux - (u32)m.imm;
      b32(base[m.op - ZLSL] | (v >> 5) << 22 | (v & 31) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case ZDUPR: b32(0x05203800 | (u32)m.imm << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case ZDUPE:
      b32((m.imm == 3 ? 0x05282000 : m.imm == 1 ? 0x05222000
                                                : 0x05242000) |
          E(m.r[1]) << 5 | E(m.r[0]));
      break;
    // cmpeq p1.T, p0/z, zn, zm; mov zd.T, p1/z, #-1
    case ZCMPEQ:
      b32(0x2400A001 | (u32)m.imm << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5);
      b32(0x05111FE0 | (u32)m.imm << 22 | E(m.r[0]));
      break;
    // cmpeq p1.T, p0/z, zn, #0 sets Z when no lane is zero; [cset d, eq]
    case ZALL:
      b32(0x25008001 | (u32)m.imm << 22 | E(m.r[m.nd]) << 5);
      if (m.nd)
        b32(0x9A9F17E0 | E(m.r[0]));
      break;
    // cmpeq p1.T, p0/z, zn, #0; brkb p1.b, p0/z, p1.b; cntp xd, p0, p1.T
    case ZFIRST:
      b32(0x25008001 | (u32)m.imm << 22 | E(m.r[1]) << 5);
      b32(0x25904021);
      b32(0x25208020 | (u32)m.imm << 22 | E(m.r[0]));
      break;
    // rdffr p1.b, p0/z; cntp xd, p0, p1.T
    case ZLOADED:
      b32(0x2518F001);
      b32(0x25208020 | (u32)m.imm << 22 | E(m.r[0]));
      break;
    case ZRDFFR: b32(0x2518F000); break;
    // cmpeq/cmpne/cmpge/cmpgt p1.T, p0/z, zn, zm [; brkb; cntp]
    case ZTEST:
    case ZFIRSTC: {
      static const u32 cmp[] = {0x2400A001, 0x2400A011, 0x24008001, 0x24008011};
      u32 x = m.op == ZFIRSTC;
      b32(cmp[m.aux & 3] | (u32)m.imm << 22 | E(m.r[x + 1]) << 16 | E(m.r[x]) << 5);
      if (x) {
        b32(0x25904021);
        b32(0x25208020 | (u32)m.imm << 22 | E(m.r[0]));
      }
      break;
    }
    case SETFFR: b32(0x252C9000); break;
    case ZLDFF1: {
      static const u32 base[] = {0xA4006000, 0xA4A06000, 0xA5406000, 0xA5E06000};
      b32(base[m.imm] | (m.index ? E(m.r[m.index]) : 31u) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    // immediates as for right shifts: 2 * lane bits - count
    case ZSRI:
    case ZXAR: {
      u32 v = 2 * m.aux - (u32)m.imm;
      b32((m.op == ZSRI ? 0x4500F000 : 0x04203400) | (v >> 5) << 22 | (v & 31) << 16 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    }
    case FADD:
    case FSUB:
    case FMUL:
    case FDIV: {
      static const u32 base[] = {0x1E202800, 0x1E203800, 0x1E200800, 0x1E201800};
      b32(base[m.op - FADD] | (u32)(m.imm & 3) << 22 | E(m.r[2]) << 16 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    case FNEG: b32(0x1E214000 | (u32)(m.imm & 3) << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case FSQRT:
    case FABS: b32((m.op == FSQRT ? 0x1E21C000u : 0x1E20C000u) | (u32)(m.imm & 3) << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case FRINT: b32(0x1E204000u | (u32)(m.imm >> 4) << 15 | (u32)(m.imm & 3) << 22 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case FCSEL:
      b32(0x1E200C00 | (u32)(m.imm & 3) << 22 | E(m.r[2]) << 16 | (u32)(m.imm >> 4) << 12 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    // fmsub, fnmadd, fnmsub: o1 negates the addend, o0 the product after it
    case FMADD: {
      u32 n = (u32)m.imm >> 4 & 3, o1 = n >> 1, o0 = (n & 1) ^ o1;
      b32(0x1F000000 | (u32)(m.imm & 3) << 22 | o1 << 21 | E(m.r[2]) << 16 | o0 << 15 | E(m.r[3]) << 10 | E(m.r[1]) << 5 |
          E(m.r[0]));
      break;
    }
    case VFMLA:
      b32(((m.imm & 15) == 3 ? 0x4E400C00 : 0x4E20CC00 | (u32)(m.imm & 1) << 22) | (u32)(m.imm >> 4 & 1) << 23 | E(m.r[3]) << 16 |
          E(m.r[2]) << 5 | E(m.r[0]));
      break;
    // Arm ARM C7.2 (FEAT_FHM): FMLAL/FMLAL2/FMLSL/FMLSL2 Vd.4S, Vn.4H, Vm.4H
    case VFMLAL: {
      u32 base = ((m.imm & 1) ? 0x6E20CC00u : 0x4E20EC00u) | ((m.imm >> 4 & 1) ? 0x00800000u : 0u);
      b32(base | E(m.r[3]) << 16 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    }
    case ZFMLA: {
      u32 n = (u32)m.imm >> 4 & 3, opc = (n >> 1) << 1 | ((n & 1) ^ (n >> 1));
      b32(0x65200000 | (u32)(m.imm & 3) << 22 | E(m.r[3]) << 16 | opc << 13 | E(m.r[2]) << 5 | E(m.r[0]));
      break;
    }
    case FCMP: b32(0x1E202000 | (u32)(m.imm & 3) << 22 | (m.nu == 1 ? 8u : E(m.r[1]) << 16) | E(m.r[0]) << 5); break;
    case FCVT: b32(0x1E224000 | (u32)((m.imm >> 4) & 3) << 22 | (u32)(m.imm & 3) << 15 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case SCVTF:
    case UCVTF:
    case FCVTZS:
    case FCVTZU: {
      static const u32 base[] = {0x9E220000, 0x9E230000, 0x9E380000, 0x9E390000};
      b32(base[m.op - SCVTF] | (u32)(m.imm & 3) << 22 | E(m.r[1]) << 5 | E(m.r[0]));
      break;
    }
    // single and half precision moves use W/S (writes of S and H clear the
    // register above them), double X/D
    case FMOV_FX: b32(((m.imm & 3) != 1 ? 0x1E270000 : 0x9E670000) | E(m.r[1]) << 5 | E(m.r[0])); break;
    case FMOV_XF: b32(((m.imm & 3) != 1 ? 0x1E260000 : 0x9E660000) | E(m.r[1]) << 5 | E(m.r[0])); break;
    case P_FMV: b32(0x1E604000 | E(m.r[1]) << 5 | E(m.r[0])); break;
    case FMOVI: b32(0x1E201000 | (u32)(m.imm >> 8 & 3) << 22 | (u32)(m.imm & 0xff) << 13 | E(m.r[0])); break;
    case BCC:
    case CBNZ:
    case CBZ:
    case TBZ:
    case TBNZ: {
      i64 d = dest(m) - here;
      // cbz, cbnz of w registers with aux; tbz, tbnz imm = the bit
      auto enc = [&](u16 op, i64 imm, i64 dd) {
        u32 o19 = (u32)((dd >> 2) & 0x7ffff) << 5;
        if (op == BCC)
          b32(0x54000000 | o19 | (u32)imm);
        else if (op == TBZ || op == TBNZ)
          b32((op == TBNZ ? 0x37000000u : 0x36000000u) | (u32)(imm >> 5) << 31 | (u32)(imm & 31) << 19 |
              (u32)((dd >> 2) & 0x3fff) << 5 | E(m.r[0]));
        else
          b32(((op == CBNZ ? 0xB5000000u : 0xB4000000u) & (m.aux ? 0x7fffffffu : ~0u)) | o19 | E(m.r[0]));
      };
      if (st == 0) {
        enc(m.op, m.imm, d);
        break;
      }
      // inverted condition skips an unconditional branch
      MInst x = m;
      invert(x);
      enc(x.op, x.imm, 8);
      b32(0x14000000 | (u32)(((d - 4) >> 2) & 0x3ffffff));
      break;
    }
    case SVC:
      if (macos) {
        b32(0xD4001001);  // svc #0x80
        b32(0xDA803400);  // cneg x0, x0, hs (carry set -> -errno)
      } else
        b32(0xD4000001);
      break;
    case P_MV: b32(0xAA0003E0 | E(m.r[1]) << 16 | E(m.r[0])); break;
    case P_CALLR: b32(0xD63F0000 | E(m.r[0]) << 5); break;
    case P_ADRP:
      reloc(REL_ADRP, RS_DATA, m.sym, m.imm);
      b32(0x90000000 | E(m.r[0]));
      break;
    case P_LA:
    case P_LAF:
      reloc(REL_ADRP_ADD, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
      b32(0x90000000 | E(m.r[0]));
      b32(0x91000000 | E(m.r[0]) << 5 | E(m.r[0]));
      break;
    case P_J: b32(0x14000000 | (u32)(((dest(m) - here) >> 2) & 0x3ffffff)); break;
    case ADRB: {
      i64 d = dest(m) - here;
      if (d < -(1 << 20) || d >= (1 << 20))
        fatal("function too large for a jump table address");
      b32(0x10000000 | ((u32)d & 3) << 29 | ((u32)(d >> 2) & 0x7ffff) << 5 | E(m.r[0]));
      break;
    }
    case BRR: b32(0xD61F0000 | E(m.r[0]) << 5); break;
    case PRFM: ldst(m, 0xF9800000, 8, true, true); break;
    case MOPSCOPY:
      for (u32 s = 0; s < 3; s++)
        b32(0x19000400 | (s << 22) | (10u << 16) | (11u << 5) | 9u);
      break;
    case MOPSSET:
      for (u32 s = 0; s < 3; s++)
        b32(0x19C00400 | (s << 14) | (10u << 16) | (11u << 5) | 9u);
      break;
    case P_CALL:
      reloc(REL_CALL26, RS_FUNC, m.sym);
      b32(0x94000000);
      break;
    case P_TAIL:
      reloc(REL_JUMP26, RS_FUNC, m.sym);
      b32(0x14000000);
      break;
    case P_RET: b32(0xD65F03C0); break;
    case P_ENTRY: break;
    }
  }
};
}  // namespace

void ARM::emit(MFunc& f, Obj& o) {
  A64Emitter e(f, o, macho);
  e.run();
}

void ARM::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  bool mainRet = mainTy != IT_VOID;
  o.startOff = o.text.n;
  if (macho) {
    // dyld enters LC_MAIN with x0 = argc, x1 = argv and 16-byte aligned sp
    o.relocs.push(Reloc{o.text.n, REL_CALL26, RS_FUNC, mainIdx, 0});
    put32(o.text, 0x94000000);
    if (!mainRet)
      put32(o.text, 0xD2800000);               // movz x0, 0
    put32(o.text, 0xD2800000 | 1 << 5 | X16);  // movz x16, SYS_exit
    put32(o.text, 0xD4001001);                 // svc #0x80
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (krnl) {
    if (args) {
      put32(o.text, 0xF94003E0u);  // ldr x0, [sp]
      put32(o.text, 0x910023E1u);  // add x1, sp, #8
    }
    o.relocs.push(Reloc{o.text.n, REL_CALL26, RS_FUNC, mainIdx, 0});
    put32(o.text, 0x94000000u);
    put32(o.text, mainRet ? 0x2A0003F3u : 0x52800013u);  // mov w19, w0 / mov w19, #0
    // Allocate & zero 64-byte aligned 1344-byte (0x540) abi::IoRing on sp, submit kExit
    put32(o.text, 0x910003E9u);  // mov x9, sp
    put32(o.text, 0x927AE529u);  // and x9, x9, #-64
    put32(o.text, 0xD1150129u);  // sub x9, x9, #0x540
    put32(o.text, 0x9100013Fu);  // mov sp, x9
    put32(o.text, 0x9115012Au);  // add x10, x9, #0x540
    put32(o.text, 0xF800853Fu);  // str xzr, [x9], #8
    put32(o.text, 0xEB0A013Fu);  // cmp x9, x10
    put32(o.text, 0x54FFFFC1u);  // b.ne -8
    put32(o.text, 0x910003E9u);  // mov x9, sp
    put32(o.text, 0x5280002Au);  // mov w10, #1
    put32(o.text, 0xB900052Au);  // str w10, [x9, #4]  (sq_tail)
    put32(o.text, 0x5280020Au);  // mov w10, #16
    put32(o.text, 0xB900112Au);  // str w10, [x9, #16] (capacity)
    put32(o.text, 0x528001EAu);  // mov w10, #15
    put32(o.text, 0xB900152Au);  // str w10, [x9, #20] (mask)
    put32(o.text, 0x528000AAu);  // mov w10, #5
    put32(o.text, 0x3901012Au);  // strb w10, [x9, #64] (sq[0].opcode = kExit)
    put32(o.text, 0xB9005D33u);  // str w19, [x9, #92]  (sq[0].op_flags = exit_code)
    put32(o.text, 0xAA0903E0u);  // mov x0, x9 (ring)
    put32(o.text, 0xD2800001u);  // mov x1, #0 (flags)
    put32(o.text, 0xD2800028u);  // mov x8, #1 (kRingEnter)
    put32(o.text, 0xD4000001u);  // svc #0
    put32(o.text, 0x14000000u);  // b .
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (args) {
    put32(o.text, 0xF94003E0);  // ldr x0, [sp]: argc
    put32(o.text, 0x910023E1);  // add x1, sp, 8: argv
  }
  o.relocs.push(Reloc{o.text.n, REL_CALL26, RS_FUNC, mainIdx, 0});
  put32(o.text, 0x94000000);
  if (!mainRet)
    put32(o.text, 0xD2800000);               // movz x0, 0
  put32(o.text, 0xD2800000 | 93 << 5 | X8);  // movz x8, exit
  put32(o.text, 0xD4000001);
  o.startSize = o.text.n - o.startOff;
}

void ARM::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u32 a;
  a = (u32)getN(&o.text[r.off], 4, bigEndian);
  if (r.kind == REL_CALL26 || r.kind == REL_JUMP26) {
    i64 d = (i64)(S - P);
    if (!fits26(d))
      fatal("call relocation out of range");
    a |= (u32)((d >> 2) & 0x3ffffff);
  } else if (r.kind >= REL_LO12) {
    u32 s = r.kind - REL_LO12;
    if (S & ((1u << s) - 1))
      fatal("internal: misaligned :lo12: access");
    a |= (u32)((S & 0xfff) >> s) << 10;
  } else {
    i64 page = (i64)(S >> 12) - (i64)(P >> 12);
    if (page < -(1 << 20) || page >= (1 << 20))
      fatal("adrp relocation out of range");
    a |= ((u32)page & 3) << 29 | (u32)((page >> 2) & 0x7ffff) << 5;
    if (r.kind == REL_ADRP_ADD) {
      u32 b = (u32)getN(&o.text[r.off + 4], 4, bigEndian);
      b |= (u32)(S & 0xfff) << 10;
      setN(&o.text[r.off + 4], b, 4, bigEndian);
    }
  }
  setN(&o.text[r.off], a, 4, bigEndian);
}

const char* ARM::opName(u16 op) { return names[op]; }

const char* ARM::regName(u32 r, char* buf) {
  if (r == SP)
    return "sp";
  if (r == XZR)
    return "xzr";
  if (r >= V0 && r < V0 + 32)
    snprintf(buf, REG_NAME_SIZE, "d%u", r - V0);
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "x%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 ARM::symKind(u16 op) {
  if (op == P_J || op == BCC || op == CBNZ || op == CBZ || op == TBZ || op == TBNZ || op == ADRB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA || op == P_ADRP)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace arm

Target* targetARM64() { return new arm::ARM(false, false); }
Target* targetARM64MacOS() { return new arm::ARM(true, false); }
Target* targetARM64Krnl() { return new arm::ARM(false, true); }

void arm::ARM::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  // R_AARCH64_CALL26, JUMP26
  if (r.kind == REL_CALL26 || r.kind == REL_JUMP26) {
    out.push(ElfReloc{r.off, r.kind == REL_CALL26 ? 283u : 282u, 0, false});
    return;
  }
  static const u32 lo[] = {278, 284, 285, 286, 299};  // R_AARCH64_LDST8, 16, 32, 64, 128_ABS_LO12_NC
  if (r.kind >= REL_LO12) {
    out.push(ElfReloc{r.off, lo[r.kind - REL_LO12], 0, false});
    return;
  }
  out.push(ElfReloc{r.off, 275, 0, false});  // R_AARCH64_ADR_PREL_PG_HI21
  if (r.kind == REL_ADRP_ADD)
    out.push(ElfReloc{r.off + 4, 277, 0, false});  // R_AARCH64_ADD_ABS_LO12_NC
}
