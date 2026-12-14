// rivr - MIPS frame layout, hazards, branch relaxation and binary encoding
// (o32 MIPS II and n64 MIPS IV, both byte orders)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "mips.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace mips {

static constexpr char names[] =
    "addu\0"
    "subu\0"
    "and\0"
    "or\0"
    "xor\0"
    "nor\0"
    "slt\0"
    "sltu\0"
    "sllv\0"
    "srlv\0"
    "srav\0"
    "addiu\0"
    "slti\0"
    "sltiu\0"
    "andi\0"
    "ori\0"
    "xori\0"
    "sll\0"
    "srl\0"
    "sra\0"
    "sll32\0"
    "lui\0"
    "mult\0"
    "multu\0"
    "div\0"
    "divu\0"
    "mfhi\0"
    "mflo\0"
    "lb\0"
    "lbu\0"
    "lh\0"
    "lhu\0"
    "lw\0"
    "lwu\0"
    "ld\0"
    "sb\0"
    "sh\0"
    "sw\0"
    "sd\0"
    "lwc1\0"
    "ldc1\0"
    "swc1\0"
    "sdc1\0"
    "lwxc1\0"
    "ldxc1\0"
    "swxc1\0"
    "sdxc1\0"
    "beq\0"
    "bne\0"
    "blez\0"
    "bgtz\0"
    "bltz\0"
    "bgez\0"
    "bc1t\0"
    "bc1f\0"
    "add.fmt\0"
    "sub.fmt\0"
    "mul.fmt\0"
    "div.fmt\0"
    "madd.fmt\0"
    "msub.fmt\0"
    "nmadd.fmt\0"
    "nmsub.fmt\0"
    "neg.fmt\0"
    "abs.fmt\0"
    "sqrt.fmt\0"
    "c.cond.fmt\0"
    "fset\0"
    "cvt\0"
    "trunc\0"
    "mtc1\0"
    "mfc1\0"
    "dmtc1\0"
    "dmfc1\0"
    "movn\0"
    "movz\0"
    "movn.fmt\0"
    "movt\0"
    "syscall\0"
    "pref\0"
    "mul\0"
    "clz\0"
    "rotr\0"
    "rotrv\0"
    "rotr32\0"
    "rotrv32\0"
    "seb\0"
    "seh\0"
    "wsbh\0"
    "dsbh\0"
    "dshd\0"
    "dext\0"
    "dins\0"
    "move\0"
    "mov.d\0"
    "la\0"
    "laf\0"
    "lab\0"
    "b\0"
    "jr\0"
    "jal\0"
    "jalr\0"
    "tail\0"
    "ret\0"
    "entry\0"
    "nop\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

MIPS::MIPS(bool be, bool n64, bool krnl) : w64(n64), krnl(krnl) {
  name = krnl ? "mips64-krnl" : n64 ? (be ? "mips64" : "mips64el")
                                    : (be ? "mips" : "mipsel");
  bigEndian = be;
  is64 = n64;
  dwarfSP = SP;
  dwarfRA = RA;
  elfMachine = 8;  // EM_MIPS
  // EF_MIPS_ARCH_2 with EF_MIPS_ABI_O32, or EF_MIPS_ARCH_4 (n64 is the
  // 64-bit class); EF_MIPS_NOREORDER
  elfFlags = n64 ? 0x30000001 : 0x10001001;
  elfAbs32 = 2;               // R_MIPS_32
  elfAbsWord = n64 ? 18 : 2;  // R_MIPS_64
  // shared objects: R_MIPS_REL32 (n64: with R_MIPS_64 as its second type),
  // without a symbol by the load address, REL; EF_MIPS_PIC | EF_MIPS_CPIC
  elfRelative = elfDynWord = 3 | (n64 ? 18u << 8 : 0u);
  dynRel = true;
  mipsDynamic = true;
  elfFlagsShared = 6;
  picObjects = false;
  startSym = "__start";  // the default entry of MIPS linkers
  cc = n64 ? CC_N64 : CC_O32;
  // n64 keeps 32-bit values sign extended, also unsigned ones
  abiExt = n64 ? ABI_EXT_SEXT32 : ABI_EXT_TYPE;
  // MIPS IV has conditional moves; misaligned words need lwl/lwr pairs.
  // madd.fmt rounds the product except on the R8000 (MIPS IV manual rev.
  // 3.2, B 6.2): contraction only (FT_MADD), not fma()
  features = FT_MUL | FT_DIV | FT_REM | FT_FSQRT | FT_FDIV | FT_FMOVE | (n64 ? (u32)(FT_SELECT | FT_DIV32 | FT_MADD | FT_INDEXED) : 0u);
  // pref (--cpu +pref): the R10000's 32-byte D-cache lines (Linux c-r4k.c),
  // 256 bytes ahead as Linux's page copy on it (mm/page.c, tuned on an Origin 200)
  prefetchAhead = 256;
  prefetchLine = 32;
  // MIPS IV: float loads and stores at base + index (lwxc1, sdxc1, ...)
  if (n64) {
    addr.index(1);
    addr.fpIndex = true;
  }
  // constant products: what CpuModel::mulDigits gives for the R4000 and R10000
  mulDigits = 4;
  pageSize = krnl ? 4096 : 0x10000;
  baseAddr = krnl ? 0x1000000000ull : 0x400000;
  // temporaries ($8-$11 are a4-a7 on n64), results, arguments, then s0-s7, s8
  for (u32 r = n64 ? 12 : 8; r <= 15; r++)
    ri.order[RC_INT].push(r);
  ri.order[RC_INT].push(V1);
  ri.order[RC_INT].push(V0);
  for (u32 r = n64 ? 11 : 7; r >= A0; r--)
    ri.order[RC_INT].push(r);
  for (u32 r = 16; r <= 23; r++)
    ri.order[RC_INT].push(r);
  ri.order[RC_INT].push(S8);
  for (u32 r : ri.order[RC_INT])
    ri.allocatable.set(r);
  for (u32 r = 1; r <= 15; r++)
    ri.callerSaved.set(r);
  ri.callerSaved.set(T8);
  ri.callerSaved.set(T9);
  ri.callerSaved.set(RA);
  for (u32 r = 16; r <= 23; r++)
    ri.calleeSaved.set(r);
  ri.calleeSaved.set(S8);
  ri.scratch[RC_INT][0] = T8;
  ri.scratch[RC_INT][1] = T9;
  // o32 (FR=0): doubles in even/odd pairs, only even registers; f20-f30
  // callee saved. n64: 32 registers, f24-f31 callee saved
  for (u32 r = 0; r < 32; r++) {
    ri.cls[F0 + r] = RC_FP;
    bool saved = n64 ? r >= 24 : r >= 20;
    if (saved) {
      if (n64 || !(r & 1))
        ri.calleeSaved.set(F0 + r);
    } else
      ri.callerSaved.set(F0 + r);
  }
  static constexpr u8 o32[] = {2, 4, 6, 8, 10, 14, 12, 0, 20, 22, 24, 26, 28, 30};
  static constexpr u8 n64o[] = {1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 20, 21, 19, 18, 17, 16, 15, 14, 13, 12, 2, 0,
                                24, 25, 26, 27, 28, 29, 30, 31};
  initRegs(RC_FP, n64 ? n64o : o32, n64 ? countof(n64o) : countof(o32), F0, F0 + (n64 ? 22 : 16), F0 + (n64 ? 23 : 18), 3);
  ri.scratchFree[RC_INT] = 3;
}

