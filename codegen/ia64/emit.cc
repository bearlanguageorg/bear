// rivr - IA-64 frame layout with the register stack, bundling, encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Instructions are packed in program order into bundles of three slots
// by template, with a stop before every instruction that would read or
// write a register written earlier in its instruction group (RAW and WAW),
// except where the architecture allows it: writes under complementary
// predicates of one compare, and branches reading predicates, branch
// registers and ar.pfs written in their group (Intel Itanium Architecture
// Software Developer's Manual, vol. 1, 3.4 "Instruction Sequencing").
#include "ia64.h"
#include "codegen/emit.h"
#include "codegen/frame.h"
#include "codegen/modsched.h"

namespace ia64 {

static const char* names[OP_COUNT] = {
    "add",
    "sub",
    "and",
    "or",
    "xor",
    "andcm",
    "adds",
    "subi",
    "andi",
    "ori",
    "xori",
    "shladd",
    "movi",
    "cmp",
    "shl",
    "shr",
    "shr.u",
    "dep.z",
    "extr",
    "extr.u",
    "shrp",
    "mux1.rev",
    "unpack.l",
    "unpack.h",
    "fmin",
    "fmax",
    "padd",
    "padd.uuu",
    "psub",
    "pmpyshr2",
    "pmpyshr2.u",
    "pmpy2.r",
    "dep",
    "mix2.r",
    "pack2.uss",
    "mux2",
    "pshl",
    "pshr",
    "pshr.u",
    "psplat",
    "ldf8",
    "stf8",
    "fpma",
    "fpms",
    "fpneg",
    "fpack",
    "setp",
    "sel",
    "ld1",
    "ld2",
    "ld4",
    "ld8",
    "ldfs",
    "ldfd",
    "ldf.fill",
    "lfetch",
    "st1",
    "st2",
    "st4",
    "st8",
    "stfs",
    "stfd",
    "stf.spill",
    "fma",
    "fms",
    "fnma",
    "fmerge.s",
    "fmerge.ns",
    "fcmp",
    "fcvt.fx.trunc",
    "fcvt.fxu.trunc",
    "fcvt.xf",
    "xma.l",
    "xma.hu",
    "setf.sig",
    "setf.d",
    "setf.s",
    "getf.sig",
    "getf.d",
    "getf.s",
    "br.cond",
    "fdiv.d",
    "fdiv.s",
    "fsqrt.d",
    "fsqrt.s",
    "idiv",
    "idiv.u",
    "irem",
    "irem.u",
    "alloc",
    "mov.fb0",
    "mov.tb0",
    "mov.tpfs",
    "mov.flc",
    "mov.tlc",
    "br.cloop",
    "mov.fpr",
    "mov.tpr",
    "mov.tec",
    "mov.prrot",
    "clrrrb",
    "br.ctop",
    "br.wtop",
    "bsp",
    "syscall",
    "mov",
    "fmov",
    "la",
    "laf",
    "lab",
    "br",
    "jr",
    "call",
    "callr",
    "tail",
    "ret",
    "entry",
};

static bool fits14(i64 v) { return v >= -8192 && v <= 8191; }
static bool fits22(i64 v) { return v >= -(1 << 21) && v < (1 << 21); }

IA64::IA64() {
  name = "ia64";
  elfMachine = 50;  // EM_IA_64
  elfFlags = 0x10;  // EF_IA_64_ABI64
  // the frame table's CFA on the register stack (gdb's numbers): ar.bsp plus the
  // locals of the frame, where its callees' frames start; b0 in a stacked register
  dwarfSP = 351;
  dwarfRA = 320;
  regStack = true;
  pageSize = 0x10000;
  baseAddr = 0x4000000000000000ull;  // region 2, the text region of Linux
  cc = CC_IA64;
  abiExt = ABI_EXT_NONE;
  // multiplication in the float unit, division and square root by helpers;
  // misaligned accesses trap (the kernel emulates them)
  mulDigits = 4;
  shAdd = 0x1e;  // shladd
  balance = true;
  features = FT_MUL | FT_ROT32 | FT_ROT64 | FT_BSWAP | FT_SELECT | FT_FMA | FT_FMOVE | FT_CMP32 | FT_CLOOP | FT_FMINMAX | FT_PREFETCH;
  // no displacements; post-increments by 9 bits
  addr.dispLo = addr.dispHi = 0;
  addr.post = 0xff;
  addr.updLo = -256;
  addr.updHi = 255;
  // lfetch 352 bytes ahead, as IA-32 EL's translated streams (to be tuned
  // on the 9140M), of 64-byte L1D lines
  prefetchAhead = 352;
  prefetchLine = 64;
  elfAbs32 = 0x25;    // R_IA64_DIR32LSB
  elfAbsWord = 0x27;  // R_IA64_DIR64LSB
  funcDesc = true;
  elfFptrWord = 0x47;  // R_IA64_FPTR64LSB
  // shared objects: R_IA64_REL64LSB; the loader's descriptors take gp from
  // DT_PLTGOT, the start of the text as in the code (LS_GP)
  elfRelative = 0x6f;
  dynGp = true;
  gpSym = "__gp";
  picObjects = false;
  // static scratch registers, the outputs, inputs and locals of the frame;
  // r2 and r3 are address temporaries, r30 and r31 spill scratch
  for (u32 r = 8; r <= 11; r++)
    ri.order[RC_INT].push(r);
  for (u32 r = 14; r <= 29; r++)
    ri.order[RC_INT].push(r);
  for (u32 r = 0; r < NOUT; r++)
    ri.order[RC_INT].push(OUT0 + r);
  for (u32 r = 0; r < NIN; r++)
    ri.order[RC_INT].push(IN0 + r);
  // four locals stay for ar.pfs, b0, ar.lc and pr
  for (u32 r = 0; r < NLOC - 4; r++)
    ri.order[RC_INT].push(LOC0 + r);
  for (u32 r : ri.order[RC_INT])
    ri.allocatable.set(r);
  for (u32 r = 2; r <= 31; r++)
    if (r < 4 || r > 7)
      ri.callerSaved.set(r);
  ri.callerSaved.clr(SP);
  ri.callerSaved.clr(TP);
  for (u32 r = 0; r < NOUT; r++)
    ri.callerSaved.set(OUT0 + r);
  ri.scratch[RC_INT][0] = R30;
  ri.scratch[RC_INT][1] = R31;
  // f8-f15 and f32-f127 scratch, f16-f31 preserved; f6 and f7 spill scratch
  for (u32 r = 0; r < 128; r++)
    ri.cls[F0 + r] = RC_FP;
  for (u32 r = 8; r <= 15; r++)
    ri.order[RC_FP].push(F0 + r);
  for (u32 r = 32; r < 128; r++)
    ri.order[RC_FP].push(F0 + r);
  for (u32 r = 16; r <= 31; r++) {
    ri.order[RC_FP].push(F0 + r);
    ri.calleeSaved.set(F0 + r);
  }
  for (u32 r : ri.order[RC_FP])
    ri.allocatable.set(r);
  for (u32 r = 6; r < 128; r++)
    if (r < 16 || r > 31)
      ri.callerSaved.set(F0 + r);
  ri.scratch[RC_FP][0] = F6;
  ri.scratch[RC_FP][1] = F7;
  // never allocated: the division sequences use f6 and f7, the loop versioning checks r30 and r31
  // 8 aligned bytes: byte, half and word lanes (shifts of halves and
  // words, products of halves), f32 pairs (no division)
  features |= FT_VEC;
  vec.bytes = 8;
  vec.align = 8;
  vec.regs = 16;
  vec.unpack = true;
  vec.caps[0] = VC_ADD | VC_LOGIC | VC_USAT;
  vec.caps[1] = VC_INT | VC_MUL | VC_WIDEN | VC_USAT;
  vec.caps[2] = VC_INT | VC_MUL | VC_WIDEN;
  vec.caps[4] = VC_FADD | VC_FMUL;
}

// division and square root: the operation itself, Intel's sequences
const char* IA64::helpers() {
  return "fn i64 __divdi3(i64 a, i64 b) { a / b }\n"
         "fn u64 __udivdi3(u64 a, u64 b) { a / b }\n"
         "fn i64 __moddi3(i64 a, i64 b) { a % b }\n"
         "fn u64 __umoddi3(u64 a, u64 b) { a % b }\n"
         "fn f64 __rv_fdiv(f64 a, f64 b) { a / b }\n"
         "fn f32 __rv_fdivf(f32 a, f32 b) { a / b }\n"
         "fn f64 __rv_sqrt(f64 a) { sqrt(a) }\n"
         "fn f32 __rv_sqrtf(f32 a) { sqrt(a) }\n";
}

void IA64::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  clobber = false;
  for (u32 j = 0; j < m.nd; j++)
    defs.push(m.r[j]);
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    uses.push(m.r[j]);
  auto regs = [&](Vec<u32>& out, u32 aux) {
    for (u32 k = 0; k < 8; k++)
      if (aux >> k & 1)
        out.push((m.op == P_ENTRY || m.op == P_TAIL ? IN0 : OUT0) + k);
    if (m.op == P_RET) {
      for (u32 k = 0; k < 4; k++)
        if (aux >> (8 + k) & 1)
          out.push(R8 + k);
    } else if (aux >> 8 & 1)
      out.push(R8);
    for (u32 k = 0; k < 8; k++)
      if (aux >> (12 + k) & 1)
        out.push(F8 + k);
  };
  switch (m.op) {
  case P_ENTRY: regs(defs, m.aux); break;
  case P_RET:
  case P_TAIL: regs(uses, m.aux); break;
  case P_CALL:
  case P_CALLR:
    regs(uses, m.aux);
    for (u32 k = 0; k < 4; k++)
      defs.push(R8 + k);
    for (u32 k = 0; k < 8; k++)
      defs.push(F8 + k);
    clobber = true;
    break;
  case SYSCALL:
    uses.push(R15);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(OUT0 + k);
    defs.push(R8);
    clobber = true;
    break;
  case IDIVS:
  case IDIVU:
  case IREMS:
  case IREMU:
    for (u32 r = F8; r <= F14; r++)
      defs.push(r);
    break;
  case FDIVD:
  case FDIVS:
  case FSQRTD:
  case FSQRTS:
    uses.push(F8);
    if (m.op == FDIVD || m.op == FDIVS)
      uses.push(F9);
    defs.push(F8);
    defs.push(F10);
    if (m.op == FDIVD || m.op == FSQRTD)
      defs.push(F11);
    if (m.op == FSQRTD || m.op == FSQRTS)
      defs.push(F9);
    break;
  default: break;
  }
}

MInst IA64::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_FP ? LDFF : LD8, reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  m.aux = 2;
  return m;
}

MInst IA64::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_FP ? STFSP : ST8, SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  m.aux = 2;
  return m;
}

bool IA64::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// The register frame: inputs, locals (with ar.pfs and b0 saved by
// functions that call), outputs, renamed to r32 and up; alloc sizes it
// unless the function only reads its incoming arguments. The memory frame:
// 16 bytes scratch for callees, their stack arguments, the slots, and the
// preserved float registers.
void IA64::finalize(MFunc& f) {
  i32 maxIn = -1, maxLoc = -1, maxOut = -1;
  u32 nargs = 0;
  bool lc = false;
  auto isSelfWhile = [&](u32 b) {
    if (f.level < 2)
      return false;
    u32 nBr = 0, nBody = 0;
    bool self = false;
    for (const MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      if (m.op == P_CALL || m.op == P_CALLR)
        return false;
      if (m.op == BRC) {
        nBr++;
        if (m.sym == b && (m.imm == 6 || m.imm == 7))
          self = true;
        else if (m.sym < f.blocks.n && (m.imm == 6 || m.imm == 7)) {
          for (const MInst& x : f.blocks[m.sym].insts)
            if (!(x.flags & MF_DBG)) {
              if (x.op == P_J && x.sym == b)
                self = true;
              break;
            }
        }
      } else if (m.op != P_J && m.op != CLOOP && m.op != CTOP && m.op != WTOP)
        nBody++;
    }
    return self && nBr == 1 && nBody >= 2;
  };
  for (u32 b = 0; b < f.blocks.n; b++) {
    if (isSelfWhile(b))
      lc = true;
    for (MInst& m : f.blocks[b].insts) {
      lc |= m.op == MOVTLC;
      if (m.op == P_ENTRY || m.op == P_TAIL)
        for (u32 k = 0; k < 8; k++)
          if (m.aux >> k & 1) {
            if (m.op == P_ENTRY)
              nargs = k + 1;
            if ((i32)k > maxIn)
              maxIn = (i32)k;
          }
      if (m.flags & MF_DBG)
        continue;
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++) {
        u32 r = m.r[j];
        if (r >= IN0 && r < LOC0) {
          if ((i32)(r - IN0) > maxIn)
            maxIn = (i32)(r - IN0);
        } else if (r >= LOC0 && r < OUT0) {
          if ((i32)(r - LOC0) > maxLoc)
            maxLoc = (i32)(r - LOC0);
        } else if (r >= OUT0 && r < F0) {
          if ((i32)(r - OUT0) > maxOut)
            maxOut = (i32)(r - OUT0);
        }
      }
    }
  }
  u32 nin = (u32)(maxIn + 1), nloc = (u32)(maxLoc + 1), nout = (u32)(maxOut + 1);
  bool calls = f.hasCalls;
  // a frame of its own unless only the incoming arguments are used
  bool alloc = calls || lc || nloc || nout || nin > nargs;
  u32 pfs = R2, rp = 0, lcs = 0, prs = 0;
  if (calls) {
    pfs = LOC0 + nloc;
    rp = LOC0 + nloc + 1;
    nloc += 2;
  }
  // the preserved loop count in a local
  // and the preserved rotating predicates of pipelined loops
  if (lc) {
    lcs = LOC0 + nloc;
    prs = LOC0 + nloc + 1;
    nloc += 2;
  }
  auto rename = [&](u32 r) {
    if (r >= IN0 && r < LOC0)
      return 32 + (r - IN0);
    if (r >= LOC0 && r < OUT0)
      return 32 + nin + (r - LOC0);
    if (r >= OUT0 && r < F0)
      return 32 + nin + nloc + (r - OUT0);
    return r;
  };
  if (alloc)
    pfs = rename(pfs);
  if (calls)
    rp = rename(rp);
  if (lc) {
    lcs = rename(lcs);
    prs = rename(prs);
  }

  i64 off = calls ? 16 + alignUp(f.outArgs, 8) : 0;
  for (MSlot& s : f.slots) {
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
  }
  Vec<std::pair<u32, i64>> saved;
  for (u32 r = F16; r <= F31; r++)
    if (f.usedRegs.has(r)) {
      off = alignUp(off, 16);
      saved.push(std::make_pair(r, off));
      off += 16;
    }
  i64 F = alignUp(off, 16);
  if (F > INT32_MAX - 0x10000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;

  // the blocks that need each part of the frame (shrink-wrapped below):
  // calls b0 and ar.pfs, counted loops ar.lc and the rotating predicates,
  // the stack frame its slots, stack arguments, calls (their scratch
  // area) and the preserved float registers
  u32 nb = f.blocks.n;
  Vec<u8> needC, needL, needF;
  needC.resize(nb);
  needL.resize(nb);
  needF.resize(nb);
  needC.fill(0);
  needL.fill(0);
  needF.fill(0);
  for (u32 b = 0; b < nb; b++) {
    if (isSelfWhile(b))
      needL[b] = 1;
    for (MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      bool call = m.op == P_CALL || m.op == P_CALLR;
      needC[b] |= call;
      needL[b] |= m.op == MOVTLC;
      bool st = call || (m.flags & (MF_FRAME | MF_INARG));
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        st |= m.r[j] == SP || (m.r[j] >= F16 && m.r[j] <= F31);
      needF[b] |= st;
    }
  }
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG) {
        for (u32 p = 0; p < dbgPieces(m); p++)
          if (dbgKind(m, p) == DK_REG)
            m.r[p] = rename(m.r[p]);
        continue;
      }
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        m.r[j] = rename(m.r[j]);
      if (m.flags & MF_FRAME)
        m.imm += f.slots[m.sym].offset;
      else if (m.flags & MF_INARG)
        m.imm += F;
      m.flags &= MF_HERE | MF_DBG | MF_VOL;
    }
  // alloc at the entry (values in stacked registers live across all
  // paths); the parts saved where their blocks need them (savePoint), each
  // restored before the returns its save dominates
  Vec<i32> idom;
  blockDominators(f, idom);
  u32 sC = calls ? savePoint(f, idom, needC) : 0, sL = lc ? savePoint(f, idom, needL) : 0, sF = F ? savePoint(f, idom, needF) : 0;
  Vec<MInst> proA, proC, proL, proF;
  if (alloc) {
    MInst a = mP(ALLOC);
    a.nd = 1;
    a.r[0] = pfs;
    a.imm = (i64)(nin + nloc + nout) | (i64)(nin + nloc) << 8;
    proA.push(cfiDef(a, nin + nloc));
  }
  if (calls) {
    MInst m = mP(MOVFB0);
    m.nd = 1;
    m.r[0] = rp;
    proC.push(cfiReg(m, dwarfRA, rp));
  }
  if (lc) {
    MInst m = mP(MOVFLC);
    m.nd = 1;
    m.r[0] = lcs;
    proL.push(m);
    MInst p = mP(MOVFPR);
    p.nd = 1;
    p.r[0] = prs;
    proL.push(p);
  }
  if (F)
    proF.push(mI(ADDS, SP, SP, -F));
  for (auto& s : saved)
    proF.push(mS(STFSP, SP, s.first, s.second));
  // the saves of a block, the entry's after P_ENTRY and alloc
  for (u32 b = 0; b < nb; b++) {
    Vec<MInst> pro;
    if (!b)
      for (MInst& m : proA)
        pro.push(m);
    if (calls && sC == b)
      for (MInst& m : proC)
        pro.push(m);
    if (lc && sL == b)
      for (MInst& m : proL)
        pro.push(m);
    if (F && sF == b)
      for (MInst& m : proF)
        pro.push(m);
    for (MInst& m : pro) {
      m.line = f.line;
      m.file = f.file;
    }
    u32 at = b ? 0 : 1;
    for (u32 k = 0; k < pro.n; k++)
      f.blocks[b].insts.insert(at + k, pro[k]);
  }
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    for (u32 k = 0; k < mb.insts.n; k++) {
      if (mb.insts[k].op != P_RET && mb.insts[k].op != P_TAIL)
        continue;
      Vec<MInst> epi;
      if (F && blockDominates(idom, sF, b)) {
        for (auto& s : saved)
          epi.push(mI(LDFF, s.first, SP, s.second));
        epi.push(mI(ADDS, SP, SP, F));
      }
      if (lc && blockDominates(idom, sL, b)) {
        MInst m = mP(MOVTLC);
        m.nu = 1;
        m.r[0] = lcs;
        epi.push(m);
        MInst p = mP(MOVTPR);
        p.nu = 1;
        p.r[0] = prs;
        epi.push(p);
      }
      if (calls && blockDominates(idom, sC, b)) {
        MInst m = mP(MOVTPFS);
        m.nu = 1;
        m.r[0] = pfs;
        epi.push(m);
        MInst r = mP(MOVTB0);
        r.nu = 1;
        r.r[0] = rp;
        epi.push(r);
      }
      for (MInst& m : epi) {
        m.line = mb.insts[k].line;
        m.file = mb.insts[k].file;
      }
      for (u32 j = 0; j < epi.n; j++)
        mb.insts.insert(k + j, epi[j]);
      k += epi.n;
    }
  }
}

u32 IA64::dwarfReg(u32 r) { return r; }

// --- encodings: 41-bit slots, the major opcode in bits 37-40 ---

static u64 fld(u64 v, u32 pos, u32 bits) { return (v & ((1ull << bits) - 1)) << pos; }
static u64 opc(u64 o) { return o << 37; }
static u64 fr(u32 r) { return r - F0; }

static u64 aRRR(u32 x4, u32 x2b, u32 d, u32 a, u32 b) {
  return opc(8) | fld(x4, 29, 4) | fld(x2b, 27, 2) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7);
}
static u64 aImm8(u32 x4, u32 x2b, u32 d, i64 imm, u32 b) {
  return opc(8) | fld(x4, 29, 4) | fld(x2b, 27, 2) | fld(d, 6, 7) | fld((u64)imm, 13, 7) | fld((u64)imm >> 7, 36, 1) | fld(b, 20, 7);
}
static u64 adds(u32 d, i64 imm, u32 a) {
  u64 v = (u64)imm;
  return opc(8) | fld(2, 34, 2) | fld(d, 6, 7) | fld(v, 13, 7) | fld(v >> 7, 27, 6) | fld(v >> 13, 36, 1) | fld(a, 20, 7);
}
static u64 addl(u32 d, i64 imm, u32 r3 = 0) {
  u64 v = (u64)imm;
  return opc(9) | fld(d, 6, 7) | fld(v, 13, 7) | fld(r3, 20, 2) | fld(v >> 7, 27, 9) | fld(v >> 16, 22, 5) | fld(v >> 21, 36, 1);
}
// parallel cmp.or.andcm p1, p2 = a, b (or imm, b): eq/ne (A6/A8) or signed
// compare against r0 (A7: 0 rel r3)
static u64 cmpParOp(u32 rel, bool w32, bool imm, bool neg, u32 p1, u32 p2, i64 a, u32 b) {
  if (rel == CMP_EQ) {
    u64 x = opc(0xe) | fld((imm ? 2 : 0) + (w32 ? 1 : 0), 34, 2) | fld(1, 33, 1) | fld(neg ? 1 : 0, 12, 1) |
            fld(p1, 6, 6) | fld(p2, 27, 6) | fld(b, 20, 7);
    if (imm)
      return x | fld((u64)a, 13, 7) | fld((u64)a >> 7, 36, 1);
    return x | fld((u64)a, 13, 7);
  }
  // A7: tb=1 (bit 36), x2=w32, 0 > r3 (ta=0,c=0), 0 <= r3 (0,1), 0 >= r3 (1,0), 0 < r3 (1,1)
  bool zeroA = a == R0;
  u32 r3 = zeroA ? b : (u32)a;
  u32 ta = zeroA ? 1 : 0;
  u32 c = zeroA ? (neg ? 0 : 1) : (neg ? 1 : 0);
  return opc(0xe) | fld(1, 36, 1) | fld(w32 ? 1 : 0, 34, 2) | fld(ta, 33, 1) | fld(c, 12, 1) |
         fld(p1, 6, 6) | fld(p2, 27, 6) | fld(r3, 20, 7);
}
// cmp p1, p2 = a, b (or imm, b): relation eq, lt, ltu
static u64 cmpOp(u32 rel, bool w32, bool imm, u32 p1, u32 p2, i64 a, u32 b) {
  static const u32 major[] = {0xe, 0xc, 0xd};
  u64 x = opc(major[rel]) | fld((imm ? 2 : 0) + (w32 ? 1 : 0), 34, 2) | fld(p1, 6, 6) | fld(p2, 27, 6) | fld(b, 20, 7);
  if (imm)
    return x | fld((u64)a, 13, 7) | fld((u64)a >> 7, 36, 1);
  return x | fld((u64)a, 13, 7);
}
// I-unit variable shifts: shr, shr.u (value r3, count r2), shl (value r2, count r3)
static u64 iShift(u32 x2b, u32 x2c, u32 d, u32 r2, u32 r3) {
  return opc(7) | fld(1, 36, 1) | fld(1, 33, 1) | fld(x2b, 28, 2) | fld(x2c, 30, 2) | fld(d, 6, 7) | fld(r2, 13, 7) | fld(r3, 20, 7);
}
static u64 extr(bool sign, u32 d, u32 a, u32 pos, u32 len) {
  return opc(5) | fld(1, 34, 2) | fld(sign, 13, 1) | fld(pos, 14, 6) | fld(len - 1, 27, 6) | fld(a, 20, 7) | fld(d, 6, 7);
}
static u64 depz(u32 d, u32 a, u32 pos, u32 len) {
  return opc(5) | fld(1, 34, 2) | fld(1, 33, 1) | fld(a, 13, 7) | fld(63 - pos, 20, 6) | fld(len - 1, 27, 6) | fld(d, 6, 7);
}
static u64 shrp(u32 d, u32 a, u32 b, u32 n) { return opc(5) | fld(3, 34, 2) | fld(a, 13, 7) | fld(b, 20, 7) | fld(n, 27, 6) | fld(d, 6, 7); }
static u64 mux1rev(u32 d, u32 a) { return opc(7) | fld(3, 34, 2) | fld(2, 28, 2) | fld(2, 30, 2) | fld(0xb, 20, 4) | fld(d, 6, 7) | fld(a, 13, 7); }
static u64 movFromB(u32 d, u32 b) { return opc(0) | fld(0x31, 27, 6) | fld(d, 6, 7) | fld(b, 13, 3); }
static u64 movToB(u32 b, u32 a) { return opc(0) | fld(7, 33, 3) | fld(1, 20, 2) | fld(b, 6, 3) | fld(a, 13, 7); }
static u64 movToPfs(u32 a) { return opc(0) | fld(0x2a, 27, 6) | fld(64, 20, 7) | fld(a, 13, 7); }
// M unit
static u64 ldOp(u32 x6, u32 d, u32 a) { return opc(4) | fld(x6, 30, 6) | fld(d, 6, 7) | fld(a, 20, 7); }
// post-increment forms by a 9-bit immediate (loads imm9b, stores imm9a)
static u64 inc9(u64 x, i64 v, bool store) {
  u64 u = (u64)v;
  return x | fld(u, store ? 6 : 13, 7) | fld(u >> 7, 27, 1) | fld(u >> 8, 36, 1);
}
static u64 stOp(u32 x6, u32 a, u32 v) { return opc(4) | fld(x6, 30, 6) | fld(v, 13, 7) | fld(a, 20, 7); }
static u64 ldfOp(u32 x6, u32 d, u32 a) { return opc(6) | fld(x6, 30, 6) | fld(fr(d), 6, 7) | fld(a, 20, 7); }
static u64 stfOp(u32 x6, u32 a, u32 v) { return opc(6) | fld(x6, 30, 6) | fld(fr(v), 13, 7) | fld(a, 20, 7); }
static u64 getf(u32 x6, u32 d, u32 a) { return opc(4) | fld(1, 27, 1) | fld(x6, 30, 6) | fld(d, 6, 7) | fld(fr(a), 13, 7); }
static u64 setf(u32 x6, u32 d, u32 a) { return opc(6) | fld(1, 27, 1) | fld(x6, 30, 6) | fld(fr(d), 6, 7) | fld(a, 13, 7); }
static u64 allocOp(u32 d, u32 sof, u32 sol) { return opc(1) | fld(6, 33, 3) | fld(d, 6, 7) | fld(sof, 13, 7) | fld(sol, 20, 7); }
static u64 breakM(u32 imm) { return opc(0) | fld(imm, 6, 20) | fld(imm >> 20, 36, 1); }
// F unit: d = a * b + c (fma), a * b - c (fms), c - a * b (fnma); sf the status field
static u64 fmaOp(u32 kind, u8 pc, u32 sf, u32 d, u32 a, u32 b, u32 c) {
  u32 major = 8 + 2 * kind + (pc == PC_D);
  return opc(major) | fld(pc == PC_S, 36, 1) | fld(sf, 34, 2) | fld(fr(d), 6, 7) | fld(fr(c), 13, 7) | fld(fr(a), 20, 7) | fld(fr(b), 27, 7);
}
static u64 fmerge(u32 x6, u32 d, u32 a, u32 b) { return opc(0) | fld(x6, 27, 6) | fld(fr(d), 6, 7) | fld(fr(a), 13, 7) | fld(fr(b), 20, 7); }
static u64 fcmpOp(u32 rel, u32 p1, u32 p2, u32 a, u32 b) {
  return opc(4) | fld(rel == 2, 33, 1) | fld(rel == 1, 36, 1) | fld(p1, 6, 6) | fld(p2, 27, 6) | fld(fr(a), 13, 7) | fld(fr(b), 20, 7);
}
static u64 fcvt(u32 x6, u32 d, u32 a, u32 sf = 0) { return opc(0) | fld(x6, 27, 6) | fld(sf, 34, 2) | fld(fr(d), 6, 7) | fld(fr(a), 13, 7); }
static u64 xma(u32 x2, u32 d, u32 a, u32 b) { return opc(0xe) | fld(1, 36, 1) | fld(x2, 34, 2) | fld(fr(d), 6, 7) | fld(fr(a), 20, 7) | fld(fr(b), 27, 7); }
static u64 frcpa(u32 d, u32 p, u32 a, u32 b, u32 sf = 0) { return opc(0) | fld(1, 33, 1) | fld(sf, 34, 2) | fld(fr(d), 6, 7) | fld(p, 27, 6) | fld(fr(a), 13, 7) | fld(fr(b), 20, 7); }
static u64 frsqrta(u32 d, u32 p, u32 a) { return opc(0) | fld(1, 33, 1) | fld(1, 36, 1) | fld(fr(d), 6, 7) | fld(p, 27, 6) | fld(fr(a), 20, 7); }
// B unit, IP-relative displacements in bundles at bits 13-32 and 36
static u64 brCond() { return opc(4); }
static u64 brCall(u32 b) { return opc(5) | fld(b, 6, 3) | fld(1, 12, 1); }
static u64 brInd(u32 b) { return opc(0) | fld(0x20, 27, 6) | fld(b, 13, 3); }
static u64 brRet(u32 b) { return opc(0) | fld(0x21, 27, 6) | fld(4, 6, 3) | fld(1, 12, 1) | fld(b, 13, 3); }
static u64 brCallInd(u32 b1, u32 b2) { return opc(1) | fld(b1, 6, 3) | fld(b2, 13, 3) | fld(1, 12, 1) | fld(1, 32, 3); }
static u64 disp21(u64 x, i64 bundles) { return (x & ~(fld(~0ull, 13, 20) | fld(1, 36, 1))) | fld((u64)bundles, 13, 20) | fld((u64)bundles >> 20, 36, 1); }
static void movl(u64& x, u64& l, u32 d, u64 v) {
  x = opc(6) | fld(d, 6, 7) | fld(v, 13, 7) | fld(v >> 7, 27, 9) | fld(v >> 16, 22, 5) | fld(v >> 21, 21, 1) | fld(v >> 63, 36, 1);
  l = (v >> 22) & ((1ull << 41) - 1);
}

