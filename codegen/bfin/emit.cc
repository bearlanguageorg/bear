// rivr - Analog Devices Blackfin frame layout, branch relaxation and encoding
// (after the Analog Devices Blackfin Processor Programming Reference)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bfin.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace bfin {

static const char* names[] = {
    "add",
    "sub",
    "and",
    "or",
    "xor",
    "padd",
    "padd1",
    "padd2",
    "addi",
    "mul",
    "mul16",
    "mulhu",
    "mac",
    "shl",
    "shrl",
    "shra",
    "shli",
    "shrli",
    "shrai",
    "psub",
    "neg",
    "not",
    "sextb",
    "zextb",
    "sextw",
    "zextw",
    "signbits",
    "li",
    "la",
    "laf",
    "lab",
    "lea",
    "cmp",
    "cmpi",
    "cc2d",
    "ccnot",
    "ccmv",
    "brcc",
    "jmpx",
    "call",
    "callr",
    "excpt",
    "lc0.set",
    "lc0.br",
    "ld8u",
    "ld8s",
    "ld16u",
    "ld16s",
    "ld32",
    "st8",
    "st16",
    "st32",
    "push",
    "pop",
    "pushm",
    "popm",
    "link",
    "unlink",
    "spadd",
    "vadd16",
    "vsub16",
    "vmin16",
    "vmax16",
    "vabs16",
    "vpackll",
    "mv",
    "j",
    "rts",
    "entry",
    "cfi",
    "nop",
};
static_assert(countof(names) == OP_COUNT, "bfin op names");

static bool fits7(i64 v) { return v >= -64 && v <= 63; }
static bool fits16(i64 v) { return v >= -32768 && v <= 32767; }
// SP += imm in one or two imm7 additions
static bool spShort(i64 v) { return fits7(v) || (fits7(v / 2) && fits7(v - v / 2)); }
// the access size field of a load or store: 0 for 32, 1 for 16, 2 for 8 bits
static u32 accSize(u16 op) {
  if (op == LD32 || op == ST32)
    return 0;
  return op == LD16U || op == LD16S || op == ST16 ? 1 : 2;
}
// a displacement of the 32-bit form: 16 bits signed, in units of the access size
static bool idxFits(u32 sz, i64 off) { return !(off & ((1 << (2 - sz)) - 1)) && fits16(off >> (2 - sz)); }
// an instruction is at most li(P5), an addition and a move or access
constexpr u32 MAX_INST_BYTES = 12;
// LSETUP (4 bytes) reaches its loop's last instruction by an unsigned 10-bit
// offset in half words, the first by a 4-bit one
constexpr u32 LSETUP_REACH = 2046, LSETUP_START = 30, LSETUP_BYTES = 4;

BFIN::BFIN() {
  name = "bfin";
  dwarfSP = SP;
  dwarfRA = DWARF_RETS;
  cfaEntry = 0;
  raOnStack = false;
  bigEndian = false;
  is64 = false;
  elfMachine = 106;  // EM_BLACKFIN
  pageSize = 4096;
  baseAddr = 0x10000;
  elfAbs32 = elfAbsWord = ELF_BYTE4_DATA;
  cc = CC_BFIN;
  // GCC's callers and callees leave narrow arguments and results unextended
  abiExt = ABI_EXT_NONE;
  maxAlign = 4;     // gcc's: doubles and long longs are 4-byte aligned
  symPrefix = "_";  // gcc's user label prefix: main is _main, the entry __start
  softFloat = true;
  // 32-bit multiply, conditional move (Select), hardware counted loop (LSETUP),
  // leading zeros (SIGNBITS), 2x16-bit DSP SIMD in R0-R7. No hardware divider
  // or FPU.
  features = FT_MUL | FT_SELECT | FT_CLOOP | FT_VEC | FT_CLZ;
  cloop = CL_NOCALL | CL_DEC | CL_LATCH;
  // correct code for every silicon revision of the anomaly lists
  baseExts = "wa245,wa371,wa426,wa506";
  vec.bytes = 4;
  vec.align = 4;
  vec.regs = 4;
  vec.caps[IT_V16 - IT_V8] = VC_ADD | VC_LOGIC | VC_ABS | VC_SMIN;
  // [Preg++]: loads and stores of 1, 2 and 4 bytes step by their size
  addr.post = 0x77;

  for (u32 r = 0; r < NFILE; r++) {
    ri.cls[R0 + r] = RC_INT;
    ri.cls[P0 + r] = RC_ADDR;
    if (r < 6) {
      ri.order[RC_INT].push(R0 + r);
      ri.allocatable.set(R0 + r);
    }
    if (r < 4) {
      ri.order[RC_ADDR].push(P0 + r);
      ri.allocatable.set(P0 + r);
    }
    if (r < 4)
      ri.callerSaved.set(R0 + r);
    else
      ri.calleeSaved.set(R0 + r);
    if (r < 3)
      ri.callerSaved.set(P0 + r);
    else if (r < 6)
      ri.calleeSaved.set(P0 + r);
  }
  ri.scratch[RC_INT][0] = R6;
  ri.scratch[RC_INT][1] = R7;
  ri.scratch[RC_ADDR][0] = P4;
  ri.scratch[RC_ADDR][1] = P5;
  // P5 stays reserved: the encoder builds offsets out of reach in it
  ri.scratchFree[RC_INT] = 3;
  ri.scratchFree[RC_ADDR] = 1;
}

bool BFIN::enableExt(std::string_view name) {
  static const struct {
    const char* name;
    u32 bit;
  } exts[] = {{"wa245", WA_245}, {"wa371", WA_371}, {"wa426", WA_426}, {"wa506", WA_506}};
  for (auto& e : exts)
    if (name == e.name) {
      ext |= e.bit;
      return true;
    }
  return false;
}

u32 BFIN::constCost(i64 v) const {
  i32 x = (i32)v;
  if (fits7(x) || fits16(x) || (u32)x <= 65535)
    return 1;
  return 2;
}

u32 BFIN::immCost(::Op op, i64 v) const {
  i32 x = (i32)v;
  if (op == ::Op::Add && fits7(x))
    return 0;
  return constCost(v);
}

void BFIN::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  static constexpr u8 regs[] = {R0, R1, R2, P0}, rets[] = {R0, R1, R2};
  static constexpr CallOps co = {P_ENTRY, CALL, CALLR, 0xffff, P_RET, countof(regs), regs, 0x7u, countof(rets), rets};
  if (stdOperands(m, co, uses, defs, clobber))
    return;
  if (m.op == EXCPT) {
    uses.push(P0);
    for (u32 k = 0; k < m.aux && k < 6; k++)
      uses.push(sysRegs[k]);
    defs.push(R0);
  }
}

bool BFIN::addImm(const MInst& m, u32& r, i64& k) {
  if (m.op != ADDI)
    return false;
  r = m.r[0];
  k = m.imm;
  return true;
}

