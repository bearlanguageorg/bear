// rivr - x86-64 and i386 frame layout, branch relaxation and binary encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "x86.h"
#include "codegen/cfg.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace x86 {

static constexpr char names[] =
    "add\0"
    "sub\0"
    "and\0"
    "or\0"
    "xor\0"
    "imul\0"
    "addi\0"
    "subi\0"
    "andi\0"
    "ori\0"
    "xori\0"
    "imul3\0"
    "neg\0"
    "not\0"
    "bswap\0"
    "shl\0"
    "shr\0"
    "sar\0"
    "rol\0"
    "ror\0"
    "shli\0"
    "shri\0"
    "sari\0"
    "roli\0"
    "rori\0"
    "shrdi\0"
    "cmp\0"
    "cmpi\0"
    "test\0"
    "setcc\0"
    "movzx8\0"
    "movsx8\0"
    "movsx16\0"
    "movsxd\0"
    "movzx16\0"
    "mov32\0"
    "cqo\0"
    "idiv\0"
    "div\0"
    "mul\0"
    "imulw\0"
    "movi\0"
    "ld8u\0"
    "ld8s\0"
    "ld16u\0"
    "ld16s\0"
    "ld32u\0"
    "ld32s\0"
    "ld64\0"
    "st8\0"
    "st16\0"
    "st32\0"
    "st64\0"
    "sti8\0"
    "sti16\0"
    "sti32\0"
    "sti64\0"
    "lea\0"
    "jcc\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "fdiv\0"
    "fand\0"
    "fandn\0"
    "for\0"
    "fxor\0"
    "fzero\0"
    "fmin\0"
    "fmax\0"
    "fsqrt\0"
    "rounds\0"
    "cmps\0"
    "vfmadd\0"
    "ucomi\0"
    "cvtsi2f\0"
    "cvttf2si\0"
    "cvtf2f\0"
    "movq.fx\0"
    "movq.xf\0"
    "ldf\0"
    "stf\0"
    "movq.st\0"
    "syscall\0"
    "wincall\0"
    "winprobe\0"
    "paddb\0"
    "paddw\0"
    "paddd\0"
    "paddq\0"
    "paddusb\0"
    "paddusw\0"
    "pminub\0"
    "pmaxub\0"
    "pminsw\0"
    "pmaxsw\0"
    "psubb\0"
    "psubw\0"
    "psubd\0"
    "psubq\0"
    "pand\0"
    "por\0"
    "pxor\0"
    "pmullw\0"
    "pcmpeqd\0"
    "addps\0"
    "subps\0"
    "mulps\0"
    "divps\0"
    "minps\0"
    "maxps\0"
    "addpd\0"
    "subpd\0"
    "mulpd\0"
    "divpd\0"
    "minpd\0"
    "maxpd\0"
    "punpcklbw\0"
    "punpcklwd\0"
    "punpcklqdq\0"
    "punpckldq\0"
    "punpckhbw\0"
    "pfadd\0"
    "pfsub\0"
    "pfmul\0"
    "pfmin\0"
    "pfmax\0"
    "pfcmpeq\0"
    "pfcmpge\0"
    "pfcmpgt\0"
    "pfacc\0"
    "psllw\0"
    "psrlw\0"
    "psraw\0"
    "pslld\0"
    "psrld\0"
    "psrad\0"
    "psllq\0"
    "psrlq\0"
    "movdqu\0"
    "movdqu\0"
    "movdqa\0"
    "pshufd\0"
    "movq.xg\0"
    "vzero\0"
    "vones\0"
    "vpmulld\0"
    "vpbroadcast\0"
    "vzeroupper\0"
    "emms\0"
    "femms\0"
    "pi2fd\0"
    "pf2id\0"
    "pfrcp\0"
    "pfrsqrt\0"
    "pswapd\0"
    "pfrcpit1\0"
    "pfrsqit1\0"
    "pfrcpit2\0"
    "vprol\0"
    "pcmpeqb\0"
    "pcmpeqw\0"
    "pmovmskb\0"
    "pandn\0"
    "vpternlog\0"
    "blendvps\0"
    "blendvpd\0"
    "pblendvb\0"
    "bsf\0"
    "bsr\0"
    "vpbroadcast.g\0"
    "cmov\0"
    "bzhi\0"
    "kmovq\0"
    "pshufb\0"
    "pcmpeqq\0"
    "ptest\0"
    "pmovx\0"
    "pmovxr\0"
    "vpmovt\0"
    "packssdw\0"
    "packsswb\0"
    "packusdw\0"
    "packuswb\0"
    "pcmpgtd\0"
    "shufps\0"
    "vshuff32x4\0"
    "vshufi32x4\0"
    "vperm2i128\0"
    "vextracti128\0"
    "vextracti64x4\0"
    "vbroadcasti128\0"
    "vinserti128\0"
    "vextracti128.m\0"
    "pshufb.m\0"
    "vcvtph2ps\0"
    "vcvtps2ph\0"
    "vpinsrw\0"
    "vpextrw\0"
    "pextrw\0"
    "pcmpgtb\0"
    "pcmpgtw\0"
    "pcmpgtq\0"
    "pmuludq\0"
    "pmaddwd\0"
    "pmaddubsw\0"
    "phaddw\0"
    "vpermq\0"
    "vpmovwb\0"
    "vpmovdw\0"
    "vpmovqd\0"
    "psadbw\0"
    "pabsb\0"
    "pabsw\0"
    "pabsd\0"
    "pabsq\0"
    "cvttps2dq\0"
    "sqrtps\0"
    "sqrtpd\0"
    "pminsb\0"
    "pminsd\0"
    "pminuw\0"
    "pminud\0"
    "pmaxsb\0"
    "pmaxsd\0"
    "pmaxuw\0"
    "pmaxud\0"
    "kcmpgt\0"
    "kcmplt\0"
    "kcmpugt\0"
    "kcmpult\0"
    "kcmpeq\0"
    "cmpps\0"
    "cmppd\0"
    "kcmpf\0"
    "vpmovm2\0"
    "vpmovb2m\0"
    "vptestmb\0"
    "kortestq\0"
    "kmovq.g\0"
    "leab\0"
    "jmpr\0"
    "jmpt\0"
    "add.m\0"
    "sub.m\0"
    "and.m\0"
    "or.m\0"
    "xor.m\0"
    "imul.m\0"
    "fadd.m\0"
    "fsub.m\0"
    "fmul.m\0"
    "fdiv.m\0"
    "fmin.m\0"
    "fmax.m\0"
    "cmovcc.m\0"
    "cmp.m\0"
    "ucomi.m\0"
    "fsqrt.m\0"
    "cvtsi2f.m\0"
    "cvtf2f.m\0"
    "cvttf2si.m\0"
    "cmp.mr\0"
    "cmp.mi\0"
    "add.mr\0"
    "sub.mr\0"
    "and.mr\0"
    "or.mr\0"
    "xor.mr\0"
    "add.mi\0"
    "sub.mi\0"
    "and.mi\0"
    "or.mi\0"
    "xor.mi\0"
    "adci\0"
    "sbbi\0"
    "sbbr\0"
    "testi\0"
    "sbb\0"
    "adc\0"
    "bt\0"
    "bti\0"
    "bts\0"
    "btr\0"
    "btc\0"
    "btsi\0"
    "btri\0"
    "btci\0"
    "andn\0"
    "blsr\0"
    "blsmsk\0"
    "blsi\0"
    "shlx\0"
    "shrx\0"
    "sarx\0"
    "rorx\0"
    "lzcnt\0"
    "tzcnt\0"
    "popcnt\0"
    "pclmulqdq\0"
    "crc32\0"
    "inc\0"
    "dec\0"
    "prefetch\0"
    "movbe.ld\0"
    "movbe.st\0"
    "rep movsb\0"
    "rep movsw\0"
    "rep stosb\0"
    "rep stosw\0"
    "mov\0"
    "la\0"
    "jmp\0"
    "call\0"
    "ret\0"
    "entry\0"
    "fmov\0"
    "callr\0"
    "laf\0"
    "tail\0";
static_assert(countStrs(names) == OP_COUNT, "names out of sync");
static constexpr char names32[] =
    "xld\0"
    "xst\0"
    "xop\0"
    "xun\0"
    "xcmp\0"
    "xconst\0"
    "xmov\0"
    "fldcw\0"
    "fnstcw\0"
    "x87\0"
    "x87.m\0"
    "fnstsw\0"
    "ah\0"
    "xop.m\0"
    "int80\0"
    "pcbase\0"
    "push\0"
    "pop\0";
static_assert(countStrs(names32) == OP32_END - OP_COUNT, "names32 out of sync");

static const char regNames[] =
    "rax\0rcx\0rdx\0rbx\0rsp\0rbp\0rsi\0rdi\0"
    "r8\0r9\0r10\0r11\0r12\0r13\0r14\0r15\0";
static const char regNames32[] = "eax\0ecx\0edx\0ebx\0esp\0ebp\0esi\0edi\0";

static bool fits8(i64 v) { return v >= -128 && v <= 127; }
static bool fits32(i64 v) { return v >= INT32_MIN && v <= INT32_MAX; }

X86::X86(bool i386, bool macos, bool krnl, bool windows) {
  prefetchAhead = 256;
  prefetchLine = 64;
  this->krnl = krnl;
  // Windows: the kernel's interface is its DLLs' functions, the POSIX-like
  // calls of the library a runtime function over them (lib/sys/windows.rv)
  pe = windows;
  if (windows) {
    syscallFn = "__rv_syscall";
    argsFn = "__rv_args";
    cc = CC_MS_X64;
  }
  raOnStack = true;
  shAdd = 0xe;  // lea
  // [base + index * 1/2/4/8 + disp32]
  addr.index(15);
  addr.indexDisp = true;
  addr.memOps = true;
  addr.dispLo = INT32_MIN;
  addr.dispHi = INT32_MAX;
  abiExt = ABI_EXT_NONE;
  elfRelative = 8;  // R_X86_64_RELATIVE / R_386_RELATIVE
  if (i386) {
    init32();
    if (windows) {
      name = "i386-windows";
      baseAddr = 0x400000;
    }
    return;
  }
  name = macos ? "x86-64-macos" : krnl  ? "x86-64-krnl"
                              : windows ? "x86-64-windows"
                                        : "x86-64";
  macho = macos;
  if (macos)
    symPrefix = "_";
  latFAdd = 4;
  latFMA = 5;
  dwarfSP = 7;
  dwarfRA = 16;
  cfaEntry = 8;
  elfMachine = 62;  // EM_X86_64
  features = FT_MUL | FT_DIV | FT_REM | FT_ROT32 | FT_ROT64 | FT_BSWAP | FT_MISALIGNED | FT_VEC | FT_SELECT | FT_FSQRT | FT_FMINMAX | FT_FMOVE | FT_CMP32 | FT_DIV32 | FT_FDIV | FT_INDEXED | FT_CLZ | FT_CTZ | FT_UADDSAT | FT_ABS | FT_MULHS | FT_REP_MEM;
  // SSE2, baseline x86-64: no byte shifts, no 64-bit multiplication, less
  // than or arithmetic right shift; 32-bit products and 64-bit equality as sequences
  vec.bytes = 16;
  vec.reverse = true;
  // the register file: its spill scratch pair is allocated where nothing spills
  vec.regs = 16;
  vec.splatLocal = true;
  vec.slp = true;
  vec.earlyUnroll = true;
  vec.caps[0] = VC_ADD | VC_LOGIC | VC_CMP | VC_USAT | VC_UMIN | VC_RED;
  vec.caps[1] = VC_INT | VC_MUL | VC_CMP | VC_USAT | VC_SMIN | VC_RED;
  vec.caps[2] = VC_INT | VC_MUL | VC_CMP | VC_RED;
  vec.caps[3] = VC_ADD | VC_LOGIC | VC_SHL | VC_SHRL | VC_CMP | VC_RED;
  for (u32 k = 1; k < 4; k++)
    vec.caps[k] |= VC_WIDEN;
  for (u32 k = 0; k < 3; k++)
    vec.caps[k] |= VC_LT | VC_NARROW;
  vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_FMIN | VC_LOGIC | VC_CMP | VC_LT | VC_RED;
  vec.caps[4] |= VC_FTOI;
  vec.caps[1] |= VC_EXTRACT;
  vec.caps[3] |= VC_EXTRACT;
  elfAbs32 = 10;   // R_X86_64_32
  elfAbsWord = 1;  // R_X86_64_64
  pageSize = 4096;
  baseAddr = krnl ? 0x1000000000ull : macos ? 0x100000000ull
                                            : 0x400000ull;
  // Microsoft x64 keeps rsi, rdi and xmm6-xmm15 (their low 128 bits) over calls
  static const u8 order[] = {R9, R8, RDI, RSI, RDX, RCX, RAX, RBX, R12, R13, R14, R15, RBP};
  static const u8 winOrder[] = {R9, R8, RDX, RCX, RAX, RBX, RSI, RDI, R12, R13, R14, R15, RBP};
  initRegs(RC_INT, windows ? winOrder : order, countof(order), 0, R10, R11, 3);
  for (u32 r : {RAX, RCX, RDX, RSI, RDI, R8, R9, R10, R11})
    (windows && (r == RSI || r == RDI) ? ri.calleeSaved : ri.callerSaved).set(r);
  for (u32 r : {RBX, RBP, R12, R13, R14, R15})
    ri.calleeSaved.set(r);
  // all SSE registers are caller saved in the System V ABI; the spill
  // scratch pair is the last two of those that calls do not keep
  u32 volat = windows ? 6 : 16, scr = volat - 2;
  if (8 < scr)
    addRange(RC_FP, XMM0 + 8, XMM0 + scr - 1, false, true, 1);
  addRange(RC_FP, XMM0, XMM0 + (scr < 8 ? scr : 8) - 1, true, true, 1);
  if (volat < 16) {
    addRange(RC_FP, XMM0 + volat, XMM0 + 15, false, true, -1);
    setRange(ri.vecClobbered, XMM0 + volat, XMM0 + 15);
  }
  addRange(RC_FP, XMM0 + scr, XMM0 + scr + 1, false, false, 1);
  setScratch(RC_FP, XMM0 + scr, XMM0 + scr + 1, 3);
  setScratch(RC_VEC, XMM0 + scr, XMM0 + scr + 1, 3);
  addRange(RC_VEC, MM0, MM0 + 7, false, false, 1);
  setRange(ri.allocatable, MM0, MM0 + 7);
  addRange(RC_VEC, ZMM16, ZMM16 + 15, false, false, 1);
  setRange(ri.allocatable, ZMM16, ZMM16 + 15);
  static_assert(OP32_END <= 512, "x64ImpOps covers opcodes 0..511");
  struct ImpBits {
    u64 w[8] = {};
    constexpr ImpBits(std::initializer_list<u16> ops) {
      for (u16 op : ops)
        w[op >> 6] |= 1ull << (op & 63);
    }
  };
  static constexpr ImpBits x64ImpOps = {
      P_ENTRY, P_TAIL, P_CALL, P_CALLR, WINCALL, SYSCALL, INT80,
      SHL, SHR, SAR, ROL, ROR, BLENDVPS, BLENDVPD, PBLENDVB,
      CQO, IDIV, DIV, MULW, IMULW, REPMOVSB, REPMOVSW, REPSTOSB,
      REPSTOSW, XCMP, PUSH, POP, P_RET};
  impOpBits = x64ImpOps.w;
}

void X86::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  clobber = false;
  u32 dn = defs.n, un = uses.n;
  if (dn + m.nd + 24 > defs.cap)
    defs.reserve(dn + m.nd + 24);
  if (un + m.nu + 24 > uses.cap)
    uses.reserve(un + m.nu + 24);
  u32 *dp = defs.p, *up = uses.p;
  for (u32 j = 0; j < m.nd; j++)
    dp[dn++] = m.r[j];
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    up[un++] = m.r[j];
  switch (m.op) {
  // aux: bits 0-5 for the integer argument registers, bits 8-15 for xmm0-xmm7
  case P_ENTRY:
    if (m32) {
      for (u32 k = 0; k < countof(retRegs32); k++)
        if (m.aux >> k & 1)
          dp[dn++] = retRegs32[k];
    } else {
      for (u32 k = 0; k < 16; k++)
        if (m.aux >> k & 1)
          dp[dn++] = k < 8 ? argRegOf(pe, k) : XMM0 + k - 8;
    }
    break;
  case P_TAIL:
  case P_CALL:
  case P_CALLR:
  case WINCALL:
    if (m32) {
      for (u32 k = 0; k < countof(retRegs32); k++)
        if (m.aux >> k & 1)
          up[un++] = retRegs32[k];
      // Windows: ebx holds esp over a call through a pointer or of an imported function
      if (pe && (m.op == P_CALLR || m.op == WINCALL))
        up[un++] = RBX;
      if (m.op == P_TAIL)
        break;
      for (u32 r : retRegs32)
        dp[dn++] = r;
      if (m.aux & RET_X87)
        dp[dn++] = FP0;
    } else {
      for (u32 k = 0; k < 16; k++)
        if (m.aux >> k & 1)
          up[un++] = k < 8 ? argRegOf(pe, k) : XMM0 + k - 8;
      if (m.op == P_TAIL)
        break;
      // the result registers
      for (u32 k = 0; k < (pe ? countof(winRetRegs) : countof(retRegs)); k++)
        dp[dn++] = retRegOf(pe, k);
      for (u32 k = 0; k < (pe ? countof(winRegs) : 8); k++)
        dp[dn++] = XMM0 + k;
    }
    clobber = true;
    break;
  case SYSCALL:
  case INT80: {
    up[un++] = RAX;
    for (u32 k = 0; k < m.aux; k++)
      up[un++] = m.op == INT80 ? sysRegs32[k] : sysRegs[k];
    dp[dn++] = RAX;
    if (m.op == SYSCALL) {
      dp[dn++] = RCX;
      dp[dn++] = R11;
    }
    break;
  }
  case SHL:
  case SHR:
  case SAR:
  case ROL:
  case ROR: up[un++] = RCX; break;
  case BLENDVPS:
  case BLENDVPD:
  case PBLENDVB:
    if (!(m.aux & X_VEX))
      up[un++] = XMM0;
    break;
  case CQO:
    up[un++] = RAX;
    dp[dn++] = RDX;
    break;
  case IDIV:
  case DIV:
    up[un++] = RAX;
    up[un++] = RDX;
    dp[dn++] = RAX;
    dp[dn++] = RDX;
    break;
  case MULW:
  case IMULW:
    up[un++] = RAX;
    dp[dn++] = RAX;
    dp[dn++] = RDX;
    break;
  case REPMOVSB:
  case REPMOVSW:
    up[un++] = RDI;
    up[un++] = RSI;
    up[un++] = RCX;
    dp[dn++] = RDI;
    dp[dn++] = RSI;
    dp[dn++] = RCX;
    break;
  case REPSTOSB:
  case REPSTOSW:
    up[un++] = RDI;
    up[un++] = RAX;
    up[un++] = RCX;
    dp[dn++] = RDI;
    dp[dn++] = RCX;
    break;
  // fnstsw ax
  case XCMP:
    if (!m.aux)
      dp[dn++] = RAX;
    break;
  case PUSH:
  case POP:
    up[un++] = RSP;
    dp[dn++] = RSP;
    break;
  // integer result k at bit 2k, float result k at bit 2k + 1
  case P_RET:
    if (m32) {
      for (u32 k = 0; k < countof(retRegs32); k++)
        if (m.aux >> k & 1)
          up[un++] = retRegs32[k];
      if (m.aux & RET_X87)
        up[un++] = FP0;
    } else {
      for (u32 k = 0; k < 16; k++)
        if (m.aux >> k & 1)
          up[un++] = k & 1 ? XMM0 + k / 2 : retRegOf(pe, k / 2);
    }
    break;
  default: break;
  }
  if (m32) {
    // MMX instructions take the x87 registers: no x87 value lives across them
    if ((m.flags & MF_TGT) || m.op == EMMS || m.op == FEMMS)
      for (u32 r = 0; r < NFP; r++)
        dp[dn++] = FP0 + r;
    // x87 instructions share the MMX registers: no MMX value lives across them
    if (ext & (EXT_MMX | EXT_3DNOW))
      switch (m.op) {
      case XLD:
      case XST:
      case XOP:
      case XOPM:
      case XUN:
      case XCMP:
      case XCONST:
      case P_XMV:
      case XLDCW:
      case XSTCW:
        for (u32 r = 0; r < NMM; r++)
          dp[dn++] = MM0 + r;
        break;
      default: break;
      }
  }
  defs.n = dn;
  uses.n = un;
}

