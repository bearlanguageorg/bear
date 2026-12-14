// rivr - i860 frame layout, branch range and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "i860.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace i860 {

static constexpr char names[] =
    "addu\0"
    "subu\0"
    "and\0"
    "or\0"
    "xor\0"
    "andnot\0"
    "shl\0"
    "shr\0"
    "shra\0"
    "addu\0"
    "and\0"
    "or\0"
    "xor\0"
    "subu\0"
    "shl\0"
    "shr\0"
    "shra\0"
    "rotr\0"
    "rotr\0"
    "li\0"
    "ld.b\0"
    "ld.s\0"
    "ld.l\0"
    "ld.bu\0"
    "ld.su\0"
    "fld.l\0"
    "fld.d\0"
    "fld.q\0"
    "ld.l\0"
    "st.b\0"
    "st.s\0"
    "st.l\0"
    "fst.l\0"
    "fst.d\0"
    "fst.q\0"
    "fmlow.dd\0"
    "ixfr\0"
    "fxfr\0"
    "ixfr.h\0"
    "fxfr.h\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "pfadd\0"
    "pfsub\0"
    "pfmul\0"
    "pfam\0"
    "pfsm\0"
    "loadkr\0"
    "fneg\0"
    "fabs\0"
    "fmov.sd\0"
    "fmov.ds\0"
    "vadd32\0"
    "vsub32\0"
    "vfadd\0"
    "vfsub\0"
    "vfmul\0"
    "vsplatf\0"
    "vfneg\0"
    "fzchks\0"
    "fzchkl\0"
    "fisub.dd\0"
    "ftrunc\0"
    "cmpbr\0"
    "bla\0"
    "bla.prime\0"
    "setcc\0"
    "trap\0"
    "mov\0"
    "fmov\0"
    "la\0"
    "laf\0"
    "lab\0"
    "ha\0"
    "br\0"
    "bri\0"
    "call\0"
    "calli\0"
    "tail\0"
    "ret\0"
    "entry\0"
    "cfi\0"
    "nop\0"
    "fnop\0"
    "dual.in\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

I860::I860() {
  name = "i860";
  is64 = false;
  elfMachine = 7;  // EM_860
  dwarfSP = SP;
  dwarfRA = R1;
  pageSize = 4096;
  baseAddr = 0x10000;
  elfAbs32 = elfAbsWord = 1;  // R_860_32
  elfRelative = 5;            // R_860_RELATIVE (the port's musl), with pic
  cc = CC_I860;
  // narrow arguments are not extended by gcc's callers or callees
  abiExt = ABI_EXT_NONE;
  // multiplication through the FP unit (fmlow), constant products as
  // shifts and adds; no division, square root or FP division instructions
  features = FT_MUL | FT_ROT32 | FT_FMOVE | FT_CLOOP | FT_INDEXED | FT_VEC;
  // vectors of 8 aligned bytes in FP pairs, each half on its own: word
  // lanes added and subtracted by the graphics unit (fiadd.ss, fisub.ss),
  // single lanes by the adder and multiplier; nothing else is lane-wise
  vec.bytes = 8;
  vec.align = 8;
  vec.regs = 8;
  vec.caps[1] = VC_UMIN;
  vec.caps[2] = VC_ADD | VC_UMIN;
  vec.caps[4] = VC_FADD | VC_FMUL;
  // bla's LCC: count >= 1 as a signed word, one flag that calls change
  cloop = CL_SIGNED | CL_NOCALL;
  // ld.x, fld and fst add an index register, unscaled; fld and fst pre-increment
  addr.index(1);
  addr.pre = addr.preReg = 0xcc;
  addr.updLo = -32768;
  addr.updHi = 32767;
  schedModel = "i860";
  mulDigits = 4;
  // r16-r27 caller saved, then r3-r15 callee saved; r28 and r29 spill
  // scratch, r1 the return address, r30 the thread pointer, r31 the encoder's
  for (u32 r = 16; r <= 27; r++)
    ri.order[RC_INT].push(r);
  for (u32 r = 15; r >= 3; r--)
    ri.order[RC_INT].push(r);
  for (u32 r : ri.order[RC_INT])
    ri.allocatable.set(r);
  ri.callerSaved.set(R1);
  for (u32 r = 16; r <= 31; r++)
    ri.callerSaved.set(r);
  for (u32 r = 3; r <= 15; r++)
    ri.calleeSaved.set(r);
  ri.scratch[RC_INT][0] = R28;
  ri.scratch[RC_INT][1] = R29;
  // pairs f8-f26 caller saved, f4 and f6 callee saved; f28 and f30 spill
  // scratch. f2 stays unused: MAME's fld.q into f0 loads nothing, so the
  // kernel's trap exit never restores f2/f3 (results the kernel emulated)
  for (u32 k = 0; k < 32; k++) {
    ri.cls[F0 + k] = RC_FP;
    if (k >= 8)
      ri.callerSaved.set(F0 + k);
  }
  for (u32 k = 8; k <= 26; k += 2)
    ri.order[RC_FP].push(F0 + k);
  for (u32 k = 2; k <= 6; k += 2)
    ri.calleeSaved.set(F0 + k);
  for (u32 k = 4; k <= 6; k += 2)
    ri.order[RC_FP].push(F0 + k);
  for (u32 r : ri.order[RC_FP])
    ri.allocatable.set(r);
  ri.scratch[RC_FP][0] = F0 + 28;
  ri.scratch[RC_FP][1] = F0 + 30;
  ri.scratchFree[RC_INT] = ri.scratchFree[RC_FP] = 3;
}

// division and square root: correctly rounded from multiplications and
// additions; the integer division from them
extern const char* i860Helpers;
const char* I860::helpers() { return i860Helpers; }

void I860::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  // aux bits 0-11 r16-r27, 12-19 the words f8-f15
  static constexpr u8 regs[] = {R16, R16 + 1, R16 + 2, R16 + 3, R16 + 4, R16 + 5,
                                R16 + 6, R16 + 7, R16 + 8, R16 + 9, R16 + 10, R16 + 11,
                                F8, F8, F8 + 2, F8 + 2, F8 + 4, F8 + 4, F8 + 6, F8 + 6};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0x55fffu};
  bool handled = stdOperands(m, co, uses, defs, clobber);
  // an odd single is the high word of a pair: written, the other half stays
  for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
    if (isFOdd(m.r[j])) {
      uses.push(m.r[j] - 1);
      if (j < m.nd)
        defs.push(m.r[j] - 1);
    }
  if (handled)
    return;
  switch (m.op) {
  case FLDQ: defs.push(m.r[0] + 2); break;
  case FSTQ: uses.push(m.r[1] + 2); break;
  // the kernel keeps every register but r16 (and r28 for a restart)
  case SYSCALL:
    for (u32 k = 0; k < m.aux; k++)
      uses.push(R16 + k);
    uses.push(R28);
    defs.push(R16);
    defs.push(R28);
    break;
  default: break;
  }
}

