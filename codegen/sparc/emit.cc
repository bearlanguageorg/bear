// rivr - SPARC register windows, frame layout, branch relaxation and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sparc.h"
#include "codegen/emit.h"

namespace sparc {

static constexpr char names[] =
    "add\0"
    "sub\0"
    "and\0"
    "or\0"
    "xor\0"
    "andn\0"
    "orn\0"
    "xnor\0"
    "sll\0"
    "srl\0"
    "sra\0"
    "sllx\0"
    "srlx\0"
    "srax\0"
    "umul\0"
    "smul\0"
    "mulx\0"
    "udivx\0"
    "sdivx\0"
    "udiv\0"
    "sdiv\0"
    "mulhu\0"
    "mulscc\0"
    "wr\0"
    "rd\0"
    "mov\0"
    "sethi\0"
    "cmp\0"
    "addcc\0"
    "subcc\0"
    "addx\0"
    "subx\0"
    "setcc\0"
    "movcc\0"
    "movr\0"
    "fmovcc\0"
    "ldub\0"
    "ldsb\0"
    "lduh\0"
    "ldsh\0"
    "lduw\0"
    "ldsw\0"
    "ldx\0"
    "stb\0"
    "sth\0"
    "stw\0"
    "stx\0"
    "ldf\0"
    "lddf\0"
    "stf\0"
    "stdf\0"
    "bcc\0"
    "bpr\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "fdiv\0"
    "fmadd\0"
    "fneg\0"
    "fabs\0"
    "fsqrt\0"
    "fcmp\0"
    "fito\0"
    "fxto\0"
    "ftoi\0"
    "ftox\0"
    "fstod\0"
    "fdtos\0"
    "ta\0"
    "flushw\0"
    "save\0"
    "prefetch\0"
    "mov\0"
    "fmov\0"
    "la\0"
    "laf\0"
    "lab\0"
    "ba\0"
    "jmp\0"
    "call\0"
    "callr\0"
    "tail\0"
    "ret\0"
    "entry\0"
    "fpadd16\0"
    "fpadd32\0"
    "fpsub16\0"
    "fpsub32\0"
    "fand\0"
    "for\0"
    "fxor\0"
    "fandnot2\0"
    "fornot2\0"
    "fxnor\0"
    "fnot1\0"
    "fzero\0"
    "fpcmp\0"
    "alignaddr\0"
    "faligndata\0"
    "fmovrz\0"
    "wrgsr\0"
    "fexpand\0"
    "fpack16\0"
    "fpmerge\0"
    "fsll16\0"
    "fsrl16\0"
    "fsra16\0"
    "fsll32\0"
    "fsrl32\0"
    "fsra32\0"
    "movxtod\0"
    "movwtos\0"
    "movdtox\0"
    "movstouw\0"
    "lzcnt\0"
    "umulxhi\0"
    "bmask\0"
    "bshuffle\0"
    "cbcond\0"
    "popc\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

const u32 NOP = 0x01000000;
// a V8 call with an aggregate result (unimp after its slot)
const i64 CALL_AGG = 0x1000;
const u32 CC = NPHYS - 1;   // icc, xcc and fcc0 as a register of the delay slot filler
const u32 GSR = NPHYS - 2;  // VIS's graphics status register, the same way

const u32 YREG = NPHYS - 3;  // %y, the same way

SPARC::SPARC(bool w64, bool krnl) : v9(w64), v8(w64), krnl(krnl) {
  name = v9 ? (krnl ? "sparc64-krnl" : "sparc64") : "sparc";
  bigEndian = true;
  is64 = v9;
  elfMachine = v9 ? 43 : 2;   // EM_SPARCV9, EM_SPARC
  elfFlags = 0;               // total store order; visUnit adds EF_SPARC_SUN_US1
  elfAbs32 = 23;              // R_SPARC_UA32
  elfAbsWord = v9 ? 54 : 23;  // R_SPARC_UA64
  elfRelative = 22;           // R_SPARC_RELATIVE (V8: with pic)
  elfDynWord = v9 ? 32 : 3;   // R_SPARC_64, R_SPARC_32
  pageSize = 0x2000;          // the UltraSPARC's 8 KB pages, also for 32-bit programs on 64-bit kernels
  baseAddr = (v9 && krnl) ? 0x10000000ULL : 0x100000ULL;
  prefetchAhead = 256;
  prefetchLine = 64;
  cc = v9 ? CC_SPARC64 : CC_SPARC32;
  // the CFA is the caller's stack pointer (biased on V9), the return
  // address in %o7, after a save in %i7
  dwarfSP = SP;
  dwarfRA = O7;
  cfaEntry = v9 ? (i32)BIAS64 : 0;
  regStack = true;
  // scheduled for the UltraSPARC III until UltraSPARC I and II are measured
  // to differ (README.md, CPU models)
  schedModel = "ultrasparc3";
  // V7 has neither multiply nor divide: multiply steps (mulscc) inline for
  // constants and high products, in its own helpers for the rest; the
  // generic helpers divide. V8 umul/smul/udiv/sdiv with %y (+v8), V9
  // mulx/udivx/sdivx and conditional moves on icc, xcc and fcc0; 32-bit
  // words carry in icc (addcc, addx)
  features = FT_FSQRT | FT_FDIV | FT_INDEXED | (v8 ? (u64)(FT_MUL | FT_DIV) : (u64)FT_MULSTEP) | (v9 ? 0ull : (u64)FT_CARRY);
  // [rs1 + rs2] or [rs1 + simm13]
  addr.index(1);
  addr.dispLo = -4096;
  addr.dispHi = 4095;
  if (v9) {
    features |= FT_SELECT | FT_CMP32 | FT_BSWAP_MEM | FT_UADDSAT | FT_POPCNT;
    visUnit();
  }
  // outs and globals are caller saved; the locals and ins belong to the
  // function's own window, saved by save and restore
  addRange(RC_INT, O0, O0 + 5, false, true, 1);
  addRange(RC_INT, G2, G3, false, true, 1);
  addRange(RC_INT, L0, L0 + 7);
  addRange(RC_INT, I0, I0 + 5);
  ri.callerSaved.set(G1);
  ri.callerSaved.set(G4);
  ri.callerSaved.set(O7);
  // g1 is the emitter's temporary (leaf functions, the save of large frames)
  setScratch(RC_INT, G1, G4, 2);
  // all FPRs are caller saved; %d28 and %d30 are spill scratch; V9 adds
  // %d32-%d62 (doubles and VIS only; single-precision vregs stay in ri.sub[1])
  addRange(RC_FP, F0, F0 + 13, false, true, 1);
  addRange(RC_FP, F14, F15, false, false, 1);
  if (v9) {
    addRange(RC_FP, F0 + 16, F0 + 31, false, true, 1);
    setRange(ri.sub[1], F0, F0 + 15);
  }
  setScratch(RC_FP, F14, F15, 3);
}

// VIS 1 (UltraSPARC I): 8-byte vectors in the doubles, 16 and 32-bit adds
// and compares (into integer bits), logic on any lanes; ldd and std need
// 8-byte alignment, faligndata realigns
void SPARC::visUnit() {
  features |= FT_VEC;
  elfFlags |= 0x200;  // EF_SPARC_SUN_US1
  vec.bytes = 8;
  vec.regs = v9 ? 24 : 12;
  vec.align = 8;
  vec.realign = true;
  vec.caps[0] = VC_LOGIC | VC_USAT;
  vec.caps[1] = vec.caps[2] = VC_ADD | VC_LOGIC | VC_CMP | VC_LT;
  vec.cmpCost = 10;  // fpcmp (FP->INT) + sllx + table lddf
}

// 32-bit sparc: V8's multiply and divide (+v8); V8+ (+v8plus, implied
// by the V9 extensions, all and the CPUs): V9 instructions in the 32-bit ABI, ELF
// EM_SPARC32PLUS with EF_SPARC_32PLUS (SPARC Compliance Definition 2.4).
// VIS 1 is the V9 baseline (32-bit: +vis). VIS 2 (UltraSPARC III): bytes
// of 16-bit lanes extended and truncated by bshuffle. VIS 3 (UltraSPARC
// T4) implies it: lane shifts, moves between the register files, lzcnt and
// umulxhi. cbcond (T4): compare-and-branch
bool SPARC::enableExt(std::string_view name) {
  enum : u32 { S_PREF = 1,
               S_V8 = 2,
               S_V8P = 4,
               S_VIS = 8,
               S_VIS2 = 16,
               S_VIS3 = 32,
               S_CBC = 64,
               S_FMA = 128 };
  static constexpr ExtEntry exts[] = {
      {"prefetch", S_PREF, 0},
      {"v8", S_V8, FT_MUL | FT_DIV},
      {"v8plus", S_V8 | S_V8P, FT_MUL | FT_DIV},
      {"vis", S_V8 | S_V8P | S_VIS, FT_MUL | FT_DIV},
      {"vis2", S_V8 | S_V8P | S_VIS | S_VIS2, FT_MUL | FT_DIV},
      {"vis3", S_V8 | S_V8P | S_VIS | S_VIS2 | S_VIS3, FT_MUL | FT_DIV},
      {"cbcond", S_V8 | S_V8P | S_CBC, FT_MUL | FT_DIV},
      {"fmaf", S_V8 | S_V8P | S_FMA, FT_MUL | FT_DIV},
  };
  if (!enableExtTable(name, exts, countof(exts)))
    return false;
  if (ext & S_PREF)
    prefetch = true;
  if (ext & S_V8)
    v8 = true;
  if (!v9 && (ext & S_V8P) && !v8plus) {
    v8plus = true;
    features |= FT_SELECT | FT_MULDIV64 | FT_BSWAP_MEM | FT_UADDSAT;
    // 64-bit values only in %g and %o: Linux keeps their upper halves for
    // 32-bit tasks (signal32.c), window spills store words (ttable.h)
    for (u32 r = 0; r < 6; r++)
      ri.sub[1].set(O0 + r);
    ri.sub[1].set(G2);
    ri.sub[1].set(G3);
    elfMachine = 18;    // EM_SPARC32PLUS
    elfFlags |= 0x100;  // EF_SPARC_32PLUS
  }
  if (prefetch && isa9())
    features |= FT_PREFETCH;
  if (!isa9())
    return true;
  if ((ext & S_VIS) && !(features & FT_VEC))
    visUnit();
  if (ext & S_CBC)
    cbcond = true;
  if (ext & S_FMA)
    features |= FT_FMA;
  if (ext & S_VIS2) {
    vis2 = true;
    elfFlags |= 0x800;  // EF_SPARC_SUN_US3
    vec.caps[1] |= VC_WIDEN;
    vec.widenCost = 9;  // serializing bmask + bshuffle (+ fxor/fpsub16 when signed)
  }
  if (ext & S_VIS3) {
    vis3 = true;
    features |= FT_FMOVE | FT_CLZ;
    vec.caps[1] |= VC_SHL | VC_SHRL | VC_SHRA;
    vec.caps[2] |= VC_SHL | VC_SHRL | VC_SHRA;
  }
  return true;
}

// V7: products by multiply steps in the helpers the generic expansion
// calls, by a small operand the short way, 12 steps (the V8 manual's
// Appendix E .umul takes it where both are small);
// the double word's from the word products
const char* SPARC::helpers() {
  if (v8)
    return nullptr;
  return "fn u32 __mulsi3(u32 a, u32 b) {\n"
         "    if (a < 4096)\n"
         "        return (a & 4095) * b;\n"
         "    if (b < 4096)\n"
         "        return a * (b & 4095);\n"
         "    a * b\n"
         "}\n"
         "fn u64 __muldi3(u64 a, u64 b) { a * b }\n";
}

// V7 and V8 write %y three instructions late (the V8 manual, B.29 "Write
// State Register Instructions"); V9 does not delay it (the V9 manual, A.63)
u32 SPARC::hazard(const MInst* a, const MInst* b) {
  if (v9 || v8plus || !a || a->op != WRY)
    return 0;
  return !b || b->op == MULSCC || b->op == RDY ? WRY_DELAY : 0;
}

void SPARC::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  // aux bits 0-5 the integer argument or result registers, 6-21 the doubles
  static constexpr u8 regsO[] = {O0, O0 + 1, O0 + 2, O0 + 3, O0 + 4, O0 + 5,
                                 F0, F0 + 1, F0 + 2, F0 + 3, F0 + 4, F0 + 5, F0 + 6, F0 + 7,
                                 F0 + 8, F0 + 9, F0 + 10, F0 + 11, F0 + 12, F0 + 13, F0 + 14, F0 + 15};
  static constexpr u8 regsI[] = {I0, I0 + 1, I0 + 2, I0 + 3, I0 + 4, I0 + 5,
                                 F0, F0 + 1, F0 + 2, F0 + 3, F0 + 4, F0 + 5, F0 + 6, F0 + 7,
                                 F0 + 8, F0 + 9, F0 + 10, F0 + 11, F0 + 12, F0 + 13, F0 + 14, F0 + 15};
  static constexpr CallOps coO = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regsO), regsO, 0x3fffu};
  static constexpr CallOps coI = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regsI), regsI, 0x3fffu};
  const CallOps& co = (m.imm & RET_LEAF) || m.op == P_CALL || m.op == P_CALLR ? coO : coI;
  if (m.op == P_RET && (m.imm & RET_MV))
    uses.push(m.r[0]);
  if (stdOperands(m, co, uses, defs, clobber))
    return;
  switch (m.op) {
  case P_FMV:
    if (m.imm & FMV_MERGE)
      uses.push(m.r[0]);
    break;
  case FPACK16:
    if (m.imm)
      uses.push(m.r[0]);
    break;
  case TA:
    uses.push(G1);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(O0 + k);
    defs.push(O0);
    clobber = true;
    break;
  case FLUSHW: clobber = true; break;
  default: break;
  }
}