// EFLAGS as the scheduler's implicit resource; AVX-512 masks, transfers,
// state changes (vzeroupper, emms, the x87 control word) are barriers
// lea, add or sub of a constant at the full width (x86-64's 32-bit forms
// zero-extend)
bool X86::addImm(const MInst& m, u32& r, i64& k) {
  bool lea = m.op == LEA && !m.index && !(m.flags & (MF_FRAME | MF_INARG | MF_DATA | MF_PCREL)) && !m.sym;
  if ((!lea && m.op != ADDI && m.op != SUBI && m.op != INC && m.op != DEC) || m.r[0] != m.r[1] || m.aux > 1 || (m.aux && !m32))
    return false;
  r = m.r[0];
  k = m.op == SUBI ? -m.imm : m.op == INC ? 1
                          : m.op == DEC   ? -1
                                          : m.imm;
  return true;
}

bool X86::dispFits(const MInst& m, i64 d) { return !(m.flags & (MF_FRAME | MF_INARG | MF_DATA | MF_PCREL)) && !m.sym && fits32(d); }

void X86::schedInfo(const MInst& m, SchedInfo& s) {
  const u32 FLAGS = RES0;
  bool w32 = m32 || m.aux;
  static constexpr SchedTable<OP_COUNT> tbl = {
      {ADD, scOp(OC_ALU, 0, 1)},
      {SUB, scOp(OC_ALU, 0, 1)},
      {AND, scOp(OC_ALU, 0, 1)},
      {OR, scOp(OC_ALU, 0, 1)},
      {XOR, scOp(OC_ALU, 0, 1)},
      {ADDI, scOp(OC_ALU, 0, 1)},
      {SUBI, scOp(OC_ALU, 0, 1)},
      {ANDI, scOp(OC_ALU, 0, 1)},
      {ORI, scOp(OC_ALU, 0, 1)},
      {XORI, scOp(OC_ALU, 0, 1)},
      {NEG, scOp(OC_ALU, 0, 1)},
      {CMP, scOp(OC_ALU, 0, 1)},
      {CMPI, scOp(OC_ALU, 0, 1)},
      {TEST, scOp(OC_ALU, 0, 1)},
      {TESTI, scOp(OC_ALU, 0, 1)},
      {BSF, scOp(OC_ALU, 0, 1)},
      {BSR, scOp(OC_ALU, 0, 1)},
      {BZHI, scOp(OC_ALU, 0, 1)},
      {BT, scOp(OC_ALU, 0, 1)},
      {BTI, scOp(OC_ALU, 0, 1)},
      {BTS, scOp(OC_ALU, 0, 1)},
      {BTR, scOp(OC_ALU, 0, 1)},
      {BTC, scOp(OC_ALU, 0, 1)},
      {BTSI, scOp(OC_ALU, 0, 1)},
      {BTRI, scOp(OC_ALU, 0, 1)},
      {BTCI, scOp(OC_ALU, 0, 1)},
      {ANDN, scOp(OC_ALU, 0, 1)},
      {BLSR, scOp(OC_ALU, 0, 1)},
      {BLSMSK, scOp(OC_ALU, 0, 1)},
      {BLSI, scOp(OC_ALU, 0, 1)},
      {LZCNT, scOp(OC_ALU, 0, 1)},
      {TZCNT, scOp(OC_ALU, 0, 1)},
      {POPCNT, scOp(OC_ALU, 0, 1)},
      {INC, scOp(OC_ALU, 0, 1)},
      {DEC, scOp(OC_ALU, 0, 1)},
      {SHLX, scOp(OC_SHIFT)},
      {SHRX, scOp(OC_SHIFT)},
      {SARX, scOp(OC_SHIFT)},
      {RORX, scOp(OC_SHIFT)},
      {SHL, scOp(OC_SHIFT, 0, 1)},
      {SHR, scOp(OC_SHIFT, 0, 1)},
      {SAR, scOp(OC_SHIFT, 0, 1)},
      {ROL, scOp(OC_SHIFT, 0, 1)},
      {ROR, scOp(OC_SHIFT, 0, 1)},
      {SHLI, scOp(OC_SHIFT, 0, 1)},
      {SHRI, scOp(OC_SHIFT, 0, 1)},
      {SARI, scOp(OC_SHIFT, 0, 1)},
      {ROLI, scOp(OC_SHIFT, 0, 1)},
      {RORI, scOp(OC_SHIFT, 0, 1)},
      {SHRDI, scOp(OC_SHIFT, 0, 1)},
      {CRC32, scOp(OC_MUL)},
      {SETCC, scOp(OC_ALU, 1, 0)},
      {CMOVCC, scOp(OC_ALU, 1, 0)},
      {SBB, scOp(OC_ALU, 1, 1)},
      {ADC, scOp(OC_ALU, 1, 1)},
      {ADCI, scOp(OC_ALU, 1, 1)},
      {SBBI, scOp(OC_ALU, 1, 1)},
      {SBBR, scOp(OC_ALU, 1, 1)},
      {NOT, scOp(OC_ALU)},
      {BSWAP, scOp(OC_ALU)},
      {MOVSX16R, scOp(OC_ALU)},
      {MOVSXDR, scOp(OC_ALU)},
      {MOVZX16R, scOp(OC_ALU)},
      {MOV32R, scOp(OC_ALU)},
      {CQO, scOp(OC_ALU)},
      {MOVRI, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {LEAB, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {MOVQ_ST, scSt(OC_STORE, 4)},
      {FADD, scOp(OC_FADD)},
      {FSUB, scOp(OC_FADD)},
      {FMIN, scOp(OC_FADD)},
      {FMAX, scOp(OC_FADD)},
      {CVTSI2F, scOp(OC_FADD)},
      {CVTTF2SI, scOp(OC_FADD)},
      {CVTTPS2DQ, scOp(OC_FADD)},
      {CVTF2F, scOp(OC_FADD)},
      {ROUNDS, scOp(OC_FADD)},
      {CMPS, scOp(OC_FADD)},
      {FMUL, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
      {DIVPS, scOp(OC_FDIV)},
      {DIVPD, scOp(OC_FDIV)},
      {SQRTPS, scOp(OC_FDIV)},
      {SQRTPD, scOp(OC_FDIV)},
      {UCOMI, scOp(OC_FADD, 0, 1)},
      {ADDPS, scOp(OC_VFP)},
      {SUBPS, scOp(OC_VFP)},
      {MULPS, scOp(OC_VFP)},
      {MINPS, scOp(OC_VFP)},
      {MAXPS, scOp(OC_VFP)},
      {ADDPD, scOp(OC_VFP)},
      {SUBPD, scOp(OC_VFP)},
      {MULPD, scOp(OC_VFP)},
      {MINPD, scOp(OC_VFP)},
      {MAXPD, scOp(OC_VFP)},
      {CMPPS, scOp(OC_VFP)},
      {CMPPD, scOp(OC_VFP)},
      {PFADD, scOp(OC_VFP)},
      {PFSUB, scOp(OC_VFP)},
      {PFMUL, scOp(OC_VFP)},
      {PFMIN, scOp(OC_VFP)},
      {PFMAX, scOp(OC_VFP)},
      {PFCMPEQ, scOp(OC_VFP)},
      {PFCMPGE, scOp(OC_VFP)},
      {PFCMPGT, scOp(OC_VFP)},
      {PFACC, scOp(OC_VFP)},
      {PI2FD, scOp(OC_VFP)},
      {PF2ID, scOp(OC_VFP)},
      {PFRCP, scOp(OC_VFP)},
      {PFRSQRT, scOp(OC_VFP)},
      {PSWAPD, scOp(OC_VFP)},
      {PFRCPIT1, scOp(OC_VFP)},
      {PFRSQIT1, scOp(OC_VFP)},
      {PFRCPIT2, scOp(OC_VFP)},
      {PMULLW, scOp(OC_VMUL)},
      {PMULLD, scOp(OC_VMUL)},
      {PMULUDQ, scOp(OC_VMUL)},
      {PMADDWD, scOp(OC_VMUL)},
      {PMADDUBSW, scOp(OC_VMUL)},
      {PSADBW, scOp(OC_VMUL)},
      {PCLMULQDQ, scOp(OC_VMUL)},
      {FAND, scOp(OC_VALU)},
      {FANDN, scOp(OC_VALU)},
      {FOR, scOp(OC_VALU)},
      {FXOR, scOp(OC_VALU)},
      {FZERO, scOp(OC_VALU)},
      {MOVQ_FX, scOp(OC_VALU)},
      {MOVQ_XF, scOp(OC_VALU)},
      {PEXTRW, scOp(OC_VALU)},
      {P_FMV, scOp(OC_VALU)},
      {PADDB, scOp(OC_VALU)},
      {PADDW, scOp(OC_VALU)},
      {PADDD, scOp(OC_VALU)},
      {PADDQ, scOp(OC_VALU)},
      {PADDUSB, scOp(OC_VALU)},
      {PADDUSW, scOp(OC_VALU)},
      {PMINUB, scOp(OC_VALU)},
      {PMAXUB, scOp(OC_VALU)},
      {PMINSW, scOp(OC_VALU)},
      {PMAXSW, scOp(OC_VALU)},
      {PSUBB, scOp(OC_VALU)},
      {PSUBW, scOp(OC_VALU)},
      {PSUBD, scOp(OC_VALU)},
      {PSUBQ, scOp(OC_VALU)},
      {PAND, scOp(OC_VALU)},
      {POR, scOp(OC_VALU)},
      {PXOR, scOp(OC_VALU)},
      {PCMPEQD, scOp(OC_VALU)},
      {PUNPCKLBW, scOp(OC_VALU)},
      {PUNPCKLWD, scOp(OC_VALU)},
      {PUNPCKLQDQ, scOp(OC_VALU)},
      {PUNPCKLDQ, scOp(OC_VALU)},
      {PUNPCKHBW, scOp(OC_VALU)},
      {PSLLW, scOp(OC_VALU)},
      {PSRLW, scOp(OC_VALU)},
      {PSRAW, scOp(OC_VALU)},
      {PSLLD, scOp(OC_VALU)},
      {PSRLD, scOp(OC_VALU)},
      {PSRAD, scOp(OC_VALU)},
      {PSLLQ, scOp(OC_VALU)},
      {PSRLQ, scOp(OC_VALU)},
      {MOVDQA, scOp(OC_VALU)},
      {PSHUFD, scOp(OC_VALU)},
      {MOVQ_XG, scOp(OC_VALU)},
      {VZERO, scOp(OC_VALU)},
      {VONES, scOp(OC_VALU)},
      {VPBROADCAST, scOp(OC_VALU)},
      {VPROLI, scOp(OC_VALU)},
      {PCMPEQB, scOp(OC_VALU)},
      {PCMPEQW, scOp(OC_VALU)},
      {PMOVMSKB, scOp(OC_VALU)},
      {PANDN, scOp(OC_VALU)},
      {VPTERNLOG, scOp(OC_VALU)},
      {VPBROADCASTG, scOp(OC_VALU)},
      {PSHUFB, scOp(OC_VALU)},
      {PCMPEQQ, scOp(OC_VALU)},
      {PACKSSDW, scOp(OC_VALU)},
      {PACKSSWB, scOp(OC_VALU)},
      {PACKUSDW, scOp(OC_VALU)},
      {PACKUSWB, scOp(OC_VALU)},
      {PCMPGTD, scOp(OC_VALU)},
      {SHUFPS, scOp(OC_VALU)},
      {VSHUFF32X4, scOp(OC_VALU)},
      {VSHUFI32X4, scOp(OC_VALU)},
      {PHADDW, scOp(OC_VALU)},
      {VPERMQ, scOp(OC_VALU)},
      {PMOVXR, scOp(OC_VALU)},
      {VPMOVWB, scOp(OC_VALU)},
      {VPMOVDW, scOp(OC_VALU)},
      {VPMOVQD, scOp(OC_VALU)},
      {VPERM2I128, scOp(OC_VALU)},
      {VEXTRACTI128, scOp(OC_VALU)},
      {VEXTRACTI64X4, scOp(OC_VALU)},
      {PCMPGTB, scOp(OC_VALU)},
      {PCMPGTW, scOp(OC_VALU)},
      {PCMPGTQ, scOp(OC_VALU)},
      {PABSB, scOp(OC_VALU)},
      {PABSW, scOp(OC_VALU)},
      {PABSD, scOp(OC_VALU)},
      {PABSQ, scOp(OC_VALU)},
      {PMINSB, scOp(OC_VALU)},
      {PMINSD, scOp(OC_VALU)},
      {PMINUW, scOp(OC_VALU)},
      {PMINUD, scOp(OC_VALU)},
      {PMAXSB, scOp(OC_VALU)},
      {PMAXSD, scOp(OC_VALU)},
      {PMAXUW, scOp(OC_VALU)},
      {PMAXUD, scOp(OC_VALU)},
      {PTEST, scOp(OC_VALU, 0, 1)},
      {VPEXTRW, scSt(OC_STORE, 2)},
      {VBCASTI128, scLd(OC_FLOAD, 5)},
      {VEXTRACTM, scSt(OC_STORE, 5)},
      {JCC, scOp(OC_NONE, 1, 0)},
  };
  auto mem = [&](u8 cls, bool ld, bool st, i8 base, u8 bytes) {
    s.cls = cls;
    s.load = ld;
    s.store = st;
    s.base = m.flags & MF_DATA ? -1 : base;
    s.bytes = bytes;
    if (s.base >= 0)
      s.addr |= 1 << s.base;
    if (m.index)
      s.addr |= 1 << m.index;
  };
  static const u8 xkBytes[] = {4, 8, 2, 4, 8, 10, 0, 0};
  if (applySched(m, s, tbl.e, OP_COUNT, true)) {
    if ((m.aux & (X_MASK | X_KMASK)) && s.cls == OC_VALU)
      s.cls = OC_NONE;
  } else {
    switch (m.op) {
    case IMUL:
    case IMUL3:
    case MULW:
    case IMULW:
      s.cls = w32 ? OC_MUL : OC_MUL64;
      s.defs.push(FLAGS);
      break;
    case IDIV:
    case DIV:
      s.cls = w32 ? OC_DIV : OC_DIV64;
      s.defs.push(FLAGS);
      break;
    // i386 sources without a byte form extend by and or shifts (enc32)
    case MOVZX8R:
    case MOVSX8R:
      s.cls = OC_ALU;
      if (m32 && m.r[1] >= 4)
        s.defs.push(FLAGS);
      break;
    case LEA:
      s.cls = OC_ALU;
      s.addr = 2 | (m.index ? 1 << m.index : 0);
      break;
    case LD8U:
    case LD8S:
    case LD16U:
    case LD16S:
    case LD32U:
    case LD32S:
    case LD64: {
      static const u8 by[] = {1, 1, 2, 2, 4, 4, 8};
      mem(OC_LOAD, true, false, 1, m.op == LD64 && m32 ? 4 : by[m.op - LD8U]);
      break;
    }
    case ST8:
    case ST16:
    case ST32:
    case ST64: mem(OC_STORE, false, true, 0, m.op == ST64 && m32 ? 4 : 1 << (m.op - ST8)); break;
    case STI8:
    case STI16:
    case STI32:
    case STI64: mem(OC_STORE, false, true, 0, m.op == STI64 && m32 ? 4 : 1 << (m.op - STI8)); break;
    case LDF: mem(OC_FLOAD, true, false, 1, m.aux & 1 ? 8 : 4); break;
    case PREFETCH: mem(OC_LOAD, false, false, 0, 0); break;
    case MOVBE_LD: mem(OC_LOAD, true, false, 1, m.msize); break;
    case MOVBE_ST: mem(OC_STORE, false, true, 0, m.msize); break;
    case STF: mem(OC_STORE, false, true, 0, m.aux & 1 ? 8 : 4); break;
    case VFMADD:
      if (m.aux & X_MEM)
        mem(OC_FMUL, true, false, 3, m.aux & (X_VEX | X_EVEX) ? 0 : (m.aux & X_W ? 8 : 4));
      else
        s.cls = OC_FMUL;
      break;
    case BLENDVPS:
    case BLENDVPD:
    case PBLENDVB:
      s.cls = OC_VALU;
      if (!(m.aux & X_VEX))
        s.uses.push(XMM0);
      break;
    case VCVTPH2PS:
    case VCVTPS2PH:
      if (!m.msize)
        s.cls = OC_FADD;
      else if (m.op == VCVTPH2PS)
        mem(OC_FLOAD, true, false, 1, 0);
      else
        mem(OC_STORE, false, true, 0, 0);
      break;
    case VPINSRW: mem(OC_FLOAD, true, false, 2, 2); break;
    case MOVDQU_LD:
    case PMOVX:
      if (!(m.aux & X_MASK))
        mem(OC_FLOAD, true, false, 1, 0);
      break;
    case VINSERTI128: mem(OC_FLOAD, true, false, 2, 16); break;
    case PSHUFBM: mem(OC_FLOAD, true, false, 2, 0); break;
    case MOVDQU_ST:
    case VPMOVT:
      if (!(m.aux & X_MASK))
        mem(OC_STORE, false, true, 0, 0);
      break;
    case ADDM:
    case SUBM:
    case ANDM:
    case ORM:
    case XORM:
      mem(OC_ALU, true, false, 2, w32 ? 4 : 8);
      s.defs.push(FLAGS);
      break;
    case IMULM:
      mem(w32 ? OC_MUL : OC_MUL64, true, false, 2, w32 ? 4 : 8);
      s.defs.push(FLAGS);
      break;
    case FADDM:
    case FSUBM:
    case FMINM:
    case FMAXM: mem(OC_FADD, true, false, 2, m.aux & 1 ? 8 : 4); break;
    case FMULM: mem(OC_FMUL, true, false, 2, m.aux & 1 ? 8 : 4); break;
    case FDIVM: mem(OC_FDIV, true, false, 2, m.aux & 1 ? 8 : 4); break;
    case CMOVCCM:
      mem(OC_ALU, true, false, 2, m.aux & 1 || m32 ? 4 : 8);
      s.uses.push(FLAGS);
      break;
    case CMPM:
      mem(OC_ALU, true, false, 1, w32 ? 4 : 8);
      s.defs.push(FLAGS);
      break;
    case UCOMIM:
      mem(OC_FADD, true, false, 1, m.aux & 1 ? 8 : 4);
      s.defs.push(FLAGS);
      break;
    case FSQRTM: mem(OC_FDIV, true, false, 1, m.aux & 1 ? 8 : 4); break;
    case CVTSI2FM: mem(OC_FADD, true, false, 1, m.aux & 2 || m32 ? 4 : 8); break;
    case CVTF2FM:
    case CVTTF2SIM: mem(OC_FADD, true, false, 1, m.aux & 1 ? 8 : 4); break;
    case CMPMR:
    case CMPMI:
      mem(OC_ALU, true, false, 0, m.msize);
      s.defs.push(FLAGS);
      break;
    case ADDMR:
    case SUBMR:
    case ANDMR:
    case ORMR:
    case XORMR:
    case ADDMI:
    case SUBMI:
    case ANDMI:
    case ORMI:
    case XORMI:
      mem(OC_ALU, true, true, 0, m.msize);
      s.defs.push(FLAGS);
      break;
    // i386: x87 operations on virtual registers (the stackifier comes later)
    case XLD: mem(OC_FLOAD, true, false, 1, xkBytes[m.aux & 7]); break;
    case XST: mem(OC_FSTORE, false, true, 0, xkBytes[m.aux & 7]); break;
    case XOP:
      s.cls = (m.aux & 3) == XA_MUL ? OC_FMUL : (m.aux & 3) == XA_DIV ? OC_FDIV
                                                                      : OC_FADD;
      break;
    case XOPM:
      mem((m.aux & 3) == XA_MUL ? OC_FMUL : (m.aux & 3) == XA_DIV ? OC_FDIV
                                                                  : OC_FADD,
          true, false, 2, xkBytes[m.aux >> 4 & 7]);
      break;
    case XUN: s.cls = m.aux == XU_SQRT ? OC_FDIV : OC_FADD; break;
    case XCONST:
    case P_XMV: s.cls = OC_FLOAD; break;
    case PCBASE: s.cls = OC_LOAD; break;
    case XCMP:
      s.cls = OC_FADD;
      if (m.aux)
        s.defs.push(FLAGS);
      break;
    case AHOP:
      s.cls = OC_ALU;
      s.defs.push(FLAGS);
      break;
    default: break;
    }
  }
  // a vector operation reading a spill slot
  if (vecFold(m.op) && (m.aux & X_MEM))
    mem(s.cls, true, false, 2, 0);
}

MInst X86::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mLd(LD64, reg, RSP, 0);
  if (cls == RC_FP) {
    m.op = LDF;
    m.aux = !m32 || (ext & EXT_SSE2);
  }
  if (cls == RC_X87) {
    m.op = XLD;
    m.aux = XK_F80;
  }
  if (cls == RC_VEC) {
    m.op = MOVDQU_LD;
    m.aux = vecAux();
  }
  // i386: an MMX move clobbers the x87 registers too
  m.flags = MF_FRAME | (m32 && cls == RC_VEC && (m.aux & X_MMX) ? (u32)MF_TGT : 0u);
  m.sym = slot;
  return m;
}

MInst X86::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mSt(ST64, RSP, reg, 0);
  if (cls == RC_FP) {
    m.op = STF;
    m.aux = !m32 || (ext & EXT_SSE2);
  }
  if (cls == RC_X87) {
    m.op = XST;
    m.aux = XK_F80;
  }
  if (cls == RC_VEC) {
    m.op = MOVDQU_ST;
    m.aux = vecAux();
  }
  m.flags = MF_FRAME | (m32 && cls == RC_VEC && (m.aux & X_MMX) ? (u32)MF_TGT : 0u);
  m.sym = slot;
  return m;
}

u32 X86::vecAux() const {
  if (ext & (EXT_MMX | EXT_3DNOW))
    return X_MMX;
  if (ext & EXT_AVX512)
    return X_EVEX | 3u << X_LANE;
  return ext & (EXT_AVX | EXT_AVX2) ? (u32)X_VEX : 0u;
}

static bool vecCommutOp(u16 op) {
  switch (op) {
  case PADDB:
  case PADDW:
  case PADDD:
  case PADDQ:
  case PADDUSB:
  case PADDUSW:
  case PMINUB:
  case PMAXUB:
  case PMINSW:
  case PMAXSW:
  case PAND:
  case POR:
  case PXOR:
  case PMULLW:
  case PCMPEQD:
  case ADDPS:
  case MULPS:
  case ADDPD:
  case MULPD:
  case PMINSB:
  case PMINSD:
  case PMINUW:
  case PMINUD:
  case PMAXSB:
  case PMAXSD:
  case PMAXUW:
  case PMAXUD:
  case PMADDWD: return true;
  default: return false;
  }
}

// the memory operand forms of the ALU, compare and scalar SSE operations;
// read-modify-write where the def fills the whole slot (no 32-bit form on x86-64)
bool X86::foldSpill(const MFunc& f, MInst& m, u32 j, u32 slot) {
  if (m.flags || m.index)
    return false;
  if (m.op == VFMADD) {
    if (m.nu != 3 || (m.aux & (X_MASK | X_MEM)))
      return false;
    if (j == 2) {
      if (m.aux & X_FMA213)
        return false;
      m.r[2] = m.r[3];
    } else if (j != 3)
      return false;
    m.r[3] = RSP;
    m.aux |= X_MEM;
    m.flags = MF_FRAME;
    m.sym = slot;
    m.imm = 0;
    return true;
  }
  // vector operations d = a op s: s from the slot (whole vectors; 16-byte
  // slots hold legacy SSE's aligned operands), not SSE without SSE2's ps forms
  if (vecFold(m.op)) {
    if (m.nu != 2 || !isVreg(m.r[j]) || f.vregClass(m.r[j]) != RC_VEC ||
        (m.aux & (X_MASK | X_KMASK | X_MEM)) || (m32 && !(ext & EXT_SSE2) && !(m.aux & X_MMX)))
      return false;
    if (j == 1) {
      if (!(m.aux & (X_VEX | X_EVEX)) || !vecCommutOp(m.op))
        return false;
      m.r[1] = m.r[2];
    } else if (j != 2)
      return false;
    m.r[2] = RSP;
    m.aux |= X_MEM;
    m.flags = MF_FRAME;
    m.sym = slot;
    m.imm = 0;
    return true;
  }
  bool full = m32 || !m.aux;
  u8 msize = full && !m32 ? 8 : 4;
  MInst x;
  x.flags = MF_FRAME;
  x.sym = slot;
  switch (m.op) {
  case ADD:
  case SUB:
  case AND:
  case OR:
  case XOR:
  case IMUL:
    if (m.nu != 2 || m.r[0] != m.r[1] || m.aux > 1)
      return false;
    if (j == 2) {
      x.op = (u16)(ADDM + (m.op - ADD));
      x.nd = 1;
      x.nu = 2;
      x.r[0] = x.r[1] = m.r[0];
      x.r[2] = RSP;
      x.aux = m.aux;
    } else if (m.op != IMUL && full) {
      static const u16 rmw[] = {ADDMR, SUBMR, ANDMR, ORMR, XORMR};
      x.op = rmw[m.op - ADD];
      x.nu = 2;
      x.r[0] = RSP;
      x.r[1] = m.r[2];
      x.msize = msize;
    } else
      return false;
    break;
  case ADDI:
  case SUBI:
  case ANDI:
  case ORI:
  case XORI:
    if (m.nu != 1 || !full || m.aux > 1 || !fits32(m.imm))
      return false;
    x.op = (u16)(ADDMI + (m.op - ADDI));
    x.nu = 1;
    x.r[0] = RSP;
    x.aux = (u32)m.imm;
    x.msize = msize;
    break;
  case CMP:
    x.nu = 2;
    x.op = j == 1 ? CMPM : CMPMR;
    x.r[0] = j == 1 ? m.r[0] : RSP;
    x.r[1] = j == 1 ? RSP : m.r[1];
    x.aux = j == 1 ? m.aux : 0;
    x.msize = j == 1 ? 0 : m.aux ? 4
                                 : msize;
    break;
  // test a, a and cmp [m], 0 set the same flags
  case CMPI:
  case TEST:
    if (m.nu != 1 || !fits32(m.imm))
      return false;
    x.op = CMPMI;
    x.nu = 1;
    x.r[0] = RSP;
    x.aux = m.op == CMPI ? (u32)m.imm : 0;
    x.msize = m.aux ? 4 : msize;
    break;
  case FADD:
  case FSUB:
  case FMUL:
  case FDIV:
  case FMIN:
  case FMAX: {
    static const u16 fm[] = {FADDM, FSUBM, FMULM, FDIVM, 0, 0, 0, 0, 0, FMINM, FMAXM};
    static_assert(countof(fm) == FMAX - FADD + 1);
    bool vex = ext & (EXT_AVX | EXT_AVX2 | EXT_AVX512);
    if (m.nu != 2 || m.aux > 1)
      return false;
    u32 reg = m.r[1];
    if (j == 1) {
      if (!vex || (m.op != FADD && m.op != FMUL))
        return false;
      reg = m.r[2];
    } else if (j != 2 || (!vex && m.r[0] != m.r[1]))
      return false;
    x.op = fm[m.op - FADD];
    x.nd = 1;
    x.nu = 2;
    x.r[0] = m.r[0];
    x.r[1] = reg;
    x.r[2] = RSP;
    x.aux = m.aux;
    break;
  }
  case UCOMI:
    if (j != 1 || m.aux > 1)
      return false;
    x.op = UCOMIM;
    x.nu = 2;
    x.r[0] = m.r[0];
    x.r[1] = RSP;
    x.aux = m.aux;
    break;
  default: return false;
  }
  x.line = m.line;
  x.file = m.file;
  x.site = m.site;
  m = x;
  return true;
}

bool X86::reloadCopy(u32 d, u32 s, MInst& m) {
  if (m.op == LD64) {
    if (ri.cls[d] != RC_INT || ri.cls[s] != RC_INT)
      return false;
    setI(m, P_MV, d, s, 0);
    return true;
  }
  if (m.op == LDF) {
    if (ri.cls[d] != RC_FP || ri.cls[s] != RC_FP)
      return false;
    setI(m, P_FMV, d, s, 0);
    return true;
  }
  if (m.op == MOVDQU_LD) {
    u32 aux = vecAux();
    bool mm = aux & X_MMX;
    auto ok = [&](u32 r) { return mm ? isMM(r) : (!isMM(r) && (ri.cls[r] == RC_FP || ri.cls[r] == RC_VEC)); };
    if (!ok(d) || !ok(s))
      return false;
    setI(m, MOVDQA, d, s, 0);
    m.aux = aux;
    if (m32 && mm)
      m.flags = MF_TGT;
    return true;
  }
  return false;
}

bool X86::fullCopy(const MInst& m) {
  return !m.imm && m.op == MOVDQA && (m.aux & ~(u32)X_FLT) == vecAux();
}

// vector units beyond the SSE2 baseline: SSSE3 (pshufb splats), SSE4.1
// (pmulld, pcmpeqq, ptest), AVX (those in VEX.128 three-operand forms),
// AVX2 (256 bits, broadcasts), MMX (64 bits in mm registers) and 3DNow!
// (MMX with f32 pairs, no division)
bool X86::enableExt(std::string_view name) {
  // BMI1 (andn, blsr, blsi, blsmsk, tzcnt), BMI2 (bzhi, shlx, shrx, sarx, rorx),
  // LZCNT (ABM), POPCNT, MOVBE and PCLMULQDQ beside the vector units, all in "all"
  static constexpr ExtEntry scExts[] = {
      {"bmi", EXT_BMI, 0},
      {"bmi1", EXT_BMI, 0},
      {"bmi2", EXT_BMI2, 0},
      {"lzcnt", EXT_LZCNT, 0},
      {"popcnt", EXT_POPCNT, 0},
      {"movbe", EXT_MOVBE, 0},
      {"erms", EXT_ERMS, 0},
      {"fsrm", EXT_FSRM | EXT_ERMS, 0},
      {"pclmul", EXT_PCLMUL, 0},
  };
  bool sc = enableExtTable(name, scExts, countof(scExts) - (m32 ? 1 : 0));
  auto syncFeatures = [&] {
    if (m32) {
      if (ext & EXT_BMI)
        features |= FT_CTZ;
      else
        features &= ~FT_CTZ;
    }
    if (ext & (EXT_POPCNT | EXT_SSE42))
      features |= FT_POPCNT;
    else
      features &= ~FT_POPCNT;
    if (!m32 && (ext & EXT_PCLMUL))
      features |= FT_CLMUL;
    else
      features &= ~FT_CLMUL;
    if (ext & EXT_ERMS)
      features |= FT_ERMS;
    else
      features &= ~FT_ERMS;
    if (ext & EXT_FSRM)
      features |= FT_FSRM;
    else
      features &= ~FT_FSRM;
  };
  if (sc && name != "all") {
    syncFeatures();
    return true;
  }
  prefetch |= name == "all" || name == "prefetch";
  bool ok = name == "prefetch" || (m32 ? enableExt32(name) : enableExt64(name));
  syncFeatures();
  // the -O3 prefetching: SSE's prefetcht0 (x86-64's baseline), 3DNow!'s
  // prefetch and prefetchw
  if (prefetch && (!m32 || (ext & (EXT_SSE | EXT_3DNOW))))
    features |= FT_PREFETCH;
  else
    features &= ~FT_PREFETCH;
  // the vectors' spill scratch: mm6 and mm7 or the floats' xmm pair
  bool mm = ext & (EXT_MMX | EXT_3DNOW);
  for (u32 k = 0; k < countof(ri.scratch[RC_VEC]); k++)
    ri.scratch[RC_VEC][k] = mm ? MM0 + 6 + k : ri.scratch[RC_FP][k];
  return ok;
}

bool X86::enableExt64(std::string_view name) {
  struct Profile {
    const char* name;
    u32 extAdd;
    u8 bytes, regs;
    bool partial, slp, f16, permPart, isMmx;
    u64 featAdd;
  };
  static constexpr Profile profs[] = {
      {"ssse3", EXT_SSSE3, 0, 0, false, false, false, true, false, 0},
      {"sse4.1", EXT_SSSE3 | EXT_SSE41, 0, 0, false, false, false, true, false, FT_FROUND | FT_FSELECT},
      {"sse4.2", EXT_SSSE3 | EXT_SSE41 | EXT_SSE42, 0, 0, false, false, false, true, false, FT_FROUND | FT_FSELECT | FT_CRC32C},
      {"avx", EXT_SSSE3 | EXT_SSE41 | EXT_SSE42 | EXT_AVX | EXT_PCLMUL, 0, 0, false, false, false, true, false, FT_FROUND | FT_FSELECT | FT_CRC32C},
      {"avx2", EXT_AVX2 | EXT_AVX | EXT_SSE42 | EXT_SSE41 | EXT_SSSE3 | EXT_BMI | EXT_PCLMUL, 32, 16, false, false, true, true, false, FT_FMA | FT_FROUND | FT_CRC32C | FT_FSELECT},
      {"avx512", EXT_AVX512 | EXT_SSE42 | EXT_BMI | EXT_PCLMUL, 64, 32, true, true, true, false, false, FT_FMA | FT_FROUND | FT_CRC32C | FT_FSELECT},
      {"all", EXT_AVX512 | EXT_SSE42 | EXT_BMI | EXT_PCLMUL, 64, 32, true, true, true, false, false, FT_FMA | FT_FROUND | FT_CRC32C | FT_FSELECT},
      {"mmx", EXT_MMX, 8, 8, false, false, false, false, true, 0},
      {"3dnow", EXT_3DNOW, 8, 8, false, false, false, false, true, 0},
      {"3dnowext", EXT_3DNOW | EXT_3DNOWEXT, 8, 8, false, false, false, false, true, 0},
  };
  if (name == "f16c") {
    features |= FT_F16CVT;
    halfFromDouble = false;
    vec.caps[4] |= VC_HALF;
    return ext & (EXT_AVX | EXT_AVX2 | EXT_AVX512) ? true : enableExt("avx");
  }
  const Profile* p = nullptr;
  for (const Profile& e : profs)
    if (name == e.name) {
      p = &e;
      break;
    }
  if (!p)
    return false;
  if (p->f16) {
    features |= FT_F16CVT;
    halfFromDouble = false;
    vec.caps[4] |= VC_HALF;
  }
  if (p->isMmx) {
    ext = (ext & (EXT_SCALAR | EXT_PCLMUL)) | p->extAdd;
    features &= ~(FT_FROUND | FT_CRC32C | FT_FSELECT);
    vec.bytes = 8;
    vec.fpBytes = 0;
    vec.reverse = false;
    vec.regs = 8;
    vec.caps[0] = VC_ADD | VC_LOGIC | VC_USAT;
    vec.caps[1] = VC_INT | VC_MUL | VC_USAT;
    vec.caps[2] = VC_INT;
    vec.caps[3] = VC_ADD | VC_LOGIC | VC_SHL | VC_SHRL;
    vec.caps[4] = name == "mmx" ? 0 : (u32)VC_3DNOW;
    vec.caps[5] = 0;
    vec.cvtBits = name == "mmx" ? 0 : CVT_3DNOW;
    vec.perm = 0;
    vec.slp = false;
    vec.earlyUnroll = false;
    return true;
  }
  vec.perm = 16;
  vec.permPart = p->permPart;
  vec.permMem = p->permPart;
  features |= p->featAdd;
  if (!p->bytes) {
    ext = (ext & (EXT_SCALAR | EXT_PCLMUL | EXT_SSSE3 | EXT_SSE41 | EXT_SSE42 | EXT_AVX)) | p->extAdd;
    for (u32 k = 0; k < 3; k++)
      vec.caps[k] |= VC_ABS;
    vec.caps[1] |= VC_DOTB;
    if (ext & EXT_SSE41) {
      vec.caps[0] |= VC_SMIN;
      vec.caps[1] |= VC_UMIN;
      vec.caps[2] |= VC_SMIN | VC_UMIN;
    }
    vec.fpBytes = (ext & EXT_AVX) && !(ext & EXT_AVX2) ? 32 : 0;
    return true;
  }
  ext = (ext & EXT_SCALAR) | p->extAdd;
  vec.bytes = p->bytes;
  vec.fpBytes = 0;
  vec.regs = p->regs;
  vec.caps[4] = (vec.caps[4] & VC_HALF) | VC_FTOI | VC_FLOAT | VC_FSQRT | VC_FMIN | VC_LOGIC | VC_CMP | VC_LT | VC_FMA | VC_RED;
  vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_FMIN | VC_LOGIC | VC_CMP | VC_LT | VC_FMA | VC_RED;
  if (p->bytes == 64) {
    vec.partial = true;
    vec.slp = true;
    vec.caps[0] = VC_ADD | VC_LOGIC | VC_CMP | VC_LT | VC_LTU | VC_USAT | VC_ABS | VC_SMIN | VC_UMIN | VC_RED | VC_NARROW;
    vec.caps[1] = VC_INT | VC_MUL | VC_CMP | VC_WIDEN | VC_LT | VC_LTU | VC_USAT | VC_ABS | VC_SMIN | VC_UMIN | VC_RED | VC_DOTB | VC_NARROW;
    vec.caps[2] = vec.caps[3] =
        VC_INT | VC_MUL | VC_ROT | VC_CMP | VC_WIDEN | VC_LT | VC_LTU | VC_ABS | VC_SMIN | VC_UMIN | VC_RED;
    vec.caps[2] |= VC_NARROW;
  } else {
    vec.caps[1] &= ~VC_EXTRACT;
    vec.caps[3] &= ~VC_EXTRACT;
    for (u32 k = 0; k < 3; k++)
      vec.caps[k] = (vec.caps[k] & ~VC_NARROW) | VC_ABS | VC_SMIN | VC_UMIN;
    vec.caps[1] |= VC_DOTB;
    vec.caps[3] |= VC_LT;
  }
  return true;
}

MInst X86::addIndex(u32 d, u32 base, u32 index, u32 shift) {
  MInst m = mLd(LEA, d, base, 0);
  m.nu = 2;
  m.r[2] = index;
  m.base = 1;
  m.index = 2;
  m.shift = (u8)shift;
  return m;
}

bool X86::isCopy(const MInst& m, u32& d, u32& s) {
  if (m.op != P_MV && m.op != P_FMV && m.op != MOVDQA && m.op != P_XMV)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// the flags as m reads (1) or writes/clobbers (2) them, 0 neither
RIVR_NOINLINE u8 X86::flagsRW(const MInst& m) {
  if ((m.flags & MF_DBG) || m.op == OP_TABLE)
    return 0;
  if (m.op == OP_ASM)
    return 2;
  switch (m.op) {
  case P_CALL:
  case P_CALLR:
  case P_TAIL:
  case SYSCALL:
  case WINCALL:
  case INT80:
  case KORTESTQ: return 2;
  default: break;
  }
  SchedInfo s;
  schedInfo(m, s);
  u8 a = 0;
  for (u32 r : s.uses)
    if (r == RES0)
      a |= 1;
  for (u32 r : s.defs)
    if (r == RES0)
      a |= 2;
  return a;
}

// remove test r, r when an earlier ALU instruction in the block already set
// ZF/SF for r at the same width and no user needs OF/CF that arithmetic may set
void X86::optCompare(MFunc& f, const Vec<u8>& in) {
  Vec<u32> uses, defs;
  bool clob;
  for (u32 b = 0; b < f.blocks.n; b++) {
    MBlock& mb = f.blocks[b];
    u8 lo = 0;
    for (u32 s : mb.succs)
      lo |= in[s];
    Vec<u8> drop;
    drop.assign(mb.insts.n, 0);
    bool any = false;
    const MInst* cmp = nullptr;
    for (u32 k = 0; k < mb.insts.n; k++) {
      const MInst& m = mb.insts[k];
      if (m.flags & MF_DBG)
        continue;
      // Different conditions can share a compare across moves preserving both inputs.
      if (m.op == CMP || m.op == CMPI) {
        if (cmp && cmp->op == m.op && cmp->aux == m.aux && cmp->r[0] == m.r[0] &&
            (m.op == CMP ? cmp->r[1] == m.r[1] : cmp->imm == m.imm)) {
          drop[k] = 1;
          any = true;
        }
        cmp = &m;
        continue;
      }
      if (cmp && ((m.op != CMOVCC && m.op != CMOVCCM && m.op != P_MV && m.op != SETCC) ||
                  m.r[0] == cmp->r[0] || (cmp->op == CMP && m.r[0] == cmp->r[1])))
        cmp = nullptr;
      if (m.op != TEST || m.nu != 1)
        continue;
      u32 reg = m.r[0];
      bool w32 = m32 || m.aux;
      bool found = false, isLogic = false;
      for (u32 j = k; j-- > 0;) {
        const MInst& p = mb.insts[j];
        if ((p.flags & MF_DBG) || drop[j])
          continue;
        bool logic = p.op == AND || p.op == OR || p.op == XOR || p.op == ANDI || p.op == ORI || p.op == XORI ||
                     p.op == ANDM || p.op == ORM || p.op == XORM || p.op == ANDN || p.op == BLSR || p.op == BLSI;
        bool shift = (p.op == SHLI || p.op == SHRI || p.op == SARI) && (p.imm & (w32 ? 31 : 63)) != 0;
        bool arith = p.op == ADD || p.op == SUB || p.op == ADDI || p.op == SUBI || p.op == ADDM || p.op == SUBM ||
                     p.op == NEG || p.op == INC || p.op == DEC || p.op == ADC || p.op == SBB || p.op == ADCI ||
                     p.op == SBBI || shift;
        if ((logic || arith) && p.nd == 1 && p.r[0] == reg && p.aux <= 1 && (m32 || (p.aux != 0) == w32)) {
          found = true;
          isLogic = logic;
          break;
        }
        if (flagsRW(p) & 2)
          break;
        if (p.op == P_MV && p.r[0] == reg && (m32 || !p.aux || w32)) {
          reg = p.r[1];
          continue;
        }
        uses.clear();
        defs.clear();
        operands(p, uses, defs, clob);
        bool mod = clob;
        for (u32 d : defs)
          mod |= d == reg;
        if (mod)
          break;
      }
      if (!found)
        continue;
      bool ok = true, killed = false;
      for (u32 j = k + 1; j < mb.insts.n; j++) {
        const MInst& u = mb.insts[j];
        if ((u.flags & MF_DBG) || drop[j])
          continue;
        u8 a = flagsRW(u);
        if (a & 1) {
          if (u.op != JCC && u.op != CMOVCC && u.op != CMOVCCM && u.op != SETCC) {
            ok = false;
            break;
          }
          u8 cc = (u8)u.imm;
          bool sfzf = cc == CE || cc == CNE || cc == CS || cc == CNS;
          bool sgn = sfzf || cc == CL || cc == CGE || cc == CLE || cc == CG;
          if (!(isLogic ? sgn : sfzf)) {
            ok = false;
            break;
          }
        }
        if (a & 2) {
          killed = true;
          break;
        }
      }
      if (ok && !killed && lo)
        ok = false;
      if (ok) {
        drop[k] = 1;
        any = true;
      }
    }
    if (any) {
      u32 o = 0;
      for (u32 k = 0; k < mb.insts.n; k++)
        if (!drop[k])
          mb.insts[o++] = mb.insts[k];
      mb.insts.resize(o);
    }
  }
}

// whether register r was last written in b before instruction k by an
// operation other than lea (an ALU operation or a load)
bool X86::fromAlu(const MBlock& b, u32 k, u32 r) {
  Vec<u32> uses, defs;
  bool clob;
  for (u32 j = k; j-- > 0;) {
    const MInst& p = b.insts[j];
    if (p.flags & MF_DBG)
      continue;
    uses.clear();
    defs.clear();
    operands(p, uses, defs, clob);
    for (u32 x : defs)
      if (x == r)
        return p.op != LEA;
  }
  return false;
}

// lea d, [d + imm] and [d + x] are add (sub; inc and dec where the model
// takes them) where the flags are dead: never longer, and an ALU operation
// whose inputs are no addresses (AGI: i486, Pentium); on the Atom only where
// an ALU operation or a load in the block feeds it
void X86::afterAlloc(MFunc& f) {
  // flags liveness: live into a block that reads them before any write
  u32 nb = f.blocks.n;
  Vec<u8> first, in, live;
  first.resize(nb);
  in.resize(nb);
  auto liveOut = [&](u32 b) {
    u8 l = 0;
    for (u32 s : f.blocks[b].succs)
      l |= in[s];
    return l;
  };
  auto solveFlags = [&]() {
    first.fill(0);
    in.fill(0);
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts)
        if (u8 a = flagsRW(m)) {
          first[b] = (a & 1) ? 1 : 2;
          break;
        }
    for (bool changed = true; changed;) {
      changed = false;
      for (u32 b = nb; b-- > 0;) {
        u8 l = first[b] == 1 || (!first[b] && liveOut(b));
        changed |= l != in[b];
        in[b] = l;
      }
    }
  };
  solveFlags();
  optCompare(f, in);
  solveFlags();
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    live.resize(mb.insts.n);
    u8 l = liveOut(b);
    for (u32 k = mb.insts.n; k-- > 0;) {
      live[k] = l;
      u8 a = flagsRW(mb.insts[k]);
      if (a & 2)
        l = 0;
      if (a & 1)
        l = 1;
    }
    for (u32 k = 0; k < mb.insts.n; k++) {
      MInst& m = mb.insts[k];
      if (m.op != LEA || live[k] || (m.flags & (MF_FRAME | MF_INARG | MF_PCREL | MF_DATA)) || m.sym)
        continue;
      u32 d = m.r[0], base = m.r[1], x = m.index ? m.r[m.index] : 0;
      bool imm = !m.index && base == d && m.imm, reg = m.index && !m.shift && !m.imm && (base == d || x == d);
      if ((!imm && !reg) || (leaAgu && !fromAlu(mb, k, base) && !(m.index && fromAlu(mb, k, x))))
        continue;
      i64 c = m.imm;
      m.nu = 1;
      m.r[1] = d;
      m.imm = 0;
      m.base = m.index = m.shift = 0;
      if (reg) {
        m.op = ADD;
        m.nu = 2;
        m.r[2] = base == d ? x : base;
      } else if (incDec && (c == 1 || c == -1)) {
        m.op = c == 1 ? INC : DEC;
      } else if ((c < 0 && c != INT32_MIN && c != -128) || c == 128) {
        // 8-bit immediates from -128 to 127: sub of -128, add of -128
        m.op = SUBI;
        m.imm = -c;
      } else {
        m.op = ADDI;
        m.imm = c;
      }
    }
  }
  solveFlags();
  optCompare(f, in);
  // xor r32, r32 (2-3 bytes, zero-extends and breaks false dependencies) instead
  // of mov $0, r32 (5-6 bytes) when flags are dead
  solveFlags();
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    u8 l = liveOut(b);
    for (u32 k = mb.insts.n; k-- > 0;) {
      MInst& m = mb.insts[k];
      if (!l && !(m.flags & (MF_DBG | MF_DATA | MF_PCREL)) && !m.sym && m.op == MOVRI && m.imm == 0) {
        m.op = XOR;
        m.r[1] = m.r[2] = m.r[0];
        m.nu = 2;
        m.aux = 1;
        l = 0;
        continue;
      }
      u8 a = flagsRW(m);
      if (a & 2)
        l = 0;
      if (a & 1)
        l = 1;
    }
  }
}