void I860::schedInfo(const MInst& m, SchedInfo& s) {
  static constexpr SchedTable<OP_COUNT> tbl = {
      {SHL, scOp(OC_SHIFT)},
      {SHR, scOp(OC_SHIFT)},
      {SHRA, scOp(OC_SHIFT)},
      {SHLI, scOp(OC_SHIFT)},
      {SHRI, scOp(OC_SHIFT)},
      {SHRAI, scOp(OC_SHIFT)},
      {ROTRI, scOp(OC_SHIFT)},
      {ROTR, scOp(OC_SHIFT)},
      {MUL, scOp(OC_MUL)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FCVTSD, scOp(OC_FADD)},
      {FCVTDS, scOp(OC_FADD)},
      {FTRUNC, scOp(OC_FADD)},
      {FMUL, scOp(OC_FMUL)},
      {VADD32, scOp(OC_VALU)},
      {VSUB32, scOp(OC_VALU)},
      {VSPLATF, scOp(OC_VALU)},
      {FZCHKS, scOp(OC_VALU)},
      {FZCHKL, scOp(OC_VALU)},
      {FISUB64, scOp(OC_VALU)},
      {P_FMV, scOp(OC_VALU)},
      {VFADD, scOp(OC_VFP)},
      {VFSUB, scOp(OC_VFP)},
      {VFMUL, scOp(OC_VFP)},
      {ADDU, scOp(OC_ALU)},
      {SUBU, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {ANDNOT, scOp(OC_ALU)},
      {ADDI, scOp(OC_ALU)},
      {ANDI, scOp(OC_ALU)},
      {ORI, scOp(OC_ALU)},
      {XORI, scOp(OC_ALU)},
      {SUBFI, scOp(OC_ALU)},
      {LI, scOp(OC_ALU)},
      {IXFR, scOp(OC_ALU)},
      {FXFR, scOp(OC_ALU)},
      {IXFRH, scOp(OC_ALU)},
      {FXFRH, scOp(OC_ALU)},
      {FNEG, scOp(OC_ALU)},
      {FABS, scOp(OC_ALU)},
      {VFNEG, scOp(OC_ALU)},
      {SETCC, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {P_LAB, scOp(OC_ALU)},
      {P_HA, scOp(OC_ALU)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  auto mem = [&](u8 cls, bool st, u8 bytes) {
    s.cls = cls;
    s.load = !st;
    s.store = st;
    s.bytes = (m.aux & AUX_UREG) ? 0 : bytes;
    if (m.aux & AUX_UPD) {
      s.base = st ? 1 : 2;
      s.addr = (u8)(1u << s.base | (m.aux & AUX_UREG ? 1u << 3 : 0));
      if (!st)
        s.defCls.push(OC_NONE);
      s.defCls.push(OC_ALU);
    } else {
      s.base = st ? 0 : 1;
      s.addr = (u8)(1u << s.base | (m.index ? 1u << m.index : 0));
    }
  };
  switch (m.op) {
  case LDB:
  case LDBU: mem(OC_LOAD, false, 1); break;
  case LDS:
  case LDSU: mem(OC_LOAD, false, 2); break;
  case LDL: mem(OC_LOAD, false, 4); break;
  case LDLX:
    mem(OC_LOAD, false, 4);
    s.addr |= 1u << 2;
    break;
  case FLDL: mem(OC_FLOAD, false, 4); break;
  case FLDD: mem(OC_FLOAD, false, 8); break;
  case FLDQ: mem(OC_FLOAD, false, 16); break;
  case STB: mem(OC_STORE, true, 1); break;
  case STS: mem(OC_STORE, true, 2); break;
  case STL: mem(OC_STORE, true, 4); break;
  case FSTL: mem(OC_FSTORE, true, 4); break;
  case FSTD: mem(OC_FSTORE, true, 8); break;
  case FSTQ: mem(OC_FSTORE, true, 16); break;
  default: break;
  }
}

MInst I860::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_INT ? LDL : isFOdd(reg) ? FLDL
                                                 : FLDD,
               reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst I860::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_INT ? STL : isFOdd(reg) ? FSTL
                                                 : FSTD,
               SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool I860::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// r0..r31 are 0..31, f0..f31 32..63 (gcc's numbers)
u32 I860::dwarfReg(u32 r) { return r; }

// The frame from sp up: outgoing arguments, slots, callee saved registers
// (pairs with fst.d), r1; 16-byte aligned. The CFA is the incoming sp.
void I860::finalize(MFunc& f) {
  i64 off = alignUp(f.outArgs, 8);
  for (MSlot& s : f.slots) {
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
  }
  Vec<std::pair<u32, i64>> saved;
  bool fpQuad = f.usedRegs.has(F0 + 4) && f.usedRegs.has(F0 + 6);
  for (u32 r = 0; r < NPHYS; r++) {
    if (!ri.calleeSaved.has(r) || !f.usedRegs.has(r))
      continue;
    u32 sz = ri.cls[r] == RC_FP ? 8 : 4;
    u32 al = fpQuad && r == F0 + 4 ? 16 : sz;
    off = alignUp(off, al);
    saved.push(std::make_pair(r, off));
    off += sz;
  }
  i64 raOff = -1;
  if (f.hasCalls) {
    raOff = off;
    off += 4;
  }
  i64 F = alignUp(off, 16);
  if (F > INT32_MAX - 0x10000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F)
    computeFrameNeed(f, SP, saved, need);
  patchFrame(f, F, MF_HERE | MF_DBG | MF_DATA | MF_VOL);
  if (!F)
    return;
  auto cfiReg = [&](Vec<MInst>& out, u32 r, i64 at, bool save) {
    MInst c = mP(P_CFI);
    out.push(save ? cfiSave(c, dwarfReg(r), at - F) : cfiRestore(c, dwarfReg(r)));
  };
  Vec<MInst> pro, epi;
  markCfiDef(pushI(pro, ADDI, SP, SP, -F), F);
  if (raOff >= 0)
    markCfiSave(pushS(pro, STL, SP, R1, raOff), dwarfReg(R1), raOff - F);
  for (u32 k = 0; k < saved.n; k++) {
    auto& s = saved[k];
    if (fpQuad && s.first == F0 + 4) {
      markCfiSave(pushS(pro, FSTQ, SP, s.first, s.second), dwarfReg(s.first), s.second - F);
      for (u32 j = 1; j < 4; j++)
        cfiReg(pro, s.first + j, s.second + 4 * (i64)j, true);
      k++;
      continue;
    }
    bool fpr = ri.cls[s.first] == RC_FP;
    markCfiSave(pushS(pro, fpr ? FSTD : STL, SP, s.first, s.second), dwarfReg(s.first), s.second - F);
    if (fpr)
      cfiReg(pro, s.first + 1, s.second + 4, true);
  }
  if (raOff >= 0)
    markCfiRestore(pushI(epi, LDL, R1, SP, raOff), dwarfReg(R1));
  for (u32 k = 0; k < saved.n; k++) {
    auto& s = saved[k];
    if (fpQuad && s.first == F0 + 4) {
      markCfiRestore(pushI(epi, FLDQ, s.first, SP, s.second), dwarfReg(s.first));
      for (u32 j = 1; j < 4; j++)
        cfiReg(epi, s.first + j, s.second + 4 * (i64)j, false);
      k++;
      continue;
    }
    bool fpr = ri.cls[s.first] == RC_FP;
    markCfiRestore(pushI(epi, fpr ? FLDD : LDL, s.first, SP, s.second), dwarfReg(s.first));
    if (fpr)
      cfiReg(epi, s.first + 1, s.second + 4, false);
  }
  markCfiDef(pushI(epi, ADDI, SP, SP, F), 0);
  insertFrame(f, pro, epi, P_RET, P_TAIL, need);
}

// --- encoding: src2 in bits 25-21, dest 20-16, src1 15-11 ---

static u32 gr(u32 r) { return r & 31; }
static u32 fr(u32 r) { return (r - F0) & 31; }
static u32 rrr(u32 op, u32 s1, u32 s2, u32 d) { return op | s2 << 21 | d << 16 | s1 << 11; }
static u32 rri(u32 op, i64 imm, u32 s2, u32 d) { return op | 0x04000000 | s2 << 21 | d << 16 | ((u32)imm & 0xffff); }
static u32 fop(u32 op, u32 s1, u32 s2, u32 d) { return 0x48000000 | fr(s2) << 21 | fr(d) << 16 | fr(s1) << 11 | op; }
enum : u32 {
  O_LDB = 0x00000000,
  O_LDS = 0x10000000,
  O_LDL = 0x10000001,
  O_IXFR = 0x08000000,
  O_FLDL = 0x20000002,
  O_FLDD = 0x20000000,
  O_FLDQ = 0x20000004,
  O_FSTL = 0x28000002,
  O_FSTD = 0x28000000,
  O_FSTQ = 0x28000004,
  O_STB = 0x0c000000,
  O_STS = 0x1c000000,
  O_STL = 0x1c000001,
  O_ADDU = 0x80000000,
  O_ADDS = 0x90000000,
  O_SUBU = 0x88000000,
  O_SUBS = 0x98000000,
  O_SHL = 0xa0000000,
  O_SHR = 0xa8000000,
  O_SHRD = 0xb0000000,
  O_SHRA = 0xb8000000,
  O_AND = 0xc0000000,
  O_ANDH = 0xc8000000,
  O_ANDNOT = 0xd0000000,
  O_ANDNOTH = 0xd8000000,
  O_OR = 0xe0000000,
  O_ORH = 0xe8000000,
  O_XOR = 0xf0000000,
  O_XORH = 0xf8000000,
  O_BTNE = 0x50000000,
  O_BTE = 0x58000000,
  O_BR = 0x68000000,
  O_CALL = 0x6c000000,
  O_BC = 0x70000000,
  O_BCT = 0x74000000,
  O_BNC = 0x78000000,
  O_BNCT = 0x7c000000,
  O_BRI = 0x40000000,
  O_CALLI = 0x4c000002,
  O_TRAP = 0x44000000,
  O_NOP = 0xa0000000,
  O_BLA = 0xb4000000,
  O_FNOP = 0xb0000000,
  D_BIT = 0x200,
};
// FP operation bits: .ss, .dd forms
enum : u32 {
  F_ADD = 0x30,
  F_SUB = 0x31,
  F_MUL = 0x20,
  F_DD = 0x180,
  F_PIPE = 0x400,
  F_MLOW = 0x1a1,
  F_TRUNCSD = 0xba,
  F_MOVSD = 0xb3,
  F_MOVDS = 0x133,
  F_IADD = 0x49,
  F_ISUBD = F_DD | 0x4d,
  F_ZCHKL = F_DD | 0x57,
  F_ZCHKS = F_DD | 0x5f,
  F_XFR = 0x40,
  F_PFGT = 0x434,
  F_PFEQ = 0x435,
};

namespace {
struct I860Emitter : Emitter {
  I860& T;
  I860Emitter(I860& t, MFunc& fn, Obj& ob) : Emitter(fn, ob), T(t) {}

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == CMPBR || m.op == BLA; }
  void invert(MInst& m) override { m.aux ^= 1u << 4; }
  bool invertible(const MInst& m) override { return m.op == CMPBR; }
  // bte and btne: a 16-bit word offset, else the compare and bc or bnc
  static bool bteForm(const MInst& m) {
    return (m.aux & 15) == CK_XOR && (m.nu == 2 || (m.imm >= 0 && m.imm < 32));
  }

  // Delay slots: br, call, calli and bri always run theirs, filled from
  // before them, br also from its target. bc.t and bnc.t run it only when
  // taken: a compare and branch fills it from its target where it is
  // predicted taken (bte, btne and the two branches of a <= b have no
  // delayed form). bla always runs it: from before, the fall-through or,
  // where harmless on the exit, the target.
  // The hardware interlocks, so there are no hazards.
  bool xfer(const MInst& m) { return (m.op >= P_J && m.op <= P_RET) || m.op == BLA || m.op == BLAP; }
  u8 delaySlot(const MInst& m) override {
    if (m.op == CMPBR)
      return bteForm(m) || (m.aux & 15) == CK_PFLE ? 0 : FILL_TARGET | FILL_TAKEN;
    if (m.op == P_J)
      return FILL_BEFORE | FILL_TARGET;
    if (m.op == BLA)
      return FILL_BEFORE | FILL_FALL | FILL_TARGET | FILL_ALWAYS;
    return xfer(m) ? FILL_BEFORE : 0;
  }
  void dsInfo(const MInst& m, DsInfo& d) override {
    bool clob;
    T.operands(m, d.uses, d.defs, clob);
    dsEarly(m, d.uses, d.defs);
    d.barrier = clob || xfer(m) || m.op == CMPBR || m.op == P_ENTRY || m.op == SYSCALL;
    d.load = m.op >= LDB && m.op <= LDLX;
    d.store = m.op >= STB && m.op <= FSTQ;
    d.slot = !d.barrier;
    // FP arithmetic traps on special operands; frame loads cannot
    d.spec = d.slot && !d.store && !(m.flags & MF_VOL) && !(m.op >= MUL && m.op <= FTRUNC) &&
             (!d.load || (!m.index && m.op != LDLX && !(m.aux & AUX_UPD) && m.r[1] == SP));
  }
  // what a transfer reads and writes before its slot runs: the compare's
  // operands, the target register, r1 (calli sets it before the slot),
  // bla's count and step
  void dsEarly(const MInst& m, Vec<u32>& uses, Vec<u32>& defs) override {
    if (m.op == CMPBR || m.op == P_JR || m.op == P_CALLR)
      for (u32 j = 0; j < m.nu; j++)
        uses.push(m.r[j]);
    if (m.op == BLA || m.op == BLAP) {
      uses.push(m.r[1]);
      uses.push(m.r[2]);
      defs.push(m.r[0]);
    }
    if (m.op == P_RET)
      uses.push(R1);
    if (m.op == P_CALL || m.op == P_CALLR)
      defs.push(R1);
  }
  void slotNop(const MInst& m) {
    if (!(m.ds & DS_SLOT))
      nop();
  }
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == BLA)
      return fits16((d + skip(m) - 4) >> 2) ? 0 : 1;
    return bteForm(m) && fits16((d - 4) >> 2) ? 0 : 1;
  }
  u32 funcAlign() override { return 8; }

  // a constant into d
  RIVR_NOINLINE void li(u32 d, i64 v) {
    u32 u = (u32)v;
    if (fits16((i32)u))
      b32(rri(O_ADDS, u, R0, d));
    else if (u < 0x10000)
      b32(rri(O_OR, u, R0, d));
    else {
      b32(rri(O_ORH, u >> 16, R0, d));
      if (u & 0xffff)
        b32(rri(O_OR, u, d, d));
    }
  }
  RIVR_NOINLINE void addi(u32 d, u32 a, i64 v) {
    if (fits16((i32)(u32)v)) {
      b32(rri(O_ADDU, v, a, d));
      return;
    }
    li(R31, v);
    b32(rrr(O_ADDU, R31, a, d));
  }
  // and, or, xor of any constant: the halves with the low and high forms
  // (and through andnot of the inverse where that is shorter)
  RIVR_NOINLINE void logic(u16 op, u32 d, u32 a, i64 v) {
    u32 u = (u32)v, lo = op == ANDI ? O_AND : op == ORI ? O_OR
                                                        : O_XOR,
        hi = lo + 0x08000000;
    if (op == ANDI && (u >> 16) && (u & 0xffff)) {
      u32 n = ~u;
      if (!(n >> 16)) {
        b32(rri(O_ANDNOT, n, a, d));
        return;
      }
      if (!(n & 0xffff)) {
        b32(rri(O_ANDNOTH, n >> 16, a, d));
        return;
      }
      b32(rri(O_ANDNOT, n, a, d));
      b32(rri(O_ANDNOTH, n >> 16, d, d));
      return;
    }
    if (op == ANDI && !(u >> 16)) {
      b32(rri(lo, u, a, d));
      return;
    }
    if (op == ANDI) {
      b32(rri(hi, u >> 16, a, d));
      return;
    }
    if (!u) {
      if (d != a)
        b32(rrr(O_SHL, R0, a, d));
      return;
    }
    if (u & 0xffff)
      b32(rri(lo, u, a, d));
    if (u >> 16)
      b32(rri(hi, u >> 16, u & 0xffff ? d : a, d));
  }
  // the access of m: base + index (the register form), a global through
  // r31 (orh of its adjusted high half, the low half in the field) or base
  // + displacement: the 16-bit field holds it with the size bits (al - 1
  // low bits); st.x splits it around src1
  RIVR_NOINLINE void mem(const MInst& m, u32 op, u32 r, u32 base, u32 al, u32 bits, bool split) {
    if (m.aux & AUX_UREG) {
      b32(op | gr(base) << 21 | r << 16 | gr(m.r[m.nd + m.nu - 1]) << 11 | bits | 1);
      return;
    }
    if (m.aux & AUX_UPD) {
      b32(op | 0x04000000 | gr(base) << 21 | r << 16 | ((u32)m.imm & 0xffff) | bits | 1);
      return;
    }
    if (m.index) {
      b32(op | gr(base) << 21 | r << 16 | gr(m.r[m.index]) << 11 | bits);
      return;
    }
    i64 off = m.imm;
    if (m.flags & MF_DATA) {
      u16 k = split ? (al == 1 ? REL_SPLIT0 : REL_SPLIT1) : al == 1 ? REL_LO0
                                                        : al == 8   ? REL_LO3
                                                        : bits == 2 ? REL_LO2
                                                                    : REL_LO1;
      reloc(k, RS_DATA, m.sym, off);
      off = 0;
    }
    if (!fits16(off) || (off & (al - 1))) {
      // large or misaligned: the address through r31
      if (off & (al - 1)) {
        addi(R31, base, off);
        off = 0;
      } else {
        b32(rri(O_ORH, (u32)((off + 0x8000) >> 16), R0, R31));
        b32(rrr(O_ADDU, R31, base, R31));
        off = (i16)off;
      }
      base = R31;
    }
    u32 field = ((u32)off & 0xffff) | bits;
    if (split)
      b32(op | 0x04000000 | gr(base) << 21 | (field >> 11) << 16 | r << 11 | (field & 0x7ff));
    else
      b32(op | 0x04000000 | gr(base) << 21 | r << 16 | field);
  }
  void nop() { b32(O_NOP); }
  void bla(u32 step, u32 count, i64 words) {
    b32(O_BLA | gr(count) << 21 | ((u32)words >> 11 & 31) << 16 | gr(step) << 11 | ((u32)words & 0x7ff));
  }
  // a CTRL-format branch from 'at' to the block of m
  void ctrl(u32 op, i64 at, i64 to) { b32(op | ((u32)((to - at - 4) >> 2) & 0x3ffffff)); }

  // the compare of m into CC: a in r[ai], b in r[ai + 1] or the immediate
  // (CK_PFLE: its pfgt b, a; pfle() the pfeq after it)
  RIVR_NOINLINE void compare(const MInst& m, u32 ai) {
    u32 k = m.aux & 15, a = gr(m.r[ai]), b = 0;
    bool reg = m.nu == 2;
    if (k >= CK_PFEQ) {
      u32 x = m.r[ai], y = m.r[ai + 1];
      if (k == CK_PFGTR || k == CK_PFLE)
        std::swap(x, y);
      fcmp(m, k == CK_PFEQ ? F_PFEQ : F_PFGT, x, y);
      return;
    }
    i64 c = (i32)m.imm;
    u32 u = (u32)c;
    if (reg)
      b = gr(m.r[ai + 1]);
    else {
      switch (k) {
      case CK_XOR:
        if (u < 0x10000) {
          b32(rri(O_XOR, u, a, R0));
          return;
        }
        if (!(u & 0xffff)) {
          b32(rri(O_XORH, u >> 16, a, R0));
          return;
        }
        break;
      case CK_SUBS:
        if (fits16(-c)) {
          b32(rri(O_ADDS, -c, a, R0));
          return;
        }
        break;
      case CK_SUBSR:
        if (fits16(c)) {
          b32(rri(O_SUBS, c, a, R0));
          return;
        }
        break;
      // a + (2^32 - c) carries for a >= c; every a is >= 0
      case CK_SUBU:
        if (!u) {
          b32(rrr(O_SUBU, a, R0, R0));
          return;
        }
        if (fits16((i32)(0 - u))) {
          b32(rri(O_ADDU, (i32)(0 - u), a, R0));
          return;
        }
        break;
      case CK_SUBUR:
        if (fits16(c)) {
          b32(rri(O_SUBU, c, a, R0));
          return;
        }
        break;
      case CK_AND:
        if (u < 0x10000) {
          b32(rri(O_AND, u, a, R0));
          return;
        }
        if (!(u & 0xffff)) {
          b32(rri(O_ANDH, u >> 16, a, R0));
          return;
        }
        break;
      }
      li(R31, c);
      b = R31;
    }
    switch (k) {
    case CK_XOR: b32(rrr(O_XOR, b, a, R0)); break;
    case CK_SUBS: b32(rrr(O_SUBS, a, b, R0)); break;
    case CK_SUBSR: b32(rrr(O_SUBS, b, a, R0)); break;
    case CK_SUBU: b32(rrr(O_SUBU, a, b, R0)); break;
    case CK_SUBUR: b32(rrr(O_SUBU, b, a, R0)); break;
    default: b32(rrr(O_AND, b, a, R0)); break;
    }
  }

  void fcmp(const MInst& m, u32 op, u32 x, u32 y) { b32(fop(op | (m.aux >> 5 & 1 ? 0 : 0x100), x, y, F0)); }
  void pfeq(const MInst& m, u32 ai) { fcmp(m, F_PFEQ, m.r[ai], m.r[ai + 1]); }

  // the sign bit of a single or of a pair's high word through r31
  RIVR_NOINLINE void sign(const MInst& m, bool neg) {
    u32 d = m.r[0], a = m.r[1], dh = m.imm ? d : d + 1, ah = m.imm ? a : a + 1;
    b32(0x48000000 | R31 << 16 | fr(ah) << 11 | F_XFR);
    b32(rri(neg ? O_XORH : O_ANDNOTH, 0x8000, R31, R31));
    b32(O_IXFR | R31 << 11 | fr(dh) << 16);
    if (!m.imm && d != a)
      b32(fop(F_IADD, a, F0, d));
  }

  // an FP half carries the D bit of dual-instruction mode
  void encode(const MInst& m, u8 st, i64 here) override {
    u32 at = buf->n;
    encodeOp(m, st, here);
    if ((m.aux & AUX_D) && fpHalf(m.op))
      (*buf)[at + 1] |= D_BIT >> 8;
  }

  // --- dual-instruction mode (i860 Programmer's Reference, and the
  // port's kernel: a pair is an FP instruction at an 8-byte boundary and a
  // core one after it; an FP instruction with the D bit in single mode
  // switches to pairs after the next instruction, the first pair without
  // it back after the next pair). The body of a single block bla loop
  // becomes pairs (list scheduling two in-order streams, Fisher's trace
  // scheduling's machine model of one FP and one core slot a cycle): the
  // halves of a pair are independent, as which one sees the other is not
  // defined; bla goes to the first pair, its slot is a pair with fnop (a
  // real FP half could not run again after a fault in the slot, which the
  // kernel resumes at bla). The block starts with d.fnop and nop at 8
  // bytes, the next one with two pairs of fnop and nop, which single mode
  // runs harmlessly. ---
  Vec<u8> dual;
  u32 blockAlign(u32 b) override { return b < dual.n && dual[b] ? 8 : 0; }
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 4)
      nop();
  }
  static bool fpHalf(u16 op) {
    switch (op) {
    case FADD:
    case FSUB:
    case FMUL:
    case PFADD:
    case PFSUB:
    case PFMUL:
    case PFAM:
    case PFSM:
    case P_KR:
    case MUL:
    case FXFR:
    case FXFRH:
    case P_FMV:
    case FCVTSD:
    case FCVTDS:
    case FTRUNC:
    case P_FNOP:
    case VADD32:
    case VSUB32:
    case VFADD:
    case VFSUB:
    case VFMUL:
    case VSPLATF:
    case FZCHKS:
    case FZCHKL:
    case FISUB64: return true;
    default: return false;
    }
  }
  static i64 skip(const MInst& m) { return m.op == BLA && (m.aux & AUX_D) ? 8 : 0; }
  u32 words(const MInst& m) {
    Vec<u8> tmp;
    Vec<Reloc> rl;
    Vec<u8>* ob = buf;
    Vec<Reloc>* orl = rel;
    buf = &tmp;
    rel = &rl;
    encodeOp(m, 0, 0);
    buf = ob;
    rel = orl;
    return tmp.n / 4;
  }
  struct Acc {
    static constexpr bool relocatable = true;
    Vec<u32> uses, defs;
    bool mem, store;
  };
  void access(const MInst& m, Acc& a) {
    bool clob;
    a.uses.clear();
    a.defs.clear();
    T.operands(m, a.uses, a.defs, clob);
    a.store = m.op >= STB && m.op <= FSTQ;
    a.mem = a.store || (m.op >= LDB && m.op <= LDLX);
  }
  static bool conflict(const Acc& x, const Acc& y) {
    if (x.mem && y.mem && (x.store || y.store))
      return true;
    for (u32 d : x.defs) {
      for (u32 r : y.uses)
        if (r == d)
          return true;
      for (u32 r : y.defs)
        if (r == d)
          return true;
    }
    for (u32 u : x.uses)
      for (u32 r : y.defs)
        if (r == u)
          return true;
    return false;
  }
  void prepare() override {
    if (f.size || !f.level)
      return;
    u32 nb = f.blocks.n;
    dual.resize(nb);
    dual.fill(0);
    for (u32 b = 0; b + 1 < nb; b++)
      pairLoop(b);
  }
  void pairLoop(u32 b) {
    Vec<MInst>& in = f.blocks[b].insts;
    if (in.n > 4096)
      return;
    Vec<u32> real;
    for (u32 k = 0; k < in.n; k++)
      if (!(in[k].flags & MF_DBG))
        real.push(k);
    if (real.n < 2)
      return;
    u32 ib = real.n - 1;
    if (in[real[ib]].op != BLA)
      ib--;
    MInst bla = in[real[ib]];
    if (bla.op != BLA || bla.sym != b || (ib + 1 < real.n && !(bla.ds & DS_SLOT)))
      return;
    if (in[real[0]].op == OP_TABLE)
      return;
    // other transfers reach the block and its fall-through at their start only
    for (u32 q = 0; q < f.blocks.n; q++)
      for (const MInst& m : f.blocks[q].insts)
        if (!(m.flags & MF_DBG) && m.op != OP_TABLE && (isJump(m) || isCondBr(m)) && (m.sym == b || m.sym == b + 1) && (m.ds & DS_SKIP) && !(q == b && m.op == BLA))
          return;
    bool hasSlot = ib + 1 < real.n;
    MInst slot = hasSlot ? in[real.back()] : mP(P_NOP);
    // a copy of the first instruction goes, the bla to the start
    if (bla.ds & DS_SKIP) {
      hasSlot = false;
      slot = mP(P_NOP);
    }
    Vec<MInst> body;
    for (u32 k = 0; k < ib; k++) {
      const MInst& m = in[real[k]];
      u32 w = words(m);
      if (!w)
        continue;
      if (w != 1)
        return;
      body.push(m);
    }
    Acc ab, as;
    access(bla, ab);
    if (hasSlot && fpHalf(slot.op)) {
      access(slot, as);
      if (conflict(as, ab))
        return;
      body.push(slot);
      slot = mP(P_NOP);
    }
    if (hasSlot && words(slot) != 1)
      return;
    u32 n = body.n, nf = 0;
    Vec<Acc> acc;
    acc.resize(n);
    Vec<u32> F, C;
    for (u32 j = 0; j < n; j++) {
      access(body[j], acc[j]);
      if (fpHalf(body[j].op)) {
        F.push(j);
        nf++;
      } else
        C.push(j);
    }
    if (!nf)
      return;
    // pairs of FP and core nodes (-1: fnop, nop), each stream in order
    Vec<std::pair<i32, i32>> pairs;
    for (u32 i = 0, j = 0; i < F.n || j < C.n;) {
      bool fOK = i < F.n, cOK = j < C.n;
      if (fOK)
        for (u32 q = j; q < C.n && C[q] < F[i]; q++)
          if (conflict(acc[C[q]], acc[F[i]])) {
            fOK = false;
            break;
          }
      if (cOK)
        for (u32 q = i; q < F.n && F[q] < C[j]; q++)
          if (conflict(acc[F[q]], acc[C[j]])) {
            cOK = false;
            break;
          }
      if (fOK && cOK && !conflict(acc[F[i]], acc[C[j]])) {
        pairs.push(std::make_pair((i32)F[i++], (i32)C[j++]));
        continue;
      }
      if (fOK && (!cOK || F[i] < C[j]))
        pairs.push(std::make_pair((i32)F[i++], -1));
      else
        pairs.push(std::make_pair(-1, (i32)C[j++]));
    }
    // bla with the last FP half alone, if independent
    bool joined = pairs.n && pairs.back().second < 0 && !conflict(acc[(u32)pairs.back().first], ab);
    if (pairs.n + (joined ? 0 : 1) + 1 >= n + 2)
      return;
    Vec<MInst> out;
    for (u32 k = 0; k < in.n; k++)
      if (in[k].flags & MF_DBG)
        out.push(in[k]);
    MInst& din = pushP(out, P_DIN);
    din.line = bla.line;
    din.file = bla.file;
    auto fnop = [&](bool d) { MInst m = mP(P_FNOP); m.aux = d ? AUX_D : 0; m.line = bla.line; m.file = bla.file; return m; };
    auto cnop = [&]() { MInst m = mP(P_NOP); m.line = bla.line; m.file = bla.file; return m; };
    bla.aux |= AUX_D;
    bla.ds = DS_SLOT;
    for (u32 k = 0; k < pairs.n; k++) {
      i32 fi = pairs[k].first, ci = pairs[k].second;
      if (fi >= 0) {
        MInst m = body[(u32)fi];
        m.aux |= AUX_D;
        out.push(m);
      } else
        out.push(fnop(true));
      if (ci >= 0)
        out.push(body[(u32)ci]);
      else if (k + 1 == pairs.n && joined)
        out.push(bla);
      else
        out.push(cnop());
    }
    if (!joined) {
      out.push(fnop(true));
      out.push(bla);
    }
    out.push(fnop(true));
    out.push(hasSlot ? slot : cnop());
    in = std::move(out);
    Vec<MInst>& next = f.blocks[b + 1].insts;
    for (u32 k = 0; k < 2; k++) {
      next.insert(0, cnop());
      next.insert(0, fnop(false));
    }
    dual[b] = 1;
  }

  void encodeOp(const MInst& m, u8 st, i64 here) {
    // fmt: 1=rrr(op<<26, b, a, d), 2=rrr(op<<26, a, b, d), 3=rri(op<<26, im, a, d),
    // 4=fop(v, m.r[1], m.r[2], m.r[0]), 5=fop(v, m.r[1], F0, m.r[0])
    static constexpr EncTable16<OP_COUNT> encTab = {
        {ADDU, (u16)(O_ADDU >> 26), 1},
        {SUBU, (u16)(O_SUBU >> 26), 2},
        {AND, (u16)(O_AND >> 26), 1},
        {OR, (u16)(O_OR >> 26), 1},
        {XOR, (u16)(O_XOR >> 26), 1},
        {ANDNOT, (u16)(O_ANDNOT >> 26), 1},
        {SHL, (u16)(O_SHL >> 26), 1},
        {SHR, (u16)(O_SHR >> 26), 1},
        {SHRA, (u16)(O_SHRA >> 26), 1},
        {SHLI, (u16)(O_SHL >> 26), 3},
        {SHRI, (u16)(O_SHR >> 26), 3},
        {SHRAI, (u16)(O_SHRA >> 26), 3},
        {MUL, F_MLOW, 4},
        {FZCHKS, F_ZCHKS, 4},
        {FZCHKL, F_ZCHKL, 4},
        {FISUB64, F_ISUBD, 4},
        {FCVTSD, F_MOVSD, 5},
        {FCVTDS, F_MOVDS, 5},
    };
    u32 d = gr(m.r[0]), a = gr(m.r[1]), b = gr(m.r[2]);
    i64 im = m.imm;
    bool single = m.imm & 1;
    if (u8 ef = encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (ef) {
      case 1: b32(rrr(v << 26, b, a, d)); break;
      case 2: b32(rrr(v << 26, a, b, d)); break;
      case 3: b32(rri(v << 26, im, a, d)); break;
      case 4: b32(fop(v, m.r[1], m.r[2], m.r[0])); break;
      case 5: b32(fop(v, m.r[1], F0, m.r[0])); break;
      }
      return;
    }
    switch (m.op) {
    case ADDI: addi(d, a, im); break;
    case ANDI:
    case ORI:
    case XORI: logic(m.op, d, a, im); break;
    case SUBFI:
      if (fits16(im)) {
        b32(rri(O_SUBU, im, a, d));
        break;
      }
      li(R31, im);
      b32(rrr(O_SUBU, R31, a, d));
      break;
    // shr sets SC, shrd shifts the pair a:a by it
    case ROTRI:
      b32(rri(O_SHR, im, R0, R0));
      b32(rrr(O_SHRD, a, a, d));
      break;
    case ROTR:
      b32(rrr(O_SHR, b, R0, R0));
      b32(rrr(O_SHRD, a, a, d));
      break;
    case LI: li(d, im); break;
    case LDB: mem(m, O_LDB, d, a, 1, 0, false); break;
    case LDBU:
      mem(m, O_LDB, d, a, 1, 0, false);
      b32(rri(O_AND, 0xff, d, d));
      break;
    case LDS: mem(m, O_LDS, d, a, 2, 0, false); break;
    case LDSU:
      mem(m, O_LDS, d, a, 2, 0, false);
      b32(rri(O_AND, 0xffff, d, d));
      break;
    case LDL: mem(m, O_LDL, d, a, 4, 1, false); break;
    case LDLX: b32(rrr(O_LDL, b, a, d)); break;
    case FLDL: mem(m, O_FLDL, fr(m.r[0]), a, 4, 2, false); break;
    case FLDD: mem(m, O_FLDD, fr(m.r[0]), a, 8, 0, false); break;
    case FLDQ: mem(m, O_FLDQ, fr(m.r[0]), a, 16, 4, false); break;
    case STB: mem(m, O_STB, a, d, 1, 0, true); break;
    case STS: mem(m, O_STS, a, d, 2, 0, true); break;
    case STL: mem(m, O_STL, a, d, 4, 1, true); break;
    case FSTL: mem(m, O_FSTL, fr(m.aux & AUX_UPD ? m.r[2] : m.r[1]), d, 4, 2, false); break;
    case FSTD: mem(m, O_FSTD, fr(m.aux & AUX_UPD ? m.r[2] : m.r[1]), d, 8, 0, false); break;
    case FSTQ: mem(m, O_FSTQ, fr(m.r[1]), d, 16, 4, false); break;
    case IXFR: b32(O_IXFR | a << 11 | fr(m.r[0]) << 16); break;
    case IXFRH: b32(O_IXFR | a << 11 | fr(m.r[0] + 1) << 16); break;
    case FXFR: b32(0x48000000 | d << 16 | fr(m.r[1]) << 11 | F_XFR); break;
    case FXFRH: b32(0x48000000 | d << 16 | fr(m.r[1] + 1) << 11 | F_XFR); break;
    case FADD:
    case FSUB:
    case FMUL:
    case PFADD:
    case PFSUB:
    case PFMUL: {
      u32 k = m.op >= PFADD ? m.op - PFADD : m.op - FADD, op = k == 0 ? F_ADD : k == 1 ? F_SUB
                                                                                       : F_MUL;
      if (m.op >= PFADD)
        op |= F_PIPE;
      b32(fop(op | (single ? 0u : (u32)F_DD), m.r[1], m.r[2], m.r[0]));
      break;
    }
    case PFAM:
    case PFSM:
      b32(fop(F_PIPE | (m.op == PFSM ? 0x10u : 0u) | (single ? 0u : (u32)F_DD), m.r[1], m.r[2], m.r[0]));
      break;
    case P_KR:
      b32(fop(F_PIPE | 0x01u | (single ? 0u : (u32)F_DD), m.r[0], F0, F0));
      break;
    case FNEG: sign(m, true); break;
    case FABS: sign(m, false); break;
    case VADD32:
    case VSUB32:
    case VFADD:
    case VFSUB:
    case VFMUL: {
      static const u32 ops[] = {F_IADD, F_IADD | 4, F_ADD, F_SUB, F_MUL};
      u32 h = (u32)m.imm;
      b32(fop(ops[m.op - VADD32], m.r[1] + h, m.r[2] + h, m.r[0] + h));
      break;
    }
    // the sign bits through r31
    case VFNEG:
      for (u32 h = 0; h < 2; h++) {
        b32(0x48000000 | R31 << 16 | fr(m.r[1] + h) << 11 | F_XFR);
        b32(rri(O_XORH, 0x8000, R31, R31));
        b32(O_IXFR | R31 << 11 | fr(m.r[0] + h) << 16);
      }
      break;
    case VSPLATF: b32(fop(F_IADD, m.r[1], F0, m.r[0] + (u32)m.imm)); break;
    case FTRUNC: b32(fop(F_TRUNCSD | (single ? 0 : 0x100), m.r[1], F0, m.r[0])); break;
    case CMPBR: {
      bool set = m.aux >> 4 & 1;
      if (bteForm(m) && st == 0) {
        i64 off = (dest(m) - here - 4) >> 2;
        u32 s1 = m.nu == 2 ? gr(m.r[1]) : (u32)m.imm;
        u32 op = (set ? O_BTE : O_BTNE) | (m.nu == 2 ? 0 : 0x04000000);
        b32(op | gr(m.r[0]) << 21 | ((u32)off >> 11 & 31) << 16 | s1 << 11 | ((u32)off & 0x7ff));
        break;
      }
      u32 at = buf->n;
      compare(m, 0);
      // a <= b: a < b, or else a == b
      if ((m.aux & 15) == CK_PFLE) {
        if (set)
          ctrl(O_BC, here + (buf->n - at), dest(m));
        else
          b32(O_BC | 2);
        pfeq(m, 0);
      }
      // a filled slot (from the target) is bc.t's or bnc.t's, run when taken
      bool slot = m.ds & DS_SLOT;
      ctrl(set ? (slot ? O_BCT : O_BC) : (slot ? O_BNCT : O_BNC), here + (buf->n - at), dest(m));
      break;
    }
    // beyond 16 bits, bla goes to a br before it, which the way in jumps over
    case BLA:
      if (st == 0) {
        bla(m.r[1], m.r[0], (dest(m) + skip(m) - here - 4) >> 2);
        slotNop(m);
        break;
      }
      if (m.aux & AUX_D)
        fatal("internal: a dual-mode loop beyond the reach of bla");
      ctrl(O_BR, here, here + 16);
      nop();
      ctrl(O_BR, here + 8, dest(m));
      nop();
      bla(m.r[1], m.r[0], -3);
      slotNop(m);
      break;
    case BLAP:
      bla(m.r[1], m.r[0], 1);
      slotNop(m);
      break;
    // 1 in the slot of a taken bc.t, else 0
    case SETCC: {
      compare(m, 1);
      if ((m.aux & 15) == CK_PFLE) {
        // a < b decides alone
        b32(O_BCT | 5);
        b32(m.aux >> 4 & 1 ? rri(O_OR, 1, R0, d) : rrr(O_SHL, R0, R0, d));
        pfeq(m, 1);
      }
      b32((m.aux >> 4 & 1 ? O_BCT : O_BNCT) | 2);
      b32(rri(O_OR, 1, R0, d));
      b32(rrr(O_SHL, R0, R0, d));
      break;
    }
    case SYSCALL: b32(O_TRAP); break;
    case P_MV:
      if (d != a)
        b32(rrr(O_SHL, R0, a, d));
      break;
    case P_FMV:
      if (m.r[0] == m.r[1])
        break;
      b32(fop(F_IADD | (single || isFOdd(m.r[0]) || isFOdd(m.r[1]) ? 0u : (u32)F_DD), m.r[1], F0, m.r[0]));
      break;
    case P_HA:
      reloc(REL_HA, RS_DATA, m.sym, m.imm);
      b32(rri(O_ORH, 0, R0, d));
      break;
    // pic: call .+8 (r1 = the adds), orh in its slot, adds and addu of
    // S - r1 (the port's @pc@ha, @pc@l)
    case P_LA:
    case P_LAF:
    case P_LAB:
      if (T.pic) {
        i64 v = m.op == P_LAB ? dest(m) - (here + 8) : 0;
        b32(O_CALL | 1);
        if (m.op != P_LAB)
          reloc(REL_PC_HL, m.op == P_LA ? RS_DATA : RS_FUNC, m.sym);
        b32(rri(O_ORH, (u32)((v + 0x8000) >> 16), R0, d));
        b32(rri(O_ADDS, (u32)v, d, d));
        b32(rrr(O_ADDU, R1, d, d));
        break;
      }
      if (m.op == P_LAB)
        reloc(REL_ABS, RS_FUNC, f.index, dest(m));
      else
        reloc(REL_ABS, m.op == P_LA ? RS_DATA : RS_FUNC, m.sym);
      b32(rri(O_ORH, 0, R0, d));
      b32(rri(O_OR, 0, d, d));
      break;
    case P_J:
      ctrl(O_BR, here, dest(m));
      slotNop(m);
      break;
    case P_JR:
      b32(O_BRI | d << 11);
      slotNop(m);
      break;
    case P_CALL:
      reloc(REL_PC26, RS_FUNC, m.sym);
      b32(O_CALL);
      slotNop(m);
      break;
    case P_CALLR:
      b32(O_CALLI | d << 11);
      slotNop(m);
      break;
    case P_TAIL:
      reloc(REL_PC26, RS_FUNC, m.sym);
      b32(O_BR);
      slotNop(m);
      break;
    case P_RET:
      b32(O_BRI | R1 << 11);
      slotNop(m);
      break;
    case P_ENTRY:
    case P_CFI: break;
    case P_NOP: nop(); break;
    case P_FNOP: b32(O_FNOP); break;
    case P_DIN:
      b32(O_FNOP | D_BIT);
      nop();
      break;
    default: fatal("internal: cannot encode '%s'", nthStr(names, m.op));
    }
  }
};
}  // namespace

