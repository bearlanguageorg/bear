// rivr - i386 target: the x86 backend in 32-bit mode, System V i386 ABI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "x86.h"

namespace x86 {

// The i486 baseline: bswap, xadd, cmpxchg, no cmov. Seven registers: two of
// them (esi, edi) are the allocator's spill scratch registers, five are
// allocated, eax-ebx first (they have byte forms). x87 floats in FP0-FP6,
// FP5 and FP6 the scratch ones.
void X86::init32() {
  m32 = true;
  name = krnl ? "i386-krnl" : "i386";
  is64 = false;
  dwarfSP = 4;
  dwarfRA = 8;
  cfaEntry = 4;
  raOnStack = true;
  elfMachine = 3;  // EM_386
  shAdd = 0xe;     // lea
  // the x87 converts 64-bit integers (fild, fistp m64) on every level
  features = FT_MUL | FT_DIV | FT_REM | FT_ROT32 | FT_BSWAP | FT_MISALIGNED | FT_FSQRT | FT_FDIV | FT_INDEXED | FT_CARRY |
             FT_CLZ | FT_FCVT64 | FT_UADDSAT | FT_MULHS | FT_REP_MEM;
  addr.index(15);
  addr.indexDisp = true;
  addr.dispLo = INT32_MIN;
  addr.dispHi = INT32_MAX;
  cc = CC_I386;
  abiExt = ABI_EXT_NONE;
  elfAbs32 = elfAbsWord = 1;  // R_386_32
  elfRel = true;              // the psABI's REL relocations, GNU ld needs them
  elfRelative = 8;            // R_386_RELATIVE, with pic
  baseAddr = krnl ? 0x10000000u : 0x8048000u;
  // i386 psABI: doubles and long longs 4-byte aligned; Microsoft's compiler: 8
  maxAlign = pe ? 0 : 4;
  excessFloat = true;

  static const u32 order[] = {RCX, RDX, RAX, RBX, RBP};
  for (u32 r : order) {
    ri.order[RC_INT].push(r);
    ri.allocatable.set(r);
  }
  for (u32 r : {RAX, RCX, RDX})
    ri.callerSaved.set(r);
  for (u32 r : {RBX, RSI, RDI, RBP})
    ri.calleeSaved.set(r);
  ri.scratch[RC_INT][0] = RSI;
  ri.scratch[RC_INT][1] = RDI;
  ri.scratchFree[RC_INT] = ri.scratchFree[RC_X87] = ri.scratchFree[RC_FP] = 3;
  for (u32 r : {RAX, RCX, RDX, RBX})
    ri.sub[1].set(r);  // byte registers, for setcc and byte stores
  for (u32 r = 0; r < NFP; r++) {
    ri.cls[FP0 + r] = RC_X87;
    ri.callerSaved.set(FP0 + r);
    if (r < 5)
      ri.allocatable.set(FP0 + r);
  }
  for (u32 r = 1; r < 5; r++)
    ri.order[RC_X87].push(FP0 + r);
  ri.order[RC_X87].push(FP0);
  ri.scratch[RC_X87][0] = FP0 + 5;
  ri.scratch[RC_X87][1] = FP0 + 6;
  for (u32 r = 0; r < 8; r++) {
    ri.cls[XMM0 + r] = RC_FP;
    ri.callerSaved.set(XMM0 + r);
    if (r < 6) {
      ri.allocatable.set(XMM0 + r);
      ri.order[RC_FP].push(XMM0 + r);
    }
    ri.cls[MM0 + r] = RC_VEC;
    ri.callerSaved.set(MM0 + r);
    ri.allocatable.set(MM0 + r);
  }
  ri.scratch[RC_FP][0] = ri.scratch[RC_VEC][0] = XMM0 + 6;
  ri.scratch[RC_FP][1] = ri.scratch[RC_VEC][1] = XMM0 + 7;
  ri.scratchFree[RC_VEC] = 3;
}

void X86::operands32(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  clobber = false;
  for (u32 j = 0; j < m.nd; j++)
    defs.push(m.r[j]);
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    uses.push(m.r[j]);
  switch (m.op) {
  case P_ENTRY:
    for (u32 k = 0; k < countof(retRegs32); k++)
      if (m.aux >> k & 1)
        defs.push(retRegs32[k]);
    break;
  case P_TAIL:
  case P_CALL:
  case P_CALLR:
  case WINCALL:
    for (u32 k = 0; k < countof(retRegs32); k++)
      if (m.aux >> k & 1)
        uses.push(retRegs32[k]);
    // Windows: ebx holds esp over a call through a pointer or of an imported function
    if (pe && (m.op == P_CALLR || m.op == WINCALL))
      uses.push(RBX);
    if (m.op == P_TAIL)
      break;
    for (u32 r : retRegs32)
      defs.push(r);
    if (m.aux & RET_X87)
      defs.push(FP0);
    clobber = true;
    break;
  case P_RET:
    for (u32 k = 0; k < countof(retRegs32); k++)
      if (m.aux >> k & 1)
        uses.push(retRegs32[k]);
    if (m.aux & RET_X87)
      uses.push(FP0);
    break;
  case INT80: {
    uses.push(RAX);
    for (u32 k = 0; k < m.aux; k++)
      uses.push(sysRegs32[k]);
    defs.push(RAX);
    break;
  }
  case SHL:
  case SHR:
  case SAR:
  case ROL:
  case ROR: uses.push(RCX); break;
  case BLENDVPS:
  case BLENDVPD:
  case PBLENDVB:
    if (!(m.aux & X_VEX))
      uses.push(XMM0);
    break;
  case CQO:
    uses.push(RAX);
    defs.push(RDX);
    break;
  case IDIV:
  case DIV:
    uses.push(RAX);
    uses.push(RDX);
    defs.push(RAX);
    defs.push(RDX);
    break;
  case MULW:
  case IMULW:
    uses.push(RAX);
    defs.push(RAX);
    defs.push(RDX);
    break;
  case REPMOVSB:
  case REPMOVSW:
    uses.push(RDI);
    uses.push(RSI);
    uses.push(RCX);
    defs.push(RDI);
    defs.push(RSI);
    defs.push(RCX);
    break;
  case REPSTOSB:
  case REPSTOSW:
    uses.push(RDI);
    uses.push(RAX);
    uses.push(RCX);
    defs.push(RDI);
    defs.push(RCX);
    break;
  // fnstsw ax
  case XCMP:
    if (!m.aux)
      defs.push(RAX);
    break;
  case PUSH:
  case POP:
    uses.push(RSP);
    defs.push(RSP);
    break;
  default: break;
  }
  // MMX instructions take the x87 registers: no x87 value lives across them
  if ((m.flags & MF_TGT) || m.op == EMMS || m.op == FEMMS)
    for (u32 r = 0; r < NFP; r++)
      defs.push(FP0 + r);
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
        defs.push(MM0 + r);
      break;
    default: break;
    }
}

