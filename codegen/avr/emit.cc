// rivr - AVR frame layout, branch range and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "avr.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace avr {

static constexpr char names[] =
    "add\0"
    "sub\0"
    "and\0"
    "or\0"
    "eor\0"
    "addi\0"
    "andi\0"
    "ori\0"
    "eori\0"
    "neg\0"
    "com\0"
    "sext8\0"
    "zext8\0"
    "swapb\0"
    "lsli\0"
    "lsri\0"
    "asri\0"
    "lsl\0"
    "lsr\0"
    "asr\0"
    "mul\0"
    "mulhu\0"
    "cmp\0"
    "cmpi\0"
    "setcc\0"
    "bcc\0"
    "li\0"
    "la\0"
    "laf\0"
    "laslot\0"
    "ld8u\0"
    "ld8s\0"
    "ld16\0"
    "st8\0"
    "st16\0"
    "stz8\0"
    "stz16\0"
    "jtab\0"
    "rdsp\0"
    "push\0"
    "pop\0"
    "enter\0"
    "leave\0"
    "mov\0"
    "j\0"
    "call\0"
    "callr\0"
    "tail\0"
    "ret\0"
    "entry\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

// I/O addresses (in/out) and data addresses of the ATmega2560
enum : u32 { IO_RAMPZ = 0x3b,
             IO_SPL = 0x3d,
             IO_SPH = 0x3e,
             IO_SREG = 0x3f,
             IO_SMCR = 0x33,
             UCSR1B = 0xc9,
             UDR1 = 0xce,
             RAMEND = 0x21ff };

AVR::AVR() {
  name = "avr";
  is64 = false;
  word16 = true;
  elfMachine = 83;  // EM_AVR
  elfFlags = 6;     // E_AVR_MACH_AVR6: the ATmega2560's ISA, 3-byte return addresses
  pageSize = 2;
  baseAddr = 0;       // the reset vector
  dataVA = 0x800200;  // avr-gcc's data addresses, the SRAM from 0x200
  dwarfSP = 32;
  dwarfRA = 36;
  elfAbs32 = 1;     // R_AVR_32
  elfAbsWord = 4;   // R_AVR_16
  elfFptrWord = 5;  // R_AVR_16_PM
  cc = CC_AVR;
  abiExt = ABI_EXT_NONE;
  maxAlign = 1;
  fpu = false;
  syscallFn = "__rv_syscall";
  // mul (8 x 8 bits), any alignment (byte accesses), byte swaps by moves
  features = FT_MUL | FT_MISALIGNED | FT_BSWAP;
  // Y+q and Z+q: 6 bits
  addr.dispLo = 0;
  addr.dispHi = 63;
  // r18-r25 caller saved, r4-r17 callee saved; r2:r3 and X spill scratch
  for (u32 p = P12; p >= P9; p--)
    ri.order[RC_INT].push(p);
  for (u32 p = 8; p >= 2; p--)
    ri.order[RC_INT].push(p);
  for (u32 p = 2; p <= P12; p++)
    ri.allocatable.set(p);
  for (u32 p = P9; p <= Z; p++)
    ri.callerSaved.set(p);
  for (u32 p = 1; p <= 8; p++)
    ri.calleeSaved.set(p);
  ri.calleeSaved.set(Y);
  ri.scratch[RC_INT][0] = X;
  ri.scratch[RC_INT][1] = P1;
  ri.scratchFree[RC_INT] = 3;
}

void AVR::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  static constexpr u8 regs[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0x1e00u};
  stdOperands(m, co, uses, defs, clobber);
}