// icc/xcc/fcc0, GSR and %y as the scheduler's implicit resources; what
// reads or writes %pc or %y issues alone, a barrier (V8 pic addresses: a call)
void SPARC::schedInfo(const MInst& m, SchedInfo& s) {
  // RES0: CCR (1), RES0+1: GSRR (2), RES0+2: Y (4)
  static constexpr SchedTable<OP_COUNT> tbl = {
      {ADD, scOp(OC_ALU)},
      {SUB, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {ANDN, scOp(OC_ALU)},
      {ORN, scOp(OC_ALU)},
      {XNOR, scOp(OC_ALU)},
      {MOVI, scOp(OC_ALU)},
      {SETHI, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {MOVR, scOp(OC_ALU)},
      {LZCNT, scOp(OC_ALU)},
      {POPC, scOp(OC_ALU)},
      {SLL, scOp(OC_SHIFT)},
      {SRL, scOp(OC_SHIFT)},
      {SRA, scOp(OC_SHIFT)},
      {SLLX, scOp(OC_SHIFT)},
      {SRLX, scOp(OC_SHIFT)},
      {SRAX, scOp(OC_SHIFT)},
      {UMUL, scOp(OC_MUL, 0, 4)},
      {SMUL, scOp(OC_MUL, 0, 4)},
      {MULSCC, scOp(OC_ALU, 5, 5)},
      {WRY, scOp(OC_ALU, 0, 4)},
      {RDY, scOp(OC_ALU, 4, 0)},
      {MULX, scOp(OC_MUL64)},
      {UMULXHI, scOp(OC_MUL64)},
      {UDIVX, scOp(OC_DIV64)},
      {SDIVX, scOp(OC_DIV64)},
      {CMP, scOp(OC_ALU, 0, 1)},
      {ADDCC, scOp(OC_ALU, 0, 1)},
      {SUBCC, scOp(OC_ALU, 0, 1)},
      {FCMP, scOp(OC_FADD, 0, 1)},
      {ADDX, scOp(OC_ALU, 1, 0)},
      {SUBX, scOp(OC_ALU, 1, 0)},
      {SETCC, scOp(OC_ALU, 1, 0)},
      {MOVCC, scOp(OC_ALU, 1, 0)},
      {FMOVCC, scOp(OC_FADD, 1, 0)},
      {LDUB, scLd(OC_LOADEXT, 1)},
      {LDSB, scLd(OC_LOADEXT, 1)},
      {LDUH, scLd(OC_LOADEXT, 2)},
      {LDSH, scLd(OC_LOADEXT, 2)},
      {LDSW, scLd(OC_LOADEXT, 3)},
      {LDUW, scLd(OC_LOAD, 3)},
      {LDX, scLd(OC_LOAD, 4)},
      {LDF, scLd(OC_FLOAD, 3)},
      {LDDF, scLd(OC_FLOAD, 4)},
      {STB, scSt(OC_STORE, 1)},
      {STH, scSt(OC_STORE, 2)},
      {STW, scSt(OC_STORE, 3)},
      {STF, scSt(OC_STORE, 3)},
      {STX, scSt(OC_STORE, 4)},
      {STDF, scSt(OC_STORE, 4)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FNEG, scOp(OC_FADD)},
      {FABS, scOp(OC_FADD)},
      {FITO, scOp(OC_FADD)},
      {FXTO, scOp(OC_FADD)},
      {FTOI, scOp(OC_FADD)},
      {FTOX, scOp(OC_FADD)},
      {FSTOD, scOp(OC_FADD)},
      {FDTOS, scOp(OC_FADD)},
      {P_FMV, scOp(OC_FADD)},
      {FMOVRZ, scOp(OC_FADD)},
      {FMUL, scOp(OC_FMUL)},
      {FMADD, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
      {ALIGNADDR, scOp(OC_ALU, 0, 2)},
      {BMASK, scOp(OC_ALU, 0, 2)},
      {WRGSR, scOp(OC_ALU, 0, 2)},
      {FALIGNDATA, scOp(OC_VALU, 2, 0)},
      {BSHUFFLE, scOp(OC_VALU, 2, 0)},
      {FPACK16, scOp(OC_VALU, 2, 0)},
      {BICC, scOp(OC_NONE, 1, 0)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT)) {
    if (m.op <= XNOR && (m.aux & 1))
      s.defs.push(RES0);
    return;
  }
  if (m.op == P_LA || m.op == P_LAF || m.op == P_LAB) {
    if (!pic)
      s.cls = OC_ALU;
  } else if (m.op == PREFETCH) {
    s.cls = OC_LOAD;
    s.addr = (u8)(1 | (m.index ? 1 << m.index : 0));
  } else if (m.op >= FPADD16 && m.op <= MOVSTOUW) {
    s.cls = OC_VALU;
  }
}

MInst SPARC::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_FP ? LDDF : isa9() ? LDX
                                            : LDUW,
               reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst SPARC::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_FP ? STDF : isa9() ? STX
                                            : STW,
               SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool SPARC::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && !(m.op == P_FMV && !(m.imm & ~(i64)FMV_SINGLE)))
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// register + register addressing, without shift
MInst SPARC::addIndex(u32 d, u32 base, u32 index, u32 shift) {
  if (shift)
    fatal("internal: shifted index");
  return mR(ADD, d, base, index);
}

// A function without calls, stack slots and windowed registers is a leaf:
// it runs in its caller's window, the ins it was allocated to are the
// outs. Others save a window at the entry: the save renames the registers,
// so it cannot move to a later save point (no shrink-wrapping).
void SPARC::finalize(MFunc& f) {
  const u32 CCR = RES0;
  struct Fold : CmpFold {
    SPARC& T;
    SchedInfo si;
    bool allEqNe = false, allSignedOrEq = false;
    Fold(SPARC& t) : T(t) {}
    bool isCmp(const MBlock& mb, u32 k, u32& r0, u32& r1) override {
      const MInst& m = mb.insts[k];
      if (m.op != CMP)
        return false;
      allEqNe = allSignedOrEq = true;
      for (u32 t = k + 1; t < mb.insts.n; t++) {
        const MInst& u = mb.insts[t];
        if (u.flags & MF_DBG)
          continue;
        si = SchedInfo{};
        T.schedInfo(u, si);
        if (hasSchedRes(si.uses, CCR)) {
          u8 cc = 0xff;
          if ((u.op == BICC || u.op == SETCC || u.op == MOVCC || u.op == FMOVCC) && !(u.imm & CC_F))
            cc = (u8)(u.imm & 15);
          if (cc != C_E && cc != C_NE)
            allEqNe = false;
          if (cc != C_E && cc != C_NE && cc != C_L && cc != C_GE && cc != C_LE && cc != C_G)
            allSignedOrEq = false;
        }
        if (hasSchedRes(si.defs, CCR) || u.op == P_CALL || u.op == P_CALLR || u.op == TA || u.op == P_TAIL ||
            u.op == P_RET)
          break;
      }
      r0 = m.r[0];
      if (m.nu == 2)
        r1 = m.r[1];
      return true;
    }
    bool isBarrier(u16 op) override {
      return op == P_CALL || op == P_CALLR || op == TA || op == P_TAIL || op == P_RET || op == P_J || op == BICC ||
             op == BPR || op == CBCOND || op == P_JR;
    }
    int tryFold(MBlock& mb, const Vec<u8>&, u32 j, u32 k, bool defsFlags) override {
      if (defsFlags)
        return -1;
      MInst& p = mb.insts[j];
      const MInst& m = mb.insts[k];
      bool ok = p.nd == 1 && p.op <= XNOR && p.r[0] != G0 && p.r[0] != SP && p.r[1] != SP && !(p.flags & MF_FRAME);
      bool p1 = false, p2 = false;
      if (ok && m.nu == 1 && m.imm == 0 && p.r[0] == m.r[0]) {
        if ((p.op == ADD || p.op == SUB) && allEqNe)
          p1 = true;
        else if (p.op >= AND && p.op <= XNOR && allSignedOrEq)
          p1 = true;
      }
      if (!p1 && ok && p.op == SUB) {
        if (m.nu == 2 && p.nu == 2 && p.r[1] == m.r[0] && p.r[2] == m.r[1] && p.r[0] != m.r[0] && p.r[0] != m.r[1])
          p2 = true;
        else if (m.nu == 1 && p.nu == 1 && p.r[1] == m.r[0] && p.imm == m.imm && p.r[0] != m.r[0])
          p2 = true;
      }
      if (p1 || p2) {
        p.aux |= 1;
        return 1;
      }
      return 0;
    }
  } cf(*this);
  foldCmpZero(*this, f, CCR, cf);
  RegSet used;
  Vec<u32> uses, defs;
  bool clob;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG)
        continue;
      uses.clear();
      defs.clear();
      operands(m, uses, defs, clob);
      for (u32 r : uses)
        used.set(r);
      for (u32 r : defs)
        used.set(r);
    }
  bool leaf = !f.hasCalls && !f.slots.n && !f.outArgs;
  for (u32 r = O0; r < I0 && leaf; r++)
    leaf = !used.has(r);
  // V8 pic addresses write %o7, the return address of a leaf
  if (!v9 && pic)
    for (MBlock& b : f.blocks)
      for (MInst& m : b.insts)
        leaf &= m.op != P_LA && m.op != P_LAF && m.op != P_LAB;
  i64 bias = v9 ? BIAS64 : 0, F = 0;
  if (!leaf) {
    // the register window save area, V8's aggregate result word, the
    // argument dump area, outgoing arguments, then the slots
    i64 off = (v9 ? 176 : 92) + f.outArgs;
    for (MSlot& s : f.slots) {
      off = alignUp(off, s.align);
      s.offset = bias + off;
      off += s.size;
    }
    F = alignUp(off, v9 ? 16 : 8);
    if (F > INT32_MAX / 2)
      fatal("stack frame of '%s' too large", S(f.name));
  }
  f.frameSize = F;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_FRAME)
        m.imm += f.slots[m.sym].offset;
      else if (m.flags & MF_INARG)
        m.imm += bias;
      m.flags &= MF_HERE | MF_DBG | MF_DATA | MF_VOL;
      if (!leaf)
        continue;
      u32 n = m.flags & MF_DBG ? dbgPieces(m) : (u32)m.nd + m.nu;
      for (u32 j = 0; j < n; j++)
        if (m.r[j] >= I0 && m.r[j] <= I7 && (!(m.flags & MF_DBG) || dbgKind(m, j) == DK_REG))
          m.r[j] -= I0 - O0;
      if (m.op == P_ENTRY || m.op == P_RET || m.op == P_TAIL)
        m.imm |= RET_LEAF;
    }
  if (leaf)
    return;
  // fold a return-value move or simm13 into a windowed return's restore
  for (MBlock& b : f.blocks) {
    MInst* prev = nullptr;
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG)
        continue;
      if (m.op == P_RET && prev) {
        if (prev->op == P_MV && prev->r[0] == I0 && prev->r[1] != I0) {
          m.imm |= RET_MV;
          m.r[0] = prev->r[1];
          setP(*prev, P_ENTRY);
        } else if (prev->op == MOVI && prev->r[0] == I0 && fits13(prev->imm)) {
          m.imm |= RET_IMM;
          m.coff = (i32)prev->imm;
          setP(*prev, P_ENTRY);
        }
      }
      prev = &m;
    }
  }
  MInst s = mP(SAVE);
  s.imm = -F;
  s.line = f.line;
  s.file = f.file;
  s.cfi = CFI_WINDOW;
  s.creg = FP;
  s.coff = I7;
  f.blocks[0].insts.insert(1, s);
}