// cmov (P6): word selects and fucomi. The vector units of the CPUs that had
// them, the last one named holding the vectors: MMX (Pentium MMX, 8 bytes
// in mm registers, which alias the x87 stack), 3DNow! (K6-2, MMX with f32
// pairs; 3dnowext: AMD's extensions of the K6-2+, K6-III+ and Athlon,
// without the Athlon's MMX extensions), SSE (Pentium III: f32 scalars in xmm registers, f32 vectors of 16
// bytes; its integer operations work on mm registers only) and SSE2
// (Pentium 4: f64 scalars too, all lane types of 16 bytes as x86-64's
// baseline); SSE3 (Prescott) is SSE2 with fisttp, the x87's truncating
// store to integers; SSSE3 adds pshufb and pabs, SSE4.1 pmulld, pmin/pmax,
// ptest and roundsd/roundss. No 64-bit integer lanes: rivr's words are 32 bits
// here. "all" is SSE4.1 with cmov (and BMI1, BMI2, LZCNT: X86::enableExt).
bool X86::enableExt32(std::string_view name) {
  bool all = name == "all";
  if (name == "cmov" || all) {
    ext |= EXT_CMOV;
    features |= FT_SELECT | FT_ABS;
    if (!all)
      return true;
  }
  if (name == "sse3" || all) {
    ext |= EXT_SSE3;
    if (!all)
      return (ext & EXT_SSE2) || enableExt32("sse2");
  }
  if (name == "ssse3" || name == "sse4.1") {
    if (!(ext & EXT_SSE2))
      enableExt32("sse2");
    ext |= EXT_SSE3 | EXT_SSSE3 | (name == "sse4.1" ? (u32)EXT_SSE41 : 0u);
    vec.perm = 16;
    vec.permPart = true;
    vec.permMem = true;
    for (u32 k = 0; k < 3; k++)
      vec.caps[k] |= VC_ABS;
    if (ext & EXT_SSE41) {
      features |= FT_FROUND;
      vec.caps[0] |= VC_SMIN;
      vec.caps[1] |= VC_UMIN;
      vec.caps[2] |= VC_SMIN | VC_UMIN;
    }
    return true;
  }
  for (u32& c : vec.caps)
    c = 0;
  vec.partial = false;
  vec.perm = 0;
  vec.permPart = vec.permMem = false;
  vec.cvtBits = 0;
  vec.splatLocal = false;
  features &= ~FT_FROUND;
  if (name == "mmx" || name == "3dnow" || name == "3dnowext") {
    ext = (ext & ~(u32)(EXT_MMX | EXT_3DNOW | EXT_3DNOWEXT | EXT_SSSE3 | EXT_SSE41)) | (name == "mmx" ? EXT_MMX : EXT_3DNOW);
    if (name == "3dnowext")
      ext |= EXT_3DNOWEXT;
    vec.bytes = 8;
    vec.regs = 8;
    vec.caps[0] = VC_ADD | VC_LOGIC | VC_USAT;
    vec.caps[1] = VC_INT | VC_MUL | VC_USAT;
    vec.caps[2] = VC_INT;
    vec.caps[4] = name == "mmx" ? 0 : (u32)VC_3DNOW;
    vec.cvtBits = name == "mmx" ? 0 : CVT_3DNOW;
  } else if (name == "sse") {
    features &= ~FT_MADD;
    ext = (ext & ~(u32)(EXT_MMX | EXT_3DNOW | EXT_3DNOWEXT | EXT_SSSE3 | EXT_SSE41)) | EXT_SSE;
    vec.bytes = 16;
    vec.regs = 8;
    vec.caps[4] = VC_FLOAT | VC_FSQRT | VC_RED;
  } else if (name == "sse2" || all) {
    ext = (ext & ~(u32)(EXT_MMX | EXT_3DNOW | EXT_3DNOWEXT | EXT_SSSE3 | EXT_SSE41)) | EXT_SSE | EXT_SSE2;
    features = (features | FT_FMOVE) & ~(u32)FT_MADD;
    vec.bytes = 16;
    vec.regs = 8;
    vec.caps[0] = VC_ADD | VC_LOGIC | VC_CMP | VC_LT | VC_USAT | VC_UMIN | VC_NARROW;
    vec.caps[1] = VC_INT | VC_MUL | VC_CMP | VC_LT | VC_WIDEN | VC_USAT | VC_SMIN | VC_NARROW;
    vec.caps[2] = VC_INT | VC_MUL | VC_CMP | VC_LT | VC_WIDEN | VC_NARROW;
    vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_RED;
    // splats beyond the 8 registers made at each use, as on x86-64
    vec.splatLocal = true;
    if (all) {
      ext |= EXT_SSE3 | EXT_SSSE3 | EXT_SSE41;
      vec.perm = 16;
      vec.permPart = true;
      vec.permMem = true;
      for (u32 k = 0; k < 3; k++)
        vec.caps[k] |= VC_ABS;
      features |= FT_FROUND;
      vec.caps[0] |= VC_SMIN;
      vec.caps[1] |= VC_UMIN;
      vec.caps[2] |= VC_SMIN | VC_UMIN;
    }
  } else {
    return false;
  }
  features |= FT_VEC;
  return true;
}

