// rivr - Alpha frame layout, trap shadows, branch relaxation and binary encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Addresses come from gp, which a function that needs one computes at its
// entry: br gets the PC, ldah and lda add gp - PC (R_ALPHA_GPDISP), then
// each address is an ldah and an lda, or the access itself, of S - gp
// (GPRELHIGH, GPRELLOW). In rivr's own executables and the JIT, gp is the
// start of the text; the system linker places its own.
#include "alpha.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace alpha {

static constexpr char opNames[] =
    "lda\0"
    "ldah\0"
    "ldbu\0"
    "ldwu\0"
    "ldl\0"
    "ldq\0"
    "ldq_u\0"
    "lds\0"
    "ldt\0"
    "stb\0"
    "stw\0"
    "stl\0"
    "stq\0"
    "sts\0"
    "stt\0"
    "addl\0"
    "s4addl\0"
    "s8addl\0"
    "subl\0"
    "s4subl\0"
    "s8subl\0"
    "addq\0"
    "s4addq\0"
    "s8addq\0"
    "subq\0"
    "s4subq\0"
    "s8subq\0"
    "cmpeq\0"
    "cmplt\0"
    "cmple\0"
    "cmpult\0"
    "cmpule\0"
    "and\0"
    "bic\0"
    "bis\0"
    "ornot\0"
    "xor\0"
    "eqv\0"
    "sll\0"
    "srl\0"
    "sra\0"
    "zapnot\0"
    "extql\0"
    "extqh\0"
    "mull\0"
    "mulq\0"
    "umulh\0"
    "sextb\0"
    "sextw\0"
    "ftoit\0"
    "ftois\0"
    "ctlz\0"
    "minsb8\0"
    "minsw4\0"
    "minub8\0"
    "minuw4\0"
    "maxub8\0"
    "maxuw4\0"
    "maxsb8\0"
    "maxsw4\0"
    "cmoveq\0"
    "cmovne\0"
    "cmovlt\0"
    "cmovge\0"
    "cmovle\0"
    "cmovgt\0"
    "cmovlbs\0"
    "cmovlbc\0"
    "adds/su\0"
    "subs/su\0"
    "muls/su\0"
    "divs/su\0"
    "addt/su\0"
    "subt/su\0"
    "mult/su\0"
    "divt/su\0"
    "cmpteq/su\0"
    "cmptlt/su\0"
    "cmptle/su\0"
    "cvttq/svc\0"
    "cvtqs\0"
    "cvtqt\0"
    "cvtts/su\0"
    "cvtst/s\0"
    "sqrts/su\0"
    "sqrtt/su\0"
    "cpys\0"
    "cpysn\0"
    "itofs\0"
    "itoft\0"
    "beq\0"
    "bne\0"
    "blt\0"
    "bge\0"
    "ble\0"
    "bgt\0"
    "blbc\0"
    "blbs\0"
    "fbeq\0"
    "fbne\0"
    "trapb\0"
    "mov\0"
    "fmov\0"
    "entry\0"
    "ret\0"
    "br\0"
    "bsr\0"
    "jsr\0"
    "br\0"
    "jmp\0"
    "la\0"
    "laf\0"
    "gp\0"
    "lab\0"
    "callsys\0"
    "fset\0"
    "ufloat\0"
    "keep\0"
    "prefetch\0";
static_assert(countStrs(opNames) == OP_COUNT, "opNames out of sync");