// at entry rsp is 8 mod 16 because of the return address (esp 12 mod 16)
void X86::finalize(MFunc& f) {
  u32 W = m32 ? 4 : 8;
  if (ext & (EXT_MMX | EXT_3DNOW))
    placeEmms(f);
  // sink vzeroupper to immediately before its call so call-split vector saves
  // store the full ymm/zmm value before the upper lanes are cleared
  if (ext & (EXT_AVX | EXT_AVX2 | EXT_AVX512)) {
    bool hasVz = false;
    for (MBlock& b : f.blocks)
      for (u32 i = 0; i < b.insts.n; i++) {
        if ((b.insts[i].flags & MF_DBG) || b.insts[i].op != VZEROUPPER)
          continue;
        hasVz = true;
        u32 j = i + 1;
        while (j < b.insts.n && ((b.insts[j].flags & MF_DBG) ||
                                 (b.insts[j].op != P_CALL && b.insts[j].op != P_CALLR && b.insts[j].op != P_TAIL &&
                                  b.insts[j].op != P_RET && b.insts[j].op != OP_ASM)))
          j++;
        if (j < b.insts.n && (b.insts[j].op == P_CALL || b.insts[j].op == P_CALLR) && j > i + 1) {
          MInst vz = b.insts[i];
          for (u32 k = i; k + 1 < j; k++)
            b.insts[k] = b.insts[k + 1];
          b.insts[j - 1] = vz;
          i = j;
        }
      }
    // forward dataflow: upper bits of ymm0..15/zmm0..15 are dirty only after a
    // wide VEX/EVEX def of XMM0..XMM15; erase vzeroupper reached clean
    if (hasVz) {
      auto wideDef = [](const MInst& m) {
        if (m.op != LDF && m.op != XLD && (m.aux & (X_VEX | X_EVEX)) && !(m.aux & X_V128))
          for (u32 j = 0; j < m.nd; j++)
            if (m.r[j] >= XMM0 && m.r[j] <= XMM15)
              return true;
        return false;
      };
      auto step = [&](const MInst& m, u8& d) {
        if (m.flags & MF_DBG)
          return;
        if (m.op == VZEROUPPER || m.op == P_CALL || m.op == P_CALLR || m.op == WINCALL) {
          d = 0;
          return;
        }
        if (m.op == OP_ASM || wideDef(m))
          d = 1;
      };
      u32 nb = f.blocks.n;
      Vec<u8> dirtyIn, dirtyOut;
      dirtyIn.resize(nb);
      dirtyOut.resize(nb);
      auto runDataflow = [&]() {
        dirtyIn.fill(0);
        dirtyOut.fill(0);
        for (bool changed = true; changed;) {
          changed = false;
          for (u32 b = 0; b < nb; b++) {
            u8 d = dirtyIn[b];
            for (const MInst& m : f.blocks[b].insts)
              step(m, d);
            if (d != dirtyOut[b]) {
              dirtyOut[b] = d;
              for (u32 s : f.blocks[b].succs)
                if (d && !dirtyIn[s]) {
                  dirtyIn[s] = 1;
                  changed = true;
                }
            }
          }
        }
      };
      runDataflow();
      // hoist vzeroupper out of clean call loops onto dirty incoming preheaders
      if (hasBackEdge(f)) {
        Vec<Vec<u32>> preds, loops;
        Vec<i32> idom;
        blockPreds(f, preds);
        blockDominators(f, idom);
        naturalLoops(idom, preds, loops);
        Vec<u8> inLoop;
        Vec<u16> seenMask;
        inLoop.resize(nb);
        seenMask.resize(nb);
        Vec<u32> pre, work;
        bool hoisted = false;
        for (const Vec<u32>& L : loops) {
          u32 h = L[0];
          if (!dirtyIn[h])
            continue;
          inLoop.fill(0);
          bool hasWide = false, loopHasVz = false;
          for (u32 b : L) {
            inLoop[b] = 1;
            for (const MInst& m : f.blocks[b].insts) {
              if (m.flags & MF_DBG)
                continue;
              if (m.op == OP_ASM || wideDef(m))
                hasWide = true;
              if (m.op == VZEROUPPER)
                loopHasVz = true;
            }
          }
          if (hasWide || !loopHasVz)
            continue;
          pre.clear();
          bool ok = true;
          for (u32 p : preds[h]) {
            if (inLoop[p] || !dirtyOut[p])
              continue;
            if (f.blocks[p].succs.n != 1) {
              ok = false;
              break;
            }
            pre.push(p);
          }
          if (!ok || !pre.n)
            continue;
          // ensure no pre-header upper bits of XMM0..15 are read before being cleared or overwritten
          seenMask.fill(0);
          work.clear();
          seenMask[h] = 0xffffu;
          work.push(h);
          while (work.n && ok) {
            u32 u = work.back();
            work.pop();
            u16 mask = seenMask[u];
            for (const MInst& m : f.blocks[u].insts) {
              if (m.flags & MF_DBG)
                continue;
              if (m.op == OP_ASM) {
                ok = false;
                break;
              }
              if (m.op != VPBROADCAST && (m.aux & (X_VEX | X_EVEX)) && !(m.aux & X_V128))
                for (u32 j = m.nd; j < m.nd + m.nu; j++)
                  if (m.r[j] >= XMM0 && m.r[j] <= XMM15 && (mask >> (m.r[j] - XMM0) & 1)) {
                    ok = false;
                    break;
                  }
              if (!ok)
                break;
              if (m.op == VZEROUPPER || m.op == P_CALL || m.op == P_CALLR || m.op == WINCALL) {
                mask = 0;
                break;
              }
              if (wideDef(m))
                for (u32 j = 0; j < m.nd; j++)
                  if (m.r[j] >= XMM0 && m.r[j] <= XMM15)
                    mask &= (u16) ~(1u << (m.r[j] - XMM0));
            }
            if (ok && mask)
              for (u32 s : f.blocks[u].succs) {
                u16 nm = (u16)(seenMask[s] | mask);
                if (nm != seenMask[s]) {
                  seenMask[s] = nm;
                  work.push(s);
                }
              }
          }
          if (!ok)
            continue;
          for (u32 p : pre) {
            MBlock& pb = f.blocks[p];
            u32 ins = pb.insts.n;
            while (ins > 0 && ((pb.insts[ins - 1].flags & MF_DBG) || pb.insts[ins - 1].op == P_J ||
                               pb.insts[ins - 1].op == JCC))
              ins--;
            MInst vz{};
            vz.op = VZEROUPPER;
            pb.insts.push(vz);
            for (u32 k = pb.insts.n - 1; k > ins; k--)
              pb.insts[k] = pb.insts[k - 1];
            pb.insts[ins] = vz;
            dirtyOut[p] = 0;
            hoisted = true;
          }
        }
        if (hoisted)
          runDataflow();
      }
      for (u32 b = 0; b < nb; b++) {
        u8 d = dirtyIn[b];
        MBlock& blk = f.blocks[b];
        u32 w = 0;
        for (u32 i = 0; i < blk.insts.n; i++) {
          const MInst& m = blk.insts[i];
          if (!(m.flags & MF_DBG) && m.op == VZEROUPPER && !d)
            continue;
          step(m, d);
          if (w != i)
            blk.insts[w] = blk.insts[i];
          w++;
        }
        blk.insts.resize(w);
      }
    }
  }
  if (m32)
    stackify(f);
  if (m32 || pe) {
    // the scratch registers and system call arguments are callee saved too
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
          if (r < 8 || !m32)
            f.usedRegs.set(r);
        for (u32 r : defs)
          if (r < 8 || !m32)
            f.usedRegs.set(r);
      }
  }
  // break partial XMM register write false dependencies with xorps/vxorps
  bool vexAll = ext & (EXT_AVX | EXT_AVX2 | EXT_AVX512);
  for (MBlock& b : f.blocks) {
    bool any = false;
    auto needsZero = [&](const MInst& m) {
      if (m.flags & MF_DBG)
        return false;
      if (m.op == CVTSI2F || m.op == CVTSI2FM || m.op == CVTF2FM || m.op == FSQRTM)
        return m.r[0] >= XMM0 && m.r[0] <= XMM15;
      if (!vexAll && (m.op == CVTF2F || m.op == FSQRT || m.op == ROUNDS))
        return m.r[0] != m.r[1] && m.r[0] >= XMM0 && m.r[0] <= XMM15;
      return false;
    };
    for (const MInst& m : b.insts)
      any |= needsZero(m);
    if (!any)
      continue;
    Vec<MInst> out;
    out.reserve(b.insts.n + 4);
    for (const MInst& m : b.insts) {
      if (needsZero(m)) {
        MInst& z = pushP(out, FZERO);
        z.nd = 1;
        z.r[0] = m.r[0];
        z.line = m.line;
        z.file = m.file;
        z.site = m.site;
      }
      out.push(m);
    }
    b.insts = std::move(out);
  }
  i64 off = alignUp(f.outArgs, W);
  u32 maxSlotAlign = W;
  for (MSlot& s : f.slots) {
    off = alignUp(off, s.align);
    s.offset = off;
    off += s.size;
    if (s.align > maxSlotAlign)
      maxSlotAlign = s.align;
  }
  off = alignUp(off, W);
  Vec<Pair<u32, i64>> saved;
  for (u32 r = 0; r < 16; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      saved.push(makePair(r, off));
      off += W;
    }
  // Microsoft x64: the callee's xmm registers, 16 bytes each
  Vec<Pair<u32, i64>> savedX;
  for (u32 r = XMM0; !m32 && r < XMM0 + 16; r++)
    if (ri.calleeSaved.has(r) && f.usedRegs.has(r)) {
      off = alignUp(off, 16);
      savedX.push(makePair(r, off));
      off += 16;
    }
  i64 F = m32 ? ((f.hasCalls || maxSlotAlign > W) ? (i64)alignUp(off + W, 16) - W : off)
              : ((off || f.hasCalls) ? (i64)alignUp(off + W, 16) - W : 0);
  if (F > INT32_MAX - 0x1000)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  Vec<u8> need;
  if (F) {
    RegSet regs;
    regs.set(RSP);
    for (auto& s : saved)
      regs.set(s.first);
    for (auto& s : savedX)
      regs.set(s.first);
    frameNeed(f, *this, regs, need);
  }

  patchFrame(f, F, MF_HERE | MF_DBG | MF_DATA | MF_PCREL);
  if (!F)
    return;
  // the CFA is rsp + W at entry, above the return address
  Vec<MInst> pro, epi;
  // Windows grows a stack through its guard page: a frame that could pass
  // it first writes to each of its pages downwards (as the system's __chkstk)
  auto probe = [&](i64 n) {
    if (!pe || n + 2 * W <= (i64)pageSize)
      return;
    if (n > 4 * (i64)pageSize && n <= INT32_MAX - 0x1000) {
      MInst& p = pushP(pro, WINPROBE);
      p.imm = n;
      return;
    }
    for (i64 d = (i64)pageSize; d < n + (i64)pageSize; d += (i64)pageSize)
      pushSt(pro, m32 ? ST32 : ST64, RSP, RSP, -(d < n ? d : n));
  };
  if (m32) {
    i64 local = F - (i64)saved.n * W;
    i64 cfa = W;
    for (auto& s : saved) {
      MInst& p = pushP(pro, PUSH);
      p.nu = 1;
      p.r[0] = s.first;
      cfa += W;
      p.cfi = CFI_DEF | CFI_SAVE;
      p.creg = dwarfReg(s.first);
      p.coff = cfa;
    }
    probe(local);
    if (local) {
      markCfiDef(push2i(pro, SUBI, RSP, local), F + W);
      markCfiDef(push2i(epi, ADDI, RSP, local), W + (i64)saved.n * W);
    }
    for (u32 k = saved.n; k-- > 0;) {
      MInst& p = pushP(epi, POP);
      p.nd = 1;
      p.r[0] = saved[k].first;
      p.cfi = CFI_RESTORE | CFI_DEF;
      p.creg = dwarfReg(saved[k].first);
      p.coff = W + (i64)k * W;
    }
    insertFrame(f, pro, epi, P_RET, P_TAIL, need);
    return;
  }
  probe(F);
  markCfiDef(push2i(pro, SUBI, RSP, F), F + W);
  for (auto& s : saved)
    markCfiSave(pushSt(pro, ST64, RSP, s.first, s.second), dwarfReg(s.first), s.second - F - W);
  u32 xaux = vexAll ? X_VEX | X_V128 : 0u;
  for (auto& s : savedX) {
    MInst& m = pushSt(pro, MOVDQU_ST, RSP, s.first, s.second);
    m.aux = xaux;
    markCfiSave(m, dwarfReg(s.first), s.second - F - W);
  }
  for (auto& s : savedX) {
    MInst& m = pushLd(epi, MOVDQU_LD, s.first, RSP, s.second);
    m.aux = xaux;
    markCfiRestore(m, dwarfReg(s.first));
  }
  for (auto& s : saved)
    markCfiRestore(pushLd(epi, LD64, s.first, RSP, s.second), dwarfReg(s.first));
  markCfiDef(push2i(epi, ADDI, RSP, F), W);
  insertFrame(f, pro, epi, P_RET, P_TAIL, need);
}