// -mieee: contraction of x87 products as with exact rounding (only there
// does it save a rounding); the extensions are enabled before
bool X86::machineOption(std::string_view name) {
  if (pe && (name == "windows" || name == "console")) {
    peGui = name == "windows";
    return true;
  }
  if (!m32 || (name != "ieee" && name != "no-ieee"))
    return false;
  ieee = name == "ieee";
  excessFloat = !ieee;
  features &= ~FT_MADD;
  if (ieee && !(ext & EXT_SSE))
    features |= FT_MADD;
  return true;
}

u32 X86::poolEntry(IRModule& M, u64 bits, u32 size, u16 top) {
  u8 d[sizeof bits + sizeof top];
  for (u32 k = 0; k < sizeof bits; k++)
    d[k] = (u8)(bits >> (8 * k));
  d[sizeof bits] = (u8)top;
  d[sizeof bits + 1] = (u8)(top >> 8);
  for (u32 g : pool) {
    const Vec<u8>& x = M.globals[g].data;
    bool same = x.n == size;
    for (u32 k = 0; k < size && same; k++)
      same = x.p[k] == d[k];
    if (same)
      return g;
  }
  Global& g = M.globals.add();
  char nm[32];
  snprintf(nm, sizeof nm, ".Lfp%u", M.globals.n - 1);
  g.name = strtab.intern(nm);
  g.align = size > 8 ? 16 : size;
  for (u32 k = 0; k < size; k++)
    g.data.push(d[k]);
  pool.push(M.globals.n - 1);
  return M.globals.n - 1;
}