bool BFIN::dispFits(const MInst& m, i64 d) {
  return (m.op >= LD8U && m.op <= ST32) && !m.aux && fits16(d);
}

MInst BFIN::spillLoad(u32 reg, u32 slot, u8) {
  MInst m;
  m.op = LD32;
  m.nd = 1;
  m.nu = 1;
  m.r[0] = reg;
  m.r[1] = SP;
  m.sym = slot;
  m.flags = MF_FRAME;
  return m;
}

MInst BFIN::spillStore(u32 reg, u32 slot, u8) {
  MInst m;
  m.op = ST32;
  m.nd = 0;
  m.nu = 2;
  m.r[0] = SP;
  m.r[1] = reg;
  m.sym = slot;
  m.flags = MF_FRAME;
  return m;
}

bool BFIN::reloadCopy(u32 d, u32 s, MInst& m) {
  m = mMV(d, s);
  return true;
}

bool BFIN::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

bool BFIN::remat(const MInst& m) {
  return m.op == LI || m.op == LA || m.op == LAF || m.op == LEA;
}

u32 BFIN::rematCost(const MInst& m) {
  if (m.op == LI)
    return constCost(m.imm);
  return 2;
}

void BFIN::finalize(MFunc& f) {
  if (f.hasCalls && f.outArgs < 12)
    f.outArgs = 12;

  i64 localOff = alignUp((i64)f.outArgs, 4);
  for (MSlot& s : f.slots) {
    u32 a = s.align ? s.align : 4;
    if (a > 4)
      a = 4;
    localOff = alignUp(localOff, (i64)a);
    s.offset = localOff;
    localOff += s.size;
  }
  i64 localSize = alignUp(localOff, 4);

  // every register of the code is used (the spill scratch too), and what the
  // encoder takes: R7 for a counted loop without LSETUP, P5 for a frame or a
  // displacement out of an instruction's reach (incoming arguments by the
  // largest frame, every register saved)
  i64 maxSave = (i64)(R7 - R4 + 1 + P5 - P3 + 1 + 1) * 4;
  bool p5 = !spShort(localSize) || !spShort(-localSize);
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG)
        continue;
      for (u32 k = 0; k < (u32)m.nd + m.nu; k++)
        if (m.r[k] <= FP)
          f.usedRegs.set(m.r[k]);
      if (m.op == LC0_BR) {
        f.usedRegs.set(R7);
        p5 |= !idxFits(0, localSize + maxSave + 4);  // its count and R7 in the home area
      }
      i64 off = m.imm + (m.flags & MF_FRAME ? f.slots[m.sym].offset : m.flags & MF_INARG ? localSize + maxSave
                                                                                         : 0);
      if (m.op >= LD8U && m.op <= ST32)
        p5 |= !idxFits(accSize(m.op), off);
      else if (m.op == LEA)
        p5 |= isR(m.r[0]) && !fits7(off);
      else if (m.op == SPADD)
        p5 |= !spShort(off);
    }
  if (p5)
    f.usedRegs.set(P5);

  Vec<u32> saved;
  for (u32 r = R4; r <= R7; r++)
    if (f.usedRegs.has(r))
      saved.push(r);
  for (u32 r = P3; r <= P5; r++)
    if (f.usedRegs.has(r))
      saved.push(r);

  i64 saveBytes = (i64)(saved.n + (f.hasCalls ? 1 : 0)) * 4;
  i64 frameSize = saveBytes + localSize;
  f.frameSize = frameSize;
  f.cfaFromSP = frameSize;

  // Resolve MF_FRAME and MF_INARG offsets
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_FRAME) {
        m.imm += f.slots[m.sym].offset;
        m.flags &= ~MF_FRAME;
      } else if (m.flags & MF_INARG) {
        m.imm += frameSize;
        m.flags &= ~MF_INARG;
      }
    }

  auto emitPrologue = [&](Vec<MInst>& out) {
    i64 cfa = 0;
    if (f.hasCalls) {
      MInst p = mP(PUSH);
      p.aux = 0x27;  // RETS (grp=4, reg=7)
      cfa += 4;
      out.push(cfiDef(p, cfa));
      out.push(cfiSave(mP(P_CFI), DWARF_RETS, -cfa));
    }
    for (u32 r : saved) {
      MInst p = mP(PUSH);
      p.aux = (isP(r) ? 8u : 0u) | (r & 7u);
      cfa += 4;
      out.push(cfiDef(p, cfa));
      out.push(cfiSave(mP(P_CFI), r, -cfa));
    }
    if (localSize > 0) {
      MInst a = mP(SPADD);
      a.imm = -localSize;
      cfa += localSize;
      a = cfiDef(a, cfa);
      out.push(a);
    }
  };

  auto emitEpilogue = [&](Vec<MInst>& out, MInst ret) {
    i64 cfa = frameSize;
    if (localSize > 0) {
      MInst a = mP(SPADD);
      a.imm = localSize;
      cfa -= localSize;
      a = cfiDef(a, cfa);
      out.push(a);
    }
    for (i32 k = (i32)saved.n - 1; k >= 0; k--) {
      u32 r = saved[k];
      MInst p = mP(POP);
      p.aux = (isP(r) ? 8u : 0u) | (r & 7u);
      cfa -= 4;
      p = cfiDef(p, cfa);
      p = cfiRestore(p, r);
      out.push(p);
    }
    if (f.hasCalls) {
      MInst p = mP(POP);
      p.aux = 0x27;  // RETS
      cfa -= 4;
      p = cfiDef(p, cfa);
      p = cfiRestore(p, DWARF_RETS);
      out.push(p);
    }
    out.push(ret);
  };

  // Insert prologue at entry and epilogue before every P_RET
  Vec<MInst> pro;
  emitPrologue(pro);
  if (pro.n && f.blocks.n) {
    Vec<MInst> nb;
    for (MInst& m : pro)
      nb.push(m);
    for (MInst& m : f.blocks[0].insts)
      nb.push(m);
    f.blocks[0].insts.clear();
    for (MInst& m : nb)
      f.blocks[0].insts.push(m);
  }
  for (MBlock& b : f.blocks) {
    bool hasRet = false;
    for (MInst& m : b.insts)
      if (m.op == P_RET)
        hasRet = true;
    if (!hasRet)
      continue;
    Vec<MInst> nb;
    for (MInst& m : b.insts) {
      if (m.op == P_RET) {
        if (frameSize > 0) {
          MInst rem = mP(P_CFI);
          rem.cfi = CFI_REMEMBER;
          nb.push(rem);
        }
        emitEpilogue(nb, m);
        if (frameSize > 0) {
          MInst res = mP(P_CFI);
          res.cfi = CFI_RESTATE;
          nb.push(res);
        }
      } else {
        nb.push(m);
      }
    }
    b.insts.clear();
    for (MInst& m : nb)
      b.insts.push(m);
  }
}

