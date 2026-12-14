// rivr - SuperH SH-4 frame layout, FPSCR modes, literal pools, branch
// relaxation and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sh4.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace sh4 {

static constexpr char names[] =
    "add\0"
    "sub\0"
    "and\0"
    "or\0"
    "xor\0"
    "add\0"
    "and\0"
    "or\0"
    "xor\0"
    "neg\0"
    "not\0"
    "exts.b\0"
    "exts.w\0"
    "extu.b\0"
    "extu.w\0"
    "swap.b\0"
    "swap.w\0"
    "mul.l\0"
    "dmulu.l\0"
    "shll\0"
    "shlr\0"
    "shar\0"
    "shld\0"
    "shld.r\0"
    "shad.r\0"
    "cmp/eq\0"
    "cmp/hs\0"
    "cmp/ge\0"
    "cmp/hi\0"
    "cmp/gt\0"
    "tst\0"
    "cmp/pz\0"
    "cmp/pl\0"
    "cmp/eq\0"
    "movt\0"
    "clrt\0"
    "addc\0"
    "subc\0"
    "sel\0"
    "fsel\0"
    "bt\0"
    "mov.b\0"
    "mov.w\0"
    "mov.l\0"
    "movu.b\0"
    "movu.w\0"
    "mov.b\0"
    "mov.w\0"
    "mov.l\0"
    "fmov.s\0"
    "fmov.d\0"
    "fmov.s\0"
    "fmov.d\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "fdiv\0"
    "fmac\0"
    "faddv\0"
    "fneg\0"
    "fabs\0"
    "fsqrt\0"
    "fcmp/eq\0"
    "fcmp/gt\0"
    "fcmp/le\0"
    "float\0"
    "faddu\0"
    "ftrc\0"
    "fcnvsd\0"
    "fcnvds\0"
    "fmov.sr\0"
    "fmov.rs\0"
    "vld\0"
    "vst\0"
    "vsplat\0"
    "vmv\0"
    "vext\0"
    "fipr\0"
    "trapa\0"
    "push\0"
    "pop\0"
    "fpush\0"
    "fpop\0"
    "sts.l pr\0"
    "lds.l pr\0"
    "spadj\0"
    "fpscr\0"
    "pool\0"
    "align\0"
    "mov\0"
    "fmov\0"
    "li\0"
    "fli\0"
    "la\0"
    "laf\0"
    "lab\0"
    "jmp\0"
    "jsr\0"
    "bra\0"
    "call\0"
    "tail\0"
    "rts\0"
    "entry\0"
    "cfi\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

SH4::SH4() {
  name = "sh4";
  is64 = false;
  elfMachine = 42;  // EM_SH
  elfFlags = 9;     // EF_SH4
  dwarfSP = SP;
  dwarfRA = DWARF_PR;
  pageSize = 4096;
  baseAddr = 0x400000;
  elfAbs32 = elfAbsWord = 1;  // R_SH_DIR32
  elfRelative = 165;          // R_SH_RELATIVE, with pic
  cc = CC_SH4;
  maxAlign = 4;  // gcc's sh4: doubles and long longs are 4-byte aligned
  // no division (div1 steps are the helpers' job), rotates by one bit only,
  // no misaligned accesses, single precision fmac only; word pairs carry in
  // T (addc, subc)
  features = FT_MUL | FT_BSWAP | FT_SELECT | FT_FSQRT | FT_FMAF | FT_FMOVE | FT_INDEXED | FT_FDIV | FT_CARRY;
  // @(r0, rn), @(disp4 * size, rn) (bytes: 0-15)
  addr.index(1);
  addr.dispLo = 0;
  addr.dispHi = 15;
  // loads @rm+, stores @-rn by the access size
  addr.post = 0x0f;
  addr.pre = 0xf0;
  // r4-r7 and r2 caller saved, r8-r14 callee saved; r1 and r3 spill scratch
  static const u8 order[] = {4, 5, 6, 7, 2, 8, 9, 10, 11, 12, 13, 14};
  // r3 is the temporary of the prologue's sp adjustment, shrink-wrapped after defs
  initRegs(RC_INT, order, countof(order), 0, R3, R1, 2);
  setRange(ri.callerSaved, 0, 7);
  setRange(ri.calleeSaved, 8, 14);
  // dr0-dr10 (fr0-fr11) caller saved, dr12 and dr14 callee saved; dr8 and
  // dr10 spill scratch
  addRange(RC_FP, D0, D0 + 3, false, true, 1);
  addRange(RC_FP, D0 + 4, D0 + 5, false, false, 1);
  addRange(RC_FP, D0 + 6, D0 + NDR - 1, false, true, -1);
  addRange(RC_FP, FO0, FO0 + 5, false, false, 1);
  addRange(RC_FP, FO0 + 6, FO0 + NDR - 1, false, false, 0);
  setScratch(RC_FP, D4, D5, 3);
  // the vector unit: quads of singles, whose only operation is the inner
  // product fipr (SH-4 CPU Core Architecture, 6.5.1); FV4 and FV0 caller
  // saved, FV12 callee saved, FV8 holds the FPU's spill scratch registers
  features |= FT_VEC;
  vec.bytes = 16;
  vec.regs = 2;
  vec.caps[IT_VF32 - IT_V8] = VC_DOT;
  static const u8 quads[] = {1, 0, 3};
  initRegs(RC_VEC, quads, countof(quads), FV0, FV0 + 2, FV0 + 2);
  ri.callerSaved.set(FV0);
  ri.callerSaved.set(FV0 + 1);
  ri.calleeSaved.set(FV0 + 3);
  for (u32 k = 0; k < NFV; k++)
    for (u32 j = 0; j < 2; j++)
      for (u32 r : {D0 + 2 * k + j, FO0 + 2 * k + j}) {
        ri.alias[FV0 + k].push(r);
        ri.alias[r].push(FV0 + k);
      }
}

// an access without a displacement for r0: indexed, at @Rn or mov.l's
static bool memDirect(const MInst& m) {
  if (m.index || !m.imm)
    return true;
  return (m.op == LDL || m.op == STL) && m.imm > 0 && m.imm <= 60 && !(m.imm & 3);
}

// an odd single is half of its pair: written, the other half stays
void SH4::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  clobber = false;
  for (u32 j = 0; j < m.nd; j++)
    defs.push(m.r[j]);
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    uses.push(m.r[j]);
  for (u32 j = 0; j < (u32)m.nd + m.nu; j++) {
    if (isFO(m.r[j])) {
      uses.push(pairOf(m.r[j]));
      if (j < m.nd)
        defs.push(pairOf(m.r[j]));
    }
    // a quad is its two pairs
    for (u32 k = 0; isFV(m.r[j]) && k < 2; k++)
      (j < m.nd ? defs : uses).push(D0 + 2 * (m.r[j] - FV0) + k);
  }
  auto regs = [](u32 mask, Vec<u32>& out) {
    for (u32 k = 0; k < AUX_GPRS; k++)
      if (mask >> k & 1)
        out.push(k);
    for (u32 n = 0; n < 2 * NDR; n++) {
      if (!(mask & frBit(n)))
        continue;
      u32 r = regOfFR(n);
      out.push(r);
      if (isFO(r))
        out.push(pairOf(r));
    }
  };
  switch (m.op) {
  case P_ENTRY: regs(m.aux, defs); break;
  case P_CALL:
  case P_CALLR:
    regs(m.aux, uses);
    defs.push(R0);
    defs.push(R1);
    defs.push(D0);
    defs.push(D0 + 1);
    clobber = true;
    break;
  // the kernel keeps every register but r0
  case TRAPA:
    uses.push(R3);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(sysRegs[k]);
    defs.push(R0);
    break;
  case P_TAIL:
  case P_RET: regs(m.aux, uses); break;
  // pic, and the address of the code here (MF_HERE): mova into r0
  case P_LA:
  case P_LAF:
  case P_LAB:
    if (pic || (m.flags & MF_HERE))
      defs.push(R0);
    break;
  // ops whose encoding uses r0 as a temporary
  case ANDI:
  case ORI:
  case XORI:
  case SHL:
  case SHRL:
  case SHRA:
  case CMPEQI:
  case SUBC:
  case P_FLI:
  case P_FPSCR:
    defs.push(R0);
    break;
  case ADDI:
    if (!fits8(m.imm))
      defs.push(R0);
    break;
  case SHLI:
  case SHRLI:
  case SHRAI: {
    u32 s = (u32)m.imm & 31;
    u32 n = s / 16 + s % 16 / 8 + s % 8 / 2 + s % 2;
    if ((m.op == SHRAI && s != 1) || n > 2)
      defs.push(R0);
    break;
  }
  case LDB:
  case LDW:
  case LDL:
  case LDUB:
  case LDUW:
  case STB:
  case STW:
  case STL:
  case FLDS:
  case FSTS:
    if (!(m.aux & AUX_UPD) && (m.index || (m.flags & (MF_FRAME | MF_INARG)) || !memDirect(m)))
      defs.push(R0);
    break;
  case FLDD:
  case FSTD:
  case VLD:
  case VST:
    if (!(m.aux & AUX_UPD))
      defs.push(R0);
    break;
  default: break;
  }
}