// %r0-%r31 are 0-31, %f0-%f31 32-63, V9 %d32-%d62 72-87
u32 SPARC::dwarfReg(u32 r) {
  if (r >= F0 + 16)
    return 72 + (r - F0 - 16);
  return r >= F0 ? 32 + 2 * (r - F0) : r;
}

static constexpr u32 f3(u32 op, u32 rd, u32 op3, u32 rs1, u32 rs2) { return op << 30 | rd << 25 | op3 << 19 | rs1 << 14 | rs2; }
static constexpr u32 f3i(u32 op, u32 rd, u32 op3, u32 rs1, i64 imm) { return op << 30 | rd << 25 | op3 << 19 | rs1 << 14 | 1u << 13 | ((u32)imm & 0x1fff); }
static u32 fpop(u32 op3, u32 opf, u32 rd, u32 rs1, u32 rs2) { return 2u << 30 | rd << 25 | op3 << 19 | rs1 << 14 | opf << 5 | rs2; }
// the 5-bit FP register field: %f0-%f30 even (or odd half), V9 %d32-%d62 with bit 0 set
static u32 fr(u32 r, bool odd = false) {
  u32 k = r - F0;
  return k >= 16 ? 2 * (k - 16) + 1 : 2 * k + odd;
}

namespace {
struct SparcEmitter : Emitter {
  SPARC& T;
  bool v9, isa9, leaf;
  SparcEmitter(SPARC& t, MFunc& fn, Obj& ob) : Emitter(fn, ob, true), T(t), v9(t.v9), isa9(t.isa9()), leaf(!fn.frameSize) {}