struct BfinEmit : Emitter {
  Vec<u32> loopEndBlock;  // for LC0_SET with aux=1: block containing matching LC0_BR

  BFIN& T;

  BfinEmit(BFIN& t, MFunc& fn, Obj& ob) : Emitter(fn, ob, false), T(t) {}

  // the instructions m is at least: none for markers, a copy to itself and a
  // hardware loop's end
  static u32 slots(const MInst& m) {
    return !((m.flags & MF_DBG) || m.op == OP_DBG || m.op == OP_TABLE || m.op == P_CFI || m.op == P_ENTRY ||
             (m.op == P_MV && m.r[0] == m.r[1]) || (m.op == LC0_BR && m.aux == 1));
  }
  // a load of an address that may be no memory on the path not taken (the
  // stack always is)
  static bool wildLoad(const MInst& m) { return m.op >= LD8U && m.op <= LD32 && m.r[1] != SP && m.r[1] != FP; }
  // in imm of a conditional branch: predicted taken (bp) costs 4 cycles taken
  // and 8 not, predicted not taken 8 and 0 (Programming Reference, page 4-21):
  // bp pays above a taken probability of 2/3; UNLIKELY below 1/3, where it
  // pays on the far form's branch around the jump
  static constexpr i64 BP = 2, UNLIKELY = 4;
  static bool condBr(const MInst& m) { return m.op == BRCC || (m.op == LC0_BR && m.aux != 1); }
  static MInst nop(const MInst& at) {
    MInst n = mP(P_NOP);
    n.line = at.line;
    n.file = at.file;
    n.site = at.site;
    return n;
  }

  // Anomalies 05000245 and 05000426: the three instructions after a
  // conditional branch predicted not taken run speculatively as far as issuing
  // a load, the two after it as far as fetching an indirect target. The nops
  // the code from block b, index i needs before it, its first instruction in
  // slot k; an unconditional transfer ends the shadow (its target follows 4
  // cycles later, Programming Reference 4-21), a hardware loop's end continues
  // at its top as well.
  static constexpr u32 LOAD_SHADOW = 3, IND_SHADOW = 2;
  // the first instruction from block b on
  const MInst* first(u32 b) {
    for (; b < f.blocks.n; b++)
      for (const MInst& x : f.blocks[b].insts)
        if (slots(x))
          return &x;
    return nullptr;
  }
  u32 shadow(u32 b, u32 i, u32 k, u32 depth = 0) {
    u32 need = 0;
    auto atLeast = [&](u32 n) { need = n > need ? n : need; };
    for (; b < f.blocks.n; b++, i = 0)
      for (; i < f.blocks[b].insts.n; i++) {
        const MInst& x = f.blocks[b].insts[i];
        if (k >= LOAD_SHADOW)
          return need;
        if (x.op == LC0_BR && x.aux == 1 && depth < LOAD_SHADOW)
          atLeast(shadow(x.sym, 0, k, depth + 1));
        if (!slots(x))
          continue;
        if ((T.ext & WA_245) && wildLoad(x))
          atLeast(LOAD_SHADOW - k);
        bool ind = x.op == JMPX || x.op == CALLR;
        if ((T.ext & WA_426) && ind && k < IND_SHADOW)
          atLeast(IND_SHADOW - k);
        if (ind || x.op == P_J || x.op == CALL || x.op == P_RET || x.op == EXCPT || x.op == LC0_BR)
          return need;
        k++;
      }
    return need;
  }