void I860::emit(MFunc& f, Obj& o) {
  I860Emitter e(*this, f, o);
  e.run();
}

// call main (argc the word at sp in r16, argv in r17 set in the call's
// delay slot), exit (93) with its result
void I860::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  auto put = [&](u32 w) { putN(o.text, w, 4, false); };
  o.startOff = o.text.n;
  if (args)
    put(rri(O_LDL, 0, SP, R16));  // ld.l 0(sp), r16
  o.relocs.push(Reloc{o.text.n, REL_PC26, RS_FUNC, mainIdx, 0});
  put(O_CALL);
  put(args ? rri(O_ADDS, 4, SP, R16 + 1) : O_NOP);  // adds 4, sp, r17
  if (mainTy == IT_VOID)
    put(rrr(O_SHL, R0, R0, R16));
  put(rri(O_ADDS, 93, R0, R28));
  put(O_TRAP);
  o.startSize = o.text.n - o.startOff;
}

// call: a word offset from the next instruction, 26 bits; addresses are
// absolute, orh and or of their halves, or orh of the high half adjusted
// for the sign of the low one and the low half in an access's field
void I860::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u32 w = (u32)getN(&o.text[r.off], 4, false);
  if (r.kind == REL_PC26) {
    i64 d = (i64)(S - (P + 4));
    if (d < -(1ll << 27) || d >= (1ll << 27) || (d & 3))
      fatal("call relocation out of range");
    setN(&o.text[r.off], (w & 0xfc000000) | ((u32)(d >> 2) & 0x3ffffff), 4, false);
    return;
  }
  if (r.kind == REL_PC_HL) {
    u32 v = (u32)(S - (P + 4)), w2 = (u32)getN(&o.text[r.off + 4], 4, false);
    setN(&o.text[r.off], (w & 0xffff0000) | ((v + 0x8000) >> 16 & 0xffff), 4, false);
    setN(&o.text[r.off + 4], (w2 & 0xffff0000) | (v & 0xffff), 4, false);
    return;
  }
  if (S > 0xffffffffull)
    fatal("data relocation out of range");
  if (r.kind == REL_HA) {
    setN(&o.text[r.off], (w & 0xffff0000) | ((u32)(S + 0x8000) >> 16 & 0xffff), 4, false);
    return;
  }
  if (r.kind != REL_ABS) {
    bool split = r.kind >= REL_SPLIT0;
    u32 k = split ? r.kind - REL_SPLIT0 : r.kind - REL_LO0, v = (u32)S & 0xffff, keep = (1u << k) - 1;
    if (v & keep)
      fatal("internal: misaligned data relocation");
    u32 mask = 0xffff & ~keep;
    if (split) {
      v = (v & 0xf800) << 5 | (v & 0x7ff);
      mask = (mask & 0xf800) << 5 | (mask & 0x7ff);
    }
    setN(&o.text[r.off], (w & ~mask) | (v & mask), 4, false);
    return;
  }
  u32 w2 = (u32)getN(&o.text[r.off + 4], 4, false);
  setN(&o.text[r.off], (w & 0xffff0000) | (u32)(S >> 16), 4, false);
  setN(&o.text[r.off + 4], (w2 & 0xffff0000) | (u32)(S & 0xffff), 4, false);
}