const OpInfo info[OP_COUNT] = {
    {F_MEM, 0x08, 0},
    {F_MEM, 0x09, 0},
    {F_MEM, 0x0A, 0},
    {F_MEM, 0x0C, 0},
    {F_MEM, 0x28, 0},
    {F_MEM, 0x29, 0},
    {F_MEM, 0x0B, 0},
    {F_MEM, 0x22, 0},
    {F_MEM, 0x23, 0},
    {F_MEM, 0x0E, 0},
    {F_MEM, 0x0D, 0},
    {F_MEM, 0x2C, 0},
    {F_MEM, 0x2D, 0},
    {F_MEM, 0x26, 0},
    {F_MEM, 0x27, 0},
    {F_OPR, 0x10, 0x00},
    {F_OPR, 0x10, 0x02},
    {F_OPR, 0x10, 0x12},
    {F_OPR, 0x10, 0x09},
    {F_OPR, 0x10, 0x0B},
    {F_OPR, 0x10, 0x1B},
    {F_OPR, 0x10, 0x20},
    {F_OPR, 0x10, 0x22},
    {F_OPR, 0x10, 0x32},
    {F_OPR, 0x10, 0x29},
    {F_OPR, 0x10, 0x2B},
    {F_OPR, 0x10, 0x3B},
    {F_OPR, 0x10, 0x2D},
    {F_OPR, 0x10, 0x4D},
    {F_OPR, 0x10, 0x6D},
    {F_OPR, 0x10, 0x1D},
    {F_OPR, 0x10, 0x3D},
    {F_OPR, 0x11, 0x00},
    {F_OPR, 0x11, 0x08},
    {F_OPR, 0x11, 0x20},
    {F_OPR, 0x11, 0x28},
    {F_OPR, 0x11, 0x40},
    {F_OPR, 0x11, 0x48},
    {F_OPR, 0x12, 0x39},
    {F_OPR, 0x12, 0x34},
    {F_OPR, 0x12, 0x3C},
    {F_OPR, 0x12, 0x31},
    {F_OPR, 0x12, 0x36},
    {F_OPR, 0x12, 0x7A},
    {F_OPR, 0x13, 0x00},
    {F_OPR, 0x13, 0x20},
    {F_OPR, 0x13, 0x30},
    {F_OPR, 0x1C, 0x00},
    {F_OPR, 0x1C, 0x01},
    {F_OPR, 0x1C, 0x70},
    {F_OPR, 0x1C, 0x78},
    {F_OPR, 0x1C, 0x32},
    {F_OPR, 0x1C, 0x38},
    {F_OPR, 0x1C, 0x39},
    {F_OPR, 0x1C, 0x3A},
    {F_OPR, 0x1C, 0x3B},
    {F_OPR, 0x1C, 0x3C},
    {F_OPR, 0x1C, 0x3D},
    {F_OPR, 0x1C, 0x3E},
    {F_OPR, 0x1C, 0x3F},
    {F_CMOV, 0x11, 0x24},
    {F_CMOV, 0x11, 0x26},
    {F_CMOV, 0x11, 0x44},
    {F_CMOV, 0x11, 0x46},
    {F_CMOV, 0x11, 0x64},
    {F_CMOV, 0x11, 0x66},
    {F_CMOV, 0x11, 0x14},
    {F_CMOV, 0x11, 0x16},
    // function codes with the trap qualifiers: /SU 0x500, /S 0x400, /SVC (chopped) 0x500 | 0x02F
    {F_FOP, 0x16, 0x580},
    {F_FOP, 0x16, 0x581},
    {F_FOP, 0x16, 0x582},
    {F_FOP, 0x16, 0x583},
    {F_FOP, 0x16, 0x5A0},
    {F_FOP, 0x16, 0x5A1},
    {F_FOP, 0x16, 0x5A2},
    {F_FOP, 0x16, 0x5A3},
    {F_FOP, 0x16, 0x5A5},
    {F_FOP, 0x16, 0x5A6},
    {F_FOP, 0x16, 0x5A7},
    {F_FOP, 0x16, 0x52F},
    {F_FOP, 0x16, 0x0BC},
    {F_FOP, 0x16, 0x0BE},
    {F_FOP, 0x16, 0x5AC},
    {F_FOP, 0x16, 0x6AC},
    {F_FOP, 0x14, 0x58B},
    {F_FOP, 0x14, 0x5AB},
    {F_FOP, 0x17, 0x020},
    {F_FOP, 0x17, 0x021},
    {F_FOP, 0x14, 0x004},
    {F_FOP, 0x14, 0x024},
    {F_BR, 0x39, 0},
    {F_BR, 0x3D, 0},
    {F_BR, 0x3A, 0},
    {F_BR, 0x3E, 0},
    {F_BR, 0x3B, 0},
    {F_BR, 0x3F, 0},
    {F_BR, 0x38, 0},
    {F_BR, 0x3C, 0},
    {F_BR, 0x31, 0},
    {F_BR, 0x35, 0},
    {F_MISC, 0x18, 0x0000},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
    {F_P, 0, 0},
};

