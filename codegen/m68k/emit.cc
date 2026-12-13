// rivr - Motorola 68k frame layout, branch relaxation and binary encoding
// (68020 with a 68881/68882, after the M68000 Family Programmer's Reference
// Manual)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "m68k.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace m68k {

static const char* names[] = {
    "add",
    "sub",
    "and",
    "or",
    "eor",
    "muls",
    "divs",
    "divu",
    "addi",
    "subi",
    "andi",
    "ori",
    "eori",
    "mulsi",
    "addix",
    "subix",
    "addx",
    "subx",
    "negx",
    "neg",
    "not",
    "extb",
    "ext",
    "zextb",
    "zextw",
    "bswap16",
    "bswap32",
    "lsl",
    "lsr",
    "asr",
    "rol",
    "ror",
    "lsli",
    "lsri",
    "asri",
    "roli",
    "rori",
    "bfins",
    "bfextu",
    "bfexts",
    "divsl",
    "divul",
    "mulul",
    "cmp",
    "cmpi",
    "tst",
    "scc",
    "bcc",
    "movei",
    "lea",
    "ld8u",
    "ld8s",
    "ld16u",
    "ld16s",
    "ld32",
    "st8",
    "st16",
    "st32",
    "sti8",
    "sti16",
    "sti32",
    "flds",
    "fldd",
    "fsts",
    "fstd",
    "fmovei",
    "fadd",
    "fsub",
    "fmul",
    "fdiv",
    "fneg",
    "fabs",
    "fsqrt",
    "fintrz",
    "frnd",
    "ffix",
    "fcmp",
    "fbcc",
    "fscc",
    "ffromi",
    "ftoi",
    "faddu32",
    "trap",
    "leab",
    "jmpx",
    "movem.st",
    "movem.ld",
    "fmovem.st",
    "fmovem.ld",
    "add.m",
    "sub.m",
    "and.m",
    "or.m",
    "muls.m",
    "divs.m",
    "divu.m",
    "fadd.m",
    "fsub.m",
    "fmul.m",
    "fdiv.m",
    "cmp.m",
    "fcmp.m",
    "tst.m",
    "cmpi.m",
    "add.mr",
    "sub.mr",
    "and.mr",
    "or.mr",
    "eor.mr",
    "add.mi",
    "sub.mi",
    "and.mi",
    "or.mi",
    "eor.mi",
    "mv",
    "fmv",
    "la",
    "laf",
    "bra",
    "bsr",
    "jsr",
    "tail",
    "rts",
    "entry",
    "cfi",
};
static_assert(countof(names) == OP_COUNT, "m68k op names");

static bool fits8(i64 v) { return v >= -128 && v <= 127; }
static bool fits16(i64 v) { return v >= -32768 && v <= 32767; }

M68K::M68K() {
  name = "m68k";
  dwarfSP = SP;
  dwarfRA = RA_DWARF;
  cfaEntry = 4;
  raOnStack = true;
  bigEndian = true;
  is64 = false;
  elfMachine = 4;  // EM_68K
  // 68020: 32-bit products and quotients, 64-bit products, misaligned
  // accesses; the 68881 has fsqrt, no fused multiply-add; add and subtract
  // with the X bit
  features = FT_MUL | FT_DIV | FT_REM | FT_ROT32 | FT_BSWAP | FT_MISALIGNED | FT_FSQRT | FT_FDIV | FT_INDEXED | FT_CARRY;
  // (d8, an, xn.l * 1/2/4/8) and (d16, an)
  addr.index(15);
  addr.indexDisp = true;
  // (an)+ and -(an) by the access size
  addr.post = addr.pre = 0xff;
  elfAbs32 = elfAbsWord = 1;  // R_68K_32
  elfRelative = 22;           // R_68K_RELATIVE, with pic
  pageSize = 0x2000;          // binutils' maximum page size of m68k
  cc = CC_M68K;
  baseAddr = 0x10000000;
  maxAlign = 2;
  // d6, d7, a5, a6, fp6 and fp7 are the spill scratch registers (callee saved)
  for (u32 r = 0; r < NFILE; r++) {
    ri.cls[D0 + r] = RC_INT;
    ri.cls[A0 + r] = RC_ADDR;
    ri.cls[FP0 + r] = RC_FP;
    if (r < 6) {
      ri.order[RC_INT].push(D0 + r);
      ri.order[RC_FP].push(FP0 + r);
      ri.allocatable.set(D0 + r);
      ri.allocatable.set(FP0 + r);
    }
    if (r < 5) {
      ri.order[RC_ADDR].push(A0 + r);
      ri.allocatable.set(A0 + r);
    }
    if (r < 2) {
      ri.callerSaved.set(D0 + r);
      ri.callerSaved.set(A0 + r);
      ri.callerSaved.set(FP0 + r);
    } else {
      ri.calleeSaved.set(D0 + r);
      ri.calleeSaved.set(FP0 + r);
      if (r < 7)
        ri.calleeSaved.set(A0 + r);
    }
  }
  ri.scratch[RC_INT][0] = D6;
  ri.scratch[RC_INT][1] = D7;
  ri.scratch[RC_ADDR][0] = A5;
  ri.scratch[RC_ADDR][1] = A6;
  ri.scratch[RC_FP][0] = FP6;
  ri.scratch[RC_FP][1] = FP7;
  ri.scratchFree[RC_INT] = ri.scratchFree[RC_ADDR] = ri.scratchFree[RC_FP] = 3;
}

void M68K::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  static constexpr u8 regs[] = {D0, D1, A0, FP0, FP1, A1};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0x3fu};
  if (stdOperands(m, co, uses, defs, clobber))
    return;
  // the kernel preserves the registers but d0; clobbering is the safe choice
  if (m.op == TRAP) {
    uses.push(D0);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(sysRegs[k]);
    defs.push(D0);
    clobber = true;
  }
}