MInst AVR::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mLd(LD16, reg, Y, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst AVR::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mSt(ST16, Y, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool AVR::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// The frame from the return address (3 bytes) down: the callee saved pairs
// used (push), Y when the function has slots, stack arguments or the
// outgoing area, then F bytes: the slots above the outgoing arguments at
// Y + 1. Y = SP after the prologue; SP is written with interrupts off.
void AVR::finalize(MFunc& f) {
  Vec<u32> uses, defs;
  bool clob, inArgs = false;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if ((m.flags & MF_DBG) || m.op == P_ENTRY)
        continue;
      inArgs |= (m.flags & MF_INARG) != 0;
      uses.clear();
      defs.clear();
      operands(m, uses, defs, clob);
      for (u32 r : defs)
        if (ri.calleeSaved.has(r))
          f.usedRegs.set(r);
    }
  i64 off = f.outArgs;
  for (MSlot& s : f.slots) {
    s.offset = off;
    off += s.size;
  }
  i64 F = off;
  if (F > 0x7fff)
    fatal("stack frame of '%s' too large", S(f.name));
  bool fp = F || inArgs;
  Vec<u32> saved;
  for (u32 p = 1; p <= 8; p++)
    if (f.usedRegs.has(p))
      saved.push(p);
  if (fp)
    saved.push(Y);
  i64 N = 2 * (i64)saved.n;
  f.frameSize = F + N;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_FRAME)
        m.imm += 1 + f.slots[m.sym].offset;
      else if (m.flags & MF_INARG)
        m.imm += F + N + 4;
      m.flags &= MF_HERE | MF_DBG | MF_DATA;
    }
  if (!saved.n)
    return;
  Vec<u8> need;
  computeFrameNeedRegs(f, ~0u, saved, nullptr, need);
  Vec<MInst> pro, epi;
  for (u32 p : saved) {
    MInst &a = pushP(pro, PUSH), b = mP(PUSH);
    a.imm = lo(p);
    b.imm = hi(p);
    pro.push(b);
  }
  if (fp) {
    MInst& e = pushP(pro, ENTER);
    e.imm = F;
    MInst& l = pushP(epi, LEAVE);
    l.imm = F;
  }
  for (u32 k = saved.n; k-- > 0;) {
    MInst &a = pushP(epi, POP), b = mP(POP);
    a.imm = hi(saved[k]);
    b.imm = lo(saved[k]);
    epi.push(b);
  }
  insertFrame(f, pro, epi, P_RET, P_TAIL, need);
}