void SH4::schedInfo(const MInst& m, SchedInfo& s) {
  const u32 T = RES0;
  static constexpr SchedTable<OP_COUNT> tbl = {
      {ADD, scOp(OC_ALU)},
      {SUB, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {ADDI, scOp(OC_ALU)},
      {ANDI, scOp(OC_ALU)},
      {ORI, scOp(OC_ALU)},
      {XORI, scOp(OC_ALU)},
      {NEG, scOp(OC_ALU)},
      {NOT, scOp(OC_ALU)},
      {EXTSB, scOp(OC_ALU)},
      {EXTSW, scOp(OC_ALU)},
      {EXTUB, scOp(OC_ALU)},
      {EXTUW, scOp(OC_ALU)},
      {SWAPB, scOp(OC_ALU)},
      {SWAPW, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LI, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {P_LAB, scOp(OC_ALU)},
      {MUL, scOp(OC_MUL)},
      {MULHU, scOp(OC_MUL)},
      {SHL, scOp(OC_SHIFT)},
      {SHRL, scOp(OC_SHIFT)},
      {SHRA, scOp(OC_SHIFT)},
      {SHLI, scOp(OC_SHIFT, 0, 1)},
      {SHRLI, scOp(OC_SHIFT, 0, 1)},
      {SHRAI, scOp(OC_SHIFT, 0, 1)},
      {CMPEQ, scOp(OC_ALU, 0, 1)},
      {CMPHS, scOp(OC_ALU, 0, 1)},
      {CMPGE, scOp(OC_ALU, 0, 1)},
      {CMPHI, scOp(OC_ALU, 0, 1)},
      {CMPGT, scOp(OC_ALU, 0, 1)},
      {TST, scOp(OC_ALU, 0, 1)},
      {CMPPZ, scOp(OC_ALU, 0, 1)},
      {CMPPL, scOp(OC_ALU, 0, 1)},
      {CMPEQI, scOp(OC_ALU, 0, 1)},
      {CLRT, scOp(OC_ALU, 0, 1)},
      {ADDC, scOp(OC_ALU, 1, 1)},
      {SUBC, scOp(OC_ALU, 1, 1)},
      {SEL, scOp(OC_ALU, 1, 0)},
      {FSEL, scOp(OC_FADD, 1, 0)},
      {BCC, scOp(OC_NONE, 1, 0)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FNEG, scOp(OC_FADD)},
      {FABS, scOp(OC_FADD)},
      {FLOAT, scOp(OC_FADD)},
      {FTRC, scOp(OC_FADD)},
      {FCNVSD, scOp(OC_FADD)},
      {FCNVDS, scOp(OC_FADD)},
      {FMOVSR, scOp(OC_FADD)},
      {FMOVRS, scOp(OC_FADD)},
      {P_FMV, scOp(OC_FADD)},
      {P_FLI, scOp(OC_FADD)},
      {VSPLAT, scOp(OC_FADD)},
      {VMV, scOp(OC_FADD)},
      {VEXT, scOp(OC_FADD)},
      {FADDV, scOp(OC_FADD)},
      {FCMPEQ, scOp(OC_FADD, 0, 1)},
      {FCMPGT, scOp(OC_FADD, 0, 1)},
      {FCMPLE, scOp(OC_FADD, 0, 1)},
      {FADDU, scOp(OC_FADD, 0, 1)},
      {FMUL, scOp(OC_FMUL)},
      {FMAC, scOp(OC_FMUL)},
      {FIPR, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  switch (m.op) {
  case MOVT:
    s.cls = OC_ALU;
    s.uses.push(T);
    if (m.imm)
      s.defs.push(T);
    break;
  case LDB:
  case LDW:
  case LDL:
  case LDUB:
  case LDUW:
    s.cls = OC_LOAD;
    s.load = true;
    break;
  case STB:
  case STW:
  case STL:
    s.cls = OC_STORE;
    s.store = true;
    break;
  case FLDS:
  case FLDD:
  case VLD:
    s.cls = OC_FLOAD;
    s.load = true;
    break;
  case FSTS:
  case FSTD:
  case VST:
    s.cls = OC_STORE;
    s.store = true;
    break;
  default: break;
  }
}

// FP spill slots hold a pair in memory order: a single (in fr2k, the
// high word) at offset 4; quads their lanes in order
MInst SH4::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(isFV(reg) ? VLD : isFO(reg)  ? FLDS
                             : cls == RC_FP ? FLDD
                                            : LDL,
               reg, SP, isFO(reg) ? 4 : 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst SH4::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(isFV(reg) ? VST : isFO(reg)  ? FSTS
                             : cls == RC_FP ? FSTD
                                            : STL,
               SP, reg, isFO(reg) ? 4 : 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

// a copy from r0 is no copy for the allocator: a spilled destination takes
// a scratch register, a store of r0 itself could not take r0 for its offset
bool SH4::isCopy(const MInst& m, u32& d, u32& s) {
  if ((m.op != P_MV && m.op != P_FMV && m.op != VMV) || m.r[1] == R0)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// r0..r15 are 0..15, pr 17, fr0..fr15 25..40 (gcc's numbering)
u32 SH4::dwarfReg(u32 r) { return isFP(r) ? DWARF_FR0 + frOf(r) : r; }

// The frame from the CFA down: the used r8-r14, the used fr12-fr15 by
// single words, pr (with calls), locals, the outgoing arguments at sp.
// Pushes and pops through r15 need no displacements, a large local area
// adjusts r15 through r3 (no argument or result register); the last pop,
// a register's, fits the delay slot of rts.
void SH4::finalize(MFunc& f) {
  markCalleeSavedDefs(f);
  // slots of up to 8 bytes first, near sp, within the displacements of mov.l
  i64 off = f.outArgs;
  for (u32 pass = 0; pass < 2; pass++)
    for (MSlot& s : f.slots) {
      if ((s.size <= 8) != !pass)
        continue;
      off = alignUp(off, s.align);
      s.offset = off;
      off += s.size;
    }
  Vec<u32> saved, fsaved;
  for (u32 r = R8; r <= R14; r++)
    if (f.usedRegs.has(r))
      saved.push(r);
  for (u32 r = D6; r <= D7; r++)
    if (f.usedRegs.has(r))
      fsaved.push(r);
  bool pr = f.hasCalls;
  i64 P = 4 * ((i64)pr + saved.n) + 8 * (i64)fsaved.n, L = alignUp(off, 4), F = P + L;
  if (F > INT32_MAX - 0x10000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F)
    computeFrameNeedRegs(f, SP, saved, &fsaved, need);
  patchFrame(f, F, MF_HERE | MF_DBG | MF_VOL);
  if (F) {
    Vec<MInst> pro, epi;
    i64 at = 0;
    for (u32 r : saved) {
      MInst& m = pushP(pro, PUSH);
      m.nu = 1;
      m.r[0] = r;
      at += 4;
      markCfiDef(m, at);
      pushCfi(pro, P_CFI, dwarfReg(r), -at, true);
    }
    for (u32 r : fsaved)
      for (u32 h = 0; h < 2; h++) {
        MInst& m = pushP(pro, FPUSH);
        m.imm = frOf(r) + h;
        at += 4;
        markCfiDef(m, at);
        pushCfi(pro, P_CFI, DWARF_FR0 + (u32)m.imm, -at, true);
      }
    if (pr) {
      at += 4;
      markCfiDef(pushP(pro, PUSHPR), at);
      pushCfi(pro, P_CFI, DWARF_PR, -at, true);
    }
    if (L) {
      MInst& a = pushP(pro, SPADJ);
      a.imm = -L;
      markCfiDef(a, F);
    }
    at = P;
    if (L) {
      MInst& a = pushP(epi, SPADJ);
      a.imm = L;
      markCfiDef(a, at);
    }
    if (pr) {
      at -= 4;
      markCfiDef(pushP(epi, POPPR), at);
      pushCfi(epi, P_CFI, DWARF_PR, 0, false);
    }
    for (u32 k = fsaved.n; k-- > 0;)
      for (u32 h = 2; h-- > 0;) {
        MInst& m = pushP(epi, FPOP);
        m.imm = frOf(fsaved[k]) + h;
        at -= 4;
        markCfiDef(m, at);
        pushCfi(epi, P_CFI, DWARF_FR0 + (u32)m.imm, 0, false);
      }
    for (u32 k = saved.n; k-- > 0;) {
      MInst& m = pushP(epi, POP);
      m.nd = 1;
      m.r[0] = saved[k];
      at -= 4;
      markCfiDef(m, at);
      pushCfi(epi, P_CFI, dwarfReg(saved[k]), 0, false);
    }
    insertFrame(f, pro, epi, P_RET, P_TAIL, need);
  }
  fpscrModes(f);
}

// FPSCR.PR selects single or double precision for the arithmetic, SZ
// stays 0 (doubles move as two singles). Entries, calls and returns are in
// double precision (the ABI's mode, the kernel's FPSCR_INIT). Single
// precision operations switch to it before the first of a run and back
// right after its last one, the run going on through the instructions that
// work in both modes (moves, loads and stores, negation and absolute value
// of a single, which lives in the high half of its pair); conversions are
// double precision ones. Across blocks, a greatest fixpoint: a block is
// entered in single precision when all its predecessors end in it; a block
// ends in it when it ends in branches, all its successors (past blocks of
// only a jump, which fallthrough() threads) are entered in it, and its last
// mode bound instruction is a single precision operation, or it has none
// and is entered in it, or else all those successors start with one (a
// switch before the branches then takes the place of theirs). Loops of
// single precision code so switch on their entry and exit edges only, and
// no path switches more often than block by block. A switch to double
// precision comes at a block's start or right after a single precision
// operation, one to single precision before such an operation or the
// branches, where r0, which the switches take, is never live.
static int fpMode(const MInst& m) {
  switch (m.op) {
  case FADD:
  case FSUB:
  case FMUL:
  case FDIV:
  case FSQRT:
  case FCMPEQ:
  case FCMPGT:
  case FCMPLE:
    return m.imm & 1 ? 2 : 1;
  case FMAC:
  case FADDV:
  case FIPR: return 1;
  case FNEG:
  case FABS: return m.imm & 1 ? 2 : 0;
  case FLOAT:
  case FADDU:
  case FTRC:
  case FCNVSD:
  case FCNVDS:
  case P_CALL:
  case P_CALLR:
  case P_TAIL:
  case P_RET:
  case P_J:
  case P_JR:
  case BCC:
  case TRAPA:
    return 2;
  default: return 0;
  }
}
static bool isBranch(const MInst& m) { return m.op == BCC || m.op == P_J || m.op == P_JR; }

void SH4::fpscrModes(MFunc& f) {
  u32 nb = f.blocks.n;
  // by block: its first and last mode bound instruction before its
  // branches (0 none, 1 single, 2 double), whether it ends in branches, is
  // only a jump; entered and left in single precision
  Vec<u8> first, last, br, jo, in, out;
  Vec<u32> npred, fin;
  first.resize(nb);
  last.resize(nb);
  br.resize(nb);
  jo.resize(nb);
  npred.assign(nb, 0);
  fin.resize(nb);
  bool anySingle = false;
  for (u32 b = 0; b < nb; b++) {
    const Vec<MInst>& is = f.blocks[b].insts;
    u32 k = is.n, r = is.n, real = 0;
    while (r && ((is[r - 1].flags & MF_DBG) || is[r - 1].op == P_CFI))
      r--;
    while (k && ((is[k - 1].flags & MF_DBG) || is[k - 1].op == P_CFI || isBranch(is[k - 1])))
      k--;
    br[b] = r && isBranch(is[r - 1]);
    for (const MInst& m : is)
      real += !(m.flags & MF_DBG) && m.op != P_CFI;
    jo[b] = b && real == 1 && is[r - 1].op == P_J;
    first[b] = last[b] = 0;
    for (u32 j = 0; j < k; j++)
      if (!(is[j].flags & MF_DBG) && fpMode(is[j])) {
        last[b] = (u8)fpMode(is[j]);
        if (!first[b])
          first[b] = last[b];
      }
    for (const MInst& m : is)
      anySingle |= !(m.flags & MF_DBG) && fpMode(m) == 1;
  }
  if (!anySingle)
    return;
  // a jump only of a conditional branch's edge, its one predecessor, is a
  // block of its own: a switch there leaves the other edges in the mode
  Vec<u32> preds, from;
  preds.assign(nb, 0);
  from.resize(nb);
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs) {
      preds[s]++;
      from[s] = b;
    }
  for (u32 b = 0; b < nb; b++)
    if (jo[b] && preds[b] == 1 && f.blocks[from[b]].succs.n > 1)
      jo[b] = 0;
  // jumps only (fallthrough() threads them) are edges to their final target
  for (u32 b = 0; b < nb; b++) {
    u32 x = b;
    for (u32 n = 0; n < nb && jo[x]; n++)
      x = f.blocks[x].succs[0];
    fin[b] = jo[x] ? b : x;
  }
  for (u32 b = 0; b < nb; b++) {
    if (jo[b] && fin[b] == b)
      jo[b] = 0;
    if (!jo[b])
      for (u32 s : f.blocks[b].succs)
        npred[fin[s]]++;
  }
  in.resize(nb);
  out.resize(nb);
  for (u32 b = 0; b < nb; b++) {
    in[b] = b && npred[b] && !jo[b];
    out[b] = !jo[b] && br[b];
  }
  for (bool again = true; again;) {
    again = false;
    for (u32 b = 0; b < nb; b++) {
      if (jo[b])
        continue;
      bool want = true, o = out[b];
      for (u32 s : f.blocks[b].succs) {
        o &= in[fin[s]];
        want &= first[fin[s]] == 1;
      }
      o &= last[b] == 1 || (!last[b] && in[b]) || want;
      if (!o && out[b]) {
        out[b] = 0;
        again = true;
      }
      if (!out[b])
        for (u32 s : f.blocks[b].succs)
          if (in[fin[s]]) {
            in[fin[s]] = 0;
            again = true;
          }
    }
  }
  for (u32 b = 0; b < nb; b++)
    if (jo[b])
      in[b] = out[b] = in[fin[b]];
  Vec<u32> uses, defs;
  bool clob;
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    bool any = in[b] || out[b];
    for (const MInst& m : mb.insts)
      any |= !(m.flags & MF_DBG) && fpMode(m) == 1;
    if (!any)
      continue;
    // branches need no mode where the block ends in single precision
    auto mode = [&](const MInst& m) { return (m.flags & MF_DBG) || (out[b] && isBranch(m)) ? 0 : fpMode(m); };
    // r0 live before each instruction (never across blocks)
    Vec<u8> live;
    live.resize(mb.insts.n + 1);
    live[mb.insts.n] = 0;
    for (u32 k = mb.insts.n; k-- > 0;) {
      bool l = live[k + 1];
      if (!(mb.insts[k].flags & MF_DBG)) {
        uses.clear();
        defs.clear();
        operands(mb.insts[k], uses, defs, clob);
        for (u32 r : defs)
          if (r == R0)
            l = false;
        for (u32 r : uses)
          if (r == R0)
            l = true;
      }
      live[k] = l;
    }
    Vec<MInst> res;
    res.reserve(mb.insts.n + 4);
    bool single = in[b];
    auto sw = [&](const MInst& at, bool dbl, bool r0) {
      if (r0)
        fatal("internal: FPSCR switch while r0 is live in '%s'", S(f.name));
      MInst& s = pushP(res, P_FPSCR);
      s.imm = dbl;
      s.line = at.line;
      s.file = at.file;
      s.site = at.site;
      single = !dbl;
    };
    auto next = [&](u32 j) {
      while (j < mb.insts.n && !mode(mb.insts[j]))
        j++;
      return j;
    };
    // back to double precision unless the run goes on
    auto ends = [&](u32 j) { j = next(j); return j == mb.insts.n ? !out[b] : mode(mb.insts[j]) != 1; };
    if (single && mb.insts.n && ends(0))
      sw(mb.insts[0], true, live[0]);
    u32 tail = mb.insts.n;
    while (tail && ((mb.insts[tail - 1].flags & MF_DBG) || mb.insts[tail - 1].op == P_CFI || isBranch(mb.insts[tail - 1])))
      tail--;
    for (u32 k = 0; k < mb.insts.n; k++) {
      const MInst& m = mb.insts[k];
      int md = mode(m);
      if (k == tail && out[b] && !single)
        sw(m, false, live[k]);
      if (md == 1 && !single)
        sw(m, false, live[k]);
      if (md == 2 && single)
        fatal("internal: single precision mode at '%s'", nthStr(names, m.op));
      res.push(m);
      if (md == 1 && ends(k + 1))
        sw(m, true, live[k + 1]);
    }
    mb.insts = std::move(res);
  }
}

// --- encoding ---

namespace {

enum LitKind : u8 { L_WORD,
                    L_DWORD,
                    L_SYM,
                    L_BLOCK };
struct Lit {
  u8 kind = L_WORD, skind = 0;
  u32 sym = 0;
  i64 val = 0;
  u32 size() const { return kind == L_DWORD ? 8 : 4; }
  bool operator==(const Lit& o) const { return kind == o.kind && skind == o.skind && sym == o.sym && val == o.val; }
};
struct Pool {
  static constexpr bool relocatable = true;
  Vec<Lit> ents;
  Vec<u32> offs;
  u32 bytes = 0;
  bool island = false;
};

static bool isLoad(u16 op) { return op >= LDB && op <= LDUW; }
static bool isMem(u16 op) { return op >= LDB && op <= FSTD; }

struct ShEmitter : Emitter {
  // literal pools: the entries of each, by list index the pool and entry
  // of an instruction's literal, the list index of each pool
  Vec<Pool> pools;
  Vec<i32> litPool, litEnt;
  Vec<u32> poolAt;
  u32 cursor = 0;
  bool sizing = false;
  i32 curPool = -1, curEnt = -1;
  u32 n0 = 0;
  i64 here0 = 0;

  bool pic;  // addresses from literals of S - . (mova), calls by jsr @r1
  ShEmitter(MFunc& fn, Obj& ob, bool p) : Emitter(fn, ob), pic(p) {}

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BCC; }
  void invert(MInst& m) override { m.imm ^= 1; }
  u32 funcAlign() override { return 4; }
  u32 codeAlign() override { return 4; }  // literal pools are aligned from the function start
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 2)
      h(0x0009);
  }

  // bt/bf reach -252..+258 bytes, bra -4092..+4098; beyond, braf with an
  // offset built in r0 (8 MB)
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == BCC)
      return d - 4 >= -256 && d - 4 <= 254 ? 0 : d - 6 >= -4096 && d - 6 <= 4094 ? 1
                                                                                 : 2;
    return d - 4 >= -4096 && d - 4 <= 4094 ? 0 : 1;
  }

  void h(u32 v) { b16(v & 0xffff); }
  i64 pc() { return here0 + (i64)(buf->n - n0); }
  i64 target(const MInst& m) { return sizing ? here0 : dest(m); }
  bool final() { return buf == &o.text; }

  // the literal an instruction loads, if any (mov.l or mova, its first
  // instruction)
  RIVR_NOINLINE static bool litOf(const MInst& m, Lit& l) {
    l = Lit();
    if (m.flags & MF_HERE)
      return false;
    switch (m.op) {
    case P_LI:
    case ADDI:
    case SPADJ: l.val = (i32)m.imm; return !fits8(m.imm);
    case P_LA:
    case P_LAF:
    case P_CALL:
    case P_TAIL:
      l.kind = L_SYM;
      l.skind = m.op == P_LA ? RS_DATA : RS_FUNC;
      l.sym = m.sym;
      return true;
    case P_LAB:
      l.kind = L_BLOCK;
      l.sym = m.sym;
      return true;
    case VLD:
    case VST: l.val = (i32)m.imm; return !(m.aux & AUX_UPD) && !m.index && !fits8(m.imm);
    case P_FLI:
      l.kind = m.aux ? L_WORD : L_DWORD;
      l.val = m.aux ? (i64)(u32)m.imm : m.imm;
      return true;
    default:
      if (!isMem(m.op) || memDirect(m) || fits8(m.imm))
        return false;
      l.val = (i32)m.imm;
      return true;
    }
  }
  i64 entryAddr() {
    Pool& p = pools[(u32)curPool];
    i64 s = (i64)off[poolAt[(u32)curPool]] + (p.island ? 4 : 0);
    return alignUp(s, 4) + p.offs[(u32)curEnt];
  }
  // mov.l @(disp,PC),Rn or mova @(disp,PC),r0 of the literal
  RIVR_NOINLINE void litLoad(u32 rn, bool mova) {
    i64 d = 0;
    if (!sizing && curPool >= 0) {
      i64 ea = entryAddr(), base = (pc() & ~3ll) + 4;
      d = (ea - base) / 4;
      if (final() && (d < 0 || d > 255 || ((ea - base) & 3)))
        fatal("internal: literal out of range in '%s'", S(f.name));
    } else if (!sizing) {
      fatal("internal: literal without a pool in '%s'", S(f.name));
    }
    h(mova ? 0xC700 | (u32)(d & 0xff) : 0xD000 | rn << 8 | (u32)(d & 0xff));
  }

  RIVR_NOINLINE void mov(u32 d, u32 s) {
    if (d != s)
      h(0x6003 | d << 8 | s << 4);
  }
  void movi(u32 d, i64 v) { h(0xE000 | d << 8 | ((u32)v & 0xff)); }
  // any constant into r (mov #imm8, else the instruction's literal)
  RIVR_NOINLINE void konst(u32 r, i64 v) {
    if (fits8(v))
      movi(r, v);
    else
      litLoad(r, false);
  }
  RIVR_NOINLINE void fmov(u32 d, u32 s) {
    if (d != s)
      h(0xF00C | d << 8 | s << 4);
  }
  // FR numbers: a pair's moves, or a single's
  RIVR_NOINLINE void fmovr(u32 d, u32 s, bool dbl) {
    u32 fd = frOf(d), fs = frOf(s);
    fmov(fd, fs);
    if (dbl)
      fmov(fd + 1, fs + 1);
  }
  // a skip of the next instruction(s): bt or bf to pc + 4 + 2 * disp
  void bcond(bool t, i64 disp) { h((t ? 0x8900 : 0x8B00) | ((u32)disp & 0xff)); }
  // braf to dest with the offset built in r0 (mov sign extends, or does
  // not), its delay slot follows
  RIVR_NOINLINE void far(i64 dest, i64 at) {
    i64 v = dest - (at + 14);
    if (v < -(1 << 23) || v >= (1 << 23))
      fatal("branch out of range in '%s'", S(f.name));
    movi(R0, v >> 16);
    h(0x4018);
    h(0xCB00 | ((u32)(v >> 8) & 0xff));
    h(0x4018);
    h(0xCB00 | ((u32)v & 0xff));
    h(0x0023);
  }
  // shifts by constants: shll/shlr by 1, 2, 8, 16 when two do it, else
  // shld/shad by r0
  RIVR_NOINLINE void shiftImm(u32 d, u32 s, int kind) {
    if (kind == 2 && s == 1) {
      h(0x4021 | d << 8);
      return;
    }
    u32 n = s / 16 + s % 16 / 8 + s % 8 / 2 + s % 2;
    if (kind == 2 || n > 2) {
      movi(R0, kind ? -(i64)s : (i64)s);
      h((kind == 2 ? 0x400C : 0x400D) | d << 8);
      return;
    }
    static const u32 left[] = {0x4028, 0x4018, 0x4008, 0x4000}, right[] = {0x4029, 0x4019, 0x4009, 0x4001};
    static const u32 by[] = {16, 8, 2, 1};
    for (u32 k = 0; k < countof(by); k++)
      while (s >= by[k]) {
        h((kind ? right[k] : left[k]) | d << 8);
        s -= by[k];
      }
  }

  // quads: four fmov.s @rn+ (stores @-rn from the last lane), else through
  // r0 holding the address
  RIVR_NOINLINE void vmem(const MInst& m) {
    bool ld = m.op == VLD;
    u32 base = ld ? m.r[1] : m.r[0], fr = frOf(ld ? m.r[0] : m.r[1]);
    if (m.aux & AUX_UPD) {
      fr = frOf(ld ? m.r[0] : m.r[2]);
    } else {
      if (m.index)
        mov(R0, m.r[m.index]);
      else if (m.imm)
        konst(R0, m.imm);
      if (m.index || m.imm)
        h(0x300C | base << 4);
      else
        mov(R0, base);
      if (!ld)
        h(0x7010);  // add #16, r0
      base = R0;
    }
    for (u32 j = 0; j < 4; j++)
      h(ld ? 0xF009 | (fr + j) << 8 | base << 4 : 0xF00B | base << 8 | (fr + 3 - j) << 4);
  }

  // loads and stores: @Rn, mov.l @(disp,Rn), else @(r0,Rn) with the index
  // or the displacement in r0; doubles low word first
  RIVR_NOINLINE void mem(const MInst& m) {
    bool ld = isLoad(m.op) || m.op == FLDS || m.op == FLDD;
    u32 base = ld ? m.r[1] : m.r[0], v = ld ? m.r[0] : m.r[1];
    i64 d = m.imm;
    // update forms: @rm+ loads (doubles low word first), @-rn stores (high first)
    if (m.aux & AUX_UPD) {
      static const u16 lds[] = {0x6004, 0x6005, 0x6006}, sts[] = {0x2004, 0x2005, 0x2006};
      u32 k = m.op == LDB || m.op == LDUB || m.op == STB ? 0 : m.op == LDW || m.op == LDUW || m.op == STW ? 1
                                                                                                          : 2;
      if (!ld)
        v = m.r[2];
      if (isFP(v)) {
        u32 fr = frOf(v);
        bool dbl = m.op == FLDD || m.op == FSTD;
        for (u32 j = 0; j < (dbl ? 2u : 1u); j++)
          h(ld ? 0xF009 | (fr + (dbl && !j)) << 8 | base << 4 : 0xF00B | base << 8 | (fr + (dbl && j)) << 4);
      } else {
        h(ld ? lds[k] | v << 8 | base << 4 : sts[k] | base << 8 | v << 4);
      }
      if (m.op == LDUB)
        h(0x600C | v << 8 | v << 4);
      if (m.op == LDUW)
        h(0x600D | v << 8 | v << 4);
      return;
    }
    bool viaR0 = !memDirect(m) || m.index, dbl = m.op == FLDD || m.op == FSTD;
    if (viaR0 && ((!ld && v == R0) || base == R0))
      fatal("internal: r0 in a store through r0 in '%s'", S(f.name));
    if (m.index)
      mov(R0, m.r[m.index]);
    else if (viaR0)
      konst(R0, d);
    auto one = [&](u32 fr, bool r0) {
      switch (m.op) {
      case LDB:
      case LDUB: h((r0 ? 0x000C : 0x6000) | v << 8 | base << 4); break;
      case LDW:
      case LDUW: h((r0 ? 0x000D : 0x6001) | v << 8 | base << 4); break;
      case LDL:
        if (!r0 && d)
          h(0x5000 | v << 8 | base << 4 | (u32)(d / 4));
        else
          h((r0 ? 0x000E : 0x6002) | v << 8 | base << 4);
        break;
      case STB: h((r0 ? 0x0004 : 0x2000) | base << 8 | v << 4); break;
      case STW: h((r0 ? 0x0005 : 0x2001) | base << 8 | v << 4); break;
      case STL:
        if (!r0 && d)
          h(0x1000 | base << 8 | v << 4 | (u32)(d / 4));
        else
          h((r0 ? 0x0006 : 0x2002) | base << 8 | v << 4);
        break;
      case FLDS:
      case FLDD: h((r0 ? 0xF006 : 0xF008) | fr << 8 | base << 4); break;
      default: h((r0 ? 0xF007 : 0xF00A) | base << 8 | fr << 4); break;
      }
    };
    u32 fr = isFP(v) ? frOf(v) : 0;
    if (!dbl)
      one(fr, viaR0);
    else {
      one(fr + 1, viaR0);
      if (viaR0)
        h(0x7004);  // add #4, r0
      else
        movi(R0, 4);
      one(fr, true);
    }
    if (m.op == LDUB)
      h(0x600C | v << 8 | v << 4);
    if (m.op == LDUW)
      h(0x600D | v << 8 | v << 4);
  }

  RIVR_NOINLINE void pool(const MInst& m) {
    Pool& p = pools[(u32)m.sym];
    if (p.island) {
      i64 end = alignUp(here0 + 4, 4) + p.bytes;
      h(0xA000 | ((u32)((end - here0 - 4) / 2) & 0xfff));
      h(0x0009);
    }
    if (pc() & 2)
      h(0x0009);
    for (const Lit& l : p.ents) {
      switch (l.kind) {
      case L_WORD: b32((u32)l.val); break;
      case L_DWORD:
        b32((u32)l.val);
        b32((u32)((u64)l.val >> 32));
        break;
      // pic: the address from the literal's own (S - .)
      case L_SYM:
        reloc(pic ? REL_REL32 : REL_DIR32, l.skind, l.sym, l.val);
        b32(0);
        break;
      case L_BLOCK:
        if (pic)
          b32(sizing ? 0 : (u32)(boff[l.sym] - pc()));
        else {
          reloc(REL_DIR32, RS_FUNC, f.index, sizing ? 0 : boff[l.sym]);
          b32(0);
        }
        break;
      }
    }
  }

  // the list index of m: encode runs in list order
  RIVR_NOINLINE i32 indexOf(const MInst& m) {
    if (!list.n)
      return -1;
    for (u32 k = cursor; k < list.n; k++)
      if (list[k] == &m) {
        cursor = k + 1;
        return (i32)k;
      }
    for (u32 k = 0; k < cursor && k < list.n; k++)
      if (list[k] == &m) {
        cursor = k + 1;
        return (i32)k;
      }
    return -1;
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    n0 = buf->n;
    here0 = here;
    curPool = curEnt = -1;
    if (!sizing) {
      i32 k = indexOf(m);
      if (k >= 0 && (u32)k < litPool.n) {
        curPool = litPool[(u32)k];
        curEnt = litEnt[(u32)k];
      }
    }
    u32 d = m.r[0], a = m.r[1], b = m.r[2];
    bool dbl = m.imm & 1;
    enum : u8 { EF_COMM = 1,
                EF_IMMI,
                EF_UN,
                EF_CMP,
                EF_CMPZ,
                EF_FP1,
                EF_FCMP,
                EF_RAW,
                EF_D4,
                EF_I2F,
                EF_F2I,
                EF_FCNV };
    static constexpr EncTable16<OP_COUNT> encTab = {
        {ADD, 0x300C, EF_COMM},
        {AND, 0x2009, EF_COMM},
        {OR, 0x200B, EF_COMM},
        {XOR, 0x200A, EF_COMM},
        {ANDI, 0xC900, EF_IMMI},
        {ORI, 0xCB00, EF_IMMI},
        {XORI, 0xCA00, EF_IMMI},
        {NEG, 0x600B, EF_UN},
        {NOT, 0x6007, EF_UN},
        {EXTSB, 0x600E, EF_UN},
        {EXTSW, 0x600F, EF_UN},
        {EXTUB, 0x600C, EF_UN},
        {EXTUW, 0x600D, EF_UN},
        {SWAPB, 0x6008, EF_UN},
        {SWAPW, 0x6009, EF_UN},
        {CMPEQ, 0x3000, EF_CMP},
        {CMPHS, 0x3002, EF_CMP},
        {CMPGE, 0x3003, EF_CMP},
        {CMPHI, 0x3006, EF_CMP},
        {CMPGT, 0x3007, EF_CMP},
        {TST, 0x2008, EF_CMP},
        {CMPPZ, 0x4011, EF_CMPZ},
        {CMPPL, 0x4015, EF_CMPZ},
        {POP, 0x60F6, EF_CMPZ},
        {PUSH, 0x2F06, EF_D4},
        {CLRT, 0x0008, EF_RAW},
        {TRAPA, 0xC31F, EF_RAW},
        {PUSHPR, 0x4F22, EF_RAW},
        {POPPR, 0x4F26, EF_RAW},
        {FNEG, 0xF04D, EF_FP1},
        {FABS, 0xF05D, EF_FP1},
        {FSQRT, 0xF06D, EF_FP1},
        {FCMPEQ, 0xF004, EF_FCMP},
        {FCMPGT, 0xF005, EF_FCMP},
        {FLOAT, 0xF02D, EF_I2F},
        {FMOVSR, 0xF00D, EF_I2F},
        {FTRC, 0xF03D, EF_F2I},
        {FMOVRS, 0xF01D, EF_F2I},
        {FCNVSD, 0x1D | (0xAD << 8), EF_FCNV},
        {FCNVDS, 0xBD | (0x0D << 8), EF_FCNV},
    };
    if (m.op < OP_COUNT && encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (encTab.fmt[m.op]) {
      case EF_COMM:
        if (d == b)
          std::swap(a, b);
        mov(d, a);
        h(v | d << 8 | b << 4);
        break;
      case EF_IMMI:
        mov(R0, a);
        h(v | ((u32)m.imm & 0xff));
        mov(d, R0);
        break;
      case EF_UN:
      case EF_CMP: h(v | d << 8 | a << 4); break;
      case EF_CMPZ: h(v | d << 8); break;
      case EF_FP1:
        fmovr(d, a, dbl);
        h(v | frOf(d) << 8);
        break;
      case EF_FCMP: h(v | frOf(d) << 8 | frOf(a) << 4); break;
      case EF_RAW: h(v); break;
      case EF_D4: h(v | d << 4); break;
      case EF_I2F:
        h(0x405A | a << 8);
        h(v | frOf(d) << 8);
        break;
      case EF_F2I:
        h(v | frOf(a) << 8);
        h(0x005A | d << 8);
        break;
      case EF_FCNV:
        h(0xF000 | (v & 0xff) | frOf(a) << 8);
        h(0xF000 | (v >> 8) | frOf(d) << 8);
        break;
      }
      return;
    }
    switch (m.op) {
    case SUB:
      if (d == b && d != a) {
        h(0x600B | d << 8 | d << 4);
        h(0x300C | d << 8 | a << 4);
        break;
      }
      mov(d, a);
      h(0x3008 | d << 8 | b << 4);
      break;
    case ADDI:
      mov(d, a);
      if (fits8(m.imm)) {
        if (m.imm)
          h(0x7000 | d << 8 | ((u32)m.imm & 0xff));
        break;
      }
      litLoad(R0, false);
      h(0x300C | d << 8);
      break;
    case MUL:
      h(0x0007 | b << 8 | a << 4);
      h(0x001A | d << 8);
      break;
    case MULHU:
      h(0x3005 | b << 8 | a << 4);
      h(0x000A | d << 8);
      break;
    case SHLI:
    case SHRLI:
    case SHRAI:
      mov(d, a);
      shiftImm(d, (u32)m.imm & 31, m.op - SHLI);
      break;
    // shld/shad by a count's sign: right shifts by the negated count, masked
    // to 0..31 unless it is known to be below 32
    case SHL:
    case SHRL:
    case SHRA: {
      u32 c = b;
      if (d == c && d != a) {
        mov(R0, c);
        c = R0;
      }
      mov(d, a);
      bool below = m.imm & 1;
      if (m.op == SHL) {
        if (!below) {
          mov(R0, c);
          h(0xC91F);
          c = R0;
        }
        h(0x400D | d << 8 | c << 4);
        break;
      }
      if (below)
        h(0x600B | c << 4);  // neg c, r0
      else {
        mov(R0, c);
        h(0xC91F);
        h(0x600B);
      }
      h((m.op == SHRA ? 0x400C : 0x400D) | d << 8);
      break;
    }
    case CMPEQI:
      mov(R0, d);
      h(0x8800 | ((u32)m.imm & 0xff));
      break;
    // the subtrahend in the destination goes through r0
    case ADDC:
    case SUBC:
      if (d == b && d != a) {
        if (m.op == ADDC)
          std::swap(a, b);
        else {
          mov(R0, b);
          b = R0;
        }
      }
      mov(d, a);
      h((m.op == ADDC ? 0x300Eu : 0x300Au) | d << 8 | b << 4);
      break;
    case MOVT:
      if (!m.imm)
        h(0x0029 | d << 8);
      else {
        movi(d, -1);
        h(0x600A | d << 8 | d << 4);
      }
      break;
    // d = cond ? a : b, cond is T == (imm & 1)
    case SEL:
    case FSEL: {
      bool t = m.imm & 1, f2 = m.op == FSEL && (m.imm & 2);
      auto mv = [&](u32 x, u32 y) { if (m.op == SEL) mov(x, y); else fmovr(x, y, f2); };
      i64 skip = f2 ? 1 : 0;
      if (d == a && d == b)
        break;
      if (d == a) {
        bcond(t, skip);
        mv(d, b);
        break;
      }
      if (d != b)
        mv(d, b);
      bcond(!t, skip);
      mv(d, a);
      break;
    }
    case BCC: {
      bool t = m.imm & 1;
      i64 to = target(m);
      if (st == 0) {
        bcond(t, (to - here - 4) / 2);
        break;
      }
      if (st == 1) {
        bcond(!t, 1);
        h(0xA000 | ((u32)((to - here - 6) / 2) & 0xfff));
        h(0x0009);
        break;
      }
      bcond(!t, 6);
      far(to, here + 2);
      h(0x0009);
      break;
    }
    case P_J: {
      i64 to = target(m);
      if (st == 0)
        h(0xA000 | ((u32)((to - here - 4) / 2) & 0xfff));
      else
        far(to, here);
      if (!(m.imm & 1))
        h(0x0009);
      break;
    }
    case LDB:
    case LDW:
    case LDL:
    case LDUB:
    case LDUW:
    case STB:
    case STW:
    case STL:
    case FLDS:
    case FLDD:
    case FSTS:
    case FSTD:
      mem(m);
      break;
    case FADD:
    case FSUB:
    case FMUL:
    case FDIV: {
      if (d != a) {
        if (d == b)
          fatal("internal: two-address float operation in '%s'", S(f.name));
        fmovr(d, a, dbl);
      }
      h(0xF000 | frOf(d) << 8 | frOf(b) << 4 | (u32)(m.op - FADD));
      break;
    }
    case FMAC:
      if (d != a || m.r[2] != D0)
        fatal("internal: fmac operands in '%s'", S(f.name));
      h(0xF00E | frOf(d) << 8 | frOf(m.r[3]) << 4);
      break;
    case FADDV:
      if (d != a)
        fatal("internal: two-address float operation in '%s'", S(f.name));
      h(0xF000 | frOf(d) << 8 | (frOf(b) + 3) << 4);
      break;
    case FIPR:
      if (d != a)
        fatal("internal: fipr operands in '%s'", S(f.name));
      h(0xF0ED | (d - FV0) << 10 | (b - FV0) << 8);
      break;
    case VEXT: fmov(frOf(d), frOf(a) + 3); break;
    case VSPLAT:
      for (u32 j = 0; j < 4; j++)
        fmov(frOf(d) + j, frOf(a));
      break;
    case VMV:
      for (u32 j = 0; j < 4; j++)
        fmov(frOf(d) + j, frOf(a) + j);
      break;
    case VLD:
    case VST: vmem(m); break;
    // b > a, else a == b
    case FCMPLE:
      h(0xF005 | frOf(a) << 8 | frOf(d) << 4);
      bcond(true, 0);
      h(0xF004 | frOf(d) << 8 | frOf(a) << 4);
      break;
    case FADDU:
      h(0x4011 | m.r[3] << 8);
      bcond(true, 0);
      h(0xF000 | frOf(d) << 8 | frOf(b) << 4);
      break;
    case FPUSH: h(0xFF0B | (u32)m.imm << 4); break;
    case FPOP: h(0xF0F9 | (u32)m.imm << 8); break;
    case SPADJ:
      if (fits8(m.imm)) {
        h(0x7F00 | ((u32)m.imm & 0xff));
        break;
      }
      litLoad(R3, false);
      h(0x3F3C);
      break;
    // sts fpscr, r0; PR is bit 3 of the swapped halves; lds r0, fpscr
    case P_FPSCR:
      h(0x006A);
      h(0x6009);
      h(m.imm ? 0xCB08 : 0xC9F7);
      h(0x6009);
      h(0x406A);
      break;
    case P_POOL: pool(m); break;
    case P_ALIGN:
      if (pc() & 2)
        h(0x0009);
      break;
    case P_MV: mov(d, a); break;
    case P_FMV: fmovr(d, a, !m.imm); break;
    case P_LI: konst(d, m.imm); break;
    case P_FLI:
      litLoad(R0, true);
      if (m.aux) {
        h(0xF008 | frOf(d) << 8);
        break;
      }
      h(0xF009 | (frOf(d) + 1) << 8);
      h(0xF008 | frOf(d) << 8);
      break;
    // pic: mov.l, mova of the same literal, add
    case P_LA:
    case P_LAF:
    case P_LAB:
      if (m.flags & MF_HERE) {
        h(0xC700);  // mova @(0,pc), r0
        mov(d, R0);
        break;
      }
      litLoad(d, false);
      if (pic) {
        litLoad(R0, true);
        h(0x300C | d << 8);
      }
      break;
    // a nop in the delay slot unless filled
    case P_JR:
      h(0x402B | d << 8);
      if (!(m.imm & 1))
        h(0x0009);
      break;
    case P_CALLR:
      h(0x400B | d << 8);
      if (!(m.imm & 1))
        h(0x0009);
      break;
    case P_CALL:
    case P_TAIL: {
      u32 jmp = m.op == P_TAIL ? 0x402B : 0x400B;  // jmp @Rn / jsr @Rn
      if (pic) {
        litLoad(R1, false);
        litLoad(R0, true);
        h(0x310C);
        h(jmp | 1 << 8);
      } else {
        litLoad(R0, false);
        h(jmp);
      }
      if (!(m.imm & 1))
        h(0x0009);
      break;
    }
    case P_RET:
      h(0x000B);
      if (!(m.imm & 1))
        h(0x0009);
      break;
    case P_ENTRY:
    case P_CFI: break;
    default: fatal("internal: cannot encode '%s'", nthStr(names, m.op));
    }
  }

  RIVR_NOINLINE u32 maxSize(const MInst& m) {
    if (m.flags & MF_DBG)
      return 0;
    if (m.op == OP_ASM)
      return (*f.asms)[m.sym].bytes.n;
    if (m.op == P_ALIGN)
      return 2;
    Vec<u8> tmp;
    Vec<Reloc> dummy;
    Vec<u8>* b = buf;
    Vec<Reloc>* r = rel;
    buf = &tmp;
    rel = &dummy;
    sizing = true;
    encode(m, m.op == BCC ? 2 : m.op == P_J ? 1
                                            : 0,
           0);
    sizing = false;
    buf = b;
    rel = r;
    return tmp.n;
  }
  RIVR_NOINLINE static bool transfer(const MInst& m) {
    return !(m.flags & MF_DBG) &&
           (m.op == P_J || m.op == P_RET || m.op == P_JR || m.op == P_CALL || m.op == P_CALLR || m.op == P_TAIL);
  }
  static bool filled(const MInst& m) { return transfer(m) && (m.imm & 1); }
  static bool barrier(const MInst& m) { return transfer(m) && m.op != P_CALL && m.op != P_CALLR; }

  // one 16-bit instruction that may run in a delay slot: no transfer, no
  // PC-relative load (slot illegal instructions), no r0 of its own, no pr
  RIVR_NOINLINE static bool slotable(const MInst& m) {
    if (m.flags & MF_DBG || m.cfi & CFI_RESTATE)
      return false;
    switch (m.op) {
    case P_MV: return m.r[0] != m.r[1];
    case P_FMV: return m.imm && m.r[0] != m.r[1];
    case P_LI: return fits8(m.imm);
    case ADDI: return m.r[0] == m.r[1] && fits8(m.imm) && m.imm;
    case SPADJ: return fits8(m.imm) && m.imm;
    case NEG:
    case NOT:
    case EXTSB:
    case EXTSW:
    case EXTUB:
    case EXTUW:
    case SWAPB:
    case SWAPW:
    case PUSH:
    case POP:
    case FPUSH:
    case FPOP:
      return true;
    case ADD:
    case AND:
    case OR:
    case XOR: return m.r[0] == m.r[1] || m.r[0] == m.r[2];
    case SUB: return m.r[0] == m.r[1];
    case MOVT: return !m.imm;
    case LDL:
    case STL: return !m.index && memDirect(m);
    case LDB:
    case LDW:
    case STB:
    case STW:
    case FLDS:
    case FSTS: return !m.index && !m.imm;
    default: return false;
    }
  }
  // The delay slots of rts, jsr, jmp and bra take the instruction before
  // (past debug markers and the call frame notes after it, which move
  // along) when it is slotable, keeps r0 for a call or bra (their target
  // or offset) and the register of jsr and jmp. The transfer is marked
  // filled (imm bit 0); its CFI_RESTATE goes to the end of the slot.
  RIVR_NOINLINE void fill(u32 tb) {
    Vec<MInst> moved, dbg;
    for (u32 b = 0; b < tb; b++) {
      Vec<MInst>& in = f.blocks[b].insts;
      i32 slot = -1;
      for (u32 k = 0; k < in.n; k++) {
        MInst& t = in[k];
        if (!transfer(t))
          continue;
        i32 x = (i32)k - 1;
        while (x >= 0 && ((in[(u32)x].flags & MF_DBG) || in[(u32)x].op == P_CFI))
          x--;
        if (x < 0 || x == slot || !slotable(in[(u32)x]))
          continue;
        const MInst& m = in[(u32)x];
        bool ok = true;
        for (u32 j = 0; j < (u32)m.nd + m.nu; j++) {
          ok &= t.op == P_RET || m.r[j] != R0;
          ok &= !(pic && (t.op == P_CALL || t.op == P_TAIL) && m.r[j] == R1);
          ok &= !((t.op == P_CALLR || t.op == P_JR) && j < m.nd && m.r[j] == t.r[0]);
        }
        if (!ok)
          continue;
        moved.clear();
        dbg.clear();
        for (u32 j = (u32)x; j < k; j++)
          (in[j].flags & MF_DBG ? dbg : moved).push(in[j]);
        MInst tr = t;
        tr.imm |= 1;
        if (tr.cfi & CFI_RESTATE) {
          tr.cfi &= ~CFI_RESTATE;
          moved.back().cfi |= CFI_RESTATE;
        }
        u32 at = (u32)x;
        for (const MInst& d : dbg)
          in[at++] = d;
        in[at++] = tr;
        slot = (i32)at;
        for (const MInst& d : moved)
          in[at++] = d;
        k = at - 1;
      }
    }
  }

  // Literal pools after the code that loads from them (mov.l and mova reach
  // 1020 bytes forward), placed by maximal instruction sizes so that the
  // relaxation only brings them closer: at an unconditional transfer while
  // the pending entries still reach the next one, else in an island
  // branched over. The jump tables after the code are aligned.
  void prepare() override {
    u32 nb = f.blocks.n, tb = nb;
    for (u32 b = 0; b < nb && tb == nb; b++)
      for (const MInst& m : f.blocks[b].insts)
        if (m.op == OP_TABLE) {
          tb = b;
          break;
        }
    fill(tb);
    struct At {
      u32 b, j;
    };
    Vec<At> flat;
    for (u32 b = 0; b < tb; b++)
      for (u32 j = 0; j < f.blocks[b].insts.n; j++)
        flat.push(At{b, j});
    u32 n = flat.n;
    Vec<u32> size;
    size.resize(n);
    for (u32 k = 0; k < n; k++)
      size[k] = maxSize(f.blocks[flat[k].b].insts[flat[k].j]);
    // the slot after a filled transfer stays with it, after a filled jump
    // it ends the code that falls through
    Vec<u8> glue, bar;
    glue.resize(n);
    bar.resize(n);
    for (u32 k = 0; k < n; k++) {
      const MInst& m = f.blocks[flat[k].b].insts[flat[k].j];
      const MInst* p = k ? &f.blocks[flat[k - 1].b].insts[flat[k - 1].j] : nullptr;
      glue[k] = p && filled(*p);
      bar[k] = (barrier(m) && !filled(m)) || (glue[k] && barrier(*p));
    }
    struct Pend {
      Lit l;
      i64 ref;
      u32 off;
    };
    Vec<Pend> pend;
    u32 pbytes = 0;
    Vec<i32> asPool, asEnt;
    asPool.assign(n, -1);
    asEnt.assign(n, -1);
    Vec<u32> after;
    const i64 LIM = 1020, HDR = 6;
    auto inst = [&](u32 k) -> const MInst& { return f.blocks[flat[k].b].insts[flat[k].j]; };
    auto find = [&](const Lit& l, const Vec<Pend>& p) -> i32 {
      for (u32 e = 0; e < p.n; e++)
        if (p[e].l == l)
          return (i32)e;
      return -1;
    };
    auto fits = [&](i64 s, const Vec<Pend>& p) {
      for (const Pend& e : p)
        if (s + HDR + e.off - e.ref > LIM)
          return false;
      return true;
    };
    i64 pos = 0;
    auto dump = [&](u32 k, bool island) {
      Pool& p = pools.add();
      p.island = island;
      for (const Pend& e : pend) {
        p.ents.push(e.l);
        p.offs.push(e.off);
      }
      p.bytes = pbytes;
      after.push(k);
      pos += (island ? 4 : 0) + 2 + pbytes;
      pend.clear();
      pbytes = 0;
    };
    i32 lastReal = -1;
    Vec<Pend> ahead;
    auto copy = [&](Vec<Pend>& to) { to.clear(); for (const Pend& e : pend) to.push(e); };
    for (u32 k = 0; k < n; k++) {
      Lit l;
      bool has = litOf(inst(k), l) && !(inst(k).flags & MF_DBG);
      // the pending pool must still reach past k (and its slot), else an
      // island before it
      if (pend.n && lastReal >= 0 && !glue[k]) {
        copy(ahead);
        if (has && find(l, pend) < 0)
          ahead.push(Pend{l, pos, pbytes});
        i64 sz = size[k] + (k + 1 < n && glue[k + 1] ? size[k + 1] : 0);
        if (!fits(pos + sz, ahead))
          dump((u32)lastReal, !bar[(u32)lastReal]);
      }
      if (has) {
        i32 e = find(l, pend);
        if (e < 0) {
          pend.push(Pend{l, pos, pbytes});
          pbytes += l.size();
          e = (i32)pend.n - 1;
        }
        asPool[k] = (i32)pools.n;
        asEnt[k] = e;
      }
      pos += size[k];
      if (!(inst(k).flags & MF_DBG))
        lastReal = (i32)k;
      if (!bar[k] || !pend.n)
        continue;
      // postponed to the next transfer when everything reaches it
      copy(ahead);
      u32 ab = pbytes;
      i64 s = pos;
      u32 j = k + 1;
      for (; j < n; j++) {
        Lit x;
        if (litOf(inst(j), x) && !(inst(j).flags & MF_DBG) && find(x, ahead) < 0) {
          ahead.push(Pend{x, s, ab});
          ab += x.size();
        }
        s += size[j];
        if (bar[j])
          break;
      }
      if (j == n || !fits(s, ahead))
        dump(k, false);
    }
    if (pend.n)
      dump((u32)lastReal, !bar[(u32)lastReal]);
    // the pools into the blocks, from the last on
    for (u32 p = pools.n; p-- > 0;) {
      At at = flat[after[p]];
      MInst m = mP(P_POOL);
      m.sym = p;
      m.imm = pools[p].island;
      f.blocks[at.b].insts.insert(at.j + 1, m);
    }
    if (tb < nb && tb)
      pushP(f.blocks[tb - 1].insts, P_ALIGN);
    // by list index (run's order), the literal of each instruction
    u32 k = 0;
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts) {
        bool own = b < tb && m.op != P_POOL && m.op != P_ALIGN;
        if (m.op == P_POOL)
          poolAt.push(litPool.n);
        litPool.push(own ? asPool[k] : -1);
        litEnt.push(own ? asEnt[k] : -1);
        if (own)
          k++;
      }
    if (poolAt.n != pools.n || k != n)
      fatal("internal: literal pool placement in '%s'", S(f.name));
  }
};

}  // namespace