MInst M68K::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mLd(cls == RC_FP ? FLDD : LD32, reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst M68K::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mSt(cls == RC_FP ? FSTD : ST32, SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

// the <ea> source forms of the ALU, compare and 68881 operations; read-modify-
// write (Dn,<ea> and the immediate forms) for data registers, whose flags they set alike
bool M68K::foldSpill(const MFunc& f, MInst& m, u32 j, u32 slot) {
  if (m.flags || m.index)
    return false;
  auto data = [&](u32 r) { return ri.classOf(f, r) == RC_INT; };
  MInst x;
  x.flags = MF_FRAME;
  x.sym = slot;
  x.msize = 4;
  switch (m.op) {
  case ADD:
  case SUB:
  case AND:
  case OR:
  case EOR:
  case MULS:
  case DIVS:
  case DIVU:
    if (m.nu != 2 || m.r[0] != m.r[1])
      return false;
    if (j == 2 && m.op != EOR && (data(m.r[0]) || m.op == ADD || m.op == SUB)) {
      static const u16 mem[] = {ADDM, SUBM, ANDM, ORM, 0, MULSM, DIVSM, DIVUM};
      x.op = mem[m.op - ADD];
      x.nd = 1;
      x.nu = 2;
      x.r[0] = x.r[1] = m.r[0];
      x.r[2] = SP;
      x.base = 2;
    } else if (j == 1 && m.op <= EOR && data(m.r[0]) && data(m.r[2])) {
      static const u16 rmw[] = {ADDMR, SUBMR, ANDMR, ORMR, EORMR};
      x.op = rmw[m.op - ADD];
      x.nu = 2;
      x.r[0] = SP;
      x.r[1] = m.r[2];
    } else
      return false;
    break;
  case ADDI:
  case SUBI:
  case ANDI:
  case ORI:
  case EORI:
    if (m.nu != 1 || !data(m.r[0]))
      return false;
    x.op = (u16)(ADDMI + (m.op - ADDI));
    x.nu = 1;
    x.r[0] = SP;
    x.aux = (u32)m.imm;
    break;
  // cmp <ea>, Rn; cmpi and tst on the slot
  case CMP:
    if (j != 1)
      return false;
    x.op = CMPM;
    x.nu = 2;
    x.r[0] = m.r[0];
    x.r[1] = SP;
    x.base = 1;
    break;
  case CMPI:
  case TST:
    x.op = m.op == CMPI ? CMPIM : TSTM;
    x.nu = 1;
    x.r[0] = SP;
    x.aux = (u32)m.imm;
    break;
  case FADD:
  case FSUB:
  case FMUL:
  case FDIV:
    if (j != 2 || m.nu != 2 || m.r[0] != m.r[1])
      return false;
    x.op = (u16)(FADDM + (m.op - FADD));
    x.nd = 1;
    x.nu = 2;
    x.r[0] = x.r[1] = m.r[0];
    x.r[2] = SP;
    x.base = 2;
    x.msize = 8;
    break;
  case FCMP:
    if (j != 1)
      return false;
    x.op = FCMPM;
    x.nu = 2;
    x.r[0] = m.r[0];
    x.r[1] = SP;
    x.base = 1;
    x.msize = 8;
    break;
  default: return false;
  }
  x.line = m.line;
  x.file = m.file;
  x.site = m.site;
  m = x;
  return true;
}

bool M68K::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// Frame from sp: the outgoing arguments, the slots, the saved data and
// address registers (movem), the saved float registers (fmovem, 12 bytes
// each); the return address above, the CFA 4 bytes higher
void M68K::finalize(MFunc& f) {
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts)
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        for (u32 s : {D6, D7, A5, A6, FP6, FP7})
          if (m.r[j] == s && !(m.flags & MF_DBG))
            f.usedRegs.set(s);
  i64 off = alignUp(f.outArgs, 4);
  for (MSlot& s : f.slots) {
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
  }
  off = alignUp(off, 4);
  u32 imask = 0, fmask = 0;
  i64 ioff = off;
  Vec<u32> isaved, fsaved;
  for (u32 r = D0; r < FP0; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      imask |= 1u << r;
      isaved.push(r);
      off += 4;
    }
  i64 foff = off;
  for (u32 r = 0; r < NFILE; r++)
    if (ri.calleeSaved.has(FP0 + r) && f.usedRegs.has(FP0 + r)) {
      fmask |= 1u << r;
      fsaved.push(FP0 + r);
      off += 12;
    }
  i64 F = off;
  if (F > INT32_MAX - 0x1000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F) {
    RegSet regs;
    regs.set(SP);
    for (u32 r : isaved)
      regs.set(r);
    for (u32 r : fsaved)
      regs.set(r);
    frameNeed(f, *this, regs, need);
  }
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_FRAME)
        m.imm += f.slots[m.sym].offset;
      else if (m.flags & MF_INARG)
        m.imm += F;
      m.flags &= MF_HERE | MF_DBG | MF_DATA;
    }
  if (!F)
    return;
  // a save of several registers is one instruction with an event per register
  auto cfi = [&](Vec<MInst>& out, u32 r, i64 at, bool save) {
    out.push(save ? cfiSave(mP(P_CFI), dwarfReg(r), at - F - 4) : cfiRestore(mP(P_CFI), dwarfReg(r)));
  };
  Vec<MInst> pro;
  pro.push(cfiDef(m2i(ADDI, SP, -F), F + 4));
  if (isaved.n == 1) {
    pro.push(cfiSave(mSt(ST32, SP, isaved[0], ioff), dwarfReg(isaved[0]), ioff - F - 4));
  } else if (isaved.n) {
    MInst m = mP(MOVEM_ST);
    m.aux = imask;
    m.imm = ioff;
    pro.push(m);
    for (u32 k = 0; k < isaved.n; k++)
      cfi(pro, isaved[k], ioff + 4 * k, true);
  }
  if (fsaved.n) {
    MInst m = mP(FMOVEM_ST);
    m.aux = fmask;
    m.imm = foff;
    pro.push(m);
    for (u32 k = 0; k < fsaved.n; k++)
      cfi(pro, fsaved[k], foff + 12 * k, true);
  }
  insertFrame(f, pro, P_RET, P_TAIL, need, [&](Vec<MInst>& epi) {
    if (fsaved.n) {
      MInst m = mP(FMOVEM_LD);
      m.aux = fmask;
      m.imm = foff;
      epi.push(m);
      for (u32 r : fsaved)
        cfi(epi, r, 0, false);
    }
    if (isaved.n == 1) {
      epi.push(cfiRestore(mLd(LD32, isaved[0], SP, ioff), dwarfReg(isaved[0])));
    } else if (isaved.n) {
      MInst m = mP(MOVEM_LD);
      m.aux = imask;
      m.imm = ioff;
      epi.push(m);
      for (u32 r : isaved)
        cfi(epi, r, 0, false);
    }
    epi.push(cfiDef(m2i(ADDI, SP, F), 4));
  });
}