static const char* intNames[] = {
    "v0",
    "t0",
    "t1",
    "t2",
    "t3",
    "t4",
    "t5",
    "t6",
    "t7",
    "s0",
    "s1",
    "s2",
    "s3",
    "s4",
    "s5",
    "fp",
    "a0",
    "a1",
    "a2",
    "a3",
    "a4",
    "a5",
    "t8",
    "t9",
    "t10",
    "t11",
    "ra",
    "pv",
    "at",
    "gp",
    "sp",
    "zero",
};

bool Alpha::enableExt(std::string_view name) {
  // FIX: square root, moves between the register files; CIX: ctlz;
  // MVI: byte/halfword vector min/max/usat; prefetch: loads to $31/$f31
  static const ExtEntry exts[] = {
      {"fix", EXT_FIX, FT_FSQRT | FT_FMOVE},
      {"cix", EXT_CIX, FT_CLZ},
      {"mvi", EXT_MVI, FT_VEC},
      {"prefetch", 0, FT_PREFETCH},
  };
  if (!enableExtTable(name, exts, countof(exts)))
    return false;
  if (ext & EXT_MVI) {
    vec.bytes = vec.align = 8;
    vec.realign = true;
    vec.regs = 16;
    vec.caps[0] = VC_LOGIC | VC_SMIN | VC_UMIN | VC_USAT;
    vec.caps[1] = VC_LOGIC | VC_SMIN | VC_UMIN | VC_USAT;
    vec.caps[2] = VC_LOGIC;
  }
  return true;
}

bool Alpha::machineOption(std::string_view name) {
  if (name == "ieee")
    ieee = true;
  else if (name == "no-ieee")
    ieee = false;
  else
    return false;
  return true;
}

Alpha::Alpha() {
  name = "alpha";
  elfMachine = 0x9026;  // EM_ALPHA
  dwarfSP = SP;
  dwarfRA = RA;
  abiExt = ABI_EXT_SEXT32;
  cc = CC_ALPHA;
  shAdd = shSub = 0xc;                      // s4addq, s8addq, s4subq, s8subq
  features = FT_MUL | FT_SELECT | FT_FDIV;  // EV56: no division, FIX adds sqrt and register moves
  elfAbs32 = 1;                             // R_ALPHA_REFLONG
  elfAbsWord = 2;                           // R_ALPHA_REFQUAD
  elfRelative = 27;                         // R_ALPHA_RELATIVE (glibc adds the base to the word, the addend unused)
  hashEnt = 8;                              // BFD's alpha_elf_size_info, glibc's Elf_Symndx of Linux/Alpha
  pageSize = 8192;
  // the 21164's 32-byte Dcache blocks (21164 Hardware Reference Manual 2.1.6.1)
  prefetchAhead = 256;
  prefetchLine = 32;
  baseAddr = 0x120000000;
  schedModel = "ev5";
  // temporaries, v0, the arguments last first, then the callee saved
  static constexpr u8 order[] = {1, 2, 3, 4, 5, 6, 7, 8, 24, 25, 27, 0, 21, 20, 19, 18, 17, 16,
                                 9, 10, 11, 12, 13, 14, 15};
  initRegs(RC_INT, order, countof(order), 0, T8, T9, 3);
  for (u32 r : {0, 1, 2, 3, 4, 5, 6, 7, 8, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 27})
    ri.callerSaved.set(r);
  for (u32 r = S0; r <= S6; r++)
    ri.calleeSaved.set(r);
  // $f28 is the emitter's, $f29 and $f30 the spill scratch, $f31 zero
  static constexpr u8 forder[] = {10, 11, 12, 13, 14, 15, 22, 23, 24, 25, 26, 27, 1, 0, 21, 20, 19, 18, 17, 16,
                                  2, 3, 4, 5, 6, 7, 8, 9};
  // not the float ones: finalize drops their frame loads before P_KEEP as spill reloads
  initRegs(RC_FP, forder, countof(forder), F0, FS0, FS1, 0);
  for (u32 r = 0; r < 32; r++) {
    ri.cls[F0 + r] = RC_FP;
    if (r >= 2 && r <= 9)
      ri.calleeSaved.set(F0 + r);
    else if (r < 31)
      ri.callerSaved.set(F0 + r);
  }
}