// MIPS32r1/r2 and MIPS64r1/r2: r1 adds 3-register mul, clz, conditional moves
// and hardware FPU interlocks; r2 adds rotates, byte swaps, seb/seh, ext/ins,
// FP madd and indexed FP loads; pref enables -O3 prefetching
bool MIPS::enableExt(std::string_view n) {
  static constexpr ExtEntry exts[] = {
      {"pref", 0, FT_PREFETCH},
      {"r1", EXT_R1, FT_SELECT | FT_CLZ},
      {"r2", EXT_R1 | EXT_R2, FT_ROT32 | FT_BSWAP | FT_SELECT | FT_CLZ | FT_MADD | FT_INDEXED},
  };
  if (!enableExtTable(n, exts, countof(exts)))
    return false;
  if (ext & EXT_R2) {
    if (w64)
      features |= FT_ROT64;
    mulDigits = 2;
    addr.index(1);
    addr.fpIndex = true;
    elfFlags = (elfFlags & 0x0fffffff) | (w64 ? 0x80000000u : 0x70000000u);  // EF_MIPS_ARCH_64R2, 32R2
  } else if (ext & EXT_R1) {
    mulDigits = 2;
    elfFlags = (elfFlags & 0x0fffffff) | (w64 ? 0x60000000u : 0x50000000u);  // EF_MIPS_ARCH_64, 32
  }
  return true;
}

// implicit operands: P_ENTRY and P_CALL aux bits 0-7 for $4-$11, 8-15 for
// f12-f19; P_RET's bits the result registers (v0, v1, a0..; f0, f2, ...)
void MIPS::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  static constexpr u8 regs[] = {A0, A0 + 1, A0 + 2, A0 + 3, A0 + 4, A0 + 5, A0 + 6, A0 + 7,
                                F12, F12 + 1, F12 + 2, F12 + 3, F12 + 4, F12 + 5, F12 + 6, F12 + 7};
  static constexpr u8 rets[] = {V0, V0 + 1, A0, A0 + 1, A0 + 2, A0 + 3, A0 + 4, A0 + 5,
                                F0, F0 + 2, F0 + 4, F0 + 6, F0 + 8, F0 + 10, F0 + 12, F0 + 14};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0xffffu, countof(rets), rets};
  if (stdOperands(m, co, uses, defs, clobber)) {
    // pic: t9 holds the function's address at its entry
    if (m.op == P_ENTRY && pic)
      defs.push(T9);
    return;
  }
  switch (m.op) {
  case MUL:
    defs.push(HI);
    defs.push(LO);
    break;
  case SYSCALL:
    uses.push(V0);
    for (u32 k = 0; k < m.aux && k < (w64 ? 8u : 4u); k++)
      uses.push(A0 + k);
    defs.push(V0);
    clobber = true;
    break;
  default: break;
  }
}