// d0-d7 0-7, a0-a7 8-15, fp0-fp7 16-23 (gcc's DWARF frame numbers and gdb's)
u32 M68K::dwarfReg(u32 r) { return r; }

namespace {

// a memory operand: base address register (none for absolute data),
// index register << scale, displacement; absolute data is global sym
struct Mem {
  i32 base = -1, index = -1;
  u32 upd = 0;  // (an)+ 2, -(an) 1
  u32 scale = 0;
  i64 disp = 0;
  bool data = false;
  u32 sym = 0;
};

struct M68kEmitter : Emitter {
  bool pic;  // globals PC-relative: (bd, PC), (bd, PC, Xn)
  M68kEmitter(MFunc& fn, Obj& ob, bool p) : Emitter(fn, ob, true), pic(p) {}

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BCC || m.op == FBCC; }
  void invert(MInst& m) override { m.imm ^= m.op == FBCC ? 0xf : 1; }
  // Bcc.b (but not displacement 0 or -1, which select the longer forms), .w, .l; FBcc .w, .l
  u8 relax(const MInst& m, i64 dist) override {
    i64 d = dist - 2;
    if (m.op == FBCC)
      return fits16(d) ? 0 : 1;
    if (fits8(d) && d != 0 && d != -1)
      return 0;
    return fits16(d) ? 1 : 2;
  }
  u32 funcAlign() override { return 2; }
  u32 codeAlign() override { return 2; }
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 2)
      b16(0x4E71);
  }

  static u32 reg(u32 r) { return r & 7; }
  // register direct effective addresses
  static u32 eaR(u32 r) { return (isA(r) ? 1u << 3 : 0u) | reg(r); }

  static Mem mem(const MInst& m, u32 at) {
    Mem x;
    x.disp = m.imm;
    if (m.flags & MF_DATA) {
      x.data = true;
      x.sym = m.sym;
    } else
      x.base = (i32)m.r[at];
    if (m.index) {
      x.index = (i32)m.r[m.index];
      x.scale = m.shift;
    }
    return x;
  }
  // the mode and register field
  u32 ea(const Mem& x) {
    if (x.upd)
      return (x.upd == 2 ? 3u : 4u) << 3 | reg((u32)x.base);
    if (x.data && pic)
      return 7u << 3 | 3;
    if (x.data && x.index < 0)
      return 7u << 3 | 1;
    if (x.index >= 0)
      return 6u << 3 | (x.data ? 0 : reg((u32)x.base));
    if (!x.disp)
      return 2u << 3 | reg((u32)x.base);
    if (fits16(x.disp))
      return 5u << 3 | reg((u32)x.base);
    return 6u << 3 | reg((u32)x.base);
  }
  // the extension words: displacement, brief or full extension word
  void ext(const Mem& x) {
    if (x.upd)
      return;
    // PC-relative: from the extension word, 2 bytes before the displacement
    if (x.data && x.index < 0 && pic) {
      b16(0x0170);
      reloc(REL_PC32, RS_DATA, x.sym, x.disp + 2);
      b32(0);
      return;
    }
    if (x.data && x.index < 0) {
      reloc(REL_ABS32, RS_DATA, x.sym, x.disp);
      b32(0);
      return;
    }
    if (x.index < 0) {
      if (!x.disp)
        return;
      if (fits16(x.disp)) {
        b16((u32)x.disp);
        return;
      }
      b16(0x0170);  // full format, index suppressed, 32-bit base displacement
      b32((u32)x.disp);
      return;
    }
    u32 ix = (isA((u32)x.index) ? 0x8000u : 0u) | reg((u32)x.index) << 12 | 0x0800 | x.scale << 9;
    if (!x.data && fits8(x.disp)) {
      b16(ix | ((u32)x.disp & 0xff));
      return;
    }
    if (!x.data && fits16(x.disp)) {
      b16(ix | 0x120);
      b16((u32)x.disp);
      return;
    }
    b16(ix | 0x130 | (x.data && !pic ? 0x80 : 0));
    if (x.data) {
      reloc(pic ? REL_PC32 : REL_ABS32, RS_DATA, x.sym, x.disp + (pic ? 2 : 0));
      b32(0);
    } else
      b32((u32)x.disp);
  }
  // the destination field of move: register and mode swapped
  static u32 dst(u32 f) { return (f & 7) << 9 | (f >> 3) << 6; }
  static bool uses(const Mem& x, u32 r) { return x.base == (i32)r || x.index == (i32)r; }

  // shifts and rotates of a data register by constants up to 31: 1 to 8 a
  // step, 16 at once by swap
  void shiftImm(u16 op, u32 d, u32 c) {
    static const u32 base[] = {0xE188, 0xE088, 0xE080, 0xE198, 0xE098};  // lsl lsr asr rol ror .l #
    if (op == ROLI || op == RORI) {
      // the shorter direction
      bool left = op == ROLI;
      u32 l = left ? c : 32 - c, r = 32 - l;
      auto cost = [](u32 n) { return (n >= 16) + ((n & 15) + 7) / 8; };
      if (cost(r) < cost(l)) {
        left = false;
        c = r;
      } else {
        left = true;
        c = l;
      }
      if (c >= 16) {
        b16(0x4840 | d);
        c -= 16;
      }
      for (; c;) {
        u32 k = c > 8 ? 8 : c;
        b16(base[left ? 3 : 4] | (k & 7) << 9 | d);
        c -= k;
      }
      return;
    }
    if (c >= 16) {
      if (op == LSLI) {
        b16(0x4840 | d);
        b16(0x4240 | d);
      }  // swap, clr.w
      else if (op == LSRI) {
        b16(0x4240 | d);
        b16(0x4840 | d);
      }  // clr.w, swap
      else {
        b16(0x4840 | d);
        b16(0x48C0 | d);
      }  // swap, ext.l
      c -= 16;
    }
    for (; c;) {
      u32 k = c > 8 ? 8 : c;
      b16(base[op - LSLI] | (k & 7) << 9 | d);
      c -= k;
    }
  }
  // d += imm: addq, subq, lea (d16, An) or addi / adda
  void addImm(u32 d, i64 v) {
    u32 imm = (u32)v;
    i64 s = (i32)imm;
    if (!s)
      return;
    if (s >= 1 && s <= 8) {
      b16(0x5080 | (u32)(s & 7) << 9 | eaR(d));
      return;
    }
    if (s >= -8 && s <= -1) {
      b16(0x5180 | (u32)(-s & 7) << 9 | eaR(d));
      return;
    }
    if (isA(d) && fits16(s)) {
      b16(0x41E8 | reg(d) << 9 | reg(d));
      b16((u32)s);
      return;
    }
    if (isA(d)) {
      b16(0xD1FC | reg(d) << 9);
      b32(imm);
      return;
    }
    b16(0x0680 | d);
    b32(imm);
  }
  void movei(u32 d, i64 v) {
    u32 imm = (u32)v;
    i64 s = (i32)imm;
    if (isA(d)) {
      if (!s)
        b16(0x91C8 | reg(d) << 9 | reg(d));  // suba.l An, An
      else if (fits16(s)) {
        b16(0x307C | reg(d) << 9);
        b16(imm);
      }  // movea.w #, sign extended
      else {
        b16(0x207C | reg(d) << 9);
        b32(imm);
      }
      return;
    }
    if (fits8(s)) {
      b16(0x7000 | d << 9 | (imm & 0xff));
      return;
    }
    b16(0x203C | d << 9);
    b32(imm);
  }
  // fmove.x and the general operations between float registers
  void fgen(u32 op, u32 d, u32 s) {
    b16(0xF200);
    b16(reg(s) << 10 | reg(d) << 7 | op);
  }

  // -mieee: the double d = a op b (q, rounded to 53 bits in the extended
  // exponent range) stored at slot imm rounds again where subnormal: wrong
  // only where t = |q| 2^1074 is k + 1/2 and |q| is not the exact result.
  // Then with B the integer significand of b (b = B 2^e), for a quotient
  // P = |a| 2^-e and R = |q|, for a product P = |q| 2^-e and R = |a|,
  // P / R - B = B (|exact| / |q| - 1) (or its inverse) lies in (-1, 1) and
  // has the side of the exact result: P / R in extended precision decides
  // where it is 1/4 or more from B, else the remainder of frem, exact as its
  // quotient is B. The result is k or k + 1 times 2^-1074
  void ffix(const MInst& m) {
    u32 d = m.r[0], b = m.r[2], t[5], nt = 0;
    for (u32 r = FP0; r < FP0 + NFILE && nt < countof(t); r++)
      if (r != d && r != b)
        t[nt++] = r;
    Mem s, sa;
    s.base = sa.base = SP;
    s.disp = m.imm;
    sa.disp = m.imm + 8 + 4 + countof(t) * 12;  // a, past the saved registers
    auto fmem = [&](u32 op, u32 n, const Mem& x, u32 spec) { b16(0xF200 | ea(x)); b16(0x4000 | spec << 10 | reg(n) << 7 | op); ext(x); };
    auto fimm = [&](u32 op, u32 n, u32 spec, u32 v) { b16(0xF23C); b16(0x4000 | spec << 10 | reg(n) << 7 | op); b32(v); };
    auto fwd = [&](u32 opc) { b16(opc); u32 p = buf->n; b16(0); return p; };
    auto land = [&](u32 p) { u32 x = buf->n - p; (*buf)[p] = (u8)(x >> 8); (*buf)[p + 1] = (u8)x; };
    auto restore = [&]() {
      for (u32 k = countof(t); k-- > 0;) {
        b16(0xF21F);
        b16(0x4800 | reg(t[k]) << 7);
      }  // fmove.x (sp)+
      b16(0x201F);  // move.l (sp)+, d0
    };
    b16(0xF200 | ea(s));
    b16(0x6000 | 5u << 10 | reg(d) << 7);
    ext(s);  // fmove.d d, slot
    // the slow path also for the exponent field 1: the double of the tie
    // (2^53 - 1) 2^-1075 is 2^-1022 (t is integral for normal q)
    b16(0xE8C0 | ea(s));
    b16(1u << 6 | 10);
    ext(s);                    // bftst slot{1:10}: exponent above 1
    u32 normal = fwd(0x6600);  // bne.w
    fgen(0x3A, FP0, d);        // ftst d
    u32 zero = fwd(0xF281);    // fbeq.w
    b16(0x2F00);               // move.l d0, -(sp)
    for (u32 k = 0; k < countof(t); k++) {
      b16(0xF227);
      b16(0x6800 | reg(t[k]) << 7);
    }  // fmove.x -(sp)
    fgen(0x18, t[0], d);              // fabs: t = |q| 2^1074
    fimm(0x26, t[0], 0, 1074);        // fscale.l
    fgen(0x03, t[1], t[0]);           // fintrz: k
    fgen(0x28, t[0], t[1]);           // fsub
    fimm(0x38, t[0], 1, 0x3F000000);  // fcmp.s #0.5
    u32 keep = fwd(0xF28E);           // fbne.w
    fgen(0x1E, t[0], b);              // fgetexp b
    b16(0xF200);
    b16(0x6000 | reg(t[0]) << 7);  // fmove.l to d0: e
    b16(0x4480);
    b16(0x0680);
    b32(52);                  // neg.l d0, addi.l #52
    fgen(0x1F, t[0], b);      // fgetman b
    fgen(0x18, t[0], t[0]);   // fabs
    fimm(0x26, t[0], 0, 52);  // fscale.l: B
    if (m.aux) {
      fgen(0x18, t[3], d);
      fmem(0x18, t[2], sa, 5);
    }  // P = |q|, R = |a|
    else {
      fmem(0x18, t[3], sa, 5);
      fgen(0x18, t[2], d);
    }  // P = |a|, R = |q|
    b16(0xF200);
    b16(0x4000 | reg(t[3]) << 7 | 0x26);  // fscale.l d0: P 2^(52 - e)
    b16(0xF23C);
    b16(0x9000);
    b32(0);                  // fmove.l #0, fpcr: extended
    fgen(0x00, t[4], t[3]);  // fmove
    fgen(0x20, t[4], t[2]);  // fdiv: P / R
    fgen(0x28, t[4], t[0]);  // fsub B
    b16(0xF23C);
    b16(0x9000);
    b32(0x80);                        // fmove.l #$80, fpcr: double
    fimm(0x38, t[4], 1, 0x3E800000);  // fcmp.s #0.25
    u32 up1 = fwd(0xF282);            // fbogt.w
    fimm(0x38, t[4], 1, 0xBE800000);  // fcmp.s #-0.25
    u32 down1 = fwd(0xF284);          // fbolt.w
    fgen(0x25, t[3], t[2]);           // frem: P - B R
    fgen(0x3A, FP0, t[3]);            // ftst
    u32 up2 = fwd(0xF282);            // fbogt.w
    u32 exact = fwd(0xF281);          // fbeq.w: q exact, a tie
    // P / R below B: the exact quotient is the smaller magnitude, the exact
    // product the larger; above B the other way
    land(down1);
    if (m.aux)
      fimm(0x22, t[1], 1, 0x3F800000);  // fadd.s #1.0
    u32 build = fwd(0x6000);            // bra.w
    land(up1);
    land(up2);
    if (!m.aux)
      fimm(0x22, t[1], 1, 0x3F800000);
    land(build);
    fimm(0x26, t[1], 0, (u32)-1074);  // fscale.l
    fgen(0x3A, FP0, d);               // ftst q: its sign
    u32 pos = fwd(0xF283);            // fboge.w
    fgen(0x1A, t[1], t[1]);           // fneg
    land(pos);
    fgen(0x00, d, t[1]);  // fmove
    restore();
    u32 end = fwd(0x6000);  // bra.w
    land(keep);
    land(exact);
    restore();
    land(normal);
    land(zero);
    b16(0xF200 | ea(s));
    b16(0x4000 | 5u << 10 | reg(d) << 7);
    ext(s);  // fmove.d slot, d
    land(end);
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    u32 d = m.r[0], a = m.r[1], s = m.r[2];
    switch (m.op) {
    case ADD: b16((isA(d) ? 0xD1C0u : 0xD080u) | reg(d) << 9 | eaR(s)); break;
    case SUB: b16((isA(d) ? 0x91C0u : 0x9080u) | reg(d) << 9 | eaR(s)); break;
    case AND: b16(0xC080 | d << 9 | eaR(s)); break;
    case OR: b16(0x8080 | d << 9 | eaR(s)); break;
    case EOR: b16(0xB180 | reg(s) << 9 | d); break;
    case MULS:
      b16(0x4C00 | eaR(s));
      b16(d << 12 | 0x0800);
      break;
    case MULSI:
      b16(0x4C3C);
      b16(d << 12 | 0x0800);
      b32((u32)m.imm);
      break;
    case DIVS:
    case DIVU:
      b16(0x4C40 | eaR(s));
      b16(d << 12 | (m.op == DIVS ? 0x0800 : 0) | d);
      break;
    // tdivs.l / tdivu.l s, r:q; mulu.l s, h:l
    case DIVSL:
    case DIVUL:
      b16(0x4C40 | eaR(m.r[3]));
      b16(a << 12 | (m.op == DIVSL ? 0x0800 : 0) | d);
      break;
    case MULUL:
      b16(0x4C00 | eaR(m.r[3]));
      b16(a << 12 | 0x0400 | d);
      break;
    case ADDI: addImm(d, m.imm); break;
    case SUBI: addImm(d, -m.imm); break;
    // addq, subq and addi, subi set X as the carry of the operation itself
    case ADDIX:
    case SUBIX: {
      u32 k = (u32)m.imm;
      bool sub = m.op == SUBIX;
      if (k >= 1 && k <= 8) {
        b16((sub ? 0x5180u : 0x5080u) | (k & 7) << 9 | d);
        break;
      }
      b16((sub ? 0x0480u : 0x0680u) | d);
      b32(k);
      break;
    }
    case ADDX: b16(0xD180 | d << 9 | s); break;
    case SUBX: b16(0x9180 | d << 9 | s); break;
    case NEGX: b16(0x4080 | d); break;
    case ANDI:
      b16(0x0280 | d);
      b32((u32)m.imm);
      break;
    case ORI:
      b16(0x0080 | d);
      b32((u32)m.imm);
      break;
    case EORI:
      b16(0x0A80 | d);
      b32((u32)m.imm);
      break;
    case NEG: b16(0x4480 | d); break;
    case NOT: b16(0x4680 | d); break;
    case EXTB: b16(0x49C0 | d); break;
    case EXTW: b16(0x48C0 | d); break;
    case ZEXTB:
      b16(0x0280 | d);
      b32(0xff);
      break;
    case ZEXTW:
      b16(0x0280 | d);
      b32(0xffff);
      break;
    case BSWAP16:
      b16(0xE158 | d);
      b16(0x0280 | d);
      b32(0xffff);
      break;  // rol.w #8
    case BSWAP32:
      b16(0xE158 | d);
      b16(0x4840 | d);
      b16(0xE158 | d);
      break;  // rol.w #8, swap, rol.w #8
    case LSL: b16(0xE1A8 | s << 9 | d); break;
    case LSR: b16(0xE0A8 | s << 9 | d); break;
    case ASR: b16(0xE0A0 | s << 9 | d); break;
    case ROL: b16(0xE1B8 | s << 9 | d); break;
    case ROR: b16(0xE0B8 | s << 9 | d); break;
    case LSLI:
    case LSRI:
    case ASRI:
    case ROLI:
    case RORI: shiftImm(m.op, d, (u32)m.imm & 31); break;
    // bfins s, d{o:w}; bfextu / bfexts a{o:w}, d (width 32 as 0)
    case BFINS:
      b16(0xEFC0 | d);
      b16(s << 12 | ((u32)m.imm & 31) << 6 | ((u32)m.imm >> 8 & 31));
      break;
    case BFEXTU:
    case BFEXTS:
      b16((m.op == BFEXTU ? 0xE9C0 : 0xEBC0) | a);
      b16(d << 12 | ((u32)m.imm & 31) << 6 | ((u32)m.imm >> 8 & 31));
      break;
    case CMP: b16((isA(d) ? 0xB1C0u : 0xB080u) | reg(d) << 9 | eaR(a)); break;
    case CMPI: {
      i64 v = (i32)(u32)m.imm;
      if (isA(d) && fits16(v)) {
        b16(0xB0FC | reg(d) << 9);
        b16((u32)v);
      }  // cmpa.w: the source sign extended
      else if (isA(d)) {
        b16(0xB1FC | reg(d) << 9);
        b32((u32)v);
      } else {
        b16(0x0C80 | d);
        b32((u32)v);
      }
      break;
    }
    case TST: b16(0x4A80 | eaR(d)); break;
    case SCC:
      b16(0x50C0 | (u32)m.imm << 8 | d);
      b16(0x49C0 | d);
      b16(0x4480 | d);
      break;  // scc, extb.l, neg.l
    case BCC:
    case P_J: {
      u32 cc = m.op == P_J ? (u32)CT : (u32)m.imm;
      i64 dd = dest(m) - (here + 2);
      if (st == 0)
        b16(0x6000 | cc << 8 | ((u32)dd & 0xff));
      else if (st == 1) {
        b16(0x6000 | cc << 8);
        b16((u32)dd);
      } else {
        b16(0x60FF | cc << 8);
        b32((u32)dd);
      }
      break;
    }
    case FBCC: {
      i64 dd = dest(m) - (here + 2);
      if (st == 0) {
        b16(0xF280 | (u32)m.imm);
        b16((u32)dd);
      } else {
        b16(0xF2C0 | (u32)m.imm);
        b32((u32)dd);
      }
      break;
    }
    case MOVEI: movei(d, m.imm); break;
    case LEA: {
      Mem x = mem(m, 1);
      // a constant step of the register itself
      if (!x.data && x.index < 0 && x.base == (i32)d && fits16(x.disp)) {
        addImm(d, x.disp);
        break;
      }
      b16(0x41C0 | reg(d) << 9 | ea(x));
      ext(x);
      break;
    }
    case LD8U:
    case LD16U: {
      Mem x = mem(m, 1);
      x.upd = m.aux >> 29 & 3;
      u32 sz = m.op == LD8U ? 0x1000 : 0x3000;
      // moveq #0 first, unless the address reads the register
      bool pre = !uses(x, d);
      if (pre)
        b16(0x7000 | d << 9);
      b16(sz | d << 9 | ea(x));
      ext(x);
      if (!pre) {
        b16(0x0280 | d);
        b32(m.op == LD8U ? 0xff : 0xffff);
      }
      break;
    }
    case LD8S:
    case LD16S:
    case LD32: {
      Mem x = mem(m, 1);
      x.upd = m.aux >> 29 & 3;
      u32 sz = m.op == LD8S ? 0x1000 : m.op == LD16S ? 0x3000
                                                     : 0x2000;
      if (isA(d)) {
        b16(sz | reg(d) << 9 | 1u << 6 | ea(x));
        ext(x);
        break;
      }  // movea
      b16(sz | d << 9 | ea(x));
      ext(x);
      if (m.op == LD8S)
        b16(0x49C0 | d);
      else if (m.op == LD16S)
        b16(0x48C0 | d);
      break;
    }
    case ST8:
    case ST16:
    case ST32: {
      Mem x = mem(m, 0);
      u32 v = m.r[m.flags & MF_DATA ? 0 : 1];
      x.upd = m.aux >> 29 & 3;
      if (x.upd)
        v = m.r[2];
      u32 sz = m.op == ST8 ? 0x1000 : m.op == ST16 ? 0x3000
                                                   : 0x2000;
      b16(sz | dst(ea(x)) | eaR(v));
      ext(x);
      break;
    }
    case STI8:
    case STI16:
    case STI32: {
      Mem x = mem(m, 0);
      u32 k = m.op - STI8, v = m.aux;
      if (!v) {
        b16(0x4200 | k << 6 | ea(x));
        ext(x);
        break;
      }  // clr
      static const u32 sz[] = {0x1000, 0x3000, 0x2000};
      b16(sz[k] | dst(ea(x)) | 0x3C);
      if (k == 2)
        b32(v);
      else
        b16(k ? v & 0xffff : v & 0xff);
      ext(x);
      break;
    }
    // 68881 general format: source specifier 1 single, 5 double
    case FLDS:
    case FLDD: {
      Mem x = mem(m, 1);
      x.upd = m.aux >> 29 & 3;
      b16(0xF200 | ea(x));
      b16(0x4000 | (m.op == FLDS ? 1u : 5u) << 10 | reg(d) << 7);
      ext(x);
      break;
    }
    case FSTS:
    case FSTD: {
      Mem x = mem(m, 0);
      u32 v = m.r[m.flags & MF_DATA ? 0 : 1];
      x.upd = m.aux >> 29 & 3;
      if (x.upd)
        v = m.r[2];
      b16(0xF200 | ea(x));
      b16(0x6000 | (m.op == FSTS ? 1u : 5u) << 10 | reg(v) << 7);
      ext(x);
      break;
    }
    case FMOVEI:
      b16(0xF23C);
      b16(0x4000 | (m.aux ? 1u : 5u) << 10 | reg(d) << 7);
      if (m.aux)
        b32((u32)m.imm);
      else
        b64((u64)m.imm);
      break;
    case FADD: fgen(0x22, d, s); break;
    case FSUB: fgen(0x28, d, s); break;
    case FMUL: fgen(0x23, d, s); break;
    case FDIV: fgen(0x20, d, s); break;
    case FNEG: fgen(0x1A, d, a); break;
    case FABS: fgen(0x18, d, a); break;
    case FSQRT: fgen(0x04, d, a); break;
    case FINTRZ: fgen(0x03, d, a); break;
    case P_FMV:
      if (d != a)
        fgen(0x00, d, a);
      break;
    case FRND: {
      Mem x = mem(m, 2);
      u32 spec = m.aux == 4 ? 1 : 5;
      b16(0xF200 | ea(x));
      b16(0x6000 | spec << 10 | reg(d) << 7);
      ext(x);
      b16(0xF200 | ea(x));
      b16(0x4000 | spec << 10 | reg(d) << 7);
      ext(x);
      break;
    }
    case FCMP: fgen(0x38, d, a); break;
    case FFIX: ffix(m); break;
    // fscc.b, extb.l, neg.l
    case FSCC:
      b16(0xF240 | d);
      b16((u32)m.imm);
      b16(0x49C0 | d);
      b16(0x4480 | d);
      break;
    case FFROMI:
      b16(0xF200 | a);
      b16(0x4000 | reg(d) << 7);
      break;  // fmove.l Ds, fpd
    case FTOI:
      b16(0xF200 | d);
      b16(0x6000 | reg(a) << 7);
      break;  // fmove.l fps, Dd
    // tst.l s; bpl.s over; fadd.d #2^32, fpd
    case FADDU32:
      b16(0x4A80 | s);
      b16(0x6A0C);
      b16(0xF23C);
      b16(0x4000 | 5u << 10 | reg(d) << 7 | 0x22);
      b32(0x41F00000);
      b32(0);
      break;
    case TRAP: b16(0x4E40); break;
    // lea (bd32, pc), An: the extension word is the PC
    case LEAB:
      b16(0x41FB | reg(d) << 9);
      b16(0x0170);
      b32((u32)(dest(m) - (here + 2)));
      break;
    case JMPX:
      b16(0x4EF0 | reg(d));
      b16((isA(a) ? 0x8000u : 0u) | reg(a) << 12 | 0x0800);
      break;
    case MOVEM_ST:
    case MOVEM_LD: {
      Mem x;
      x.base = SP;
      x.disp = m.imm;
      b16((m.op == MOVEM_ST ? 0x48C0u : 0x4CC0u) | ea(x));
      b16(m.aux);
      ext(x);
      break;
    }
    // static register lists, control mode: fp0 in bit 7
    case FMOVEM_ST:
    case FMOVEM_LD: {
      Mem x;
      x.base = SP;
      x.disp = m.imm;
      u32 list = 0;
      for (u32 k = 0; k < NFILE; k++)
        if (m.aux >> k & 1)
          list |= 0x80u >> k;
      b16(0xF200 | ea(x));
      b16((m.op == FMOVEM_ST ? 0xF000u : 0xD000u) | list);
      ext(x);
      break;
    }
    // memory operands: the register forms with <ea> as the source
    case ADDM:
    case SUBM:
    case ANDM:
    case ORM: {
      static const u32 dn[] = {0xD080, 0x9080, 0xC080, 0x8080}, an[] = {0xD1C0, 0x91C0, 0, 0};
      Mem x = mem(m, 2);
      b16((isA(d) ? an[m.op - ADDM] : dn[m.op - ADDM]) | reg(d) << 9 | ea(x));
      ext(x);
      break;
    }
    case MULSM: {
      Mem x = mem(m, 2);
      b16(0x4C00 | ea(x));
      b16(d << 12 | 0x0800);
      ext(x);
      break;
    }
    case DIVSM:
    case DIVUM: {
      Mem x = mem(m, 2);
      b16(0x4C40 | ea(x));
      b16(d << 12 | (m.op == DIVSM ? 0x0800 : 0) | d);
      ext(x);
      break;
    }
    case FADDM:
    case FSUBM:
    case FMULM:
    case FDIVM:
    case FCMPM: {
      static const u32 op[] = {0x22, 0x28, 0x23, 0x20, 0x38};
      Mem x = mem(m, m.op == FCMPM ? 1 : 2);
      b16(0xF200 | ea(x));
      b16(0x4000 | (m.msize == 4 ? 1u : 5u) << 10 | reg(d) << 7 | op[m.op == FCMPM ? 4 : m.op - FADDM]);
      ext(x);
      break;
    }
    case CMPM: {
      Mem x = mem(m, 1);
      b16((isA(d) ? 0xB1C0u : 0xB080u) | reg(d) << 9 | ea(x));
      ext(x);
      break;
    }
    // as the stores: size field sz (byte, word, long), the immediate before
    // the address's extension words; addq and subq for 1 to 8
    case TSTM: {
      Mem x = mem(m, 0);
      b16(0x4A00 | (m.msize == 1 ? 0u : m.msize == 2 ? 1u
                                                     : 2u)
                       << 6 |
          ea(x));
      ext(x);
      break;
    }
    case CMPIM:
    case ADDMI:
    case SUBMI:
    case ANDMI:
    case ORMI:
    case EORMI: {
      u32 op = m.op == CMPIM ? 0x0C00 : rmwRow(rmwForms, countof(rmwForms), m.op).encImm;
      Mem x = mem(m, 0);
      u32 sz = m.msize == 1 ? 0 : m.msize == 2 ? 1
                                               : 2;
      i64 v = sz == 0 ? (i8)m.aux : sz == 1 ? (i16)m.aux
                                            : (i32)m.aux;
      if ((m.op == ADDMI || m.op == SUBMI) && v && v >= -8 && v <= 8) {
        bool sub = (m.op == SUBMI) != (v < 0);
        b16((sub ? 0x5100u : 0x5000u) | (u32)((v < 0 ? -v : v) & 7) << 9 | sz << 6 | ea(x));
      } else {
        b16(op | sz << 6 | ea(x));
        if (sz == 2)
          b32((u32)v);
        else
          b16((u32)v & (sz ? 0xffff : 0xff));
      }
      ext(x);
      break;
    }
    case ADDMR:
    case SUBMR:
    case ANDMR:
    case ORMR:
    case EORMR: {
      u32 op = rmwRow(rmwForms, countof(rmwForms), m.op).enc;
      Mem x = mem(m, 0);
      u32 v = m.r[m.flags & MF_DATA ? 0 : 1], sz = m.msize == 1 ? 0 : m.msize == 2 ? 1
                                                                                   : 2;
      b16(op | reg(v) << 9 | (4 + sz) << 6 | ea(x));
      ext(x);
      break;
    }
    case P_MV:
      if (d == a)
        break;
      b16((isA(d) ? 0x2040u : 0x2000u) | reg(d) << 9 | eaR(a));
      break;
    // pic: lea (bd, PC), into a data register through pea and a pop
    case P_LA:
    case P_LAF:
      if (pic) {
        b16(isA(d) ? 0x41FB | reg(d) << 9 : 0x487B);
        b16(0x0170);
        reloc(REL_PC32, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym, 2);
        b32(0);
        if (!isA(d))
          b16(0x201F | d << 9);
        break;
      }
      b16(isA(d) ? 0x41F9 | reg(d) << 9 : 0x203C | d << 9);  // lea abs.l / move.l #
      reloc(REL_ABS32, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
      b32(0);
      break;
    case P_CALL:
      b16(0x61FF);  // bsr.l
      reloc(REL_PC32, RS_FUNC, m.sym);
      b32(0);
      break;
    case P_TAIL:
      b16(0x60FF);  // bra.l
      reloc(REL_PC32, RS_FUNC, m.sym);
      b32(0);
      break;
    case P_CALLR: b16(0x4E90 | reg(d)); break;  // jsr (An)
    case P_RET: b16(0x4E75); break;
    case P_ENTRY:
    case P_CFI: break;
    default: fatal("internal: cannot encode m68k '%s'", names[m.op]);
    }
  }
};

}  // namespace