void SH4::emit(MFunc& f, Obj& o) {
  ShEmitter e(f, o, pic);
  e.run();
}

// _start: main through jsr (argc the word at r15 in r4, argv in r5, its
// add in the delay slot), exit with its result (trapa, number 1 in r3)
void SH4::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  while (o.text.n % 4)
    o.text.push(0);
  o.startOff = o.text.n;
  auto put = [&](u32 v) { putN(o.text, v, 2, false); };
  if (args) {
    put(0x64F2);  // mov.l @r15, r4
    put(0x65F3);  // mov r15, r5
  }
  put(0xD002);                               // mov.l @(12,pc), r0
  put(0x400B);                               // jsr @r0
  put(args ? 0x7504 : 0x0009);               // add #4, r5 / nop
  put(mainTy == IT_VOID ? 0xE400 : 0x6403);  // mov #0, r4 / mov r0, r4
  put(0xE301);                               // mov #1, r3
  put(0xC31F);                               // trapa #0x1f
  o.relocs.push(Reloc{o.text.n, REL_DIR32, RS_FUNC, mainIdx, 0});
  putN(o.text, 0, 4, false);
  o.startSize = o.text.n - o.startOff;
}

void SH4::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  if (r.kind == REL_REL32) {
    setN(&o.text[r.off], S - P, 4, false);
    return;
  }
  if (S > 0xffffffffull)
    fatal("relocation out of range");
  setN(&o.text[r.off], S, 4, false);
}

// R_SH_DIR32, R_SH_REL32, the addend in the RELA entry
void SH4::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) { out.push(ElfReloc{r.off, r.kind == REL_REL32 ? 2u : 1u, 0, false}); }

const char* SH4::opName(u16 op) { return nthStr(names, op); }

const char* SH4::regName(u32 r, char* buf) {
  if (r >= D0 && r < D0 + 8)
    snprintf(buf, REG_NAME_SIZE, "dr%u", 2 * (r - D0));
  else if (isFO(r))
    snprintf(buf, REG_NAME_SIZE, "fr%u", frOf(r));
  else if (isFV(r))
    snprintf(buf, REG_NAME_SIZE, "fv%u", frOf(r));
  else if (r == SP)
    snprintf(buf, REG_NAME_SIZE, "r15");
  else if (r < 16)
    snprintf(buf, REG_NAME_SIZE, "r%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 SH4::symKind(u16 op) {
  if (op == P_J || op == BCC || op == P_LAB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_TAIL || op == P_LAF)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace sh4

Target* targetSH4() { return new sh4::SH4(); }