// DWARF numbers rax rdx rcx rbx rsi rdi rbp rsp r8..r15, then rip 16, xmm0.. 17..
u32 X86::dwarfReg(u32 r) {
  static const u8 gp[] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};
  // i386: eax ecx edx ebx esp ebp esi edi, st0.. 11.., xmm0.. 21.., mm0.. 29..
  if (m32)
    return r >= FP0 ? 11 + r - FP0 : r >= MM0 ? 29 + r - MM0
                                 : r >= XMM0  ? 21 + r - XMM0
                                              : r;
  return r >= ZMM16 ? 67 + r - ZMM16 : r >= XMM0 ? 17 + r - XMM0
                                                 : gp[r];
}

namespace {
struct X64Emitter : Emitter {
  // with AVX, scalar SSE in VEX form: legacy SSE after 256 or 512-bit code
  // merges the dirty upper halves (3.4x the time of a daxpy loop on Zen 5)
  bool vexAll;
  // i386: no REX, absolute addresses (position independent: from the PC
  // base); ps: SSE without SSE2's packed doubles
  bool m32, ps, macos, krnl;
  const MInst* cur = nullptr;
  X64Emitter(MFunc& fn, Obj& ob, bool v, bool i386 = false, bool p = false, bool m = false, bool k = false)
      : Emitter(fn, ob), vexAll(v), m32(i386), ps(p), macos(m), krnl(k) {}

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return m.op == JCC; }
  void invert(MInst& m) override { m.imm ^= 1; }
  u8 relax(const MInst& m, i64 d) override { return fits8(d - 2) ? 0 : 1; }
  u32 funcAlign() override { return 16; }
  u32 codeAlign() override { return 1; }
  // a short loop in one 64-byte line: LINPACK's daxpy loop took twice
  // the time where its 36 bytes crossed one (Zen 5)
  u32 loopAlign() override { return 16; }
  u32 loopPad() override { return 15; }
  u32 loopLine() override { return 64; }
  // the SDM's recommended multi-byte nops
  void nops(u32 bytes) override {
    // 0F 1F needs the P6 family (SDM, NOP): on i386 lea of %esi with a zero
    // displacement (2: mov %esi,%esi), one instruction of up to 7 bytes
    if (m32) {
      static const u8 lea[NOP32_MAX][NOP32_MAX] = {{0x90}, {0x89, 0xF6}, {0x8D, 0x76, 0x00}, {0x8D, 0x74, 0x26, 0x00}, {0x90, 0x8D, 0x74, 0x26, 0x00}, {0x8D, 0xB6, 0x00, 0x00, 0x00, 0x00}, {0x8D, 0xB4, 0x26, 0x00, 0x00, 0x00, 0x00}};
      while (bytes) {
        u32 n = bytes < NOP32_MAX ? bytes : NOP32_MAX;
        for (u32 k = 0; k < n; k++)
          b8(lea[n - 1][k]);
        bytes -= n;
      }
      return;
    }
    static const u8 seq[NOP_MAX][NOP_MAX] = {
        {0x90}, {0x66, 0x90}, {0x0F, 0x1F, 0x00}, {0x0F, 0x1F, 0x40, 0x00}, {0x0F, 0x1F, 0x44, 0x00, 0x00}, {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00}, {0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00}, {0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00}, {0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00}};
    while (bytes) {
      u32 n = bytes < NOP_MAX ? bytes : NOP_MAX;
      for (u32 k = 0; k < n; k++)
        b8(seq[n - 1][k]);
      bytes -= n;
    }
  }
  u8 padByte() override { return 0xCC; }
  void tableAbs(u32 off) override {
    reloc(REL_ABS32, RS_FUNC, f.index, off);
    b32(0);
  }