namespace {

// brbs/brbc bit and polarity of each condition
static const u8 condBit[] = {1, 1, 0, 0, 4, 4};

struct AVREmitter : Emitter {
  AVREmitter(MFunc& fn, Obj& ob) : Emitter(fn, ob) {}

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == BCC; }
  void invert(MInst& m) override { m.imm ^= 1; }
  u32 funcAlign() override { return 2; }
  u32 codeAlign() override { return 2; }
  void nops(u32 bytes) override {
    for (u32 k = 0; k < bytes; k += 2)
      b16(0);
  }
  // brxx within 64 words, else the inverted branch over rjmp (2K words) or jmp
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == P_J)
      return d - 2 >= -4096 && d - 2 < 4096 ? 0 : 1;
    if (d - 2 >= -128 && d - 2 < 128)
      return 0;
    return d - 4 >= -4096 && d - 4 < 4096 ? 1 : 2;
  }

  // two-register forms: op | r(4) << 5 | d << 4 | r(3:0)
  RIVR_NOINLINE void rr(u32 op, u32 d, u32 r) { b16(op | (r & 16) << 5 | d << 4 | (r & 15)); }
  void add(u32 d, u32 r) { rr(0x0C00, d, r); }
  void adc(u32 d, u32 r) { rr(0x1C00, d, r); }
  void sub(u32 d, u32 r) { rr(0x1800, d, r); }
  void sbc(u32 d, u32 r) { rr(0x0800, d, r); }
  void andr(u32 d, u32 r) { rr(0x2000, d, r); }
  void orr(u32 d, u32 r) { rr(0x2800, d, r); }
  void eor(u32 d, u32 r) { rr(0x2400, d, r); }
  void mov(u32 d, u32 r) {
    if (d != r)
      rr(0x2C00, d, r);
  }
  void cp(u32 d, u32 r) { rr(0x1400, d, r); }
  void cpc(u32 d, u32 r) { rr(0x0400, d, r); }
  void mul(u32 d, u32 r) { rr(0x9C00, d, r); }
  void movw(u32 dp, u32 sp) {
    if (dp != sp)
      b16(0x0100 | dp << 4 | sp);
  }
  // register and 8-bit immediate, r16-r31
  RIVR_NOINLINE void ri8(u32 op, u32 d, u32 k) { b16(op | (k & 0xf0) << 4 | (d - 16) << 4 | (k & 15)); }
  void ldi(u32 d, u32 k) { ri8(0xE000, d, k & 0xff); }
  void one(u32 op, u32 d) { b16(0x9400 | d << 4 | op); }
  void com(u32 d) { one(0, d); }
  void neg(u32 d) { one(1, d); }
  void inc(u32 d) { one(3, d); }
  void asr(u32 d) { one(5, d); }
  void lsr(u32 d) { one(6, d); }
  void ror(u32 d) { one(7, d); }
  void dec(u32 d) { one(10, d); }
  void in(u32 d, u32 a) { b16(0xB000 | (a & 0x30) << 5 | d << 4 | (a & 15)); }
  void out(u32 a, u32 r) { b16(0xB800 | (a & 0x30) << 5 | r << 4 | (a & 15)); }
  // ldd/std through Y or Z (q 0-63)
  void ldd(u32 d, bool y, u32 q) { b16(0x8000 | (q & 0x20) << 8 | (q & 0x18) << 7 | d << 4 | (y ? 8 : 0) | (q & 7)); }
  void std_(bool y, u32 q, u32 r) { b16(0x8200 | (q & 0x20) << 8 | (q & 0x18) << 7 | r << 4 | (y ? 8 : 0) | (q & 7)); }
  void brbs(u32 s, i32 k, bool set) { b16((set ? 0xF000 : 0xF400) | ((u32)k & 0x7f) << 3 | s); }
  void br(u32 cc, i32 k) { brbs(condBit[cc], k, !(cc & 1)); }
  void rjmp(i32 k) { b16(0xC000 | ((u32)k & 0xfff)); }
  bool upper(u32 p) { return p >= 8; }

  // ldi into r30 (r31) with a relocation of the immediate
  void ldiRel(u32 d, u16 kind, u8 skind, u32 sym, i64 addend) {
    reloc(kind, skind, sym, addend);
    ldi(d, 0);
  }
  // Z = p + k (any pair)
  RIVR_NOINLINE void zAdd(u32 p, i64 k) {
    movw(Z, p);
    if (!k)
      return;
    u32 v = (u32)(-k) & 0xffff;
    ri8(0x5000, 30, v & 0xff);  // subi
    ri8(0x4000, 31, v >> 8);    // sbci
  }
  // the pair of a constant: ldi where it can, else through Z
  RIVR_NOINLINE void li(u32 d, i64 v) {
    u32 l = (u32)v & 0xff, h = (u32)v >> 8 & 0xff;
    if (upper(d)) {
      ldi(lo(d), l);
      ldi(hi(d), h);
      return;
    }
    if (!l && !h) {
      mov(lo(d), 1);
      mov(hi(d), 1);
      return;
    }
    ldi(30, l);
    ldi(31, h);
    movw(d, Z);
  }
  // d op= k on each byte with a register form (and, or, eor), through r30
  RIVR_NOINLINE void byteImm(u32 op, u32 riOp, u32 d, i64 k) {
    for (u32 j = 0; j < 2; j++) {
      u32 r = j ? hi(d) : lo(d), x = (u32)k >> (8 * j) & 0xff;
      if ((op == 0x2000 && x == 0xff) || (op != 0x2000 && x == 0))
        continue;
      if (op == 0x2000 && x == 0) {
        mov(r, 1);
        continue;
      }
      if (op == 0x2400 && x == 0xff) {
        com(r);
        continue;
      }
      if (riOp && upper(d)) {
        ri8(riOp, r, x);
        continue;
      }
      ldi(30, x);
      rr(op, r, 30);
    }
  }
  RIVR_NOINLINE void addImm(u32 d, i64 k) {
    u32 v = (u32)k & 0xffff;
    if (!v)
      return;
    i32 s = (i16)v;
    if (d >= 12 && s > 0 && s < 64) {
      b16(0x9600 | (s & 0x30) << 2 | (d - 12) << 4 | (s & 15));
      return;
    }
    if (d >= 12 && s < 0 && s > -64) {
      b16(0x9700 | (-s & 0x30) << 2 | (d - 12) << 4 | (-s & 15));
      return;
    }
    if (upper(d)) {
      u32 n = (0 - v) & 0xffff;
      ri8(0x5000, lo(d), n & 0xff);
      ri8(0x4000, hi(d), n >> 8);
      return;
    }
    ldi(30, v & 0xff);
    ldi(31, v >> 8);
    add(lo(d), 30);
    adc(hi(d), 31);
  }

  // a memory access of size bytes at m's address: ldd/std through Y or Z,
  // Z set from the base and moved for displacements beyond 63
  RIVR_NOINLINE void access(const MInst& m, u32 size, bool store, u32 reg, bool zero) {
    u32 x = store ? 0 : 1;
    if (m.flags & MF_DATA) {
      for (u32 j = 0; j < size; j++) {
        u32 r = zero ? 1 : j ? hi(reg)
                             : lo(reg);
        b16((store ? 0x9200 : 0x9000) | r << 4);
        reloc(REL_ABS16, RS_DATA, m.sym, m.imm + j);
        b16(0);
      }
      return;
    }
    u32 base = m.r[x];
    i64 q = m.imm;
    bool y = base == Y && q >= 0 && q + size - 1 <= 63;
    if (!y) {
      bool fits = q >= 0 && q + size - 1 <= 63;
      zAdd(base, fits ? 0 : q);
      if (!fits)
        q = 0;
    }
    for (u32 j = 0; j < size; j++) {
      u32 r = zero ? 1 : j ? hi(reg)
                           : lo(reg);
      if (store)
        std_(y, (u32)q + j, r);
      else
        ldd(r, y, (u32)q + j);
    }
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    u32 d = m.r[0], a = m.r[1], b = m.r[2];
    enum : u8 { EF_RR2 = 1,
                EF_CMP,
                EF_BIMM };
    static constexpr EncTable<OP_COUNT> encTab = {
        {ADD, 0x0C00u | 0x1C00u << 16, EF_RR2},
        {SUB, 0x1800u | 0x0800u << 16, EF_RR2},
        {AND, 0x2000u | 0x2000u << 16, EF_RR2},
        {OR, 0x2800u | 0x2800u << 16, EF_RR2},
        {EOR, 0x2400u | 0x2400u << 16, EF_RR2},
        {CMP, 0x1400u | 0x0400u << 16, EF_CMP},
        {ANDI, 0x2000u | 0x7000u << 16, EF_BIMM},
        {ORI, 0x2800u | 0x6000u << 16, EF_BIMM},
        {EORI, 0x2400u, EF_BIMM},
    };
    if (m.op < OP_COUNT && encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (encTab.fmt[m.op]) {
      case EF_RR2:
        rr(v & 0xffff, lo(d), lo(b));
        rr(v >> 16, hi(d), hi(b));
        break;
      case EF_CMP:
        rr(v & 0xffff, lo(d), lo(a));
        rr(v >> 16, hi(d), hi(a));
        break;
      case EF_BIMM: byteImm(v & 0xffff, v >> 16, d, m.imm); break;
      }
      return;
    }
    switch (m.op) {
    case ADDI: addImm(d, m.imm); break;
    case NEG:
      neg(hi(d));
      neg(lo(d));
      sbc(hi(d), 1);
      break;
    case COM:
      com(lo(d));
      com(hi(d));
      break;
    case SEXT8:
      mov(hi(d), lo(d));
      add(hi(d), hi(d));
      sbc(hi(d), hi(d));
      break;
    case ZEXT8: mov(hi(d), 1); break;
    case SWAPB:
      mov(0, lo(d));
      mov(lo(d), hi(d));
      mov(hi(d), 0);
      break;
    // whole bytes by moves, then single bits
    case LSLI:
    case LSRI:
    case ASRI: {
      u32 n = (u32)m.imm & 15;
      if (n >= 8) {
        if (m.op == LSLI) {
          mov(hi(d), lo(d));
          mov(lo(d), 1);
        } else {
          mov(lo(d), hi(d));
          if (m.op == LSRI)
            mov(hi(d), 1);
          else {
            add(hi(d), hi(d));
            sbc(hi(d), hi(d));
          }
        }
        for (n -= 8; n; n--)
          if (m.op == LSLI)
            add(hi(d), hi(d));
          else if (m.op == LSRI)
            lsr(lo(d));
          else
            asr(lo(d));
        break;
      }
      for (; n; n--) {
        if (m.op == LSLI) {
          add(lo(d), lo(d));
          adc(hi(d), hi(d));
        } else {
          if (m.op == LSRI)
            lsr(hi(d));
          else
            asr(hi(d));
          ror(lo(d));
        }
      }
      break;
    }
    // a loop of single bits, the count modulo 16 in r30
    case LSL:
    case LSR:
    case ASR:
      mov(30, lo(b));
      ri8(0x7000, 30, 15);
      rjmp(2);
      if (m.op == LSL) {
        add(lo(d), lo(d));
        adc(hi(d), hi(d));
      } else {
        if (m.op == LSR)
          lsr(hi(d));
        else
          asr(hi(d));
        ror(lo(d));
      }
      dec(30);
      brbs(2, -4, false);  // brpl
      break;
    // the products of the bytes into Z, r1 cleared after
    case MUL:
      mul(lo(a), lo(b));
      movw(Z, P0);
      mul(lo(a), hi(b));
      add(31, 0);
      mul(hi(a), lo(b));
      add(31, 0);
      eor(1, 1);
      movw(d, Z);
      break;
    // bytes 1-3 of the product d * b: byte 1 in r30 for its carry, the
    // high word in r31 and lo(d) once that byte of d is used
    case MULHU:
      eor(31, 31);
      mul(lo(d), lo(b));
      mov(30, 1);
      mul(lo(d), hi(b));
      add(30, 0);
      adc(31, 1);
      mul(hi(d), lo(b));
      eor(lo(d), lo(d));
      add(30, 0);
      adc(31, 1);
      adc(lo(d), lo(d));
      mul(hi(d), hi(b));
      add(31, 0);
      adc(lo(d), 1);
      mov(hi(d), lo(d));
      mov(lo(d), 31);
      eor(1, 1);
      break;
    case CMPI: {
      u32 l = (u32)m.imm & 0xff, h = (u32)m.imm >> 8 & 0xff;
      if (!l && !h) {
        cp(lo(d), 1);
        cpc(hi(d), 1);
        break;
      }
      if (upper(d)) {
        ri8(0x3000, lo(d), l);  // cpi
        if (!h)
          cpc(hi(d), 1);
        else {
          ldi(31, h);
          cpc(hi(d), 31);
        }
        break;
      }
      ldi(30, l);
      ldi(31, h);
      cp(lo(d), 30);
      cpc(hi(d), 31);
      break;
    }
    case SETCC:
      ldi(30, 1);
      br(m.aux, 1);
      ldi(30, 0);
      mov(lo(d), 30);
      mov(hi(d), 1);
      break;
    case BCC: {
      i64 dist = dest(m) - here;
      if (st == 0) {
        br((u32)m.imm, (i32)((dist - 2) >> 1));
        break;
      }
      br((u32)m.imm ^ 1, st == 1 ? 1 : 2);
      if (st == 1)
        rjmp((i32)((dist - 4) >> 1));
      else
        jmpTo(m.sym);
      break;
    }
    case P_J:
      if (st == 0)
        rjmp((i32)((dest(m) - here - 2) >> 1));
      else
        jmpTo(m.sym);
      break;
    case LI: li(d, m.imm); break;
    case LA:
    case LAF: {
      u8 sk = m.op == LAF ? RS_FUNC : RS_DATA;
      u16 kl = m.op == LAF ? REL_PM_LO8 : REL_LO8, kh = m.op == LAF ? REL_PM_HI8 : REL_HI8;
      u32 t = upper(d) ? d : Z;
      ldiRel(lo(t), kl, sk, m.sym, m.imm);
      ldiRel(hi(t), kh, sk, m.sym, m.imm);
      movw(d, t);
      break;
    }
    case LASLOT:
      if (upper(d)) {
        movw(d, Y);
        addImm(d, m.imm);
        break;
      }
      zAdd(Y, m.imm);
      movw(d, Z);
      break;
    case LD8U:
      access(m, 1, false, d, false);
      mov(hi(d), 1);
      break;
    case LD8S:
      access(m, 1, false, d, false);
      mov(hi(d), lo(d));
      add(hi(d), hi(d));
      sbc(hi(d), hi(d));
      break;
    case LD16: access(m, 2, false, d, false); break;
    case ST8:
    case ST16: access(m, m.op == ST8 ? 1 : 2, true, m.r[(m.flags & MF_DATA) ? 0 : 1], false); break;
    case STZ8:
    case STZ16: access(m, m.op == STZ8 ? 1 : 2, true, 0, true); break;
    // the entry's offset from the table (in the code memory, at T =
    // function + block offset) through elpm, the target (T + offset) / 2
    case JTAB: {
      i64 t = boff[m.sym];
      ldiRel(30, REL_HH8, RS_FUNC, f.index, t);
      mov(0, 30);
      movw(d, a);
      add(lo(d), lo(d));
      adc(hi(d), hi(d));
      add(lo(d), lo(d));
      adc(hi(d), hi(d));
      ldiRel(30, REL_LO8, RS_FUNC, f.index, t);
      ldiRel(31, REL_HI8, RS_FUNC, f.index, t);
      add(30, lo(d));
      adc(31, hi(d));
      adc(0, 1);
      out(IO_RAMPZ, 0);
      b16(0x9007 | lo(d) << 4);  // elpm lo, Z+
      b16(0x9006 | hi(d) << 4);  // elpm hi, Z
      asr(hi(d));
      ror(lo(d));
      ldiRel(30, REL_PM_LO8, RS_FUNC, f.index, t);
      ldiRel(31, REL_PM_HI8, RS_FUNC, f.index, t);
      add(30, lo(d));
      adc(31, hi(d));
      b16(0x9409);  // ijmp
      break;
    }
    case RDSP:
      in(lo(d), IO_SPL);
      in(hi(d), IO_SPH);
      break;
    case PUSH: b16(0x920F | (u32)m.imm << 4); break;
    case POP: b16(0x900F | (u32)m.imm << 4); break;
    case ENTER:
    case LEAVE: {
      i64 F = m.imm;
      if (m.op == ENTER) {
        in(28, IO_SPL);
        in(29, IO_SPH);
      }
      if (!F)
        break;
      if (F < 64)
        b16((m.op == ENTER ? 0x9700 : 0x9600) | (F & 0x30) << 2 | 2 << 4 | (F & 15));  // sbiw/adiw r28
      else {
        u32 v = (u32)(m.op == ENTER ? F : -F) & 0xffff;
        ri8(0x5000, 28, v & 0xff);
        ri8(0x4000, 29, v >> 8);
      }
      in(0, IO_SREG);
      b16(0x94F8);  // cli
      out(IO_SPH, 29);
      out(IO_SREG, 0);
      out(IO_SPL, 28);
      break;
    }
    case P_MV: movw(d, a); break;
    case P_CALL:
      reloc(REL_CALL, RS_FUNC, m.sym);
      b16(0x940E);
      b16(0);
      break;
    case P_CALLR:
      movw(Z, d);
      b16(0x9509);
      break;  // icall
    case P_TAIL:
      reloc(REL_CALL, RS_FUNC, m.sym);
      b16(0x940C);
      b16(0);
      break;
    case P_RET: b16(0x9508); break;
    case P_ENTRY: break;
    default: fatal("internal: cannot encode '%s'", m.op < OP_COUNT ? nthStr(names, m.op) : "?");
    }
  }
  // jmp to block sym of this function, absolute
  void jmpTo(u32 sym) {
    reloc(REL_CALL, RS_FUNC, f.index, boff[sym]);
    b16(0x940C);
    b16(0);
  }
};

}  // namespace