u32 X86::vecPoolEntry(IRModule& M, const u8* d, u32 size) {
  for (u32 g : pool) {
    const Vec<u8>& x = M.globals[g].data;
    bool same = x.n == size;
    for (u32 k = 0; k < size && same; k++)
      same = x.p[k] == d[k];
    if (same)
      return g;
  }
  Global& g = M.globals.add();
  char nm[32];
  snprintf(nm, sizeof nm, ".Lvconst%u", M.globals.n - 1);
  g.name = strtab.intern(nm);
  g.align = 16;
  for (u32 k = 0; k < size; k++)
    g.data.push(d[k]);
  pool.push(M.globals.n - 1);
  return M.globals.n - 1;
}

// call main (argc and argv pushed below 8 bytes of padding: esp stays
// 16-byte aligned at the call), exit(eax) by int 0x80
void X86::emitStart32(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  o.startOff = o.text.n;
  if (pe) {
    // the loader calls the entry with esp only word aligned and the x87
    // rounding to 53 bits, here to its 64 as elsewhere; argc and argv from
    // the runtime (Target::argsFn), the result to ExitProcess
    put8(o.text, 0x83);
    put8(o.text, 0xE4);
    put8(o.text, 0xF0);  // and esp, -16
    put8(o.text, 0xDB);
    put8(o.text, 0xE3);  // fninit
    if (args) {
      put8(o.text, 0xE8);
      o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, peArgsFn(o), -4});
      put32(o.text, 0);
      put8(o.text, 0x8D);
      put8(o.text, 0x50);
      put8(o.text, 4);  // lea edx, [eax+4]
      for (int k = 0; k < 3; k++)
        put8(o.text, 0x52);  // push edx
      put8(o.text, 0xFF);
      put8(o.text, 0x30);  // push dword [eax]
    }
    put8(o.text, 0xE8);
    o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
    put32(o.text, 0);
    if (mainTy != IT_VOID)
      put8(o.text, 0x50);  // push eax
    else {
      put8(o.text, 0x6A);
      put8(o.text, 0);
    }  // push 0
    put8(o.text, 0xFF);
    put8(o.text, 0x15);
    u32 exit = peExit(o);
    importArgs(o, exit, 4);
    o.relocs.push(Reloc{o.text.n, REL_ABS32, RS_IMPORT, exit, 0});
    put32(o.text, 0);
    put8(o.text, 0xCC);
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (krnl) {
    // Skip task_init_context's C return address and arg0 to reach the aligned argc/argv frame.
    put8(o.text, 0x83);
    put8(o.text, 0xC4);
    put8(o.text, 8);  // add esp, 8
    if (args) {
      put8(o.text, 0x8D);
      put8(o.text, 0x44);
      put8(o.text, 0x24);
      put8(o.text, 4);  // lea eax, [esp+4]
      for (int k = 0; k < 3; k++)
        put8(o.text, 0x50);  // push eax (argv + alignment)
      put8(o.text, 0xFF);
      put8(o.text, 0x74);
      put8(o.text, 0x24);
      put8(o.text, 12);  // push dword [esp+12] (argc)
    }
    put8(o.text, 0xE8);
    o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
    put32(o.text, 0);
    if (mainTy != IT_VOID) {
      put8(o.text, 0x89);
      put8(o.text, 0xC6);  // mov esi, eax
    } else {
      put8(o.text, 0x31);
      put8(o.text, 0xF6);  // xor esi, esi
    }
    static const u8 kKrnlExit32[] = {
        0x83,
        0xE4,
        0xC0,  // and esp, -64
        0x81,
        0xEC,
        0x40,
        0x05,
        0x00,
        0x00,  // sub esp, 0x540 (1344)
        0x89,
        0xE7,  // mov edi, esp
        0x31,
        0xC0,  // xor eax, eax
        0xB9,
        0x50,
        0x01,
        0x00,
        0x00,  // mov ecx, 336 (dwords)
        0xFC,
        0xF3,
        0xAB,  // cld; rep stosd
        0xC7,
        0x44,
        0x24,
        0x04,
        0x01,
        0x00,
        0x00,
        0x00,  // mov dword [esp+4], 1
        0xC7,
        0x44,
        0x24,
        0x10,
        0x10,
        0x00,
        0x00,
        0x00,  // mov dword [esp+16], 16
        0xC7,
        0x44,
        0x24,
        0x14,
        0x0F,
        0x00,
        0x00,
        0x00,  // mov dword [esp+20], 15
        0xC6,
        0x44,
        0x24,
        0x40,
        0x05,  // mov byte  [esp+64], 5 (kExit)
        0x89,
        0x74,
        0x24,
        0x5C,  // mov dword [esp+92], esi (op_flags)
        0x89,
        0xE3,  // mov ebx, esp (ring)
        0x31,
        0xC9,  // xor ecx, ecx (flags=0)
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
    for (u8 b : kKrnlExit32)
      put8(o.text, b);
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (args) {
    put8(o.text, 0x8D);
    put8(o.text, 0x44);
    put8(o.text, 0x24);
    put8(o.text, 4);  // lea eax, [esp+4]
    for (int k = 0; k < 3; k++)
      put8(o.text, 0x50);  // push eax
    put8(o.text, 0xFF);
    put8(o.text, 0x74);
    put8(o.text, 0x24);
    put8(o.text, 12);  // push dword [esp+12]
  }
  put8(o.text, 0xE8);
  o.relocs.push(Reloc{o.text.n, REL_PC32, RS_FUNC, mainIdx, -4});
  put32(o.text, 0);
  if (mainTy != IT_VOID) {
    put8(o.text, 0x89);
    put8(o.text, 0xC3);
  }  // mov ebx, eax
  else {
    put8(o.text, 0x31);
    put8(o.text, 0xDB);
  }  // xor ebx, ebx
  put8(o.text, 0xB8);
  put32(o.text, 1);  // mov eax, exit
  put8(o.text, 0xCD);
  put8(o.text, 0x80);
  o.startSize = o.text.n - o.startOff;
}

// The PC thunk of register r, a function after the module's (i386 psABI;
// GCC's names), local to the output: rivr's objects have no COMDAT groups
static Sym thunkName(u32 r) {
  static const char* const regs[] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
  char nm[32];
  snprintf(nm, sizeof nm, "__x86.get_pc_thunk.%s", regs[r]);
  return strtab.intern(nm);
}

u32 X86::pcThunk(Obj& o, u32 r) {
  Sym s = thunkName(r);
  for (u32 i = o.ir->funcs.n; i < o.funcs.n; i++)
    if (o.funcs[i].name == s)
      return i;
  ObjFunc& t = o.funcs.add();
  t.name = s;
  t.local = true;
  return o.funcs.n - 1;
}

// the thunks the code calls: mov r, [esp]; ret
void X86::finishText(Obj& o) {
  for (u32 i = o.ir->funcs.n; i < o.funcs.n; i++) {
    ObjFunc& t = o.funcs[i];
    u32 r = 0;
    while (thunkName(r) != t.name)
      r++;
    while (o.text.n % 16)
      o.text.push(0xCC);
    t.off = o.text.n;
    // no source line
    if (o.lines.n)
      o.lines.push(LineRow{t.off, 0, 0});
    for (u32 c : {0x8Bu, 0x04u | r << 3, 0x24u, 0xC3u})
      o.text.push((u8)c);
    t.size = o.text.n - t.off;
    t.emitted = true;
  }
}

}  // namespace x86

Target* targetI386() { return new x86::X86(true, false, false); }
Target* targetI386Krnl() { return new x86::X86(true, false, true); }
Target* targetI386Windows() { return new x86::X86(true, false, false, true); }
