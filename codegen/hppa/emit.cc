// rivr - PA-RISC frame layout, delay slots, branch relaxation and binary encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Encodings after the PA-RISC 1.1 Architecture and Instruction Set
// Reference Manual (HP, 3rd edition 1994) and, for PA 2.0, the bit fields
// of GNU binutils' opcode/hppa.h and QEMU's target/hppa/insns.decode;
// checked against GNU as and objdump for hppa64-linux-gnu.
#include "hppa.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace hppa {

static constexpr char names[] =
    "add\0"
    "sub\0"
    "and\0"
    "or\0"
    "xor\0"
    "andcm\0"
    "sh1add\0"
    "sh2add\0"
    "sh3add\0"
    "ldo\0"
    "ldi\0"
    "subi\0"
    "addi\0"
    "addc\0"
    "subb\0"
    "shli\0"
    "shrli\0"
    "shrai\0"
    "extru\0"
    "extrs\0"
    "depi0\0"
    "depi1\0"
    "dep\0"
    "depi\0"
    "rotri\0"
    "shlv\0"
    "shrlv\0"
    "shrav\0"
    "rotrv\0"
    "rotlv\0"
    "bswap16\0"
    "bswap32\0"
    "bswap64\0"
    "hadd\0"
    "hsub\0"
    "hshl\0"
    "hshr\0"
    "permh\0"
    "hsplat\0"
    "setc\0"
    "setci\0"
    "sel\0"
    "abs\0"
    "cmpb\0"
    "cmpib\0"
    "addib\0"
    "ldb\0"
    "ldh\0"
    "ldw\0"
    "ldd\0"
    "stb\0"
    "sth\0"
    "stw\0"
    "std\0"
    "fldw\0"
    "fldd\0"
    "fstw\0"
    "fstd\0"
    "fadd\0"
    "fsub\0"
    "fmpy\0"
    "fdiv\0"
    "fabs\0"
    "fsqrt\0"
    "fneg\0"
    "fmpyfadd\0"
    "fmpynfadd\0"
    "fcnv\0"
    "xmpyu\0"
    "divs\0"
    "divu\0"
    "rems\0"
    "remu\0"
    "fset\0"
    "fbr\0"
    "prefetch\0"
    "copy\0"
    "fcpy\0"
    "la\0"
    "laf\0"
    "lab\0"
    "b\0"
    "bv\0"
    "bl\0"
    "blr\0"
    "tail\0"
    "ret\0"
    "entry\0"
    "syscall\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");

static bool fits14(i64 v) { return v >= -8192 && v <= 8191; }
static bool fits5(i64 v) { return v >= -16 && v <= 15; }
static bool fits12(i64 d) { return d >= -8192 && d <= 8188; }  // conditional branches, in bytes
static bool fits17(i64 d) { return d >= -262144 && d <= 262140; }
static bool fits22(i64 d) { return d >= -8388608 && d <= 8388604; }

// immediates are "low sign extended": the sign in the field's lowest bit
static u32 im14(i64 d) { return ((u32)d & 0x1fff) << 1 | (d < 0 ? 1u : 0u); }
static u32 im11(i64 d) { return ((u32)d & 0x3ff) << 1 | (d < 0 ? 1u : 0u); }
static u32 im5(i64 d) { return ((u32)d & 0xf) << 1 | (d < 0 ? 1u : 0u); }
// the left 21 and right 11 bits of a word (field selectors L' and R')
static u32 lsel(i64 v) { return (u32)v >> 11; }
static u32 rsel(i64 v) { return (u32)v & 0x7ff; }
// the 21-bit immediate of ldil and addil
static u32 a21(u32 v) {
  return (v >> 20 & 1) | (v >> 9 & 0x7ff) << 1 | (v >> 7 & 3) << 14 | (v >> 2 & 0x1f) << 16 | (v & 3) << 12;
}
// word displacements of branches: 22 bits (b,l), 17 bits (bl, ble) and 12 bits (cmpb)
static u32 w22(i64 disp) {
  u32 w = (u32)(disp >> 2);
  return (w >> 21 & 1) | (w >> 11 & 0x3ff) << 16 | (w >> 10 & 1) << 2 | (w & 0x3ff) << 3;
}
static u32 w17(i64 disp) {
  u32 w = (u32)(disp >> 2);
  return (w >> 16 & 1) | (w >> 11 & 0x1f) << 16 | (w >> 10 & 1) << 2 | (w & 0x3ff) << 3;
}
static u32 w12(i64 disp) {
  u32 w = (u32)(disp >> 2);
  return (w >> 11 & 1) | (w >> 10 & 1) << 2 | (w & 0x3ff) << 3;
}

// arithmetic and logical: t = r1 op r2, with a condition cf (d: of doublewords)
enum Ext6 : u32 { X_ANDCM = 0x00,
                  X_AND = 0x08,
                  X_OR = 0x09,
                  X_XOR = 0x0a,
                  X_SUB = 0x10,
                  X_DS = 0x11,
                  X_SUBB = 0x14,
                  X_ADD = 0x18,
                  X_ADDC = 0x1c,
                  X_CMPCLR = 0x22,
                  X_ADDL = 0x28,
                  X_SH1ADDL = 0x29 };
static u32 arith(u32 ext, u32 r1, u32 r2, u32 t, u32 cf = 0) { return 0x08000000u | r2 << 21 | r1 << 16 | cf << 12 | ext << 6 | t; }
static u32 cf(u32 c) { return (1 + (c & 15) / 2) << 1 | (c & 1); }
static u32 dbit(u32 c, u32 at) { return c & C_DW ? 1u << at : 0; }
static u32 negate(u32 c) { return c ^ 1; }
static u32 commute(u32 c) {
  static const Cond t[] = {C_EQ, C_NE, C_GT, C_LE, C_GE, C_LT, C_GTU, C_LEU, C_GEU, C_LTU};
  return t[c & 15] | (c & C_DW);
}
static const u32 NOP = 0x08000240;  // or r0, r0, r0
static u32 copy(u32 s, u32 d) { return arith(X_OR, s, 0, d); }
static u32 ldo(u32 b, u32 t, i64 d) { return 0x34000000u | b << 21 | t << 16 | im14(d); }
static u32 ldil(u32 t, i64 v) { return 0x20000000u | t << 21 | a21(lsel(v)); }
static u32 addil(u32 r, i64 v) { return 0x28000000u | r << 21 | a21(lsel(v)); }
static u32 memop(u32 op, u32 b, u32 r, i64 d) { return op << 26 | b << 21 | r << 16 | im14(d); }
static u32 extr(bool se, u32 r, u32 t, u32 pos, u32 len) { return 0xd0001800u | r << 21 | t << 16 | (u32)se << 10 | pos << 5 | ((32 - len) & 31); }
static u32 vextr(bool se, u32 r, u32 t, u32 len) { return 0xd0001000u | r << 21 | t << 16 | (u32)se << 10 | ((32 - len) & 31); }
static u32 dep(bool keep, u32 r, u32 t, u32 pos, u32 len) { return 0xd4000800u | t << 21 | r << 16 | (u32)keep << 10 | (31 - pos) << 5 | ((32 - len) & 31); }
static u32 vdep(bool keep, u32 r, u32 t, u32 len) { return 0xd4000000u | t << 21 | r << 16 | (u32)keep << 10 | ((32 - len) & 31); }
static u32 depi(bool keep, i64 i, u32 t, u32 pos, u32 len) { return 0xd4001800u | t << 21 | im5(i) << 16 | (u32)keep << 10 | (31 - pos) << 5 | ((32 - len) & 31); }
// (r1:r2) >> sa, the low word
static u32 shd(u32 r1, u32 r2, u32 sa, u32 t) { return 0xd0000800u | r2 << 21 | r1 << 16 | (31 - sa) << 5 | t; }
static u32 vshd(u32 r1, u32 r2, u32 t) { return 0xd0000000u | r2 << 21 | r1 << 16 | t; }
static u32 mtsar(u32 r) { return 0x01600000u | r << 16 | 0xc2u << 5; }
static u32 subi(i64 i, u32 r, u32 t) { return 0x94000000u | r << 21 | t << 16 | im11(i); }
static u32 cmpiclr(u32 c, i64 i, u32 r, u32 t) { return 0x90000000u | r << 21 | t << 16 | cf(c) << 12 | dbit(c, 11) | im11(i); }
static u32 bl(u32 t, i64 disp, bool n) { return 0xe8000000u | t << 21 | w17(disp) | (u32)n << 1; }
static u32 bv(u32 x, u32 b, bool n) { return 0xe8000000u | b << 21 | x << 16 | 6u << 13 | (u32)n << 1; }
static u32 ble(u32 b, u32 sr, i64 off) { return 0xe4000000u | b << 21 | w17(off) | ((sr & 3) << 1 | sr >> 2) << 13; }
// compare and branch: a cond b, a cond imm (the condition on imm - a,
// commuted); doubleword ones: cmpb,* and cmpib,* (whose c field has
// no <<= and >>, 4 for << encoded as 0)
static u32 cmpb(u32 c, u32 a, u32 b, i64 disp, bool n) {
  u32 op = c & C_DW ? (c & 1 ? 0xbc000000u : 0x9c000000u) : (c & 1 ? 0x88000000u : 0x80000000u);
  return op | b << 21 | a << 16 | (1 + (c & 15) / 2) << 13 | w12(disp) | (u32)n << 1;
}
static u32 cmpib(u32 c, u32 a, i64 imm, i64 disp, bool n) {
  c = commute(c);
  u32 k = 1 + (c & 15) / 2;
  if (c & C_DW) {
    if (k > 4)
      fatal("internal: cmpib,* without that condition");
    return 0xec000000u | a << 21 | im5(imm) << 16 | (c & 1) << 15 | (k & 3) << 13 | w12(disp) | (u32)n << 1;
  }
  return (c & 1 ? 0x8c000000u : 0x84000000u) | a << 21 | im5(imm) << 16 | k << 13 | w12(disp) | (u32)n << 1;
}
// t = r, branching on r's shift/extract condition c (6: >=)
static u32 movb(u32 c, u32 r, u32 t, i64 disp, bool n) { return 0xc8000000u | t << 21 | r << 16 | c << 13 | w12(disp) | (u32)n << 1; }
// branch on bit p (big-endian numbering) of r: ge for a clear bit
static u32 bb(bool ge, u32 r, u32 p, i64 disp, bool n) { return 0xc4004000u | p << 21 | r << 16 | (u32)ge << 15 | w12(disp) | (u32)n << 1; }