  // where %y is read: nops after a delayed write (SPARC::hazard)
  i64 wrAt = INT32_MIN;
  void startPass() override { wrAt = INT32_MIN; }
  void wrDelay(i64 here) {
    for (i64 p = here; !isa9 && p - wrAt <= 4 * WRY_DELAY; p += 4)
      b32(NOP);
  }
  u32 hazard(const MInst* a, const MInst* b) override { return T.hazard(a, b); }
  u32 hazardWindow() override { return WRY_DELAY; }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BICC || m.op == BPR || m.op == CBCOND; }
  // Delay slots: branches also from their target (b<cc>,a) and the
  // fall-through; jumps are ba,a otherwise. Not for a V8 call with unimp
  // after its slot, nor a return with its restore there; CBcond has none.
  bool xfer(const MInst& m) { return m.op == BICC || m.op == BPR || m.op == CBCOND || (m.op >= P_J && m.op <= P_RET); }
  u8 delaySlot(const MInst& m) override {
    if (m.op == CBCOND)
      return 0;
    if (m.op == BICC || m.op == BPR)
      return FILL_BEFORE | FILL_TARGET | FILL_FALL;
    if ((m.op == P_CALL || m.op == P_CALLR) && (m.imm & CALL_AGG))
      return 0;
    if (m.op == P_TAIL || (m.op == P_RET && !(m.imm & RET_LEAF)))
      return 0;
    return xfer(m) ? FILL_BEFORE : 0;
  }
  void dsInfo(const MInst& m, DsInfo& d) override {
    bool clob;
    T.operands(m, d.uses, d.defs, clob);
    dsEarly(m, d.uses, d.defs);
    if (m.op == CMP || m.op == ADDCC || m.op == SUBCC || (m.op <= XNOR && (m.aux & 1)) || m.op == FCMP || m.op == TA ||
        m.op == CBCOND || m.op == MULSCC)
      d.defs.push(CC);
    if (m.op == MULSCC)
      d.uses.push(CC);
    if (m.op == MULSCC || m.op == RDY)
      d.uses.push(YREG);
    if (m.op == MULSCC || m.op == WRY || m.op == UMUL || m.op == SMUL || m.op == MULHU || m.op == UDIV || m.op == SDIV)
      d.defs.push(YREG);
    if (m.op == ADDX || m.op == SUBX || m.op == SETCC || m.op == MOVCC || m.op == FMOVCC)
      d.uses.push(CC);
    if (m.op == ALIGNADDR || m.op == BMASK || m.op == WRGSR)
      d.defs.push(GSR);
    if (m.op == FALIGNDATA || m.op == BSHUFFLE || m.op == FPACK16)
      d.uses.push(GSR);
    d.barrier = clob || xfer(m) || m.op == SAVE || m.op == P_ENTRY || m.op == WRGSR;
    d.load = (m.op >= LDUB && m.op <= LDX) || m.op == LDF || m.op == LDDF;
    d.store = (m.op >= STB && m.op <= STX) || m.op == STF || m.op == STDF;
    d.slot = !d.barrier;
    // division traps on zero, the FPU on its exceptions; frame loads cannot
    bool trap = (m.op >= UDIVX && m.op <= SDIV) || (m.op >= FADD && m.op <= FDTOS);
    d.spec = d.slot && !d.store && !trap && !(m.flags & MF_VOL) &&
             (!d.load || (!m.index && (m.r[1] == SP || m.r[1] == FP)));
  }
  void dsEarly(const MInst& m, Vec<u32>& uses, Vec<u32>& defs) override {
    if (m.op == BICC)
      uses.push(CC);
    if (m.op == BPR || m.op == P_JR || m.op == P_CALLR)
      uses.push(m.r[0]);
    if (m.op == P_CALL || m.op == P_CALLR)
      defs.push(O7);
    if (m.op == P_RET)
      uses.push(m.imm & RET_LEAF ? O7 : I7);
  }
  // UltraSPARC T4 mispredicts any taken branch crossing an 8 KiB page
  // boundary (~26 cycles); keep innermost loops inside one 8 KiB page
  u32 loopLine() override { return T.cbcond ? 8192 : 0; }
  void nops(u32 bytes) override {
    for (u32 i = 0; i < bytes; i += 4)
      b32(NOP);
  }
  RIVR_NOINLINE void slotNop(const MInst& m) {
    if (!(m.ds & DS_SLOT))
      b32(NOP);
  }
  void invert(MInst& m) override { m.imm ^= m.op == BPR ? 4 : 8; }
  static bool fitsDisp(i64 d, u32 bits) { return d >= -(1ll << (bits + 1)) && d < (1ll << (bits + 1)); }
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == P_J) {
      if (!fitsDisp(d, 22))
        fatal("branch out of range in '%s'", S(f.name));
      return 0;
    }
    if (m.op == BPR)
      return fitsDisp(d, 16) ? 0 : 1;
    // CBcond reaches +-2 KB, beyond that cmp and b<cc> (1), an inverted
    // one over ba (2)
    if (m.op == CBCOND)
      return fitsDisp(d, 10) ? 0 : fitsDisp(d - 4, m.imm & CC_X ? 19 : 22) ? 1
                                                                           : 2;
    return fitsDisp(d, m.imm & CC_X ? 19 : 22) ? 0 : 1;
  }
  // CBcond should not follow another transfer, CBconds in sequence separated
  // by nops (Oracle SPARC Architecture 2011, CBcond programming note); a
  // transfer right after one costs the T4 a severe penalty (OpenJDK's
  // JDK-8038297): a nop after a CBcond before a transfer, also at the end
  RIVR_NOINLINE bool cti(const MInst& m) {
    switch (m.op) {
    case BICC:
    case BPR:
    case CBCOND:
    case TA: return true;
    case P_LA:
    case P_LAF:
    case P_LAB: return !v9 && T.pic;
    case SETCC: return !isa9;
    default: return m.op >= P_J && m.op <= P_RET;
    }
  }
  // instructions that encode to nothing (copies to themselves); block
  // addresses are not known yet, those referring to one take code
  RIVR_NOINLINE bool empty(const MInst& m) {
    if (T.symKind(m.op) == SYM_BLOCK)
      return false;
    Vec<u8> code, *ob = buf;
    Vec<Reloc> rl, *orl = rel;
    buf = &code;
    rel = &rl;
    i64 oldWr = wrAt;
    encode(m, 0, 0);
    wrAt = oldWr;
    buf = ob;
    rel = orl;
    return !code.n;
  }
  void prepare() override {
    MInst* cb = nullptr;
    for (MBlock& b : f.blocks)
      for (MInst& m : b.insts) {
        if ((m.flags & MF_DBG) || (m.op != OP_TABLE && empty(m)))
          continue;
        if (cb && (m.op == OP_TABLE || cti(m)))
          cb->imm |= CB_NOP;
        cb = m.op == CBCOND ? &m : nullptr;
      }
    if (cb)
      cb->imm |= CB_NOP;
  }

  // Bicc (V8 and icc), BPcc on xcc (V9), FBfcc; d in bytes
  RIVR_NOINLINE void br(u32 c, i64 d, bool annul = false) {
    u32 a = annul ? 1u << 29 : 0, cond = (c & 15) << 25;
    if (c & CC_F)
      b32(a | cond | 6u << 22 | ((u32)(d >> 2) & 0x3fffff));
    else if (c & CC_X)
      b32(a | cond | 1u << 22 | 2u << 20 | 1u << 19 | ((u32)(d >> 2) & 0x7ffff));
    else
      b32(a | cond | 2u << 22 | ((u32)(d >> 2) & 0x3fffff));
  }
  void bpr(u32 rc, u32 rs1, i64 d, bool annul = false) {
    u32 w = (u32)(d >> 2) & 0xffff;
    b32((annul ? 1u << 29 : 0) | (rc & 7) << 25 | 3u << 22 | (w >> 14) << 20 | 1u << 19 | rs1 << 14 | (w & 0x3fff));
  }
  void ba(i64 d, bool annul) { br(C_ALWAYS, d, annul); }
  // a temporary for large offsets: %o7 is free in a window, %g1 in a leaf
  u32 tmp() { return leaf ? G1 : O7; }
  RIVR_NOINLINE void set32(u32 r, u64 v) {
    b32(r << 25 | 4u << 22 | (u32)((v >> 10) & 0x3fffff));
    if (v & 0x3ff)
      b32(f3i(2, r, 0x02, r, (i64)(v & 0x3ff)));
  }
  // the absolute address of sym + addend into d (t: medany's temporary)
  RIVR_NOINLINE void absAddr(u32 d, u32 t, u8 sk, u32 sym, i64 addend) {
    AddrModel am = T.addrModel();
    if (am == AM_MID) {
      reloc(REL_H44, sk, sym, addend);
      b32(d << 25 | 4u << 22);
      b32(f3i(2, d, 0x02, d, 0));
      b32(f3(2, d, 0x25, d, 12) | 1u << 13 | 1u << 12);
      b32(f3i(2, d, 0x02, d, 0));
      return;
    }
    if (am == AM_ANY) {
      reloc(REL_HH, sk, sym, addend);
      b32(t << 25 | 4u << 22);
      b32(d << 25 | 4u << 22);
      b32(f3i(2, t, 0x02, t, 0));
      b32(f3(2, t, 0x25, t, 32) | 1u << 13 | 1u << 12);
      b32(f3(2, d, 0x02, d, t));
      b32(f3i(2, d, 0x02, d, 0));
      return;
    }
    reloc(REL_HI22_LO10, sk, sym, addend);
    b32(d << 25 | 4u << 22);
    b32(f3i(2, d, 0x02, d, 0));
  }
  RIVR_NOINLINE void alu(u32 op3, const MInst& m, u32 x = 0) {
    u32 d = m.r[0], a = m.r[1];
    if (m.nu == 2) {
      b32(f3(2, d, op3, a, m.r[2]) | x);
      return;
    }
    if (op3 >= 0x25 && op3 <= 0x27) {
      b32(f3(2, d, op3, a, (u32)m.imm & (x ? 63 : 31)) | 1u << 13 | x);
      return;
    }
    if (fits13(m.imm)) {
      b32(f3i(2, d, op3, a, m.imm));
      return;
    }
    set32(tmp(), (u64)m.imm);
    b32(f3(2, d, op3, a, tmp()));
  }
  // rd the data register, the address base + index or + imm
  RIVR_NOINLINE void mem(u32 op3, u32 rd, u32 base, const MInst& m) {
    if (m.flags & MF_DATA) {
      u32 t = m.op >= LDUB && m.op <= LDX ? rd : tmp();
      reloc(REL_HI22_LO10, RS_DATA, m.sym, m.imm);
      b32(t << 25 | 4u << 22);
      b32(f3i(3, rd, op3, t, 0));
      return;
    }
    if (m.aux == 0x88) {
      b32(f3(3, rd, op3 | 0x10, base, m.index ? m.r[m.index] : G0) | 0x88u << 5);
      return;
    }
    if (m.index) {
      b32(f3(3, rd, op3, base, m.r[m.index]));
      return;
    }
    if (fits13(m.imm)) {
      b32(f3i(3, rd, op3, base, m.imm));
      return;
    }
    set32(tmp(), (u64)m.imm);
    b32(f3(3, rd, op3, base, tmp()));
  }
  void ld(u32 op3, const MInst& m, bool fp) { mem(op3, fp ? fr(m.r[0]) : m.r[0], m.r[1], m); }
  void sto(u32 op3, const MInst& m, bool fp) { mem(op3, fp ? fr(m.r[1]) : m.r[1], m.r[0], m); }
  // MOVcc / FMOVcc condition fields: cc2 cc1 cc0 of icc, xcc, fcc0
  static u32 ccSel(u32 c) { return c & CC_F ? 0 : c & CC_X ? 6
                                                           : 4; }
  RIVR_NOINLINE void movcc(u32 d, u32 c, u32 rs2, bool imm) {
    u32 s = ccSel(c);
    b32(f3(2, d, 0x2c, 0, 0) | (s >> 2) << 18 | (c & 15) << 14 | (imm ? 1u << 13 : 0) | (s & 3) << 11 | (rs2 & (imm ? 0x7ff : 31)));
  }
  void movr(u32 d, u32 rc, u32 rs1, u32 rs2, bool imm) {
    b32(f3(2, d, 0x2f, rs1, 0) | (imm ? 1u << 13 : 0) | (rc & 7) << 10 | (rs2 & (imm ? 0x3ff : 31)));
  }
  void fmovcc(u32 d, u32 c, u32 rs2, bool single) {
    b32(f3(2, d, 0x35, 0, rs2) | (c & 15) << 14 | ccSel(c) << 11 | (single ? 1u : 2u) << 5);
  }
  RIVR_NOINLINE void fmov(u32 d, u32 s, bool single) {
    if (d == s)
      return;
    if (single || isa9) {
      b32(fpop(0x34, single ? 0x01 : 0x02, d, 0, s));
      return;
    }
    b32(fpop(0x34, 0x01, d, 0, s));
    b32(fpop(0x34, 0x01, d + 1, 0, s + 1));
  }
  // single operations, doubles on V8 by their high half and a move of the low one
  RIVR_NOINLINE void funary(u32 opfs, const MInst& m) {
    u32 d = fr(m.r[0]), a = fr(m.r[1]);
    if (m.imm || isa9) {
      b32(fpop(0x34, opfs + !m.imm, d, 0, a));
      return;
    }
    b32(fpop(0x34, opfs, d, 0, a));
    if (d != a)
      b32(fpop(0x34, 0x01, d + 1, 0, a + 1));
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    u32 d = m.r[0], a = m.r[1], b = m.r[2];
    enum : u8 { EF_ALU = 1,
                EF_LD,
                EF_ST,
                EF_FOP2,
                EF_FOP1,
                EF_FUNARY,
                EF_VIS3,
                EF_VIS1,
                EF_VIS_G0 };
    static constexpr EncTable16<OP_COUNT> encTab = {
        {ADD, 0x00, EF_ALU},
        {SUB, 0x04, EF_ALU},
        {AND, 0x01, EF_ALU},
        {OR, 0x02, EF_ALU},
        {XOR, 0x03, EF_ALU},
        {ANDN, 0x05, EF_ALU},
        {ORN, 0x06, EF_ALU},
        {XNOR, 0x07, EF_ALU},
        {SLL, 0x25, EF_ALU},
        {SRL, 0x26, EF_ALU},
        {SRA, 0x27, EF_ALU},
        {SLLX, 0x25 | 1u << 12, EF_ALU},
        {SRLX, 0x26 | 1u << 12, EF_ALU},
        {SRAX, 0x27 | 1u << 12, EF_ALU},
        {UMUL, 0x0a, EF_ALU},
        {SMUL, 0x0b, EF_ALU},
        {MULX, 0x09, EF_ALU},
        {UDIVX, 0x0d, EF_ALU},
        {SDIVX, 0x2d, EF_ALU},
        {ADDCC, 0x10, EF_ALU},
        {SUBCC, 0x14, EF_ALU},
        {ADDX, 0x08, EF_ALU},
        {SUBX, 0x0c, EF_ALU},
        {LDUB, 0x01, EF_LD},
        {LDSB, 0x09, EF_LD},
        {LDUH, 0x02, EF_LD},
        {LDSH, 0x0a, EF_LD},
        {LDUW, 0x00, EF_LD},
        {LDSW, 0x08, EF_LD},
        {LDX, 0x0b, EF_LD},
        {LDF, 0x20 | 0x100, EF_LD},
        {LDDF, 0x23 | 0x100, EF_LD},
        {PREFETCH, 0x2d | 0x200, EF_LD},
        {STB, 0x05, EF_ST},
        {STH, 0x06, EF_ST},
        {STW, 0x04, EF_ST},
        {STX, 0x0e, EF_ST},
        {STF, 0x24 | 0x100, EF_ST},
        {STDF, 0x27 | 0x100, EF_ST},
        {FADD, 0x41, EF_FOP2},
        {FSUB, 0x45, EF_FOP2},
        {FMUL, 0x49, EF_FOP2},
        {FDIV, 0x4d, EF_FOP2},
        {FSQRT, 0x29 | 0x2a << 8, EF_FOP1},
        {FITO, 0xc4 | 0xc8 << 8, EF_FOP1},
        {FXTO, 0x84 | 0x88 << 8, EF_FOP1},
        {FTOI, 0xd1 | 0xd2 << 8, EF_FOP1},
        {FTOX, 0x81 | 0x82 << 8, EF_FOP1},
        {FSTOD, 0xc9 | 0xc9 << 8, EF_FOP1},
        {FDTOS, 0xc6 | 0xc6 << 8, EF_FOP1},
        {FNEG, 0x05, EF_FUNARY},
        {FABS, 0x09, EF_FUNARY},
        {FPADD16, 0x050, EF_VIS3},
        {FPADD32, 0x052, EF_VIS3},
        {FPSUB16, 0x054, EF_VIS3},
        {FPSUB32, 0x056, EF_VIS3},
        {FAND, 0x070, EF_VIS3},
        {FOR, 0x07c, EF_VIS3},
        {FXOR, 0x06c, EF_VIS3},
        {FANDNOT2, 0x064, EF_VIS3},
        {FORNOT2, 0x076, EF_VIS3},
        {FXNOR, 0x072, EF_VIS3},
        {FALIGNDATA, 0x048, EF_VIS3},
        {FPMERGE, 0x04b, EF_VIS3},
        {BSHUFFLE, 0x04c, EF_VIS3},
        {FSLL16, 0x021, EF_VIS3},
        {FSRL16, 0x023, EF_VIS3},
        {FSRA16, 0x02b, EF_VIS3},
        {FSLL32, 0x025, EF_VIS3},
        {FSRL32, 0x027, EF_VIS3},
        {FSRA32, 0x02f, EF_VIS3},
        {FNOT1, 0x06a | 0x200, EF_VIS3},
        {UMULXHI, 0x016 | 0x400, EF_VIS3},
        {MOVXTOD, 0x118 | 0x200, EF_VIS1},
        {MOVWTOS, 0x119 | 0x200, EF_VIS1},
        {MOVDTOX, 0x110 | 0x400, EF_VIS1},
        {MOVSTOUW, 0x111 | 0x400, EF_VIS1},
        {LZCNT, 0x017, EF_VIS1},
        {ALIGNADDR, 0x018, EF_VIS_G0},
        {BMASK, 0x019, EF_VIS_G0},
    };
    if (m.op < OP_COUNT && encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (encTab.fmt[m.op]) {
      case EF_ALU: alu((v & 0xff) | (m.op <= XNOR && (m.aux & 1) ? 0x10u : 0u), m, v & ~0xffu); break;
      case EF_LD:
        if (v & 0x200)
          mem(v & 0xff, m.aux, d, m);
        else
          ld(v & 0xff, m, (v >> 8) != 0);
        break;
      case EF_ST: sto(v & 0xff, m, (v >> 8) != 0); break;
      case EF_FUNARY: funary(v, m); break;
      case EF_FOP2: b32(fpop(0x34, v + !m.imm, fr(d), fr(a), fr(b))); break;
      case EF_FOP1: b32(fpop(0x34, m.imm ? v & 0xff : v >> 8, fr(d), 0, fr(a))); break;
      case EF_VIS3: b32(fpop(0x36, v & 0x1ff, v & 0x400 ? d : fr(d), v & 0x400 ? a : fr(a), v & 0x200 ? 0 : v & 0x400 ? b
                                                                                                                      : fr(b)));
          break;
      case EF_VIS1: b32(fpop(0x36, v & 0x1ff, v & 0x200 ? fr(d) : d, 0, v & 0x400 ? fr(a) : a)); break;
      case EF_VIS_G0: b32(fpop(0x36, v, G0, d, G0)); break;
      }
      return;
    }
    switch (m.op) {
    // %y is the upper dividend word; V7 and V8 write it three instructions ahead
    case UDIV:
    case SDIV:
      b32(m.op == SDIV ? f3(2, 0, 0x30, m.r[3], G0) : f3(2, 0, 0x30, G0, G0));
      for (u32 k = 0; k < (isa9 ? 0u : 3u); k++)
        b32(NOP);
      b32(f3(2, d, m.op == SDIV ? 0x0f : 0x0e, a, b));
      break;
    case MULHU:
      b32(f3(2, G0, 0x0a, a, b));
      b32(f3(2, d, 0x28, 0, 0));  // rd %y
      break;
    case MULSCC:
      wrDelay(here);
      b32(f3(2, d, 0x24, a, b));
      break;
    case WRY:
      b32(f3(2, 0, 0x30, d, G0));
      wrAt = here;
      break;
    case RDY:
      wrDelay(here);
      b32(f3(2, d, 0x28, 0, 0));
      break;
    case MOVI: b32(f3i(2, d, 0x02, G0, m.imm)); break;
    case SETHI: b32(d << 25 | 4u << 22 | ((u32)m.imm & 0x3fffff)); break;
    case CMP:
      if (m.nu == 2)
        b32(f3(2, G0, 0x14, d, a));
      else
        b32(f3i(2, G0, 0x14, d, m.imm));
      break;
    // V9 conditional moves; V8 equality and unsigned order from the carry,
    // the rest over a branch whose delay slot sets 1
    case SETCC: {
      u32 c = (u32)m.imm;
      if (!(c & (CC_F | CC_X)) && (c & 15) == C_CS) {
        b32(f3i(2, d, 0x08, G0, 0));
        break;
      }
      if (!(c & (CC_F | CC_X)) && (c & 15) == C_CC) {
        b32(f3i(2, d, 0x0c, G0, -1));
        break;
      }
      if (isa9) {
        b32(f3i(2, d, 0x02, G0, 0));
        movcc(d, c, 1, true);
        break;
      }
      br(c, 12);
      b32(f3i(2, d, 0x02, G0, 1));
      b32(f3i(2, d, 0x02, G0, 0));
      break;
    }
    case MOVCC: {
      u32 c = (u32)m.imm & 0xff;
      if (m.imm & MOV_IMM) {
        if (d != a)
          b32(f3(2, d, 0x02, G0, a));
        movcc(d, c, m.aux, true);
        break;
      }
      if (d == a && d == b)
        break;
      if (d == a) {
        movcc(d, c ^ 8, b, false);
        break;
      }
      if (d != b)
        b32(f3(2, d, 0x02, G0, b));
      movcc(d, c, a, false);
      break;
    }
    case MOVR: {
      u32 rc = (u32)m.imm & 7, rz = a, ry = b;
      if (m.imm & MOV_IMM) {
        if (d != ry) {
          if (d == rz) {
            b32(f3(2, tmp(), 0x02, G0, rz));
            rz = tmp();
          }
          b32(f3(2, d, 0x02, G0, ry));
        }
        movr(d, rc, rz, m.aux, true);
        break;
      }
      u32 rx = m.r[3];
      if (d == rx && d == ry)
        break;
      if (d == rx) {
        movr(d, rc ^ 4, rz, ry, false);
        break;
      }
      if (d != ry) {
        if (d == rz) {
          b32(f3(2, tmp(), 0x02, G0, rz));
          rz = tmp();
        }
        b32(f3(2, d, 0x02, G0, ry));
      }
      movr(d, rc, rz, rx, false);
      break;
    }
    case FMOVCC: {
      u32 c = (u32)m.imm & 0xff;
      bool s = m.imm & 0x100;
      u32 fd = fr(d), fa = fr(a), fb = fr(b);
      if (fd == fa && fd == fb)
        break;
      if (fd == fa) {
        fmovcc(fd, c ^ 8, fb, s);
        break;
      }
      fmov(fd, fb, s);
      fmovcc(fd, c, fa, s);
      break;
    }
    // Oracle SPARC Architecture 2011, CBcond: c_hi (29), 1 (28), c_lo
    // (27:25), op2 3, cc2 (21: xcc), d10 (20:19, 12:5), rs1, i, rs2 or simm5
    case CBCOND: {
      i64 dd = dest(m) - here;
      u32 c = (u32)m.imm & 15, x = m.imm & CC_X ? 1u << 21 : 0;
      if (st == 0) {
        u32 w = (u32)(dd >> 2) & 0x3ff;
        b32((c >> 3) << 29 | 1u << 28 | (c & 7) << 25 | 3u << 22 | x | (w >> 8) << 19 | m.r[0] << 14 | (w & 0xff) << 5 |
            (m.nu == 2 ? m.r[1] : 1u << 13 | (m.aux & 31)));
        if (m.imm & CB_NOP)
          b32(NOP);
        break;
      }
      b32(m.nu == 2 ? f3(2, G0, 0x14, m.r[0], m.r[1]) : f3i(2, G0, 0x14, m.r[0], (i32)m.aux));
      if (st == 1) {
        br((u32)m.imm & (15 | CC_X), dd - 4);
        b32(NOP);
        break;
      }
      br(((u32)m.imm & (15 | CC_X)) ^ 8, 12);
      b32(NOP);
      ba(dd - 12, true);
      break;
    }
    case BPR: {
      i64 dd = dest(m) - here;
      if (st == 0) {
        bpr((u32)m.imm, d, dd, m.ds & DS_ANNUL);
        slotNop(m);
        break;
      }
      bpr((u32)m.imm ^ 4, d, m.ds & DS_ANNUL ? 16 : 12);
      b32(NOP);
      ba(dd - 8, !(m.ds & DS_SLOT));
      break;
    }
    case BICC: {
      i64 dd = dest(m) - here;
      if (st == 0) {
        br((u32)m.imm, dd, m.ds & DS_ANNUL);
        slotNop(m);
        break;
      }
      // the inverted condition skips a jump, annulled or onto the
      // instruction in its slot, past a target's copy
      br((u32)m.imm ^ 8, m.ds & DS_ANNUL ? 16 : 12);
      b32(NOP);
      ba(dd - 8, !(m.ds & DS_SLOT));
      break;
    }
    // FMAf (Oracle SPARC Architecture 2011): op3 0x37, rs3 (13:9), opf_low (8:5)
    case FMADD: {
      u32 neg = (u32)m.imm >> 1, hi = (neg & 1) << 1 | (neg >> 1);
      u32 opf = hi << 2 | (m.imm & 1 ? 1u : 2u);
      b32(2u << 30 | fr(d) << 25 | 0x37u << 19 | fr(a) << 14 | fr(m.r[3]) << 9 | opf << 5 | fr(b));
      break;
    }
    // V8 needs an instruction between fcmp and the branch on its result
    case FCMP:
      b32(fpop(0x35, m.imm ? 0x51 : 0x52, 0, fr(d), fr(a)));
      if (!isa9)
        b32(NOP);
      break;
    // Linux: the carry flags an error with a positive errno, negated in
    // the annulled delay slot of the branch taken on errors only (V9 64-bit
    // processes: the carry of xcc, as glibc tests it)
    case TA:
      b32(0x91d02000 | (v9 ? 0x6d : 0x10));
      if (!T.krnl) {
        br(C_CS | (v9 ? CC_X : 0), 8, true);
        b32(f3(2, O0, 0x04, G0, O0));
      }
      break;
    // V9 flushw; V8 Linux's ST_FLUSH_WINDOWS trap (ta 3)
    case FLUSHW: b32(isa9 ? 0x81580000 : 0x91d02003); break;
    case SAVE:
      if (fits13(m.imm)) {
        b32(f3i(2, SP, 0x3c, SP, m.imm));
        break;
      }
      set32(G1, (u64)-m.imm);
      b32(f3(2, G1, 0x04, G0, G1));
      b32(f3(2, SP, 0x3c, SP, G1));
      break;
    case P_MV:
      if (d != a)
        b32(f3(2, d, 0x02, G0, a));
      break;
    case P_FMV: {
      u32 fd = fr(d, m.imm & FMV_ODDDST), fa = fr(a, m.imm & FMV_ODDSRC);
      fmov(fd, fa, m.imm & FMV_SINGLE);
      break;
    }
    // absolute; pic PC-relative: V8 call .+8 puts the PC into %o7, the
    // offset added to it, V9 rd %pc and a sign extended 32-bit offset
    case P_LA:
    case P_LAF: {
      u8 sk = m.op == P_LAF ? (u8)RS_FUNC : (u8)RS_DATA;
      if (!v9 && T.pic) {
        b32(1u << 30 | 2);
        reloc(REL_PC22_PC10, sk, m.sym);
        b32(d << 25 | 4u << 22);
        b32(f3i(2, d, 0x02, d, 0));
        b32(f3(2, d, 0x00, d, O7));
        break;
      }
      if (!T.pic) {
        absAddr(d, a, sk, m.sym, 0);
        break;
      }
      b32(f3(2, d, 0x28, 5, 0));
      reloc(REL_PC22_PC10, sk, m.sym);
      b32(a << 25 | 4u << 22);
      b32(f3i(2, a, 0x02, a, 0));
      b32(f3i(2, a, 0x27, a, 0));
      b32(f3(2, d, 0x00, d, a));
      break;
    }
    case P_LAB: {
      if (!v9 && T.pic) {
        u32 off = (u32)(dest(m) - here);
        b32(1u << 30 | 2);
        b32(d << 25 | 4u << 22 | off >> 10);
        b32(f3i(2, d, 0x02, d, off & 0x3ff));
        b32(f3(2, d, 0x00, d, O7));
        break;
      }
      if (!T.pic) {
        absAddr(d, a, RS_FUNC, f.index, dest(m));
        break;
      }
      u64 off = (u64)(dest(m) - here);
      b32(f3(2, d, 0x28, 5, 0));
      b32(a << 25 | 4u << 22 | (u32)((off >> 10) & 0x3fffff));
      b32(f3i(2, a, 0x02, a, (i64)(off & 0x3ff)));
      b32(f3i(2, a, 0x27, a, 0));
      b32(f3(2, d, 0x00, d, a));
      break;
    }
    case P_J: ba(dest(m) - here, !(m.ds & DS_SLOT)); break;
    case P_JR:
      b32(f3i(2, G0, 0x38, d, 0));
      slotNop(m);
      break;
    case P_CALL:
    case P_CALLR:
      if (m.op == P_CALL) {
        reloc(REL_WDISP30, RS_FUNC, m.sym);
        b32(1u << 30);
      } else
        b32(f3i(2, O7, 0x38, d, 0));
      slotNop(m);
      // V8 aggregate results: the callee returns past unimp size
      if (m.imm & CALL_AGG)
        b32((u32)m.imm & 0xfff);
      break;
    case P_TAIL:
      if (m.imm & RET_LEAF)
        b32(f3(2, G1, 0x02, G0, O7));
      reloc(REL_WDISP30, RS_FUNC, m.sym);
      b32(1u << 30);
      b32(m.imm & RET_LEAF ? f3(2, O7, 0x02, G0, G1) : f3(2, G0, 0x3d, G0, G0));
      break;
    case P_RET: {
      i64 to = m.imm & RET_AGG ? 12 : 8;
      if (m.imm & RET_LEAF) {
        b32(f3i(2, G0, 0x38, O7, to));
        slotNop(m);
        break;
      }
      b32(f3i(2, G0, 0x38, I7, to));
      if (m.imm & RET_MV)
        b32(f3(2, O0, 0x3d, G0, m.r[0]));
      else if (m.imm & RET_IMM)
        b32(f3i(2, O0, 0x3d, G0, m.coff));
      else
        b32(f3(2, G0, 0x3d, G0, G0));  // restore
      break;
    }
    case P_ENTRY: break;
    case FPCMP: b32(fpop(0x36, (u32)m.imm, d, fr(a), fr(b))); break;
    // fmovrdz / fmovrdnz (rcond 1 / 5, opf_low 6)
    case FMOVRZ: {
      u32 fd = fr(d), fx = fr(a), fy = fr(b), k = m.r[3];
      if (fd == fy) {
        if (fd != fx)
          b32(fpop(0x35, 5u << 5 | 6, fd, k, fx));
        break;
      }
      fmov(fd, fx, false);
      b32(fpop(0x35, 1u << 5 | 6, fd, k, fy));
      break;
    }
    case WRGSR: b32(f3i(2, 19, 0x30, G0, m.imm)); break;
    case FEXPAND: b32(fpop(0x36, 0x04d, fr(d), 0, fr(a, m.imm != 0))); break;
    case FPACK16: b32(fpop(0x36, 0x03b, fr(d, m.imm != 0), 0, fr(a))); break;
    case POPC: b32(2u << 30 | d << 25 | 0x2eu << 19 | a); break;
    case FZERO: b32(fpop(0x36, 0x060 + (u32)m.imm, fr(d), 0, 0)); break;
    }
  }
};
}  // namespace