void Alpha::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  static constexpr u8 regs[] = {A0, A0 + 1, A0 + 2, A0 + 3, A0 + 4, A0 + 5, V0, 0,
                                FA0, FA0 + 1, FA0 + 2, FA0 + 3, FA0 + 4, FA0 + 5, F0, F1};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0xff7fu};
  if (stdOperands(m, co, uses, defs, clobber))
    return;
  // the kernel keeps the saved registers, gp and ra, not the temporaries
  if (m.op == P_SYS) {
    uses.push(V0);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(A0 + k);
    for (u32 r = V0; r <= 8; r++)
      defs.push(r);
    for (u32 r = A0; r <= 25; r++)
      defs.push(r);
    defs.push(PV);
  }
}

// the classes of the 21164's pipes (its Hardware Reference Manual, table
// 2-8): shifts, byte operations, stores and the multiplier E0, adds, logic,
// compares, cmov and loads either integer pipe; pseudo operations with
// branches and calls are barriers
void Alpha::schedInfo(const MInst& m, SchedInfo& s) {
  static constexpr SchedTable<OP_COUNT> tbl = {
      {LDBU, scLd(OC_LOAD, 1)},
      {LDWU, scLd(OC_LOAD, 2)},
      {LDL, scLd(OC_LOAD, 3)},
      {LDQ, scLd(OC_LOAD, 4)},
      {LDQ_U, scLd(OC_LOAD, 0)},
      {LDS, scLd(OC_FLOAD, 3)},
      {LDT, scLd(OC_FLOAD, 4)},
      {STB, scSt(OC_STORE, 1)},
      {STW, scSt(OC_STORE, 2)},
      {STL, scSt(OC_STORE, 3)},
      {STS, scSt(OC_STORE, 3)},
      {STQ, scSt(OC_STORE, 4)},
      {STT, scSt(OC_STORE, 4)},
      {SLL, scOp(OC_SHIFT)},
      {SRL, scOp(OC_SHIFT)},
      {SRA, scOp(OC_SHIFT)},
      {ZAPNOT, scOp(OC_SHIFT)},
      {EXTQL, scOp(OC_SHIFT)},
      {EXTQH, scOp(OC_SHIFT)},
      {SEXTB, scOp(OC_SHIFT)},
      {SEXTW, scOp(OC_SHIFT)},
      {MULL, scOp(OC_MUL)},
      {MULQ, scOp(OC_MUL64)},
      {UMULH, scOp(OC_MUL64)},
      {MULS, scOp(OC_FMUL)},
      {MULT, scOp(OC_FMUL)},
      {DIVS, scOp(OC_FDIV)},
      {DIVT, scOp(OC_FDIV)},
      {SQRTS, scOp(OC_FDIV)},
      {SQRTT, scOp(OC_FDIV)},
      {MINSB8, scOp(OC_VALU)},
      {MINSW4, scOp(OC_VALU)},
      {MINUB8, scOp(OC_VALU)},
      {MINUW4, scOp(OC_VALU)},
      {MAXUB8, scOp(OC_VALU)},
      {MAXUW4, scOp(OC_VALU)},
      {MAXSB8, scOp(OC_VALU)},
      {MAXSW4, scOp(OC_VALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {P_FMV, scOp(OC_FADD)},
      {LDA, scOp(OC_ALU)},
      {LDAH, scOp(OC_ALU)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  if (m.op == PREFETCH) {
    s.cls = OC_LOAD;
    s.addr = 1;
  } else if (m.op >= ADDL && m.op <= CMOVLBC)
    s.cls = OC_ALU;
  else if (m.op >= ADDS && m.op <= ITOFT)
    s.cls = OC_FADD;
}

MInst Alpha::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_FP ? LDT : LDQ, reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst Alpha::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_FP ? STT : STQ, SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool Alpha::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

static bool isStore(u16 op) { return op >= STB && op <= STT; }
static bool isLoad(u16 op) { return op >= LDBU && op <= LDT; }
// a memory access whose high part goes through $at: stores and float
// loads of globals or beyond 16-bit displacements
static bool usesAt(const MInst& m) {
  if (m.op == PREFETCH)
    return (m.flags & MF_DATA) || !fits16(m.imm);
  if (info[m.op].fmt != F_MEM || m.op == LDA || m.op == LDAH)
    return false;
  if (!(m.flags & MF_DATA) && fits16(m.imm))
    return false;
  return isStore(m.op) || m.op == LDS || m.op == LDT;
}
// instructions that transfer control or contain a branch
static bool control(u16 op) {
  return info[op].fmt == F_BR || op == P_J || op == P_CALL || op == P_CALLR || op == P_TAIL || op == P_RET || op == P_JR ||
         op == P_SYS || op == P_FSET || op == P_UFLOAT || op == P_GP || op == P_LAB;
}

// Software completion of IEEE exceptions (Alpha Architecture Handbook,
// 4.7.7.3): the shadow of a trapping
// operation, up to a trapb, holds no branch and writes no register twice
// nor one read in it; an operation that overwrites its own operand
// computes into $f28 and is closed at once.
void Alpha::trapShadows(MFunc& f) {
  Vec<u32> uses, defs;
  for (MBlock& b : f.blocks) {
    Vec<MInst> out;
    out.reserve(b.insts.n);
    bool open = false, memUsed = false;
    RegSet used, defd;
    auto close = [&](const MInst& at) {
      MInst& t = pushP(out, TRAPB);
      t.line = at.line;
      t.file = at.file;
      t.site = at.site;
      open = false;
    };
    for (MInst m : b.insts) {
      if ((m.flags & MF_DBG) || m.op == OP_TABLE) {
        out.push(m);
        continue;
      }
      bool clob = false;
      uses.clear();
      defs.clear();
      operands(m, uses, defs, clob);
      if (usesAt(m))
        defs.push(AT);
      if (open) {
        bool conflict = clob || control(m.op);
        for (u32 d : defs)
          conflict |= defd.has(d);
        if (!conflict) {
          for (u32 u : uses)
            used.set(u);
          for (u32 d : defs)
            defd.set(d);
          memUsed |= isLoad(m.op);
          for (u32 d : defs)
            conflict |= used.has(d);
          conflict |= isStore(m.op) && memUsed;
          if (!conflict) {
            out.push(m);
            continue;
          }
        }
        close(m);
      }
      if (!traps(m.op)) {
        out.push(m);
        continue;
      }
      if (m.r[0] == m.r[1] || m.r[0] == m.r[2]) {
        MInst c = mMV(m.r[0], FTMP);
        c.op = P_FMV;
        c.line = m.line;
        c.file = m.file;
        c.site = m.site;
        m.r[0] = FTMP;
        out.push(m);
        close(m);
        out.push(c);
        continue;
      }
      out.push(m);
      open = true;
      used = RegSet();
      defd = RegSet();
      for (u32 u : uses)
        used.set(u);
      for (u32 d : defs)
        defd.set(d);
      memUsed = false;
    }
    if (open)
      close(out.back());
    b.insts = std::move(out);
  }
}

void Alpha::finalize(MFunc& f) {
  // P_KEEP goes, with the reloads of its spilled operands into the scratch
  // registers right before it
  for (MBlock& b : f.blocks) {
    u32 k = 0;
    for (u32 j = 0; j < b.insts.n; j++) {
      const MInst& m = b.insts[j];
      if (m.op != P_KEEP) {
        b.insts[k++] = m;
        continue;
      }
      while (k && b.insts[k - 1].op == LDT && (b.insts[k - 1].flags & MF_FRAME) &&
             (b.insts[k - 1].r[0] == FS0 || b.insts[k - 1].r[0] == FS1))
        k--;
    }
    b.insts.resize(k);
  }
  // outgoing arguments, the return address and saved registers near sp,
  // then the slots
  FrameSpec spec;
  spec.sp = SP;
  spec.nPhys = NPHYS;
  spec.maxFrame = 0x7fff0000;
  spec.order = FO_RA_SAVED_SLOTS;
  FrameResult fr;
  layoutFrame(f, spec, fr);
  emitStandardFrame(f, fr, StdFrameOps{LDA, STQ, LDQ, STT, LDT, STQ, LDQ, P_RET, P_TAIL, SP, RA, false});
  if (ieee)
    trapShadows(f);
}

// --- encoding ---

static u32 mem(u32 opc, u32 ra, u32 rb, i64 disp) { return opc << 26 | (ra & 31) << 21 | (rb & 31) << 16 | ((u32)disp & 0xffff); }
static u32 bra(u32 opc, u32 ra, i64 words) { return opc << 26 | (ra & 31) << 21 | ((u32)words & 0x1fffff); }
static u32 opr(u32 opc, u32 fn, u32 ra, u32 rb, u32 rc) { return opc << 26 | (ra & 31) << 21 | (rb & 31) << 16 | fn << 5 | (rc & 31); }
static u32 opl(u32 opc, u32 fn, u32 ra, i64 lit, u32 rc) {
  return opc << 26 | (ra & 31) << 21 | ((u32)lit & 255) << 13 | 1u << 12 | fn << 5 | (rc & 31);
}
static u32 jmp(u32 fn, u32 ra, u32 rb, u32 hint) { return 0x1Au << 26 | (ra & 31) << 21 | (rb & 31) << 16 | fn << 14 | hint; }
static bool fits21(i64 words) { return words >= -(1 << 20) && words < (1 << 20); }
static const u32 OP_LDA = 0x08, OP_LDAH = 0x09, OP_BR = 0x30, OP_BSR = 0x34;

namespace {
struct AlphaEmitter : Emitter {
  bool ieee;
  AlphaEmitter(MFunc& fn, Obj& ob, bool i) : Emitter(fn, ob), ieee(i) {}
  u32 funcAlign() override { return 16; }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return info[m.op].fmt == F_BR; }
  void invert(MInst& m) override { m.op = (u16)(BEQ + ((m.op - BEQ) ^ 1)); }
  // 0: the direct branch (+-4 MB); 1: through $at (the inverted branch over it)
  u8 relax(const MInst& m, i64 d) override { return fits21((d - 4) >> 2) ? 0 : 1; }

  // d from the start of the sequence: br $at, ldah and lda of the rest, jmp
  RIVR_NOINLINE void longJump(i64 d) {
    i64 hi, lo;
    if (!hiLo(d - 4, hi, lo))
      fatal("branch out of range");
    b32(bra(OP_BR, AT, 0));
    b32(mem(OP_LDAH, AT, AT, hi));
    b32(mem(OP_LDA, AT, AT, lo));
    b32(jmp(0, ZERO, AT, 0));
  }
  // d = PC-relative address of block sym: br, ldah, lda
  RIVR_NOINLINE void blockAddr(u32 d, i64 dist) {
    i64 hi, lo;
    if (!hiLo(dist - 4, hi, lo))
      fatal("branch out of range");
    b32(bra(OP_BR, d, 0));
    b32(mem(OP_LDAH, d, d, hi));
    b32(mem(OP_LDA, d, d, lo));
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    const OpInfo& in = info[m.op];
    switch (in.fmt) {
    case F_MEM: {
      bool s = isStore(m.op);
      u32 ra = s ? m.r[1] : m.r[0], rb = s ? m.r[0] : m.r[1];
      // the high part in an integer load's (or lda's) destination, else $at
      u32 t = usesAt(m) ? (u32)AT : ra;
      if (m.flags & MF_DATA) {
        reloc(REL_GPREL_PAIR, RS_DATA, m.sym, m.imm);
        b32(mem(OP_LDAH, t, rb, 0));
        b32(mem(in.opc, ra, t, 0));
        break;
      }
      if (fits16(m.imm)) {
        b32(mem(in.opc, ra, rb, m.imm));
        break;
      }
      i64 hi, lo;
      if (m.op == LDAH || !hiLo(m.imm, hi, lo))
        fatal("internal: displacement %lld out of range", (long long)m.imm);
      b32(mem(OP_LDAH, t, rb, hi));
      b32(mem(in.opc, ra, t, lo));
      break;
    }
    case F_OPR:
      if (m.nu == 1)
        b32(opl(in.opc, in.fn, m.r[1], m.imm, m.r[0]));
      else
        b32(opr(in.opc, in.fn, m.r[1], m.r[2], m.r[0]));
      break;
    case F_CMOV:
      if (m.r[0] != m.r[m.nu])
        fatal("internal: conditional move operands differ");
      if (m.nu == 2)
        b32(opl(in.opc, in.fn, m.r[1], m.imm, m.r[0]));
      else
        b32(opr(in.opc, in.fn, m.r[1], m.r[2], m.r[0]));
      break;
    // without -mieee no /S, /U or /V qualifiers (cvttq/svc becomes cvttq/c)
    case F_FOP: b32(opr(in.opc, ieee || !traps(m.op) ? in.fn : in.fn & ~0x500u, m.r[1], m.r[2], m.r[0])); break;
    case F_BR: {
      i64 d = dest(m) - here;
      if (st == 0) {
        b32(bra(in.opc, m.r[0], (d - 4) >> 2));
        break;
      }
      b32(bra(info[BEQ + ((m.op - BEQ) ^ 1)].opc, m.r[0], 4));
      longJump(d - 4);
      break;
    }
    case F_MISC: b32(in.opc << 26 | ZERO << 21 | ZERO << 16 | in.fn); break;
    case F_P:
      switch (m.op) {
      case P_MV: b32(opr(0x11, 0x20, ZERO, m.r[1], m.r[0])); break;
      case P_FMV: b32(opr(0x17, 0x020, m.r[1], m.r[1], m.r[0])); break;
      case P_ENTRY: break;
      case P_RET: b32(jmp(2, ZERO, RA, 1)); break;
      // loads to $31 and $f31 signal no exceptions (Alpha Architecture
      // Handbook v4, 3.1.2, 3.1.3); the high part of an address in $at
      case PREFETCH: {
        u32 opc = m.aux ? 0x22 : 0x28, ra = m.aux ? FZERO : ZERO;
        i64 hi, lo;
        if (m.flags & MF_DATA) {
          reloc(REL_GPREL_PAIR, RS_DATA, m.sym, m.imm);
          b32(mem(OP_LDAH, AT, m.r[0], 0));
          b32(mem(opc, ra, AT, 0));
        } else if (fits16(m.imm)) {
          b32(mem(opc, ra, m.r[0], m.imm));
        } else {
          if (!hiLo(m.imm, hi, lo))
            fatal("internal: displacement %lld out of range", (long long)m.imm);
          b32(mem(OP_LDAH, AT, m.r[0], hi));
          b32(mem(opc, ra, AT, lo));
        }
        break;
      }
      case P_J: {
        i64 d = dest(m) - here;
        if (st == 0)
          b32(bra(OP_BR, ZERO, (d - 4) >> 2));
        else
          longJump(d);
        break;
      }
      case P_CALL:
        reloc(REL_BRADDR, RS_FUNC, m.sym);
        b32(bra(OP_BSR, RA, 0));
        break;
      case P_CALLR: b32(jmp(1, RA, m.r[0], 0)); break;
      case P_TAIL:
        reloc(REL_BRADDR, RS_FUNC, m.sym);
        b32(bra(OP_BR, ZERO, 0));
        break;
      case P_JR: b32(jmp(0, ZERO, m.r[0], 0)); break;
      case P_LA:
      case P_LAF:
        reloc(REL_GPREL_PAIR, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
        b32(mem(OP_LDAH, m.r[0], m.r[1], 0));
        b32(mem(OP_LDA, m.r[0], m.r[0], 0));
        break;
      // the br's PC is the ldah's address, which GPDISP refers to
      case P_GP:
        b32(bra(OP_BR, m.r[0], 0));
        reloc(REL_GPDISP, RS_FUNC, f.index);
        b32(mem(OP_LDAH, m.r[0], m.r[0], 0));
        b32(mem(OP_LDA, m.r[0], m.r[0], 0));
        break;
      case P_LAB: blockAddr(m.r[0], dest(m) - here); break;
      // a3 set: v0 holds the positive errno
      case P_SYS:
        b32(0x00000083);
        b32(opr(0x10, 0x29, ZERO, V0, AT));
        b32(opr(0x11, 0x26, A3, AT, V0));
        break;
      case P_FSET:
        b32(opl(0x11, 0x20, ZERO, 1, m.r[0]));
        b32(bra(m.imm ? 0x35 : 0x31, m.r[1], 1));
        b32(opr(0x11, 0x20, ZERO, ZERO, m.r[0]));
        break;
      // exact, so without trap qualifiers
      case P_UFLOAT:
        b32(bra(0x3E, m.r[1], 1));
        b32(opr(0x16, m.imm ? 0x080 : 0x0A0, m.r[0], m.r[0], m.r[0]));
        break;
      }
      break;
    }
  }
};
}  // namespace

void Alpha::emit(MFunc& f, Obj& o) {
  AlphaEmitter e(f, o, ieee);
  e.run();
}

// main (with argc and argv: the words at sp and above), its result to exit(2)
void Alpha::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  o.startOff = o.text.n;
  if (args) {
    put32(o.text, mem(0x29, A0, SP, 0));        // ldq a0, 0(sp): argc
    put32(o.text, mem(OP_LDA, A0 + 1, SP, 8));  // lda a1, 8(sp): argv
  }
  o.relocs.push(Reloc{o.text.n, REL_BRADDR, RS_FUNC, mainIdx, 0});
  put32(o.text, bra(OP_BSR, RA, 0));
  put32(o.text, opr(0x11, 0x20, ZERO, mainTy != IT_VOID ? V0 : ZERO, A0));
  put32(o.text, mem(OP_LDA, V0, ZERO, 1));
  put32(o.text, 0x00000083);
  o.startSize = o.text.n - o.startOff;
}

static void patch16(Obj& o, u32 off, i64 v) {
  u32 w = (u32)getN(&o.text[off], 4, false);
  setN(&o.text[off], (w & 0xffff0000) | ((u32)v & 0xffff), 4, false);
}

void Alpha::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  if (r.kind == REL_BRADDR) {
    i64 d = (i64)(S - (P + 4)) >> 2;
    if (!fits21(d))
      fatal("call relocation out of range");
    u32 w = (u32)getN(&o.text[r.off], 4, false);
    setN(&o.text[r.off], (w & ~0x1fffffu) | ((u32)d & 0x1fffff), 4, false);
    return;
  }
  // gp is the start of the text
  u64 gp = P - r.off;
  i64 v = r.kind == REL_GPDISP ? (i64)(gp - P) : (i64)(S - gp), hi, lo;
  if (!hiLo(v, hi, lo))
    fatal("data relocation out of range");
  patch16(o, r.off, hi);
  patch16(o, r.off + 4, lo);
}

const char* Alpha::opName(u16 op) { return nthStr(opNames, op); }

const char* Alpha::regName(u32 r, char* buf) {
  if (r < countof(intNames))
    return intNames[r];
  if (r < 64) {
    snprintf(buf, REG_NAME_SIZE, "$f%u", r - F0);
    return buf;
  }
  snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 Alpha::symKind(u16 op) {
  if (op == P_J || op == P_LAB || info[op].fmt == F_BR)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

// BRADDR for bsr; GPDISP from the ldah to its lda 4 bytes on; the gp
// relative pair of ldah and lda (or the access)
void Alpha::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (r.kind == REL_BRADDR) {
    out.push(ElfReloc{r.off, 7, 0, false});
    return;
  }
  if (r.kind == REL_GPDISP) {
    out.push(ElfReloc{r.off, 6, 4, false});
    return;
  }
  out.push(ElfReloc{r.off, 17, 0, false});
  out.push(ElfReloc{r.off + 4, 18, 0, false});
}

}  // namespace alpha

Target* targetAlpha() { return new alpha::Alpha(); }