  // byte operands of regs 4-7 need a REX prefix to mean spl/bpl/sil/dil
  RIVR_NOINLINE void rex(bool w, u32 reg, u32 base, bool byteRegs = false, u32 index = 0) {
    if (m32)
      return;
    u8 r = 0x40 | (w ? 8 : 0) | ((reg >> 3) & 1) << 2 | ((index >> 3) & 1) << 1 | ((base >> 3) & 1);
    if (r != 0x40 || (byteRegs && ((reg >= 4 && reg < 8) || (base >= 4 && base < 8))))
      b8(r);
  }
  void modrr(u32 reg, u32 rm) { b8(0xC0 | (reg & 7) << 3 | (rm & 7)); }
  // a vector instruction: legacy (prefix, REX, 0F [38]) or 3-byte VEX.256
  // with vvvv; map 1 is 0F, 2 is 0F38; MMX takes no prefix
  // register numbers in EVEX: zmm16 and up, xmm, general
  static u32 zi(u32 r) { return r >= ZMM16 ? 16 + r - ZMM16 : r >= XMM0 ? r - XMM0
                                                                        : r; }
  static constexpr u16 vxB(u8 pp, u8 map, u8 opc) {
    u32 p = pp == 0x66 ? 1u : pp == 0xF3 ? 2u
                          : pp == 0xF2   ? 3u
                                         : 0u;
    return (u16)(opc | p << 8 | (u32)map << 10);
  }
  RIVR_NOINLINE void vxAm(u32 aux, u16 pmo, u32 reg, u32 vvvv, u32 rmr, bool mem, i64 disp = 0) {
    static const u8 ppTab[] = {0, 0x66, 0xF3, 0xF2};
    u32 ppc = (pmo >> 8) & 3, map = (pmo >> 10) & 3;
    u8 opc = (u8)pmo;
    // with AVX, legacy SSE forms as VEX.128 (vvvv: the two-address destination)
    if (vexAll && !(aux & (X_VEX | X_EVEX | X_MMX)))
      aux |= X_VEX | X_V128;
    u32 x = xreg != NONE ? xreg : 0;
    if (aux & X_EVEX) {
      u32 r = zi(reg), v = zi(vvvv), b = mem ? rmr : zi(rmr), xx = mem ? x : b >> 1;
      bool masked = aux & X_MASK, kmasked = aux & X_KMASK;
      u16 op = cur->op;
      bool zero = masked && op != MOVDQU_ST && op != VPMOVT && op != VCVTPS2PH;
      u32 aaa = kmasked ? 2u + ((aux >> X_KREG) & 3u) : masked ? 1u
                                                               : 0u;
      b8(0x62);
      b8((~r >> 3 & 1) << 7 | (~xx >> 3 & 1) << 6 | (~b >> 3 & 1) << 5 | (~r >> 4 & 1) << 4 | map);
      b8((aux & X_W ? 1u : 0u) << 7 | (~v & 15) << 3 | 1u << 2 | ppc);
      u32 ll = aux & X_V128 ? 0u : aux & X_V256 ? 1u
                                                : 2u;
      b8((zero ? 1u : 0u) << 7 | ll << 5 | (~v >> 4 & 1) << 3 | aaa);
      b8(opc);
      if (mem) {
        dispN = evexN == 64 && ll < 2 ? (16u << ll) : evexN;
        modmem(r, rmr, disp);
        dispN = 1;
      } else
        modrr(r, b);
      return;
    }
    if (aux & X_VEX) {
      // the 2-byte form: map 0F, no W, X or B
      if (map == 1 && !(aux & X_W) && !(x & 8) && !(rmr & 8)) {
        b8(0xC5);
        b8((~reg >> 3 & 1) << 7 | (~vvvv & 15) << 3 | (aux & X_V128 ? 0u : 1u) << 2 | ppc);
        b8(opc);
        if (mem)
          modmem(reg, rmr, disp);
        else
          modrr(reg, rmr);
        return;
      }
      b8(0xC4);
      b8((~reg >> 3 & 1) << 7 | (~x >> 3 & 1) << 6 | (~rmr >> 3 & 1) << 5 | map);
      b8((aux & X_W ? 1u : 0u) << 7 | (~vvvv & 15) << 3 | (aux & X_V128 ? 0u : 1u) << 2 | ppc);
    } else {
      u32 pp = ppTab[ppc];
      if (pp && !(aux & X_MMX))
        b8(pp);
      rex(aux & X_W, reg, rmr, false, x);
      b8(0x0F);
      if (map == 2)
        b8(0x38);
      else if (map == 3)
        b8(0x3A);
    }
    b8(opc);
    if (mem)
      modmem(reg, rmr, disp);
    else
      modrr(reg, rmr);
  }
  RIVR_NOINLINE void vxAr(u32 aux, u16 pmo, u32 reg, u32 vvvv, u32 rmr) {
    vxAm(aux, pmo, reg, vvvv, rmr, false);
  }
  RIVR_NOINLINE void vxr(u16 pmo, u32 reg, u32 vvvv, u32 rmr) {
    vxAm(cur->aux, pmo, reg, vvvv, rmr, false);
  }
  RIVR_NOINLINE void vxm(u16 pmo, u32 reg, u32 vvvv, u32 rmr, bool mem, i64 disp = 0) {
    vxAm(cur->aux, pmo, reg, vvvv, rmr, mem, disp);
  }

  // the index of the memory operand being encoded, NONE without
  static const u32 NONE = ~0u;
  u32 xreg = NONE, xshift = 0;
  // EVEX scales an 8-bit displacement by the vector size (disp8 * N), or
  // by evexN for narrower memory operands
  u32 dispN = 1, evexN = 64;
  // MF_DATA: the global dataSym plus disp, RIP relative (i386: absolute);
  // tail immediate bytes follow the displacement
  bool data = false;
  u32 dataSym = 0, tail = 0;
  // i386 position-independent code: MF_PCREL operands and addresses are
  // [base + S - anchor], the anchor the return address of the function's
  // PC base call; offsets from the function start, the instruction's here
  // and its start in buf
  bool pcrel = false;
  u8 pcKind = RS_DATA;
  i64 anchor = 0, instHere = 0, instBuf = 0;
  u32 thunk = 0;
  RIVR_NOINLINE void modmem(u32 reg, u32 base, i64 disp) {
    if (pcrel) {
      if (xreg != NONE) {
        b8(2 << 6 | (reg & 7) << 3 | 4);
        b8(xshift << 6 | (xreg & 7) << 3 | (base & 7));
      } else {
        b8(2 << 6 | (reg & 7) << 3 | (base & 7));
        if ((base & 7) == 4)
          b8(0x24);
      }
      reloc(REL_PC32, pcKind, dataSym, disp + instHere + ((i64)buf->n - instBuf) - anchor);
      b32(0);
      return;
    }
    if (data && m32 && xreg != NONE) {
      b8((reg & 7) << 3 | 4);
      b8(xshift << 6 | (xreg & 7) << 3 | 5);
      reloc(REL_ABS32, RS_DATA, dataSym, disp);
      b32(0);
      return;
    }
    if (data && m32) {
      b8((reg & 7) << 3 | 5);
      reloc(REL_ABS32, RS_DATA, dataSym, disp);
      b32(0);
      return;
    }
    if (data) {
      b8((reg & 7) << 3 | 5);
      reloc(REL_PC32, RS_DATA, dataSym, disp - 4 - (i64)tail);
      b32(0);
      return;
    }
    u32 mod = (disp == 0 && (base & 7) != 5) ? 0 : disp % dispN == 0 && fits8(disp / dispN) ? 1
                                                                                            : 2;
    if (mod == 1)
      disp /= dispN;
    if (xreg != NONE) {
      // SIB: base + index << scale, rsp cannot be an index
      if ((xreg & 15) == 4)
        fatal("internal: rsp as index");
      b8(mod << 6 | (reg & 7) << 3 | 4);
      b8(xshift << 6 | (xreg & 7) << 3 | (base & 7));
    } else {
      b8(mod << 6 | (reg & 7) << 3 | (base & 7));
      if ((base & 7) == 4)
        b8(0x24);
    }
    if (mod == 1)
      b8((u32)disp);
    else if (mod == 2)
      b32((u32)disp);
  }
  RIVR_NOINLINE void emitOp(u32 op) {
    if (op >> 16)
      b8(op >> 16);
    if (op >> 8)
      b8(op >> 8);
    b8(op);
  }
  // [prefix] [rex] opcode bytes modrm
  RIVR_NOINLINE void rr(u32 pre, bool w, u32 op, u32 reg, u32 rm, bool byteRegs = false) {
    if (pre)
      b8(pre);
    rex(w, reg, rm, byteRegs);
    emitOp(op);
    modrr(reg, rm);
  }
  RIVR_NOINLINE void rm(u32 pre, bool w, u32 op, u32 reg, u32 base, i64 disp, bool byteRegs = false) {
    if (pre)
      b8(pre);
    rex(w, reg, base, byteRegs, xreg != NONE ? xreg : 0);
    emitOp(op);
    modmem(reg, base, disp);
  }
  static u32 sse(const MInst& m) { return m.aux & 1 ? 0xF2 : 0xF3; }
  // a scalar SSE instruction 0F opc: legacy, or VEX.128 with vvvv (0 none)
  RIVR_NOINLINE void sxm(u32 pp, u8 opc, u32 reg, u32 vvvv, u32 rmr, bool w, bool mem, i64 disp = 0) {
    if (vexAll)
      vxAm(X_VEX | X_V128 | (w ? (u32)X_W : 0u), vxB((u8)pp, 1, opc), reg, vvvv, rmr, mem, disp);
    else if (mem)
      rm(pp, w, 0x0F00u | opc, reg, rmr, disp);
    else
      rr(pp, w, 0x0F00u | opc, reg, rmr);
  }
  RIVR_NOINLINE void sxr(u16 ppo, u32 reg, u32 vvvv, u32 rmr, bool w = false) {
    sxm(ppo >> 8, (u8)ppo, reg, vvvv, rmr, w, false);
  }
  // a VEX.LZ instruction on general registers: pp 0, 66, F3, F2 as 0-3, map 2
  // (0F38) or 3 (0F3A), W1 for 64 bits (none in 32-bit mode), vvvv 0 for none
  RIVR_NOINLINE void vexg(u32 pp, u32 map, bool w, u8 opc, u32 reg, u32 vvvv, u32 rm) {
    b8(0xC4);
    b8((~reg >> 3 & 1) << 7 | 1u << 6 | (~rm >> 3 & 1) << 5 | map);
    b8((w && !m32 ? 1u : 0u) << 7 | (~vvvv & 15) << 3 | pp);
    b8(opc);
    modrr(reg, rm);
  }
  RIVR_NOINLINE void aluImm(u32 ext, u32 r, i64 imm, bool w = true) {
    rex(w, 0, r);
    if (fits8(imm)) {
      b8(0x83);
      modrr(ext, r);
      b8((u32)imm);
    } else {
      b8(0x81);
      modrr(ext, r);
      b32((u32)imm);
    }
  }
  RIVR_NOINLINE void movImm(u32 r, i64 v) {
    if (v >= 0 && v <= 0xffffffffll) {
      rex(false, 0, r);
      b8(0xB8 + (r & 7));
      b32((u32)v);
    } else if (fits32(v)) {
      rex(true, 0, r);
      b8(0xC7);
      modrr(0, r);
      b32((u32)v);
    } else {
      rex(true, 0, r);
      b8(0xB8 + (r & 7));
      b64((u64)v);
    }
  }

  // i386: esp as before the call m. imm: the argument bytes its callee popped,
  // reserved again; -1 and Windows imports: esp from ebx, its copy
  RIVR_NOINLINE void callEnd(const MInst& m) {
    if (m.op == WINCALL || m.imm < 0) {
      b8(0x89);
      b8(0xDC);  // mov esp, ebx
    } else if (m.imm) {
      b8(fits8(m.imm) ? 0x83 : 0x81);
      b8(0xEC);  // sub esp, imm
      if (fits8(m.imm))
        b8((u32)m.imm);
      else
        b32((u32)m.imm);
    }
  }
  // i386 encodings that differ from x86-64's (absolute addresses, byte
  // registers only in eax-ebx, x87); false for the shared ones
  RIVR_NOINLINE bool enc32(const MInst& m, u32 r0, u32 r1, u32 mb, u32 mv, u8 st, i64 here) {
    switch (m.op) {
    // a byte operand in ebp, esi or edi goes through al, exchanged with eax
    case ST8:
    case CMPMR:
    case ADDMR:
    case SUBMR:
    case ANDMR:
    case ORMR:
    case XORMR: {
      if ((m.op != ST8 && m.msize != 1) || mv < 4)
        return false;
      MInst e = m;
      for (u32 j = 0; j < (u32)m.nd + m.nu; j++)
        e.r[j] = m.r[j] == RAX ? mv : m.r[j] == mv ? (u32)RAX
                                                   : m.r[j];
      b8(0x90 + mv);
      encode(e, st, here + 1);
      b8(0x90 + mv);
      return true;
    }
    case SETCC:
      if (r0 < 4)
        return false;
      b8(0x90 + r0);
      b8(0x0F);
      b8(0x90 + (u32)m.imm);
      b8(0xC0);
      b8(0x90 + r0);
      return true;
    case ADDI:
      if (m.aux != 2 || r0 < 4)
        return false;
      b8(0x90 + r0);
      b8(0x80);
      modrr(0, RAX);
      b8((u32)m.imm);
      b8(0x90 + r0);
      return true;
    case ADD: {
      if (m.aux != 2 || (r0 < 4 && m.r[2] < 4))
        return false;
      u32 r2 = m.r[2];
      u32 t0 = r0 < 4 ? r0 : (r2 == RAX ? (u32)RDX : (u32)RAX);
      u32 t2 = r2 == r0 ? t0 : r2 < 4 ? r2
                                      : (t0 == RAX ? (u32)RDX : (u32)RAX);
      if (r0 >= 4)
        rr(0, false, 0x87, t0, r0);
      if (r2 >= 4 && r2 != r0)
        rr(0, false, 0x87, t2, r2);
      rr(0, false, 0x02, t0, t2);
      if (r2 >= 4 && r2 != r0)
        rr(0, false, 0x87, t2, r2);
      if (r0 >= 4)
        rr(0, false, 0x87, t0, r0);
      return true;
    }
    case MOVZX8R:
      if (r1 < 4)
        return false;
      if (r0 != r1)
        rr(0, false, 0x8B, r0, r1);
      b8(0x81);
      modrr(4, r0);
      b32(0xFF);
      return true;
    case MOVSX8R:
      if (r1 < 4)
        return false;
      if (r0 != r1)
        rr(0, false, 0x8B, r0, r1);
      rr(0, false, 0xC1, 4, r0);
      b8(24);
      rr(0, false, 0xC1, 7, r0);
      b8(24);
      return true;
    case LD32S: rm(0, false, 0x8B, r0, r1, m.imm); return true;
    case MOVSXDR: rr(0, false, 0x8B, r0, r1); return true;
    case CQO: b8(0x99); return true;
    case MOVRI:
      b8(0xB8 + r0);
      b32((u32)m.imm);
      return true;
    // position independent: lea r, [PC base + S - anchor]
    case LEAB:
    case P_LA:
    case P_LAF:
      if (m.nu) {
        if (m.op == LEAB) {
          b8(0x8D);
          b8(0x80 | r0 << 3 | r1);
          b32((u32)(dest(m) - anchor));
          return true;
        }
        pcrel = true;
        pcKind = m.op == P_LAF ? RS_FUNC : RS_DATA;
        rm(0, false, 0x8D, r0, r1, 0);
        return true;
      }
      b8(0xB8 + r0);
      if (m.op == LEAB)
        reloc(REL_ABS32, RS_FUNC, f.index, boff[m.sym]);
      else
        reloc(REL_ABS32, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym, 0);
      b32(0);
      return true;
    case PCBASE:
      b8(0xE8);
      reloc(REL_CALL32, RS_FUNC, thunk, -4);
      b32(0);
      anchor = here + 5;
      return true;
    case P_RET:
      if (!m.imm)
        return false;
      b8(0xC2);
      b16((u32)m.imm);
      return true;
    case INT80:
      b8(0xCD);
      b8(0x80);
      return true;
    case WINCALL:  // call [its address word]
      b8(0xFF);
      b8(0x15);
      X86::importArgs(o, m.sym, (i32)m.imm);
      reloc(REL_ABS32, RS_IMPORT, m.sym, 0);
      b32(0);
      callEnd(m);
      return true;
    case WINPROBE: {
      u32 n = (u32)m.imm;
      b8(0x50);  // push eax (i386 passes arg0 in eax; also probes [esp - 4])
      b8(0xB8);
      b32((u32)-4096);  // mov eax, -4096
      b8(0x89);
      b8(0x24);
      b8(0x04);  // mov [esp + eax], esp
      b8(0x2D);
      b32(4096);  // sub eax, 4096
      b8(0x3D);
      b32((u32) - (i32)(n - 4));  // cmp eax, -(n - 4)
      b8(0x7F);
      b8((u8)(i8)-15);  // jg -15
      b8(0x89);
      b8(0xA4);
      b8(0x24);
      b32((u32) - (i32)(n - 4));  // mov [esp - (n - 4)], esp
      b8(0x58);                   // pop eax
      return true;
    }
    case XSTK:
      if (m.aux > 0xff) {
        b8(m.aux >> 8);
        b8((m.aux & 0xff) + (u32)m.imm);
      } else
        b8(m.aux);
      return true;
    case XMEM: rm(0, false, (u8)m.aux, m.aux >> 8, mb, m.imm); return true;
    case XLDCW:
    case XSTCW: rm(0, false, 0xD9, m.op == XLDCW ? 5 : 7, mb, m.imm); return true;
    case FNSTSW:
      b8(0xDF);
      b8(0xE0);
      return true;
    // SSE without SSE2: the ps forms of moves, bit operations and the splat
    case MOVDQU_LD:
    case MOVDQU_ST:
    case MOVDQA:
    case VZERO:
    case PXOR:
    case PAND:
    case POR:
    case PANDN:
    case PSHUFD:
      if (!ps || (m.aux & X_MMX))
        return false;
      switch (m.op) {
      case MOVDQU_LD: rm(0, false, ((u32)(0x0F) << 8 | (u8)((u8)(m.aux & X_ALIGN ? 0x28 : 0x10))), r0, r1, m.imm); break;
      case MOVDQU_ST: rm(0, false, ((u32)(0x0F) << 8 | (u8)((u8)(m.aux & X_ALIGN ? 0x29 : 0x11))), r1, r0, m.imm); break;
      case MOVDQA: rr(0, false, 0x0F28, r0, r1); break;
      case VZERO: rr(0, false, 0x0F57, r0, r0); break;
      case PSHUFD:
        if (r0 != r1)
          rr(0, false, 0x0F28, r0, r1);
        rr(0, false, 0x0FC6, r0, r0);
        b8((u32)m.imm);
        break;
      default:
        rr(0, false, ((u32)(0x0F) << 8 | (u8)((u8)(m.op == PXOR ? 0x57 : m.op == PAND ? 0x54
                                                                     : m.op == POR    ? 0x56
                                                                                      : 0x55))),
           r0, m.r[2]);
        break;
      }
      return true;
    // test ah, imm8 / and ah, imm8 / cmp ah, imm8
    case AHOP:
      b8(m.aux ? 0x80 : 0xF6);
      b8(m.aux == 0 ? 0xC4 : m.aux == 1 ? 0xE4
                                        : 0xFC);
      b8((u32)m.imm);
      return true;
    default: return false;
    }
  }