void SPARC::emit(MFunc& f, Obj& o) {
  SparcEmitter e(*this, f, o);
  e.run();
}

// a frame for main (its window's save area and argument words), the
// exit code main's result (V8 i64: the low word); argc is the word above
// the entry's register window save area (V9: past the stack bias), argv
// follows it, set in the call's delay slot
void SPARC::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  auto put = [&](u32 w) { putN(o.text, w, 4, true); };
  o.startOff = o.text.n;
  i64 argc = v9 ? 2047 + 128 : 64, frame = v9 ? 192 : 96;
  if (krnl) {
    if (args)
      put(f3i(3, O0, 0x0b, SP, argc));  // ldx [sp + argc], o0
    put(f3i(2, SP, 0x00, SP, -frame));
    o.relocs.push(Reloc{o.text.n, REL_WDISP30, RS_FUNC, mainIdx, 0});
    put(1u << 30);
    put(args ? f3i(2, O0 + 1, 0x00, SP, frame + argc + 8) : NOP);
    // Save main's return code in %g2 (0 if void)
    if (mainTy == IT_VOID)
      put(f3i(2, G2, 0x02, G0, 0));
    else
      put(f3(2, G2, 0x02, G0, O0));  // mov %o0, %g2
    // Compute 64-byte-aligned 1344-byte abi::IoRing on stack (unbiased %o0 = ((%sp + 2047) - 1344) & ~63)
    static constexpr u32 krnlExit[] = {
        f3i(2, O0, 0x00, SP, 2047 - 1344),
        f3i(2, O0, 0x01, O0, -64),
        f3i(2, G3, 0x02, G0, 0),
        f3i(2, G4, 0x02, G0, 1344),
        f3(3, G0, 0x04, O0, G3),
        f3i(2, G3, 0x00, G3, 4),
        f3(2, G0, 0x14, G3, G4),
        0x12600000u | (((u32)(-3)) & 0x7FFFFu),
        NOP,
        f3i(2, G3, 0x02, G0, 1),
        f3i(3, G3, 0x04, O0, 4),
        f3i(2, G3, 0x02, G0, 16),
        f3i(3, G3, 0x04, O0, 16),
        f3i(2, G3, 0x02, G0, 15),
        f3i(3, G3, 0x04, O0, 20),
        f3i(2, G3, 0x02, G0, 5),
        f3i(3, G3, 0x05, O0, 64),
        f3i(3, G2, 0x04, O0, 92),
        f3i(2, O0 + 1, 0x02, G0, 0),
        f3i(2, G1, 0x02, G0, 1),
        0x91d0206du,
        0x10800000u,
        NOP,
    };
    putWords(o.text, krnlExit, true);
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (args)
    put(f3i(3, O0, v9 ? 0x0b : 0x00, SP, argc));  // ldx/ld [sp + argc], o0
  put(f3i(2, SP, 0x00, SP, -frame));
  o.relocs.push(Reloc{o.text.n, REL_WDISP30, RS_FUNC, mainIdx, 0});
  put(1u << 30);
  put(args ? f3i(2, O0 + 1, 0x00, SP, frame + argc + (v9 ? 8 : 4)) : NOP);  // add sp, argv, o1
  if (mainTy == IT_I64 && !v9)
    put(f3(2, O0, 0x02, G0, O0 + 1));
  if (mainTy == IT_VOID)
    put(f3i(2, O0, 0x02, G0, 0));
  put(f3i(2, G1, 0x02, G0, 1));
  put(0x91d02000 | (v9 ? 0x6d : 0x10));
  o.startSize = o.text.n - o.startOff;
}