  void anomalies() {
    u32 nb = f.blocks.n;
    // predicted taken, a branch's target's first instruction is the one that
    // runs speculatively
    Vec<u8> top;
    top.resize(nb);
    top.fill(0);
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts)
        if (condBr(m) && (m.imm & BP) && shadow(m.sym, 0, LOAD_SHADOW - 1))
          top[m.sym] = 1;
    for (u32 b = 0; b < nb; b++) {
      if (!top[b])
        continue;
      Vec<MInst>& in = f.blocks[b].insts;
      u32 at = 0;
      while (at < in.n && !slots(in[at]))
        at++;
      MInst n = nop(at < in.n ? in[at] : MInst());
      in.push(n);
      for (u32 k = in.n - 1; k > at; k--)
        in[k] = in[k - 1];
      in[at] = n;
    }
    for (u32 b = 0; b < nb; b++) {
      Vec<MInst>& in = f.blocks[b].insts;
      Vec<MInst> out;
      out.reserve(in.n);
      for (u32 i = 0; i < in.n; i++) {
        out.push(in[i]);
        if (condBr(in[i]) && !(in[i].imm & BP))
          for (u32 n = shadow(b, i + 1, 0); n; n--)
            out.push(nop(in[i]));
      }
      in = std::move(out);
    }
  }

  // Anomaly 05000371: an RTS within four cycles of the subroutine's start may
  // return to a wrong address. Every path to an RTS runs the entry block up to
  // its first branch and the RTS's block before it.
  static constexpr u32 RTS_MIN = 4;
  void quickReturns() {
    u32 entry = 0;
    for (const MInst& x : f.blocks[0].insts) {
      if (x.op == P_RET || x.op == P_J || x.op == JMPX || x.op == BRCC || x.op == LC0_BR)
        break;
      entry += slots(x);
    }
    for (u32 b = 0; b < f.blocks.n; b++) {
      Vec<MInst>& in = f.blocks[b].insts;
      Vec<MInst> out;
      out.reserve(in.n);
      u32 n = b ? entry : 0;
      for (const MInst& x : in) {
        if (x.op == P_RET)
          for (; n < RTS_MIN; n++)
            out.push(nop(x));
        out.push(x);
        n += slots(x);
      }
      in = std::move(out);
    }
  }

  u32 funcAlign() override { return 4; }
  u32 codeAlign() override { return 2; }
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 2)
      b16(0x0000);
  }

  u32 lastInstOff = 0;
  void e16(u16 w) {
    lastInstOff = buf->n;
    b16(w);
  }
  void e32(u16 hw1, u16 hw0) {
    lastInstOff = buf->n;
    b16(hw1);
    b16(hw0);
  }

  void regmv(u32 gd, u32 d, u32 gs, u32 s) {
    e16((u16)(0x3000 | (gd << 9) | (gs << 6) | ((d & 7) << 3) | (s & 7)));
  }

  void li(u32 r, i32 v) {
    u32 grp = isP(r) ? 1 : 0, rn = r & 7;
    if (fits7(v)) {
      e16((u16)((grp ? 0x6800 : 0x6000) | ((v & 0x7F) << 3) | rn));
    } else if (fits16(v)) {
      e32((u16)(0xE120 | (grp << 3) | rn), (u16)v);  // reg = imm16 (X)
    } else if ((u32)v <= 65535) {
      e32((u16)(0xE180 | (grp << 3) | rn), (u16)v);  // reg = uimm16 (Z)
    } else {
      e32((u16)(0xE100 | (grp << 3) | rn), (u16)(v & 0xFFFF));
      e32((u16)(0xE140 | (grp << 3) | rn), (u16)((u32)v >> 16));  // reg.H
    }
  }

  void spAdd(i32 imm) {
    if (imm == 0)
      return;
    if (fits7(imm)) {
      e16((u16)(0x6C00 | ((imm & 0x7F) << 3) | (SP & 7)));
    } else if (spShort(imm)) {
      i32 a = imm / 2, b = imm - a;
      e16((u16)(0x6C00 | ((a & 0x7F) << 3) | (SP & 7)));
      e16((u16)(0x6C00 | ((b & 0x7F) << 3) | (SP & 7)));
    } else {
      li(P5, imm);
      // SP = SP + P5 (COMP3op PADD: dst=7, src1=5, src0=7)
      e16((u16)(0x5000 | (5 << 9) | ((SP & 7) << 6) | ((P5 & 7) << 3) | (SP & 7)));
    }
  }

  void loadStore(bool store, u32 sz, u32 Z, u32 base, u32 val, i64 off, bool post = false) {
    u32 W = store ? 1 : 0;
    // [Preg]: size, W, the indirect mode (2; 0 is [Preg++]), Z
    auto ind = [&](u32 p) {
      e16((u16)((post ? 0x9000 : 0x9100) | (sz << 10) | (W << 9) | (Z << 6) | ((p & 7) << 3) | (val & 7)));
    };
    if (off == 0) {
      ind(base);
      return;
    }
    if (sz == 0 && off > 0 && off <= 60 && (off & 3) == 0) {
      u32 op = Z ? 3 : 0;
      u32 u4 = (u32)(off >> 2) & 15;
      e16((u16)(0xA000 | (W << 12) | (op << 10) | (u4 << 6) | ((base & 7) << 3) | (val & 7)));
      return;
    }
    if (sz == 1 && off > 0 && off <= 30 && (off & 1) == 0) {
      u32 op = store ? 1 : (Z ? 2 : 1);
      u32 u4 = (u32)(off >> 1) & 15;
      e16((u16)(0xA000 | (W << 12) | (op << 10) | (u4 << 6) | ((base & 7) << 3) | (val & 7)));
      return;
    }
    if (idxFits(sz, off)) {
      e32((u16)(0xE400 | (W << 9) | (Z << 8) | (sz << 6) | ((base & 7) << 3) | (val & 7)), (u16)(off >> (2 - sz)));
      return;
    }
    // out of reach or not a multiple of the size: P5 = off; P5 = base + P5; access [P5]
    li(P5, (i32)off);
    e16((u16)(0x5000 | (5 << 9) | ((P5 & 7) << 6) | ((P5 & 7) << 3) | (base & 7)));
    ind(P5);
  }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BRCC || m.op == LC0_BR; }
  bool invertible(const MInst& m) override { return m.op == BRCC; }
  void invert(MInst& m) override {
    m.imm ^= 1;
    m.aux = m.aux ? 1002 - m.aux : 0;
  }

  // what emit writes, aside: its bytes
  template <class F>
  u32 aside(F emit) {
    Vec<u8> code;
    Vec<Reloc> relocs;
    Vec<u8>* b0 = buf;
    Vec<Reloc>* r0 = rel;
    buf = &code;
    rel = &relocs;
    emit();
    buf = b0;
    rel = r0;
    return code.n;
  }
  u32 bytesOf(const MInst& m) {
    return aside([&] { encode(m, 0, 0); });
  }

  // A counted loop without LSETUP counts in the first word of the incoming
  // arguments' home area, which no code of rivr's uses: a write of LC0 takes a
  // ten-cycle replay (Programming Reference 4-30) and must not be interrupted
  // (anomaly 05000312). R7 = count; R7 += -1; count = R7; CC = R7 == 0, R7
  // kept in the area's second word where the code uses it
  u32 countBytes = 0;
  bool keepR7 = false;
  void countDown() {
    if (keepR7)
      loadStore(true, 0, 0, SP, R7, f.frameSize + 4);
    loadStore(false, 0, 0, SP, R7, f.frameSize);
    e16((u16)(0x6400 | ((-1 & 0x7F) << 3) | (R7 & 7)));
    loadStore(true, 0, 0, SP, R7, f.frameSize);
    e16((u16)(0x0C00 | (R7 & 7)));
    if (keepR7)
      loadStore(false, 0, 0, SP, R7, f.frameSize + 4);
  }

  // Detect simple contiguous counted loops eligible for zero-overhead LSETUP
  void prepare() override {
    // Rd = Rs; Rd <<= n in one instruction and cycle: Rd = Rs << n
    for (MBlock& mb : f.blocks)
      for (u32 i = 0; i < mb.insts.n; i++) {
        MInst& mv = mb.insts[i];
        for (u32 k = 0; k < (u32)mv.nd + mv.nu && !(mv.flags & MF_DBG); k++)
          keepR7 |= mv.r[k] == R7;
        u32 j = i + 1;
        while (j < mb.insts.n && !slots(mb.insts[j]))
          j++;
        if (mv.op != P_MV || mv.r[0] > R7 || mv.r[1] > R7 || j == mb.insts.n)
          continue;
        MInst& sh = mb.insts[j];
        if ((sh.op == SHLI || sh.op == SHRLI || sh.op == SHRAI) && sh.r[0] == mv.r[0] && sh.r[1] == mv.r[0]) {
          sh.r[1] = mv.r[1];
          mv.r[1] = mv.r[0];
        }
      }
    countBytes = aside([&] { countDown(); });
    loopEndBlock.resize(f.blocks.n);
    loopEndBlock.fill(~0u);
    Vec<u32> apart;  // the latch blocks of loops with a conditional jump to their last instruction
    for (u32 b = 0; b + 1 < f.blocks.n; b++) {
      MBlock& mb = f.blocks[b];
      if (!mb.insts.n)
        continue;
      // LSETUP stands before the loop: the block's LC0_SET moves to its end over
      // straight-line code that leaves the count's register, or stays with that
      // code in the start offset's reach (the first loopback 4 cycles later,
      // Programming Reference 4-25)
      i32 lastIdx = (i32)mb.insts.n - 1;
      while (lastIdx >= 0 && mb.insts[lastIdx].op != LC0_SET)
        lastIdx--;
      if (lastIdx < 0)
        continue;
      MInst set = mb.insts[lastIdx];
      bool straight = true, movable = true;
      u32 gap = 0;
      for (u32 k = (u32)lastIdx + 1; k < mb.insts.n; k++) {
        const MInst& x = mb.insts[k];
        if (!slots(x))
          continue;
        straight &= x.op != CALL && x.op != CALLR && x.op != EXCPT && x.op != P_J && x.op != BRCC && x.op != JMPX &&
                    x.op != P_RET && x.op != LC0_BR && x.op != LAB;
        for (u32 d = 0; d < x.nd; d++)
          movable &= x.r[d] != set.r[0];
        if (straight)
          gap += bytesOf(x);
      }
      if (!straight || (!movable && gap > LSETUP_START - LSETUP_BYTES))
        continue;
      if (movable) {
        for (u32 k = (u32)lastIdx; k + 1 < mb.insts.n; k++)
          mb.insts[k] = mb.insts[k + 1];
        lastIdx = (i32)mb.insts.n - 1;
        mb.insts[lastIdx] = set;
      }
      // Search for matching LC0_BR targeting block b+1
      u32 top = b + 1;
      i32 brBlk = -1, brIdx = -1;
      u32 estInsts = 0;
      bool ok = true;
      for (u32 k = top; k < f.blocks.n; k++) {
        for (u32 j = 0; j < f.blocks[k].insts.n; j++) {
          MInst& x = f.blocks[k].insts[j];
          if (x.op == OP_DBG || x.op == P_CFI)
            continue;
          if (x.op == LC0_BR && x.sym == top) {
            if (brBlk >= 0) {
              ok = false;
              break;
            }
            // Must end block k (the loop leaves to k+1) but for a jump
            bool tail = true;
            for (u32 t = j + 1; t < f.blocks[k].insts.n; t++)
              if (f.blocks[k].insts[t].op != OP_DBG && f.blocks[k].insts[t].op != P_CFI && f.blocks[k].insts[t].op != P_J)
                tail = false;
            if (!tail) {
              ok = false;
              break;
            }
            brBlk = (i32)k;
            brIdx = (i32)j;
            break;
          }
          if (x.op == LC0_SET || x.op == LC0_BR || x.op == CALL || x.op == CALLR || x.op == EXCPT || x.op == OP_TABLE || x.op == OP_ASM) {
            ok = false;
            break;
          }
          estInsts += 1 + (x.op == MULHU) + ((T.ext & WA_245) && wildLoad(x));  // a nop before it
        }
        if (!ok || brBlk >= 0)
          break;
      }
      // Need at least 1 real instruction in the loop body, and its last one
      // (with a nop after a branch) in LSETUP's reach whatever the encodings
      if (!ok || brBlk < 0 || estInsts == 0 || (estInsts + 1) * MAX_INST_BYTES > LSETUP_REACH - LSETUP_START)
        continue;
      // the loop's only latch (a second one, of a duplicated tail, would count
      // by itself); entered: a branch reaches it past the last instruction
      bool latchOnly = true;
      for (i32 j = 0; j < brIdx; j++)
        latchOnly &= f.blocks[brBlk].insts[j].op == OP_DBG || f.blocks[brBlk].insts[j].op == P_CFI;
      u32 latches = 0;
      bool entered = false, enteredCond = false;
      for (MBlock& ob : f.blocks)
        for (MInst& x : ob.insts) {
          latches += x.op == LC0_BR && x.sym == top;
          enteredCond |= latchOnly && x.op == BRCC && x.sym == (u32)brBlk;
          entered |= latchOnly && (x.op == JMPX || (x.op == P_J && x.sym == (u32)brBlk));
        }
      entered |= enteredCond;
      if (latches != 1)
        continue;
      // Find last real instruction before LC0_BR in [top..brBlk]
      MInst* lastBody = nullptr;
      for (i32 k = brBlk; k >= (i32)top && !lastBody; k--) {
        i32 end = k == brBlk ? brIdx - 1 : (i32)f.blocks[k].insts.n - 1;
        for (i32 j = end; j >= 0; j--) {
          MInst& x = f.blocks[k].insts[j];
          if (x.op != OP_DBG && x.op != P_CFI) {
            lastBody = &x;
            break;
          }
        }
      }
      if (!lastBody)
        continue;
      bool toLast = enteredCond;
      for (MBlock& ob : f.blocks)
        for (MInst& x : ob.insts)
          toLast |= x.op == BRCC && first(x.sym) == lastBody;
      if (toLast && (T.ext & WA_506))
        apart.push((u32)brBlk);
      // the loop ends where its last instruction falls through: after a branch,
      // and where branches reach the latch, that is a nop
      if (entered || lastBody->op == P_J || lastBody->op == BRCC || lastBody->op == JMPX || lastBody->op == P_RET) {
        MInst pad = nop(f.blocks[brBlk].insts[brIdx]);
        f.blocks[brBlk].insts.insert((u32)brIdx++, pad);
      }
      mb.insts[lastIdx].aux = 1;
      mb.insts[lastIdx].sym = (u32)brBlk;
      mb.insts[lastIdx].imm = top;
      f.blocks[brBlk].insts[brIdx].aux = 1;
      loopEndBlock[b] = (u32)brBlk;
    }
    for (u32 b = 0; b < f.blocks.n; b++)
      for (MInst& m : f.blocks[b].insts)
        if (condBr(m)) {
          // the IR's estimate (aux: permille + 1), else a backward branch
          // closes a loop (Ball and Larus's loop branch heuristic, 88%)
          u32 p = m.sym <= b ? 880 : 500;
          if (m.op == BRCC && m.aux)
            p = m.aux - 1;
          m.imm |= 3 * p > 2000 ? BP : 0;
          m.imm |= 3 * p < 1000 ? UNLIKELY : 0;
        }
    if (T.ext & (WA_245 | WA_426))
      anomalies();
    // anomaly 05000506: a loop with a conditional jump to its last instruction
    // can underflow when the next LSETUP of its loop registers follows after
    // exactly one instruction (a stall on it). Then a nop makes it two, where
    // the instruction after the loop is not that LSETUP itself and the one
    // after it may be: the next instruction, or unknown past a control transfer
    for (u32 b : apart) {
      Vec<MInst>& in = f.blocks[b].insts;
      u32 end = 0;
      while (!(in[end].op == LC0_BR && in[end].aux == 1))
        end++;
      const MInst *x1 = nullptr, *x2 = nullptr;
      for (u32 k = b, i = end + 1; k < f.blocks.n && !x2; k++, i = 0)
        for (; i < f.blocks[k].insts.n && !x2; i++)
          if (slots(f.blocks[k].insts[i]))
            (x1 ? x2 : x1) = &f.blocks[k].insts[i];
      auto setup = [](const MInst* x) { return x && x->op == LC0_SET && x->aux == 1; };
      bool flows = x1 && x1->op != P_J && x1->op != BRCC && x1->op != JMPX && x1->op != CALL && x1->op != CALLR &&
                   x1->op != P_RET && x1->op != EXCPT && x1->op != LC0_BR;
      if (!setup(x1) && !(flows && x2 && !setup(x2))) {
        MInst pad = nop(in[end]);
        in.insert(end + 1, pad);
      }
    }
    if (T.ext & WA_371)
      quickReturns();
  }

  u8 relax(const MInst& m, i64 dist) override {
    if (m.op == P_J)
      return (dist >= -4096 && dist <= 4094) ? 0 : 1;
    if (m.op == BRCC)
      return (dist >= -1024 && dist <= 1022) ? 0 : 1;
    if (m.op == LC0_BR && !m.aux)
      return (dist - countBytes >= -1024 && dist - countBytes <= 1022) ? 0 : 1;
    return 0;
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    switch (m.op) {
    case ADD:
    case SUB:
    case AND:
    case OR:
    case XOR:
    case PADD:
    case PADD1:
    case PADD2: {
      u32 opc = m.op - ADD;
      e16((u16)(0x5000 | (opc << 9) | ((m.r[0] & 7) << 6) | ((m.r[2] & 7) << 3) | (m.r[1] & 7)));
      break;
    }
    case ADDI: {
      u32 grp = isP(m.r[0]) ? 1 : 0;
      e16((u16)((grp ? 0x6C00 : 0x6400) | ((m.imm & 0x7F) << 3) | (m.r[0] & 7)));
      break;
    }
    case MUL:
      e16((u16)(0x4000 | (3 << 6) | ((m.r[2] & 7) << 3) | (m.r[0] & 7)));
      break;
    case MUL16: {
      // Dreg = Dreg_lo_hi * Dreg_lo_hi (FU) or (IS): MAC1 writes the odd
      // registers, its half selects in bits 15 and 14; MAC0's in 10 and 9
      bool odd = m.r[0] & 1;
      u32 h = odd ? (u32)(m.imm & 1) << 15 | (u32)(m.imm & 2) << 13 : 0x2000 | (u32)(m.imm & 1) << 10 | (u32)(m.imm & 2) << 8;
      e32((u16)((m.aux ? 0xC308 : 0xC288) | (odd ? 4 : 0)), (u16)(h | ((m.r[0] & 6) << 6) | ((m.r[1] & 7) << 3) | (m.r[2] & 7)));
      break;
    }
    case MAC: {
      // as MULHU's, (IS) signed; the sum is read from the accumulator of its
      // register's MAC
      u32 hw1 = m.aux & 1 ? 0xC100 : 0xC080, op = (u32)m.imm, s = (m.r[m.nd] & 7) << 3 | (m.r[m.nd + 1] & 7);
      u32 h1 = (m.aux & 2) << 13, h0 = (m.aux & 2) << 8;
      if (!m.nd)
        e32((u16)(hw1 | op), (u16)(h1 | op << 11 | h0 | s));
      else if (m.r[0] & 1)
        e32((u16)(hw1 | 0xC | op), (u16)(h1 | 0x1800 | (m.r[0] & 6) << 6 | s));
      else
        e32((u16)(hw1 | 0xB), (u16)(0x2000 | op << 11 | h0 | (m.r[0] & 6) << 6 | s));
      break;
    }
    case MULHU: {
      // the accumulator of the destination's MAC (A1: odd registers) sums the
      // halves' products, zero extended to its 40 bits by (FU): A = L * L,
      // A >>= 16, A += H * L, A += L * H, A >>= 16, Dreg = (A += H * H)
      // (Programming Reference, 15-53 and 15-69). MAC1's operation is in hw1's bits 1
      // and 0 and its halves in hw0's bits 15 and 14, MAC0's in hw0's bits 12
      // and 11, 10 and 9; operation 3 is none
      bool odd = m.r[0] & 1;
      auto mac = [&](u32 op, u32 ha, u32 hb, bool w) {
        u32 hw1 = 0xC080 | (odd ? op | (w ? 0xC : 0) : 3 | (w ? 8 : 0));
        u32 hw0 = odd ? 0x1800 | ha << 15 | hb << 14 : op << 11 | ha << 10 | hb << 9 | (w ? 0x2000 : 0);
        e32((u16)hw1, (u16)(hw0 | (w ? (m.r[0] & 6) << 6 : 0) | ((m.r[1] & 7) << 3) | (m.r[2] & 7)));
      };
      u16 shr = (u16)(odd ? 0x5180 : 0x4180);  // An = An >> 16
      mac(0, 0, 0, false);
      e32(0xC683, shr);
      mac(1, 1, 0, false);
      mac(1, 0, 1, false);
      e32(0xC683, shr);
      mac(1, 1, 1, true);
      break;
    }
    case SHRA:
    case SHRL:
    case SHL: {
      u32 opc = m.op == SHRA ? 0 : m.op == SHRL ? 1
                                                : 2;
      e16((u16)(0x4000 | (opc << 6) | ((m.r[2] & 7) << 3) | (m.r[0] & 7)));
      break;
    }
    case SHRAI:
    case SHRLI:
    case SHLI: {
      u32 opc = m.op == SHRAI ? 5 : m.op == SHRLI ? 6
                                                  : 7;
      u32 n = (u32)m.imm & 31;
      if (m.r[1] == m.r[0])
        e16((u16)(0x4800 | (opc << 8) | (n << 3) | (m.r[0] & 7)));
      else  // Dreg = Dreg << n (dsp32shiftimm): the count negative to the right, sop 2 logical
        e32(0xC682, (u16)((m.op == SHRAI ? 0 : 0x8000) | ((m.r[0] & 7) << 9) | (((m.op == SHLI ? n : 0 - n) & 63) << 3) |
                          (m.r[1] & 7)));
      break;
    }
    case PSUB:
      e16((u16)(0x4400 | ((m.r[2] & 7) << 3) | (m.r[0] & 7)));
      break;
    case NEG:
      e16((u16)(0x4000 | (14 << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    case NOT:
      e16((u16)(0x4000 | (15 << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    case SEXTW:
      e16((u16)(0x4000 | (10 << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    case ZEXTW:
      e16((u16)(0x4000 | (11 << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    case SEXTB:
      e16((u16)(0x4000 | (12 << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    case ZEXTB:
      e16((u16)(0x4000 | (13 << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    case SIGNBITS:
      e32(0xC605, (u16)(((m.r[0] & 7) << 9) | (m.r[1] & 7)));
      break;
    case LI:
      li(m.r[0], (i32)m.imm);
      break;
    case LA:
    case LAF: {
      u32 grp = isP(m.r[0]) ? 1 : 0, rn = m.r[0] & 7;
      u8 sk = m.op == LA ? RS_DATA : RS_FUNC;
      i64 add = m.op == LA ? m.imm : 0;
      reloc(RK_LUIMM16, sk, m.sym, add);
      e32((u16)(0xE100 | (grp << 3) | rn), 0);
      reloc(RK_HUIMM16, sk, m.sym, add);
      e32((u16)(0xE140 | (grp << 3) | rn), 0);
      break;
    }
    case LAB: {
      u32 grp = isP(m.r[0]) ? 1 : 0, rn = m.r[0] & 7;
      i64 add = (i64)boff[m.sym];
      reloc(RK_LUIMM16, RS_FUNC, f.index, add);
      e32((u16)(0xE100 | (grp << 3) | rn), 0);
      reloc(RK_HUIMM16, RS_FUNC, f.index, add);
      e32((u16)(0xE140 | (grp << 3) | rn), 0);
      break;
    }
    case LEA: {
      i32 off = (i32)m.imm;
      if (isP(m.r[0])) {
        if (off == 0) {
          regmv(1, m.r[0], 1, SP);
        } else if (fits7(off)) {
          regmv(1, m.r[0], 1, SP);
          e16((u16)(0x6C00 | ((off & 0x7F) << 3) | (m.r[0] & 7)));
        } else {
          li(m.r[0], off);
          e16((u16)(0x5000 | (5 << 9) | ((m.r[0] & 7) << 6) | ((m.r[0] & 7) << 3) | (SP & 7)));
        }
      } else {
        // R destination
        if (off == 0) {
          regmv(0, m.r[0], 1, SP);
        } else if (fits7(off)) {
          regmv(0, m.r[0], 1, SP);
          e16((u16)(0x6400 | ((off & 0x7F) << 3) | (m.r[0] & 7)));
        } else {
          li(P5, off);
          e16((u16)(0x5000 | (5 << 9) | ((P5 & 7) << 6) | ((P5 & 7) << 3) | (SP & 7)));
          regmv(0, m.r[0], 1, P5);
        }
      }
      break;
    }
    case CMP: {
      u32 G = isP(m.r[0]) ? 1 : 0;
      e16((u16)(0x0800 | (((u32)m.imm & 7) << 7) | (G << 6) | ((m.r[1] & 7) << 3) | (m.r[0] & 7)));
      break;
    }
    case CMPI: {
      u32 G = isP(m.r[0]) ? 1 : 0;
      e16((u16)(0x0C00 | ((m.aux & 7) << 7) | (G << 6) | (((u32)m.imm & 7) << 3) | (m.r[0] & 7)));
      break;
    }
    case CC2D:
      e16((u16)(0x0200 | (m.r[0] & 7)));
      break;
    case CCNOT:
      e16(0x0218);
      break;
    case CCMV: {
      u32 T = (u32)m.imm & 1;
      u32 d = isP(m.r[0]) ? 1 : 0;
      u32 s = isP(m.r[2]) ? 1 : 0;
      e16((u16)(0x0600 | (T << 8) | (d << 7) | (s << 6) | ((m.r[0] & 7) << 3) | (m.r[2] & 7)));
      break;
    }
    case BRCC: {
      i64 dist = dest(m) - here;
      u32 T = (u32)m.imm & 1;
      if (st == 0) {
        e16((u16)(0x1000 | (T << 11) | (m.imm & BP ? 0x400 : 0) | (((u32)(dist >> 1)) & 0x3FF)));
      } else {
        // IF !cond JUMP +6; JUMP.L target
        e16((u16)(0x1000 | ((T ^ 1) << 11) | (m.imm & UNLIKELY ? 0x400 : 0) | 3));
        u32 off24 = (u32)((dist - 2) >> 1) & 0xFFFFFF;
        e32((u16)(0xE200 | (off24 >> 16)), (u16)(off24 & 0xFFFF));
      }
      break;
    }
    case P_J: {
      i64 dist = dest(m) - here;
      if (st == 0) {
        e16((u16)(0x2000 | (((u32)(dist >> 1)) & 0xFFF)));
      } else {
        u32 off24 = (u32)(dist >> 1) & 0xFFFFFF;
        e32((u16)(0xE200 | (off24 >> 16)), (u16)(off24 & 0xFFFF));
      }
      break;
    }
    case JMPX:
      e16((u16)(0x0050 | (m.r[0] & 7)));
      break;
    case CALL:
      reloc(RK_PCREL24, RS_FUNC, m.sym, 0);
      e32(0xE300, 0x0000);
      break;
    case CALLR:
      e16((u16)(0x0060 | (m.r[0] & 7)));
      break;
    case EXCPT:
      e16(0x00A0);
      break;
    case LC0_SET: {
      if (m.aux != 1) {
        loadStore(true, 0, 1, SP, m.r[0], f.frameSize);  // the count (countDown) = Preg
      } else {
        // LSETUP (top, bot) LC0 = Preg (rop = 1): all three loop registers at
        // once. top is the start of block imm, bot the last instruction before
        // the LC0_BR of block sym (a jump may follow it).
        i64 topPC = here + LSETUP_BYTES, botPC = topPC;
        if (list.n && m.sym < boff.n) {
          if (boff[(u32)m.imm] > here)
            topPC = boff[(u32)m.imm];
          const MInst* br = nullptr;
          for (const MInst& x : f.blocks[m.sym].insts)
            if (x.op == LC0_BR)
              br = &x;
          i32 k = (i32)list.n - 1;
          while (k >= 0 && list[k] != br)
            k--;
          while (--k >= 0 && !size[k]) {
          }
          // (its last hardware instruction, where the macro is several)
          if (k >= 0 && off[k] >= (u32)topPC) {
            u32 saved = lastInstOff;
            aside([&] { encode(*list[k], state[k], off[k]); });
            botPC = off[k] + lastInstOff;
            lastInstOff = saved;
          }
        }
        if (topPC - here > LSETUP_START || botPC - here > LSETUP_REACH)
          fatal("internal: bfin loop out of LSETUP's reach");
        e32((u16)(0xE0A0 | (u32)((topPC - here) >> 1)), (u16)(((m.r[0] & 7) << 12) | (u32)((botPC - here) >> 1)));
      }
      break;
    }
    case LC0_BR: {
      if (m.aux == 1)
        break;  // 0-byte hardware loop end!
      countDown();
      i64 dist = dest(m) - (here + countBytes);
      if (st == 0) {
        e16((u16)(0x1000 | (m.imm & BP ? 0x400 : 0) | (((u32)(dist >> 1)) & 0x3FF)));  // IF !CC JUMP
      } else {
        e16((u16)(0x1800 | 3));  // IF CC JUMP +6
        u32 off24 = (u32)((dist - 2) >> 1) & 0xFFFFFF;
        e32((u16)(0xE200 | (off24 >> 16)), (u16)(off24 & 0xFFFF));
      }
      break;
    }
    case LD8U: loadStore(false, 2, 0, m.r[1], m.r[0], m.imm, m.aux); break;
    case LD8S: loadStore(false, 2, 1, m.r[1], m.r[0], m.imm, m.aux); break;
    case LD16U: loadStore(false, 1, 0, m.r[1], m.r[0], m.imm, m.aux); break;
    case LD16S: loadStore(false, 1, 1, m.r[1], m.r[0], m.imm, m.aux); break;
    case LD32: loadStore(false, 0, isP(m.r[0]) ? 1 : 0, m.r[1], m.r[0], m.imm, m.aux); break;
    case ST8:
    case ST16:
    case ST32: {
      u32 val = m.r[m.aux ? 2 : 1];
      loadStore(true, accSize(m.op), m.op == ST32 && isP(val), m.r[0], val, m.imm, m.aux);
      break;
    }
    case PUSH:
      e16((u16)(0x0140 | (m.aux & 0x3F)));
      break;
    case POP:
      // the pop instruction takes no data or pointer register: those load with
      // a post-increment of SP, Dreg = [SP++] and Preg = [SP++]
      if (m.aux < 16)
        e16((u16)(0x9000 | ((m.aux & 8) << 3) | ((SP & 7) << 3) | (m.aux & 7)));
      else
        e16((u16)(0x0100 | (m.aux & 0x3F)));
      break;
    case SPADD:
      spAdd((i32)m.imm);
      break;
    case VADD16:
      e32(0xC400, (u16)(((m.r[0] & 7) << 9) | ((m.r[1] & 7) << 3) | (m.r[2] & 7)));
      break;
    case VSUB16:
      e32(0xC400, (u16)(0xC000 | ((m.r[0] & 7) << 9) | ((m.r[1] & 7) << 3) | (m.r[2] & 7)));  // -|-
      break;
    case VMAX16:
      e32(0xC406, (u16)(((m.r[0] & 7) << 9) | ((m.r[1] & 7) << 3) | (m.r[2] & 7)));
      break;
    case VMIN16:
      e32(0xC406, (u16)(0x4000 | ((m.r[0] & 7) << 9) | ((m.r[1] & 7) << 3) | (m.r[2] & 7)));
      break;
    case VABS16:
      e32(0xC406, (u16)(0x8000 | ((m.r[0] & 7) << 9) | ((m.r[1] & 7) << 3)));
      break;
    case VPACKLL:
      // PACK (r1.L, r2.L): the high half's source in the low field
      e32(0xC604, (u16)(((m.r[0] & 7) << 9) | ((m.r[2] & 7) << 3) | (m.r[1] & 7)));
      break;
    case P_MV:
      if (m.r[0] != m.r[1])
        regmv(isP(m.r[0]) ? 1 : 0, m.r[0], isP(m.r[1]) ? 1 : 0, m.r[1]);
      break;
    case P_RET:
      e16(0x0010);
      break;
    case P_NOP:
      e16(0x0000);
      break;
    case P_ENTRY:
    case P_CFI:
      break;
    default:
      fatal("internal: bfin encode op %d", m.op);
    }
  }
};

void BFIN::emit(MFunc& f, Obj& o) {
  BfinEmit e(*this, f, o);
  e.run();
}

void BFIN::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  while (o.text.n & 3)
    o.text.push(0);
  o.startOff = o.text.n;
  auto e16 = [&](u16 w) { putN(o.text, w, 2, false); };
  auto e32 = [&](u16 hw1, u16 hw0) {
    e16(hw1);
    e16(hw0);
  };
  if (args) {
    // R0 = [SP] (argc)
    e16((u16)(0x9100 | ((SP & 7) << 3) | (R0 & 7)));
    // R1 = SP; R1 += 4 (argv)
    e16((u16)(0x3000 | (0 << 9) | (1 << 6) | ((R1 & 7) << 3) | (SP & 7)));
    e16((u16)(0x6400 | (4 << 3) | (R1 & 7)));
  }
  // SP += -12 (12-byte home area for main)
  e16((u16)(0x6C00 | ((-12 & 0x7F) << 3) | (SP & 7)));
  // CALL main
  o.relocs.push(Reloc{o.text.n, RK_PCREL24, RS_FUNC, mainIdx, 0});
  e32(0xE300, 0x0000);
  if (mainTy == IT_VOID)
    e16((u16)(0x6000 | (R0 & 7)));  // R0 = 0
  // P0 = 1 (NR_EXIT); EXCPT 0
  e16((u16)(0x6800 | (1 << 3) | (P0 & 7)));
  e16(0x00A0);
  o.startSize = o.text.n - o.startOff;
}

void BFIN::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u8* p = o.text.p + r.off;
  u64 v = S;
  switch (r.kind) {
  case RK_PCREL24: {
    i64 dist = (i64)(v - P);
    if (dist < -(1 << 24) || dist >= (1 << 24) || (dist & 1))
      fatal("bfin: PCREL24 relocation out of range (%lld)", (long long)dist);
    u32 off24 = (u32)(dist >> 1) & 0xFFFFFF;
    u16 hw1 = (u16)(getN(p, 2, false) & 0xFF00) | (u16)(off24 >> 16);
    setN(p, hw1, 2, false);
    setN(p + 2, off24 & 0xFFFF, 2, false);
    break;
  }
  case RK_LUIMM16:
    setN(p + 2, v & 0xFFFF, 2, false);
    break;
  case RK_HUIMM16:
    setN(p + 2, (v >> 16) & 0xFFFF, 2, false);
    break;
  case RK_ABS32:
    setN(p, v, 4, false);
    break;
  default:
    fatal("internal: bfin reloc %u", r.kind);
  }
}

void BFIN::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  switch (r.kind) {
  case RK_PCREL24: out.push(ElfReloc{r.off + 2, ELF_PCREL24, 0, false}); break;
  case RK_LUIMM16: out.push(ElfReloc{r.off + 2, ELF_LUIMM16, 0, false}); break;
  case RK_HUIMM16: out.push(ElfReloc{r.off + 2, ELF_HUIMM16, 0, false}); break;
  case RK_ABS32: out.push(ElfReloc{r.off, ELF_BYTE4_DATA, 0, false}); break;
  default: fatal("internal: bfin elf reloc %u", r.kind);
  }
}

const char* BFIN::opName(u16 op) { return op < OP_COUNT ? names[op] : "?"; }

const char* BFIN::regName(u32 r, char* buf) {
  if (r < 8) {
    snprintf(buf, REG_NAME_SIZE, "r%u", r);
    return buf;
  }
  if (r == FP)
    return "fp";
  if (r == SP)
    return "sp";
  if (r < 16) {
    snprintf(buf, REG_NAME_SIZE, "p%u", r - 8);
    return buf;
  }
  snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 BFIN::symKind(u16 op) {
  if (op == P_J || op == BRCC || op == LAB || op == LC0_BR)
    return SYM_BLOCK;
  if (op == CALL || op == LAF)
    return SYM_FUNC;
  if (op == LA)
    return SYM_DATA;
  return SYM_NONE;
}

u32 BFIN::dwarfReg(u32 r) { return r; }

}  // namespace bfin

Target* targetBFIN() { return new bfin::BFIN(); }