void AVR::emit(MFunc& f, Obj& o) {
  AVREmitter e(f, o);
  e.run();
}

// At the reset vector: r1 zero, interrupts off, SP at the end of the SRAM,
// the data image copied from the code memory (elpm) and the rest zeroed,
// main called; its exit code (low byte) goes to USART1, then the core sleeps.
void AVR::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  o.startOff = o.text.n;
  auto w = [&](u32 v) { putN(o.text, v, 2, false); };
  auto ldiK = [&](u32 d, u32 k) { w(0xE000 | (k & 0xf0) << 4 | (d - 16) << 4 | (k & 15)); };
  auto ldiL = [&](u32 d, u16 kind, u32 sym) { o.relocs.push(Reloc{o.text.n, kind, RS_LAYOUT, sym, 0}); ldiK(d, 0); };
  w(0x2411);  // clr r1
  w(0xBE1F);  // out SREG, r1
  ldiK(28, RAMEND & 0xff);
  ldiK(29, RAMEND >> 8);
  w(0xBFDE);
  w(0xBFCD);  // out SPH, r29; out SPL, r28
  ldiL(26, REL_LO8, LS_DATA);
  ldiL(27, REL_HI8, LS_DATA);
  ldiL(30, REL_LO8, LS_LOAD);
  ldiL(31, REL_HI8, LS_LOAD);
  ldiL(16, REL_HH8, LS_LOAD);
  w(0xBF0B);  // out RAMPZ, r16
  ldiL(24, REL_LO8, LS_BSS);
  ldiL(25, REL_HI8, LS_BSS);
  w(0xC002);  // rjmp 2f
  w(0x9007);  // 1: elpm r0, Z+
  w(0x920D);  // st X+, r0
  w(0x17A8);
  w(0x07B9);  // 2: cp r26, r24; cpc r27, r25
  w(0xF7D9);  // brne 1b
  ldiL(24, REL_LO8, LS_END);
  ldiL(25, REL_HI8, LS_END);
  w(0xC001);  // rjmp 4f
  w(0x921D);  // 3: st X+, r1
  w(0x17A8);
  w(0x07B9);  // 4: cp r26, r24; cpc r27, r25
  w(0xF7E1);  // brne 3b
  o.relocs.push(Reloc{o.text.n, REL_CALL, RS_FUNC, mainIdx, 0});
  w(0x940E);
  w(0);  // call main
  // the low byte of the result: r24 (word), r22 (32 bits), r18 (64 bits)
  if (mainTy == IT_VOID) {
    ldiK(16, 0);
  } else {
    u32 r = mainTy == IT_I32 ? 22 : mainTy == IT_I64 ? 18
                                                     : 24;
    w(0x2C00 | (r & 16) << 5 | 16 << 4 | (r & 15));  // mov r16, r
  }
  ldiK(17, 8);  // TXEN1
  w(0x9310);
  w(UCSR1B);  // sts UCSR1B, r17
  w(0x9300);
  w(UDR1);    // sts UDR1, r16
  w(0x94F8);  // cli
  ldiK(17, 1);
  w(0xBF13);  // out SMCR, r17: sleep enabled, idle
  w(0x9588);  // 5: sleep
  w(0xCFFE);  // rjmp 5b
  o.startSize = o.text.n - o.startOff;
}