void SPARC::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u32 a = (u32)getN(&o.text[r.off], 4, true);
  if (r.kind == REL_WDISP30) {
    i64 d = (i64)(S - P);
    if (v9 && (d < INT32_MIN || d > INT32_MAX))
      fatal("call relocation out of range");
    setN(&o.text[r.off], a | ((u32)(d >> 2) & 0x3fffffff), 4, true);
    return;
  }
  if (r.kind == REL_H44 || r.kind == REL_HH) {
    // the fields: imm22 at 0, simm13 at 4 and 12 (medmid); imm22 at 0 and 4,
    // simm13 at 8 and 20 (medany)
    bool hh = r.kind == REL_HH;
    if (!hh && S >> 44)
      fatal("data relocation out of range");
    u32 at[] = {0, 4, hh ? 8u : 12u, hh ? 20u : 0u};
    u32 v[] = {(u32)(hh ? S >> 42 : S >> 22) & 0x3fffff, (u32)(hh ? S >> 10 & 0x3fffff : S >> 12 & 0x3ff),
               (u32)(hh ? S >> 32 & 0x3ff : S & 0xfff), (u32)S & 0x3ff};
    for (u32 k = 0; k < countof(at) - !hh; k++)
      setN(&o.text[r.off + at[k]], (u32)getN(&o.text[r.off + at[k]], 4, true) | v[k], 4, true);
    return;
  }
  u64 v = S;
  if (r.kind == REL_HI22_LO10 && v9 && S >> 32)
    fatal("data relocation out of range");
  if (r.kind == REL_PC22_PC10) {
    // from the rd %pc before the sethi
    i64 d = (i64)(S - (P - 4));
    if (d < INT32_MIN || d > INT32_MAX)
      fatal("data relocation out of range");
    v = (u64)d;
  }
  u32 b = (u32)getN(&o.text[r.off + 4], 4, true);
  setN(&o.text[r.off], a | (u32)((v >> 10) & 0x3fffff), 4, true);
  setN(&o.text[r.off + 4], b | (u32)(v & 0x3ff), 4, true);
}