// PA 2.0 doubleword shifts, extracts and deposits: big-endian positions
// 0-63, lengths 1-64 (6-bit fields split as in binutils' | and ~ operands)
static u32 len6(u32 len) { return (len - 1) ^ 31; }
static u32 shrpd(u32 r1, u32 r2, u32 sa, u32 t) {
  u32 c = 63 - sa;
  return 0xd0000400u | r2 << 21 | r1 << 16 | (c >> 5) << 11 | (c & 31) << 5 | t;
}
static u32 vshrpd(u32 r1, u32 r2, u32 t) { return 0xd0000200u | r2 << 21 | r1 << 16 | t; }
static u32 extrd(bool se, u32 r, u32 t, u32 pos, u32 len) {
  u32 l = len6(len);
  return 0xd8000000u | r << 21 | t << 16 | (l >> 5) << 12 | (pos >> 5) << 11 | (u32)se << 10 | (pos & 31) << 5 | (l & 31);
}
static u32 vextrd(bool se, u32 r, u32 t, u32 len) {
  u32 l = len6(len);
  return 0xd0001200u | r << 21 | t << 16 | (u32)se << 10 | (l >> 5) << 8 | (l & 31);
}
static u32 depd(bool keep, u32 r, u32 t, u32 pos, u32 len) {
  u32 l = len6(len), c = 63 - pos;
  return 0xf0000000u | t << 21 | r << 16 | (l >> 5) << 12 | (c >> 5) << 11 | (u32)keep << 10 | (c & 31) << 5 | (l & 31);
}
static u32 vdepd(bool keep, u32 r, u32 t, u32 len) {
  u32 l = len6(len);
  return 0xd4000200u | t << 21 | r << 16 | (u32)keep << 10 | (l >> 5) << 8 | (l & 31);
}
static u32 depdi(bool keep, i64 i, u32 t, u32 pos, u32 len) {
  u32 l = len6(len), c = 63 - pos;
  return 0xf4000000u | t << 21 | im5(i) << 16 | (l >> 5) << 12 | (c >> 5) << 11 | (u32)keep << 10 | (c & 31) << 5 | (l & 31);
}
static u32 mtsarcm(u32 r) { return 0x01600000u | r << 16 | 0xc6u << 5; }
static u32 mfia(u32 t) { return 0x000014a0u | t; }
static u32 bl22(i64 disp, bool n) { return 0xe800a000u | w22(disp) | (u32)n << 1; }  // b,l to rp
static u32 bve(u32 b, bool n) { return 0xe800d000u | b << 21 | (u32)n << 1; }
static u32 bvel(u32 b) { return 0xe800f000u | b << 21; }  // bve,l (b),rp
// halfword lanes (PA-RISC 2.0 Architecture 7-57 to 7-64, 7-107): modular
// hadd and hsub (sat 3), permh of the digits c0 << 6 | c1 << 4 | c2 << 2 |
// c3, shifts (hshr: se 3 signed, 2 unsigned)
static u32 permh(u32 r, u32 c, u32 t) {
  return 0xf8000000u | r << 21 | r << 16 | (c >> 6 & 3) << 13 | (c >> 4 & 3) << 10 | (c >> 2 & 3) << 8 | (c & 3) << 6 | t;
}
static u32 hshl(u32 r, u32 sa, u32 t) { return 0xf8000000u | r << 16 | 0x22u << 10 | sa << 6 | t; }
static u32 hshr(bool se, u32 r, u32 sa, u32 t) { return 0xf8000000u | r << 21 | (0x32u | (u32)se) << 10 | sa << 6 | t; }
static u32 fr(u32 r) { return (r - F0) & 31; }
// long displacement doubleword loads and stores (multiples of 8), float
// ones (bit 1), and float words (multiples of 4, the right half in bit 1)
static u32 dmem(bool store, bool fl, u32 b, u32 r, i64 d) {
  return (store ? 0x70000000u : 0x50000000u) | b << 21 | (fl ? fr(r) : r) << 16 | ((u32)d & 0x1fff) >> 3 << 4 | (u32)fl << 1 | (d < 0 ? 1u : 0u);
}

// floating point, op 0x0c (singles in the left halves) and 0x0e (halves
// selectable; hppa64 keeps singles in the right halves)
static u32 fop3(u32 sub, u32 dbl, u32 a, u32 b, u32 t) { return 0x30000600u | fr(a) << 21 | fr(b) << 16 | sub << 13 | dbl << 11 | fr(t); }
static u32 fop0(u32 sub, u32 dbl, u32 a, u32 t) { return 0x30000000u | fr(a) << 21 | sub << 13 | dbl << 11 | fr(t); }
static u32 fcnv(u32 sub, u32 sf, u32 df, u32 a, u32 t) { return 0x30000200u | fr(a) << 21 | sub << 15 | df << 13 | sf << 11 | fr(t); }
static u32 fcmp(u32 dbl, u32 a, u32 b, u32 c) { return 0x30000400u | fr(a) << 21 | fr(b) << 16 | dbl << 11 | c; }
static u32 fop3r(u32 sub, u32 a, u32 b, u32 t) { return 0x38000600u | fr(a) << 21 | fr(b) << 16 | sub << 13 | 1u << 12 | 3u << 6 | fr(t); }
static u32 fop0r(u32 sub, u32 a, u32 t) { return 0x38000000u | fr(a) << 21 | sub << 13 | 3u << 6 | fr(t); }
static u32 fcnvr(u32 sub, u32 sf, u32 df, u32 a, u32 t) {
  return 0x38000200u | fr(a) << 21 | sub << 15 | df << 13 | sf << 11 | (sf ? 0 : 1u) << 7 | (df ? 0 : 1u) << 6 | fr(t);
}
// PA 2.0 fused multiply-add (op 0x2e): the addend's register number in
// bits 15-13 and 10-9, the halves of singles (r: the right ones) in 7, 12, 8, 6
static u32 fmpyfadd(u32 dbl, bool neg, bool r, u32 a, u32 b, u32 c, u32 t) {
  u32 h = r ? 1u << 12 | 1u << 8 | 1u << 7 | 1u << 6 : 0;
  return 0xb8000000u | fr(a) << 21 | fr(b) << 16 | (fr(c) >> 2) << 13 | dbl << 11 | (fr(c) & 3) << 9 | h | (u32)neg << 5 | fr(t);
}
// fcpy,sgl between halves (r: the right one)
static u32 fcpyh(u32 a, bool ra, u32 t, bool rt) { return 0x38004000u | fr(a) << 21 | (u32)ra << 7 | (u32)rt << 6 | fr(t); }
static u32 fcmpr(u32 a, u32 b, u32 c) { return 0x38000400u | fr(a) << 21 | fr(b) << 16 | 1u << 12 | 1u << 7 | c; }
static const u32 FTEST = 0x30002420;  // nullifies the next instruction if the compare held
// short displacement float loads and stores (5 bits); r: the right half
static u32 fmems(bool word, bool store, u32 b, i64 d, u32 r, bool right) {
  return (word ? 0x24001000u : 0x2c001000u) | (u32)store << 9 | b << 21 | im5(d) << 16 | (u32)right << 6 | fr(r);
}
// indexed ones, the index scaled by the size (,s) when shift
static u32 fmemx(bool word, bool store, u32 b, u32 x, u32 shift, u32 r, bool right) {
  return (word ? 0x24000000u : 0x2c000000u) | (u32)store << 9 | b << 21 | x << 16 | (shift ? 1u : 0u) << 13 | (u32)right << 6 | fr(r);
}
// PA 2.0 long displacement float words (14 bits, multiples of 4)
static u32 fwmem(bool store, u32 b, i64 d, u32 r, bool right) {
  return (store ? 0x7c000000u : 0x5c000000u) | b << 21 | fr(r) << 16 | ((u32)d & 0x1fff) >> 2 << 3 | (u32)right << 1 | (d < 0 ? 1u : 0u);
}