// immediates of ldi-type instructions, call/jmp word addresses, lds/sts
// addresses; data addresses are the low 16 bits (the SRAM)
void AVR::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u8* p = &o.text[r.off];
  if (r.kind == REL_CALL) {
    u64 k = S >> 1;
    if (S & 1 || k >= 1u << 22)
      fatal("call relocation out of range");
    setN(p, getN(p, 2, false) | (k >> 17 & 31) << 4 | (k >> 16 & 1), 2, false);
    setN(p + 2, k & 0xffff, 2, false);
    return;
  }
  if (r.kind == REL_ABS16) {
    setN(p, S & 0xffff, 2, false);
    return;
  }
  u32 k = 0;
  switch (r.kind) {
  case REL_LO8: k = (u32)S; break;
  case REL_HI8: k = (u32)(S >> 8); break;
  case REL_HH8: k = (u32)(S >> 16); break;
  case REL_LO8_NEG: k = (u32)(0 - S); break;
  case REL_HI8_NEG: k = (u32)((0 - S) >> 8); break;
  case REL_PM_LO8: k = (u32)(S >> 1); break;
  case REL_PM_HI8: k = (u32)(S >> 9); break;
  default: fatal("internal: bad avr relocation");
  }
  k &= 0xff;
  setN(p, (getN(p, 2, false) & 0xF0F0) | (k & 0xf0) << 4 | (k & 15), 2, false);
}