enum Unit : u8 { U_M,
                 U_I,
                 U_F,
                 U_B,
                 U_L,
                 U_A,
                 U_COUNT };
static const u64 NOP[] = {opc(0) | fld(1, 27, 4), opc(0) | fld(1, 27, 6), opc(0) | fld(1, 27, 6), opc(2), 0};
static const u64 NOPX = opc(0) | fld(1, 27, 6);

// templates: units, internal stops (bit k: after slot k)
struct Tmpl {
  u8 code;
  u8 u[SLOTS];
  u8 stops;
};
static const Tmpl tmpls[] = {
    {0x08, {U_M, U_M, U_I}, 0},
    {0x0a, {U_M, U_M, U_I}, 1},
    {0x00, {U_M, U_I, U_I}, 0},
    {0x02, {U_M, U_I, U_I}, 2},
    {0x04, {U_M, U_L, U_L}, 0},
    {0x0c, {U_M, U_F, U_I}, 0},
    {0x0e, {U_M, U_M, U_F}, 0},
    {0x18, {U_M, U_M, U_B}, 0},
    {0x10, {U_M, U_I, U_B}, 0},
    {0x12, {U_M, U_B, U_B}, 0},
    {0x16, {U_B, U_B, U_B}, 0},
    {0x1c, {U_M, U_F, U_B}, 0},
};
const u32 NT = countof(tmpls);

// whether one cycle's instructions (m M, i I, f F, b B, l movl, a A on M
// or I units) fit one or two bundles without inner stops within Itanium
// 2's dispersal (4 M, 2 I with movl, 2 F, 3 B units): the scheduler's
// cycles then need no third bundle
static bool packs(u32 m, u32 i, u32 f, u32 b, u32 l, u32 a) {
  if (m > DISP_M || i > DISP_I || f > DISP_F || b > DISP_B || l > DISP_I || a > DISP_M + DISP_I)
    return false;
  static u8 table[DISP_M + 1][DISP_I + 1][DISP_F + 1][DISP_B + 1][DISP_I + 1][DISP_M + DISP_I + 1];
  static bool done = false;
  if (!done) {
    for (u32 x = 0; x <= NT; x++)
      for (u32 y = x; y <= NT; y++) {
        u32 M = 0, I = 0, F = 0, B = 0, L = 0;
        for (u32 t : {x, y}) {
          if (t == NT || tmpls[t].stops)
            continue;
          for (u32 k = 0; k < SLOTS; k++) {
            u8 u = tmpls[t].u[k];
            M += u == U_M;
            I += u == U_I;
            F += u == U_F;
            B += u == U_B;
            L += u == U_L && k == 1;
          }
        }
        for (u32 mm = 0; mm <= DISP_M && mm <= M; mm++)
          for (u32 ii = 0; ii <= DISP_I && ii <= I; ii++)
            for (u32 ff = 0; ff <= DISP_F && ff <= F; ff++)
              for (u32 bb = 0; bb <= DISP_B && bb <= B; bb++)
                for (u32 ll = 0; ll <= DISP_I && ll <= L && ii + ll <= DISP_I; ll++)
                  for (u32 aa = 0; aa <= DISP_M + DISP_I; aa++) {
                    // the A instructions on free M slots first, then I slots
                    u32 am = aa < M - mm ? aa : M - mm;
                    if (mm + am > DISP_M)
                      am = DISP_M - mm;
                    u32 ai = aa - am;
                    if (ai > I - ii || ii + ai + ll > DISP_I)
                      continue;
                    table[mm][ii][ff][bb][ll][aa] = 1;
                  }
      }
    done = true;
  }
  return table[m][i][f][b][l][a];
}

// resources for dependencies: GRs, FRs, predicates, branch registers,
// ar.pfs, the frame marker (with the register stack engine state)
const u16 RES_F = 128, RES_P = 256, RES_B = 320, RES_PFS = 328, RES_CFM = 329, RES_LC = 330, RES_EC = 331, RES_PROT = 332;
const u32 RES_COUNT = 333;
// calls, alloc and system calls also bound the scheduling regions
// SF_SLOT2: only in the last slot of a bundle (counted loop branches)
// SF_ADV: an advanced load (ld.a), SF_CHECK: its check (ld.c.clr)
enum SlotFlag : u8 { SF_CALL = 1u << 0,
                     SF_FIRST = 1u << 1,
                     SF_LOAD = 1u << 2,
                     SF_STORE = 1u << 3,
                     SF_BARRIER = 1u << 4,
                     SF_SLOT2 = 1u << 5,
                     SF_ADV = 1u << 6,
                     SF_CHECK = 1u << 7 };
// an instruction its group must end after (clrrrb)
const u8 SF_LASTG = SF_BARRIER | SF_FIRST;

struct Ins {
  u64 bits = 0, lbits = 0;
  u8 unit = U_A, qp = 0, flags = 0, pcmp = 0;
  u8 nr = 0, nw = 0;
  u8 lat = 1;       // cycles until its results can be read
  bool mm = false;  // multimedia or variable shift: 2 cycles to another one
  bool i0 = false;  // Itanium 2 I0-only instruction (no I1 dispersal)
  // a memory access: its alias class, bytes and offset; of a frame slot
  // whose address is taken, of global mobj, at base register mbase
  u8 mk = 0, msz = 0, mtc = 0;
  bool mtaken = false, mvec = false;
  u16 mbase = 0;
  u32 mobj = 0;
  i64 moff = 0;
  u16 rd[INS_RES], wr[INS_RES];
  i32 target = -1;     // block of an IP-relative branch
  bool cspec = false;  // ld.sa: may cross side exits (its check stays)
  bool ret = false;    // br.ret
  bool back = false;   // backward branch (loop backedge)
  i32 rel = -1;        // pending relocation
  u8 cfi = 0;          // CfiFlag events after it, of its MInst
  u16 creg = 0;
  i32 coff = 0;
  u32 line = 0, file = 0;
  // the rotating predicates p16-p63 are one resource
  static u32 res1(u32 x) { return x >= RES_P + 16 && x < RES_B ? RES_PROT : x; }
  RIVR_NOINLINE void r(u32 x) {
    if (x && !(x >= RES_F && x <= RES_F + 1) && x != RES_P)
      rd[slot(nr, countof(rd))] = (u16)res1(x);
  }
  RIVR_NOINLINE void w(u32 x) {
    if (x && !(x >= RES_F && x <= RES_F + 1) && x != RES_P)
      wr[slot(nw, countof(wr))] = (u16)res1(x);
  }
  // the next entry of a resource list, fatal past INS_RES
  static u32 slot(u8& n, u32 cap) {
    if (n == cap)
      fatal("ia64: more than %u resources in one instruction", cap);
    return n++;
  }
};
// a physical register as a resource
static u32 res(u32 r) { return r; }

enum MemKind : u8 { MK_ANY,
                    MK_FRAME,
                    MK_GLOBAL,
                    MK_BASE };

namespace {

struct PendingRel {
  u16 kind;
  u8 skind;
  u32 sym;
  i64 addend;
  i32 block;
};

struct Bundle {
  u8 tmpl;
  i32 slot[SLOTS];
};

struct IaEmitter : Emitter {
  Target& T;
  bool gpRel22 = false;
  IaEmitter(MFunc& fn, Obj& ob, Target& t) : Emitter(fn, ob), T(t) {
    u64 bytes = T.object ? 0 : ob.text.n;
    if (ob.ir)
      for (const Global& g : ob.ir->globals)
        if (!T.object || g.sect != Global::RODATA)
          bytes += g.size;
    gpRel22 = (!T.object || !T.pic) && bytes < (1ull << 20);
  }
  bool useGpRel22(u32 sym) const {
    if (!gpRel22)
      return false;
    if (!T.object)
      return true;
    if (!o.ir || sym >= o.ir->globals.n)
      return false;
    const Global& g = o.ir->globals[sym];
    return !g.exported && g.sect != Global::RODATA;
  }
  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BRC || m.op == CLOOP; }
  void invert(MInst& m) override {
    m.imm ^= 1;
    m.aux = m.aux ? 1002 - m.aux : 0;
  }
  bool invertible(const MInst& m) override { return m.op == BRC; }
  u8 relax(const MInst&, i64) override { return 0; }
  void encode(const MInst&, u8, i64) override {}

  Vec<Ins> ins;
  Vec<PendingRel> prel;
  u32 tmpToggle = 0;
  const MInst* cur = nullptr;

  RIVR_NOINLINE Ins& add(u8 unit, u64 bits, u8 qp = 0) {
    if (!qp)
      qp = cur->pred;
    Ins& x = ins.add();
    x.unit = unit;
    x.bits = bits | qp;
    x.qp = qp;
    if (qp)
      x.r(RES_P + qp);
    if (unit == U_F)
      x.lat = 4;
    x.line = cur->line;
    x.file = cur->file;
    return x;
  }
  u32 addrTmp() {
    tmpToggle ^= 1;
    return tmpToggle ? R2 : R3;
  }
  void cfiOf(Ins& x, const MInst& m) {
    x.cfi = m.cfi;
    x.creg = m.creg;
    x.coff = m.coff;
  }
  static const i32 HERE = -2;  // a relocation's block: the bundle of its instruction (Op::Pc)
  void reloc(Ins& x, u16 kind, u8 skind, u32 sym, i64 addend, i32 block = -1) {
    x.rel = (i32)prel.n;
    prel.push(PendingRel{kind, skind, sym, addend, block});
  }

  // the alias class of access m at base register base
  RIVR_NOINLINE void memInfo(Ins& x, const MInst& m, u32 base, u32 size) {
    x.msz = (u8)size;
    x.mtc = (u8)(m.aux >> 8);
    x.mvec = (m.aux & 16) != 0;
    i64 disp = (m.aux & 8) ? m.coff : m.imm;
    if (m.flags & MF_VOL) {
      x.mk = MK_ANY;
      return;
    }
    if (m.aux & 4) {
      x.mk = MK_GLOBAL;
      x.mobj = m.sym;
      x.moff = disp;
      if (o.ir && m.sym < o.ir->globals.n && o.ir->globals[m.sym].sect == Global::RODATA)
        x.mtc = TC_RO;
      return;
    }
    if ((m.aux & 2) && base != SP) {
      x.mk = MK_FRAME;
      x.moff = f.slots[m.sym].offset + disp;
      x.mtaken = f.slots[m.sym].taken;
      return;
    }
    if (base == SP) {
      x.mk = MK_FRAME;
      x.moff = m.imm;
      x.mtaken = (m.aux & 2) && m.sym < f.slots.n && f.slots[m.sym].taken;
      return;
    }
    x.mk = MK_BASE;
    // base + displacement in an address register: the base, last use
    x.mbase = (u16)((m.aux & 8) ? m.r[m.nd + m.nu - 1] : base);
    x.moff = (m.aux & 1) ? 0 : disp;
  }
  // bytes of the loads LD1-LDFF and the stores ST1-STFSP
  static u32 accessSize(u16 op) {
    static const u8 sz[] = {1, 2, 4, 8, 4, 8, 16};
    u32 k = op >= ST1 ? op - ST1 : op - LD1;
    if (op < LD1 || k >= countof(sz))
      fatal("internal: IA-64 access size of op %u", op);
    return sz[k];
  }

  RIVR_NOINLINE void movi(u32 d, i64 v) {
    if (fits22(v)) {
      add(U_A, addl(d, v)).w(res(d));
      return;
    }
    u64 x, l;
    movl(x, l, d, (u64)v);
    Ins& m = add(U_L, x);
    m.lbits = l;
    m.w(res(d));
  }
  // d = a + v
  RIVR_NOINLINE void addImm(u32 d, u32 a, i64 v) {
    if (fits14(v)) {
      Ins& x = add(U_A, adds(d, v, a));
      x.r(a);
      x.w(d);
      return;
    }
    u32 t = d == a || d == SP ? addrTmp() : d;
    movi(t, v);
    Ins& x = add(U_A, aRRR(0, 0, d, t, a));
    x.r(t);
    x.r(a);
    x.w(d);
  }
  // the address register of a memory operand with a displacement
  u32 address(u32 base, i64 disp) {
    if (!disp)
      return base;
    u32 t = addrTmp();
    addImm(t, base, disp);
    return t;
  }
  RIVR_NOINLINE void mov(u32 d, u32 s, u8 qp = 0) {
    Ins& x = add(U_A, adds(d, 0, s), qp);
    x.r(s);
    x.w(d);
  }
  RIVR_NOINLINE void fmov(u32 d, u32 s) {
    Ins& x = add(U_F, fmerge(0x10, d, s, s));
    x.r(s);
    x.w(d);
  }
  RIVR_NOINLINE Ins& fm(u32 kind, u8 pc, u32 sf, u32 d, u32 a, u32 b, u32 c, u8 qp = 0) {
    Ins& x = add(U_F, fmaOp(kind, pc, sf, d, a, b, c), qp);
    x.r(a);
    x.r(b);
    x.r(c);
    x.w(d);
    return x;
  }

  // Intel's sequences, as gcc emits them for throughput (frcpa and
  // frsqrta give the IEEE result themselves for special operands, p6 clear)
  RIVR_NOINLINE void fdiv(bool dbl) {
    const u32 P = 6, s1 = 1, A = F7, Y = F6;
    if (dbl) {
      fmov(A, F8);
      Ins& r = add(U_F, frcpa(F8, P, F8, F9));
      r.r(F8);
      r.r(F9);
      r.w(F8);
      r.w(RES_P + P);
      fm(2, PC_EXT, s1, Y, F9, F8, F1, P);  // e = 1 - b y
      fm(0, PC_EXT, s1, F10, Y, Y, F0, P);  // e^2
      fm(0, PC_EXT, s1, Y, F8, Y, F8, P);   // y1 = y + y e
      fm(0, PC_EXT, s1, F11, F10, F10, F0, P);
      fm(0, PC_EXT, s1, Y, Y, F10, Y, P);
      fm(0, PC_EXT, s1, Y, Y, F11, Y, P);
      fm(0, PC_D, s1, F10, A, Y, F0, P);    // q = a y
      fm(2, PC_EXT, s1, A, F9, F10, A, P);  // r = a - b q
      fm(0, PC_D, 0, F8, A, Y, F10, P);     // q + r y
      return;
    }
    fmov(Y, F8);
    Ins& r = add(U_F, frcpa(F8, P, F8, F9));
    r.r(F8);
    r.r(F9);
    r.w(F8);
    r.w(RES_P + P);
    fm(2, PC_EXT, s1, F10, F9, F8, F1, P);
    fm(0, PC_EXT, s1, A, F8, F10, F8, P);
    fm(0, PC_EXT, s1, A, A, F10, F8, P);
    fm(0, PC_S, s1, F10, Y, A, F0, P);
    fm(2, PC_EXT, s1, Y, F10, F9, Y, P);
    fm(0, PC_S, 0, F8, Y, A, F10, P);
  }
  // word division as libgcc's __divdi3 family (Intel's frcpa sequence in
  // the 82-bit format), the remainder by a + q * -b
  void idiv(bool sign, bool rem, u32 d, u32 a, u32 b) {
    const u32 P = 6, s1 = 1;
    Ins& sa = add(U_M, setf(0x1c, F14, a));
    sa.r(a);
    sa.w(F14);
    sa.lat = 6;
    Ins& sb = add(U_M, setf(0x1c, F9, b));
    sb.r(b);
    sb.w(F9);
    sb.lat = 6;
    if (sign) {
      Ins& ca = add(U_F, fcvt(0x1c, F8, F14));
      ca.r(F14);
      ca.w(F8);
      Ins& cb = add(U_F, fcvt(0x1c, F9, F9));
      cb.r(F9);
      cb.w(F9);
    } else {
      fm(0, PC_EXT, s1, F8, F14, F1, F0);
      fm(0, PC_EXT, s1, F9, F9, F1, F0);
    }
    Ins& r = add(U_F, frcpa(F10, P, F8, F9, s1));
    r.r(F8);
    r.r(F9);
    r.w(F10);
    r.w(RES_P + P);
    fm(2, PC_EXT, s1, F11, F9, F10, F1, P);
    fm(0, PC_EXT, s1, F12, F8, F10, F0, P);
    fm(0, PC_EXT, s1, F13, F11, F11, F0, P);
    fm(0, PC_EXT, s1, F12, F11, F12, F12, P);
    fm(0, PC_EXT, s1, F10, F11, F10, F10, P);
    fm(0, PC_EXT, s1, F11, F13, F12, F12, P);
    fm(0, PC_EXT, s1, F10, F13, F10, F10, P);
    fm(2, PC_EXT, s1, F12, F9, F11, F8, P);
    fm(0, PC_EXT, s1, F10, F12, F10, F11, P);
    Ins& t = add(U_F, fcvt(sign ? 0x1a : 0x1b, F10, F10, s1));
    t.r(F10);
    t.w(F10);
    if (rem) {
      Ins& n = add(U_A, aRRR(1, 1, R2, R0, b));
      n.r(b);
      n.w(R2);
      Ins& sn = add(U_M, setf(0x1c, F9, R2));
      sn.r(R2);
      sn.w(F9);
      sn.lat = 6;
      Ins& x = add(U_F, opc(0xe) | fld(1, 36, 1) | fld(fr(F10), 6, 7) | fld(fr(F14), 13, 7) | fld(fr(F10), 20, 7) | fld(fr(F9), 27, 7));
      x.r(F10);
      x.r(F9);
      x.r(F14);
      x.w(F10);
    }
    Ins& g = add(U_M, getf(0x1c, d, F10));
    g.r(F10);
    g.w(d);
    g.lat = 5;
  }

  void fconst(u32 d, double v) {
    u64 bits;
    memcpy(&bits, &v, 8);
    u32 t = addrTmp();
    movi(t, (i64)bits);
    Ins& x = add(U_M, setf(0x1f, d, t));
    x.r(t);
    x.w(d);
    x.lat = 6;
  }
  RIVR_NOINLINE void fsqrt(bool dbl) {
    const u32 P = 6, s1 = 1;
    if (dbl) {
      fmov(F9, F8);
      fconst(F10, 0.5);
      Ins& r = add(U_F, frsqrta(F8, P, F8));
      r.r(F8);
      r.w(F8);
      r.w(RES_P + P);
      fm(0, PC_EXT, s1, F6, F9, F8, F0, P);    // g = a y
      fm(0, PC_EXT, s1, F7, F10, F8, F0, P);   // h = y / 2
      fm(2, PC_EXT, s1, F11, F6, F7, F10, P);  // r = 1/2 - g h
      fm(0, PC_EXT, s1, F6, F6, F11, F6, P);
      fm(0, PC_EXT, s1, F7, F7, F11, F7, P);
      fm(2, PC_EXT, s1, F10, F6, F7, F10, P);
      fm(0, PC_EXT, s1, F6, F6, F10, F6, P);
      fm(0, PC_EXT, s1, F7, F7, F10, F7, P);
      fm(2, PC_EXT, s1, F10, F6, F6, F9, P);  // d = a - g g
      fm(0, PC_EXT, s1, F6, F10, F7, F6, P);
      fm(2, PC_EXT, s1, F9, F6, F6, F9, P);
      fm(0, PC_D, 0, F8, F9, F7, F6, P);
      return;
    }
    fmov(F6, F8);
    Ins& r = add(U_F, frsqrta(F8, P, F8));
    r.r(F8);
    r.w(F8);
    r.w(RES_P + P);
    fconst(F9, 0.5);
    fconst(F10, 0.375);
    fm(0, PC_EXT, s1, F7, F6, F8, F0, P);
    fm(2, PC_EXT, s1, F7, F7, F8, F1, P);
    fm(0, PC_EXT, s1, F10, F10, F7, F9, P);
    fm(0, PC_EXT, s1, F7, F8, F7, F0, P);
    fm(0, PC_EXT, s1, F7, F7, F10, F8, P);
    fm(0, PC_S, s1, F10, F6, F7, F0, P);
    fm(0, PC_EXT, s1, F9, F9, F7, F0, P);
    fm(2, PC_EXT, s1, F6, F10, F10, F6, P);
    fm(0, PC_S, 0, F8, F6, F9, F10, P);
  }