HPPA::HPPA(bool wide) : w64(wide) {
  name = w64 ? "hppa64" : "hppa";
  elfMachine = 15;                       // EM_PARISC
  elfOsabi = 3;                          // ELFOSABI_GNU, as GCC on hppa-linux
  elfFlags = w64 ? 0x00080214 : 0x0210;  // EFA_PARISC_2_0 | EF_PARISC_WIDE, EFA_PARISC_1_1
  bigEndian = true;
  is64 = w64;
  stackUp = true;
  dwarfSP = SP;
  dwarfRA = RP;
  cc = w64 ? CC_PA64 : CC_PA32;
  // hppa64: GCC callees extend narrow arguments themselves (extrd), callers
  // leave the upper bits; results come extended
  abiExt = w64 ? ABI_EXT_NONE : ABI_EXT_TYPE;
  // multiplication goes through the float unit (xmpyu): constant products
  // of few digits are shifts and adds. 32-bit: division by the divide step
  // helpers; hppa64: by the generic ones, and no addib (its conditions
  // change with the PSW W bit) for counted loops
  mulDigits = 5;
  shAdd = 0xe;  // shladd
  features = FT_MUL | FT_ROT32 | FT_BSWAP | FT_FSQRT | FT_FDIV | FT_SELECT | FT_INDEXED | FT_VEC | FT_ABS;
  // 8-bit SWAR bitwise logic in words (hppa64: doublewords); MAX-1/2 add halfword lanes
  vec.bytes = vec.align = w64 ? 8 : 4;
  vec.regs = 12;
  vec.caps[0] = VC_LOGIC;
  // ldwx/flddx unscaled or scaled by the size (,s), 14-bit integer displacements;
  // PA-RISC has no indexed integer stores; PA 1.1 float displacements are 5 bits
  // (PA 2.0 enables 14-bit aligned forms)
  addr.index(1, true);
  addr.noIntStoreIndex = true;
  addr.shifts[4] = addr.shifts[5] = addr.shifts[6] = 1;
  addr.dispLo = -8192;
  addr.dispHi = 8191;
  if (!w64) {
    addr.fpDispLo = -16;
    addr.fpDispHi = 15;
  }
  addr.intRegs = w64 ? 26 : 25;
  addr.fpRegs = 26;
  schedModel = "pa8000";
  // ,ma: post-modify by 5 bits
  addr.post = 0xff;
  addr.updLo = -16;
  addr.updHi = 15;
  // 32-bit word pairs carry in the PSW's C/B bits (add,c and sub,b)
  if (w64) {
    features |= FT_ROT64 | FT_CMP32;
    enableExt("all");
    features &= ~FT_PREFETCH;  // opt-in (--cpu +prefetch)
  } else {
    features |= FT_CLOOP | FT_CARRY;
  }
  elfAbs32 = 1;               // R_PARISC_DIR32
  elfAbsWord = w64 ? 80 : 1;  // R_PARISC_DIR64
  // hppa64 function values are descriptors (two reserved doublewords,
  // entry, gp), R_PARISC_FPTR64 in data
  funcDesc = w64;
  elfFptrWord = w64 ? 64 : 0;
  fdescEntry = w64 ? 16 : 0;
  // shared objects: relocation by the load address without a symbol
  // (glibc's hppa elf_machine_rela_relative), hppa64 against __text_seg
  // (BFD's elf64-hppa); DT_PLTGOT gives the gp of the loader's descriptors
  elfRelative = w64 ? 80 : 1;
  relSegSym = w64;
  dynGp = true;
  pageSize = 4096;
  // PA-8x00 line sizes not at hand (no manual): 64 bytes until measured
  prefetchAhead = 256;
  prefetchLine = 64;
  baseAddr = 0x10000;
  // caller saved first; r1 (addil, long displacements), rp, dp and sp are
  // not allocated. Spill scratch: r19 and r31 (32-bit); r31 and dp (r27,
  // hppa64, where r19-r26 hold arguments and the 64-bit runtime has callers
  // restore gp after calls: 64-Bit Runtime Architecture for PA-RISC 2.0, 4.1)
  static const u8 order32[] = {RET0, RET1, 26, 25, 24, 23, R22, R21, R20,
                               3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
  static const u8 order64[] = {RET0, RET1, 26, 25, 24, 23, R22, R21, R20, R19,
                               3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
  // hppa64: dp is the gp that calls through the linker's stubs read
  initRegs(RC_INT, w64 ? order64 : order32, w64 ? countof(order64) : countof(order32), 0, w64 ? R31 : R19, w64 ? DP : R31, w64 ? 1 : 3);
  setRange(ri.callerSaved, 1, 2);
  setRange(ri.callerSaved, 19, 29);
  ri.callerSaved.set(31);
  setRange(ri.calleeSaved, 3, 18);
  // fr4-fr11 and fr22-fr31 caller saved, fr12-fr21 callee saved; fr30 and
  // fr31 are spill scratch, fr0-fr3 hold the status
  addRange(RC_FP, F0, F0 + 3, false, false, 0);
  addRange(RC_FP, F0 + 4, F0 + 11, false, false, 1);
  addRange(RC_FP, F0 + 12, F0 + 21, false, false, -1);
  addRange(RC_FP, F0 + 22, F0 + 31, false, false, 1);
  static const u8 forder[] = {8, 9, 10, 11, 22, 23, 24, 25, 26, 27, 28, 29, 4, 5, 6, 7,
                              12, 13, 14, 15, 16, 17, 18, 19, 20, 21};
  initRegs(RC_FP, forder, countof(forder), F0, FR30, FR31, 3);
}

// PA-RISC 2.0 Architecture (Kane, 1996): fmpyfadd and MAX-2 are in the base
// architecture (all of hppa64), on 32-bit for a PA 2.0 CPU (PA-8000 and
// later) running narrow mode code, whose programs are EFA_PARISC_2_0 then;
// MAX-1 also on the PA-7100LC and PA-7300LC
bool HPPA::enableExt(std::string_view name) {
  static const ExtEntry exts[] = {
      {"fma", EXT_PA20 | EXT_FMA, FT_FMA},
      {"max2", EXT_PA20 | EXT_MAX2 | EXT_MAX1, 0},
      {"max1", EXT_MAX1, 0},
      {"prefetch", EXT_PA20, FT_PREFETCH},
  };
  if (!enableExtTable(name, exts, countof(exts)))
    return false;
  // halfword lanes of the integer registers: two in words (also on PA 2.0
  // CPUs, whose 32-bit kernels keep only the right halves), four in
  // hppa64's doublewords; aligned accesses; MAX-2 adds the shifts
  if (ext & EXT_MAX1)
    vec.caps[1] = VC_ADD | VC_LOGIC | (ext & EXT_MAX2 ? VC_SHL | VC_SHRL | VC_SHRA : 0u);
  if (!w64 && (ext & EXT_PA20)) {
    elfFlags = 0x0214;
    addr.fpDispLo = addr.fpDispHi = 0;
  }
  return true;
}

void HPPA::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  static constexpr u8 regs32[] = {26, 25, 24, 23, RET0, RET1, R22, R21,
                                  FR4, FR4 + 1, FR4 + 2, FR4 + 3, FR4 + 4, FR4 + 5, FR4 + 6, FR4 + 7};
  static constexpr u8 regs64[] = {26, 25, 24, 23, 22, 21, 20, 19, RET0, RET1,
                                  FR4, FR4 + 1, FR4 + 2, FR4 + 3, FR4 + 4, FR4 + 5, FR4 + 6, FR4 + 7};
  static constexpr CallOps co32 = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs32), regs32, (1u << countof(regs32)) - 1};
  static constexpr CallOps co64 = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs64), regs64, (1u << countof(regs64)) - 1};
  if (m.op == P_CALLR)
    uses.push(w64 ? R31 : R22);
  if (stdOperands(m, w64 ? co64 : co32, uses, defs, clobber))
    return;
  switch (m.op) {
  case P_SC:
    uses.push(R20);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(26 - k);
    defs.push(RET0);
    clobber = true;
    break;
  case DIVS:
  case DIVU:
  case REMS:
  case REMU:
    uses.push(R26);
    uses.push(25);
    defs.push(RET0);
    defs.push(RET1);
    break;
  default: break;
  }
}