// R_SPARC_WDISP30, HI22 and LO10, PC22 and PC10 relative to the rd %pc;
// H44, M44, L44 and HH22, LM22, HM10, LO10 of the absolute forms
void SPARC::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (r.kind == REL_WDISP30) {
    out.push(ElfReloc{r.off, 7, 0, false});
    return;
  }
  if (r.kind == REL_PC22_PC10) {
    out.push(ElfReloc{r.off, 17, 4, false});
    out.push(ElfReloc{r.off + 4, 16, 8, false});
    return;
  }
  if (r.kind == REL_H44) {
    out.push(ElfReloc{r.off, 50, 0, false});
    out.push(ElfReloc{r.off + 4, 51, 0, false});
    out.push(ElfReloc{r.off + 12, 52, 0, false});
    return;
  }
  if (r.kind == REL_HH) {
    out.push(ElfReloc{r.off, 34, 0, false});
    out.push(ElfReloc{r.off + 4, 36, 0, false});
    out.push(ElfReloc{r.off + 8, 35, 0, false});
    out.push(ElfReloc{r.off + 20, 12, 0, false});
    return;
  }
  out.push(ElfReloc{r.off, 9, 0, false});
  out.push(ElfReloc{r.off + 4, 12, 0, false});
}

const char* SPARC::opName(u16 op) { return nthStr(names, op); }

const char* SPARC::regName(u32 r, char* buf) {
  if (r >= F0 && r < F0 + 32)
    snprintf(buf, REG_NAME_SIZE, "%%f%u", 2 * (r - F0));
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "%%%c%u", "goli"[r / 8], r % 8);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 SPARC::symKind(u16 op) {
  if (op == P_J || op == BICC || op == BPR || op == CBCOND || op == P_LAB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace sparc

Target* targetSPARC() { return new sparc::SPARC(false); }
Target* targetSPARC64() { return new sparc::SPARC(true); }
Target* targetSPARC64Krnl() { return new sparc::SPARC(true, true); }
