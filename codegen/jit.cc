// rivr - in-process execution of compiled code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Code and data share one mapping, so the PC-relative code model of all
// targets reaches the data. The mapping is never writable and executable
// at once: it is linked while writable, then protected.
#include "codegen/jit.h"
#include "comp/ir.h"
#include <algorithm>
#ifdef _MSC_VER
#include <float.h>
#endif
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

const char* hostTarget() {
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
  return "x86-64-windows";
#elif defined(_WIN32) && (defined(_M_IX86) || defined(__i386__))
  return "i386-windows";
#elif defined(__x86_64__) && defined(__APPLE__)
  return "x86-64-macos";
#elif defined(__x86_64__)
  return "x86-64";
#elif defined(__aarch64__) && defined(__APPLE__)
  return "arm64-macos";
#elif defined(__aarch64__) && defined(__AARCH64EL__)
  return "arm64";
#elif defined(__riscv) && __riscv_xlen == 64 && defined(__riscv_float_abi_double)
  return "rv64";
#elif defined(__i386__)
  return "i386";
#elif defined(__powerpc64__) && defined(__LITTLE_ENDIAN__)
  return "ppc64";
#elif defined(__powerpc64__)
  return "ppc64be";
#elif defined(__powerpc__) && !defined(__NO_FPRS__)
  return "ppc";
#elif defined(__ia64__)
  return "ia64";
// main takes and returns integers in r0 (r1) with soft and hard float alike
#elif defined(__arm__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7 && !defined(__ARMEB__)
  return "arm";
#elif defined(__alpha__)
  return "alpha";
#elif defined(__mips__) && _MIPS_SIM == _ABI64 && defined(__MIPSEB__)
  return "mips64";
#elif defined(__mips__) && _MIPS_SIM == _ABI64
  return "mips64el";
#elif defined(__mips__) && _MIPS_SIM == _ABIO32 && !defined(__mips_soft_float) && defined(__MIPSEB__)
  return "mips";
#elif defined(__mips__) && _MIPS_SIM == _ABIO32 && !defined(__mips_soft_float)
  return "mipsel";
#elif defined(__hppa__) && !defined(__LP64__)
  return "hppa";
#elif defined(__SH4__) && defined(__LITTLE_ENDIAN__)
  return "sh4";
#else
  return nullptr;
#endif
}

// GDB JIT interface, the names and layout are fixed by gdb
extern "C" {
struct jit_code_entry {
  jit_code_entry* next_entry;
  jit_code_entry* prev_entry;
  const char* symfile_addr;
  uint64_t symfile_size;
};
struct jit_descriptor {
  uint32_t version;
  uint32_t action_flag;
  jit_code_entry* relevant_entry;
  jit_code_entry* first_entry;
};
enum { JIT_NOACTION = 0,
       JIT_REGISTER_FN,
       JIT_UNREGISTER_FN };
jit_descriptor __jit_debug_descriptor = {1, JIT_NOACTION, nullptr, nullptr};
#ifdef _MSC_VER
__declspec(noinline) void __jit_debug_register_code() {}
#else
void __attribute__((noinline)) __jit_debug_register_code() { __asm__ volatile("" ::: "memory"); }
#endif
}

// written code visible to instruction fetch; IA-64 needs fc.i per line
// (32 bytes at least) and sync.i, srlz.i: __builtin___clear_cache compiles
// to nothing there
static void flushCode(u8* p, u64 n) {
#if defined(__ia64__)
  for (u64 k = 0; k < n; k += 32)
    __asm__ volatile("fc.i %0" ::"r"(p + k) : "memory");
  __asm__ volatile(";;\n\tsync.i\n\t;;\n\tsrlz.i\n\t;;" ::: "memory");
#elif defined(__APPLE__) && defined(__aarch64__)
  sys_icache_invalidate(p, n);
#else
  __builtin___clear_cache((char*)p, (char*)p + n);
#endif
}

static void gdbNotify(jit_code_entry* e, u32 action) {
  __jit_debug_descriptor.relevant_entry = e;
  __jit_debug_descriptor.action_flag = action;
  __jit_debug_register_code();
  __jit_debug_descriptor.action_flag = JIT_NOACTION;
}

#ifdef _WIN32
extern "C" {
__declspec(dllimport) void* __stdcall LoadLibraryA(const char*);
__declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
#ifdef _WIN64
__declspec(dllimport) unsigned char __stdcall RtlAddFunctionTable(void*, unsigned long, unsigned long long);
__declspec(dllimport) unsigned char __stdcall RtlDeleteFunctionTable(void*);
#endif
}