// R_AVR_CALL, R_AVR_16, R_AVR_LO8_LDI, _HI8_, _HH8_, _NEG and _PM forms
void AVR::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  static const u32 types[] = {18, 4, 6, 7, 8, 9, 10, 12, 13};
  if (r.skind == RS_LAYOUT)
    fatal("avr: objects with a startup stub are not supported yet");
  out.push(ElfReloc{r.off, types[r.kind], 0, false});
}

u64 AVR::addrWord(u64 S, u8 skind) { return (skind == RS_DATA ? S : S >> 1) & 0xffff; }

const char* AVR::opName(u16 op) { return nthStr(names, op); }

const char* AVR::regName(u32 r, char* buf) {
  if (r == Y)
    snprintf(buf, REG_NAME_SIZE, "Y");
  else if (r == Z)
    snprintf(buf, REG_NAME_SIZE, "Z");
  else if (r == X)
    snprintf(buf, REG_NAME_SIZE, "X");
  else if (r < 16)
    snprintf(buf, REG_NAME_SIZE, "r%u", lo(r));
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 AVR::symKind(u16 op) {
  if (op == P_J || op == BCC || op == JTAB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_TAIL || op == LAF)
    return SYM_FUNC;
  if (op == LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace avr

Target* targetAVR() { return new avr::AVR(); }