// R_860_PC26 (the linker subtracts the 4), R_860_HIGH and R_860_LOW0;
// R_860_HIGHADJ, R_860_LOW0 to LOW3, R_860_SPLIT0 and SPLIT1; the port's
// R_860_HAPC and LOPC of S + A - P, here from the adds
void I860::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (r.kind == REL_PC_HL) {
    out.push(ElfReloc{r.off, 0xb0, -4, false});
    out.push(ElfReloc{r.off + 4, 0x70, 0, false});
    return;
  }
  static const u32 types[] = {0x30, 0, 0x80, 0x40, 0x44, 0x48, 0x4c, 0x42, 0x46};
  if (r.kind != REL_ABS) {
    out.push(ElfReloc{r.off, types[r.kind], 0, false});
    return;
  }
  out.push(ElfReloc{r.off, 0xc0, 0, false});
  out.push(ElfReloc{r.off + 4, 0x40, 0, false});
}

const char* I860::opName(u16 op) { return nthStr(names, op); }

const char* I860::regName(u32 r, char* buf) {
  if (isFP(r))
    snprintf(buf, REG_NAME_SIZE, "f%u", r - F0);
  else if (r == SP)
    snprintf(buf, REG_NAME_SIZE, "sp");
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "r%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 I860::symKind(u16 op) {
  if (op == P_J || op == P_LAB || op == CMPBR || op == BLA)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA || op == P_HA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace i860

Target* targetI860() { return new i860::I860(); }