// the address words at iat of the imported functions the code refers to
// ("dll!function"), as the system's loader fills an image's
static void bindImports(const Obj& o, u8* iat) {
  Vec<u8> used;
  used.resize(o.imports.n);
  for (const Reloc& r : o.relocs)
    if (r.skind == RS_IMPORT)
      used[r.sym] = 1;
  for (u32 k = 0; k < o.imports.n; k++)
    if (used[k]) {
      std::string_view n(S(o.imports[k]));
      size_t bang = n.find('!');
      StrBuf dllName;
      dllName.put(svSub(n, 0, bang));
      void* dll = LoadLibraryA(dllName.c_str());
      void* f = dll ? GetProcAddress(dll, n.data() + bang + 1) : nullptr;
      if (!f)
        fatal("%s: this system has no such function", n.data());
      memcpy(iat + sizeof f * k, &f, sizeof f);
    }
}
#endif

void JitImage::load(Obj& o, ObjTarget& T, bool debug) {
  if (base)
    fatal("internal: JitImage already loaded");
  u64 page = std::max<u64>((u64)sysconf(_SC_PAGESIZE), T.pageSize);
  u64 roSize = alignUp(roBytes(o), page);
  u64 textSize = alignUp(o.text.n, page);
  u64 rwSize = alignUp(alignUp(o.data.n, 16) + o.bss, page);
#if defined(__APPLE__) && defined(__aarch64__)
  // Apple Silicon enforces W^X via MAP_JIT (text) + separate normal mapping (ro/rw data)
  size = textSize ? textSize : page;
  void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
  if (p == MAP_FAILED)
    fatal("cannot map %llu bytes for JIT code", (unsigned long long)size);
  base = (u8*)p;
  dataSize = roSize + rwSize;
  if (dataSize) {
    void* dp = mmap(base + size, dataSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (dp == MAP_FAILED)
      fatal("cannot map %llu bytes for JIT data", (unsigned long long)dataSize);
    dataBase = (u8*)dp;
  }
  L.textVA = (u64)(uintptr_t)base;
  L.roVA = dataBase ? (u64)(uintptr_t)dataBase : L.textVA + size;
  L.relroVA = L.roVA + alignUp(o.rodata.n, 16);
  L.dataVA = L.roVA + roSize;
  L.bssVA = L.dataVA + alignUp(o.data.n, 16);
  L.loadVA = L.roVA;
  link(o, T, L);
  if (debug || o.ehSyms >= 0)
    buildElf(symfile, o, T, L, debug);
  if (o.ehSyms >= 0) {
    uintptr_t a = (uintptr_t)symfile.p;
    memcpy(&o.relro[(u32)o.ehSyms], &a, sizeof a);
  }
  pthread_jit_write_protect_np(0);
  if (o.text.n)
    memcpy(base, o.text.p, o.text.n);
  if (o.text.n)
    flushCode(base, o.text.n);
  pthread_jit_write_protect_np(1);
  if (o.rodata.n)
    memcpy(dataBase, o.rodata.p, o.rodata.n);
  if (o.relro.n)
    memcpy(dataBase + (L.relroVA - L.roVA), o.relro.p, o.relro.n);
  if (o.data.n)
    memcpy(dataBase + (L.dataVA - L.roVA), o.data.p, o.data.n);
  if (roSize && mprotect(dataBase, roSize, PROT_READ))
    fatal("cannot protect JIT rodata");
#else
  // writable and zeroed data stay read-write, the mapping is zeroed
  // PE: the imported functions' address words follow the data, x86-64's
  // unwind infos and function table follow those
  Vec<u8> xdata, pdata;
  u64 iatOff = textSize + roSize + rwSize, xdataOff = iatOff + sizeof(void*) * o.imports.n, pdataOff = xdataOff;
  if (T.pe && T.is64) {
    buildUnwind(xdata, pdata, o, 0, (u32)xdataOff);
    pdataOff = alignUp(xdataOff + xdata.n, 4);
  }
  size = pdataOff + pdata.n;
  if (!size)
    size = page;
  void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED)
    fatal("cannot map %llu bytes for JIT code", (unsigned long long)size);
  base = (u8*)p;
  L = layoutAt(o, (u64)(uintptr_t)base, page);
  L.iatVA = (u64)(uintptr_t)base + iatOff;
  o.iatSlot.resize(o.imports.n);
  for (u32 k = 0; k < o.imports.n; k++)
    o.iatSlot[k] = (u32)sizeof(void*) * k;
  link(o, T, L);
  // the unwinder of a frame table names the frames from the image's symbols
  if (debug || o.ehSyms >= 0)
    buildElf(symfile, o, T, L, debug);
  if (o.ehSyms >= 0) {
    uintptr_t a = (uintptr_t)symfile.p;
    memcpy(&o.relro[(u32)o.ehSyms], &a, sizeof a);
  }
  if (o.text.n)
    memcpy(base, o.text.p, o.text.n);
  if (o.rodata.n)
    memcpy(base + (L.roVA - L.textVA), o.rodata.p, o.rodata.n);
  if (o.relro.n)
    memcpy(base + (L.relroVA - L.textVA), o.relro.p, o.relro.n);
  if (o.data.n)
    memcpy(base + (L.dataVA - L.textVA), o.data.p, o.data.n);
  if (xdata.n)
    memcpy(base + xdataOff, xdata.p, xdata.n);
  if (pdata.n)
    memcpy(base + pdataOff, pdata.p, pdata.n);
#ifdef _WIN32
  bindImports(o, base + iatOff);
#endif
#ifdef _WIN64
  // the system unwinds through the code's frames by its function table
  if (pdata.n && RtlAddFunctionTable(base + pdataOff, pdata.n / PE_FUNCTION, (u64)(uintptr_t)base))
    funcTable = base + pdataOff;
#endif
  if (o.text.n)
    flushCode(base, o.text.n);
  if ((textSize && mprotect(base, textSize, PROT_READ | PROT_EXEC)) ||
      (roSize && mprotect(base + textSize, roSize, PROT_READ)))
    fatal("cannot protect JIT code");
#endif
  if (!debug)
    return;
  jit_code_entry* e = new jit_code_entry{__jit_debug_descriptor.first_entry, nullptr,
                                         (const char*)symfile.p, symfile.n};
  if (e->next_entry)
    e->next_entry->prev_entry = e;
  __jit_debug_descriptor.first_entry = e;
  entry = e;
  gdbNotify(e, JIT_REGISTER_FN);
}