void M68K::emit(MFunc& f, Obj& o) {
  M68kEmitter e(f, o, pic);
  e.run();
}

// the FPCR at double precision, rounding to nearest; argc (the word at
// sp) and argv pushed for main; exit with its result (the low word of an
// i64 in d1)
void M68K::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  auto w = [&](u32 v) { putN(o.text, v, 2, true); };
  o.startOff = o.text.n;
  w(0xF23C);
  w(0x9000);
  w(0);
  w(0x80);  // fmove.l #$80, fpcr
  if (args) {
    w(0x486F);
    w(4);  // pea 4(sp): argv
    w(0x2F2F);
    w(4);  // move.l 4(sp), -(sp): argc
  }
  w(0x61FF);
  o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, 0});
  w(0);
  w(0);
  if (mainTy == IT_I64)
    w(0x2001);  // move.l d1, d0
  if (mainTy == IT_VOID)
    w(0x7000);  // moveq #0, d0
  w(0x2200);    // move.l d0, d1
  w(0x7001);    // moveq #1, d0: exit
  w(0x4E40);
  o.startSize = o.text.n - o.startOff;
}

void M68K::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u64 v = r.kind == REL_PC32 ? S - P : S;
  setN(&o.text[r.off], (u32)v, 4, true);
}

// R_68K_32, R_68K_PC32 (relative to the displacement, the bsr's PC)
void M68K::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  out.push(ElfReloc{r.off, r.kind == REL_PC32 ? 4u : 1u, 0, false});
}

const char* M68K::opName(u16 op) { return names[op]; }

const char* M68K::regName(u32 r, char* buf) {
  if (r < 8)
    snprintf(buf, REG_NAME_SIZE, "d%u", r);
  else if (r == SP)
    snprintf(buf, REG_NAME_SIZE, "sp");
  else if (r < 16)
    snprintf(buf, REG_NAME_SIZE, "a%u", r - 8);
  else if (r < 24)
    snprintf(buf, REG_NAME_SIZE, "fp%u", r - 16);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 M68K::symKind(u16 op) {
  if (op == P_J || op == BCC || op == FBCC || op == LEAB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_TAIL || op == P_LAF)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace m68k

Target* targetM68K() { return new m68k::M68K(); }