// FCC0 as the scheduler's implicit resource (HI and LO are operands); hazard
// nops come later
void MIPS::schedInfo(const MInst& m, SchedInfo& s) {
  static constexpr SchedTable<OP_COUNT> tbl = {
      {ADDU, scOp(OC_ALU)},
      {SUBU, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {NOR, scOp(OC_ALU)},
      {SLT, scOp(OC_ALU)},
      {SLTU, scOp(OC_ALU)},
      {ADDIU, scOp(OC_ALU)},
      {SLTI, scOp(OC_ALU)},
      {SLTIU, scOp(OC_ALU)},
      {ANDI, scOp(OC_ALU)},
      {ORI, scOp(OC_ALU)},
      {XORI, scOp(OC_ALU)},
      {LUI, scOp(OC_ALU)},
      {MOVN, scOp(OC_ALU)},
      {MOVZ, scOp(OC_ALU)},
      {SEB, scOp(OC_ALU)},
      {SEH, scOp(OC_ALU)},
      {WSBH, scOp(OC_ALU)},
      {DSBH, scOp(OC_ALU)},
      {DSHD, scOp(OC_ALU)},
      {DEXT, scOp(OC_ALU)},
      {DINS, scOp(OC_ALU)},
      {CLZ, scOp(OC_ALU)},
      {MFHI, scOp(OC_ALU)},
      {MFLO, scOp(OC_ALU)},
      {MTC1, scOp(OC_ALU)},
      {MFC1, scOp(OC_ALU)},
      {DMTC1, scOp(OC_ALU)},
      {DMFC1, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {SLLV, scOp(OC_SHIFT)},
      {SRLV, scOp(OC_SHIFT)},
      {SRAV, scOp(OC_SHIFT)},
      {SLL, scOp(OC_SHIFT)},
      {SRL, scOp(OC_SHIFT)},
      {SRA, scOp(OC_SHIFT)},
      {SLL32, scOp(OC_SHIFT)},
      {ROTR, scOp(OC_SHIFT)},
      {ROTRV, scOp(OC_SHIFT)},
      {ROTR32, scOp(OC_SHIFT)},
      {ROTRV32, scOp(OC_SHIFT)},
      {MUL, scOp(OC_MUL)},
      {LB, scLd(OC_LOAD, 1)},
      {LBU, scLd(OC_LOAD, 1)},
      {LH, scLd(OC_LOAD, 2)},
      {LHU, scLd(OC_LOAD, 2)},
      {LW, scLd(OC_LOAD, 3)},
      {LWU, scLd(OC_LOAD, 3)},
      {LD, scLd(OC_LOAD, 4)},
      {SB, scSt(OC_STORE, 1)},
      {SH, scSt(OC_STORE, 2)},
      {SW, scSt(OC_STORE, 3)},
      {SWC1, scSt(OC_STORE, 3)},
      {SWXC1, scSt(OC_STORE, 3)},
      {SD, scSt(OC_STORE, 4)},
      {SDC1, scSt(OC_STORE, 4)},
      {SDXC1, scSt(OC_STORE, 4)},
      {LWC1, scLd(OC_FLOAD, 3)},
      {LWXC1, scLd(OC_FLOAD, 3)},
      {LDC1, scLd(OC_FLOAD, 4)},
      {LDXC1, scLd(OC_FLOAD, 4)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FNEG, scOp(OC_FADD)},
      {FABS, scOp(OC_FADD)},
      {CVT, scOp(OC_FADD)},
      {TRUNC, scOp(OC_FADD)},
      {FMOVN, scOp(OC_FADD)},
      {P_FMV, scOp(OC_FADD)},
      {FMUL, scOp(OC_FMUL)},
      {FMADD, scOp(OC_FMUL)},
      {FMSUB, scOp(OC_FMUL)},
      {FNMADD, scOp(OC_FMUL)},
      {FNMSUB, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
      {FCMP, scOp(OC_FADD, 0, 1)},
      {FSET, scOp(OC_FADD, 0, 1)},
      {MOVT, scOp(OC_ALU, 1, 0)},
      {BC1T, scOp(OC_NONE, 1, 0)},
      {BC1F, scOp(OC_NONE, 1, 0)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  if (m.op == MULT || m.op == MULTU)
    s.cls = w64 && !m.aux ? OC_MUL64 : OC_MUL;
  else if (m.op == DIV || m.op == DIVU)
    s.cls = w64 && !m.aux ? OC_DIV64 : OC_DIV;
}

MInst MIPS::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_FP ? LDC1 : w64 ? LD
                                         : LW,
               reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst MIPS::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_FP ? SDC1 : w64 ? SD
                                         : SW,
               SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool MIPS::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// r0..r31 are 0..31, f0..f31 32..63, hi and lo 64 and 65 (as GCC)
u32 MIPS::dwarfReg(u32 r) { return r >= F0 ? 32 + r - F0 : r == HI || r == LO ? 64 + r - HI
                                                                              : r; }

// Frame: the outgoing arguments (o32: from the 16-byte home area of a0-a3
// on), locals, saved registers and ra; sp 8-byte aligned on o32, 16 on n64
void MIPS::finalize(MFunc& f) {
  FrameSpec spec;
  spec.sp = SP;
  spec.nPhys = NPHYS;
  spec.intSize = w64 ? 8 : 4;
  spec.raSize = w64 ? 8 : 4;
  spec.frameAlign = w64 ? 16 : 8;
  spec.keepFlags = MF_HERE | MF_DBG | MF_DATA | MF_VOL;
  FrameResult fr;
  layoutFrame(f, spec, fr);
  if (w64) {
    emitStandardFrame(f, fr, StdFrameOps{ADDIU, SD, LD, SDC1, LDC1, SD, LD, P_RET, P_TAIL, SP, RA, true});
    return;
  }
  i64 F = fr.F, raOff = fr.raOff;
  if (F) {
    // an o32 double register is a pair: the odd one holds the high word
    auto cfiPair = [&](Vec<MInst>& out, u32 r, i64 at, bool save) {
      MInst n = mP(P_NOP);
      n.imm = 1;
      u32 odd = dwarfReg(r) + 1;
      out.push(save ? cfiSave(n, odd, at + (bigEndian ? 0 : 4) - F) : cfiRestore(n, odd));
    };
    auto saveOp = [&](u32 r, bool load) {
      bool fpr = ri.cls[r] == RC_FP;
      return load ? (fpr ? LDC1 : LW) : (fpr ? SDC1 : SW);
    };
    Vec<MInst> pro, epi;
    markCfiDef(pushI(pro, ADDIU, SP, SP, -F), F);
    if (raOff >= 0)
      markCfiSave(pushS(pro, SW, SP, RA, raOff), RA, raOff - F);
    for (auto& s : fr.saved) {
      // the even register holds the low word, the second one on big endian
      bool pair = ri.cls[s.first] == RC_FP;
      i64 lo = pair && bigEndian ? 4 : 0;
      markCfiSave(pushS(pro, saveOp(s.first, false), SP, s.first, s.second), dwarfReg(s.first), s.second + lo - F);
      if (pair)
        cfiPair(pro, s.first, s.second, true);
    }
    for (auto& s : fr.saved) {
      markCfiRestore(pushI(epi, saveOp(s.first, true), s.first, SP, s.second), dwarfReg(s.first));
      if (ri.cls[s.first] == RC_FP)
        cfiPair(epi, s.first, s.second, false);
    }
    if (raOff >= 0)
      markCfiRestore(pushI(epi, LW, RA, SP, raOff), RA);
    markCfiDef(pushI(epi, ADDIU, SP, SP, F), 0);
    insertFrame(f, pro, epi, P_RET, P_TAIL, fr.need);
  }
}

// Hazards of MIPS II to IV (MIPS IV manual, appendix on instruction
// hazards; the load delay slot ended with MIPS II): the instructions needed
// between a and b, a or b null for any instruction. mult and div must not
// follow mfhi or mflo within two instructions; on MIPS II (o32) the GPR of
// mfc1 and the FPR of mtc1 are not ready for the next instruction, nor
// FCC0 of c.cond for bc1t or bc1f. Each instruction counts once, its own
// first and last word being what matters.
static bool hiloW(const MInst& m) { return m.op >= MULT && m.op <= DIVU; }
static bool bc1(const MInst& m) { return m.op == BC1T || m.op == BC1F; }
const u32 HAZARD_WINDOW = 2;
const u32 FCC = NPHYS - 1;  // FCC0 as a register of the delay slot filler
u32 MIPS::hazard(const MInst* a, const MInst* b) {
  if ((!a || a->op == MFHI || a->op == MFLO) && (!b || hiloW(*b)))
    return 2;
  if (w64 || (ext & EXT_R1))
    return 0;
  if (!b)
    return a->op == MFC1 || a->op == MTC1 || a->op == FCMP ? 1 : 0;
  if (a && !(a->op == MFC1 || a->op == MTC1))
    return a->op == FCMP && bc1(*b) ? 1 : 0;
  if (bc1(*b))
    return !a ? 1 : 0;
  Vec<u32> uses, defs;
  bool clob;
  operands(*b, uses, defs, clob);
  for (u32 r : uses)
    if (!a || r == a->r[0])
      return 1;
  return 0;
}

// Nops where hazards need them, in layout order: a transfer and its delay
// slot separate the code before it from its target, a jump that emission
// may drop counts nothing.
void MIPS::hazards(MFunc& f) {
  Vec<MInst> win;  // the last instructions, latest last
  auto add = [&](const MInst& m) {
    if (win.n == HAZARD_WINDOW)
      win.erase(0);
    win.push(m);
  };
  for (MBlock& b : f.blocks) {
    Vec<MInst> out;
    out.reserve(b.insts.n);
    for (const MInst& m : b.insts) {
      bool none = (m.flags & MF_DBG) || m.op == OP_TABLE || m.op == P_ENTRY || m.op == P_J || (m.op == P_NOP && m.imm);
      if (none) {
        out.push(m);
        continue;
      }
      u32 need = 0;
      for (u32 j = 0; j < win.n; j++) {
        u32 h = hazard(&win[win.n - 1 - j], &m);
        if (h > j + need)
          need = h - j;
      }
      for (u32 k = 0; k < need; k++) {
        MInst& n = pushP(out, P_NOP);
        n.line = m.line;
        n.file = m.file;
        n.site = m.site;
        add(n);
      }
      out.push(m);
      add(m);
    }
    b.insts = std::move(out);
  }
}

// --- encoding ---

static u32 gpr(u32 r) { return r & 31; }
static u32 fpr(u32 r) { return (r - F0) & 31; }
static u32 rtype(u32 rs, u32 rt, u32 rd, u32 sa, u32 fn) { return rs << 21 | rt << 16 | rd << 11 | (sa & 31) << 6 | fn; }
static u32 itype(u32 op, u32 rs, u32 rt, i64 imm) { return op << 26 | rs << 21 | rt << 16 | ((u32)imm & 0xffff); }
static u32 cop1(u32 fmt, u32 ft, u32 fs, u32 fd, u32 fn) { return 0x11u << 26 | fmt << 21 | ft << 16 | fs << 11 | fd << 6 | fn; }
// COP1X (MIPS IV): fr, ft, fs, fd fields; madd.fmt fd, fr, fs, ft is fs * ft
// + fr; the indexed accesses have the base in fr, the index in ft
static u32 cop1x(u32 fr, u32 ft, u32 fs, u32 fd, u32 fn) { return 0x13u << 26 | fr << 21 | ft << 16 | fs << 11 | fd << 6 | fn; }
static bool fitsBranch(i64 d) { return d - 4 >= -131072 && d - 4 <= 131068; }

namespace {
struct MipsEmitter : Emitter {
  MIPS& T;
  bool w64;
  MipsEmitter(MIPS& t, MFunc& fn, Obj& ob) : Emitter(fn, ob, t.bigEndian), T(t), w64(t.w64) {}
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 4)
      b32(0);
  }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op >= BEQ && m.op <= BC1F; }
  // beq/bne, blez/bgtz, bltz/bgez, bc1t/bc1f are pairs
  void invert(MInst& m) override { m.op = (u16)(BEQ + ((m.op - BEQ) ^ 1)); }
  u8 relax(const MInst& m, i64 d) override { return fitsBranch(d) ? 0 : 1; }

  // Delay slots: every transfer's, branches predicted taken from their
  // target by branch likely (the R10000 predicts it taken, a not taken one
  // costs ~7 cycles; MIPS32/MIPS64 deprecate it, so not with r2, as GCC)
  bool xfer(const MInst& m) { return isJump(m) || isCondBr(m) || (m.op >= P_JR && m.op <= P_RET); }
  u8 delaySlot(const MInst& m) override {
    if (isCondBr(m))
      return FILL_BEFORE | FILL_FALL | FILL_TARGET | (T.ext & EXT_R1 ? FILL_ALWAYS : FILL_TAKEN);
    if (isJump(m))
      return FILL_BEFORE | FILL_TARGET;
    return xfer(m) ? FILL_BEFORE : 0;
  }
  void dsInfo(const MInst& m, DsInfo& d) override {
    bool clob;
    T.operands(m, d.uses, d.defs, clob);
    dsEarly(m, d.uses, d.defs);
    if (m.op == FCMP || m.op == FSET)
      d.defs.push(FCC);
    if (m.op == MOVT)
      d.uses.push(FCC);
    d.barrier = clob || xfer(m) || m.op == P_ENTRY || m.op == SYSCALL;
    d.load = (m.op >= LB && m.op <= LD) || m.op == LWC1 || m.op == LDC1 || m.op == LWXC1 || m.op == LDXC1;
    d.store = (m.op >= SB && m.op <= SD) || m.op == SWC1 || m.op == SDC1 || m.op == SWXC1 || m.op == SDXC1;
    d.slot = !d.barrier && m.op != P_NOP && !(m.flags & MF_DATA);
    // FPU arithmetic may trap; non-indexed, non-volatile loads from the frame cannot
    d.spec = d.slot && !d.store && !(m.flags & MF_VOL) && !(m.op >= FADD && m.op <= TRUNC) &&
             (!d.load || (!m.index && m.r[1] == SP));
  }
  void dsEarly(const MInst& m, Vec<u32>& uses, Vec<u32>& defs) override {
    if (isCondBr(m)) {
      for (u32 j = 0; j < m.nu; j++)
        uses.push(m.r[j]);
      if (m.op == BC1T || m.op == BC1F)
        uses.push(FCC);
    }
    if (m.op == P_JR || m.op == P_CALLR)
      uses.push(m.r[0]);
    if (m.op == P_RET)
      uses.push(RA);
    if (m.op == P_CALLR || (m.op == P_CALL && T.pic))
      defs.push(T9);
    if (m.op == P_CALL || m.op == P_CALLR)
      defs.push(RA);
    // pic: calls read the function's address, long jumps keep ra in t8
    if (m.op == P_CALL && m.nu)
      uses.push(m.r[0]);
    if (T.pic && (m.op == P_J || isCondBr(m)))
      defs.push(T8);
  }
  bool dsBaseAdd(const MInst& m, u32& r, i64& d) override {
    if (m.op != ADDIU || m.r[0] != m.r[1] || !fits16(m.imm))
      return false;
    r = m.r[0];
    d = m.imm;
    return true;
  }
  bool dsAdjMem(MInst& m, u32 r, i64 d) override {
    if ((m.flags & MF_DATA) || m.index)
      return false;
    bool ld = (m.op >= LB && m.op <= LD) || m.op == LWC1 || m.op == LDC1;
    bool st = (m.op >= SB && m.op <= SD) || m.op == SWC1 || m.op == SDC1;
    if (!ld && !st)
      return false;
    u32 base = st ? m.r[0] : m.r[1];
    if (base != r || (st && m.r[1] == r) || !fits16(m.imm + d))
      return false;
    m.imm += d;
    return true;
  }
  u32 hazard(const MInst* a, const MInst* b) override { return T.hazard(a, b); }
  u32 hazardWindow() override { return HAZARD_WINDOW; }
  void beforeDelaySlots() override { T.hazards(f); }

  void nop() { b32(0); }
  void slotNop(const MInst& m) {
    if (!(m.ds & DS_SLOT))
      nop();
  }
  // the absolute address of sym into d: lui and addiu, on n64 from the
  // highest 16 bits down with shifts (R_MIPS_HIGHEST, HIGHER, HI16, LO16)
  RIVR_NOINLINE void la(u32 d, u16 skind, u32 sym, i64 addend) {
    reloc(REL_ABS, (u8)skind, sym, addend);
    b32(itype(15, 0, d, 0));
    if (!w64) {
      b32(itype(9, d, d, 0));
      return;
    }
    b32(itype(25, d, d, 0));
    b32(rtype(0, d, d, 16, 0x38));
    b32(itype(25, d, d, 0));
    b32(rtype(0, d, d, 16, 0x38));
    b32(itype(25, d, d, 0));
  }
  // pic: at = the function's address in base plus S - it (lui, addiu, addu)
  RIVR_NOINLINE void pcAddr(u32 d, u32 base, u16 skind, u32 sym, i64 here) {
    reloc(REL_PCHL, (u8)skind, sym, here);
    b32(itype(15, 0, AT, 0));
    b32(itype(w64 ? 25 : 9, AT, AT, 0));
    addu(d, AT, base);
  }
  // a jump beyond the branch range: through at to the block's address, its
  // delay slot the next instruction or a nop; pic: from the PC of bal,
  // ra kept in t8 (at: the jump's offset in the function)
  RIVR_NOINLINE void longJump(i64 blockOff, bool slot, i64 at = 0) {
    if (T.pic) {
      i64 v = blockOff - (at + 12);
      b32(rtype(RA, 0, T8, 0, 0x25));
      b32(0x04110001);
      b32(itype(15, 0, AT, (u32)((v + 0x8000) >> 16)));
      b32(itype(w64 ? 25 : 9, AT, AT, (u32)v));
      addu(AT, AT, RA);
      b32(rtype(T8, 0, RA, 0, 0x25));
      b32(rtype(AT, 0, 0, 0, 8));
      if (!slot)
        nop();
      return;
    }
    la(AT, RS_FUNC, f.index, blockOff);
    b32(rtype(AT, 0, 0, 0, 8));
    if (!slot)
      nop();
  }
  u32 longWords() { return T.pic ? 8 : w64 ? 8
                                           : 4; }
  void addu(u32 d, u32 a, u32 b) { b32(rtype(a, b, d, 0, w64 ? 0x2d : 0x21)); }
  // base + offset, through at beyond 16 bits; MF_DATA: lui + lo16(sym + off)
  RIVR_NOINLINE void mem(u32 op, u32 rt, u32 base, const MInst& m) {
    if (m.flags & MF_DATA) {
      u32 t = m.op >= LB && m.op <= LD ? rt : AT;
      reloc(REL_ABS, RS_DATA, m.sym, m.imm);
      b32(itype(15, 0, t, 0));
      b32(itype(op, t, rt, 0));
      return;
    }
    i64 off = m.imm;
    if (fits16(off)) {
      b32(itype(op, base, rt, off));
      return;
    }
    b32(itype(15, 0, AT, (off + 0x8000) >> 16));
    addu(AT, AT, base);
    b32(itype(op, AT, rt, off));
  }
  // c.cond.fmt a, b on FCC0
  void fcmp(const MInst& m, u32 a, u32 b) { b32(cop1(m.imm & 0x10 ? FMT_S : FMT_D, fpr(b), fpr(a), 0, 0x30 | (m.imm & 15))); }
  // a conditional branch by offset in words from its delay slot; likely:
  // the slot annulled when not taken (beql, ...)
  RIVR_NOINLINE void branch(u16 op, const MInst& m, i64 words, bool likely = false) {
    u32 a = gpr(m.r[0]), b = gpr(m.r[1]), o = (u32)words & 0xffff, l = likely;
    switch (op) {
    case BEQ: b32((4u + 16 * l) << 26 | a << 21 | b << 16 | o); break;
    case BNE: b32((5u + 16 * l) << 26 | a << 21 | b << 16 | o); break;
    case BLEZ: b32((6u + 16 * l) << 26 | a << 21 | o); break;
    case BGTZ: b32((7u + 16 * l) << 26 | a << 21 | o); break;
    case BLTZ: b32(1u << 26 | a << 21 | (2 * l) << 16 | o); break;
    case BGEZ: b32(1u << 26 | a << 21 | (1 + 2 * l) << 16 | o); break;
    case BC1T: b32(0x11u << 26 | 8u << 21 | (1 + 2 * l) << 16 | o); break;
    case BC1F: b32(0x11u << 26 | 8u << 21 | (2 * l) << 16 | o); break;
    }
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    u32 d = gpr(m.r[0]), a = gpr(m.r[1]), b = gpr(m.r[2]);
    u32 fmt = m.imm & 1 ? FMT_S : FMT_D;
    i64 im = m.imm;
    enum : u8 { EF_R = 1,
                EF_RSH,
                EF_I,
                EF_LD,
                EF_ST,
                EF_FLD,
                EF_FST,
                EF_F2,
                EF_F1,
                EF_SPEC3,
                EF_MTC,
                EF_MFC };
    static constexpr EncTable16<OP_COUNT> encTab = {
        {AND, 0x24, EF_R},
        {OR, 0x25, EF_R},
        {XOR, 0x26, EF_R},
        {NOR, 0x27, EF_R},
        {SLT, 0x2a, EF_R},
        {SLTU, 0x2b, EF_R},
        {MOVN, 0x0b, EF_R},
        {MOVZ, 0x0a, EF_R},
        {SLLV, 0x04 | 0x100, EF_RSH},
        {SRLV, 0x06 | 0x100, EF_RSH},
        {SRAV, 0x07 | 0x100, EF_RSH},
        {ROTRV, 0x06 | 0x100 | 0x200, EF_RSH},
        {ROTRV32, 0x06 | 0x200, EF_RSH},
        {SLTI, 10, EF_I},
        {SLTIU, 11, EF_I},
        {ANDI, 12, EF_I},
        {ORI, 13, EF_I},
        {XORI, 14, EF_I},
        {LB, 32, EF_LD},
        {LBU, 36, EF_LD},
        {LH, 33, EF_LD},
        {LHU, 37, EF_LD},
        {LW, 35, EF_LD},
        {LWU, 39, EF_LD},
        {LD, 55, EF_LD},
        {SB, 40, EF_ST},
        {SH, 41, EF_ST},
        {SW, 43, EF_ST},
        {SD, 63, EF_ST},
        {LWC1, 49, EF_FLD},
        {LDC1, 53, EF_FLD},
        {SWC1, 57, EF_FST},
        {SDC1, 61, EF_FST},
        {FADD, 0, EF_F2},
        {FSUB, 1, EF_F2},
        {FMUL, 2, EF_F2},
        {FDIV, 3, EF_F2},
        {FNEG, 7, EF_F1},
        {FABS, 5, EF_F1},
        {FSQRT, 4, EF_F1},
        {SEB, 0x10u << 6 | 0x20, EF_SPEC3},
        {SEH, 0x18u << 6 | 0x20, EF_SPEC3},
        {WSBH, 0x02u << 6 | 0x20, EF_SPEC3},
        {DSBH, 0x02u << 6 | 0x24, EF_SPEC3},
        {DSHD, 0x05u << 6 | 0x24, EF_SPEC3},
        {MTC1, 4, EF_MTC},
        {DMTC1, 5, EF_MTC},
        {MFC1, 0, EF_MFC},
        {DMFC1, 1, EF_MFC},
    };
    if (m.op < OP_COUNT && encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (encTab.fmt[m.op]) {
      case EF_R: b32(rtype(a, b, d, 0, v)); break;
      case EF_RSH: b32(rtype(b, a, d, (v >> 9) & 1, (v & 0xff) | (w64 && (v & 0x100) ? 0x10u : 0u))); break;
      case EF_I: b32(itype(v, a, d, im)); break;
      case EF_LD: mem(v, d, a, m); break;
      case EF_ST: mem(v, a, d, m); break;
      case EF_FLD: mem(v, fpr(m.r[0]), a, m); break;
      case EF_FST: mem(v, fpr(m.r[1]), d, m); break;
      case EF_F2: b32(cop1(fmt, fpr(m.r[2]), fpr(m.r[1]), fpr(m.r[0]), v)); break;
      case EF_F1: b32(cop1(fmt, 0, fpr(m.r[1]), fpr(m.r[0]), v)); break;
      case EF_SPEC3: b32(31u << 26 | a << 16 | d << 11 | v); break;
      case EF_MTC: b32(0x11u << 26 | v << 21 | a << 16 | fpr(m.r[0]) << 11); break;
      case EF_MFC: b32(0x11u << 26 | v << 21 | d << 16 | fpr(m.r[1]) << 11); break;
      }
      return;
    }
    switch (m.op) {
    case ADDU: addu(d, a, b); break;
    case SUBU: b32(rtype(a, b, d, 0, w64 ? 0x2f : 0x23)); break;
    case ADDIU:
      if (fits16(im)) {
        b32(itype(w64 ? 25 : 9, a, d, im));
        break;
      }
      b32(itype(15, 0, AT, im >> 16));
      b32(itype(13, AT, AT, im));
      addu(d, a, AT);
      break;
    // n64: dsll, dsrl, dsra below 32, the 32 forms above
    case SLL:
    case SRL:
    case SRA: {
      static const u32 fn[] = {0, 2, 3};
      u32 k = m.op - SLL, s = (u32)im;
      if (!w64)
        b32(rtype(0, a, d, s, fn[k]));
      else
        b32(rtype(0, a, d, s & 31, (s >= 32 ? 0x3c : 0x38) + fn[k]));
      break;
    }
    case SLL32: b32(rtype(0, a, d, (u32)im, 0)); break;
    case LUI: b32(itype(15, 0, d, im)); break;
    // mult, multu, div, divu (n64: dmult, ...)
    case MULT:
    case MULTU:
    case DIV:
    case DIVU: b32(rtype(b, gpr(m.r[3]), 0, 0, 0x18 + (m.op - MULT) + (w64 && !m.aux ? 4 : 0))); break;
    case MFHI: b32(rtype(0, 0, d, 0, 0x10)); break;
    case MFLO: b32(rtype(0, 0, d, 0, 0x12)); break;
    // lwxc1 fd, index(base) 0, ldxc1 1, swxc1 fs 8, sdxc1 9
    case LWXC1:
    case LDXC1: b32(cop1x(a, b, 0, fpr(m.r[0]), m.op - LWXC1)); break;
    case SWXC1:
    case SDXC1: b32(cop1x(d, b, fpr(m.r[1]), 0, 8 + m.op - SWXC1)); break;
    case BEQ:
    case BNE:
    case BLEZ:
    case BGTZ:
    case BLTZ:
    case BGEZ:
    case BC1T:
    case BC1F: {
      i64 dd = dest(m) - here;
      if (st == 0) {
        branch(m.op, m, (dd - 4) >> 2, m.ds & DS_ANNUL);
        slotNop(m);
        break;
      }
      // the inverted condition skips the long jump, onto an instruction
      // from before or the fall-through in its slot, past a target's copy
      branch((u16)(BEQ + ((m.op - BEQ) ^ 1)), m, 1 + longWords() - ((m.ds & (DS_SLOT | DS_ANNUL)) == DS_SLOT));
      nop();
      longJump(dest(m), m.ds & DS_SLOT, here + 8);
      break;
    }
    // madd.s 0x20, madd.d 0x21; msub, nmadd, nmsub 8 apart
    case FMADD:
    case FMSUB:
    case FNMADD:
    case FNMSUB:
      b32(cop1x(fpr(m.r[3]), fpr(m.r[2]), fpr(m.r[1]), fpr(m.r[0]), 0x20 + 8 * (m.op - FMADD) + (fmt == FMT_D)));
      break;
    case FCMP: fcmp(m, m.r[0], m.r[1]); break;
    // 1, then 0 where FCC0 disagrees: movf/movt on MIPS IV, else a branch
    // over it (the li parts c.cond and bc1t, a MIPS II hazard)
    case FSET: {
      bool inv = im & 0x20;
      fcmp(m, m.r[1], m.r[2]);
      b32(itype(9, 0, d, 1));
      if (w64 || (T.ext & EXT_R1)) {
        b32(rtype(0, inv ? 1 : 0, d, 0, 0x01));
        break;
      }
      b32(0x11u << 26 | 8u << 21 | (inv ? 0u : 1u) << 16 | 2);
      nop();
      b32(itype(9, 0, d, 0));
      break;
    }
    case CVT: {
      u32 to = (u32)im & 0xff, from = (u32)(im >> 8) & 0xff;
      b32(cop1(from, 0, fpr(m.r[1]), fpr(m.r[0]), to == FMT_S ? 32 : to == FMT_D ? 33
                                                                 : to == FMT_W   ? 36
                                                                                 : 37));
      break;
    }
    case TRUNC: b32(cop1((u32)im & 0xff, 0, fpr(m.r[1]), fpr(m.r[0]), im & 0x100 ? 9 : 13)); break;
    case FMOVN: b32(cop1(fmt, b, fpr(m.r[1]), fpr(m.r[0]), 0x13)); break;
    case MOVT: b32(rtype(a, 1, d, 0, 0x01)); break;
    case PREF: mem(51, m.aux, d, m); break;
    // errors come back as a positive errno with a3 set: -errno like elsewhere
    case SYSCALL:
      b32(0x0000000c);
      if (!T.krnl) {
        b32(4u << 26 | A3 << 21 | 2);
        nop();
        b32(rtype(0, V0, V0, 0, w64 ? 0x2f : 0x23));
      }
      break;
    case MUL: b32(28u << 26 | a << 21 | b << 16 | d << 11 | 2); break;
    case CLZ: b32(28u << 26 | a << 21 | d << 16 | d << 11 | (w64 && !m.aux ? 0x24 : 0x20)); break;
    case ROTR: {
      u32 s = (u32)im;
      if (!w64)
        b32(rtype(1, a, d, s, 0x02));
      else
        b32(rtype(1, a, d, s & 31, s >= 32 ? 0x3e : 0x3a));
      break;
    }
    case ROTR32: b32(rtype(1, a, d, (u32)im, 0x02)); break;
    // ext / dext rt, rs, pos, size: msbd = size - 1
    case DEXT: {
      u32 pos = (u32)im & 0xff, size = (u32)(im >> 8) & 0xff;
      b32(31u << 26 | a << 21 | d << 16 | (size - 1) << 11 | pos << 6 | (w64 ? 3 : 0));
      break;
    }
    // ins / dins / dinsm / dinsu rt, rs, pos, size: msb = pos + size - 1
    case DINS: {
      u32 pos = (u32)im & 0xff, size = (u32)(im >> 8) & 0xff, msb = pos + size - 1;
      if (!w64)
        b32(31u << 26 | a << 21 | d << 16 | msb << 11 | pos << 6 | 4);
      else if (pos >= 32)
        b32(31u << 26 | a << 21 | d << 16 | (msb - 32) << 11 | (pos - 32) << 6 | 6);
      else
        b32(31u << 26 | a << 21 | d << 16 | (msb >= 32 ? (msb - 32) << 11 | pos << 6 | 5 : msb << 11 | pos << 6 | 7));
      break;
    }
    case P_MV: b32(rtype(a, 0, d, 0, 0x25)); break;
    case P_FMV: b32(cop1(m.imm ? FMT_S : FMT_D, 0, fpr(m.r[1]), fpr(m.r[0]), 6)); break;
    case P_LA:
    case P_LAF:
    case P_LAB: {
      u16 sk = m.op == P_LA ? RS_DATA : RS_FUNC;
      u32 sym = m.op == P_LAB ? f.index : m.sym;
      i64 add = m.op == P_LAB ? dest(m) : 0;
      if (m.nu)
        pcAddr(d, gpr(m.r[1]), sk, sym, here + add);
      else
        la(d, sk, sym, add);
      break;
    }
    case P_J:
      if (st == 0) {
        b32(4u << 26 | ((u32)((dest(m) - here - 4) >> 2) & 0xffff));
        slotNop(m);
        break;
      }
      longJump(dest(m), m.ds & DS_SLOT, here);
      break;
    case P_JR:
      b32(rtype(gpr(m.r[0]), 0, 0, 0, 8));
      slotNop(m);
      break;
    // pic: through t9, its address from the function's (m.r[0])
    case P_CALL:
      if (m.nu) {
        pcAddr(T9, gpr(m.r[0]), RS_FUNC, m.sym, here);
        b32(rtype(T9, 0, RA, 0, 9));
        slotNop(m);
        break;
      }
      reloc(REL_26, RS_FUNC, m.sym);
      b32(3u << 26);
      slotNop(m);
      break;
    // through t9, which position-independent callees expect to hold their address
    case P_CALLR:
      if (gpr(m.r[0]) != T9)
        b32(rtype(gpr(m.r[0]), 0, T9, 0, 0x25));
      b32(rtype(T9, 0, RA, 0, 9));
      slotNop(m);
      break;
    case P_TAIL:
      reloc(REL_26, RS_FUNC, m.sym);
      b32(2u << 26);
      slotNop(m);
      break;
    case P_RET:
      b32(rtype(RA, 0, 0, 0, 8));
      slotNop(m);
      break;
    case P_ENTRY: break;
    case P_NOP:
      if (!im)
        nop();
      break;
    }
  }
};
}  // namespace

void MIPS::emit(MFunc& f, Obj& o) {
  MipsEmitter e(*this, f, o);
  e.run();
}

// the o32 home area for main's a0-a3 (argc the word at sp before it, argv
// in the call's delay slot); exit with main's result (the low word of an
// o32 i64: v1 on big endian)
void MIPS::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  auto put = [&](u32 w) { putN(o.text, w, 4, bigEndian); };
  o.startOff = o.text.n;
  if (krnl) {
    if (args)
      put(itype(55, SP, A0, 0));  // ld a0, 0(sp)
    put(itype(25, SP, SP, -16));  // daddiu sp, sp, -16
    o.relocs.push(Reloc{o.text.n, REL_26, RS_FUNC, mainIdx, 0});
    put(3u << 26);                               // jal main
    put(args ? itype(25, SP, A0 + 1, 24) : 0u);  // delay slot: daddiu a1, sp, 24 (old sp+8) or nop
    // Save exit code in s0 ($16)
    put(mainTy == IT_VOID ? itype(9, 0, 16, 0) : rtype(V0, 0, 16, 0, 0x25));
    // Align sp to 64 bytes, allocate & zero 1344-byte abi::IoRing on sp, submit kExit
    put(itype(25, 0, 12, -64));       // daddiu $12, zero, -64
    put(rtype(SP, 12, SP, 0, 0x24));  // and sp, sp, $12
    put(itype(25, SP, SP, -1344));    // daddiu sp, sp, -1344
    put(rtype(SP, 0, 12, 0, 0x25));   // move $12, sp
    put(itype(25, SP, 13, 1344));     // daddiu $13, sp, 1344
    put(itype(63, 12, 0, 0));         // sd zero, 0($12)
    put(itype(25, 12, 12, 8));        // daddiu $12, $12, 8
    put(itype(5, 12, 13, -3));        // bne $12, $13, -3
    put(0u);                          // nop
    put(itype(9, 0, 12, 1));
    put(itype(43, SP, 12, 4));  // sw $12, 4(sp)  (sq_tail = 1)
    put(itype(9, 0, 12, 16));
    put(itype(43, SP, 12, 16));  // sw $12, 16(sp) (capacity = 16)
    put(itype(9, 0, 12, 15));
    put(itype(43, SP, 12, 20));  // sw $12, 20(sp) (mask = 15)
    put(itype(9, 0, 12, 5));
    put(itype(40, SP, 12, 64));         // sb $12, 64(sp) (sq[0].opcode = kExit)
    put(itype(43, SP, 16, 92));         // sw s0, 92(sp) (sq[0].op_flags = exit_code)
    put(rtype(SP, 0, A0, 0, 0x25));     // move a0, sp (ring)
    put(rtype(0, 0, A0 + 1, 0, 0x25));  // move a1, zero (flags)
    put(itype(9, 0, V0, 1));            // addiu v0, zero, 1 (kRingEnter)
    put(0x0000000cu);                   // syscall
    put(0x1000FFFFu);                   // b .
    put(0u);                            // nop
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (args)
    put(itype(w64 ? 55 : 35, SP, A0, 0));  // ld/lw a0, 0(sp)
  put(itype(w64 ? 25 : 9, SP, SP, -16));
  u32 slot = args ? itype(w64 ? 25 : 9, SP, A0 + 1, 16 + (w64 ? 8 : 4)) : 0;  // a1 = argv
  // pic: main through t9 (bal for the PC: t9 = main - 1f + ra)
  if (pic) {
    put(0x04110001);
    put(0);
    o.relocs.push(Reloc{o.text.n, REL_PCHL, RS_FUNC, mainIdx, 0});
    put(itype(15, 0, T9, 0));
    put(itype(w64 ? 25 : 9, T9, T9, 0));
    put(rtype(T9, RA, T9, 0, w64 ? 0x2d : 0x21));
    put(rtype(T9, 0, RA, 0, 9));
    put(slot);
  } else {
    o.relocs.push(Reloc{o.text.n, REL_26, RS_FUNC, mainIdx, 0});
    put(3u << 26);
    put(slot);
  }
  u32 r = !w64 && mainTy == IT_I64 && bigEndian ? V1 : V0;
  put(mainTy == IT_VOID ? itype(9, 0, A0, 0) : rtype(r, 0, A0, 0, 0x25));
  put(itype(9, 0, V0, w64 ? 5058 : 4001));  // exit
  put(0x0000000c);
  o.startSize = o.text.n - o.startOff;
}

// jal reaches its 256 MB region; addresses are absolute
void MIPS::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u32 w = (u32)getN(&o.text[r.off], 4, bigEndian);
  // REL_PCHL: S - P (the addend makes it relative to the function or the bal)
  if (r.kind == REL_PCHL) {
    i64 v = (i64)(S - P);
    if (v != (i32)v)
      fatal("data out of the PC-relative range of 2 GB");
    for (u32 at = 0; at < 8; at += 4) {
      u32 x = (u32)getN(&o.text[r.off + at], 4, bigEndian);
      setN(&o.text[r.off + at], (x & 0xffff0000) | (u32)((at ? v : (v + 0x8000) >> 16) & 0xffff), 4, bigEndian);
    }
    return;
  }
  if (r.kind == REL_26) {
    if ((S >> 28) != ((P + 4) >> 28) || (S & 3))
      fatal("call relocation out of the 256 MB region");
    setN(&o.text[r.off], (w & 0xfc000000) | (u32)(S >> 2 & 0x3ffffff), 4, bigEndian);
    return;
  }
  auto field = [&](u32 at, u64 v) {
    u32 x = (u32)getN(&o.text[r.off + at], 4, bigEndian);
    setN(&o.text[r.off + at], (x & 0xffff0000) | (u32)(v & 0xffff), 4, bigEndian);
  };
  if (!is64) {
    if (S > 0xffffffffull)
      fatal("data relocation out of range");
    field(0, (S + 0x8000) >> 16);
    field(4, S);
    return;
  }
  field(0, (S + 0x800080008000ull) >> 48);
  field(4, (S + 0x80008000ull) >> 32);
  field(12, (S + 0x8000) >> 16);
  field(20, S);
}

// R_MIPS_26; R_MIPS_PCHI16 and PCLO16; R_MIPS_HI16 and LO16, on n64 HIGHEST and HIGHER before them
void MIPS::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (r.kind == REL_26) {
    out.push(ElfReloc{r.off, 4, 0, false});
    return;
  }
  if (r.kind == REL_PCHL) {
    out.push(ElfReloc{r.off, 64, 0, false});
    out.push(ElfReloc{r.off + 4, 65, 4, false});
    return;
  }
  if (!is64) {
    out.push(ElfReloc{r.off, 5, 0, false});
    out.push(ElfReloc{r.off + 4, 6, 0, false});
    return;
  }
  out.push(ElfReloc{r.off, 29, 0, false});
  out.push(ElfReloc{r.off + 4, 28, 0, false});
  out.push(ElfReloc{r.off + 12, 5, 0, false});
  out.push(ElfReloc{r.off + 20, 6, 0, false});
}

// ELF64 MIPS r_info: the symbol, then ssym, type3, type2 and type bytes
// in this order, whatever the byte order
u64 MIPS::elfRelInfo(u32 sym, u32 type) {
  if (!is64)
    return sym << 8 | (type & 0xff);
  return bigEndian ? (u64)sym << 32 | type : (u64)(type & 0xff) << 56 | (u64)(type >> 8 & 0xff) << 48 | (u64)(type >> 16 & 0xff) << 40 | sym;
}

const char* MIPS::opName(u16 op) { return nthStr(names, op); }

const char* MIPS::regName(u32 r, char* buf) {
  if (r >= F0 && r < F0 + 32)
    snprintf(buf, REG_NAME_SIZE, "$f%u", r - F0);
  else if (r == HI || r == LO)
    snprintf(buf, REG_NAME_SIZE, r == HI ? "$hi" : "$lo");
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "$%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 MIPS::symKind(u16 op) {
  if (op == P_J || op == P_LAB || (op >= BEQ && op <= BC1F))
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace mips

Target* targetMIPS(bool bigEndian, bool n64) { return new mips::MIPS(bigEndian, n64, false); }
Target* targetMIPS64Krnl() { return new mips::MIPS(true, true, true); }