  void encode(const MInst& m, u8 st, i64 here) override {
    u32 r0 = m.r[0], r1 = m.r[1], r2 = m.r[2];
    xreg = m.index ? m.r[m.index] : NONE;
    xshift = m.shift;
    data = m.flags & MF_DATA;
    pcrel = m.flags & MF_PCREL;
    pcKind = RS_DATA;
    instHere = here;
    instBuf = buf->n;
    dataSym = m.sym;
    tail = 0;
    // a store to a global keeps its value in r[0]
    if (data && ((m.op >= ST8 && m.op <= ST64) || m.op == STF || m.op == MOVQ_ST || m.op == MOVBE_ST)) {
      r1 = r0;
      r0 = 0;
    }
    if (((m.op >= ADD && m.op <= XORI) || (m.op >= NEG && m.op <= SHRDI) ||
         (((m.op >= FADD && m.op <= FMAX && m.op != FZERO) || m.op == CMPS) && !vexAll) ||
         (((m.op >= PADDB && m.op <= PSRLQ) || (m.op >= PMINSB && m.op <= PMAXUD) ||
           (m.op >= BLENDVPS && m.op <= PBLENDVB)) &&
          !(m.aux & (X_VEX | X_EVEX))) ||
         m.op == CMOVCC || m.op == CMOVCCM || (m.op == SETCC && m.nu) || m.op == PCLMULQDQ || m.op == VPTERNLOG || (m.op >= ADDM && m.op <= IMULM) || ((m.op >= FADDM && m.op <= FMAXM) && !vexAll) ||
         (m.op >= BTS && m.op <= BTCI)) &&
        r0 != r1)
      fatal("internal: two-address operands differ");
    // memory operands: the base after the registers, none for RIP relative
    // globals; as the stores: base and value
    u32 mb = data ? 0 : m.r[m.op <= CMOVCCM ? 2 : m.op <= CVTTF2SIM ? 1
                                                                    : 0],
        mv = m.r[data ? 0 : 1];
    if (m32 && enc32(m, r0, r1, mb, mv, st, here))
      return;
    cur = &m;
    // fmt high 4 bits: 1=rr2(op,r0/r2), 2=rrext(op,ext,r0), 3=rrext+i8,
    // 4=rr1(pfx,w,op,r0,r1,byte), 5=rm(0,w,op,r0,r1/mb,imm), 6=st, 7=aluImm,
    // 8=sx, 9=vx, 10=3DNow!, 11=vshift, 12=fixed 1-2B; low 4 bits: flags/ext
    static constexpr EncTable16<OP_COUNT> encTab = {
        // 1: rr(0, !aux, op, r0, r2) [fl: 1=swap r2/r0, 2=+i8, 4=r0/r0]
        {SUB, 0x2B, 1 << 4},
        {AND, 0x23, 1 << 4},
        {XOR, 0x33, 1 << 4},
        {IMUL, 0x0FAF, 1 << 4},
        {SBB, 0x1B, 1 << 4},
        {ADC, 0x13, 1 << 4},
        {BTS, 0x0FAB, (1 << 4) | 1},
        {BTR, 0x0FB3, (1 << 4) | 1},
        {BTC, 0x0FBB, (1 << 4) | 1},
        {SHRDI, 0x0FAC, (1 << 4) | 3},
        {SBBR, 0x1B, (1 << 4) | 4},
        // 2: rr(0, fl&8 ? true : !aux, op, fl&7, r0)
        {NEG, 0xF7, (2 << 4) | 3},
        {NOT, 0xF7, (2 << 4) | 2},
        {IDIV, 0xF7, (2 << 4) | 7},
        {DIV, 0xF7, (2 << 4) | 6},
        {MULW, 0xF7, (2 << 4) | 8 | 4},
        {IMULW, 0xF7, (2 << 4) | 8 | 5},
        {SHL, 0xD3, (2 << 4) | 4},
        {SHR, 0xD3, (2 << 4) | 5},
        {SAR, 0xD3, (2 << 4) | 7},
        {ROL, 0xD3, (2 << 4) | 0},
        {ROR, 0xD3, (2 << 4) | 1},
        // 3: rr(0, !aux, op, fl&7, r0); b8(imm)
        {SHLI, 0xC1, (3 << 4) | 4},
        {SHRI, 0xC1, (3 << 4) | 5},
        {SARI, 0xC1, (3 << 4) | 7},
        {ROLI, 0xC1, (3 << 4) | 0},
        {RORI, 0xC1, (3 << 4) | 1},
        {BTI, 0x0FBA, (3 << 4) | 4},
        {BTSI, 0x0FBA, (3 << 4) | 5},
        {BTRI, 0x0FBA, (3 << 4) | 6},
        {BTCI, 0x0FBA, (3 << 4) | 7},
        // 4: rr(fl&8?0xF3:0, w, op, r0, r1, fl&4)
        {CMP, 0x3B, (4 << 4) | 2},
        {MOVZX8R, 0x0FB6, (4 << 4) | 4},
        {MOVSX8R, 0x0FBE, (4 << 4) | 1},
        {MOVSX16R, 0x0FBF, (4 << 4) | 1},
        {MOVSXDR, 0x63, (4 << 4) | 1},
        {MOVZX16R, 0x0FB7, 4 << 4},
        {MOV32R, 0x8B, 4 << 4},
        {BSF, 0x0FBC, (4 << 4) | 2},
        {BSR, 0x0FBD, (4 << 4) | 2},
        {P_MV, 0x8B, (4 << 4) | 2},
        {LZCNT, 0x0FBD, (4 << 4) | 8 | 2},
        {TZCNT, 0x0FBC, (4 << 4) | 8 | 2},
        {POPCNT, 0x0FB8, (4 << 4) | 8 | 2},
        // 5: rm(0, w, op, r0, fl&4 ? mb : r1, imm)
        {LD8U, 0x0FB6, 5 << 4},
        {LD8S, 0x0FBE, (5 << 4) | 1},
        {LD16U, 0x0FB7, 5 << 4},
        {LD16S, 0x0FBF, (5 << 4) | 1},
        {LD32U, 0x8B, 5 << 4},
        {LD32S, 0x63, (5 << 4) | 1},
        {LD64, 0x8B, (5 << 4) | 1},
        {LEA, 0x8D, (5 << 4) | 2},
        {ADDM, 0x03, (5 << 4) | 4 | 2},
        {SUBM, 0x2B, (5 << 4) | 4 | 2},
        {ANDM, 0x23, (5 << 4) | 4 | 2},
        {ORM, 0x0B, (5 << 4) | 4 | 2},
        {XORM, 0x33, (5 << 4) | 4 | 2},
        {IMULM, 0x0FAF, (5 << 4) | 4 | 2},
        {CMPM, 0x3B, (5 << 4) | 4 | 2},
        // 6: rm(fl&8?0x66:0, fl&1, op, r1, r0, imm, fl&4)
        {ST8, 0x88, (6 << 4) | 4},
        {ST16, 0x89, (6 << 4) | 8},
        {ST32, 0x89, 6 << 4},
        {ST64, 0x89, (6 << 4) | 1},
        // 7: aluImm(fl&7, r0, imm, !aux) [fl&8: fits32 check]
        {SUBI, 0, (7 << 4) | 8 | 5},
        {ANDI, 0, (7 << 4) | 8 | 4},
        {ORI, 0, (7 << 4) | 8 | 1},
        {XORI, 0, (7 << 4) | 8 | 6},
        {ADCI, 0, (7 << 4) | 2},
        {SBBI, 0, (7 << 4) | 3},
        {CMPI, 0, (7 << 4) | 7},
        // 8: sx scalar ops [fl: 0=rr2, 1=rm_mb, 2=logic, 3=un, 4=un_mb, 5=ucomi, 6=ucomim,
        // 7=si2f, 8=si2fm, 9=f2si, 10=f2sim, 11=stf, 12=movqst, 13=fzero, 14=fmv, 15=cmps]
        {FADD, 0x58, 8 << 4},
        {FSUB, 0x5C, 8 << 4},
        {FMUL, 0x59, 8 << 4},
        {FDIV, 0x5E, 8 << 4},
        {FMIN, 0x5D, 8 << 4},
        {FMAX, 0x5F, 8 << 4},
        {FADDM, 0x58, (8 << 4) | 1},
        {FSUBM, 0x5C, (8 << 4) | 1},
        {FMULM, 0x59, (8 << 4) | 1},
        {FDIVM, 0x5E, (8 << 4) | 1},
        {FMINM, 0x5D, (8 << 4) | 1},
        {FMAXM, 0x5F, (8 << 4) | 1},
        {FAND, 0x54, (8 << 4) | 2},
        {FANDN, 0x55, (8 << 4) | 2},
        {FOR, 0x56, (8 << 4) | 2},
        {FXOR, 0x57, (8 << 4) | 2},
        {FSQRT, 0x51, (8 << 4) | 3},
        {CVTF2F, 0x5A, (8 << 4) | 3},
        {FSQRTM, 0x51, (8 << 4) | 4},
        {CVTF2FM, 0x5A, (8 << 4) | 4},
        {UCOMI, 0x2E, (8 << 4) | 5},
        {UCOMIM, 0x2E, (8 << 4) | 6},
        {CVTSI2F, 0x2A, (8 << 4) | 7},
        {CVTSI2FM, 0x2A, (8 << 4) | 8},
        {CVTTF2SI, 0x2C, (8 << 4) | 9},
        {CVTTF2SIM, 0x2C, (8 << 4) | 10},
        {STF, 0x11, (8 << 4) | 11},
        {MOVQ_ST, 0xD6, (8 << 4) | 12},
        {FZERO, 0x57, (8 << 4) | 13},
        {P_FMV, 0x28, (8 << 4) | 14},
        {CMPS, 0xC2, (8 << 4) | 15},
        // 9: vx(m, pp, map, opc, r0, un?0:r1, un?r1:r2, mem, imm) [fl: 1=un, 2=mayMem, 4=i8, 8=forceMem]
        {PADDB, vxB(0x66, 1, 0xFC), (9 << 4) | 2},
        {PADDW, vxB(0x66, 1, 0xFD), (9 << 4) | 2},
        {PADDD, vxB(0x66, 1, 0xFE), (9 << 4) | 2},
        {PADDQ, vxB(0x66, 1, 0xD4), (9 << 4) | 2},
        {PADDUSB, vxB(0x66, 1, 0xDC), (9 << 4) | 2},
        {PADDUSW, vxB(0x66, 1, 0xDD), (9 << 4) | 2},
        {PMINUB, vxB(0x66, 1, 0xDA), (9 << 4) | 2},
        {PMAXUB, vxB(0x66, 1, 0xDE), (9 << 4) | 2},
        {PMINSW, vxB(0x66, 1, 0xEA), (9 << 4) | 2},
        {PMAXSW, vxB(0x66, 1, 0xEE), (9 << 4) | 2},
        {PSUBB, vxB(0x66, 1, 0xF8), (9 << 4) | 2},
        {PSUBW, vxB(0x66, 1, 0xF9), (9 << 4) | 2},
        {PSUBD, vxB(0x66, 1, 0xFA), (9 << 4) | 2},
        {PSUBQ, vxB(0x66, 1, 0xFB), (9 << 4) | 2},
        {PMULLW, vxB(0x66, 1, 0xD5), (9 << 4) | 2},
        {PCMPEQD, vxB(0x66, 1, 0x76), (9 << 4) | 2},
        {ADDPS, vxB(0, 1, 0x58), (9 << 4) | 2},
        {SUBPS, vxB(0, 1, 0x5C), (9 << 4) | 2},
        {MULPS, vxB(0, 1, 0x59), (9 << 4) | 2},
        {DIVPS, vxB(0, 1, 0x5E), (9 << 4) | 2},
        {MINPS, vxB(0, 1, 0x5D), (9 << 4) | 2},
        {MAXPS, vxB(0, 1, 0x5F), (9 << 4) | 2},
        {ADDPD, vxB(0x66, 1, 0x58), (9 << 4) | 2},
        {SUBPD, vxB(0x66, 1, 0x5C), (9 << 4) | 2},
        {MULPD, vxB(0x66, 1, 0x59), (9 << 4) | 2},
        {DIVPD, vxB(0x66, 1, 0x5E), (9 << 4) | 2},
        {MINPD, vxB(0x66, 1, 0x5D), (9 << 4) | 2},
        {MAXPD, vxB(0x66, 1, 0x5F), (9 << 4) | 2},
        {PUNPCKLBW, vxB(0x66, 1, 0x60), (9 << 4) | 2},
        {PUNPCKLWD, vxB(0x66, 1, 0x61), (9 << 4) | 2},
        {PUNPCKLQDQ, vxB(0x66, 1, 0x6C), (9 << 4) | 2},
        {PUNPCKLDQ, vxB(0x66, 1, 0x62), (9 << 4) | 2},
        {PUNPCKHBW, vxB(0x66, 1, 0x68), (9 << 4) | 2},
        {PABSB, vxB(0x66, 2, 0x1C), (9 << 4) | 1},
        {PABSW, vxB(0x66, 2, 0x1D), (9 << 4) | 1},
        {PABSD, vxB(0x66, 2, 0x1E), (9 << 4) | 1},
        {PABSQ, vxB(0x66, 2, 0x1F), (9 << 4) | 1},
        {PMINSB, vxB(0x66, 2, 0x38), (9 << 4) | 2},
        {PMINSD, vxB(0x66, 2, 0x39), (9 << 4) | 2},
        {PMINUW, vxB(0x66, 2, 0x3A), (9 << 4) | 2},
        {PMINUD, vxB(0x66, 2, 0x3B), (9 << 4) | 2},
        {PMAXSB, vxB(0x66, 2, 0x3C), (9 << 4) | 2},
        {PMAXSD, vxB(0x66, 2, 0x3D), (9 << 4) | 2},
        {PMAXUW, vxB(0x66, 2, 0x3E), (9 << 4) | 2},
        {PMAXUD, vxB(0x66, 2, 0x3F), (9 << 4) | 2},
        {PSHUFBM, vxB(0x66, 2, 0x00), (9 << 4) | 8},
        {MOVDQA, vxB(0x66, 1, 0x6F), (9 << 4) | 1},
        {PSHUFD, vxB(0x66, 1, 0x70), (9 << 4) | 5},
        {MOVQ_XG, vxB(0x66, 1, 0x6E), (9 << 4) | 1},
        {PMULLD, vxB(0x66, 2, 0x40), 9 << 4},
        {PCMPEQB, vxB(0x66, 1, 0x74), 9 << 4},
        {PCMPEQW, vxB(0x66, 1, 0x75), 9 << 4},
        {PSHUFB, vxB(0x66, 2, 0x00), 9 << 4},
        {PCMPEQQ, vxB(0x66, 2, 0x29), 9 << 4},
        {PTEST, vxB(0x66, 2, 0x17), (9 << 4) | 1},
        {PACKSSDW, vxB(0x66, 1, 0x6B), 9 << 4},
        {PACKSSWB, vxB(0x66, 1, 0x63), 9 << 4},
        {PACKUSWB, vxB(0x66, 1, 0x67), 9 << 4},
        {PCMPGTD, vxB(0x66, 1, 0x66), 9 << 4},
        {PCMPGTB, vxB(0x66, 1, 0x64), 9 << 4},
        {PCMPGTW, vxB(0x66, 1, 0x65), 9 << 4},
        {PACKUSDW, vxB(0x66, 2, 0x2B), 9 << 4},
        {PCMPGTQ, vxB(0x66, 2, 0x37), 9 << 4},
        {PMULUDQ, vxB(0x66, 1, 0xF4), 9 << 4},
        {PMADDWD, vxB(0x66, 1, 0xF5), (9 << 4) | 2},
        {PMADDUBSW, vxB(0x66, 2, 0x04), (9 << 4) | 2},
        {PHADDW, vxB(0x66, 2, 0x01), 9 << 4},
        {PSADBW, vxB(0x66, 1, 0xF6), 9 << 4},
        {CVTTPS2DQ, vxB(0xF3, 1, 0x5B), (9 << 4) | 1},
        {SQRTPS, vxB(0, 1, 0x51), (9 << 4) | 1},
        {SQRTPD, vxB(0x66, 1, 0x51), (9 << 4) | 1},
        {SHUFPS, vxB(0, 1, 0xC6), (9 << 4) | 4},
        {VSHUFF32X4, vxB(0x66, 3, 0x23), (9 << 4) | 4},
        {VSHUFI32X4, vxB(0x66, 3, 0x43), (9 << 4) | 4},
        {PEXTRW, vxB(0x66, 1, 0xC5), (9 << 4) | 5},
        {CMPPS, vxB(0, 1, 0xC2), (9 << 4) | 4},
        {CMPPD, vxB(0x66, 1, 0xC2), (9 << 4) | 4},
        {PCLMULQDQ, vxB(0x66, 3, 0x44), (9 << 4) | 4},
        // 10: 3DNow! [fl: 1=r1, 2=mayMem]
        {PFADD, 0x9E, (10 << 4) | 2},
        {PFSUB, 0x9A, (10 << 4) | 2},
        {PFMUL, 0xB4, (10 << 4) | 2},
        {PFMIN, 0x94, (10 << 4) | 2},
        {PFMAX, 0xA4, (10 << 4) | 2},
        {PFCMPEQ, 0xB0, (10 << 4) | 2},
        {PFCMPGE, 0x90, (10 << 4) | 2},
        {PFCMPGT, 0xA0, (10 << 4) | 2},
        {PFACC, 0xAE, (10 << 4) | 2},
        {PI2FD, 0x0D, (10 << 4) | 1},
        {PF2ID, 0x1D, (10 << 4) | 1},
        {PFRCP, 0x96, (10 << 4) | 1},
        {PFRSQRT, 0x97, (10 << 4) | 1},
        {PSWAPD, 0xBB, (10 << 4) | 1},
        {PFRCPIT1, 0xA6, 10 << 4},
        {PFRSQIT1, 0xA7, 10 << 4},
        {PFRCPIT2, 0xB6, 10 << 4},
        // 11: packed shift imm [fl: ext]
        {PSLLW, 0x71, (11 << 4) | 6},
        {PSRLW, 0x71, (11 << 4) | 2},
        {PSRAW, 0x71, (11 << 4) | 4},
        {PSLLD, 0x72, (11 << 4) | 6},
        {PSRLD, 0x72, (11 << 4) | 2},
        {PSRAD, 0x72, (11 << 4) | 4},
        {PSLLQ, 0x73, (11 << 4) | 6},
        {PSRLQ, 0x73, (11 << 4) | 2},
        // 12: fixed 1- or 2-byte opcodes
        {EMMS, 0x0F77, 12 << 4},
        {FEMMS, 0x0F0E, 12 << 4},
        {REPMOVSB, 0xF3A4, 12 << 4},
        {REPSTOSB, 0xF3AA, 12 << 4},
        {P_RET, 0xC3, 12 << 4},
        // 13: BMI1/BMI2 vexg(pp=op>>8&3, map=op>>10, !aux, op&0xff, ...) [fl: 0=r0/r1/r2, 1=r0/r2/r1, 2=r0/0/r1+i8, 8|e=e/r0/r1]
        {ANDN, (2 << 10) | 0xF2, 13 << 4},
        {BLSR, (2 << 10) | 0xF3, (13 << 4) | 8 | 1},
        {BLSMSK, (2 << 10) | 0xF3, (13 << 4) | 8 | 2},
        {BLSI, (2 << 10) | 0xF3, (13 << 4) | 8 | 3},
        {BZHI, (2 << 10) | 0xF5, (13 << 4) | 1},
        {SHLX, (2 << 10) | (1 << 8) | 0xF7, (13 << 4) | 1},
        {SARX, (2 << 10) | (2 << 8) | 0xF7, (13 << 4) | 1},
        {SHRX, (2 << 10) | (3 << 8) | 0xF7, (13 << 4) | 1},
        {RORX, (3 << 10) | (3 << 8) | 0xF0, (13 << 4) | 2},
        // 14: EVEX vpmov narrowing (W0, r1->r0)
        {VPMOVWB, vxB(0xF3, 2, 0x30), 14 << 4},
        {VPMOVDW, vxB(0xF3, 2, 0x33), 14 << 4},
        {VPMOVQD, vxB(0xF3, 2, 0x35), 14 << 4},
    };
    if (m.op < OP_COUNT) {
      if (u8 ef = encTab.fmt[m.op]) {
        u32 op = encTab.base[m.op], fl = ef & 15;
        bool w = (fl & 2) ? !m.aux : (fl & 1) != 0;
        switch (ef >> 4) {
        case 1:
          rr(0, !m.aux, op, (fl & 1) ? r2 : r0, (fl & 4) ? r0 : (fl & 1) ? r0
                                                                         : r2);
          if (fl & 2)
            b8((u32)m.imm);
          break;
        case 2: rr(0, (fl & 8) ? true : !m.aux, op, fl & 7, r0); break;
        case 3:
          rr(0, !m.aux, op, fl & 7, r0);
          b8((u32)m.imm);
          break;
        case 4: rr((fl & 8) ? 0xF3 : 0, w, op, r0, r1, (fl & 4) != 0); break;
        case 5: rm(0, w, op, r0, (fl & 4) ? mb : r1, m.imm); break;
        case 6: rm((fl & 8) ? 0x66 : 0, (fl & 1) != 0, op, r1, r0, m.imm, (fl & 4) != 0); break;
        case 7:
          if ((fl & 8) && !fits32(m.imm))
            fatal("internal: immediate out of range");
          aluImm(fl & 7, r0, m.imm, !m.aux);
          break;
        case 8: {
          u32 pfx = fl == 2 ? (ps ? 0u : 0x66u) : fl == 5 || fl == 6 ? (m.aux & 1 ? 0x66u : 0u)
                                              : fl == 12             ? 0x66u
                                              : fl == 13 || fl == 14 ? 0u
                                                                     : sse(m);
          bool mem = fl == 1 || fl == 4 || fl == 6 || fl == 8 || fl == 10 || fl == 11 || fl == 12;
          bool sw = fl == 7 || fl == 8 ? !(m.aux & 2) : (fl == 9 || fl == 10);
          u32 reg = fl == 11 || fl == 12 ? r1 : r0;
          u32 v = fl == 4 || fl == 7 || fl == 8 || fl == 13 ? r0 : (fl <= 3 || fl == 15) ? r1
                                                                                         : 0;
          u32 rmr = fl == 11 || fl == 12 || fl == 13 ? r0 : mem                          ? mb
                                                        : fl == 0 || fl == 2 || fl == 15 ? r2
                                                                                         : r1;
          sxm(pfx, (u8)op, reg, v, rmr, sw, mem, mem ? m.imm : 0);
          if (fl == 15)
            b8((u32)m.imm);
          break;
        }
        case 9: {
          bool un = fl & 1, mem = (fl & 8) || ((fl & 2) && (m.aux & X_MEM));
          vxm((u16)op, r0, un ? 0 : r1, un ? r1 : r2, mem, m.imm);
          if (fl & 4)
            b8((u8)m.imm);
          break;
        }
        case 10:
          vxm(vxB(0, 1, 0x0F), r0, 0, (fl & 1) ? r1 : r2, (fl & 2) && (m.aux & X_MEM), m.imm);
          b8((u8)op);
          break;
        case 11:
          vxr(vxB(0x66, 1, (u8)op), fl & 7, r0, m.aux & (X_VEX | X_EVEX) ? r1 : r0);
          b8((u32)m.imm);
          break;
        case 12:
          if (op >> 8)
            b8(op >> 8);
          b8(op & 0xff);
          break;
        case 13:
          vexg(op >> 8 & 3, op >> 10, !m.aux, (u8)op, (fl & 8) ? (fl & 7) : r0,
               (fl & 8) ? r0 : fl == 0 ? r1
                           : fl == 1   ? r2
                                       : 0,
               fl == 0 ? r2 : r1);
          if (fl == 2)
            b8((u32)m.imm);
          break;
        case 14: vxAr(m.aux & ~(u32)X_W, (u16)op, r1, 0, r0); break;
        }
        return;
      }
    }
    switch (m.op) {
    case CMOVCCM: rm(0, !(m.aux & 1), ((u32)(0x0F) << 8 | (u8)((u8)(0x40 + (m.aux >> 1)))), r0, mb, m.imm); break;
    // 8-bit forms one below, 16-bit ones after 66
    case CMPMR:
    case ADDMR:
    case SUBMR:
    case ANDMR:
    case ORMR:
    case XORMR: {
      u8 o = m.op == CMPMR ? 0x39 : (u8)rmwRow(rmwForms, countof(rmwForms), m.op).enc;
      rm(m.msize == 2 ? 0x66 : 0, m.msize == 8, (u8)(m.msize == 1 ? o - 1 : o), mv, mb, m.imm, m.msize == 1);
      break;
    }
    // the immediate sign extended from 8 bits where it fits
    case CMPMI:
    case ADDMI:
    case SUBMI:
    case ANDMI:
    case ORMI:
    case XORMI: {
      u32 e = m.op == CMPMI ? 7 : rmwRow(rmwForms, countof(rmwForms), m.op).encImm, sz = m.msize;
      i64 v = sz == 1 ? (i8)m.aux : sz == 2 ? (i16)m.aux
                                            : (i32)m.aux;
      tail = sz == 1 || fits8(v) ? 1 : sz == 2 ? 2
                                               : 4;
      rm(sz == 2 ? 0x66 : 0, sz == 8, (u8)(sz == 1 ? 0x80 : tail == 1 ? 0x83
                                                                      : 0x81),
         e, mb, m.imm);
      if (tail == 1)
        b8((u32)v);
      else if (tail == 2)
        b16((u32)v);
      else
        b32((u32)v);
      break;
    }
    case ADD: rr(m.aux == 3 ? 0x66 : 0, !m.aux, (u8)(m.aux == 2 ? 0x02 : 0x03), r0, r2, m.aux == 2); break;
    case OR: rr(m.aux == 3 ? 0x66 : 0, !m.aux, (u8)(m.aux == 2 ? 0x0A : 0x0B), r0, r2, m.aux == 2); break;
    case ADDI:
      if (m.aux == 2) {
        rr(0, false, 0x80, 0, r0, true);
        b8((u32)m.imm);
        break;
      }
      if (m.aux == 3) {
        if (fits8(m.imm)) {
          rr(0x66, false, 0x83, 0, r0);
          b8((u32)m.imm);
        } else {
          rr(0x66, false, 0x81, 0, r0);
          b16((u32)m.imm);
        }
        break;
      }
      if (!fits32(m.imm))
        fatal("internal: immediate out of range");
      aluImm(0, r0, m.imm, !m.aux);
      break;
    case INC:
    case DEC:
      if (m32)
        b8((u8)((m.op == INC ? 0x40 : 0x48) + r0));
      else
        rr(0, !m.aux, 0xFF, m.op == DEC, r0);
      break;
    // 0F A3 /r
    case BT: rr(0, !m.aux, 0x0FA3, r1, r0); break;
    case IMUL3:
      rex(!m.aux, r0, r1);
      if (fits8(m.imm)) {
        b8(0x6B);
        modrr(r0, r1);
        b8((u32)m.imm);
      } else {
        b8(0x69);
        modrr(r0, r1);
        b32((u32)m.imm);
      }
      break;
    case BSWAP:
      rex(!m.aux, 0, r0);
      b8(0x0F);
      b8(0xC8 + (r0 & 7));
      break;
    case TEST: rr(0, !m.aux, 0x85, m.nu > 1 ? r1 : r0, r0); break;
    // test r, imm: a byte immediate on byte registers, imm32 zero extended
    case TESTI:
      if (m.imm >= 0 && m.imm < 256 && (!m32 || r0 < 4)) {
        rr(0, false, 0xF6, 0, r0, true);
        b8((u32)m.imm);
      } else {
        rr(0, !m.aux && m.imm < 0, 0xF7, 0, r0);
        b32((u32)m.imm);
      }
      break;
    case SETCC: rr(0, false, ((u32)(0x0F) << 8 | (u8)((u8)(0x90 + m.imm))), 0, r0, true); break;
    case CQO:
      if (!m.aux)
        b8(0x48);
      b8(0x99);
      break;
    case MOVRI: movImm(r0, m.imm); break;
    case STI8:
    case STI16:
    case STI32:
    case STI64: {
      static const u8 sz[] = {1, 2, 4, 4};
      u32 k = m.op - STI8;
      tail = sz[k];
      rm(k == 1 ? 0x66 : 0, k == 3, k == 0 ? 0xC6 : 0xC7, 0, r0, m.imm);
      if (k == 0)
        b8(m.aux);
      else if (k == 1)
        b16(m.aux);
      else
        b32(m.aux);
      break;
    }
    case PREFETCH: rm(0, false, ((u32)(0x0F) << 8 | (u8)((u8)(m.aux & 8 ? 0x0D : 0x18))), m.aux & 7, r0, m.imm); break;
    case MOVBE_LD: rm(m.msize == 2 ? 0x66 : 0, m.msize == 8, 0x0F38F0, r0, r1, m.imm); break;
    case MOVBE_ST: rm(m.msize == 2 ? 0x66 : 0, m.msize == 8, 0x0F38F1, r1, r0, m.imm); break;
    case REPMOVSW:
      b8(0xF3);
      if (!m32)
        b8(0x48);
      b8(0xA5);
      break;
    case REPSTOSW:
      b8(0xF3);
      if (!m32)
        b8(0x48);
      b8(0xAB);
      break;
    case LEAB:
      rex(true, r0, 0);
      b8(0x8D);
      b8((r0 & 7) << 3 | 5);
      b32((u32)(dest(m) - (here + 7)));
      break;
    case JMPR:
      rex(false, 0, r0);
      b8(0xFF);
      modrr(4, r0);
      break;
    case JMPT:
      b8(0xFF);
      b8(0x24);
      b8(0x80 | (r0 & 7) << 3 | 5);
      reloc(REL_ABS32, RS_FUNC, f.index, boff[m.sym]);
      b32(0);
      break;
    case JCC: {
      i64 d = dest(m) - here;
      if (st == 0) {
        b8(0x70 + (u32)m.imm);
        b8((u32)(d - 2));
      } else {
        b8(0x0F);
        b8(0x80 + (u32)m.imm);
        b32((u32)(d - 6));
      }
      break;
    }
    case P_J: {
      i64 d = dest(m) - here;
      if (st == 0) {
        b8(0xEB);
        b8((u32)(d - 2));
      } else {
        b8(0xE9);
        b32((u32)(d - 5));
      }
      break;
    }
    // 66 0F 3A 0B (sd) / 0A (ss) ib, VEX.LIG with the source in vvvv
    case ROUNDS:
      vxAr(vexAll ? (u32)(X_VEX | X_V128) : 0u, vxB(0x66, 3, m.aux & 1 ? 0x0B : 0x0A), r0, r1, r1);
      b8((u32)m.imm);
      break;
    // VEX.LIG.66.0F38 B9 (vfmsub231 BB, vfnmadd231 BD, vfnmsub231 BF; 213: A9..AF),
    // W1 for doubles; packed B8..BE / A8..AE in a vector unit's VEX.256 or EVEX.512
    case VFMADD: {
      static const u8 form[] = {0, 4, 2, 6};
      bool packed = m.aux & (X_VEX | X_EVEX), mem = m.aux & X_MEM;
      u32 aux = packed ? m.aux : (X_VEX | X_V128 | (m.aux & (X_W | X_MEM)));
      u8 base = m.aux & X_FMA213 ? (packed ? 0xA8 : 0xA9) : (packed ? 0xB8 : 0xB9);
      vxAm(aux, vxB(0x66, 2, (u8)(base + form[m.aux >> X_FMA & 3])), r0, r2, m.r[3], mem, m.imm);
      break;
    }
    case MOVQ_FX:
      if (m.aux & X_EVEX)
        vxr(vxB(0x66, 1, 0x6E), r0, 0, r1);
      else
        sxr(0x666E, r0, 0, r1, true);
      break;
    case MOVQ_XF:
      if (m.aux & X_EVEX)
        vxr(vxB(0x66, 1, 0x7E), r1, 0, r0);
      else
        sxr(0x667E, r1, 0, r0, !m.imm);
      break;  // imm 1: movd
    case LDF:
      if (m.aux & X_FLT)
        vxAm(0, vxB(m.aux & 1 ? 0xF3 : 0x66, 1, m.aux & 1 ? 0x7E : 0x6E), r0, 0, r1, true, m.imm);
      else
        sxm(sse(m), 0x10, r0, 0, r1, false, true, m.imm);
      break;
    case PAND:
    case PANDN:
    case POR:
    case PXOR: {
      bool fp = (m.aux & X_FLT) && (m.aux & X_VEX);
      u8 op = m.op == PAND ? (fp ? 0x54 : 0xDB) : m.op == PANDN ? (fp ? 0x55 : 0xDF)
                                              : m.op == POR     ? (fp ? 0x56 : 0xEB)
                                                                : (fp ? 0x57 : 0xEF);
      vxm(vxB(fp ? 0 : 0x66, 1, op), r0, r1, r2, m.aux & X_MEM, m.imm);
      break;
    }
    // EVEX vmovdqu8/16 (F2), 32/64 (F3), W for 16 and 64; float vectors in FP domain
    case MOVDQU_LD:
    case MOVDQU_ST: {
      u32 lg = m.aux >> X_LANE & 3;
      u32 aux = m.aux & X_EVEX ? (m.aux & ~X_W) | (lg & 1) : m.aux;
      bool ld = m.op == MOVDQU_LD;
      if ((m.aux & X_FLT) && !(m.aux & X_MMX)) {
        u8 pp = lg == 3 ? 0x66 : 0;
        u8 op = (u8)((m.aux & X_ALIGN ? 0x28 : 0x10) + !ld);
        vxAm(aux, vxB(pp, 1, op), ld ? r0 : r1, 0, ld ? r1 : r0, true, m.imm);
        break;
      }
      u8 pp = m.aux & X_MMX ? 0 : m.aux & X_ALIGN         ? 0x66
                              : m.aux & X_EVEX && lg <= 1 ? 0xF2
                                                          : 0xF3;
      vxAm(aux, vxB(pp, 1, ld ? 0x6F : 0x7F), ld ? r0 : r1, 0, ld ? r1 : r0, true, m.imm);
      break;
    }
    case VZERO:
      vxr((m.aux & X_FLT) && (m.aux & X_VEX) ? vxB(0, 1, 0x57) : vxB(0x66, 1, 0xEF), r0, r0, r0);
      break;
    // EVEX compares write masks: all ones by vpternlogd 0xff instead
    case VONES:
      if (m.aux & X_EVEX) {
        vxr(vxB(0x66, 3, 0x25), r0, r0, r0);
        b8(0xFF);
      } else if ((m.aux & X_FLT) && (m.aux & X_VEX)) {
        vxr(vxB(0, 1, 0xC2), r0, r0, r0);
        b8(0x0F);
      } else
        vxr(vxB(0x66, 1, 0x76), r0, r0, r0);
      break;
    case VPBROADCAST: {
      u8 op = m.imm == 1 ? 0x78 : m.imm == 2 ? 0x79
                              : m.imm == 4   ? 0x58
                              : m.imm == 8   ? 0x59
                              : m.imm == 16  ? 0x18
                                             : 0x19;
      vxr(vxB(0x66, 2, op), r0, 0, r1);
      break;
    }
    case VZEROUPPER:
      b8(0xC5);
      b8(0xF8);
      b8(0x77);
      break;
    case VPROLI:
      vxr(vxB(0x66, 1, 0x72), 1, r0, r1);
      b8((u32)m.imm);
      break;
    case PMOVMSKB:
      if ((m.aux & X_FLT) && (m.aux & X_VEX))
        vxr(vxB((m.aux >> X_LANE & 3) == 3 ? 0x66 : 0, 1, 0x50), r0, 0, r1);
      else
        vxr(vxB(0x66, 1, 0xD7), r0, 0, r1);
      break;
    // W0 forms; EVEX scales disp8 by the memory operand, a half, quarter
    // or eighth of the 64 bytes (pmovzx/pmovsx 3x/2x, vpmov F3 3x)
    case PMOVX:
    case VPMOVT: {
      static const u8 n[] = {32, 16, 8, 32, 16, 32};
      u32 aux = m.aux & ~(u32)X_W;
      evexN = n[m.msize & 7];
      if (m.op == PMOVX)
        vxAm(aux, vxB(0x66, 2, m.msize), r0, 0, r1, true, m.imm);
      else
        vxAm(aux, vxB(0xF3, 2, m.msize), r1, 0, r0, true, m.imm);
      evexN = 64;
      break;
    }
    case VPERMQ:
      vxAr(m.aux | X_W, vxB(0x66, 3, 0x00), r0, 0, r1);
      b8((u32)m.imm);
      break;
    case PMOVXR:
      vxAr(m.aux & ~(u32)X_W, vxB(0x66, 2, m.msize), r0, 0, r1);
      break;
    case VPERM2I128:
      vxr(vxB(0x66, 3, (m.aux & X_FLT) ? 0x06 : 0x46), r0, r1, r2);
      b8((u32)m.imm);
      break;
    case VEXTRACTI128:
      vxAr(m.aux & ~(u32)X_W, vxB(0x66, 3, (m.aux & X_FLT) ? 0x19 : 0x39), r1, 0, r0);
      b8(m.imm ? (u32)m.imm : 1u);
      break;
    case VEXTRACTI64X4:
      vxAr(m.aux | X_W, vxB(0x66, 3, 0x3B), r1, 0, r0);
      b8((u32)m.imm);
      break;
    // SDM vol. 2: VEX.256.66.0F38.W0 5A, VEX.256.66.0F3A.W0 38 and 39 /r ib;
    // EVEX.512 the same opcodes (Tuple4: disp8 by 16)
    case VBCASTI128:
    case VINSERTI128:
    case VEXTRACTM: {
      u32 blk = m.aux >> X_BLK & 3;
      evexN = 16;
      if (m.op == VBCASTI128)
        vxm(vxB(0x66, 2, 0x5A), r0, 0, r1, true, m.imm);
      else {
        tail = 1;
        if (m.op == VINSERTI128)
          vxm(vxB(0x66, 3, (m.aux & X_FLT) ? 0x18 : 0x38), r0, r1, r2, true, m.imm);
        else
          vxm(vxB(0x66, 3, (m.aux & X_FLT) ? 0x19 : 0x39), r1, 0, r0, true, m.imm);
      }
      evexN = 64;
      if (m.op != VBCASTI128)
        b8(blk);
      break;
    }
    // F16C (SDM vol. 2: VEX.66.0F38.W0 13 /r, VEX.66.0F3A.W0 1D /r ib), the
    // halves in a memory operand of half the vector; imm8 4: MXCSR.RC
    case VCVTPH2PS:
    case VCVTPS2PH: {
      bool ld = m.op == VCVTPH2PS;
      evexN = 32;
      if (ld)
        vxm(vxB(0x66, 2, 0x13), r0, 0, r1, m.msize, m.imm);
      else
        vxm(vxB(0x66, 3, 0x1D), r1, 0, r0, m.msize != 0, m.imm);
      evexN = 64;
      if (!ld)
        b8(4);
      break;
    }
    case VPINSRW:
      tail = 1;
      vxm(vxB(0x66, 1, 0xC4), r0, r1, r2, true, m.imm);
      b8(0);
      break;
    case VPEXTRW:
      tail = 1;
      vxm(vxB(0x66, 3, 0x15), r1, 0, r0, true, m.imm);
      b8(0);
      break;
    case KCMPF: {
      u32 kr = 2u + ((m.aux >> X_KREG) & 3u);
      vxAr(X_EVEX | (m.aux & X_W), vxB(m.aux & X_W ? 0x66 : 0, 1, 0xC2), kr, r0, r1);
      b8((u8)m.imm);
      break;
    }
    // k2..k5 (2 + (aux >> X_KREG & 3)) in the reg or r/m field
    case KCMPEQ:
    case KCMPGT:
    case KCMPLT:
    case KCMPUGT:
    case KCMPULT:
    case VPMOVM2:
    case VPMOVB2M:
    case VPTESTMB: {
      bool mem = m.aux & X_MEM;
      u32 lg = mem ? (m.aux >> X_LANE & 3) : (u32)m.imm;
      u32 kr = 2u + ((m.aux >> X_KREG) & 3u);
      u32 aux = X_EVEX;
      if (m.op == KCMPLT || m.op == KCMPULT || m.op == KCMPUGT) {
        if (lg & 1)
          aux |= X_W;
        if (mem)
          tail = 1;
        u8 op = m.op == KCMPLT ? (lg <= 1 ? 0x3F : 0x1F) : (lg <= 1 ? 0x3E : 0x1E);
        vxAm(aux, vxB(0x66, 3, op), kr, r0, r1, mem, m.imm);
        b8(m.op == KCMPUGT ? 6 : 1);
      } else if (m.op == KCMPEQ || m.op == KCMPGT) {
        bool gt = m.op == KCMPGT;
        if (lg == 3)
          aux |= X_W;
        vxAm(aux, vxB(0x66, lg == 3 ? 2 : 1, lg == 3 ? (gt ? 0x37 : 0x29) : (u8)((gt ? 0x64 : 0x74) + lg)), kr, r0, r1, mem,
             m.imm);
      } else if (m.op == VPMOVM2) {
        if (lg & 1)
          aux |= X_W;
        vxAr(aux, vxB(0xF3, 2, lg <= 1 ? 0x28 : 0x38), r0, 0, kr);
      } else if (m.op == VPMOVB2M) {
        vxAr(aux, vxB(0xF3, 2, 0x29), 2, 0, r0);
      } else {
        vxAr(aux, vxB(0x66, 2, 0x26), 2, r0, r0);
      }
      break;
    }
    // kortestq, d, w, b for lanes of 1, 2, 4, 8 bytes: W1 for q and d, 66 for d and b
    case KORTESTQ:
      b8(0xC4);
      b8(0xE1);
      b8((m.imm <= 1 ? 0x80u : 0u) | 0x78 | (m.imm & 1));
      b8(0x98);
      b8(0xD2);
      break;
    case KMOVQG:
      vxAr(X_VEX | X_V128 | X_W, vxB(0xF2, 1, 0x93), r0, 0, 2);
      break;
    case VPTERNLOG:
      vxr(vxB(0x66, 3, 0x25), r0, r2, m.r[3]);
      b8((u32)m.imm);
      break;
    case BLENDVPS:
    case BLENDVPD:
    case PBLENDVB: {
      u8 k = (u8)(m.op - BLENDVPS);
      if (m.aux & X_VEX) {
        vxr(vxB(0x66, 3, (u8)(0x4A + k)), r0, r1, r2);
        b8((zi(m.r[3]) & 15) << 4);
      } else {
        static const u8 sop[] = {0x14, 0x15, 0x10};
        vxr(vxB(0x66, 2, sop[k]), r0, 0, r2);
      }
      break;
    }
    case VPBROADCASTG: {
      u32 lg = m.aux >> X_LANE & 3;
      vxr(vxB(0x66, 2, lg == 0 ? 0x7A : lg == 1 ? 0x7B
                                                : 0x7C),
          r0, 0, r1);
      break;
    }
    case CMOVCC: rr(0, !m.aux, ((u32)(0x0F) << 8 | (u8)((u8)(0x40 + m.imm))), r0, r2); break;
    // SSE4.2 CRC32 (Intel SDM vol. 2A): F2 [REX] 0F 38 F0/F1 /r
    case CRC32:
      if (m.aux == 1)
        rr(0xF2, false, 0x0F38F0, r0, r2, true);
      else {
        if (m.aux == 2)
          b8(0x66);
        rr(0xF2, m.aux == 8, 0x0F38F1, r0, r2);
      }
      break;
    // VEX.L0.F2.0F.W1 92: kmovq k1, r64
    case KMOVK1:
      b8(0xC4);
      b8(1u << 7 | 1u << 6 | (~r0 >> 3 & 1) << 5 | 1);
      b8(1u << 7 | 15u << 3 | 3);
      b8(0x92);
      modrr(1, r0);
      break;
    case WINCALL:  // call [rip + its address word]
      b8(0xFF);
      b8(0x15);
      reloc(REL_PC32, RS_IMPORT, m.sym, -4);
      b32(0);
      break;
    case WINPROBE: {
      u32 n = (u32)m.imm;
      static const u8 p1[] = {0x48, 0xC7, 0xC0};
      static const u8 p2[] = {0x48, 0x89, 0x24, 0x04, 0x48, 0x2D};
      static const u8 p3[] = {0x48, 0x3D};
      static const u8 p4[] = {0x7F, (u8)(i8)-18, 0x48, 0x89, 0xA4, 0x24};
      appendBytes(*buf, p1, sizeof(p1));
      b32((u32)-4096);  // mov rax, -4096
      appendBytes(*buf, p2, sizeof(p2));
      b32(4096);  // mov [rsp + rax], rsp; sub rax, 4096
      appendBytes(*buf, p3, sizeof(p3));
      b32((u32) - (i32)n);  // cmp rax, -n
      appendBytes(*buf, p4, sizeof(p4));
      b32((u32) - (i32)n);  // jg -18; mov [rsp - n], rsp
      break;
    }
    case SYSCALL:
      if (macos) {
        // Darwin x86-64 BSD syscalls: class 0x2000000 | nr in eax, CF=1 -> -errno
        static const u8 macSys[] = {0x0D, 0x00, 0x00, 0x00, 0x02, 0x0F, 0x05, 0x73, 0x03, 0x48, 0xF7, 0xD8};
        appendBytes(*buf, macSys, sizeof(macSys));
      } else {
        b8(krnl ? 0xCD : 0x0F);
        b8(krnl ? 0x80 : 0x05);
      }
      break;
    case P_LA:
    case P_LAF:
      rex(true, r0, 0);
      b8(0x8D);
      b8(0x05 | (r0 & 7) << 3);  // rip relative
      reloc(REL_PC32, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym, -4);
      b32(0);
      break;
    case P_CALLR:
      if (m.msize)
        rm(0, false, 0xFF, 2, r0, m.imm);
      else {
        rex(false, 0, r0);
        b8(0xFF);
        modrr(2, r0);
      }
      if (m32)
        callEnd(m);
      break;
    case P_CALL:
    case P_TAIL:
      b8(m.op == P_CALL ? 0xE8 : 0xE9);
      reloc(REL_CALL32, RS_FUNC, m.sym, -4);
      b32(0);
      if (m32 && m.op == P_CALL)
        callEnd(m);
      break;
    case P_ENTRY: break;
    case PUSH:
    case POP: b8((u32)((m.op == PUSH ? 0x50 : 0x58) + (r0 & 7))); break;
    }
  }
};
}  // namespace