  // Itanium 2, measured on the 9140M: a multimedia result (also of
  // variable shifts) is read 4 cycles later, by another one after 2
  static void multimedia(Ins& x) {
    x.lat = 4;
    x.mm = true;
  }
  bool isBackTarget(u32 sym, u32 q) {
    if (sym <= q)
      return true;
    if (sym >= f.blocks.n)
      return false;
    for (const MInst& x : f.blocks[sym].insts)
      if (!(x.flags & MF_DBG))
        return x.op == P_J && x.sym <= q;
    return false;
  }
  u32 curBlock = 0;
  void expand(const MInst& m) {
    cur = &m;
    u32 d = m.r[0], a = m.r[1], b = m.r[2];
    switch (m.op) {
    case ADD:
    case SUB:
    case AND:
    case OR:
    case XOR:
    case ANDCM: {
      static const u8 x4[] = {0, 1, 3, 3, 3, 3}, x2b[] = {0, 1, 0, 2, 3, 1};
      Ins& x = add(U_A, aRRR(x4[m.op - ADD], x2b[m.op - ADD], d, a, b));
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case ADDS: addImm(d, a, m.imm); break;
    case SUBI:
    case ANDI:
    case ORI:
    case XORI: {
      static const u8 x4[] = {9, 0xb, 0xb, 0xb}, x2b[] = {1, 0, 2, 3};
      Ins& x = add(U_A, aImm8(x4[m.op - SUBI], x2b[m.op - SUBI], d, m.imm, a));
      x.r(a);
      x.w(d);
      break;
    }
    case SHLADD: {
      Ins& x = add(U_A, opc(8) | fld(4, 29, 4) | fld((u64)m.imm - 1, 27, 2) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case MOVI: movi(d, m.imm); break;
    case CMP: {
      bool imm = m.aux & CMP_IMM, neg = m.aux & CMP_NOT;
      u32 pb = 6 + 2 * ((m.aux >> CMP_PAIR_SHIFT) & 7);
      u32 par = m.aux & CMP_PAR;
      if (par) {
        bool inv = par == CMP_PAR_AND;
        u32 p1 = inv ? pb + 1 : pb, p2 = inv ? pb : pb + 1;
        Ins& x = imm ? add(U_A, cmpParOp(m.aux & 3, m.aux & CMP_W32, true, neg, p1, p2, m.imm, m.r[0]))
                     : add(U_A, cmpParOp(m.aux & 3, m.aux & CMP_W32, false, neg, p1, p2, m.r[0], m.r[1]));
        x.r(m.r[0]);
        if (!imm)
          x.r(m.r[1]);
        x.w(RES_P + pb);
        x.w(RES_P + pb + 1);
        x.pcmp = (u8)(par >> 6);
        break;
      }
      u32 p1 = neg ? pb + 1 : pb, p2 = neg ? pb : pb + 1;
      if (m.aux & CMP_WTOP) {
        p1 = neg ? 0 : 16;
        p2 = neg ? 16 : 0;
      }
      // tbit.z p1, p2 = r, pos (I16): p1 for a clear bit
      u64 unc = (m.aux & CMP_UNC) ? fld(1, 12, 1) : 0;
      Ins& x = m.aux & CMP_BIT ? add(U_I, opc(5) | unc | fld(p2, 27, 6) | fld(m.r[0], 20, 7) | fld((u64)m.imm, 14, 6) | fld(p1, 6, 6))
               : imm           ? add(U_A, cmpOp(m.aux & 3, m.aux & CMP_W32, true, p1, p2, m.imm, m.r[0]) | unc)
                               : add(U_A, cmpOp(m.aux & 3, m.aux & CMP_W32, false, p1, p2, m.r[0], m.r[1]) | unc);
      if (m.aux & CMP_BIT)
        x.i0 = true;
      x.r(m.r[0]);
      if (!imm)
        x.r(m.r[1]);
      if (m.aux & CMP_WTOP)
        x.w(RES_P + 16);
      else {
        x.w(RES_P + pb);
        x.w(RES_P + pb + 1);
      }
      break;
    }
    case SHL: {
      Ins& x = add(U_I, iShift(0, 1, d, a, b));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case SHR: {
      Ins& x = add(U_I, iShift(2, 0, d, b, a));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case SHRU: {
      Ins& x = add(U_I, iShift(0, 0, d, b, a));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case DEPZ:
    case EXTR:
    case EXTRU: {
      u32 pos = (u32)m.imm & 255, len = (u32)(m.imm >> 8) & 255;
      // zxt/sxt (I29) run on both I0 and I1, unlike extr/extr.u (I0 only)
      bool xtend = m.op != DEPZ && !pos && (len == 8 || len == 16 || len == 32);
      u64 bits = xtend ? opc(0) | fld((m.op == EXTR ? 0x14u : 0x10u) + (len == 16 ? 1u : len == 32 ? 2u
                                                                                                   : 0u),
                                      27, 6) |
                             fld(d, 6, 7) | fld(a, 20, 7)
                       : (m.op == DEPZ ? depz(d, a, pos, len) : extr(m.op == EXTR, d, a, pos, len));
      Ins& x = add(U_I, bits);
      x.i0 = !xtend;
      x.r(a);
      x.w(d);
      break;
    }
    case SHRP: {
      Ins& x = add(U_I, shrp(d, a, b, (u32)m.imm));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case MUX1REV: {
      Ins& x = add(U_I, mux1rev(d, a));
      x.i0 = true;
      x.r(a);
      x.w(d);
      multimedia(x);
      break;
    }
    case UNPACKL:
    case UNPACKH: {
      u32 k = (u32)m.imm;
      Ins& x = add(U_I, opc(7) | fld(k == 2, 36, 1) | fld(2, 34, 2) | fld(k == 1, 33, 1) | fld(1, 30, 2) | fld(m.op == UNPACKL ? 2 : 0, 28, 2) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case PADD:
    case PADDUS:
    case PSUB: {
      u32 k = (u32)m.imm;
      Ins& x = add(U_A, opc(8) | fld(1, 34, 2) | fld(k == 2, 36, 1) | fld(k == 1, 33, 1) | fld(m.op == PSUB, 29, 4) | fld(m.op == PADDUS ? 2 : 0, 27, 2) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case PMPY2:
    case PMPYU16: {
      u64 sh = m.op == PMPYU16 ? fld(1, 28, 2) | fld(3, 30, 2) : fld(3, 28, 2);
      Ins& x = add(U_I, opc(7) | fld(1, 33, 1) | sh | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case PMPY2R: {
      Ins& x = add(U_I, opc(7) | fld(5, 33, 3) | fld(0x1a, 27, 6) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case DEP: {
      u32 pos = (u32)m.imm & 255, len = (u32)(m.imm >> 8) & 255;
      Ins& x = add(U_I, opc(4) | fld(63 - pos, 31, 6) | fld(len - 1, 27, 4) | fld(b, 20, 7) | fld(a, 13, 7) | fld(d, 6, 7));
      x.i0 = true;
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case MIX2R: {
      Ins& x = add(U_I, opc(7) | fld(2, 34, 2) | fld(1, 33, 1) | fld(2, 30, 2) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case PACK2USS: {
      Ins& x = add(U_I, opc(7) | fld(2, 34, 2) | fld(1, 33, 1) | fld(d, 6, 7) | fld(a, 13, 7) | fld(b, 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      multimedia(x);
      break;
    }
    case MUX2: {
      Ins& x = add(U_I, opc(7) | fld(3, 34, 2) | fld(1, 33, 1) | fld(2, 30, 2) | fld(2, 28, 2) | fld((u64)m.imm & 255, 20, 8) | fld(a, 13, 7) | fld(d, 6, 7));
      x.i0 = true;
      x.r(a);
      x.w(d);
      multimedia(x);
      break;
    }
    case PSHLI:
    case PSHRI:
    case PSHRUI: {
      u32 c = (u32)m.imm & 255, k = (u32)(m.imm >> 8);
      if (m.op == PSHRUI && k == 2 && c == 16) {
        // mix2.l d = r0, a shifts 32-bit lanes right by 16 on I0 or I1
        Ins& x = add(U_I, opc(7) | fld(2, 34, 2) | fld(1, 33, 1) | fld(2, 30, 2) | fld(2, 28, 2) | fld(d, 6, 7) | fld(a, 20, 7));
        x.r(a);
        x.w(d);
        multimedia(x);
        break;
      }
      u64 lane = fld(k == 2, 36, 1) | fld(k == 1, 33, 1);
      u64 bits = m.op == PSHLI ? opc(7) | lane | fld(3, 34, 2) | fld(1, 28, 2) | fld(1, 30, 2) | fld(a, 13, 7) | fld(31 - c, 20, 5)
                               : opc(7) | lane | fld(1, 34, 2) | fld(m.op == PSHRI ? 3 : 1, 28, 2) | fld(a, 20, 7) | fld(c, 14, 5);
      Ins& x = add(U_I, bits | fld(d, 6, 7));
      x.i0 = true;
      x.r(a);
      x.w(d);
      multimedia(x);
      break;
    }
    // bytes by mux1 @brcst, halves by mux2 0, words by unpack4.l
    case PSPLAT: {
      u32 k = (u32)m.imm;
      u64 bits = k == 0   ? opc(7) | fld(3, 34, 2) | fld(2, 28, 2) | fld(2, 30, 2) | fld(a, 13, 7)
                 : k == 1 ? opc(7) | fld(1, 33, 1) | fld(3, 34, 2) | fld(2, 28, 2) | fld(2, 30, 2) | fld(a, 13, 7)
                          : opc(7) | fld(1, 36, 1) | fld(2, 34, 2) | fld(2, 28, 2) | fld(1, 30, 2) | fld(a, 13, 7) | fld(a, 20, 7);
      Ins& x = add(U_I, bits | fld(d, 6, 7));
      x.i0 = k < 2;
      x.r(a);
      x.w(d);
      multimedia(x);
      break;
    }
    // a hint only: no memory dependences, never faults
    case LFETCH: {
      if (m.aux & 1) {
        u64 bits = opc(7) | fld(0x2c + ((m.aux & 2) != 0), 30, 6) | fld(d, 20, 7);
        Ins& x = add(U_M, inc9(bits, m.imm, false));
        x.r(d);
        x.w(d);
        break;
      }
      Ins& x = add(U_M, opc(6) | fld(0x2c + (m.imm != 0), 30, 6) | fld(d, 20, 7));
      x.r(d);
      break;
    }
    case LDF8: {
      u32 ad = address(a, m.imm);
      Ins& x = add(U_M, ldfOp(1, d, ad));
      x.r(ad);
      x.w(d);
      x.flags = SF_LOAD;
      x.lat = 6;
      memInfo(x, m, a, 8);
      break;
    }
    case STF8: {
      u32 ad = address(d, m.imm);
      Ins& x = add(U_M, stfOp(0x31, ad, a));
      x.r(ad);
      x.r(a);
      x.flags = SF_STORE;
      memInfo(x, m, d, 8);
      break;
    }
    case FPMA:
    case FPMS: {
      u32 c = m.r[3];
      Ins& x = add(U_F, opc(m.op == FPMA ? 9 : 0xb) | fld(1, 36, 1) | fld(fr(d), 6, 7) | fld(fr(c), 13, 7) | fld(fr(a), 20, 7) | fld(fr(b), 27, 7));
      x.r(a);
      x.r(b);
      x.r(c);
      x.w(d);
      break;
    }
    case FPNEG: {
      Ins& x = add(U_F, opc(1) | fld(0x11, 27, 6) | fld(fr(d), 6, 7) | fld(fr(a), 13, 7) | fld(fr(a), 20, 7));
      x.r(a);
      x.w(d);
      break;
    }
    case FPACK: {
      Ins& x = add(U_F, opc(0) | fld(0x28, 27, 6) | fld(fr(d), 6, 7) | fld(fr(a), 13, 7) | fld(fr(b), 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case FMIN:
    case FMAX: {
      Ins& x = add(U_F, opc(0) | fld(m.op == FMIN ? 0x14 : 0x15, 27, 6) | fld(fr(d), 6, 7) | fld(fr(a), 13, 7) | fld(fr(b), 20, 7));
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case SETP: {
      u32 pb = 6 + 2 * ((m.aux >> CMP_PAIR_SHIFT) & 7);
      Ins& x = add(U_A, addl(d, 1), pb);
      x.w(d);
      Ins& y = add(U_A, addl(d, 0), pb + 1);
      y.w(d);
      break;
    }
    case SEL: {
      u32 pb = 6 + 2 * ((m.aux >> CMP_PAIR_SHIFT) & 7);
      if (d != a)
        mov(d, a, pb);
      if (d != b)
        mov(d, b, pb + 1);
      break;
    }
    case LD1:
    case LD2:
    case LD4:
    case LD8:
    case LDFS:
    case LDFD:
    case LDFF:
      if (m.aux & 1) {
        static const u8 x6f[] = {2, 3, 0x1b};
        bool fp = m.op >= LDFS;
        u64 bits = fp ? opc(7) | fld(x6f[m.op - LDFS], 30, 6) | fld(fr(d), 6, 7) : opc(5) | fld(m.op - LD1, 30, 6) | fld(d, 6, 7);
        Ins& x = add(U_M, inc9(bits | fld(a, 20, 7), m.imm, false));
        x.r(a);
        x.w(d);
        x.w(a);
        x.flags = SF_LOAD;
        memInfo(x, m, a, accessSize(m.op));
        x.lat = fp ? 6 : 1;
        break;
      }
      if (m.op >= LDFS)
        goto ldf;
      {
        u32 ad = address(a, m.imm);
        Ins& x = add(U_M, ldOp(m.op - LD1, d, ad));
        x.r(ad);
        x.w(d);
        x.flags = SF_LOAD;
        memInfo(x, m, a, accessSize(m.op));
        break;
      }
    ldf:
      {
        static const u8 x6[] = {2, 3, 0x1b};
        u32 ad = address(a, m.imm);
        Ins& x = add(U_M, ldfOp(x6[m.op - LDFS], d, ad));
        x.r(ad);
        x.w(d);
        x.flags = SF_LOAD;
        memInfo(x, m, a, accessSize(m.op));
        x.lat = 6;
        break;
      }
    case ST1:
    case ST2:
    case ST4:
    case ST8:
    case STFS:
    case STFD:
    case STFSP:
      if (m.aux & 1) {
        static const u8 x6f[] = {0x32, 0x33, 0x3b};
        bool fp = m.op >= STFS;
        u32 val = m.r[2];
        u64 bits = fp ? opc(7) | fld(x6f[m.op - STFS], 30, 6) | fld(fr(val), 13, 7) : opc(5) | fld(0x30 + m.op - ST1, 30, 6) | fld(val, 13, 7);
        Ins& x = add(U_M, inc9(bits | fld(d, 20, 7), m.imm, true));
        x.r(d);
        x.r(val);
        x.w(d);
        x.flags = SF_STORE;
        memInfo(x, m, d, accessSize(m.op));
        break;
      }
      if (m.op >= STFS)
        goto stf;
      {
        u32 ad = address(d, m.imm);
        Ins& x = add(U_M, stOp(0x30 + m.op - ST1, ad, a));
        x.r(ad);
        x.r(a);
        x.flags = SF_STORE;
        memInfo(x, m, d, accessSize(m.op));
        break;
      }
    stf:
      {
        static const u8 x6[] = {0x32, 0x33, 0x3b};
        u32 ad = address(d, m.imm);
        Ins& x = add(U_M, stfOp(x6[m.op - STFS], ad, a));
        x.r(ad);
        x.r(a);
        x.flags = SF_STORE;
        memInfo(x, m, d, accessSize(m.op));
        break;
      }
    case FMA:
    case FMS:
    case FNMA: fm(m.op - FMA, (u8)m.imm, 0, d, a, b, m.r[3]); break;
    case FMERGES:
    case FMERGENS: {
      Ins& x = add(U_F, fmerge(m.op == FMERGES ? 0x10 : 0x11, d, a, b));
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case FCMP: {
      bool neg = m.aux & CMP_NOT;
      u32 pb = 6 + 2 * ((m.aux >> CMP_PAIR_SHIFT) & 7);
      u32 p1 = neg ? pb + 1 : pb, p2 = neg ? pb : pb + 1;
      if (m.aux & CMP_WTOP) {
        p1 = neg ? 0 : 16;
        p2 = neg ? 16 : 0;
      }
      u64 unc = (m.aux & CMP_UNC) ? fld(1, 12, 1) : 0;
      Ins& x = add(U_F, fcmpOp(m.aux & 3, p1, p2, m.r[0], m.r[1]) | unc);
      x.r(m.r[0]);
      x.r(m.r[1]);
      if (m.aux & CMP_WTOP)
        x.w(RES_P + 16);
      else {
        x.w(RES_P + pb);
        x.w(RES_P + pb + 1);
      }
      x.lat = 2;
      break;
    }
    case FCVTFX:
    case FCVTFXU:
    case FCVTXF: {
      static const u8 x6[] = {0x1a, 0x1b, 0x1c};
      Ins& x = add(U_F, fcvt(x6[m.op - FCVTFX], d, a));
      x.r(a);
      x.w(d);
      break;
    }
    case XMAL:
    case XMAHU: {
      Ins& x = add(U_F, xma(m.op == XMAL ? 0 : 2, d, a, b));
      x.r(a);
      x.r(b);
      x.w(d);
      break;
    }
    case SETFSIG:
    case SETFD:
    case SETFS: {
      static const u8 x6[] = {0x1c, 0x1f, 0x1e};
      Ins& x = add(U_M, setf(x6[m.op - SETFSIG], d, a));
      x.r(a);
      x.w(d);
      x.lat = 6;
      break;
    }
    case GETFSIG:
    case GETFD:
    case GETFS: {
      static const u8 x6[] = {0x1c, 0x1f, 0x1e};
      Ins& x = add(U_M, getf(x6[m.op - GETFSIG], d, a));
      x.r(a);
      x.w(d);
      x.lat = 5;
      break;
    }
    // dynamic hints by the static probability (unknown: taken)
    case BRC:
    case P_J: {
      u64 wh = m.op == BRC ? (m.aux && m.aux <= 500 ? 3 : 2) : 0;
      Ins& x = add(U_B, brCond() | fld(wh, 33, 2), m.op == BRC ? (u8)m.imm : 0);
      x.target = (i32)m.sym;
      x.back = isBackTarget(m.sym, curBlock);
      break;
    }
    case FDIVD:
    case FDIVS: fdiv(m.op == FDIVD); break;
    case IDIVS:
    case IDIVU:
    case IREMS:
    case IREMU:
      idiv(m.op == IDIVS || m.op == IREMS, m.op >= IREMS, d, a, b);
      break;
    case FSQRTD:
    case FSQRTS: fsqrt(m.op == FSQRTD); break;
    case ALLOC: {
      Ins& x = add(U_M, allocOp(d, (u32)m.imm & 255, (u32)(m.imm >> 8) & 255));
      x.w(d);
      x.w(RES_CFM);
      x.flags = SF_FIRST;
      cfiOf(x, m);
      break;
    }
    // flushrs (M25, first in its group), then mov d = ar.bsp (M31)
    case BSP: {
      Ins& fl = add(U_M, opc(0) | fld(0xc, 27, 4));
      fl.flags = SF_FIRST | SF_LASTG;
      Ins& x = add(U_M, opc(1) | fld(0x22, 27, 6) | fld(17, 20, 7) | fld(d, 6, 7));
      x.w(d);
      break;
    }
    case MOVFB0: {
      Ins& x = add(U_I, movFromB(d, 0));
      x.i0 = true;
      x.r(RES_B);
      x.w(d);
      cfiOf(x, m);
      break;
    }
    case MOVTB0: {
      Ins& x = add(U_I, movToB(0, d));
      x.i0 = true;
      x.r(d);
      x.w(RES_B);
      x.lat = 6;
      break;
    }
    case MOVTPFS: {
      Ins& x = add(U_I, movToPfs(d));
      x.i0 = true;
      x.r(d);
      x.w(RES_PFS);
      x.lat = 3;
      break;
    }
    case MOVTLC: {
      Ins& x = add(U_I, opc(0) | fld(0x2a, 27, 6) | fld(65, 20, 7) | fld(d, 13, 7));
      x.i0 = true;
      x.r(d);
      x.w(RES_LC);
      break;
    }
    case MOVFLC: {
      Ins& x = add(U_I, opc(0) | fld(0x32, 27, 6) | fld(65, 20, 7) | fld(d, 6, 7));
      x.i0 = true;
      x.r(RES_LC);
      x.w(d);
      break;
    }
    case MOVFPR: {
      Ins& x = add(U_I, opc(0) | fld(0x33, 27, 6) | fld(d, 6, 7));
      x.i0 = true;
      x.r(RES_PROT);
      x.r(RES_P + 6);
      x.r(RES_P + 7);
      x.w(d);
      break;
    }
    case MOVTPR: {
      Ins& x = add(U_I, opc(0) | fld(3, 33, 3) | fld(1, 36, 1) | fld(d, 13, 7));
      x.i0 = true;
      x.r(d);
      x.w(RES_PROT);
      break;
    }
    case MOVTEC: {
      Ins& x = add(U_I, opc(0) | fld(0x0a, 27, 6) | fld(66, 20, 7) | fld((u64)m.imm, 13, 7));
      x.i0 = true;
      x.w(RES_EC);
      break;
    }
    case MOVPRROT: {
      Ins& x = add(U_I, opc(0) | fld(2, 33, 3) | fld((u64)m.imm >> 16, 6, 27));
      x.i0 = true;
      x.w(RES_PROT);
      break;
    }
    case CLRRRB: {
      Ins& x = add(U_B, opc(0) | fld(4, 27, 6));
      x.w(RES_CFM);
      x.flags = SF_LASTG | SF_SLOT2;
      break;
    }
    case CTOP: {
      Ins& x = add(U_B, opc(4) | fld(7, 6, 3));
      x.r(RES_LC);
      x.w(RES_LC);
      x.r(RES_EC);
      x.w(RES_EC);
      x.r(RES_PROT);
      x.w(RES_PROT);
      x.w(RES_CFM);
      x.target = (i32)m.sym;
      x.back = true;
      x.flags = SF_SLOT2;
      break;
    }
    case WTOP: {
      Ins& x = add(U_B, opc(4) | fld(3, 6, 3), (u8)m.imm);
      x.r(RES_EC);
      x.w(RES_EC);
      x.r(RES_PROT);
      x.w(RES_PROT);
      x.w(RES_CFM);
      x.target = (i32)m.sym;
      x.back = true;
      x.flags = SF_SLOT2;
      break;
    }
    case CLOOP: {
      Ins& x = add(U_B, opc(4) | fld(5, 6, 3));
      x.r(RES_LC);
      x.w(RES_LC);
      x.target = (i32)m.sym;
      x.back = true;
      x.flags = SF_SLOT2;
      break;
    }
    // the error flag r10 is -1 with the error number in r8
    case SYSCALL: {
      Ins& x = add(U_M, breakM(0x100000));
      x.r(R15);
      x.w(R8);
      x.w(R10);
      x.flags = SF_BARRIER;
      Ins& c = add(U_A, cmpOp(0, false, true, 6, 0, -1, R10));
      c.r(R10);
      c.w(RES_P + 6);
      Ins& n = add(U_A, aRRR(1, 1, R8, R0, R8), 6);
      n.r(R8);
      n.w(R8);
      break;
    }
    case P_MV:
      if (d != a)
        mov(d, a);
      break;
    case P_FMV:
      if (d != a)
        fmov(d, a);
      break;
    // gp-relative addl when the image fits in +-2 MiB; else movl (pic: S - gp + gp)
    case P_LA:
      if (useGpRel22(m.sym) && !(m.flags & MF_HERE)) {
        Ins& a = add(U_A, addl(d, 0, GP));
        a.r(GP);
        a.w(d);
        reloc(a, REL_GPREL22, RS_DATA, m.sym, 0);
        break;
      }
      [[fallthrough]];
    case P_LAF:
    case P_LAB: {
      u64 x, l;
      movl(x, l, d, 0);
      Ins& i = add(U_L, x);
      i.lbits = l;
      i.w(d);
      u16 k = T.pic ? REL_GPREL64 : REL_IMM64;
      if (m.op == P_LAB)
        reloc(i, k, RS_FUNC, f.index, 0, (i32)m.sym);
      else if (m.flags & MF_HERE)
        reloc(i, k, RS_FUNC, f.index, 0, HERE);
      else
        reloc(i, k, m.op == P_LAF ? RS_FDESC : RS_DATA, m.sym, 0);
      if (T.pic) {
        Ins& a = add(U_A, aRRR(0, 0, d, d, GP));
        a.r(d);
        a.r(GP);
        a.w(d);
      }
      break;
    }
    case P_JR: {
      Ins& x = add(U_I, movToB(6, d));
      x.i0 = true;
      x.r(d);
      x.w(RES_B + 6);
      x.lat = 6;
      Ins& j = add(U_B, brInd(6));
      j.r(RES_B + 6);
      break;
    }
    case P_CALL: {
      Ins& x = add(U_B, brCall(0));
      x.w(RES_CFM);
      x.flags = SF_CALL;
      reloc(x, REL_PCREL21B, RS_FUNC, m.sym, 0);
      break;
    }
    // through the descriptor at d: the entry, and the callee's gp (pic/objects)
    case P_CALLR: {
      Ins& l = add(U_M, ldOp(3, R2, d));
      l.r(d);
      l.w(R2);
      if (T.pic || T.object) {
        Ins& a = add(U_A, adds(R3, 8, d));
        a.r(d);
        a.w(R3);
        Ins& g = add(U_M, ldOp(3, GP, R3));
        g.r(R3);
        g.w(GP);
      }
      Ins& x = add(U_I, movToB(6, R2));
      x.i0 = true;
      x.r(R2);
      x.w(RES_B + 6);
      x.lat = 6;
      Ins& c = add(U_B, brCallInd(0, 6));
      c.r(RES_B + 6);
      c.w(RES_CFM);
      c.flags = SF_CALL;
      break;
    }
    case P_TAIL: {
      Ins& x = add(U_B, brCond() | fld(1, 12, 1));
      reloc(x, REL_PCREL21B, RS_FUNC, m.sym, 0);
      break;
    }
    case P_RET: {
      Ins& x = add(U_B, brRet(0));
      x.r(RES_B);
      x.r(RES_PFS);
      x.w(RES_CFM);
      x.ret = true;
      break;
    }
    case P_ENTRY: break;
    default: fatal("internal: no IA-64 encoding of operation %u", m.op);
    }
  }

  // --- scheduling: list scheduling of each region (a block between
  // barriers) by the longest latency path to its end, cycle by cycle on
  // the issue of two bundles (Itanium 2: 4 M, 2 I, 2 F, 3 B units), the
  // instructions of a cycle in template order of their units ---
  struct Dep {
    u32 to;
    u8 lat;
  };
  static u32 rank(u8 u) { return u == U_M ? 0 : u == U_A           ? 1
                                            : u == U_I || u == U_L ? 2
                                            : u == U_F             ? 3
                                                                   : 4; }
  // a dependency the architecture allows within an instruction group
  bool sameGroup(const Ins& w, const Ins& x, u32 r) {
    if (mutex(w.qp, x.qp))
      return true;
    return x.unit == U_B && !(x.flags & SF_SLOT2) && r >= RES_P && r <= RES_PFS && !(r < RES_B && w.unit == U_F);
  }
  Vec<i32> lastW;
  Vec<Vec<u32>> readers;
  // disjoint frame ranges, distinct globals or their disjoint ranges, and
  // disjoint ranges at one base register value do not overlap; frame
  // slots whose address is not taken no pointer reaches: 0 apart, 1 may
  // overlap, 2 overlaps (known ranges)
  static u32 alias(const Ins& a, i32 va, const Ins& b, i32 vb) {
    auto apart = [&]() { return a.moff + a.msz <= b.moff || b.moff + b.msz <= a.moff; };
    if (a.mk == MK_ANY || b.mk == MK_ANY)
      return 1;
    if (a.mtc == TC_RO || b.mtc == TC_RO)
      return 0;
    // vectorized accesses with different base registers were proven disjoint
    if (a.mvec && b.mvec && (a.mk != b.mk || (a.mk == MK_BASE && (a.mbase != b.mbase || va != vb))))
      return 0;
    if (a.mk == b.mk) {
      if (a.mk == MK_FRAME)
        return apart() ? 0 : 2;
      if (a.mk == MK_GLOBAL)
        return a.mobj != b.mobj || apart() ? 0 : 2;
      if (a.mbase == b.mbase && va == vb)
        return apart() ? 0 : 2;
    }
    if (a.mtc && b.mtc && a.mtc != b.mtc)
      return 0;
    if (a.mk == MK_FRAME)
      return b.mk == MK_BASE && a.mtaken;
    if (b.mk == MK_FRAME)
      return a.mk == MK_BASE && b.mtaken;
    return 1;
  }
  // Data speculation: a load waiting only for earlier stores that may (not
  // must) overlap it becomes an advanced load free of them, checked where
  // it was by ld.c.clr, which loads again only if the ALAT lost its entry
  // to an overlapping store; its users wait for the check
  Vec<u32> speculate(const Vec<u32>& R0) {
    Vec<u32> R, mems;
    Vec<i32> lw, ver;
    const RegSet* exitL = nullptr;  // live at the last side exit
    lw.resize(RES_COUNT);
    lw.fill(-1);
    ver.resize(R0.n);
    for (u32 j = 0; j < R0.n; j++) {
      u32 x = R0[j];
      R.push(x);
      if (ins[x].flags & (SF_LOAD | SF_STORE)) {
        ver[j] = ins[x].mk == MK_BASE ? lw[ins[x].mbase] : 0;
        u64 major = ins[x].bits >> 37, x6 = ins[x].bits >> 30 & 63;
        bool post = major == 5 || major == 7;
        bool plain = (ins[x].flags & SF_LOAD) && (major >= 4 && major <= 7) && x6 != 0x1b && ins[x].mk != MK_ANY && !ins[x].qp;
        // the check reads the address the load would overwrite
        for (u32 k = 0; k < ins[x].nr; k++)
          plain &= ins[x].rd[k] != ins[x].wr[0];
        bool may = false, must = false;
        for (u32 i : mems) {
          if (!(ins[R0[i]].flags & SF_STORE))
            continue;
          u32 a = alias(ins[R0[i]], ver[i], ins[x], ver[j]);
          may |= a == 1;
          must |= a == 2;
        }
        mems.push(j);
        // after a side exit whose target does not read its result: ld.sa,
        // above the exit too (a deferred fault or a store leaves no ALAT
        // entry, the check loads again where the load was: no recovery)
        u32 nw0 = ins[x].nw;
        bool ctl = exitL && !ins[x].qp && ins[x].wr[0] < RES_P && !exitL->has(ins[x].wr[0]);
        if (plain && !must && (may || ctl)) {
          Ins c = ins[x];
          if (post) {
            ins[x].bits = (ins[x].bits & ~(opc(15) | fld(0x7f, 13, 7) | fld(1, 27, 1) | fld(1, 36, 1))) | opc(major - 1);
            ins[x].nw = 1;
          }
          ins[x].bits = (ins[x].bits & ~fld(63, 30, 6)) | fld(x6 + (ctl ? 0x0c : 8), 30, 6);
          ins[x].flags |= SF_ADV;
          ins[x].cspec = ctl;
          c.bits = (c.bits & ~fld(63, 30, 6)) | fld(x6 + 0x20, 30, 6);
          c.flags = SF_LOAD | SF_CHECK;
          c.lat = 1;
          c.rel = -1;
          ins.push(c);
          where.push(0);
          R.push(ins.n - 1);
        }
        for (u32 k = 0; k < nw0; k++)
          lw[ins[x].wr[k]] = (i32)j;
      } else {
        for (u32 k = 0; k < ins[x].nw; k++)
          lw[ins[x].wr[k]] = (i32)j;
      }
      if (ins[x].unit == U_B)
        exitL = exitLive(ins[x]);
    }
    return R;
  }
  // the registers live at a side exit e: at its block or a return
  const RegSet* exitLive(const Ins& e) { return e.ret ? &retLive : e.target >= 0 ? &liveIn[(u32)e.target]
                                                                                 : nullptr; }
  // whether x may move above side exit e (superblocks)
  bool crosses(const Ins& x, const Ins& e) {
    const RegSet* L = exitLive(e);
    if (!L || x.unit == U_B || (x.flags & (SF_STORE | SF_CALL | SF_BARRIER | SF_FIRST | SF_CHECK)))
      return false;
    if ((x.flags & SF_LOAD) && !x.cspec)
      return false;
    for (u32 k = 0; k < x.nw; k++) {
      u32 r = x.wr[k];
      if (r >= RES_P + 6 && r < RES_P + 16 && x.unit == U_A && !e.back && !e.ret)
        continue;
      if (r >= RES_P || L->has(r))
        return false;
    }
    return true;
  }
  // speculation only where it shortens the region's schedule (checks
  // take load ports)
  // seq gets the instructions in order, meta per one its cycle << 8 and a
  // mask of the earlier ones of its cycle it must follow (bundle())
  u32 cycTag = 0;
  void unscheduled(u32 k, Vec<u32>& seq, Vec<u32>& meta) {
    seq.push(k);
    meta.push(++cycTag << 8);
  }
  // speculation where the list schedule gets shorter and its bundles
  // issue in fewer cycles (checks take slots: a third bundle a cycle)
  void schedule(const Vec<u32>& R0, Vec<u32>& seq, Vec<u32>& meta) {
    if (R0.n <= 1 || !f.level) {
      for (u32 k : R0)
        unscheduled(k, seq, meta);
      return;
    }
    Vec<u32> plain, pmeta;
    u32 c0 = listSchedule(R0, plain, pmeta);
    Vec<u64> bits;
    Vec<u8> flags, nws;
    for (u32 k : R0) {
      bits.push(ins[k].bits);
      flags.push(ins[k].flags);
      nws.push(ins[k].nw);
    }
    Vec<u32> R = speculate(R0);
    auto take = [&](const Vec<u32>& s, const Vec<u32>& m) { for (u32 k = 0; k < s.n; k++) { seq.push(s[k]); meta.push(m[k]); } };
    auto unspec = [&]() { for (u32 k = 0; k < R0.n; k++) { ins[R0[k]].bits = bits[k]; ins[R0[k]].flags = flags[k]; ins[R0[k]].nw = nws[k]; ins[R0[k]].cspec = false; } };
    if (R.n > R0.n) {
      Vec<u32> spec, smeta;
      if (listSchedule(R, spec, smeta) < c0) {
        // trial placements after what seq holds: the speculative one,
        // then the plain one (the loads' plain encodings)
        Snap snap;
        save(snap);
        placeSeq(seq, meta);
        u32 from = out.n;
        Snap mid;
        save(mid);
        placeSeq(spec, smeta);
        close(false);
        u32 cs = issueCycles(from);
        restore(mid);
        Vec<u64> sbits;
        Vec<u8> sflags, snws, scs;
        for (u32 k : R0) {
          sbits.push(ins[k].bits);
          sflags.push(ins[k].flags);
          snws.push(ins[k].nw);
          scs.push(ins[k].cspec);
        }
        unspec();
        placeSeq(plain, pmeta);
        close(false);
        u32 cp = issueCycles(from);
        restore(snap);
        if (cs < cp) {
          for (u32 k = 0; k < R0.n; k++) {
            ins[R0[k]].bits = sbits[k];
            ins[R0[k]].flags = sflags[k];
            ins[R0[k]].nw = snws[k];
            ins[R0[k]].cspec = scs[k];
          }
          take(spec, smeta);
          return;
        }
      }
      unspec();
    }
    take(plain, pmeta);
  }
  // the cycles of the schedule
  u32 listSchedule(const Vec<u32>& R, Vec<u32>& seq, Vec<u32>& meta) {
    u32 n = R.n;
    Vec<Vec<Dep>> succ, pred;
    succ.resize(n);
    pred.resize(n);
    Vec<u32> npred, height;
    npred.resize(n);
    npred.fill(0);
    Vec<u32> touched, mems;
    Vec<i32> ver;
    ver.resize(n);
    auto dep = [&](u32 i, u32 j, u8 l) { succ[i].push(Dep{j, l}); pred[j].push(Dep{i, l}); npred[j]++; };
    // side exits of a superblock: what follows one crosses it only without
    // effects (no store, call, barrier, branch, plain load) and writing
    // only registers dead at its target
    Vec<u32> exits;
    for (u32 j = 0; j < n; j++) {
      const Ins& x = ins[R[j]];
      if (x.unit != U_B)
        for (u32 q = exits.n; q-- > 0;)
          if (!crosses(x, ins[R[exits[q]]])) {
            dep(exits[q], j, 0);
            break;
          }
      // accesses wait for the earlier ones they may overlap, one a store
      if (x.flags & (SF_LOAD | SF_STORE)) {
        ver[j] = x.mk == MK_BASE ? lastW[x.mbase] : 0;
        for (u32 i : mems) {
          const Ins& y = ins[R[i]];
          if (!((y.flags | x.flags) & SF_STORE))
            continue;
          u32 a = alias(y, ver[i], x, ver[j]);
          if (a && !(a == 1 && (x.flags & SF_ADV) && (y.flags & SF_STORE)))
            dep(i, j, 0);
        }
        mems.push(j);
      }
      for (u32 k = 0; k < x.nr; k++) {
        u32 r = x.rd[k];
        if (lastW[r] >= 0) {
          const Ins& w = ins[R[(u32)lastW[r]]];
          // branch registers and ar.pfs early, for prediction and epilogue bypass
          dep((u32)lastW[r], j, sameGroup(w, x, r) && !(r >= RES_B && r <= RES_PFS) ? 0 : w.mm && x.mm ? 2
                                                                                                       : w.lat);
        }
        if (!readers[r].n && lastW[r] < 0)
          touched.push(r);
        readers[r].push(j);
      }
      for (u32 k = 0; k < x.nw; k++) {
        u32 r = x.wr[k];
        if (lastW[r] >= 0) {
          const Ins& w = ins[R[(u32)lastW[r]]];
          // a check waits for its advanced load's data; parallel compares of
          // the same type writing the same predicate pair have no WAW hazard
          bool parSame = r >= RES_P && r < RES_B && x.pcmp && w.pcmp == x.pcmp && w.qp == x.qp;
          dep((u32)lastW[r], j, !k && (x.flags & SF_CHECK) && (w.flags & SF_ADV) ? w.lat : (mutex(w.qp, x.qp) || parSame) ? 0
                                                                                                                          : 1);
        }
        for (u32 q : readers[r])
          if (q != j)
            dep(q, j, r >= RES_P && r < RES_B && ins[R[q]].unit == U_B ? 1 : 0);
        if (!readers[r].n && lastW[r] < 0)
          touched.push(r);
        readers[r].clear();
        lastW[r] = (i32)j;
      }
      // branches stay last
      if (x.unit == U_B) {
        for (u32 i = exits.n ? exits.back() : 0; i < j; i++)
          dep(i, j, 0);
        exits.push(j);
      }
    }
    for (u32 r : touched) {
      lastW[r] = -1;
      readers[r].clear();
    }
    height.resize(n);
    for (u32 i = n; i-- > 0;) {
      u32 h = ins[R[i]].lat;
      for (Dep& d : succ[i])
        if (d.lat + height[d.to] > h)
          h = d.lat + height[d.to];
      height[i] = h;
    }
    Vec<u32> earliest, ready, cycle;
    Vec<i32> at;
    earliest.resize(n);
    earliest.fill(0);
    at.resize(n);
    at.fill(-1);
    for (u32 i = 0; i < n; i++)
      if (!npred[i])
        ready.push(i);
    u32 done = 0, c = 0;
    for (; done < n; c++) {
      u32 cnt[U_COUNT] = {}, total = 0, lds = 0, sts = 0, i0s = 0;
      cycle.clear();
      for (;;) {
        i32 best = -1;
        for (u32 k = 0; k < ready.n; k++) {
          u32 i = ready[k];
          if (earliest[i] > c)
            continue;
          u8 u = ins[R[i]].unit;
          if (total + (u == U_L ? 2 : 1) > ISSUE || !packs(cnt[U_M] + (u == U_M), cnt[U_I] + (u == U_I), cnt[U_F] + (u == U_F), cnt[U_B] + (u == U_B), cnt[U_L] + (u == U_L), cnt[U_A] + (u == U_A)))
            continue;
          // two load, two store, and one I0-only port
          if (((ins[R[i]].flags & SF_LOAD) && lds >= 2) || ((ins[R[i]].flags & SF_STORE) && sts >= 2) || (ins[R[i]].i0 && i0s >= 1))
            continue;
          if (best < 0 || height[i] > height[ready[(u32)best]] || (height[i] == height[ready[(u32)best]] && i < ready[(u32)best]))
            best = (i32)k;
        }
        if (best < 0)
          break;
        u32 i = ready[(u32)best];
        ready[(u32)best] = ready.back();
        ready.pop();
        u8 u = ins[R[i]].unit;
        cnt[u]++;
        total += u == U_L ? 2 : 1;
        lds += (ins[R[i]].flags & SF_LOAD) != 0;
        sts += (ins[R[i]].flags & SF_STORE) != 0;
        i0s += ins[R[i]].i0;
        at[i] = (i32)c;
        cycle.push(i);
        done++;
        for (Dep& d : succ[i]) {
          if (c + d.lat > earliest[d.to])
            earliest[d.to] = c + d.lat;
          if (!--npred[d.to])
            ready.push(d.to);
        }
      }
      // template order within the cycle, after same-cycle predecessors;
      // the bundler may choose another one keeping those (meta)
      cycTag++;
      Vec<u32> order;
      Vec<u8> emitted;
      emitted.resize(cycle.n);
      emitted.fill(0);
      for (u32 e = 0; e < cycle.n; e++) {
        i32 pick = -1;
        for (u32 k = 0; k < cycle.n; k++) {
          if (emitted[k])
            continue;
          bool ok = true;
          for (Dep& d : pred[cycle[k]])
            for (u32 q = 0; q < cycle.n; q++)
              if (!emitted[q] && cycle[q] == d.to)
                ok = false;
          // loads before stores (see needStop), I0-only ops before general I ops
          auto rk = [&](u32 i) { const Ins& x = ins[R[i]]; return 4 * rank(x.unit) + 2 * ((x.flags & SF_STORE) != 0) + (x.unit == U_I && !x.i0); };
          if (ok && (pick < 0 || rk(cycle[k]) < rk(cycle[(u32)pick])))
            pick = (i32)k;
        }
        emitted[(u32)pick] = 1;
        order.push(cycle[(u32)pick]);
      }
      for (u32 e = 0; e < order.n; e++) {
        u32 before = 0;
        for (Dep& d : pred[order[e]])
          for (u32 q = 0; q < e; q++)
            if (order[q] == d.to)
              before |= 1u << q;
        seq.push(R[order[e]]);
        meta.push(cycTag << 8 | before);
      }
    }
    return c;
  }

  // --- bundling ---
  Vec<Bundle> out;
  Vec<u32> where;  // per instruction: bundle << 2 | slot
  Bundle cb;
  u32 n = 0, mask = 0;
  // resources written in the group, under a predicate, by a unit
  struct Write {
    u16 res;
    u8 qp, unit, pcmp;
  };
  Vec<Write> group;

  static bool unitOk(u8 want, u8 have) { return want == have || (want == U_A && (have == U_M || have == U_I)); }
  // p6 and p7 of one compare (stage predicates p16 and up are not)
  static bool mutex(u8 a, u8 b) { return a >= 6 && b >= 6 && a < 16 && b < 16 && a != b && a / 2 == b / 2; }
  bool forceStop = false;
  // a load after a store in one group stalls on the Itanium 2 when their
  // addresses match in bits 11:3 (measured on a 9140M: twice the time of
  // the load first or a stop between), so such a load starts a new group
  bool groupStore = false;
  bool groupAny = false;
  bool needStop(const Ins& x) {
    if (forceStop)
      return true;
    if (groupStore && (x.flags & SF_LOAD))
      return true;
    if ((x.flags & SF_FIRST) && groupAny)
      return true;
    for (u32 k = 0; k < x.nr; k++)
      for (Write& g : group) {
        if (g.res != x.rd[k] || mutex(g.qp, x.qp))
          continue;
        // not predicates of float compares (frcpa, fcmp)
        bool br = x.unit == U_B && !(x.flags & SF_SLOT2) && x.rd[k] >= RES_P && x.rd[k] <= RES_PFS && !(x.rd[k] < RES_B && g.unit == U_F);
        if (!br)
          return true;
      }
    for (u32 k = 0; k < x.nw; k++)
      for (Write& g : group)
        if (g.res == x.wr[k] && !mutex(g.qp, x.qp) && !(x.wr[k] >= RES_P && x.wr[k] < RES_B && x.pcmp && g.pcmp == x.pcmp && g.qp == x.qp))
          return true;
    return false;
  }
  void close(bool stop) {
    if (!n)
      return;
    u32 t = 0;
    while (!(mask >> t & 1))
      t++;
    cb.tmpl = (u8)(tmpls[t].code | (stop ? 1 : 0));
    for (u32 k = n; k < SLOTS; k++)
      cb.slot[k] = -1;
    // the unit of each nop comes from the template
    out.push(cb);
    tmplIdx.push(t);
    n = 0;
  }
  Vec<u32> tmplIdx;
  void start() {
    n = 0;
    mask = (1u << NT) - 1;
    for (i32& s : cb.slot)
      s = -1;
  }
  // the slot of x in the open bundle with stop before it or not, -1 if none
  i32 fit(const Ins& x, bool stop, u32& nm) {
    for (u32 j = (x.flags & SF_SLOT2) ? SLOTS - 1 : n; j < SLOTS; j++) {
      nm = 0;
      for (u32 t = 0; t < NT; t++) {
        if (!(mask >> t & 1))
          continue;
        const Tmpl& T = tmpls[t];
        if (x.unit == U_L ? j != 1 || T.u[1] != U_L : !unitOk(x.unit, T.u[j]) || T.u[j] == U_L)
          continue;
        // skipped slots of an L+X pair would need the pair
        bool ok = true;
        for (u32 k = n; k < j; k++)
          if (T.u[k] == U_L)
            ok = false;
        if (!ok)
          continue;
        if (stop) {
          bool s = false;
          for (u32 k = n ? n - 1 : 0; k < j; k++)
            if (T.stops >> k & 1)
              s = true;
          if (!s || !n)
            continue;
        }
        nm |= 1u << t;
      }
      if (nm)
        return (i32)j;
    }
    return -1;
  }
  void place(u32 idx) {
    Ins& x = ins[idx];
    bool stop = needStop(x);
    u32 nm = 0;
    i32 j = n ? fit(x, stop, nm) : -1;
    if (j < 0) {
      // a new bundle; the previous one ends with the stop
      if (n)
        close(stop);
      else if (stop && out.n)
        out.back().tmpl |= 1;
      start();
      j = fit(x, false, nm);
      if (j < 0)
        fatal("internal: IA-64 instruction fits no template");
    }
    mask = nm;
    cb.slot[j] = (i32)idx;
    n = (u32)j + (x.unit == U_L ? 2 : 1);
    where[idx] = out.n << 2 | (u32)j;
    if (stop) {
      group.clear();
      groupStore = false;
      groupAny = false;
    }
    groupStore |= (x.flags & SF_STORE) != 0;
    groupAny = true;
    forceStop = (x.flags & SF_LASTG) == SF_LASTG;
    if (forceStop && n == SLOTS)
      close(true), start();
    for (u32 k = 0; k < x.nw; k++)
      group.push(Write{x.wr[k], x.qp, x.unit, x.pcmp});
    if (n == SLOTS)
      close(false), start();
    if (x.flags & SF_CALL) {
      close(false);
      start();
      group.clear();
      groupStore = false;
      groupAny = false;
    }
  }

  // the instructions of one cycle (pre: per one the mask of those it must
  // follow) in the order that occupies the fewest slots, tried on a saved
  // bundler state; the scheduler's order on ties (GCC's IA-64 bundling
  // minimizes nops by dynamic programming over the template states,
  // Makarov, GCC Summit 2003; here per cycle, exhaustively)
  // the bundler's state, for trial placements
  struct Snap {
    u32 on, tn, n, mask;
    u8 lastT;
    Bundle cb;
    Vec<Write> group;
    bool forceStop, groupStore, groupAny;
  };
  void save(Snap& s) {
    s.on = out.n;
    s.tn = tmplIdx.n;
    s.n = n;
    s.mask = mask;
    s.lastT = out.n ? out.back().tmpl : 0;
    s.cb = cb;
    s.group.clear();
    for (const Write& w : group)
      s.group.push(w);
    s.forceStop = forceStop;
    s.groupStore = groupStore;
    s.groupAny = groupAny;
  }
  void restore(const Snap& s) {
    out.resize(s.on);
    tmplIdx.resize(s.tn);
    if (s.on)
      out.back().tmpl = s.lastT;
    cb = s.cb;
    n = s.n;
    mask = s.mask;
    forceStop = s.forceStop;
    groupStore = s.groupStore;
    groupAny = s.groupAny;
    group.clear();
    for (const Write& w : s.group)
      group.push(w);
  }
  // places the scheduled instructions of seq after p, cycle by cycle
  void placeSeq(const Vec<u32>& seq, const Vec<u32>& meta, u32 p = 0) {
    Vec<u32> pre;
    while (p < seq.n) {
      u32 q = p + 1;
      while (q < seq.n && meta[q] >> 8 == meta[p] >> 8)
        q++;
      pre.clear();
      for (u32 j = p; j < q; j++)
        pre.push(meta[j] & 255);
      placeCycle(&seq[p], &pre[0], q - p);
      p = q;
    }
  }
  // the cycles of the bundles from index from on (the open one closed)
  // in order issue: a group starts once the registers it reads are
  // ready and takes a cycle per two bundles (Itanium 2's dispersal)
  Vec<u32> readyAt;
  u32 issueCycles(u32 from) {
    readyAt.resize(RES_COUNT);
    readyAt.fill(0);
    u32 t = 0, start = 0, touched = 0;
    i32 lastB = -1;
    bool open = false;
    Vec<u32> grp;
    auto endGroup = [&]() {
      if (!open)
        return;
      for (u32 x : grp)
        for (u32 k = 0; k < ins[x].nr; k++)
          if (readyAt[ins[x].rd[k]] > start)
            start = readyAt[ins[x].rd[k]];
      for (u32 x : grp)
        for (u32 k = 0; k < ins[x].nw; k++)
          readyAt[ins[x].wr[k]] = start + ins[x].lat;
      t = start + (touched + 1) / 2;
      grp.clear();
      touched = 0;
      lastB = -1;
      open = false;
    };
    for (u32 i = from; i < out.n; i++) {
      const Bundle& bd = out[i];
      u8 stops = tmpls[tmplIdx[i]].stops;
      for (u32 k = 0; k < SLOTS; k++) {
        if (!open) {
          open = true;
          start = t;
        }
        if (lastB != (i32)i) {
          touched++;
          lastB = (i32)i;
        }
        if (bd.slot[k] >= 0)
          grp.push((u32)bd.slot[k]);
        if ((stops >> k & 1) || (k == SLOTS - 1 && (bd.tmpl & 1)))
          endGroup();
      }
    }
    endGroup();
    return t;
  }
  // penalize Itanium 2 I0-only ops landing in a second I-slot of a group (split issue)
  u32 i0Penalty(u32 fromB) const {
    u32 pen = 0, iSlots = 0;
    auto scan = [&](const Bundle& bu, u32 t, u32 lim, bool endStop) {
      for (u32 s = 0; s < lim; s++) {
        u8 u = tmpls[t].u[s];
        if (u == U_I || (u == U_L && s == 1)) {
          if (u == U_I && bu.slot[s] >= 0 && ins[(u32)bu.slot[s]].i0 && iSlots > 0)
            pen += 4;
          iSlots++;
        }
        if (tmpls[t].stops >> s & 1)
          iSlots = 0;
      }
      if (endStop)
        iSlots = 0;
    };
    for (u32 bi = fromB; bi < out.n; bi++)
      scan(out[bi], tmplIdx[bi], SLOTS, (out[bi].tmpl & 1) != 0);
    if (n) {
      u32 t = 0;
      while (!(mask >> t & 1))
        t++;
      scan(cb, t, n, false);
    }
    return pen;
  }
  // orders searched for cycles of up to PLACE_MAX instructions
  static const u32 PLACE_MAX = 8;
  void placeCycle(const u32* xs, const u32* pre, u32 k) {
    if (k == 1 || k > PLACE_MAX) {
      for (u32 j = 0; j < k; j++)
        place(xs[j]);
      return;
    }
    Snap snap;
    save(snap);
    u32 fromB = !snap.n && snap.on && !(out[snap.on - 1].tmpl & 1) ? snap.on - 1 : snap.on;
    auto restore = [&]() { this->restore(snap); };
    u32 ord[PLACE_MAX], best[PLACE_MAX], used = 0, bestCost = ~0u;
    // depth-first over the orders the dependences allow, the given one first
    auto dfs = [&](auto& self, u32 d) -> void {
      if (d == k) {
        for (u32 j = 0; j < k; j++)
          place(xs[ord[j]]);
        u32 cost = out.n * SLOTS + n + i0Penalty(fromB);
        restore();
        if (cost < bestCost) {
          bestCost = cost;
          for (u32 j = 0; j < k; j++)
            best[j] = ord[j];
        }
        return;
      }
      for (u32 j = 0; j < k; j++) {
        if (used >> j & 1 || (pre[j] & ~used))
          continue;
        used |= 1u << j;
        ord[d] = j;
        self(self, d + 1);
        used &= ~(1u << j);
      }
    };
    dfs(dfs, 0);
    for (u32 j = 0; j < k; j++)
      place(xs[best[j]]);
  }

  u64 slotBits(const Bundle& b, u32 t, u32 k) {
    if (b.slot[k] >= 0)
      return ins[(u32)b.slot[k]].bits;
    u8 u = tmpls[t].u[k];
    return u == U_L ? 0 : NOP[u];
  }

  static bool pureRegOp(const MInst& m) {
    switch (m.op) {
    case ADD:
    case SUB:
    case AND:
    case OR:
    case XOR:
    case ANDCM:
    case ADDS:
    case SUBI:
    case ANDI:
    case ORI:
    case XORI:
    case SHLADD:
    case MOVI:
    case SHL:
    case SHR:
    case SHRU:
    case DEPZ:
    case EXTR:
    case EXTRU:
    case SHRP:
    case MUX1REV:
    case UNPACKL:
    case UNPACKH:
    case FMIN:
    case FMAX:
    case PADD:
    case PADDUS:
    case PSUB:
    case PMPY2:
    case PMPYU16:
    case PMPY2R:
    case DEP:
    case MIX2R:
    case PACK2USS:
    case MUX2:
    case PSHLI:
    case PSHRI:
    case PSHRUI:
    case PSPLAT:
    case FPMA:
    case FPMS:
    case FPNEG:
    case FPACK:
    case FMA:
    case FMS:
    case FNMA:
    case FMERGES:
    case FMERGENS:
    case FCVTFX:
    case FCVTFXU:
    case FCVTXF:
    case P_MV:
    case P_FMV: return true;
    default: return false;
    }
  }
  // fold a phi-copy latch block L (br.cloop L ... L: copies; br H) into H
  // when L's defs are dead at the loop exit: removes a taken branch per
  // iteration and exposes the self-loop to software pipelining
  bool foldLoopLatch() {
    u32 nb = f.blocks.n;
    Vec<u32> refs, preds;
    refs.resize(nb);
    refs.fill(0);
    preds.resize(nb);
    preds.fill(0);
    for (MBlock& b : f.blocks) {
      for (MInst& m : b.insts)
        if (!(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP || m.op == CTOP || m.op == OP_TABLE || m.op == P_LAB))
          refs[m.sym]++;
      for (u32 s : b.succs)
        if (s < nb)
          preds[s]++;
    }
    auto hasCode = [&](u32 b) {
      for (MInst& m : f.blocks[b].insts)
        if (!(m.flags & MF_DBG))
          return true;
      return false;
    };
    Vec<u32> us, ds;
    bool clob, any = false;
    for (u32 h = 0; h < nb; h++) {
      Vec<MInst>& in = f.blocks[h].insts;
      i32 cl = -1;
      for (u32 k = 0; k < in.n; k++)
        if (!(in[k].flags & MF_DBG) && in[k].op == CLOOP)
          cl = (i32)k;
      if (cl < 0)
        continue;
      u32 L = in[(u32)cl].sym;
      if (L == h || !L || L >= nb || refs[L] != 1 || preds[L] != 1)
        continue;
      Vec<MInst>& li = f.blocks[L].insts;
      if (!li.n || f.blocks[L].succs.n != 1 || f.blocks[L].succs[0] != h)
        continue;
      bool hasJ = li.back().op == P_J;
      if (hasJ && li.back().sym != h)
        continue;
      u32 end = hasJ ? li.n - 1 : li.n;
      if (!end)
        continue;
      // find exit block X
      u32 nx = (u32)cl + 1;
      while (nx < in.n && (in[nx].flags & MF_DBG))
        nx++;
      u32 X = nb;
      if (nx < in.n && in[nx].op == P_J)
        X = in[nx].sym;
      else if (nx == in.n) {
        X = h + 1;
        while (X < nb && !hasCode(X))
          X++;
      }
      if (X >= nb || L == X)
        continue;
      bool ok = true;
      for (u32 k = 0; k < end && ok; k++) {
        MInst& m = li[k];
        if (m.flags & MF_DBG)
          continue;
        if (!pureRegOp(m) || m.pred || m.cfi || m.creg || (m.flags & MF_VOL)) {
          ok = false;
          break;
        }
        us.clear();
        ds.clear();
        T.operands(m, us, ds, clob);
        if (clob)
          ok = false;
        for (u32 d : ds)
          if (d < NPHYS && liveIn[X].has(d))
            ok = false;
      }
      if (!ok)
        continue;
      for (u32 k = 0; k < end; k++)
        in.insert((u32)cl + k, li[k]);
      in[(u32)cl + end].sym = h;
      for (u32& s : f.blocks[h].succs)
        if (s == L)
          s = h;
      li.clear();
      f.blocks[L].succs.clear();
      any = true;
    }
    return any;
  }
  // op t <- ...; cmp; sel d <- t, d (with t dead) -> cmp; (p6) op d <- ...
  void predicateSelect(u32 b) {
    Vec<MInst>& in = f.blocks[b].insts;
    if (in.n < 3)
      return;
    Vec<u32> us, ds;
    bool clob;
    auto isBr = [&](const MInst& m) {
      return m.op == BRC || m.op == P_J || m.op == CLOOP || m.op == CTOP || m.op == WTOP || m.op == P_RET || m.op == P_TAIL || m.op == P_JR;
    };
    RegSet out = retLive;
    for (u32 s : f.blocks[b].succs)
      for (u32 w = 0; w < NPHYS / 64; w++)
        out.w[w] |= liveIn[s].w[w];
    RegSet live = out;
    for (u32 k = in.n; k-- > 0;) {
      MInst& m = in[k];
      if (m.flags & MF_DBG)
        continue;
      if (m.op == SEL && !m.pred && k >= 2) {
        u32 d = m.r[0], a = m.r[1], b2 = m.r[2];
        if ((d == b2) != (d == a)) {
          u32 src = d == b2 ? a : b2;
          u8 q = d == b2 ? 6 : 7;
          // find the immediately preceding non-debug instruction (CMP/FCMP)
          i32 ci = (i32)k - 1;
          while (ci >= 0 && (in[(u32)ci].flags & MF_DBG))
            ci--;
          if (ci >= 1 && !live.has(src) && (in[(u32)ci].op == CMP || in[(u32)ci].op == FCMP) && !in[(u32)ci].pred && !(in[(u32)ci].aux & CMP_PAR)) {
            us.clear();
            ds.clear();
            T.operands(in[(u32)ci], us, ds, clob);
            bool used = false;
            for (u32 u : us)
              used |= u == src;
            RegSet written;
            for (u32 w : ds)
              if (w < NPHYS)
                written.set(w);
            for (i32 j = ci - 1; !used && j >= 0; j--) {
              MInst& x = in[(u32)j];
              if (x.flags & MF_DBG)
                continue;
              us.clear();
              ds.clear();
              T.operands(x, us, ds, clob);
              bool defsSrc = false;
              for (u32 w : ds)
                defsSrc |= w == src;
              if (defsSrc) {
                bool ok = pureRegOp(x) && !x.pred && !x.cfi && !x.creg && !(x.flags & MF_VOL) && ds.n == 1 && !clob;
                for (u32 u : us)
                  if (u < NPHYS && written.has(u))
                    ok = false;
                if (ok) {
                  MInst op = x;
                  op.r[0] = d;
                  op.pred = q;
                  in[k] = op;
                  in.erase((u32)j);
                  k--;
                }
                break;
              }
              if (clob || isBr(x))
                break;
              for (u32 u : us)
                used |= u == src;
              for (u32 w : ds)
                if (w < NPHYS)
                  written.set(w);
            }
          }
        }
      }
      MInst& cur = in[k];
      if (isBr(cur) && cur.op != P_TAIL && cur.sym < liveIn.n)
        for (u32 w = 0; w < NPHYS / 64; w++)
          live.w[w] |= liveIn[cur.sym].w[w];
      us.clear();
      ds.clear();
      T.operands(cur, us, ds, clob);
      if (!cur.pred)
        for (u32 w : ds)
          if (w < NPHYS)
            live.clr(w);
      for (u32 u : us)
        if (u < NPHYS)
          live.set(u);
    }
  }
  // --- if-conversion: a block ending in (p) br C; br B whose sides B (a
  // triangle into C) or B and C (a diamond into D) are small and reached
  // only from it runs them under p / !p instead (Allen, Kennedy, Porterfield
  // and Warren, "Conversion of Control Dependence to Data Dependence",
  // POPL 1983, by predication); after register allocation a register a
  // side writes holds no value live on the other path ---
  static bool predicableOp(const MInst& m) {
    if (m.flags & MF_DBG)
      return true;
    switch (m.op) {
    case CMP:
    case FCMP:
    case SETP:
    case SEL:
    case BRC:
    case CLOOP:
    case CTOP:
    case WTOP:
    case P_J:
    case P_JR:
    case P_CALL:
    case P_CALLR:
    case P_TAIL:
    case P_RET:
    case P_ENTRY:
    case P_LAB:
    case SYSCALL:
    case ALLOC:
    case FDIVD:
    case FDIVS:
    case FSQRTD:
    case FSQRTS:
    case IDIVS:
    case IDIVU:
    case IREMS:
    case IREMU:
    case BSP:
    case MOVFB0:
    case MOVFLC:
    case OP_TABLE:
      return false;
    default: return true;
    }
  }
  // a side: one predecessor (or a bare return), at most MAXSIDE instructions
  // (MAXSIDE_NEST when containing nested cmp.unc if-converted code), then a
  // jump (to) or a return (ret); usedMask gets its internal predicate pairs
  static const u32 MAXSIDE = 8, MAXSIDE_NEST = 14;
  bool side(u32 b, const Vec<u32>& refs, u32& to, bool& ret, u32 prob, u8& usedMask) {
    usedMask = 0;
    Vec<MInst>& in = f.blocks[b].insts;
    if (!b || !refs[b] || !in.n || (in.back().op != P_J && in.back().op != P_RET))
      return false;
    ret = in.back().op == P_RET;
    u32 n = 0, total = 0;
    u8 defMask = 0;
    for (u32 k = 0; k + 1 < in.n; k++) {
      const MInst& m = in[k];
      if (m.flags & MF_DBG)
        continue;
      auto predDefined = [&](u8 q) { return q >= 6 && q < 16 && ((defMask >> ((q - 6) / 2)) & 1); };
      if (m.op == CMP || m.op == FCMP) {
        if (m.op == CMP && (m.aux & CMP_PAR))
          return false;
        if (m.pred && !predDefined(m.pred))
          return false;
        u32 pr = (m.aux >> CMP_PAIR_SHIFT) & 7;
        if (pr >= 5)
          return false;
        defMask |= (u8)(1u << pr);
        usedMask |= (u8)(1u << pr);
      } else if (m.op == SEL || m.op == SETP) {
        u32 pr = (m.aux >> CMP_PAIR_SHIFT) & 7;
        if ((m.pred && !predDefined(m.pred)) || pr >= 5 || !((defMask >> pr) & 1))
          return false;
      } else if (m.op == P_RET) {
        if (!predDefined(m.pred))
          return false;
      } else if (predicableOp(m)) {
        if (m.pred && !predDefined(m.pred))
          return false;
      } else
        return false;
      bool epi = m.op == MOVTPFS || m.op == MOVTB0 || m.op == MOVTLC || m.op == MOVTPR || (m.op == ADDS && m.r[0] == SP) || m.op == LDFF;
      total++;
      n += !((ret || m.pred) && epi);
    }
    if (refs[b] != 1 && !(ret && !total))
      return false;
    // cold returns with a body/epilogue cost cycles on the hot fallthrough
    if (ret && total && prob && prob < 300)
      return false;
    to = ret ? 0 : in.back().sym;
    return n <= (usedMask ? MAXSIDE_NEST : MAXSIDE);
  }
  void ifConvert() {
    u32 nb = f.blocks.n;
    Vec<u32> refs;
    refs.resize(nb);
    refs.fill(0);
    for (MBlock& b : f.blocks)
      for (MInst& m : b.insts)
        if (!(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP || m.op == OP_TABLE || m.op == P_LAB))
          refs[m.sym]++;
    auto popcnt5 = [](u8 mask) {
      u32 c = 0;
      for (u32 k = 0; k < 5; k++)
        c += (mask >> k) & 1;
      return c;
    };
    bool changed = true;
    while (changed) {
      changed = false;
      for (u32 a = 0; a < nb; a++) {
        Vec<MInst>& in = f.blocks[a].insts;
        if (in.n < 2 || in.back().op != P_J || in[in.n - 2].op != BRC)
          continue;
        MInst br = in[in.n - 2], j = in.back();
        u32 t = br.sym, e = j.sym, p = (u32)br.imm, tt = 0, et = 0;
        if (p < 6 || p >= 16)
          continue;
        u32 tp = br.aux ? br.aux : 0, ep = br.aux ? 1002 - br.aux : 0;
        bool tr = false, er = false;
        u8 tm = 0, em = 0;
        bool ts = t != a && side(t, refs, tt, tr, tp, tm), es = e != a && side(e, refs, et, er, ep, em);
        u8 aMask = (u8)(1u << ((p - 6) / 2));
        for (const MInst& m : in) {
          if (m.flags & MF_DBG)
            continue;
          if (m.pred >= 6 && m.pred < 16)
            aMask |= (u8)(1u << ((m.pred - 6) / 2));
          if (m.op == CMP || m.op == FCMP || m.op == SEL || m.op == SETP) {
            u32 pr = (m.aux >> CMP_PAIR_SHIFT) & 7;
            if (pr < 5)
              aMask |= (u8)(1u << pr);
          }
        }
        u32 freePairs = 5 - popcnt5(aMask);
        if (ts && popcnt5(tm) > freePairs)
          ts = false;
        if (es && popcnt5(em) > freePairs)
          es = false;
        auto canBoth = [&](bool okT, bool okE) { return okT && okE && popcnt5(tm) + popcnt5(em) <= freePairs; };
        // the sides' code under its predicate (a return side's return too),
        // remapping any internal cmp pairs to fresh ones with cmp.unc
        auto take = [&](u32 b, u32 q, bool ret, u8 bMask) {
          u8 map[5] = {};
          for (u32 k = 0; k < 5; k++)
            if ((bMask >> k) & 1) {
              for (u32 f2 = 0; f2 < 5; f2++)
                if (!((aMask >> f2) & 1)) {
                  map[k] = (u8)f2;
                  aMask |= (u8)(1u << f2);
                  break;
                }
            }
          Vec<MInst>& s = f.blocks[b].insts;
          for (u32 k = 0; k + 1 < s.n + ret; k++) {
            MInst m = s[k];
            if (!(m.flags & MF_DBG)) {
              if (m.op == CMP || m.op == FCMP) {
                u32 oldP = (m.aux >> CMP_PAIR_SHIFT) & 7;
                m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | ((u32)map[oldP] << CMP_PAIR_SHIFT) | CMP_UNC;
                m.pred = m.pred ? (u8)((6 + 2 * map[(m.pred - 6) / 2]) | (m.pred & 1)) : (u8)q;
              } else if (m.op == SEL || m.op == SETP) {
                u32 oldP = (m.aux >> CMP_PAIR_SHIFT) & 7;
                m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | ((u32)map[oldP] << CMP_PAIR_SHIFT);
                m.pred = m.pred ? (u8)((6 + 2 * map[(m.pred - 6) / 2]) | (m.pred & 1)) : (u8)q;
              } else {
                m.pred = m.pred ? (u8)((6 + 2 * map[(m.pred - 6) / 2]) | (m.pred & 1)) : (u8)q;
              }
            }
            in.push(m);
          }
          if (!--refs[b])
            s.clear();
        };
        u32 join;
        in.pop();
        in.pop();
        if (canBoth(ts && !tr, es && !er) && tt == et) {
          take(e, p ^ 1, false, em);
          take(t, p, false, tm);
          refs[tt]--;
          join = tt;
        } else if (canBoth(ts && !tr, es && er)) {
          take(e, p ^ 1, true, em);
          take(t, p, false, tm);
          join = tt;
        } else if (canBoth(ts && tr, es && !er)) {
          take(t, p, true, tm);
          take(e, p ^ 1, false, em);
          join = et;
        } else if (es && !er && et == t) {
          take(e, p ^ 1, false, em);
          refs[t]--;
          join = t;
        } else if (ts && !tr && tt == e) {
          take(t, p, false, tm);
          refs[e]--;
          join = e;
        } else if (ts && tr) {
          take(t, p, true, tm);
          join = e;
        } else if (es && er) {
          take(e, p ^ 1, true, em);
          join = t;
        } else {
          in.push(br);
          in.push(j);
          continue;
        }
        MInst jj = j;
        jj.sym = join;
        in.push(jj);
        f.blocks[a].succs.clear();
        f.blocks[a].succs.push(join);
        changed = true;
      }
    }
  }

  // --- software pipelining (Rau, "Iterative Modulo Scheduling", MICRO
  // 1994; kernel-only code with rotating registers and stage predicates
  // as in the Itanium architecture, Intel's "IA-64 Software Conventions"
  // and Dehnert and Towle, "Compiling for the Cydra 5", 1993): a single
  // block counted loop after register allocation is scheduled modulo an
  // initiation interval II; values living longer than II rotate through
  // f32 and up, stage s runs under p16 + s, br.ctop drains the stages ---
  Vec<u8> kernel;
  // ver: only if two pointers' ranges overlap (versioning removes it)
  struct SDep {
    u32 from, to;
    i32 lat;
    u32 dist;
    bool ver = false;
  };
  static bool fpReg(u32 r) { return r >= F0 && r < F0 + 128; }
  static u32 swpLat(const MInst& m) {
    switch (m.op) {
    case LDFS:
    case LDFD:
    case LDFF:
    case LDF8:
    case SETFSIG:
    case SETFD:
    case SETFS: return 6;
    case GETFSIG:
    case GETFD:
    case GETFS: return 5;
    case FMA:
    case FMS:
    case FNMA:
    case FMERGES:
    case FMERGENS:
    case FCVTFX:
    case FCVTFXU:
    case FCVTXF:
    case XMAL:
    case XMAHU:
    case FMIN:
    case FMAX:
    case FPMA:
    case FPMS:
    case FPNEG:
    case FPACK:
    case P_FMV: return 4;
    case MUX1REV:
    case UNPACKL:
    case UNPACKH:
    case PMPY2:
    case PMPYU16:
    case PMPY2R:
    case MIX2R:
    case PACK2USS:
    case MUX2:
    case PSHLI:
    case PSHRI:
    case PSHRUI:
    case PSPLAT:
    case PADD:
    case PADDUS:
    case PSUB:
    case SHL:
    case SHR:
    case SHRU: return 4;
    case FCMP: return 2;
    default: return 1;
    }
  }
  static bool swpMM(const MInst& m) {
    switch (m.op) {
    case MUX1REV:
    case UNPACKL:
    case UNPACKH:
    case PMPY2:
    case PMPYU16:
    case PMPY2R:
    case MIX2R:
    case PACK2USS:
    case MUX2:
    case PSHLI:
    case PSHRI:
    case PSHRUI:
    case PSPLAT:
    case PADD:
    case PADDUS:
    case PSUB:
    case SHL:
    case SHR:
    case SHRU: return true;
    default: return false;
    }
  }
  // the unit of m: 0 load, 1 store, 2 other M, 3 I (I0/I1), 4 F, 5 A, 6 I0-only
  static const u32 SWP_CLASSES = 7;
  u32 swpUnit(const MInst& m) {
    switch (m.op) {
    case LD1:
    case LD2:
    case LD4:
    case LD8:
    case LDFS:
    case LDFD:
    case LDFF:
    case LDF8:
    case LFETCH: return 0;
    case ST1:
    case ST2:
    case ST4:
    case ST8:
    case STFS:
    case STFD:
    case STFSP:
    case STF8: return 1;
    case SETFSIG:
    case SETFD:
    case SETFS:
    case GETFSIG:
    case GETFD:
    case GETFS: return 2;
    case EXTR:
    case EXTRU: {
      u32 pos = (u32)m.imm & 255, len = (u32)(m.imm >> 8) & 255;
      return !pos && (len == 8 || len == 16 || len == 32) ? 3 : 6;
    }
    case SHL:
    case SHR:
    case SHRU:
    case DEPZ:
    case SHRP:
    case MUX1REV:
    case PMPY2:
    case PMPYU16:
    case PMPY2R:
    case DEP:
    case MUX2:
    case PSHLI:
    case PSHRI: return 6;
    case PSHRUI: return ((m.imm & 255) == 16 && (m.imm >> 8) == 2) ? 3 : 6;
    case CMP: return (m.aux & CMP_BIT) ? 6 : 5;
    case FCMP: return 4;
    case SEL: return 5;
    case PSPLAT: return (u32)m.imm < 2 ? 6 : 3;
    case UNPACKL:
    case UNPACKH:
    case MIX2R:
    case PACK2USS: return 3;
    case P_LA: return useGpRel22(m.sym) ? 5 : 3;
    case P_LAF: return 3;
    case MOVI: return fits22(m.imm) ? 5 : 3;
    case FMA:
    case FMS:
    case FNMA:
    case FMERGES:
    case FMERGENS:
    case FCVTFX:
    case FCVTFXU:
    case FCVTXF:
    case XMAL:
    case XMAHU:
    case FMIN:
    case FMAX:
    case FPMA:
    case FPMS:
    case FPNEG:
    case FPACK:
    case P_FMV: return 4;
    default: return 5;
    }
  }
  static bool pipelinable(const MInst& m) {
    if (m.pred) {
      if (m.pred != 6 && m.pred != 7)
        return false;
      switch (m.op) {
      case ADD:
      case SUB:
      case AND:
      case OR:
      case XOR:
      case ANDCM:
      case SUBI:
      case ANDI:
      case ORI:
      case XORI:
      case SHLADD:
      case MOVI:
      case P_MV:
      case P_FMV:
      case FMA:
      case FMS:
      case FNMA:
      case FMERGES:
      case FMERGENS:
      case FMIN:
      case FMAX: return true;
      case ADDS: return fits14(m.imm);
      default: return false;
      }
    }
    switch (m.op) {
    case CMP: return !(m.aux & CMP_PAR);
    case FCMP: return true;
    case SEL: return m.r[0] == m.r[1] || m.r[0] == m.r[2];
    case ADD:
    case SUB:
    case AND:
    case OR:
    case XOR:
    case ANDCM:
    case SUBI:
    case ANDI:
    case ORI:
    case XORI:
    case SHLADD:
    case MOVI:
    case SHL:
    case SHR:
    case SHRU:
    case DEPZ:
    case EXTR:
    case EXTRU:
    case SHRP:
    case MUX1REV:
    case UNPACKL:
    case UNPACKH:
    case FMIN:
    case FMAX:
    case PADD:
    case PADDUS:
    case PSUB:
    case PMPY2:
    case PMPYU16:
    case PMPY2R:
    case DEP:
    case MIX2R:
    case PACK2USS:
    case MUX2:
    case PSHLI:
    case PSHRI:
    case PSHRUI:
    case PSPLAT:
    case LD1:
    case LD2:
    case LD4:
    case LD8:
    case LDFS:
    case LDFD:
    case LDF8:
    case LFETCH:
    case ST1:
    case ST2:
    case ST4:
    case ST8:
    case STFS:
    case STFD:
    case STF8:
    case FMA:
    case FMS:
    case FNMA:
    case FMERGES:
    case FMERGENS:
    case FCVTFX:
    case FCVTFXU:
    case FCVTXF:
    case XMAL:
    case XMAHU:
    case SETFSIG:
    case SETFD:
    case SETFS:
    case GETFSIG:
    case GETFD:
    case GETFS:
    case FPMA:
    case FPMS:
    case FPNEG:
    case FPACK:
    case P_MV:
    case P_FMV:
    case P_LA:
    case P_LAF:
      return !(m.flags & MF_VOL);
    case ADDS: return fits14(m.imm);
    default: return false;
    }
  }
  // m writes predicate registers (compares, pr moves and rotation, the
  // sequences of divisions and square roots; calls clobber them)
  static bool writesPred(const MInst& m) {
    switch (m.op) {
    case CMP:
    case FCMP:
    case MOVTPR:
    case MOVPRROT:
    case CLRRRB:
    case CTOP:
    case WTOP:
    case FDIVD:
    case FDIVS:
    case FSQRTD:
    case FSQRTS:
    case IDIVS:
    case IDIVU:
    case IREMS:
    case IREMU:
      return true;
    default: return false;
    }
  }
  // physical registers live into each block, from Target::operands
  Vec<RegSet> liveIn;
  // rets: returns read the preserved registers (r1, r4-r7, sp, tp, f2-f5,
  // f16-f31), for code moved above side exits
  RegSet retLive;
  void liveness(bool rets = false) {
    u32 nb = f.blocks.n;
    Vec<RegSet> use, def;
    use.resize(nb);
    def.resize(nb);
    liveIn.clear();
    liveIn.resize(nb);
    retLive = RegSet();
    Vec<u32> us, ds;
    bool clob;
    // a register written under a predicate: a read under the same one,
    // before an instruction writes predicates, reads that write (Johnson
    // and Schlansker, "Analysis techniques for predicated code", MICRO 1996)
    Vec<u8> under;
    under.resize(NPHYS);
    // the outputs of calls (OUT0 + k in their operands) after the inputs
    // and locals of the frame (finalize() renamed them, alloc gives sol)
    u32 sol = 0;
    for (MInst& m : f.blocks[0].insts)
      if (m.op == ALLOC)
        sol = (u32)(m.imm >> 8 & 255);
    auto mapOut = [&](Vec<u32>& v, u32 from) { for (u32 k = from; k < v.n; k++) if (v[k] >= OUT0 && v[k] < F0) v[k] = 32 + sol + (v[k] - OUT0); };
    for (u32 b = 0; b < nb; b++) {
      under.fill(0);
      for (MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        us.clear();
        ds.clear();
        T.operands(m, us, ds, clob);
        mapOut(us, m.nu);
        mapOut(ds, m.nd);
        if (rets && (m.op == P_RET || m.op == P_TAIL)) {
          for (u32 r = 1; r < 32; r++) {
            if (!T.ri.callerSaved.has(r))
              us.push(r);
            if (r >= 2 && !T.ri.callerSaved.has(F0 + r))
              us.push(F0 + r);
          }
          if (m.op == P_RET)
            for (u32 u : us)
              if (u < NPHYS)
                retLive.set(u);
        }
        for (u32 u : us)
          if (u < NPHYS && !def[b].has(u) && !(m.pred && under[u] == m.pred))
            use[b].set(u);
        // a predicated write keeps the old value where it does not happen
        for (u32 d : ds)
          if (d < NPHYS) {
            if (!m.pred)
              def[b].set(d);
            under[d] = m.pred;
          }
        if (clob)
          for (u32 r = 0; r < NPHYS; r++)
            if (T.ri.callerSaved.has(r))
              def[b].set(r);
        if (clob || writesPred(m))
          under.fill(0);
      }
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (u32 b = nb; b-- > 0;) {
        RegSet out;
        for (u32 s : f.blocks[b].succs)
          for (u32 w = 0; w < NPHYS / 64; w++)
            out.w[w] |= liveIn[s].w[w];
        for (u32 w = 0; w < NPHYS / 64; w++) {
          u64 v = use[b].w[w] | (out.w[w] & ~def[b].w[w]);
          if (v != liveIn[b].w[w]) {
            liveIn[b].w[w] = v;
            changed = true;
          }
        }
      }
    }
  }
  void pipelineLoops() {
    bool any = false;
    for (u32 h = 0; h < f.blocks.n; h++) {
      Vec<MInst>& in = f.blocks[h].insts;
      for (MInst& m : in)
        any |= (m.op == CLOOP || (f.level >= 2 && m.op == BRC)) && m.sym == h;
    }
    if (!any)
      return;
    liveness();
    // the fallback loops of versioning come after these
    for (u32 h = 0, nb = f.blocks.n; h < nb; h++)
      if (pipeline(h))
        liveness();
  }
  // convert single-block stride-k CMP_EQ + BRC self-loops (like unrolled
  // loops stepping a pointer by 2^k until it equals an invariant limit) to
  // counted CLOOP loops so renameFalse keeps FP regs in f8..f15 and SWP runs
  bool countStrideLoops() {
    bool hasLcSave = false;
    for (MBlock& b : f.blocks)
      for (MInst& m : b.insts)
        hasLcSave |= m.op == MOVFLC;
    if (!hasLcSave)
      return false;
    auto hasCode = [&](u32 b) {
      for (MInst& m : f.blocks[b].insts)
        if (!(m.flags & MF_DBG))
          return true;
      return false;
    };
    Vec<u32> us, ds;
    bool clob, any = false;
    for (u32 h = 0; h < f.blocks.n; h++) {
      Vec<MInst>& in = f.blocks[h].insts;
      i32 brIdx = -1;
      bool bad = false;
      for (u32 k = 0; k < in.n && !bad; k++) {
        MInst& m = in[k];
        if (m.flags & MF_DBG)
          continue;
        if (m.op == CLOOP || m.op == CTOP || m.op == P_CALL || m.op == P_CALLR || m.op == SYSCALL || m.op == P_RET || m.op == P_TAIL || m.op == P_JR || m.op == OP_TABLE)
          bad = true;
        else if (m.op == BRC)
          if (brIdx >= 0 || m.sym != h)
            bad = true;
          else
            brIdx = (i32)k;
        else if (m.op == P_J && k + 1 != in.n)
          bad = true;
      }
      if (bad || brIdx < 1)
        continue;
      u32 brP = (u32)in[(u32)brIdx].imm;
      if (brP < 6 || brP >= 16)
        continue;
      u32 pair = (brP - 6) / 2, pe = 6 + 2 * pair, po = pe + 1;
      i32 cmpIdx = -1;
      for (u32 k = 0; k < (u32)brIdx && !bad; k++) {
        MInst& m = in[k];
        if (m.flags & MF_DBG)
          continue;
        if (m.pred == pe || m.pred == po)
          bad = true;
        if (m.op == SETP || m.op == SEL)
          if (pair == 0)
            bad = true;
        if (m.op == CMP || m.op == FCMP) {
          u32 mp = m.op == CMP ? (m.aux >> CMP_PAIR_SHIFT & 7) : 0;
          if (mp == pair) {
            if (cmpIdx >= 0)
              bad = true;
            cmpIdx = (i32)k;
          }
        }
      }
      if (bad || cmpIdx < 0)
        continue;
      MInst& cm = in[(u32)cmpIdx];
      if (cm.op != CMP || cm.pred || (cm.aux & 3) != CMP_EQ || (cm.aux & (CMP_W32 | CMP_IMM | CMP_BIT | CMP_PAR)))
        continue;
      bool neg = (cm.aux & CMP_NOT) != 0;
      if ((brP & 1) != (neg ? 0u : 1u))
        continue;
      u32 a = cm.r[0], b = cm.r[1];
      if (!a || !b || a == b || a >= F0 || b >= F0 || a == SP || b == SP)
        continue;
      auto checkIv = [&](u32 iv, u32 lim, i64& stepOut) -> bool {
        u32 ivW = 0, limW = 0;
        i64 step = 0;
        for (u32 k = 0; k < in.n; k++) {
          MInst& m = in[k];
          if (m.flags & MF_DBG)
            continue;
          us.clear();
          ds.clear();
          T.operands(m, us, ds, clob);
          if (clob)
            return false;
          for (u32 d : ds) {
            if (d == lim)
              limW++;
            if (d == iv) {
              ivW++;
              if (k >= (u32)cmpIdx)
                return false;
              if (m.op == ADDS && !m.pred && m.r[0] == iv && m.r[1] == iv && m.imm > 0)
                step = m.imm;
              else if (postInc(m) && !m.pred && m.imm > 0)
                step = m.imm;
              else
                return false;
            }
          }
        }
        if (limW != 0 || ivW != 1 || step <= 0 || ((u64)step & ((u64)step - 1)))
          return false;
        stepOut = step;
        return true;
      };
      u32 iv = 0, lim = 0;
      i64 step = 0;
      if (checkIv(a, b, step)) {
        iv = a;
        lim = b;
      } else if (checkIv(b, a, step)) {
        iv = b;
        lim = a;
      } else
        continue;
      // unique external preheader P
      i32 P = -1;
      for (u32 pb = 0; pb < f.blocks.n; pb++) {
        if (pb == h || !hasCode(pb))
          continue;
        for (u32 s : f.blocks[pb].succs)
          if (s == h) {
            if (P >= 0) {
              P = -2;
              break;
            }
            P = (i32)pb;
          }
        if (P == -2)
          break;
      }
      if (P < 0)
        continue;
      bool pHasCloop = false;
      for (MInst& m : f.blocks[(u32)P].insts)
        pHasCloop |= m.op == CLOOP || m.op == CTOP;
      if (pHasCloop)
        continue;
      // P: ar.lc = ((lim - iv) >> log2(step)) - 1
      Vec<MInst>& pi = f.blocks[(u32)P].insts;
      u32 at = beforeBranches(pi);
      u32 sh = log2u((u64)step);
      u32 line = pi.n ? pi[at ? at - 1 : 0].line : 0;
      Vec<MInst> seq;
      seq.push(mR(SUB, R2, lim, iv));
      if (sh)
        seq.push(mI(EXTRU, R2, R2, sh | ((64 - sh) << 8)));
      seq.push(mI(ADDS, R2, R2, -1));
      MInst lc = mP(MOVTLC);
      lc.nu = 1;
      lc.r[0] = R2;
      seq.push(lc);
      for (u32 k = 0; k < seq.n; k++) {
        seq[k].line = line;
        pi.insert(at + k, seq[k]);
      }
      MInst cl = mP(CLOOP);
      cl.sym = h;
      cl.line = in[(u32)brIdx].line;
      in[(u32)brIdx] = cl;
      in.erase((u32)cmpIdx);
      any = true;
    }
    return any;
  }
  // the memory class of access m, its base register and offset
  struct SMem {
    u8 kind;
    bool store, taken;
    u32 obj, base;
    i64 off;
    u32 size;
  };
  bool smem(const MInst& m, SMem& x) {
    // lfetch is a hint: it accesses no memory, so it has no memory dependences
    u32 u = swpUnit(m);
    if (u > 1 || m.op == LFETCH)
      return false;
    x.store = u == 1;
    x.size = m.op == LDF8 || m.op == STF8 ? 8 : accessSize(m.op);
    u32 base = x.store ? m.r[0] : m.r[1];
    if (!x.store && (m.aux & 1))
      base = m.r[1];
    i64 disp = (m.aux & 8) ? m.coff : m.imm;
    x.taken = false;
    x.obj = 0;
    if (m.aux & 4) {
      x.kind = MK_GLOBAL;
      x.obj = m.sym;
      x.off = disp;
      x.base = 0;
      return true;
    }
    if ((m.aux & 2) && base != SP) {
      x.kind = MK_FRAME;
      x.off = f.slots[m.sym].offset + disp;
      x.taken = f.slots[m.sym].taken;
      x.base = 0;
      return true;
    }
    if (base == SP) {
      x.kind = MK_FRAME;
      x.off = m.imm;
      x.taken = (m.aux & 2) && f.slots[m.sym].taken;
      x.base = 0;
      return true;
    }
    x.kind = MK_BASE;
    x.base = (m.aux & 8) ? m.r[m.nd + m.nu - 1] : base;
    x.off = (m.aux & 1) ? 0 : disp;
    return true;
  }
  bool pipeline(u32 h) {
    Vec<MInst>& in = f.blocks[h].insts;
    i32 cl = -1;
    bool isWhile = false;
    u8 wBrP = 0;
    for (u32 k = 0; k < in.n; k++) {
      if (in[k].flags & MF_DBG)
        continue;
      if (in[k].op == CLOOP && in[k].sym == h)
        cl = (i32)k;
    }
    if (cl < 0 && f.level >= 2) {
      u32 nBr = 0;
      for (u32 k = 0; k < in.n; k++) {
        if (in[k].flags & MF_DBG)
          continue;
        if (in[k].op == BRC) {
          nBr++;
          if (in[k].sym == h && (in[k].imm == 6 || in[k].imm == 7))
            cl = (i32)k;
        }
      }
      if (cl >= 0 && nBr == 1) {
        bool hasPrSave = false;
        for (MBlock& b : f.blocks)
          for (MInst& m : b.insts)
            hasPrSave |= m.op == MOVFPR;
        if (hasPrSave) {
          isWhile = true;
          wBrP = (u8)in[(u32)cl].imm;
        } else
          cl = -1;
      } else
        cl = -1;
    }
    if (cl < 0)
      return false;
    // the exit: the jump after it, or the next block with code
    auto code = [&](u32 b) { for (MInst& m : f.blocks[b].insts) if (!(m.flags & MF_DBG)) return true; return false; };
    u32 nx = (u32)cl + 1;
    while (nx < in.n && (in[nx].flags & MF_DBG))
      nx++;
    u32 X;
    if (nx < in.n && in[nx].op == P_J)
      X = in[nx].sym;
    else if (nx == in.n) {
      X = h + 1;
      while (X < f.blocks.n && !code(X))
        X++;
      if (X >= f.blocks.n)
        return false;
    } else
      return false;
    // the unique live preheader P entering h (from actual branches and fallthrough,
    // not stale succs of empty blocks folded away by fallThrough)
    if (!h)
      return false;
    auto resolve = [&](u32 t) {
      while (t < f.blocks.n && !code(t))
        t++;
      return t;
    };
    i32 P = -1;
    for (u32 b = 0; b < f.blocks.n; b++) {
      if (b == h || !code(b))
        continue;
      bool enters = false;
      const MInst* last = nullptr;
      for (const MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        last = &m;
        if ((m.op == P_J || m.op == BRC || m.op == CLOOP || m.op == CTOP || m.op == WTOP) && resolve(m.sym) == h)
          enters = true;
      }
      if (last && last->op == P_JR)
        for (u32 s : f.blocks[b].succs)
          if (resolve(s) == h)
            enters = true;
      if (last && last->op != P_J && last->op != P_RET && last->op != P_TAIL && last->op != P_JR && resolve(b + 1) == h)
        enters = true;
      if (enters) {
        if (P >= 0)
          return false;
        P = (i32)b;
      }
    }
    if (P < 0)
      return false;
    for (const MInst& m : f.blocks[(u32)P].insts)
      if (!(m.flags & MF_DBG) && m.op == P_JR)
        return false;
    if (!isWhile) {
      bool hasLc = false;
      for (MInst& m : f.blocks[(u32)P].insts)
        hasLc |= m.op == MOVTLC;
      if (!hasLc)
        return false;
    }
    Vec<MInst> body;
    for (u32 k = 0; k < (u32)cl; k++) {
      if (in[k].flags & MF_DBG)
        continue;
      if (!pipelinable(in[k]))
        return false;
      for (u32 j = 0; j < (u32)in[k].nd + in[k].nu; j++)
        if (in[k].r[j] >= NPHYS)
          return false;
      body.push(in[k]);
    }
    u32 n = body.n;
    if (n < 2 || n > (f.level >= 3 ? 128u : 64u))
      return false;
    // a pointer stepped by the post-increment of its last access (or an
    // invariant-stride add after load + store) carries a recurrence over the
    // whole iteration: give the store a copy of its own in a free static GR
    // (for the alias classes it stays the same pointer)
    struct Split {
      u32 node, base, copy;
    };
    Vec<Split> split;
    u32 sol = 0;
    for (MInst& m : f.blocks[0].insts)
      if (m.op == ALLOC)
        sol = (u32)(m.imm >> 8 & 255);
    auto allocFreeGr = [&](const Vec<u32>& extraUsed) -> u32 {
      Vec<MInst>& piP = f.blocks[(u32)P].insts;
      u32 atP = beforeBranches(piP);
      auto ok = [&](u32 c) {
        if (liveIn[h].has(c) || liveIn[X].has(c))
          return false;
        for (u32 s : f.blocks[(u32)P].succs)
          if (s != h && liveIn[s].has(c))
            return false;
        for (u32 k = atP; k < piP.n; k++)
          for (u32 j = 0; j < (u32)piP[k].nd + piP[k].nu; j++)
            if (piP[k].r[j] == c)
              return false;
        for (const MInst& m : body)
          for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
            if (m.r[j] == c)
              return false;
        for (auto& sp : split)
          if (sp.copy == c)
            return false;
        for (u32 u : extraUsed)
          if (u == c)
            return false;
        return true;
      };
      for (u32 c = 8; c <= 29; c++)
        if (c != SP && c != TP && ok(c))
          return c;
      for (u32 c = 32; c < 32 + sol; c++)
        if (ok(c))
          return c;
      return 0;
    };
    Vec<u32> noExtra;
    for (u32 r = 1; r < 128; r++) {
      i32 j1 = -1, j2 = -1;
      u32 uses = 0;
      for (u32 j = 0; j < n; j++) {
        const MInst& m = body[j];
        for (u32 k = 0; k < (u32)m.nd + m.nu; k++)
          uses += m.r[k] == r;
        SMem x;
        if (!smem(m, x) || x.kind != MK_BASE || x.base != r)
          continue;
        if (j1 < 0)
          j1 = (i32)j;
        else if (j2 < 0)
          j2 = (i32)j;
        else
          j1 = -2;
      }
      if (j1 < 0 || j2 < 0)
        continue;
      MInst &a = body[(u32)j1], &b = body[(u32)j2];
      bool plainA = !(a.aux & 9) && !a.imm && a.nd + a.nu == 2u;
      bool postB = (b.aux & 1) && !(b.aux & 8);
      if (plainA && postB && uses == 3 && b.imm >= -256 && b.imm <= 255) {
        u32 q = allocFreeGr(noExtra);
        if (!q)
          continue;
        bool store = swpUnit(a) == 1;
        if (store) {
          u32 v = a.r[1];
          a.nd = 1;
          a.nu = 2;
          a.r[0] = r;
          a.r[1] = r;
          a.r[2] = v;
        } else {
          a.nd = 2;
          a.nu = 1;
          a.r[1] = r;
          a.r[2] = r;
        }
        a.aux |= 1;
        a.imm = b.imm;
        for (u32 k = 0; k < (u32)b.nd + b.nu; k++)
          if (b.r[k] == r)
            b.r[k] = q;
        split.push(Split{(u32)j2, r, q});
        f.usedRegs.set(q);
        continue;
      }
      // plain load + plain store + invariant add step: split store onto copy q
      bool plainB = !(b.aux & 9) && !b.imm && b.nd + b.nu == 2u;
      if (!plainA || !plainB || swpUnit(a) != 0 || swpUnit(b) != 1 || uses != 4)
        continue;
      i32 j3 = -1;
      for (u32 j = (u32)j2 + 1; j < n; j++) {
        const MInst& s = body[j];
        if (!s.pred && s.r[0] == r &&
            ((s.op == ADD && ((s.r[1] == r && s.r[2] != r) || (s.r[2] == r && s.r[1] != r))) ||
             (s.op == ADDS && s.r[1] == r)))
          j3 = (i32)j;
      }
      if (j3 < 0)
        continue;
      if (body[(u32)j3].op == ADD) {
        u32 sr = body[(u32)j3].r[1] == r ? body[(u32)j3].r[2] : body[(u32)j3].r[1];
        bool inv = sr < F0;
        for (u32 j = 0; j < n && inv; j++)
          for (u32 k = 0; k < body[j].nd; k++)
            inv &= body[j].r[k] != sr;
        if (!inv)
          continue;
      }
      u32 q = allocFreeGr(noExtra);
      if (!q)
        continue;
      b.r[0] = q;
      MInst stp = body[(u32)j3];
      for (u32 k = 0; k < (u32)stp.nd + stp.nu; k++)
        if (stp.r[k] == r)
          stp.r[k] = q;
      body.push(stp);
      n = body.n;
      split.push(Split{(u32)j2, r, q});
      f.usedRegs.set(q);
    }
    // the entry values of P's copies and constant adds (and P's unique
    // predecessor when it has one): one register at one of its definitions
    // (aDef) plus aOff, as the pointers of unrolled copies
    Vec<u32> aReg, aDef;
    Vec<i64> aOff;
    aReg.resize(NPHYS);
    aDef.resize(NPHYS);
    aOff.resize(NPHYS);
    for (u32 r = 0; r < NPHYS; r++) {
      aReg[r] = r;
      aDef[r] = 0;
      aOff[r] = 0;
    }
    {
      u32 stamp = 0;
      Vec<u32> us, ds;
      bool clob;
      auto fresh = [&](u32 r) {
        if (r < NPHYS) {
          aReg[r] = r;
          aDef[r] = ++stamp;
          aOff[r] = 0;
        }
      };
      auto scanBlock = [&](u32 bb) {
        for (MInst& m : f.blocks[bb].insts) {
          if (m.flags & MF_DBG)
            continue;
          if (!m.pred && (m.op == ADDS || m.op == P_MV) && m.r[0] < F0 && m.r[1] < F0) {
            u32 d = m.r[0], s = m.r[1];
            aOff[d] = aOff[s] + (m.op == ADDS ? m.imm : 0);
            aReg[d] = aReg[s];
            aDef[d] = aDef[s];
            continue;
          }
          if (!m.pred && postInc(m)) {
            u32 base = swpUnit(m) == 1 ? m.r[0] : m.r[1];
            if (swpUnit(m) != 1 && m.r[0] == base)
              fresh(base);
            else {
              if (swpUnit(m) != 1)
                fresh(m.r[0]);
              if (base < F0)
                aOff[base] += m.imm;
            }
            continue;
          }
          us.clear();
          ds.clear();
          T.operands(m, us, ds, clob);
          for (u32 d : ds)
            fresh(d);
          if (clob)
            for (u32 r = 0; r < NPHYS; r++)
              if (T.ri.callerSaved.has(r))
                fresh(r);
        }
      };
      i32 PP = -1;
      for (u32 pb = 0; pb < f.blocks.n; pb++) {
        if (pb == (u32)P || pb == h || !code(pb))
          continue;
        for (u32 s : f.blocks[pb].succs)
          if (s == (u32)P) {
            PP = PP >= 0 ? -2 : (i32)pb;
            break;
          }
      }
      if (PP >= 0)
        scanBlock((u32)PP);
      scanBlock((u32)P);
      for (auto& sp : split) {
        aReg[sp.copy] = aReg[sp.base];
        aDef[sp.copy] = aDef[sp.base];
        aOff[sp.copy] = aOff[sp.base];
      }
    }
    // float registers whose definitions all rotate (none carried into the
    // next iteration or live out) need no anti or output dependences
    Vec<u8> fixedReg, writtenAny;
    fixedReg.resize(NPHYS);
    writtenAny.resize(NPHYS);
    {
      Vec<u8> written, readFirst;
      written.resize(NPHYS);
      readFirst.resize(NPHYS);
      written.fill(0);
      readFirst.fill(0);
      for (u32 j = 0; j < n; j++) {
        const MInst& m = body[j];
        for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++)
          if (!written[m.r[k]])
            readFirst[m.r[k]] = 1;
        // predicated write conditionally preserves its destination
        if (m.pred)
          for (u32 k = 0; k < m.nd; k++)
            if (!written[m.r[k]])
              readFirst[m.r[k]] = 1;
        for (u32 k = 0; k < m.nd; k++)
          written[m.r[k]] = 1;
      }
      for (u32 r = 0; r < NPHYS; r++) {
        writtenAny[r] = written[r];
        fixedReg[r] = !fpReg(r) || (written[r] && (readFirst[r] || liveIn[X].has(r)));
      }
      for (u32 j = 0; j < n; j++) {
        const MInst& m = body[j];
        if (m.pred)
          for (u32 k = 0; k < m.nd; k++)
            fixedReg[m.r[k]] = 1;
        for (u32 k = 0; k < (u32)m.nd + m.nu; k++) {
          u32 r = m.r[k];
          if (r >= F0 + 32 && r < F0 + 128 && (!written[r] || fixedReg[r]))
            return false;
        }
      }
    }
    // static predicate pairs (p6/p7 .. p14/p15) for compares + selects/predicated ops
    Vec<u8> cmpPair;
    Vec<i32> predSrc;
    cmpPair.resize(n);
    predSrc.resize(n);
    cmpPair.fill(0);
    predSrc.fill(-1);
    u8 nPairs = 0;
    i32 lastCmp = -1;
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      if (m.op == CMP || m.op == FCMP) {
        if (nPairs >= 5)
          return false;
        cmpPair[j] = nPairs++;
        lastCmp = (i32)j;
      } else if (m.op == SEL || m.pred) {
        if (lastCmp < 0)
          return false;
        predSrc[j] = lastCmp;
      }
    }
    i32 wCmpBodyIdx = isWhile ? lastCmp : -1;
    if (isWhile && wCmpBodyIdx < 0)
      return false;
    // register dependences with distances; reaching definitions of uses
    Vec<SDep> deps;
    Vec<i32> lastW, firstW, lastWk;
    lastWk.resize(NPHYS);
    lastW.resize(NPHYS);
    firstW.resize(NPHYS);
    lastW.fill(-1);
    firstW.fill(-1);
    Vec<Vec<u32>> since, exposed;
    since.resize(NPHYS);
    exposed.resize(NPHYS);
    // per use operand: its definition (node), or -1 - node for the last
    // definition of the previous iteration, or NOREACH (from before the loop)
    const i32 NOREACH = INT32_MIN;
    Vec<i32> reach;
    reach.resize(n * MI_OPS);
    reach.fill(NOREACH);
    Vec<u32> lat;
    lat.resize(n);
    for (u32 j = 0; j < n; j++)
      lat[j] = swpLat(body[j]);
    // a post-increment's address is ready after one cycle
    auto defLat = [&](i32 id, u32 use) {
      u32 d = (u32)id / MI_OPS;
      return (i32)((u32)id % MI_OPS ? 1 : swpMM(body[d]) && swpMM(body[use]) ? 2
                                                                             : lat[d]);
    };
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      if (predSrc[j] >= 0) {
        deps.push(SDep{(u32)predSrc[j], j, (i32)lat[(u32)predSrc[j]], 0});
        deps.push(SDep{j, (u32)predSrc[j], 1, 1});
      }
      for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++) {
        u32 r = m.r[k];
        if (!r || r == F0 || r == F0 + 1)
          continue;
        if (lastW[r] >= 0) {
          deps.push(SDep{(u32)lastW[r], j, defLat(lastWk[r], j), 0});
          reach[j * MI_OPS + k] = lastWk[r];
        } else
          exposed[r].push(j * MI_OPS + k);
        since[r].push(j);
      }
      for (u32 k = 0; k < m.nd; k++) {
        u32 r = m.r[k];
        if (!r)
          continue;
        if (lastW[r] >= 0 && fixedReg[r])
          deps.push(SDep{(u32)lastW[r], j, m.pred ? defLat(lastWk[r], j) : 1, 0});
        if (fixedReg[r])
          for (u32 q : since[r])
            if (q != j)
              deps.push(SDep{q, j, 0, 0});
        since[r].clear();
        if (firstW[r] < 0)
          firstW[r] = (i32)j;
        lastW[r] = (i32)j;
        lastWk[r] = (i32)(j * MI_OPS + k);
      }
    }
    for (u32 r = 0; r < NPHYS; r++) {
      if (lastW[r] < 0)
        continue;
      u32 lw = (u32)lastW[r], fw = (u32)firstW[r];
      for (u32 e : exposed[r]) {
        deps.push(SDep{lw, e / MI_OPS, defLat(lastWk[r], e / MI_OPS), 1});
        reach[e] = -1 - lastWk[r];
      }
      if (!fixedReg[r])
        continue;
      for (u32 q : since[r])
        deps.push(SDep{q, fw, 0, 1});
      deps.push(SDep{lw, fw, 1, 1});
    }
    // memory: in the iteration as the scheduler's classes, across by the
    // strides of base registers stepped by constants (affine 1) or a single
    // loop-invariant register (affine 2)
    Vec<i64> step;
    Vec<u32> vstep;
    Vec<u8> affine;
    step.resize(NPHYS);
    vstep.resize(NPHYS);
    affine.resize(NPHYS);
    step.fill(0);
    vstep.fill(0);
    affine.fill(1);
    Vec<i64> before;  // per node: the base's steps before it in the body
    before.resize(n);
    Vec<u8> vseen;
    vseen.resize(NPHYS);
    vseen.fill(0);
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      SMem x;
      bool post = smem(m, x) && (m.aux & 1);
      for (u32 k = 0; k < m.nd; k++) {
        u32 r = m.r[k];
        if (post && r == x.base && k == (x.store ? 0u : 1u))
          continue;
        if (!m.pred && m.op == ADDS && m.r[1] == r)
          continue;
        if (!m.pred && m.op == ADD && r < F0) {
          u32 sr = m.r[1] == r ? m.r[2] : (m.r[2] == r ? m.r[1] : 0);
          if (sr && sr < F0 && sr != r && !writtenAny[sr] && affine[r] == 1 && !vstep[r]) {
            affine[r] = 2;
            vstep[r] = sr;
            continue;
          }
        }
        affine[r] = 0;
      }
    }
    Vec<i64> acc;
    acc.resize(NPHYS);
    acc.fill(0);
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      SMem x;
      bool mem = smem(m, x);
      if (mem && x.kind == MK_BASE && affine[x.base] == 2 && vseen[x.base])
        affine[x.base] = 0;
      before[j] = mem && x.kind == MK_BASE ? acc[x.base] : 0;
      if (mem && (m.aux & 1)) {
        if (affine[x.base] == 2)
          affine[x.base] = 0;
        acc[x.base] += m.imm;
      }
      if (!m.pred && m.op == ADDS && m.r[0] == m.r[1]) {
        if (affine[m.r[0]] == 2)
          affine[m.r[0]] = 0;
        acc[m.r[0]] += m.imm;
      }
      if (!m.pred && m.op == ADD && m.r[0] < F0 && affine[m.r[0]] == 2)
        vseen[m.r[0]] = 1;
    }
    for (u32 r = 0; r < NPHYS; r++)
      step[r] = acc[r];
    Vec<SMem> mi;
    mi.resize(n);
    Vec<u8> isMem;
    isMem.resize(n);
    for (u32 j = 0; j < n; j++)
      isMem[j] = smem(body[j], mi[j]);
    for (auto& sp : split) {
      if (affine[sp.base] && affine[sp.base] == affine[sp.copy] && step[sp.base] == step[sp.copy] && vstep[sp.base] == vstep[sp.copy]) {
        mi[sp.node].base = sp.base;
        before[sp.node] = 0;
      }
    }
    // bases stepped alike from one entry value: their accesses compare exactly
    auto related = [&](u32 p, u32 q) {
      return affine[p] && affine[p] == affine[q] && step[p] == step[q] && vstep[p] == vstep[q] && aReg[p] == aReg[q] && aDef[p] == aDef[q];
    };
    const u32 DMAX = 32;
    for (u32 a = 0; a < n; a++) {
      if (!isMem[a])
        continue;
      for (u32 b = 0; b < n; b++) {
        if (!isMem[b] || !(mi[a].store || mi[b].store))
          continue;
        const SMem &x = mi[a], &y = mi[b];
        // the least distance d >= 0 (a in iteration i, b in i + d) of a
        // possible overlap; d 0 only for b after a
        i32 dmin = -1;
        bool same = x.kind == y.kind;
        if ((body[a].aux & 16) && (body[b].aux & 16) && (!same || (x.kind == MK_BASE && x.base != y.base)))
          continue;
        if (x.kind == MK_ANY || y.kind == MK_ANY)
          dmin = 0;
        else if (same && x.kind == MK_BASE && related(x.base, y.base)) {
          i64 oa = x.off + before[a] + aOff[x.base], ob = y.off + before[b] + aOff[y.base];
          if (affine[x.base] == 2) {
            if (b > a && oa < ob + (i64)y.size && ob < oa + (i64)x.size)
              deps.push(SDep{a, b, 0, 0});
            else
              deps.push(SDep{a, b, 0, 1, true});
            continue;
          }
          i64 st = step[x.base];
          for (u32 d = 0; d <= DMAX && dmin < 0; d++) {
            if (!d && b <= a)
              continue;
            i64 lo = ob + (i64)d * st;
            if (oa < lo + (i64)y.size && lo < oa + (i64)x.size)
              dmin = (i32)d;
          }
        } else if (same && (x.kind == MK_FRAME || x.kind == MK_GLOBAL)) {
          bool ov = x.off < y.off + (i64)y.size && y.off < x.off + (i64)x.size && (x.kind == MK_FRAME || x.obj == y.obj);
          if (ov)
            dmin = 0;
        } else if (same && x.kind == MK_BASE) {
          dmin = 0;
          if ((affine[x.base] == 1 && affine[y.base] == 1) ||
              (affine[x.base] == 2 && affine[y.base] == 2 && vstep[x.base] == vstep[y.base])) {
            if (dmin == 0 && b <= a)
              dmin = 1;
            deps.push(SDep{a, b, 0, (u32)dmin, true});
            continue;
          }
        } else if ((x.kind == MK_FRAME && y.kind == MK_BASE && x.taken) || (y.kind == MK_FRAME && x.kind == MK_BASE && y.taken))
          dmin = 0;
        else if ((x.kind == MK_GLOBAL && y.kind == MK_BASE) || (y.kind == MK_GLOBAL && x.kind == MK_BASE))
          dmin = 0;
        if (dmin < 0)
          continue;
        if (dmin == 0 && b <= a)
          dmin = 1;
        deps.push(SDep{a, b, 0, (u32)dmin});
      }
    }
    // resources: loads, stores, M, I, F per cycle, 6 slots (one for br.ctop/br.wtop)
    u32 cnt[SWP_CLASSES] = {};
    for (u32 j = 0; j < n; j++)
      cnt[swpUnit(body[j])]++;
    auto ceilDiv = [](u32 a, u32 b) { return (a + b - 1) / b; };
    u32 resMII = 1;
    u32 mAll = cnt[0] + cnt[1] + cnt[2], iAll = cnt[3] + cnt[6];
    u32 cands[] = {ceilDiv(cnt[0], 2), ceilDiv(cnt[1], 2), ceilDiv(mAll, DISP_M), ceilDiv(iAll, DISP_I), cnt[6], ceilDiv(cnt[4], DISP_F), ceilDiv(n + 1, ISSUE)};
    for (u32 c : cands)
      if (c > resMII)
        resMII = c;
    // the length of one iteration alone (dist 0 edges form a DAG in order)
    Vec<i32> asap;
    asap.resize(n);
    asap.fill(0);
    for (u32 j = 0; j < n; j++)
      for (SDep& d : deps)
        if (!d.dist && d.to == j && asap[d.from] + d.lat > asap[j])
          asap[j] = asap[d.from] + d.lat;
    i32 flat = 0;
    for (u32 j = 0; j < n; j++)
      if (asap[j] + (i32)lat[j] > flat)
        flat = asap[j] + (i32)lat[j];
    // with all dependences, and without the cross pointer ones (then
    // versioned) when that pipelines better
    auto best = [&](const Vec<SDep>& ds, u32& II) {
      for (II = resMII; (i32)II < flat; II++)
        if (tryII(h, P, X, body, ds, reach, lat, fixedReg, cmpPair, predSrc, wCmpBodyIdx, wBrP, II))
          return true;
      return false;
    };
    u32 iiAll = 0, iiVer = 0;
    bool all = best(deps, iiAll);
    Vec<MInst> kAll = std::move(kOut);
    u32 sAll = sOut;
    Vec<SDep> dv;
    Vec<std::pair<u32, u32>> pairs;
    Vec<Range> rs;
    for (SDep& d : deps) {
      if (!d.ver) {
        dv.push(d);
        continue;
      }
      // one range per group of related bases, over its members' offsets
      u32 bs[] = {mi[d.from].base, mi[d.to].base}, ri[sizeof bs / sizeof *bs];
      for (u32 k = 0; k < countof(bs); k++) {
        i32 found = -1;
        for (u32 x = 0; x < rs.n; x++)
          if (related(rs[x].base, bs[k]))
            found = (i32)x;
        if (found < 0) {
          Range r{bs[k], INT64_MAX, INT64_MIN, step[bs[k]], vstep[bs[k]]};
          for (u32 j = 0; j < n; j++)
            if (isMem[j] && mi[j].kind == MK_BASE && related(mi[j].base, bs[k])) {
              i64 o = mi[j].off + before[j] + aOff[mi[j].base] - aOff[bs[k]];
              if (o < r.lo)
                r.lo = o;
              if (o + (i64)mi[j].size > r.hi)
                r.hi = o + (i64)mi[j].size;
            }
          rs.push(r);
          found = (i32)rs.n - 1;
        }
        ri[k] = (u32)found;
      }
      if (ri[0] > ri[1])
        std::swap(ri[0], ri[1]);
      bool dup = false;
      for (auto& pq : pairs)
        dup |= pq.first == ri[0] && pq.second == ri[1];
      if (dup)
        continue;
      pairs.push(std::make_pair(ri[0], ri[1]));
    }
    bool offsets = true;
    for (Range& r : rs)
      offsets &= fits14(r.lo) && fits14(r.hi) && (!r.vstep || (r.hi > r.lo && fits14(r.hi - r.lo)));
    // versioning copies the loop: not at -O1 and -Os; for br.wtop only
    // variable-stride pairs can be checked without ar.lc
    bool verOk = offsets;
    if (isWhile)
      for (auto& pq : pairs)
        verOk &= rs[pq.first].vstep != 0 && rs[pq.first].vstep == rs[pq.second].vstep;
    bool ver = f.level >= 2 && !f.size && pairs.n && verOk && best(dv, iiVer) && (!all || iiVer < iiAll);
    // the iterations from which the pipeline pays: an iteration alone takes
    // L = max(critical path, resource bound) cycles, the pipeline II each
    // plus the setup (ar.ec, pr.rot, clrrrb, the check: 4) and the stages'
    // drain (S - 1) II; fewer run the original loop (GCC's modulo scheduler
    // versions on the count likewise), not at -O1 and -Os (a copy)
    u32 L = (u32)flat > resMII ? (u32)flat : resMII, iiUse = ver ? iiVer : iiAll, sUse = ver ? sOut : sAll;
    u32 minIter = 0;
    if (!isWhile && (ver || all) && L > iiUse)
      minIter = ceilDiv(4 + (sUse - 1) * iiUse, L - iiUse);
    if (minIter > 100)
      minIter = 100;
    bool byCount = !isWhile && minIter > 1 && f.level >= 2 && !f.size;
    if (ver || all) {
      // Split P -> h when P has a conditional branch so setup and versioning
      // checks run only on the edge entering h and cannot clobber P's branch.
      bool pCond = false;
      for (const MInst& m : f.blocks[(u32)P].insts)
        if (!(m.flags & MF_DBG) && (m.op == BRC || m.op == CLOOP || m.op == CTOP || m.op == WTOP))
          pCond = true;
      if (pCond) {
        u32 NP = f.blocks.n;
        MBlock& npb = f.blocks.add();
        MInst jh = mP(P_J);
        jh.sym = h;
        npb.insts.push(jh);
        npb.succs.push(h);
        kernel.push(0);
        MBlock& pb = f.blocks[(u32)P];
        u32 pline = pb.insts.n ? pb.insts.back().line : 0;
        u32 pfile = pb.insts.n ? pb.insts.back().file : 0;
        f.blocks[NP].insts[0].line = pline;
        f.blocks[NP].insts[0].file = pfile;
        const MInst* last = nullptr;
        for (MInst& m : pb.insts) {
          if (m.flags & MF_DBG)
            continue;
          last = &m;
          if ((m.op == P_J || m.op == BRC || m.op == CLOOP || m.op == CTOP || m.op == WTOP) && resolve(m.sym) == h)
            m.sym = NP;
        }
        if (last && last->op != P_J && last->op != P_RET && last->op != P_TAIL && last->op != P_JR && resolve((u32)P + 1) == h) {
          MInst jnp = mP(P_J);
          jnp.sym = NP;
          jnp.line = pline;
          jnp.file = pfile;
          pb.insts.push(jnp);
        }
        for (u32& s : pb.succs)
          if (resolve(s) == h)
            s = NP;
        P = (i32)NP;
      }
      Vec<MInst>& pi = f.blocks[(u32)P].insts;
      u32 at = beforeBranches(pi);
      for (auto& sp : split)
        pi.insert(at, mI(P_MV, sp.copy, sp.base, 0));
    }
    u8 wPred = isWhile ? 16 : 0;
    if (ver || (all && byCount)) {
      Vec<MInst> orig;
      for (MInst& m : f.blocks[h].insts)
        orig.push(m);
      if (ver)
        applyKernel(h, (u32)P, X, kOut, sOut, isWhile, wPred);
      else
        applyKernel(h, (u32)P, X, kAll, sAll, isWhile, wPred);
      Vec<Range> none;
      Vec<std::pair<u32, u32>> nopairs;
      version(h, (u32)P, X, orig, ver ? rs : none, ver ? pairs : nopairs, byCount ? minIter : 0, isWhile);
      return true;
    }
    if (all) {
      applyKernel(h, (u32)P, X, kAll, sAll, isWhile, wPred);
      return true;
    }
    return false;
  }
  bool tryII(u32 h, i32 P, u32 X, const Vec<MInst>& body, const Vec<SDep>& deps, const Vec<i32>& reach, const Vec<u32>& lat,
             const Vec<u8>& fixedReg, const Vec<u8>& cmpPair, const Vec<i32>& predSrc, i32 wCmpBodyIdx, u8 wBrP, u32 II) {
    u32 n = body.n;
    // a modulo reservation table
    Vec<u32> mrt;
    mrt.resize(II * SWP_CLASSES);
    mrt.fill(0);
    auto fits = [&](u32 row, u32 u) {
      u32* c = &mrt[row * SWP_CLASSES];
      u32 m = c[0] + c[1] + c[2] + (u <= 2), i = c[3] + c[6] + (u == 3 || u == 6);
      u32 slots = c[0] + c[1] + c[2] + c[3] + c[4] + c[5] + c[6] + 1 + (row == II - 1);
      if (u == 0 && c[0] >= 2)
        return false;
      if (u == 1 && c[1] >= 2)
        return false;
      if (u == 6 && c[6] >= 1)
        return false;
      if (m > DISP_M || i > DISP_I || (u == 4 && c[4] >= DISP_F) || slots > ISSUE)
        return false;
      return m + i + c[5] + (u == 5) <= DISP_M + DISP_I;
    };
    Vec<i64> t;
    if (!moduloSchedule(n, deps, II, [&](u32 row, u32 u) { return fits(row, swpUnit(body[u])); }, [&](u32 row, u32 u) { mrt[row * SWP_CLASSES + swpUnit(body[u])]++; }, t))
      return false;
    i64 tmin = INT64_MAX, tmax = 0;
    for (u32 j = 0; j < n; j++)
      if (t[j] < tmin)
        tmin = t[j];
    // shift to start at a stage boundary
    tmin = tmin >= 0 ? tmin / II * II : -((-tmin + II - 1) / II * II);
    for (u32 j = 0; j < n; j++) {
      t[j] -= tmin;
      if (t[j] > tmax)
        tmax = t[j];
    }
    u32 S = (u32)(tmax / II) + 1;
    if (S < 2)
      return false;
    auto stage = [&](u32 j) { return (u32)(t[j] / II); };
    // br.wtop loop condition must run in stage 0; static predicate consumers
    // must run in the same stage as their cmp.unc producer
    if (wCmpBodyIdx >= 0 && stage((u32)wCmpBodyIdx) != 0)
      return false;
    for (u32 j = 0; j < n; j++)
      if (predSrc[j] >= 0 && stage(j) != stage((u32)predSrc[j]))
        return false;
    // lifetimes: each definition's (node * MI_OPS + operand) last use; long
    // float values rotate (not live out, not carried into the next
    // iteration), other long ones fail
    const RegSet& out = liveIn[X];
    Vec<i64> last;
    Vec<u8> carried, rot;
    last.resize(n * MI_OPS);
    carried.resize(n * MI_OPS);
    rot.resize(n * MI_OPS);
    carried.fill(0);
    rot.fill(0);
    for (u32 j = 0; j < n; j++)
      for (u32 k = 0; k < MI_OPS; k++)
        last[j * MI_OPS + k] = t[j];
    Vec<i32> lastDef;
    lastDef.resize(NPHYS);
    lastDef.fill(-1);
    for (u32 j = 0; j < n; j++)
      for (u32 k = 0; k < body[j].nd; k++)
        lastDef[body[j].r[k]] = (i32)(j * MI_OPS + k);
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++) {
        i32 rd = reach[j * MI_OPS + k];
        if (rd == INT32_MIN)
          continue;
        u32 d = rd >= 0 ? (u32)rd : (u32)(-1 - rd);
        i64 when = t[j] + (rd >= 0 ? 0 : (i64)II);
        if (rd < 0)
          carried[d] = 1;
        if (when > last[d])
          last[d] = when;
      }
    }
    Vec<i32> rowDef;
    rowDef.resize(NPHYS * II);
    rowDef.fill(-1);
    u32 rotBase = 0;
    Vec<u32> base;
    base.resize(n * MI_OPS);
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      for (u32 k = 0; k < m.nd; k++) {
        u32 id = j * MI_OPS + k, r = m.r[k];
        bool liveOut = lastDef[r] == (i32)id && out.has(r);
        if (!fixedReg[r] || last[id] - t[j] > (i64)II) {
          // a post-increment's address stays in its register
          if (fixedReg[r] || !fpReg(r) || carried[id] || liveOut || k)
            return false;
          rot[id] = 1;
          u32 span = (u32)((last[id] / II) - (t[j] / II));
          base[id] = rotBase;
          rotBase += span + 1;
          if (rotBase > 96)
            return false;
          continue;
        }
        u32 row = (u32)(t[j] % II);
        if (rowDef[r * II + row] >= 0)
          return false;
        rowDef[r * II + row] = (i32)id;
      }
    }
    // the kernel: rows in order, older iterations first in a row, stage
    // s under p16 + s, rotated registers renamed by stage distance
    Vec<u32> ko;
    for (u32 j = 0; j < n; j++)
      ko.push(j);
    msort(ko, [&](u32 a, u32 b) {
      u32 ra = (u32)(t[a] % II), rb = (u32)(t[b] % II);
      if (ra != rb)
        return ra < rb;
      if (stage(a) != stage(b))
        return stage(a) > stage(b);
      return a < b;
    });
    Vec<MInst> kern;
    u32 stageBase = wCmpBodyIdx >= 0 ? 17u : 16u;
    for (u32 j : ko) {
      MInst m = body[j];
      if ((i32)j == wCmpBodyIdx) {
        m.pred = (u8)(stageBase + stage(j));
        m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | CMP_UNC | CMP_WTOP;
        if (wBrP & 1)
          m.aux ^= CMP_NOT;
      } else if (m.op == CMP || m.op == FCMP) {
        m.pred = (u8)(stageBase + stage(j));
        m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | ((u32)cmpPair[j] << CMP_PAIR_SHIFT) | CMP_UNC;
      } else if (m.op == SEL) {
        u32 cp = cmpPair[(u32)predSrc[j]];
        m.pred = 0;
        m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | (cp << CMP_PAIR_SHIFT);
      } else if (predSrc[j] >= 0) {
        u32 cp = cmpPair[(u32)predSrc[j]];
        m.pred = (u8)((6 + 2 * cp) | (m.pred & 1));
      } else {
        m.pred = (u8)(stageBase + stage(j));
      }
      for (u32 k = 0; k < m.nd; k++)
        if (rot[j * MI_OPS + k])
          m.r[k] = F0 + 32 + base[j * MI_OPS + k];
      for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++) {
        i32 rd = reach[j * MI_OPS + k];
        if (rd == INT32_MIN)
          continue;
        u32 d = rd >= 0 ? (u32)rd : (u32)(-1 - rd);
        if (!rot[d])
          continue;
        u32 dist = stage(j) + (rd < 0) - stage(d / MI_OPS);
        m.r[k] = F0 + 32 + base[d] + dist;
      }
      kern.push(m);
    }
    kOut = std::move(kern);
    sOut = S;
    return true;
  }
  Vec<MInst> kOut;
  u32 sOut = 0;
  // the position before a block's closing branches
  static u32 beforeBranches(Vec<MInst>& pi) {
    u32 at = pi.n;
    while (at && !(pi[at - 1].flags & MF_DBG) && (pi[at - 1].op == BRC || pi[at - 1].op == P_J || pi[at - 1].op == CLOOP || pi[at - 1].op == WTOP))
      at--;
    return at;
  }
  void applyKernel(u32 h, u32 P, u32 X, Vec<MInst>& kern, u32 S, bool isWhile = false, u8 wPred = 0) {
    Vec<MInst>& in = f.blocks[h].insts;
    MInst ct = mP(isWhile ? WTOP : CTOP);
    ct.sym = h;
    if (isWhile)
      ct.imm = wPred;
    ct.line = in.back().line;
    ct.file = in.back().file;
    kern.push(ct);
    if (in.back().op == P_J)
      kern.push(in.back());
    in = std::move(kern);
    kernel[h] = 1;
    // the entry: the epilogue count and p16 alone; the exit: rotation off
    Vec<MInst>& pi = f.blocks[P].insts;
    u32 at = beforeBranches(pi);
    MInst ec = mP(MOVTEC);
    ec.imm = S;
    MInst pr = mP(MOVPRROT);
    pr.imm = isWhile ? (1 << 17) : (1 << 16);
    pi.insert(at, pr);
    pi.insert(at, ec);
    Vec<MInst>& xi = f.blocks[X].insts;
    if (!xi.n || xi[0].op != CLRRRB)
      xi.insert(0, mP(CLRRRB));
  }
  // the address range a base register covers over the loop's iterations:
  // its accesses' offsets in an iteration, its step (or invariant register vstep)
  struct Range {
    u32 base;
    i64 lo, hi, step;
    u32 vstep = 0;
  };
  static u32 log2u(u64 v) {
    u32 k = 0;
    while (k < 63 && (1ull << k) < v)
      k++;
    return k;
  }
  // versioning: in P, the runtime check that each pair's ranges over the
  // ar.lc + 1 iterations are apart (r2 = iterations - 1, r3, r30, r31
  // scratch), else the original loop at a new block
  // minIter: fewer iterations (ar.lc + 1) run the original loop too
  void version(u32 h, u32 P, u32 X, const Vec<MInst>& orig, const Vec<Range>& rs, const Vec<std::pair<u32, u32>>& pairs, u32 minIter, bool isWhile = false) {
    u32 F = f.blocks.n;
    MBlock& fb = f.blocks.add();
    for (const MInst& m : orig)
      fb.insts.push(m);
    for (MInst& m : fb.insts)
      if ((m.op == CLOOP || (isWhile && m.op == BRC)) && m.sym == h)
        m.sym = F;
    if (fb.insts.back().op != P_J) {
      MInst j = mP(P_J);
      j.sym = X;
      fb.insts.push(j);
    }
    fb.succs.push(F);
    fb.succs.push(X);
    kernel.push(0);
    Vec<MInst> ck;
    if (!isWhile) {
      MInst n1 = mP(MOVFLC);
      n1.nd = 1;
      n1.r[0] = R2;
      ck.push(n1);
    }
    // the iterations' span in d, or in r2 for a step of 1; other steps
    // than powers of two multiply in the float unit
    auto spanTo = [&](u32 d, const Range& r) {
      u64 s = (u64)(r.step < 0 ? -r.step : r.step);
      u32 k = log2u(s);
      if (s == 1ull << k) {
        if (!k)
          return (u32)R2;
        ck.push(mI(DEPZ, d, R2, k | (64 - k) << 8));
        return d;
      }
      MInst c = mP(MOVI);
      c.nd = 1;
      c.r[0] = d;
      c.imm = (i64)s;
      ck.push(c);
      ck.push(mI(SETFSIG, F6, R2, 0));
      ck.push(mI(SETFSIG, F7, d, 0));
      ck.push(mR(XMAL, F6, F6, F7));
      ck.push(mI(GETFSIG, d, F6, 0));
      return d;
    };
    // lo and hi of range r into d
    auto lo = [&](u32 d, const Range& r) {
      if (r.step >= 0) {
        ck.push(mI(ADDS, d, r.base, r.lo));
        return;
      }
      ck.push(mR(SUB, d, r.base, spanTo(d, r)));
      ck.push(mI(ADDS, d, d, r.lo));
    };
    auto hi = [&](u32 d, const Range& r) {
      if (r.step < 0) {
        ck.push(mI(ADDS, d, r.base, r.hi));
        return;
      }
      ck.push(mR(ADD, d, spanTo(d, r), r.base));
      ck.push(mI(ADDS, d, d, r.hi));
    };
    auto cmpLtu = [&](u32 a, u32 b, u8 pred) {
      MInst c = mP(CMP);
      c.nu = 2;
      c.r[0] = a;
      c.r[1] = b;
      c.aux = CMP_LTU;
      c.pred = pred;
      ck.push(c);
    };
    auto brFallback = [&]() {
      MInst b = mP(BRC);
      b.imm = 6;
      b.sym = F;
      b.aux = 1;
      ck.push(b);
    };
    if (!isWhile && minIter > 1) {
      // p6 = !(minIter - 2 <u lc): lc + 1 < minIter
      MInst c = mP(CMP);
      c.nu = 1;
      c.r[0] = R2;
      c.imm = minIter - 2;
      c.aux = CMP_LTU | CMP_IMM | CMP_NOT;
      ck.push(c);
      brFallback();
    }
    // Emit constant-step pairs before vstep pairs: vstep checks clobber R2 (ar.lc).
    for (u32 pass = 0; pass < 2; pass++)
      for (auto& pq : pairs) {
        const Range &p = rs[pq.first], &q = rs[pq.second];
        if ((p.vstep != 0) != (pass == 1))
          continue;
        if (p.vstep) {
          i64 wp = p.hi - p.lo, wq = q.hi - q.lo, wmax = wp > wq ? wp : wq;
          MInst wm = mP(MOVI);
          wm.nd = 1;
          wm.r[0] = R3;
          wm.imm = wmax;
          ck.push(wm);
          MInst cs = mP(CMP);
          cs.nu = 2;
          cs.r[0] = p.vstep;
          cs.r[1] = R3;
          cs.aux = CMP_LT;
          ck.push(cs);
          brFallback();
          if (pq.first == pq.second)
            continue;
          // check diff = |b0 - a0| satisfies w_this <= diff <= s - w_other
          ck.push(mI(ADDS, R3, p.base, p.lo));
          ck.push(mI(ADDS, R30, q.base, q.lo));
          cmpLtu(R30, R3, 0);  // p6: b0 < a0, p7: b0 >= a0
          MInst s1 = mR(SUB, R31, R30, R3);
          s1.pred = 7;
          ck.push(s1);
          MInst s2 = mR(SUB, R31, R3, R30);
          s2.pred = 6;
          ck.push(s2);
          MInst m1 = mP(MOVI);
          m1.nd = 1;
          m1.r[0] = R2;
          m1.imm = wp;
          m1.pred = 7;
          ck.push(m1);
          MInst m2 = mP(MOVI);
          m2.nd = 1;
          m2.r[0] = R2;
          m2.imm = wq;
          m2.pred = 6;
          ck.push(m2);
          MInst o1 = mP(MOVI);
          o1.nd = 1;
          o1.r[0] = R3;
          o1.imm = wq;
          o1.pred = 7;
          ck.push(o1);
          MInst o2 = mP(MOVI);
          o2.nd = 1;
          o2.r[0] = R3;
          o2.imm = wp;
          o2.pred = 6;
          ck.push(o2);
          cmpLtu(R31, R2, 0);  // diff < w_this -> overlap
          brFallback();
          ck.push(mR(SUB, R2, p.vstep, R3));
          cmpLtu(R2, R31, 0);  // s - w_other < diff -> overlap
          brFallback();
          continue;
        }
        lo(R3, p);
        hi(R30, p);
        lo(R31, q);
        cmpLtu(R31, R30, 0);  // q starts below p's end
        hi(R31, q);
        cmpLtu(R3, R31, 6);  // and p starts below q's end: overlap
        brFallback();
      }
    Vec<MInst>& pi = f.blocks[P].insts;
    u32 at = beforeBranches(pi);
    for (u32 k = 0; k < ck.n; k++) {
      ck[k].line = pi.n ? pi[at ? at - 1 : 0].line : 0;
      pi.insert(at + k, ck[k]);
    }
    f.blocks[P].succs.push(F);
  }

  // whether block b ends in an unconditional jump, return or loop branch
  bool endsJump(u32 b) {
    const Vec<MInst>& in = f.blocks[b].insts;
    for (u32 k = in.n; k-- > 0;) {
      const MInst& m = in[k];
      if (m.flags & MF_DBG)
        continue;
      if (m.pred)
        return false;
      return m.op == P_J || m.op == P_RET || m.op == P_TAIL || m.op == P_JR || m.op == CTOP || m.op == WTOP || m.op == CLOOP || m.op == CLRRRB || (m.op == BRC && !m.imm);
    }
    return false;
  }
  // a branch out of block b: the registers live where it goes
  bool exitLiveM(const MInst& m, u32 b, RegSet& out) {
    out = RegSet();
    if (m.op == P_RET) {
      out = retLive;
      return true;
    }
    if (m.op == P_TAIL) {
      Vec<u32> us, ds;
      bool clob;
      T.operands(m, us, ds, clob);
      for (u32 u : us)
        if (u < NPHYS)
          out.set(u);
      return true;
    }
    if (m.op == BRC || m.op == P_J || m.op == CLOOP || m.op == CTOP || m.op == WTOP) {
      out = liveIn[m.sym];
      return true;
    }
    if (m.op != P_JR)
      return false;
    for (u32 s : f.blocks[b].succs)
      for (u32 w = 0; w < NPHYS / 64; w++)
        out.w[w] |= liveIn[s].w[w];
    return true;
  }
  static bool postInc(const MInst& m) { return ((m.op >= LD1 && m.op <= LDFF) || (m.op >= ST1 && m.op <= STFSP)) && (m.aux & 1); }
  // whether block b may go on with the next one (loop branches fall
  // through when they end)
  bool falls(u32 b) {
    const Vec<MInst>& in = f.blocks[b].insts;
    for (u32 k = in.n; k-- > 0;) {
      const MInst& m = in[k];
      if (m.flags & MF_DBG)
        continue;
      if (m.pred)
        return true;
      return !(m.op == P_J || m.op == P_RET || m.op == P_TAIL || m.op == P_JR || (m.op == BRC && !m.imm));
    }
    return true;
  }
  // register renaming in a superblock (Hwu et al. 1993): a definition of a
  // register live at an earlier side exit takes a free one instead, its
  // readers up to the next definition too, so it may move above the exit;
  // a copy to the old name stays where it was when that is read later (at
  // an exit, implicitly, after the superblock or past a predicated write)
  bool renameSuperblock(u32 b, u32 e) {
    Vec<u32> us, ds;
    bool clob, any = false;
    u32 sol = 0;
    for (MInst& m : f.blocks[0].insts)
      if (m.op == ALLOC)
        sol = (u32)(m.imm >> 8 & 255);
    auto opers = [&](const MInst& m) {
      us.clear();
      ds.clear();
      T.operands(m, us, ds, clob);
      for (u32 k = m.nu; k < us.n; k++)
        if (us[k] >= OUT0 && us[k] < F0)
          us[k] = 32 + sol + (us[k] - OUT0);
    };
    // free: not referenced in the superblock, dead at its exits and end;
    // not the address and spill temporaries, the rotating float registers
    // of a function with a pipelined loop
    RegSet used = retLive;
    bool rot = false;
    for (u8 k : kernel)
      rot |= k;
    for (u32 q = b; q <= e; q++) {
      for (u32 s : f.blocks[q].succs)
        for (u32 w = 0; w < NPHYS / 64; w++)
          used.w[w] |= liveIn[s].w[w];
      for (const MInst& m : f.blocks[q].insts) {
        if (m.flags & MF_DBG)
          continue;
        opers(m);
        for (u32 r : us)
          used.set(r);
        for (u32 r : ds)
          used.set(r);
      }
    }
    Vec<u32> pool;
    for (u32 r = 8; r <= 29; r++)
      if (r < 12 || r > 13)
        pool.push(r);
    for (u32 r = 8; r <= 15; r++)
      pool.push(F0 + r);
    if (!rot)
      for (u32 r = 32; r < 128; r++)
        pool.push(F0 + r);
    Vec<u8> taken;
    taken.resize(pool.n);
    taken.fill(0);
    for (u32 k = 0; k < pool.n; k++)
      taken[k] = used.has(pool[k]);
    RegSet ex;
    RegSet L;     // live at the exits since the last call
    RegSet late;  // defined since the last exit by what cannot move above it
    for (u32 q = b; q <= e; q++) {
      Vec<MInst>& in = f.blocks[q].insts;
      for (u32 k = 0; k < in.n; k++) {
        MInst& m = in[k];
        if (m.flags & MF_DBG)
          continue;
        if (m.op == P_CALL || m.op == P_CALLR || m.op == SYSCALL) {
          L = RegSet();
          late = RegSet();
          continue;
        }
        if (exitLiveM(m, q, ex)) {
          for (u32 w = 0; w < NPHYS / 64; w++)
            L.w[w] |= ex.w[w];
          late = RegSet();
          continue;
        }
        opers(m);
        bool one = m.nd == 1 && ds.n == 1 && us.n == m.nu && !m.pred && !m.cfi && !m.creg && !(m.flags & MF_VOL) && m.op != ALLOC && !postInc(m);
        // whether it may move above the last exit: its operands ready there
        bool hoist = one;
        for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
          hoist &= !late.has(m.r[j]);
        // a load moves only where the scheduler speculates it: late
        bool load = m.op >= LD1 && m.op <= LDFF;
        for (u32 u : ds)
          if (hoist && !load)
            late.clr(u);
          else
            late.set(u);
        if (!one)
          continue;
        u32 d = m.r[0];
        if (d < 8 || d == SP || d == TP || d >= F0 + 128)
          continue;
        // rotating registers: their names move along a pipelined loop
        if (rot && ((d >= 32 && d < F0) || d >= F0 + 32))
          continue;
        u32 cls = T.ri.cls[d];
        i32 pick = -1;
        for (u32 j = 0; j < pool.n && pick < 0; j++)
          if (!taken[j] && T.ri.cls[pool[j]] == cls)
            pick = (i32)j;
        if (pick < 0)
          continue;
        // the readers up to the next definition: dry, then rewritten
        u32 r = pool[(u32)pick];
        auto scan = [&](bool apply) {
          for (u32 qq = q, kk = k + 1;;) {
            if (kk == f.blocks[qq].insts.n) {
              if (qq == e)
                break;
              qq++;
              kk = 0;
              continue;
            }
            MInst& x = f.blocks[qq].insts[kk++];
            if (x.flags & MF_DBG) {
              for (u32 p = 0; p < dbgPieces(x) && apply; p++)
                if (dbgKind(x, p) == DK_REG && x.r[p] == d)
                  x.r[p] = r;
              continue;
            }
            opers(x);
            // calls clobber the scratch registers renaming takes; an
            // updated base reads and writes one field
            if (clob)
              return false;
            if (postInc(x))
              for (u32 j = x.nd; j < (u32)x.nd + x.nu; j++)
                if (x.r[j] == d)
                  return false;
            if (apply)
              for (u32 j = x.nd; j < (u32)x.nd + x.nu; j++)
                if (x.r[j] == d)
                  x.r[j] = r;
            bool def = false;
            for (u32 j = x.nu; j < us.n; j++)
              if (us[j] == d)
                return false;
            if (exitLiveM(x, qq, ex) && ex.has(d))
              return false;
            for (u32 u : ds)
              def |= u == d;
            // a predicated write keeps the old value where it does not happen
            if (def)
              return !x.pred;
          }
          u32 tail = e;
          while (tail > b && !f.blocks[tail].insts.n && !f.blocks[tail].succs.n)
            tail--;
          RegSet out;
          for (u32 s : f.blocks[tail].succs)
            for (u32 w = 0; w < NPHYS / 64; w++)
              out.w[w] |= liveIn[s].w[w];
          return !out.has(d);
        };
        // a copy keeps the old name where that is read later: worth it for
        // a definition that then moves above an exit
        bool free = scan(false);
        if (!free && (!hoist || !L.has(d) || m.op == P_MV || m.op == P_FMV))
          continue;
        scan(true);
        m.r[0] = r;
        taken[(u32)pick] = 1;
        any = true;
        if (!free) {
          MInst c = m;
          c.op = cls == RC_FP ? P_FMV : P_MV;
          c.nu = 1;
          c.r[0] = d;
          c.r[1] = r;
          c.base = c.index = c.shift = 0;
          c.imm = 0;
          c.sym = c.aux = 0;
          c.flags = 0;
          in.insert(++k, c);
        }
      }
    }
    return any;
  }
  // renaming against the anti and output dependences register allocation
  // leaves in block b for the schedulers: a value
  // defined and read in it takes the free scratch register referenced
  // longest ago; a counted loop of a leaf also registers past the frame
  void renameFalse(u32 b) {
    Vec<MInst>& in = f.blocks[b].insts;
    u32 n = in.n, sol = 0;
    Vec<u32> us, ds;
    bool clob, cloop = false, back = false;
    MInst* alloc = nullptr;
    for (MInst& m : f.blocks[0].insts)
      if (m.op == ALLOC) {
        sol = (u32)(m.imm >> 8 & 255);
        alloc = &m;
      }
    auto opers = [&](const MInst& m) {
      us.clear();
      ds.clear();
      T.operands(m, us, ds, clob);
      for (u32 k = m.nu; k < us.n; k++)
        if (us[k] >= OUT0 && us[k] < F0)
          us[k] = 32 + sol + (us[k] - OUT0);
    };
    for (MInst& m : in) {
      cloop |= m.op == CLOOP;
      back |= (m.op == BRC || m.op == P_J) && m.sym <= b;
    }
    auto isBranch = [&](const MInst& m) { return (m.op == BRC || m.op == P_J || m.op == CLOOP || m.op == CTOP) && m.sym < liveIn.n; };
    // the scratch registers; a loop to pipeline keeps to f8-f15
    Vec<u32> pool;
    for (u32 r = 8; r <= 29; r++)
      if (r < 12 || r > 13)
        pool.push(r);
    // registers past the frame only in a leaf: they are the output area
    // callees and system calls (out0-out7) see; already-allocated locals
    // (32 .. 32 + sol - 1) are free to reuse whenever dead
    bool leaf = (cloop || back) && alloc && !f.hasCalls;
    for (MBlock& bb : f.blocks)
      for (MInst& m : bb.insts)
        leaf &= m.op != SYSCALL;
    if (alloc && !(kernel.n && kernel[b])) {
      u32 lim = leaf ? 128 : 32 + sol;
      for (u32 r = 32; r < lim; r++)
        pool.push(r);
    }
    for (u32 r = 8; r < 128; r++)
      if (r < 16 || (r >= 32 && !cloop))
        pool.push(F0 + r);
    RegSet out = retLive;
    for (u32 s : f.blocks[b].succs)
      for (u32 w = 0; w < NPHYS / 64; w++)
        out.w[w] |= liveIn[s].w[w];
    // live[k]: the registers live after instruction k
    Vec<RegSet> live;
    live.resize(n);
    auto liveAfter = [&]() {
      RegSet l = out;
      for (u32 k = n; k-- > 0;) {
        MInst& m = in[k];
        live[k] = l;
        if (m.flags & MF_DBG)
          continue;
        if (isBranch(m))
          for (u32 w = 0; w < NPHYS / 64; w++)
            l.w[w] |= liveIn[m.sym].w[w];
        opers(m);
        if (!m.pred)
          for (u32 d : ds)
            if (d < NPHYS)
              l.clr(d);
        for (u32 u : us)
          if (u < NPHYS)
            l.set(u);
      }
    };
    liveAfter();
    Vec<i32> tick;
    tick.resize(NPHYS);
    tick.fill(-1);
    for (u32 k = 0; k < n; k++) {
      MInst& m = in[k];
      if (m.flags & MF_DBG)
        continue;
      opers(m);
      // the first definition, not also an updated base (reads of it stay)
      u32 d = m.r[0], refs = 0;
      for (u32 j = 0; j < m.nd; j++)
        refs += m.r[j] == d;
      refs += postInc(m) && m.r[m.nd - 1] == d;
      bool one = m.nd && refs == 1 && ds.n == m.nd && us.n == m.nu && !clob && !m.pred && !m.cfi && !m.creg && !(m.flags & MF_VOL) && m.op != ALLOC;
      bool rot = kernel.n && kernel[b];
      bool ok = one && tick[d] >= 0 && d >= 8 && d != SP && d != TP && d != R30 && d != R31 && d < F0 + 128 && d != F0 && d != F1 &&
                (!rot || ((d < 32 || d >= F0) && d < F0 + 32));
      bool redef = false;
      // its readers up to the next definition, all in the block
      i32 last = -1;
      for (u32 j = k + 1; ok && j < n; j++) {
        MInst& x = in[j];
        if (x.flags & MF_DBG)
          continue;
        opers(x);
        bool reads = false, writes = false;
        for (u32 q = 0; q < us.n; q++)
          if (us[q] == d) {
            reads = true;
            ok &= q < x.nu && !x.cfi && !x.creg;
          }
        for (u32 u : ds)
          writes |= u == d;
        if (x.op == P_CALLR && reads && !writes && x.r[0] == d && T.ri.callerSaved.has(d)) {
          bool arg = false;
          for (u32 q = x.nu; q < us.n; q++)
            arg |= us[q] == d;
          if (!arg) {
            last = (i32)j;
            redef = true;
            break;
          }
        }
        ok &= !clob && !(isBranch(x) && liveIn[x.sym].has(d));
        if (reads)
          last = (i32)j;
        if (writes) {
          ok &= !x.pred && !(reads && postInc(x));
          redef = true;
          break;
        }
      }
      ok &= redef || !out.has(d);
      if (ok && last >= 0) {
        // dead after k and not written up to the last reader
        i32 pick = -1;
        for (u32 r : pool) {
          if (r == d || T.ri.cls[r] != T.ri.cls[d] || live[k].has(r) || tick[r] >= (pick < 0 ? tick[d] : tick[(u32)pick]))
            continue;
          bool free = true;
          for (u32 j = k + 1; free && j <= (u32)last; j++) {
            if (in[j].flags & MF_DBG)
              continue;
            opers(in[j]);
            for (u32 u : ds)
              free &= u != r;
          }
          if (free)
            pick = (i32)r;
        }
        if (pick >= 0) {
          u32 r = (u32)pick;
          m.r[0] = r;
          if (r >= 32 && r < F0 && r - 31 > (u32)(alloc->imm & 255))
            alloc->imm = (alloc->imm & ~255ll) | (r - 31);
          for (u32 j = k + 1; j <= (u32)last; j++) {
            MInst& x = in[j];
            u32 from = (x.flags & MF_DBG) ? 0 : x.nd, to = (x.flags & MF_DBG) ? dbgPieces(x) : (u32)x.nd + x.nu;
            for (u32 q = from; q < to; q++)
              if (x.r[q] == d && (!(x.flags & MF_DBG) || dbgKind(x, q) == DK_REG))
                x.r[q] = r;
          }
          liveAfter();
        }
      }
      opers(m);
      for (u32 u : us)
        if (u < NPHYS)
          tick[u] = (i32)k;
      for (u32 u : ds)
        if (u < NPHYS)
          tick[u] = (i32)k;
    }
  }
  // tail duplication (Hwu et al. 1993): a block its layout predecessor
  // falls into that forward branches enter too gets, for those branches, a
  // copy of the trace's tail from it on (after the code, jumping back
  // where the trace goes on), so the trace becomes one superblock; within
  // a budget, not for loop headers or blocks whose address is taken
  void tailDuplicate() {
    u32 nb = f.blocks.n, budget = f.level >= 3 ? 1u << 6 : 1u << 4;
    // per block: the latest block branching to it, whether something else
    // (a table, a label address, a loop branch) refers to it
    Vec<i32> lastRef;
    Vec<u8> fixed, table;
    lastRef.resize(nb);
    fixed.resize(nb);
    table.resize(nb);
    lastRef.fill(-1);
    fixed.fill(0);
    table.fill(0);
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        if (m.op == OP_TABLE) {
          table[b] = 1;
          fixed[m.sym] = 1;
        } else if (m.op == P_LAB || m.op == CTOP || m.op == CLOOP)
          fixed[m.sym] = 1;
        else if (m.op == BRC || m.op == P_J) {
          if ((i32)b > lastRef[m.sym])
            lastRef[m.sym] = (i32)b;
        }
      }
    auto size = [&](u32 b) { u32 c = 0; for (const MInst& m : f.blocks[b].insts) c += !(m.flags & MF_DBG); return c; };
    for (u32 t = 1; t < nb; t++) {
      if (lastRef[t] < 0 || lastRef[t] >= (i32)t || fixed[t] || kernel[t] || kernel[t - 1] || table[t - 1] || table[t] || endsJump(t - 1))
        continue;
      u32 x = t, cost = size(t);
      while (!endsJump(x) && x + 1 < nb && !table[x + 1] && !kernel[x + 1] && cost <= budget)
        cost += size(++x);
      if (cost > budget)
        continue;
      // only in loops (no profile: the static hot traces), the tail
      // ending an iteration with a branch back to t or before
      bool loop = false;
      for (u32 q = t; q <= x; q++)
        for (const MInst& m : f.blocks[q].insts)
          loop |= !(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP) && m.sym <= t;
      if (!loop)
        continue;
      u32 base = f.blocks.n, len = x - t + 1;
      for (u32 q = t; q <= x; q++) {
        MBlock c;
        for (const MInst& m : f.blocks[q].insts)
          c.insts.push(m);
        for (u32 s : f.blocks[q].succs) {
          // the fall-through into the next block of the tail: its copy
          bool br = false;
          for (const MInst& m : f.blocks[q].insts)
            br |= !(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP) && m.sym == s;
          c.succs.push(s == q + 1 && q < x && !br ? base + (s - t) : s);
          if (s == q + 1 && q < x && br)
            c.succs.push(base + (s - t));
        }
        f.blocks.push(std::move(c));
      }
      if (falls(x)) {
        MInst j = mP(P_J);
        j.sym = x + 1;
        const Vec<MInst>& xi = f.blocks[x].insts;
        if (xi.n) {
          j.line = xi[xi.n - 1].line;
          j.file = xi[xi.n - 1].file;
        }
        f.blocks[base + len - 1].insts.push(j);
      }
      // the branches into t from before it take the copy
      for (u32 b = 0; b < t; b++) {
        bool any = false;
        for (MInst& m : f.blocks[b].insts)
          if (!(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J) && m.sym == t) {
            m.sym = base;
            any = true;
          }
        if (!any)
          continue;
        // still the fall-through of b?
        bool fall = b + 1 == t && falls(b);
        Vec<u32>& sc = f.blocks[b].succs;
        for (u32& s : sc)
          if (s == t)
            s = base;
        if (fall)
          sc.push(t);
      }
      kernel.resize(f.blocks.n);
      lastRef[t] = -1;
    }
    // fuse an unconditional jump to a small loop-internal trace directly
    // into its predecessor so both schedule as one region (e.g. moving an
    // indirect call's descriptor load and mov b6 above preceding work)
    u32 nbAll = f.blocks.n;
    table.resize(nbAll);
    fixed.resize(nbAll);
    Vec<u32> fused;
    for (u32 b = 0; b < nbAll; b++) {
      if (table[b] || kernel[b] || fixed[b] || size(b) <= 1)
        continue;
      Vec<MInst>& bi = f.blocks[b].insts;
      i32 ji = -1;
      for (u32 k = bi.n; k-- > 0;)
        if (!(bi[k].flags & MF_DBG)) {
          ji = (i32)k;
          break;
        }
      if (ji < 0 || bi[(u32)ji].op != P_J || bi[(u32)ji].pred)
        continue;
      bool hasBr = false;
      for (u32 k = 0; k < (u32)ji; k++)
        if (!(bi[k].flags & MF_DBG)) {
          u16 op = bi[k].op;
          hasBr |= op == BRC || op == P_J || op == CLOOP || op == CTOP || op == P_RET || op == P_TAIL || op == P_JR;
        }
      if (hasBr)
        continue;
      u32 t = bi[(u32)ji].sym;
      if (t >= nb || t == b || fixed[t] || table[t] || kernel[t])
        continue;
      // if b is placed after t, ensure b is an out-of-line branch from before
      // t (not a loop latch jumping back to a loop header t)
      if (b > t) {
        bool back = false;
        for (u32 p = t; p < nb && !back; p++)
          for (u32 s : f.blocks[p].succs)
            back |= s == b;
        if (back)
          continue;
      }
      u32 x = t, cost = size(t);
      while (!endsJump(x) && x + 1 < nb && !table[x + 1] && !kernel[x + 1] && cost <= budget)
        cost += size(++x);
      if (cost > budget || (b >= t && b <= x))
        continue;
      bool loop = false, self = false;
      for (u32 q = t; q <= x; q++)
        for (const MInst& m : f.blocks[q].insts)
          if (!(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP)) {
            loop |= m.sym <= t || m.sym <= b;
            self |= m.sym == b || (m.sym >= t && m.sym <= x);
          }
      if (!loop || self)
        continue;
      bi.erase((u32)ji);
      bool keepT = false;
      for (const MInst& m : bi)
        keepT |= !(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP) && m.sym == t;
      if (!keepT) {
        Vec<u32>& sc = f.blocks[b].succs;
        for (u32 k = sc.n; k-- > 0;)
          if (sc[k] == t)
            sc.erase(k);
      }
      for (u32 q = t; q <= x; q++)
        for (const MInst& m : f.blocks[q].insts)
          bi.push(m);
      for (u32 q = t; q <= x; q++)
        for (u32 s : f.blocks[q].succs)
          if (q == x || s != q + 1)
            f.blocks[b].succs.push(s);
      if (falls(x)) {
        MInst j = mP(P_J);
        j.sym = x + 1;
        const Vec<MInst>& xi = f.blocks[x].insts;
        if (xi.n) {
          j.line = xi[xi.n - 1].line;
          j.file = xi[xi.n - 1].file;
        }
        bi.push(j);
      }
      fused.push(b);
    }
    if (fused.n) {
      liveness(true);
      for (u32 b : fused)
        renameFalse(b);
    }
  }
  static bool canParCmp(const MInst& m) {
    if (m.op != CMP || m.pred || (m.aux & (CMP_BIT | CMP_PAR)))
      return false;
    u32 rel = m.aux & 3;
    return rel == CMP_EQ || (rel == CMP_LT && !(m.aux & CMP_IMM) && (m.r[0] == R0 || m.r[1] == R0));
  }
  // collapse consecutive fallthrough blocks branching to the same target on
  // parallel-compatible compares into one cmp.or.andcm group + single branch
  void parallelCompares() {
    u32 nb = f.blocks.n;
    Vec<u32> refs;
    refs.resize(nb);
    refs.fill(0);
    for (MBlock& b : f.blocks)
      for (const MInst& m : b.insts)
        if (!(m.flags & MF_DBG) && (m.op == BRC || m.op == P_J || m.op == CLOOP || m.op == CTOP || m.op == P_LAB || m.op == OP_TABLE))
          refs[m.sym]++;
    auto findTail = [&](u32 b, i32& ci, i32& bi, i32& ji) {
      const Vec<MInst>& in = f.blocks[b].insts;
      ci = bi = ji = -1;
      for (u32 k = in.n; k-- > 0;) {
        if (in[k].flags & MF_DBG)
          continue;
        if (bi < 0 && ji < 0 && in[k].op == P_J && !in[k].pred) {
          ji = (i32)k;
          continue;
        }
        if (bi < 0) {
          if (in[k].op != BRC || (in[k].imm != 6 && in[k].imm != 7))
            return false;
          bi = (i32)k;
          continue;
        }
        if (ci < 0) {
          if (!canParCmp(in[k]))
            return false;
          ci = (i32)k;
          return true;
        }
      }
      return false;
    };
    for (u32 b = 0; b + 1 < nb; b++) {
      i32 ci, bi, ji;
      if (!findTail(b, ci, bi, ji) || ji >= 0)
        continue;
      u32 tgt = f.blocks[b].insts[(u32)bi].sym;
      u32 e = b;
      i32 lastJi = -1;
      while (e + 1 < nb && !refs[e + 1]) {
        i32 c2, b2, j2;
        if (!findTail(e + 1, c2, b2, j2))
          break;
        // intermediate blocks must have no other non-debug instructions
        bool only = true;
        for (u32 k = 0; k < (u32)c2; k++)
          only &= (f.blocks[e + 1].insts[k].flags & MF_DBG) != 0;
        if (!only || f.blocks[e + 1].insts[(u32)b2].sym != tgt)
          break;
        e++;
        lastJi = j2;
        if (j2 >= 0)
          break;
      }
      if (e == b)
        continue;
      Vec<MInst> cmps;
      for (u32 q = b; q <= e; q++) {
        i32 c2, b2, j2;
        findTail(q, c2, b2, j2);
        MInst c = f.blocks[q].insts[(u32)c2];
        c.aux |= CMP_PAR_OR;
        if (f.blocks[q].insts[(u32)b2].imm == 7)
          c.aux ^= CMP_NOT;
        cmps.push(c);
      }
      MInst br = f.blocks[b].insts[(u32)bi];
      br.imm = 6;
      MInst jmp;
      bool hasJmp = lastJi >= 0;
      if (hasJmp)
        jmp = f.blocks[e].insts[(u32)lastJi];
      Vec<MInst>& out = f.blocks[b].insts;
      out.erase((u32)bi);
      out.erase((u32)ci);
      MInst init = mP(CMP);
      init.nu = 2;
      init.r[0] = R0;
      init.r[1] = R0;
      init.aux = CMP_EQ | CMP_NOT;
      out.push(init);
      for (const MInst& c : cmps)
        out.push(c);
      out.push(br);
      if (hasJmp)
        out.push(jmp);
      f.blocks[b].succs = std::move(f.blocks[e].succs);
      for (u32 q = b + 1; q <= e; q++) {
        f.blocks[q].insts.clear();
        f.blocks[q].succs.clear();
      }
      b = e;
    }
  }
  // rotate scratch predicate pairs p6/p7 .. p14/p15 across side-exit
  // compares in a superblock so consecutive branches schedule in parallel
  void renamePreds(u32 b, u32 e) {
    if (b == e)
      return;
    for (u32 q = b; q <= e; q++)
      for (const MInst& m : f.blocks[q].insts) {
        if (m.flags & MF_DBG)
          continue;
        if ((m.pred >= 8 && m.pred < 16) || ((m.op == CMP || m.op == FCMP) && ((m.aux & CMP_UNC) || ((m.aux >> CMP_PAIR_SHIFT) & 7))))
          return;
      }
    u32 pair = 0, nextPair = 0;
    bool advance = true;
    for (u32 q = b; q <= e; q++) {
      for (MInst& m : f.blocks[q].insts) {
        if ((m.flags & MF_DBG) || m.op == OP_TABLE)
          continue;
        if (m.pred == 6 || m.pred == 7)
          m.pred = (u8)((6 + 2 * pair) | (m.pred & 1));
        switch (m.op) {
        case P_CALL:
        case P_CALLR:
        case SYSCALL:
        case FDIVD:
        case FDIVS:
        case FSQRTD:
        case FSQRTS:
        case IDIVS:
        case IDIVU:
        case IREMS:
        case IREMU:
          pair = nextPair = 0;
          advance = true;
          break;
        case CMP:
          if (!m.pred && !(m.aux & CMP_PAR) && advance) {
            pair = nextPair;
            nextPair = (nextPair + 1) % 5;
            advance = false;
          }
          m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | (pair << CMP_PAIR_SHIFT);
          break;
        case FCMP:
          m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | (pair << CMP_PAIR_SHIFT);
          break;
        case BRC:
          if (m.imm == 6 || m.imm == 7)
            m.imm = (6 + 2 * pair) | (m.imm & 1);
          if (isBackTarget(m.sym, q))
            return;
          advance = true;
          break;
        case CLOOP:
          return;
        case SETP:
        case SEL:
          m.aux = (m.aux & ~(7u << CMP_PAIR_SHIFT)) | (pair << CMP_PAIR_SHIFT);
          break;
        default: break;
        }
      }
      advance = true;
    }
  }
  // -O0: no if-conversion, pipelining or scheduling, program order
  void runIa() {
    if (f.level)
      ifConvert();
    fallthrough();
    if (f.level) {
      // replace jumps to a bare return block with the return directly
      auto bareRet = [&](u32 t) -> i32 {
        Vec<MInst>& ti = f.blocks[t].insts;
        i32 ret = -1;
        for (u32 k = 0; k < ti.n; k++) {
          if (ti[k].flags & MF_DBG)
            continue;
          if (ti[k].op != P_RET || ret >= 0)
            return -1;
          ret = (i32)k;
        }
        return ret;
      };
      for (u32 b = 0; b < f.blocks.n; b++) {
        Vec<MInst>& in = f.blocks[b].insts;
        if (in.n && in.back().op == P_J && in.back().sym != b) {
          i32 rk = bareRet(in.back().sym);
          if (rk >= 0) {
            in.back() = f.blocks[in.back().sym].insts[(u32)rk];
            f.blocks[b].succs.clear();
          }
        }
      }
      parallelCompares();
    }
    kernel.resize(f.blocks.n);
    kernel.fill(0);
    if (f.level) {
      liveness(true);
      bool rel = foldLoopLatch();
      if (f.level >= 2 && countStrideLoops())
        rel = true;
      if (rel)
        liveness(true);
      for (u32 b = 0; b < f.blocks.n; b++) {
        predicateSelect(b);
        renameFalse(b);
      }
      pipelineLoops();
    }
    if (f.level >= 2)
      tailDuplicate();
    u32 nb = f.blocks.n;
    Vec<u32> first;
    first.resize(nb + 1);
    Vec<u8> isTable, target;
    isTable.resize(nb);
    target.resize(nb);
    isTable.fill(0);
    target.fill(0);
    for (u32 b = 0; b < nb; b++)
      for (MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        if (m.op == OP_TABLE) {
          isTable[b] = 1;
          target[m.sym] = 1;
        }
        if (m.op == BRC || m.op == P_J || m.op == P_LAB || m.op == CLOOP || m.op == CTOP || m.op == WTOP)
          target[m.sym] = 1;
      }
    // superblocks (Hwu et al., "The superblock", J. Supercomputing 1993):
    // the blocks after one that only its fall-through enters, scheduled
    // with it, its conditional branches side exits (crosses())
    Vec<u32> sbEnd;
    sbEnd.resize(nb);
    for (u32 b = 0; b < nb; b++) {
      u32 e = b;
      if (f.level && !isTable[b] && !kernel[b] && (f.blocks[b].insts.n || f.blocks[b].succs.n)) {
        while (e + 1 < nb && !isTable[e + 1] && !target[e + 1] && !kernel[e + 1] && !endsJump(e))
          e++;
        while (e > b && !f.blocks[e].insts.n && !f.blocks[e].succs.n)
          e--;
      }
      for (u32 q = b; q <= e; q++)
        sbEnd[q] = q;
      sbEnd[b] = e;
      b = e;
    }
    if (f.level) {
      liveness(true);
      bool any = false;
      for (u32 b = 0; b < nb; b++)
        if (!isTable[b] && !kernel[b]) {
          any |= renameSuperblock(b, sbEnd[b]);
          b = sbEnd[b];
        }
      if (any)
        liveness(true);
      for (u32 b = 0; b < nb; b++)
        if (!isTable[b] && !kernel[b]) {
          renamePreds(b, sbEnd[b]);
          b = sbEnd[b];
        }
    }
    for (u32 b = 0; b < nb; b++) {
      first[b] = ins.n;
      curBlock = b;
      for (MInst& m : f.blocks[b].insts)
        if (!(m.flags & MF_DBG) && m.op != OP_TABLE)
          expand(m);
    }
    first[nb] = ins.n;
    where.resize(ins.n);
    lastW.resize(RES_COUNT);
    lastW.fill(-1);
    readers.resize(RES_COUNT);
    Vec<u32> seq, meta, region;
    boff.resize(nb + 1);
    start();
    group.clear();
    groupStore = false;
    groupAny = false;
    for (u32 b = 0; b < nb; b++) {
      if (isTable[b])
        continue;
      if (target[b] && n) {
        close(false);
        start();
      }
      u32 e = sbEnd[b];
      for (u32 q = b; q <= e; q++)
        boff[q] = out.n * 16;
      seq.clear();
      meta.clear();
      region.clear();
      for (u32 k = first[b]; k < first[e + 1]; k++) {
        if (!(ins[k].flags & (SF_CALL | SF_FIRST | SF_BARRIER))) {
          region.push(k);
          continue;
        }
        if (!kernel[b])
          schedule(region, seq, meta);
        else
          for (u32 q : region)
            unscheduled(q, seq, meta);
        unscheduled(k, seq, meta);
        placeSeq(seq, meta);
        seq.clear();
        meta.clear();
        region.clear();
      }
      if (!kernel[b])
        schedule(region, seq, meta);
      else
        for (u32 q : region)
          unscheduled(q, seq, meta);
      placeSeq(seq, meta);
      b = e;
    }
    close(false);
    // blocks that start in an open bundle begin at its offset
    for (u32 b = 0; b < nb; b++)
      if (!isTable[b] && first[b] < first[sbEnd[b] + 1]) {
        // a superblock's head at its first instruction (moved from its blocks)
        u32 lo = ~0u;
        for (u32 k = first[b]; k < first[sbEnd[b] + 1]; k++)
          if (where[k] >> 2 < lo)
            lo = where[k] >> 2;
        boff[b] = lo * 16;
      }
    // jump tables after the code
    u32 pos = out.n * 16;
    for (u32 b = 0; b < nb; b++)
      if (isTable[b]) {
        boff[b] = pos;
        for (MInst& m : f.blocks[b].insts)
          if (m.op == OP_TABLE)
            pos += 4;
      }

    u32 start0 = o.text.n;
    ObjFunc& of = o.funcs[f.index];
    u32 lastLine = 0, lastFile = 0;
    for (u32 bi = 0; bi < out.n; bi++) {
      Bundle& bu = out[bi];
      u32 t = tmplIdx[bi];
      u64 s[SLOTS];
      for (u32 k = 0; k < SLOTS; k++)
        s[k] = slotBits(bu, t, k);
      if (tmpls[t].u[1] == U_L) {
        if (bu.slot[1] >= 0)
          s[1] = ins[(u32)bu.slot[1]].lbits, s[2] = ins[(u32)bu.slot[1]].bits;
        else
          s[1] = 0, s[2] = NOPX;
      }
      for (u32 k = 0; k < SLOTS; k++) {
        if (bu.slot[k] < 0)
          continue;
        Ins& x = ins[(u32)bu.slot[k]];
        u32 here = start0 + 16 * bi;
        if (x.target >= 0) {
          i64 dd = ((i64)boff[(u32)x.target] - (i64)(16 * bi)) / 16;
          if (dd < -(1 << 20) || dd >= (1 << 20))
            fatal("branch out of range in '%s'", S(f.name));
          u32 sk = tmpls[t].u[1] == U_L && k == 1 ? 2 : k;
          s[sk] = disp21(s[sk], dd);
          // .many prefetch hint for larger loop bodies (> 8 bundles)
          if (dd < -8)
            s[sk] |= fld(1, 12, 1);
        }
        if (x.rel >= 0) {
          PendingRel& p = prel[(u32)x.rel];
          i64 add = p.block >= 0 ? (i64)boff[(u32)p.block] : p.block == HERE ? 16 * bi
                                                                             : p.addend;
          o.relocs.push(Reloc{here, (u16)(p.kind | (p.kind == REL_PCREL21B || p.kind == REL_GPREL22 ? k << 4 : 0)), p.skind, p.sym, add});
        }
        if (x.line && (x.line != lastLine || x.file != lastFile)) {
          o.lines.push(LineRow{here + k, x.file, x.line});
          lastLine = x.line;
          lastFile = x.file;
        }
        // at the next slot (addresses: the bundle plus the slot, as the lines)
        if (x.cfi & CFI_DEF)
          of.cfi.push(CfiEvent{here + k + 1, CFI_DEF, 0, x.coff});
        if (x.cfi & CFI_REG)
          of.cfi.push(CfiEvent{here + k + 1, CFI_REG, x.creg, x.coff});
      }
      u64 lo = bu.tmpl | s[0] << 5 | s[1] << 46;
      u64 hi = s[1] >> 18 | s[2] << 23;
      putN(o.text, lo, 8, false);
      putN(o.text, hi, 8, false);
    }
    for (u32 b = 0; b < nb; b++)
      if (isTable[b])
        for (MInst& m : f.blocks[b].insts)
          if (m.op == OP_TABLE)
            putN(o.text, (u32)(boff[m.sym] - boff[m.aux]), 4, false);
    while (o.text.n % 16)
      o.text.push(0);
    for (MSlot& sl : f.slots)
      of.slotFb.push(sl.offset - f.cfaFromSP);
    of.name = f.name;
    of.off = start0;
    of.size = o.text.n - start0;
    of.emitted = true;
    of.line = f.line;
    of.file = f.file;
  }
};

}  // namespace

void IA64::emit(MFunc& f, Obj& o) {
  while (o.text.n % 16)
    o.text.push(0);
  IaEmitter e(f, o, *this);
  e.runIa();
}

static void bundle(Vec<u8>& t, u8 tmpl, u64 s0, u64 s1, u64 s2) {
  putN(t, tmpl | s0 << 5 | s1 << 46, 8, false);
  putN(t, s1 >> 18 | s2 << 23, 8, false);
}

// a frame with main's output registers, the call, exit with its result;
// argc at sp + 16 (above the scratch area), argv after it: r33 = sp + 16
// read before sp's update in the same group, ld8 r32 = [r33], 8 with the call
void IA64::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  while (o.text.n % 16)
    o.text.push(0);
  o.startOff = o.text.n;
  if (args)
    bundle(o.text, 0x01, allocOp(R2, 2, 0), adds(33, 16, SP), adds(SP, -16, SP));
  else
    bundle(o.text, 0x01, allocOp(R2, 1, 0), adds(SP, -16, SP), NOP[U_I]);
  // gp for gp-relative globals and pic: movl gp = __gp (or start of text)
  {
    u64 x, l;
    movl(x, l, GP, 0);
    o.relocs.push(Reloc{o.text.n, REL_IMM64, RS_LAYOUT, LS_GP, 0});
    bundle(o.text, 0x05, NOP[U_M], l, x);
  }
  o.relocs.push(Reloc{o.text.n, REL_PCREL21B | 2 << 4, RS_FUNC, mainIdx, 0});
  bundle(o.text, 0x11, args ? inc9(opc(5) | fld(3, 30, 6) | fld(32, 6, 7) | fld(33, 20, 7), 8, false) : NOP[U_M], NOP[U_I], brCall(0));
  bundle(o.text, 0x01, mainTy != IT_VOID ? adds(32, 0, R8) : addl(32, 0), addl(R15, 1025), NOP[U_I]);
  bundle(o.text, 0x01, breakM(0x100000), NOP[U_I], NOP[U_I]);
  o.startSize = o.text.n - o.startOff;
}

// a slot of the bundle at p: bits 5-45, 46-86, 87-127
static u64 getSlot(const u8* p, u32 k) {
  u64 lo = getN(p, 8, false), hi = getN(p + 8, 8, false);
  u64 m = (1ull << 41) - 1;
  if (k == 0)
    return lo >> 5 & m;
  if (k == 1)
    return (lo >> 46 | hi << 18) & m;
  return hi >> 23 & m;
}
static void setSlot(u8* p, u32 k, u64 v) {
  u64 lo = getN(p, 8, false), hi = getN(p + 8, 8, false);
  u64 m = (1ull << 41) - 1;
  v &= m;
  if (k == 0)
    lo = (lo & ~(m << 5)) | v << 5;
  else if (k == 1) {
    lo = (lo & ((1ull << 46) - 1)) | v << 46;
    hi = (hi & ~((1ull << 23) - 1)) | v >> 18;
  } else
    hi = (hi & ((1ull << 23) - 1)) | v << 23;
  setN(p, lo, 8, false);
  setN(p + 8, hi, 8, false);
}

void IA64::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u8* p = &o.text[r.off];
  if ((r.kind & 15) == REL_IMM64 || (r.kind & 15) == REL_GPREL64) {
    u64 x, l;
    u32 d = (u32)(getSlot(p, 2) >> 6) & 127;
    movl(x, l, d, (r.kind & 15) == REL_GPREL64 ? S - (P - r.off) : S);
    setSlot(p, 1, l);
    setSlot(p, 2, x | (getSlot(p, 2) & 63));
    return;
  }
  if ((r.kind & 15) == REL_GPREL22) {
    u32 k = r.kind >> 4;
    i64 diff = (i64)(S - (P - r.off));
    if (!fits22(diff))
      fatal("gprel22 relocation out of range");
    u64 s = getSlot(p, k);
    setSlot(p, k, addl((u32)(s >> 6) & 127, diff, (u32)(s >> 20) & 3) | (s & 63));
    return;
  }
  u32 k = r.kind >> 4;
  i64 d = ((i64)S - (i64)P) / 16;
  if (d < -(1 << 20) || d >= (1 << 20))
    fatal("call relocation out of range");
  setSlot(p, k, disp21(getSlot(p, k), d));
}

// at the bundle plus the slot: movl in slot 1, the long immediate or the
// function's descriptor (R_IA64_IMM64, R_IA64_FPTR64I), calls
// R_IA64_PCREL21B
void IA64::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if ((r.kind & 15) == REL_IMM64) {
    out.push(ElfReloc{r.off + 1, r.skind == RS_FDESC ? 0x43u : 0x23u, 0, false});
    return;
  }
  if ((r.kind & 15) == REL_GPREL64) {
    out.push(ElfReloc{r.off + 1, 0x2b, 0, false});
    return;
  }
  if ((r.kind & 15) == REL_GPREL22) {
    out.push(ElfReloc{r.off + (r.kind >> 4), 0x2a, 0, false});
    return;
  }
  out.push(ElfReloc{r.off + (r.kind >> 4), 0x49, 0, false});
}

const char* IA64::opName(u16 op) { return names[op]; }

const char* IA64::regName(u32 r, char* buf) {
  if (r >= F0 && r < F0 + 128)
    snprintf(buf, REG_NAME_SIZE, "f%u", r - F0);
  else if (r >= OUT0 && r < F0)
    snprintf(buf, REG_NAME_SIZE, "out%u", r - OUT0);
  else if (r >= LOC0 && r < OUT0)
    snprintf(buf, REG_NAME_SIZE, "loc%u", r - LOC0);
  else if (r >= IN0 && r < LOC0)
    snprintf(buf, REG_NAME_SIZE, "in%u", r - IN0);
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "r%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 IA64::symKind(u16 op) {
  if (op == P_J || op == BRC || op == P_LAB || op == CLOOP || op == CTOP || op == WTOP)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace ia64

Target* targetIA64() { return new ia64::IA64(); }