void HPPA::schedInfo(const MInst& m, SchedInfo& s) {
  if (m.flags & MF_VOL)
    return;
  static constexpr SchedTable<OP_COUNT> tbl = {
      {ADD, scOp(OC_ALU)},
      {SUB, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {ANDCM, scOp(OC_ALU)},
      {SH1ADD, scOp(OC_ALU)},
      {SH2ADD, scOp(OC_ALU)},
      {SH3ADD, scOp(OC_ALU)},
      {LDO, scOp(OC_ALU)},
      {LI, scOp(OC_ALU)},
      {SUBI, scOp(OC_ALU)},
      {HADD, scOp(OC_ALU)},
      {HSUB, scOp(OC_ALU)},
      {SETC, scOp(OC_ALU)},
      {SETCI, scOp(OC_ALU)},
      {SEL, scOp(OC_ALU)},
      {ABS, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {SHLI, scOp(OC_SHIFT)},
      {SHRLI, scOp(OC_SHIFT)},
      {SHRAI, scOp(OC_SHIFT)},
      {EXTRU, scOp(OC_SHIFT)},
      {EXTRS, scOp(OC_SHIFT)},
      {DEPI0, scOp(OC_SHIFT)},
      {DEPI1, scOp(OC_SHIFT)},
      {DEP, scOp(OC_SHIFT)},
      {DEPI, scOp(OC_SHIFT)},
      {ROTRI, scOp(OC_SHIFT)},
      {SHLV, scOp(OC_SHIFT)},
      {SHRLV, scOp(OC_SHIFT)},
      {SHRAV, scOp(OC_SHIFT)},
      {ROTRV, scOp(OC_SHIFT)},
      {ROTLV, scOp(OC_SHIFT)},
      {BSWAP16, scOp(OC_SHIFT)},
      {BSWAP32, scOp(OC_SHIFT)},
      {BSWAP64, scOp(OC_SHIFT)},
      {HSHL, scOp(OC_SHIFT)},
      {HSHR, scOp(OC_SHIFT)},
      {PERMH, scOp(OC_SHIFT)},
      {HSPLAT, scOp(OC_SHIFT)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FABS, scOp(OC_FADD)},
      {FNEG, scOp(OC_FADD)},
      {FCNV, scOp(OC_FADD)},
      {FSET, scOp(OC_FADD)},
      {P_FMV, scOp(OC_FADD)},
      {FMPY, scOp(OC_FMUL)},
      {FMPYFADD, scOp(OC_FMUL)},
      {FMPYNFADD, scOp(OC_FMUL)},
      {XMPYU, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
  };
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  auto mem = [&](u8 cls, bool st, u8 bytes) {
    s.cls = cls;
    s.load = !st;
    s.store = st;
    s.base = m.flags & MF_DATA ? -1 : m.aux ? (st ? 1 : 2)
                                            : (st ? 0 : 1);
    s.bytes = m.aux == 1 ? 0 : bytes;
    if (s.base >= 0)
      s.addr = (u8)(1u << s.base);
    if (m.index)
      s.addr |= (u8)(1u << m.index);
  };
  switch (m.op) {
  case LDB: mem(OC_LOAD, false, 1); break;
  case LDH: mem(OC_LOAD, false, 2); break;
  case LDW: mem(OC_LOAD, false, 4); break;
  case LDD: mem(OC_LOAD, false, 8); break;
  case STB: mem(OC_STORE, true, 1); break;
  case STH: mem(OC_STORE, true, 2); break;
  case STW: mem(OC_STORE, true, 4); break;
  case STD: mem(OC_STORE, true, 8); break;
  case FLDW: mem(OC_FLOAD, false, 4); break;
  case FLDD: mem(OC_FLOAD, false, 8); break;
  case FSTW: mem(OC_FSTORE, true, 4); break;
  case FSTD: mem(OC_FSTORE, true, 8); break;
  case PREFETCH:
    s.cls = OC_LOAD;
    s.addr = (u8)(1u | (m.index ? 1u << m.index : 0u));
    break;
  case P_LAF:
    if (!(m.flags & MF_HERE))
      s.cls = OC_ALU;
    break;
  default: break;
  }
}

// 32-bit: division by its operation in the helpers, which the generic
// expansion calls; square roots for --no-feature
const char* HPPA::helpers() {
  if (w64)
    return nullptr;
  return "fn u32 __udivsi3(u32 a, u32 b) { a / b }\n"
         "fn u32 __umodsi3(u32 a, u32 b) { a % b }\n"
         "fn i32 __divsi3(i32 a, i32 b) { a / b }\n"
         "fn i32 __modsi3(i32 a, i32 b) { a % b }\n"
         "fn f64 __rv_sqrt(f64 a) { sqrt(a) }\n"
         "fn f32 __rv_sqrtf(f32 a) { sqrt(a) }\n";
}

MInst HPPA::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_FP ? FLDD : w64 ? LDD
                                         : LDW,
               reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst HPPA::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_FP ? FSTD : w64 ? STD
                                         : STW,
               SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool HPPA::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

MInst HPPA::addIndex(u32 d, u32 base, u32 index, u32 shift) {
  return shift ? mR((u16)(SH1ADD + shift - 1), d, index, base) : mR(ADD, d, base, index);
}

// The stack grows upward. A function's frame lies between its entry sp
// (the CFA) and sp: saved registers at the bottom, then the slots, the
// outgoing stack arguments and at the top the frame marker its callees
// store rp into: 32-bit the four argument words' home and the 32-byte
// marker (rp at -20(sp)), frames multiples of 64 bytes; hppa64 the
// argument block (at least the eight slots' home) and the 48-byte marker
// GCC allocates (rp at -16(sp)), multiples of 16 bytes.
void HPPA::finalize(MFunc& f) {
  i64 x = 0, word = w64 ? 8 : 4, rpAt = w64 ? -16 : -20;
  u16 ld = w64 ? LDD : LDW, st = w64 ? STD : STW;
  Vec<Pair<u32, i64>> saved;
  for (u32 r = F0; r < F0 + 32; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      saved.push(makePair(r, x));
      x += 8;
    }
  for (u32 r = 0; r < 32; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      saved.push(makePair(r, x));
      x += word;
    }
  for (MSlot& s : f.slots) {
    x = alignUp(x, s.align);
    s.offset = x;
    x += s.size;
  }
  // the frame marker holds rp for callees and the scratch area
  i64 sa = scratchAt(w64), se = sa + (w64 ? 32 : 8);
  bool scratch = false;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if ((m.flags & (MF_FRAME | MF_INARG | MF_DBG)) || m.op < LDB || m.op > FSTD || m.index)
        continue;
      bool st = (m.op >= STB && m.op <= STD) || m.op == FSTW || m.op == FSTD;
      scratch |= m.imm >= sa && m.imm < se && m.r[st ? 0 : 1] == SP;
    }
  if (f.hasCalls || (scratch && x))
    x = alignUp(x, 8) + 48 + alignUp(f.outArgs, w64 ? 16 : 8);
  i64 F = alignUp(x, w64 ? 16 : 64);
  if (F > INT32_MAX - 0x10000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  for (MSlot& s : f.slots)
    s.offset -= F;
  for (auto& s : saved)
    s.second -= F;
  Vec<u8> need;
  if (F)
    computeFrameNeed(f, SP, saved, need);
  patchFrame(f, -F, MF_HERE | MF_DBG | MF_DATA | MF_VOL);
  if (!F)
    return;
  Vec<MInst> pro, epi;
  // rp goes into the caller's frame marker
  if (f.hasCalls)
    markCfiSave(pushS(pro, st, SP, RP, rpAt), dwarfReg(RP), (i32)rpAt);
  markCfiDef(pushI(pro, LDO, SP, SP, F), -F);
  for (auto& s : saved)
    markCfiSave(pushS(pro, ri.cls[s.first] == RC_FP ? (u16)FSTD : st, SP, s.first, s.second), dwarfReg(s.first), s.second + F);
  for (auto& s : saved)
    markCfiRestore(pushI(epi, ri.cls[s.first] == RC_FP ? (u16)FLDD : ld, s.first, SP, s.second), dwarfReg(s.first));
  if (f.hasCalls)
    markCfiRestore(pushI(epi, ld, RP, SP, -F + rpAt), dwarfReg(RP));
  markCfiDef(pushI(epi, LDO, SP, SP, -F), 0);
  insertFrame(f, pro, epi, P_RET, P_TAIL, need);
}

// one instruction word for a backward branch's target-copy delay slot
static bool oneWord(const MInst& m, bool w64, bool pa20) {
  if (m.flags & (MF_DBG | MF_DATA))
    return false;
  for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
    if (m.r[j] == R1)
      return false;
  switch (m.op) {
  case ADD:
  case SUB:
  case AND:
  case OR:
  case XOR:
  case ANDCM:
  case SH1ADD:
  case SH2ADD:
  case SH3ADD:
  case SUBI:
  case ADDI:
  case ADDC:
  case SUBB:
  case SHLI:
  case SHRLI:
  case SHRAI:
  case EXTRU:
  case EXTRS:
    return true;
  // hppa64 fixed point conversions of singles take two
  case FCNV: return !w64 || !(m.imm & 15) || (m.imm >> 4 & 3 && m.imm >> 6 & 3);
  case FADD:
  case FSUB:
  case FMPY:
  case FDIV:
  case FABS:
  case FSQRT:
  case FNEG:
  case FMPYFADD:
  case FMPYNFADD:
  case XMPYU:
  case HADD:
  case HSUB:
  case HSHL:
  case HSHR:
  case PERMH:
  case DEP:
  case DEPI:
  case P_MV:
  case P_FMV:
    return true;
  case ROTRI: return !w64 || m.imm >> 8;
  case LDO:
  case LI:
  case LDB:
  case LDH:
  case LDW:
  case STB:
  case STH:
  case STW:
    return m.index || m.aux || fits14(m.imm);
  case LDD:
  case STD: return m.index || m.aux || fits5(m.imm) || (fits14(m.imm) && !(m.imm & 7));
  case FLDD:
  case FSTD: return m.index || m.aux || fits5(m.imm) || (pa20 && fits14(m.imm) && !(m.imm & 7));
  case FLDW:
  case FSTW: return m.index || m.aux || fits5(m.imm) || (pa20 && fits14(m.imm) && !(m.imm & 3));
  case DEPI0:
  case DEPI1: return m.r[0] == m.r[1];
  case HSPLAT: return w64 || m.r[0] == m.r[1];
  default: return false;
  }
}

// GCC's and GDB's numbering: r0..r31, fr4 at 72 in steps of 2 (the 32-bit
// register halves; hppa64 the same, GDB's hppa64_dwarf_reg_to_regnum)
u32 HPPA::dwarfReg(u32 r) { return r >= F0 ? 64 + 2 * (r - F0) : r; }

namespace {
struct HppaEmitter : Emitter {
  HPPA& T;
  HppaEmitter(HPPA& t, MFunc& fn, Obj& ob, bool wide, bool p, bool p20) : Emitter(fn, ob, true), T(t), w64(wide), pic(p), pa20(p20) {}
  bool w64, pic, pa20;  // pic (32-bit): addresses from the PC of bl .+8; pa20: PA 2.0 instructions

  const RegInfo* regInfo() override { return &T.ri; }
  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == CMPB || m.op == CMPIB || m.op == ADDIB || m.op == FBR; }
  bool xfer(const MInst& m) { return isJump(m) || isCondBr(m) || (m.op >= P_JR && m.op <= P_RET) || m.op == P_SC; }
  u8 delaySlot(const MInst& m) override {
    if (m.op == FBR || m.op == P_CALLR)
      return 0;
    return xfer(m) ? FILL_BEFORE : 0;
  }
  static constexpr u32 CARRY = F0 + 32;  // pseudo-register (< NPHYS) for PSW carry/borrow
  void dsEarly(const MInst& m, Vec<u32>& uses, Vec<u32>& defs) override {
    if (m.op == CMPB) {
      uses.push(m.r[0]);
      uses.push(m.r[1]);
    } else if (m.op == CMPIB || m.op == P_JR)
      uses.push(m.r[0]);
    else if (m.op == ADDIB) {
      uses.push(m.r[0]);
      defs.push(m.r[0]);
      defs.push(CARRY);
    } else if (m.op == P_CALL)
      defs.push(RP);
    else if (m.op == P_SC)
      defs.push(R31);
    else if (m.op == P_RET)
      uses.push(RP);
  }
  void dsInfo(const MInst& m, DsInfo& d) override {
    bool clob;
    T.operands(m, d.uses, d.defs, clob);
    dsEarly(m, d.uses, d.defs);
    // Word shifts form 31 - count with subi, left rotates negate with sub.
    if (m.op == ADDI || m.op == ADDC || m.op == SUB || m.op == SUBI || m.op == SUBB || (m.op == ADD && (m.flags & MF_VOL)) ||
        ((m.op == SHLV || m.op == SHRAV) && !m.aux) || m.op == ROTLV ||
        m.op == SETC || m.op == SETCI || m.op == SEL || m.op == ABS || m.op == DIVS || m.op == DIVU || m.op == REMS || m.op == REMU)
      d.defs.push(CARRY);
    if (m.op == ADDC || m.op == SUBB)
      d.uses.push(CARRY);
    d.barrier = clob || xfer(m) || m.op == P_ENTRY || (m.flags & (MF_VOL | MF_HERE));
    d.load = (m.op >= LDB && m.op <= LDD) || m.op == FLDW || m.op == FLDD;
    d.store = (m.op >= STB && m.op <= STD) || m.op == FSTW || m.op == FSTD;
    d.slot = !d.barrier && !(m.flags & MF_DATA) && m.op != PREFETCH && m.op != P_LA && m.op != P_LAF && m.op != P_LAB;
    if ((m.cfi & ~(CFI_DEF | CFI_REMEMBER)) || ((m.cfi & CFI_DEF) && m.imm > 0))
      d.slot = false;
    for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
      if (m.r[j] == R1)
        d.slot = false;
  }
  void invert(MInst& m) override {
    if (m.op == FBR)
      m.aux = 30 - m.aux;
    else
      m.aux ^= m.op == ADDIB ? 8 : 1;
  }
  // the first instruction of block b, null if empty or a table entry
  const MInst* first(u32 b) {
    if (b < f.blocks.n)
      for (const MInst& m : f.blocks[b].insts)
        if (!(m.flags & MF_DBG))
          return m.op == OP_TABLE ? nullptr : &m;
    return nullptr;
  }

  // compare and branch: a forward branch nullifies its delay slot when
  // taken (,n), so the next instruction runs only when it falls through;
  // a backward one runs the target's first instruction in its slot (or a
  // nop); out of range, the inverted condition skips an unconditional branch
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == P_J || m.op == FBR) {
      if (!fits17(d - (m.op == FBR ? 16 : 8)))
        fatal("branch out of range in '%s'", S(f.name));
      return 0;
    }
    if (m.ds & DS_SLOT)
      return fits12(d - 8) ? 0 : 2;
    if (d >= 8 && fits12(d - 8))
      return 0;
    return fits12(d - 8) ? 1 : 2;
  }

  // r1 = b + d
  RIVR_NOINLINE void addr(u32 b, i64 d) {
    if (fits14(d)) {
      b32(ldo(b, R1, d));
      return;
    }
    b32(addil(b, d));
    b32(ldo(R1, R1, rsel(d)));
  }
  // r = the address after the delay slot of bl .+8, the next instruction
  // (the privilege level in its low two bits cleared in the slot)
  RIVR_NOINLINE void pcBase(u32 r) {
    b32(bl(r, 0, false));
    b32(depi(true, 0, r, 31, 2));
  }
  // the access being encoded is to a global (MF_DATA): sym plus d
  const MInst* data = nullptr;
  // r1 = the global's L' part: 32-bit absolute (ldil) or with pic from
  // the PC (pcBase), hppa64 PC-relative (mfia, addil); the access follows
  // at its R' part
  RIVR_NOINLINE void dataHigh(i64 d) {
    if (pic) {
      pcBase(R1);
      reloc(REL_PCREL_LR, RS_DATA, data->sym, d - 4);
      b32(addil(R1, 0));
      return;
    }
    if (w64) {
      b32(mfia(R1));
      reloc(REL_PCREL_LR, RS_DATA, data->sym, d);
      b32(addil(R1, 0));
      return;
    }
    reloc(REL_ABS_LR, RS_DATA, data->sym, d);
    b32(ldil(R1, 0));
  }
  // loads and stores of 14-bit displacements, else from r1 = b + L'd; a
  // global's at R' of r1 = L'
  RIVR_NOINLINE void imem(u32 op, u32 b, u32 r, i64 d) {
    if (data) {
      dataHigh(d);
      b32(memop(op, R1, r, 0));
      return;
    }
    if (fits14(d)) {
      b32(memop(op, b, r, d));
      return;
    }
    b32(addil(b, d));
    b32(memop(op, R1, r, rsel(d)));
  }
  // the address of an access that needs one register: r1 = global or b + d
  RIVR_NOINLINE u32 base(u32 b, i64& d, bool ok) {
    if (data) {
      dataHigh(d);
      b32(ldo(R1, R1, 0));
      d = 0;
      return R1;
    }
    if (ok)
      return b;
    addr(b, d);
    d = 0;
    return R1;
  }
  // doublewords: the long form (PA 2.0, multiples of 8), the short one (5 bits)
  RIVR_NOINLINE void dwmem(bool store, bool fl, u32 b, u32 r, i64 d) {
    bool lng = fits14(d) && !(d & 7) && pa20;
    b = base(b, d, lng || fits5(d));
    if (lng || !fits5(d)) {
      b32(dmem(store, fl, b, r, d));
      return;
    }
    if (fl) {
      b32(fmems(false, store, b, d, r, false));
      return;
    }
    b32(store ? 0x0c0012c0u | b << 21 | r << 16 | im5(d) : 0x0c0010c0u | b << 21 | im5(d) << 16 | r);
  }
  RIVR_NOINLINE void fwmem2(bool store, u32 b, u32 r, i64 d) {
    bool lng = pa20 && fits14(d) && !(d & 3);
    b = base(b, d, lng || fits5(d));
    if (lng)
      b32(fwmem(store, b, d, r, w64));
    else
      b32(fmems(true, store, b, d, r, w64));
  }
  RIVR_NOINLINE void li(u32 d, i64 v) {
    if (fits14(v)) {
      b32(ldo(R0, d, v));
      return;
    }
    if (v == (i32)v) {
      b32(ldil(d, v));
      if (rsel(v))
        b32(ldo(d, d, rsel(v)));
      return;
    }
    // hppa64: 32 bits zero extended, else the high word shifted up and the
    // low one deposited
    if ((u64)v >> 32 == 0) {
      li(d, (i32)v);
      b32(extrd(false, d, d, 63, 32));
      return;
    }
    u32 lo = (u32)v;
    li(d, v >> 32);
    b32(depd(false, d, d, 31, 32));
    if (!lo)
      return;
    if (lo < 8192) {
      b32(ldo(d, d, lo));
      return;
    }
    li(R1, (i32)lo);
    b32(depd(true, R1, d, 63, 32));
  }
  // extracts and deposits of fields: the 32-bit forms, hppa64 the doubleword ones
  RIVR_NOINLINE void extract(bool se, u32 r, u32 t, u32 pos, u32 len) { b32(w64 ? extrd(se, r, t, pos, len) : extr(se, r, t, pos, len)); }
  // hppa64: a word result zero extended (the PA 2.0 word forms leave the
  // upper half undefined)
  RIVR_NOINLINE void zext32(u32 t) {
    if (w64)
      b32(extrd(false, t, t, 63, 32));
  }

  // Non-restoring division by 32 divide steps (ds), each followed by the
  // shift of the next dividend bit through the carry (addc), as HP's
  // millicode $$divU, $$remU, $$divI and $$remI: n in
  // r26, d in r25, the result in r28, r29 the partial remainder
  RIVR_NOINLINE void divide(u16 op) {
    const u32 N = R26, D = 25, Q = RET0, T = RET1;
    auto steps = [&](u32 r, u32 s, bool last) {
      for (u32 k = 1; k < 32; k++) {
        b32(arith(X_DS, r, D, r));
        if (k < 31 || last)
          b32(arith(X_ADDC, s, s, s));
      }
    };
    if (op == DIVU || op == REMU) {
      // divisors from 2^31 on: the quotient is n >= d
      u32 len = op == DIVU ? 69 : 70;
      b32(cmpb(C_LT, D, R0, 4 * (i64)len - 8, true));
      u32 r = op == DIVU ? T : Q, s = op == DIVU ? Q : T;
      b32(arith(X_SUB, R0, D, r));
      b32(arith(X_DS, R0, r, R0));  // V set: the divisor is positive
      b32(arith(X_ADD, N, N, s));
      b32(arith(X_DS, R0, D, r));
      b32(arith(X_ADDC, s, s, s));
      steps(r, s, op == DIVU);
      if (op == REMU) {
        b32(cmpiclr(C_LE, 0, Q, R0));
        b32(arith(X_ADD, Q, D, Q));
      }
      b32(bl(R0, 4, true));
      if (op == DIVU) {
        b32(arith(X_SUB, N, D, R0));
        b32(arith(X_ADDC, R0, R0, Q));
      } else {
        b32(arith(X_SUB, N, D, Q, cf(C_GEU)));
        b32(copy(N, Q));
      }
      return;
    }
    // signed: |n| by d of either sign, the V bit the complement of d's sign
    b32(arith(X_ADD, N, R0, Q, cf(C_GE)));
    b32(subi(0, Q, Q));
    b32(arith(X_SUB, R0, D, T));
    b32(arith(X_DS, R0, T, R0));
    b32(arith(X_ADD, Q, Q, Q));
    b32(arith(X_DS, R0, D, T));
    b32(arith(X_ADDC, Q, Q, Q));
    steps(T, Q, true);
    if (op == DIVS) {
      b32(arith(X_XOR, N, D, R0, cf(C_GE)));
      b32(arith(X_SUB, R0, Q, Q));
      return;
    }
    // a negative partial remainder gets |d| added, then the dividend's sign
    b32(movb(6, T, Q, 8, true));
    b32(arith(X_ADD, D, R0, R0, cf(C_LT)));
    b32(arith(X_ADD, T, D, Q, 1));
    b32(arith(X_SUB, T, D, Q));
    b32(arith(X_ADD, N, R0, R0, cf(C_GE)));
    b32(arith(X_SUB, R0, Q, Q));
  }

  RIVR_NOINLINE void encodeSel(const MInst& m, u32 d, u32 a, u32 b) {
    u32 k = m.aux & 31, ca = a, cb = b;
    bool rr = (m.aux & SEL_RR) != 0;
    i64 cimm = (i16)m.imm;
    u32 next = rr ? 3 : 2;
    struct Arm {
      bool imm;
      i64 val;
      u32 reg;
    };
    auto decode = [&](u32 tag, u32 immShift) -> Arm {
      if (tag == SA_IMM)
        return {true, (i16)(m.imm >> immShift), R0};
      if (tag == SA_A)
        return {false, 0, ca};
      if (tag == SA_B)
        return {false, 0, cb};
      return {false, 0, m.r[next++]};
    };
    Arm x = decode(m.aux >> SEL_X_SHIFT & 3, 16);
    Arm y = decode(m.aux >> SEL_Y_SHIFT & 3, 32);
    auto cmp = [&](u32 c, u32 dst) {
      b32(rr ? arith(X_CMPCLR, ca, cb, dst, cf(c)) | dbit(c, 5) : cmpiclr(commute(c), cimm, ca, dst));
    };
    auto isZero = [](const Arm& v) { return (v.imm && !v.val) || (!v.imm && v.reg == R0); };
    auto load = [&](const Arm& v, u32 dst) {
      if (v.imm)
        b32(ldo(R0, dst, v.val));
      else if (dst != v.reg)
        b32(copy(v.reg, dst));
    };
    if ((x.imm && y.imm && x.val == y.val) || (!x.imm && !y.imm && x.reg == y.reg)) {
      load(x, d);
      return;
    }
    if (isZero(y) && (x.imm || d != x.reg)) {
      cmp(negate(k), d);
      load(x, d);
      return;
    }
    if (isZero(x) && (y.imm || d != y.reg)) {
      cmp(k, d);
      load(y, d);
      return;
    }
    if (!x.imm && d == x.reg) {
      cmp(k, R0);
      load(y, d);
      return;
    }
    if (!y.imm && d == y.reg) {
      cmp(negate(k), R0);
      load(x, d);
      return;
    }
    u32 t = d == ca || (rr && d == cb) ? R1 : d;
    load(y, t);
    cmp(negate(k), R0);
    load(x, t);
    if (t != d)
      b32(copy(t, d));
  }

  RIVR_NOINLINE void encodeBranch(const MInst& m, u8 st, i64 here, u32 d, u32 a) {
    i64 dd = dest(m) - here;
    auto br = [&](u32 c, i64 disp, bool n) {
      if (m.op == ADDIB)
        b32((c & 8 ? 0xac000000u : 0xa4000000u) | d << 21 | im5(m.imm) << 16 | (c & 7) << 13 | w12(disp) | (u32)n << 1);
      else
        b32(m.op == CMPB ? cmpb(c, d, a, disp, n) : cmpib(c, d, m.imm, disp, n));
    };
    u32 inv = m.op == ADDIB ? m.aux ^ 8 : negate(m.aux);
    bool slot = m.ds & DS_SLOT;
    if (st == 0) {
      br(m.aux, dd - 8, !slot);
      return;
    }
    const MInst* h = st == 1 && dd < 0 ? first(m.sym) : nullptr;
    if (h && oneWord(*h, w64, pa20) && !h->cfi) {
      br(m.aux, dd - 4, true);
      encode(*h, 0, here + 4);
      return;
    }
    if (st == 1) {
      br(m.aux, dd - 8, false);
      b32(NOP);
      return;
    }
    br(inv, 0, true);
    b32(bl(R0, dd - 12, !slot));
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    enum : u8 { EF_ARITH = 1,
                EF_FOP0,
                EF_FOP3,
                EF_IM11,
                EF_SHI,
                EF_EXTR,
                EF_SETC,
                EF_LD,
                EF_ST,
                EF_HSH,
                EF_FMADD };
    static constexpr EncTable16<OP_COUNT> encTab = {
        {ADD, X_ADDL | 0x200, EF_ARITH},
        {SUB, X_SUB, EF_ARITH},
        {AND, X_AND, EF_ARITH},
        {OR, X_OR, EF_ARITH},
        {XOR, X_XOR, EF_ARITH},
        {ANDCM, X_ANDCM, EF_ARITH},
        {SH1ADD, X_SH1ADDL, EF_ARITH},
        {SH2ADD, X_SH1ADDL + 1, EF_ARITH},
        {SH3ADD, X_SH1ADDL + 2, EF_ARITH},
        {ADDC, X_ADDC, EF_ARITH},
        {SUBB, X_SUBB, EF_ARITH},
        {HADD, 0x0f, EF_ARITH},
        {HSUB, 0x07, EF_ARITH},
        {P_MV, X_OR | 0x100, EF_ARITH},
        {FABS, 3, EF_FOP0},
        {FSQRT, 4, EF_FOP0},
        {FNEG, 6, EF_FOP0},
        {P_FMV, 2 | 0x100, EF_FOP0},
        {FADD, 0, EF_FOP3},
        {FSUB, 1, EF_FOP3},
        {FMPY, 2, EF_FOP3},
        {FDIV, 3, EF_FOP3},
        {SUBI, 0x94, EF_IM11},
        {ADDI, 0xb4, EF_IM11},
        {SHLI, 0, EF_SHI},
        {SHRLI, 1, EF_SHI},
        {SHRAI, 2, EF_SHI},
        {EXTRU, 0, EF_EXTR},
        {EXTRS, 1, EF_EXTR},
        {SETC, 0, EF_SETC},
        {SETCI, 1, EF_SETC},
        {LDB, 0, EF_LD},
        {LDH, 1, EF_LD},
        {LDW, 2, EF_LD},
        {LDD, 3, EF_LD},
        {STB, 0, EF_ST},
        {STH, 1, EF_ST},
        {STW, 2, EF_ST},
        {STD, 3, EF_ST},
        {HSHL, 0, EF_HSH},
        {HSHR, 1, EF_HSH},
        {PERMH, 2, EF_HSH},
        {FMPYFADD, 0, EF_FMADD},
        {FMPYNFADD, 1, EF_FMADD},
    };
    u32 d = m.r[0], a = m.r[1], b = m.r[2];
    data = m.flags & MF_DATA ? &m : nullptr;
    u32 pos = (u32)m.imm & 63, len = (u32)m.imm >> 8 & 127;
    bool sgl = w64 && !m.imm;  // a single in a right half (float operations)
    if (u8 ef = encTab.fmt[m.op]) {
      u32 v = encTab.base[m.op];
      switch (ef) {
      case EF_ARITH: b32(arith((v & 0x200) && (m.flags & MF_VOL) ? X_ADD : v & 0xff, a, v & 0x100 ? R0 : b, d)); break;
      case EF_FOP0:
        b32(v & 0x100 ? fop0(v & 0xff, 1, a, d) : sgl ? fop0r(v, a, d)
                                                      : fop0(v, (u32)m.imm, a, d));
        break;
      case EF_FOP3: b32(sgl ? fop3r(v, a, b, d) : fop3(v, (u32)m.imm, a, b, d)); break;
      case EF_IM11: b32(v << 24 | a << 21 | d << 16 | im11(m.imm)); break;
      case EF_SHI: {
        u32 w = w64 ? 64 : 32, p = w - 1 - (u32)m.imm, l = w - (u32)m.imm;
        if (!v)
          b32(w64 ? depd(false, a, d, p, l) : dep(false, a, d, p, l));
        else
          extract(v == 2, a, d, p, l);
        break;
      }
      case EF_EXTR: extract(v != 0, a, d, pos, len); break;
      case EF_SETC:
        b32(v ? cmpiclr(commute(negate(m.aux)), m.imm, a, d) : arith(X_CMPCLR, a, b, d, cf(negate(m.aux))) | dbit(m.aux, 5));
        b32(ldo(R0, d, 1));
        break;
      case EF_LD:
        if (m.index)
          b32(0x0c000000u | a << 21 | m.r[m.index] << 16 | (m.shift ? 1u : 0u) << 13 | v << 6 | d);
        else if (m.aux)
          b32(0x0c001020u | m.r[2] << 21 | im5(m.imm) << 16 | v << 6 | d);
        else if (v == 3)
          dwmem(false, false, a, d, m.imm);
        else
          imem(0x10 + v, a, d, m.imm);
        break;
      case EF_ST:
        if (m.aux)
          b32(0x0c001220u | a << 21 | b << 16 | v << 6 | im5(m.imm));
        else if (v == 3)
          dwmem(true, false, d, a, m.imm);
        else
          imem(0x18 + v, d, a, m.imm);
        break;
      case EF_HSH:
        b32(v == 0 ? hshl(a, (u32)m.imm & 15, d) : v == 1 ? hshr(m.imm & 16, a, (u32)m.imm & 15, d)
                                                          : permh(a, (u32)m.imm, d));
        break;
      case EF_FMADD: b32(fmpyfadd((u32)m.imm, v != 0, sgl, a, b, m.r[3], d)); break;
      }
      return;
    }
    switch (m.op) {
    case LDO:
      if (fits14(m.imm)) {
        b32(ldo(a, d, m.imm));
        break;
      }
      b32(addil(a, m.imm));
      b32(ldo(R1, d, rsel(m.imm)));
      break;
    case LI: li(d, m.imm); break;
    case DEPI0:
    case DEPI1:
      if (d != a)
        b32(copy(a, d));
      b32(w64 ? depdi(true, m.op == DEPI1 ? -1 : 0, d, pos, len) : depi(true, m.op == DEPI1 ? -1 : 0, d, pos, len));
      break;
    case DEP: b32(w64 ? depd(true, b, d, pos, len) : dep(true, b, d, pos, len)); break;
    case DEPI: {
      i64 k = (i64)((m.imm >> 16 & 31) ^ 16) - 16;
      b32(w64 ? depdi(true, k, d, pos, len) : depi(true, k, d, pos, len));
      break;
    }
    case ROTRI:
      if (m.imm >> 8) {
        b32(shrpd(a, a, pos, d));
        break;
      }
      b32(shd(a, a, pos & 31, d));
      zext32(d);
      break;
    // the shift amount register counts big-endian bit positions; hppa64
    // (aux): doublewords, mtsarcm sets it to 63 - b
    case SHLV:
      if (m.aux) {
        b32(mtsarcm(b));
        b32(vdepd(false, a, d, 64));
        break;
      }
      b32(subi(31, b, R1));
      b32(mtsar(R1));
      b32(vdep(false, a, d, 32));
      break;
    case SHRLV:
      b32(mtsar(b));
      b32(m.aux ? vshrpd(R0, a, d) : vshd(R0, a, d));
      break;
    case SHRAV:
      if (m.aux) {
        b32(mtsarcm(b));
        b32(vextrd(true, a, d, 64));
        break;
      }
      b32(subi(31, b, R1));
      b32(mtsar(R1));
      b32(vextr(true, a, d, 32));
      break;
    // hppa64 word rotates: the count of 5 bits (sar has 6)
    case ROTRV:
    case ROTLV:
      if (m.op == ROTLV)
        b32(arith(X_SUB, R0, b, R1));
      else if (w64 && !m.aux)
        b32(copy(b, R1));
      if (w64 && !m.aux)
        b32(extrd(false, R1, R1, 63, 5));
      b32(mtsar(m.op == ROTLV || (w64 && !m.aux) ? R1 : b));
      b32(m.aux ? vshrpd(a, a, d) : vshd(a, a, d));
      if (!m.aux)
        zext32(d);
      break;
    // ABCD: CDAB, CBAB, then DCBA from ABCD:CBAB >> 8
    case BSWAP32:
      b32(shd(a, a, 16, R1));
      b32(dep(true, R1, R1, 15, 8));
      b32(shd(a, R1, 8, d));
      zext32(d);
      break;
    case BSWAP16:
      extract(false, a, R1, w64 ? 55 : 23, 8);
      b32(w64 ? depd(true, a, R1, 55, 8) : dep(true, a, R1, 23, 8));
      b32(copy(R1, d));
      break;
    // halfwords reversed, then the bytes of each
    case BSWAP64:
      b32(permh(a, 0xe4, R1));
      b32(hshl(R1, 8, d));
      b32(hshr(false, R1, 8, R1));
      b32(arith(X_OR, d, R1, d));
      break;
    // hppa64: permh,3333; 32-bit (MAX-1 has no permh): the right halfword
    // deposited into the left one
    case HSPLAT:
      if (w64) {
        b32(permh(a, 0xff, d));
        break;
      }
      if (d != a)
        b32(copy(a, d));
      b32(dep(true, a, d, 15, 16));
      break;
    // select: cmpclr or cmpiclr nullifying the other arm (copy or ldi); a
    // zero arm clears d directly in the compare
    case SEL: encodeSel(m, d, a, b); break;
    case ABS:
      b32(arith(X_OR, a, R0, d, cf(C_GE)) | (w64 ? 1u << 5 : 0));
      b32(arith(X_SUB, R0, d, d));
      break;
    case CMPB:
    case CMPIB:
    case ADDIB: encodeBranch(m, st, here, d, a); break;
    // loads into r0 prefetch, for writes ldd, and never interrupt (PA-RISC
    // 2.0 Architecture, 6-11 and table 6-10)
    case PREFETCH:
      if (m.index)
        b32(0x0c000000u | d << 21 | m.r[m.index] << 16 | (m.shift ? 1u : 0u) << 13 | (m.aux ? 3u : 2u) << 6 | R0);
      else if (m.aux)
        dwmem(false, false, d, R0, m.imm);
      else
        imem(0x12, d, R0, m.imm);
      break;
    case FLDW:
    case FLDD:
      if (m.index)
        b32(fmemx(m.op == FLDW, false, a, m.r[m.index], m.shift, d, w64 && m.op == FLDW));
      else if (m.aux)
        b32(fmems(m.op == FLDW, false, m.r[2], m.imm, d, w64 && m.op == FLDW) | 1u << 5);
      else if (m.op == FLDD)
        dwmem(false, true, a, d, m.imm);
      else
        fwmem2(false, a, d, m.imm);
      break;
    case FSTW:
    case FSTD:
      if (m.index)
        b32(fmemx(m.op == FSTW, true, d, m.r[m.index], m.shift, a, w64 && m.op == FSTW));
      else if (m.aux)
        b32(fmems(m.op == FSTW, true, a, m.imm, b, w64 && m.op == FSTW) | 1u << 5);
      else if (m.op == FSTD)
        dwmem(true, true, d, a, m.imm);
      else
        fwmem2(true, d, a, m.imm);
      break;
    case FCNV: {
      u32 sub = (u32)m.imm & 15, sf = (u32)m.imm >> 4 & 3, df = (u32)m.imm >> 6 & 3;
      if (!w64 || (sf && df)) {
        b32(fcnv(sub, sf, df, a, d));
        break;
      }
      if (!sub) {
        b32(fcnvr(0, sf, df, a, d));
        break;
      }
      // hppa64 fixed point conversions of singles: through a left half and
      // the 0x0c form (GNU binutils knows the 0x0e one for float formats only)
      if (sub == 1 || sub == 5) {
        b32(fcnv(sub, sf, df, a, d));
        b32(fcpyh(d, false, d, true));
      } else {
        b32(fcpyh(a, true, d, false));
        b32(fcnv(sub, sf, df, d, d));
      }
      break;
    }
    case XMPYU: b32(0x38004700u | fr(a) << 21 | fr(b) << 16 | ((u32)m.imm >> 1 & 1) << 12 | ((u32)m.imm & 1) << 7 | fr(d)); break;
    case DIVS:
    case DIVU:
    case REMS:
    case REMU: divide(m.op); break;
    case FSET:
      b32(sgl ? fcmpr(a, b, m.aux) : fcmp((u32)m.imm, a, b, m.aux));
      b32(ldo(R0, d, 1));
      b32(FTEST);
      b32(ldo(R0, d, 0));
      break;
    // the branch runs when the inverted compare fails
    case FBR:
      b32(sgl ? fcmpr(d, a, 30 - m.aux) : fcmp((u32)m.imm, d, a, 30 - m.aux));
      b32(FTEST);
      b32(bl(R0, dest(m) - (here + 16), true));
      break;
    case P_LA:
    case P_LAF:
      if (w64) {
        b32(mfia(R1));
        reloc(REL_PCREL_LR, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
        b32(addil(R1, 0));
        b32(ldo(R1, d, 0));
        break;
      }
      if (pic) {
        pcBase(d);
        reloc(REL_PCREL_LR, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym, -4);
        b32(addil(d, 0));
        b32(ldo(R1, d, 0));
        break;
      }
      reloc(REL_ABS_LR, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
      b32(ldil(d, 0));
      b32(ldo(d, d, 0));
      break;
    // 32-bit: bl .+8 links the address of the instruction after its delay
    // slot, the privilege level in the low two bits; hppa64: mfia
    case P_LAB: {
      if (w64) {
        i64 off = dest(m) - here;
        b32(mfia(R1));
        b32(addil(R1, off));
        b32(ldo(R1, d, rsel(off)));
        break;
      }
      i64 off = dest(m) - (here + 8);
      pcBase(d);
      b32(addil(d, off));
      b32(ldo(R1, d, rsel(off)));
      break;
    }
    case P_J: b32(bl(R0, dest(m) - (here + 8), !(m.ds & DS_SLOT))); break;
    case P_JR: b32(bv(R0, d, !(m.ds & DS_SLOT))); break;
    case P_CALL:
      reloc(w64 ? REL_PCREL22 : REL_PCREL17, RS_FUNC, m.sym);
      b32(w64 ? bl22(0, false) : bl(RP, 0, false));
      if (!(m.ds & DS_SLOT))
        b32(NOP);
      break;
    // 32-bit: a plabel (bit 30 set) holds the entry and r19 (as $$dyncall);
    // hppa64: the descriptor in r31, entry at 16 and gp at 24 (64-Bit
    // Runtime Architecture for PA-RISC 2.0, 5.2)
    case P_CALLR:
      if (w64) {
        b32(dmem(false, false, R31, RP, 16));
        b32(bvel(RP));
        b32(dmem(false, false, R31, DP, 24));
        break;
      }
      b32(bb(true, R22, 30, 8, true));
      b32(depi(true, 0, R22, 31, 2));
      b32(memop(0x12, R22, R19, 4));
      b32(memop(0x12, R22, R22, 0));
      if (pa20) {
        b32(bvel(R22));
        b32(NOP);
      } else {
        b32(ble(R22, 4, 0));
        b32(copy(R31, RP));
      }
      break;
    case P_TAIL:
      reloc(REL_PCREL17, RS_FUNC, m.sym);
      b32(bl(R0, 0, !(m.ds & DS_SLOT)));
      break;
    case P_RET: b32(w64 ? bve(RP, !(m.ds & DS_SLOT)) : bv(R0, RP, !(m.ds & DS_SLOT))); break;
    case P_SC:
      b32(ble(R0, 2, 0x100));
      if (!(m.ds & DS_SLOT))
        b32(NOP);
      break;
    case P_ENTRY: break;
    }
  }
};
}  // namespace

// An increment by a 5-bit constant and the compare and branch on its
// result become addib: when compared with 0 (= and <>), and the counted
// loops' r - 1 <> -1 as the carry of r + -1 (uv: r was not 0). Other
// orders differ from add conditions where the sum overflows. Word
// compares only: hppa64's addb conditions depend on the PSW W bit.
static void fuseAddBranch(MFunc& f) {
  for (MBlock& b : f.blocks)
    for (u32 k = 1; k < b.insts.n; k++) {
      MInst& m = b.insts[k];
      if ((m.op != CMPB || m.r[1] != R0) && (m.op != CMPIB || m.imm != -1))
        continue;
      if (m.aux != C_EQ && m.aux != C_NE)
        continue;
      i32 j = (i32)k - 1;
      while (j >= 0 && (b.insts[(u32)j].flags & MF_DBG))
        j--;
      if (j < 0)
        continue;
      MInst& p = b.insts[(u32)j];
      if (p.op != LDO || p.flags || p.cfi || p.r[0] != m.r[0] || p.r[1] != m.r[0] || !fits5(p.imm))
        continue;
      if (m.op == CMPIB && p.imm != -1)
        continue;
      u32 eq = m.aux == C_EQ;
      m.aux = m.op == CMPB ? 1 | (eq ? 0 : 8) : 4 | (eq ? 0 : 8);
      m.op = ADDIB;
      m.imm = p.imm;
      b.insts.erase((u32)j);
      k--;
    }
}

void HPPA::emit(MFunc& f, Obj& o) {
  bool pa20 = w64 || (ext & EXT_PA20);
  if (!w64)
    fuseAddBranch(f);
  HppaEmitter e(*this, f, o, w64, !w64 && pic, pa20);
  e.run();
}

// a frame for main (hppa64: its argument home and the 48-byte frame
// marker), then exit with its result; the kernel's start_thread passes
// argc in r25 and argv in r24, main takes them in r26 and r25
void HPPA::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  o.startOff = o.text.n;
  putN(o.text, ldo(SP, SP, w64 ? 128 : 64), 4, true);
  if (args)
    putN(o.text, copy(25, 26), 4, true);
  o.relocs.push(Reloc{o.text.n, w64 ? REL_PCREL22 : REL_PCREL17, RS_FUNC, mainIdx, 0});
  putN(o.text, w64 ? bl22(0, false) : bl(RP, 0, false), 4, true);
  putN(o.text, args ? copy(24, 25) : NOP, 4, true);
  if (!w64 && mainTy == IT_I64)
    putN(o.text, copy(RET1, 26), 4, true);
  else if (mainTy != IT_VOID)
    putN(o.text, copy(RET0, 26), 4, true);
  else
    putN(o.text, ldo(R0, 26, 0), 4, true);
  putN(o.text, ldo(R0, R20, 1), 4, true);  // exit
  putN(o.text, ble(R0, 2, 0x100), 4, true);
  putN(o.text, NOP, 4, true);
  o.startSize = o.text.n - o.startOff;
}

// the nullified delay slot of the last return is still fetched: it stays in
// the text, which may end at a page boundary
void HPPA::finishText(Obj& o) {
  putN(o.text, NOP, 4, true);
}

void HPPA::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  u32 a = (u32)getN(&o.text[r.off], 4, true);
  if (r.kind == REL_PCREL17 || r.kind == REL_PCREL22) {
    i64 d = (i64)(S - (P + 8));
    if (r.kind == REL_PCREL17 ? !fits17(d) : !fits22(d))
      fatal("call relocation out of range");
    setN(&o.text[r.off], a | (r.kind == REL_PCREL17 ? w17(d) : w22(d)), 4, true);
    return;
  }
  // REL_PCREL_LR: relative to the mfia before the addil
  i64 v = r.kind == REL_PCREL_LR ? (i64)(S - (P - 4)) : (i64)S;
  if (r.kind == REL_PCREL_LR && v != (i32)v)
    fatal("data out of the PC-relative range of 2 GB");
  u32 b = (u32)getN(&o.text[r.off + 4], 4, true);
  setN(&o.text[r.off], a | a21(lsel(v)), 4, true);
  setN(&o.text[r.off + 4], b | im14(rsel(v)), 4, true);
}