JitImage::~JitImage() {
  if (entry) {
    jit_code_entry* e = (jit_code_entry*)entry;
    if (e->prev_entry)
      e->prev_entry->next_entry = e->next_entry;
    else
      __jit_debug_descriptor.first_entry = e->next_entry;
    if (e->next_entry)
      e->next_entry->prev_entry = e->prev_entry;
    gdbNotify(e, JIT_UNREGISTER_FN);
    delete e;
  }
#ifdef _WIN64
  if (funcTable)
    RtlDeleteFunctionTable(funcTable);
#endif
  if (dataBase)
    munmap(dataBase, dataSize);
  if (base)
    munmap(base, size);
}

// ELFv1 and IA-64 calls go through a function descriptor (entry, TOC or
// gp): rivr's ELFv2 code enters at its local entry point with r2 its TOC
// pointer (LS_GP); IA-64's rivr code needs no gp
#if (defined(__powerpc64__) && (!defined(_CALL_ELF) || _CALL_ELF == 1)) || defined(__ia64__)
// (the barrier hides the descriptor's origin: GCC's IA-64 backend turned a
// call through it into a direct call of its address)
template <class F>
static F fnPtr(void* d) {
  __asm__ volatile("" : "+r"(d)::"memory");
  return (F)d;
}
// the local entry point's offset in st_other (ELFv2 ABI, 3.4.1)
static void* entryOf(const JitImage& img, const Obj& o, u32 idx, void* desc[3]) {
  u32 k = o.funcs[idx].other >> 5 & 7;
  desc[0] = (u8*)img.func(o, idx) + ((1u << k) >> 2 << 2);
  desc[1] = (void*)(uintptr_t)img.L.textVA;
  desc[2] = nullptr;
  return desc;
}
#else
template <class F>
static F fnPtr(void* code) { return (F)code; }
static void* entryOf(const JitImage& img, const Obj& o, u32 idx, void* [3]) { return img.func(o, idx); }
#endif

// i386-windows: rivr's functions are stdcall
#if defined(_WIN32) && (defined(_M_IX86) || defined(__i386__))
#define JIT_CALL __stdcall
#else
#define JIT_CALL
#endif

template <class... A>
static i64 callMain(void* code, u8 retTy, bool is64, A... a) {
  if (retTy == IT_VOID) {
    fnPtr<void(JIT_CALL*)(A...)>(code)(a...);
    return 0;
  }
  if (retTy == IT_I64 && !is64)
    return fnPtr<long long(JIT_CALL*)(A...)>(code)(a...);
  return (i64)fnPtr<intptr_t(JIT_CALL*)(A...)>(code)(a...);
}

i64 jitCallMain(const JitImage& img, const Obj& o, u32 idx, u8 retTy, bool is64, bool args, intptr_t argc, char** argv) {
  void* desc[3];
  void* code = entryOf(img, o, idx, desc);
#if defined(_WIN32) && (defined(_M_IX86) || defined(__i386__))
  // the x87 at 64-bit precision, as the start code of an executable sets it
  _controlfp(_PC_64, _MCW_PC);
#endif
  return args ? callMain(code, retTy, is64, argc, argv) : callMain(code, retTy, is64);
}