void X86::emit(MFunc& f, Obj& o) {
  X64Emitter e(f, o, ext & (EXT_AVX | EXT_AVX2 | EXT_AVX512), m32, m32 && !(ext & EXT_SSE2), macho, krnl);
  // the thunk of the PC base (the anchor of the code that precedes it in
  // the layout is the previous sizing round's, unchanged in the last one)
  bool base = false;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if ((m.flags & MF_DBG) || m.op != PCBASE)
        continue;
      if (base)
        fatal("internal: '%s' sets its PC base twice", S(f.name));
      base = true;
      e.thunk = pcThunk(o, m.r[0]);
    }
  e.run();
}

u32 X86::peArgsFn(const Obj& o) {
  u32 fn = 0;
  while (fn < o.ir->funcs.n && S(o.ir->funcs[fn]->name) != std::string_view(argsFn))
    fn++;
  if (fn == o.ir->funcs.n)
    fatal("main's arguments need the runtime function '%s' on this target", argsFn);
  return fn;
}

// what an object's name of a stdcall function needs
void X86::importArgs(Obj& o, u32 k, i32 bytes) {
  while (o.importArgs.n <= k)
    o.importArgs.push(-1);
  i32& a = o.importArgs[k];
  a = a == -1 || a == bytes ? bytes : -2;
}