// R_PARISC_PCREL17F and PCREL22F (the linker subtracts the 8),
// R_PARISC_DIR21L and DIR14R, PCREL21L and PCREL14R (S + A - P - 8 of
// their own P: the addends make both relative to the mfia, as GCC's
// $PIC_pcrel$0 + 12 and + 16)
void HPPA::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (r.kind == REL_PCREL17) {
    out.push(ElfReloc{r.off, 12, 0, false});
    return;
  }
  if (r.kind == REL_PCREL22) {
    out.push(ElfReloc{r.off, 74, 0, false});
    return;
  }
  if (r.kind == REL_PCREL_LR) {
    out.push(ElfReloc{r.off, 10, 12, false});
    out.push(ElfReloc{r.off + 4, 14, 16, false});
    return;
  }
  out.push(ElfReloc{r.off, 2, 0, false});
  out.push(ElfReloc{r.off + 4, 6, 0, false});
}

const char* HPPA::opName(u16 op) { return nthStr(names, op); }

const char* HPPA::regName(u32 r, char* buf) {
  if (r >= F0 && r < F0 + 32)
    snprintf(buf, REG_NAME_SIZE, "fr%u", r - F0);
  else if (r < 32)
    snprintf(buf, REG_NAME_SIZE, "r%u", r);
  else
    snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 HPPA::symKind(u16 op) {
  if (op == P_J || op == CMPB || op == CMPIB || op == ADDIB || op == FBR || op == P_LAB)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace hppa

Target* targetHPPA() { return new hppa::HPPA(false); }
Target* targetHPPA64() { return new hppa::HPPA(true); }