u32 X86::peExit(Obj& o) {
  Sym exit = strtab.intern("kernel32.dll!ExitProcess");
  u32 k = 0;
  while (k < o.imports.n && o.imports[k] != exit)
    k++;
  if (k == o.imports.n)
    o.imports.push(exit);
  return k;
}

void X86::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  if (m32) {
    emitStart32(o, mainIdx, mainTy, args);
    return;
  }
  bool mainRet = mainTy != IT_VOID;
  o.startOff = o.text.n;
  if (pe) {
    // the loader calls the entry like a function (rsp % 16 == 8); argc and
    // argv from the runtime (Target::argsFn), the result to ExitProcess
    put8(o.text, 0x48);
    put8(o.text, 0x83);
    put8(o.text, 0xEC);
    put8(o.text, 0x28);  // sub rsp, 40
    o.startCfi.push(CfiEvent{o.text.n, CFI_DEF, 0, 48});
    if (args) {
      put8(o.text, 0xE8);
      o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, peArgsFn(o), -4});
      put32(o.text, 0);
      put8(o.text, 0x8B);
      put8(o.text, 0x08);  // mov ecx, [rax]
      put8(o.text, 0x48);
      put8(o.text, 0x8D);
      put8(o.text, 0x50);
      put8(o.text, 8);  // lea rdx, [rax+8]
    }
    put8(o.text, 0xE8);
    o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
    put32(o.text, 0);
    put8(o.text, mainRet ? 0x89 : 0x31);
    put8(o.text, mainRet ? 0xC1 : 0xC9);  // mov ecx, eax or xor ecx, ecx
    put8(o.text, 0xFF);
    put8(o.text, 0x15);
    o.relocs.push(Reloc{o.text.n, REL_PC32, RS_IMPORT, peExit(o), -4});
    put32(o.text, 0);
    put8(o.text, 0xCC);
    o.startSize = o.text.n - o.startOff;
    return;
  }
  // argc at rsp (below 2^31, the 32-bit load extends it), argv above it
  if (macho) {
    // dyld enters LC_MAIN like a C function (rdi = argc, rsi = argv, rsp % 16 == 8)
    put8(o.text, 0x55);  // push rbp (align rsp % 16 == 0 for call)
    put8(o.text, 0xE8);
    o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
    put32(o.text, 0);
    if (mainRet) {
      put8(o.text, 0x89);
      put8(o.text, 0xC7);
    } else {
      put8(o.text, 0x31);
      put8(o.text, 0xFF);
    }
    put8(o.text, 0xB8);
    put32(o.text, 0x02000001u);  // mov eax, SYS_exit (BSD class 2 | 1)
    put8(o.text, 0x0F);
    put8(o.text, 0x05);
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (krnl) {
    // krnl x86_64 task_init_context sets rsp = init_sp - 8 (for C _start ABI);
    // restore rsp = init_sp (16-byte aligned) where SysV argc is at [rsp], argv at rsp+8.
    put8(o.text, 0x48);
    put8(o.text, 0x83);
    put8(o.text, 0xC4);
    put8(o.text, 8);  // add rsp, 8
    if (args) {
      put8(o.text, 0x8B);
      put8(o.text, 0x3C);
      put8(o.text, 0x24);  // mov edi, [rsp]
      put8(o.text, 0x48);
      put8(o.text, 0x8D);
      put8(o.text, 0x74);
      put8(o.text, 0x24);
      put8(o.text, 8);  // lea rsi, [rsp+8]
    }
    put8(o.text, 0xE8);
    o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
    put32(o.text, 0);
    if (mainRet) {
      put8(o.text, 0x89);
      put8(o.text, 0xC3);  // mov ebx, eax
    } else {
      put8(o.text, 0x31);
      put8(o.text, 0xDB);  // xor ebx, ebx
    }
    // Allocate & zero a 64-byte aligned abi::IoRing (1344 bytes = 168 qwords) on the stack
    // and submit a single kExit (opcode=5, op_flags=ebx) SQE via int $0x80 (rax=1, rdi=ring, rsi=0).
    static const u8 kKrnlExitStub[] = {
        0x48,
        0x83,
        0xE4,
        0xC0,  // and rsp, -64
        0x48,
        0x81,
        0xEC,
        0x40,
        0x05,
        0x00,
        0x00,  // sub rsp, 0x540
        0x48,
        0x89,
        0xE7,  // mov rdi, rsp
        0x31,
        0xC0,  // xor eax, eax
        0xB9,
        0xA8,
        0x00,
        0x00,
        0x00,  // mov ecx, 168
        0xFC,
        0xF3,
        0x48,
        0xAB,  // cld; rep stosq
        0xC7,
        0x44,
        0x24,
        0x04,
        0x01,
        0x00,
        0x00,
        0x00,  // mov dword [rsp+4], 1 (sq_tail)
        0xC7,
        0x44,
        0x24,
        0x10,
        0x10,
        0x00,
        0x00,
        0x00,  // mov dword [rsp+16], 16 (capacity)
        0xC7,
        0x44,
        0x24,
        0x14,
        0x0F,
        0x00,
        0x00,
        0x00,  // mov dword [rsp+20], 15 (mask)
        0xC6,
        0x44,
        0x24,
        0x40,
        0x05,  // mov byte  [rsp+64], 5 (kExit)
        0x89,
        0x5C,
        0x24,
        0x5C,  // mov dword [rsp+92], ebx (op_flags)
        0x48,
        0x89,
        0xE7,  // mov rdi, rsp
        0x31,
        0xF6,  // xor esi, esi
        0xB8,
        0x01,
        0x00,
        0x00,
        0x00,  // mov eax, 1 (kRingEnter)
        0xCD,
        0x80,  // int 0x80
        0xEB,
        0xFE,  // jmp $
    };
    appendBytes(o.text, kKrnlExitStub, sizeof(kKrnlExitStub));
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (args) {
    put8(o.text, 0x8B);
    put8(o.text, 0x3C);
    put8(o.text, 0x24);  // mov edi, [rsp]
    put8(o.text, 0x48);
    put8(o.text, 0x8D);
    put8(o.text, 0x74);
    put8(o.text, 0x24);
    put8(o.text, 8);  // lea rsi, [rsp+8]
  }
  put8(o.text, 0xE8);
  o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
  put32(o.text, 0);
  if (mainRet) {
    put8(o.text, 0x89);
    put8(o.text, 0xC7);
  }  // mov edi, eax
  else {
    put8(o.text, 0x31);
    put8(o.text, 0xFF);
  }  // xor edi, edi
  put8(o.text, 0xB8);
  put32(o.text, 60);  // mov eax, exit
  put8(o.text, 0x0F);
  put8(o.text, 0x05);
  o.startSize = o.text.n - o.startOff;
}

void X86::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  if (r.kind == REL_ABS32) {
    if (S >> 32)
      fatal("relocation out of range");
    setN(&o.text[r.off], S, 4, bigEndian);
    return;
  }
  i64 d = (i64)(S - P);
  if (!fits32(d))
    fatal("relocation out of range");
  u32 v = (u32)d;
  setN(&o.text[r.off], v, 4, bigEndian);
}

// IMAGE_REL_I386_DIR32 and REL32, IMAGE_REL_AMD64_ADDR32 and REL32: relative
// to the end of the field
u16 X86::coffReloc(const Reloc& r, i64& addend) {
  if (r.kind == REL_ABS32)
    return m32 ? 6 : 2;
  addend += 4;
  return m32 ? 20 : 4;
}

const char* X86::opName(u16 op) { return op >= OP_COUNT ? nthStr(names32, op - OP_COUNT) : nthStr(names, op); }

const char* X86::regName(u32 r, char* buf) {
  if (m32 && r < 8)
    return nthStr(regNames32, r);
  if (r < 16)
    return nthStr(regNames, r);
  if (isX87(r)) {
    snprintf(buf, REG_NAME_SIZE, "fp%u", r - FP0);
    return buf;
  }
  if (r >= XMM0 && r < XMM0 + 16) {
    snprintf(buf, REG_NAME_SIZE, "xmm%u", r - XMM0);
    return buf;
  }
  if (r >= MM0 && r < MM0 + 8) {
    snprintf(buf, REG_NAME_SIZE, "mm%u", r - MM0);
    return buf;
  }
  if (r >= ZMM16 && r < ZMM16 + 16) {
    snprintf(buf, REG_NAME_SIZE, "zmm%u", 16 + r - ZMM16);
    return buf;
  }
  snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 X86::symKind(u16 op) {
  if (op == P_J || op == JCC || op == LEAB || op == JMPT)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace x86

Target* targetX86_64() { return new x86::X86(false, false); }
Target* targetX86_64MacOS() { return new x86::X86(false, true); }
Target* targetX86_64Krnl() { return new x86::X86(false, false, true); }
Target* targetX86_64Windows() { return new x86::X86(false, false, false, true); }

// R_X86_64_PLT32 for calls, R_X86_64_PC32 for data and function addresses;
// i386: R_386_32 for absolute addresses, R_386_PC32 for calls
void x86::X86::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (m32) {
    out.push(ElfReloc{r.off, r.kind == REL_ABS32 ? 1u : 2u, 0, false});
    return;
  }
  out.push(ElfReloc{r.off, r.kind == REL_CALL32 ? 4u : 2u, 0, false});
}
