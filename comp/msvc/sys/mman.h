// rivr - anonymous mappings of <sys/mman.h> on Windows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>

extern "C" {
__declspec(dllimport) void* __stdcall VirtualAlloc(void*, size_t, unsigned long, unsigned long);
__declspec(dllimport) int __stdcall VirtualProtect(void*, size_t, unsigned long, unsigned long*);
__declspec(dllimport) int __stdcall VirtualFree(void*, size_t, unsigned long);
}

enum { PROT_READ = 1,
       PROT_WRITE = 2,
       PROT_EXEC = 4,
       MAP_PRIVATE = 2,
       MAP_ANONYMOUS = 0x20 };
#define MAP_FAILED ((void*)-1)
// Windows' constants (memoryapi.h)
enum { WIN_MEM_COMMIT = 0x1000,
       WIN_MEM_RESERVE = 0x2000,
       WIN_MEM_RELEASE = 0x8000,
       WIN_PAGE_READONLY = 2,
       WIN_PAGE_READWRITE = 4,
       WIN_PAGE_EXECUTE_READ = 0x20 };

// read-write, anonymous and zeroed, as the JIT asks for
inline void* mmap(void*, size_t n, int, int, int, long) {
  void* p = VirtualAlloc(nullptr, n, WIN_MEM_COMMIT | WIN_MEM_RESERVE, WIN_PAGE_READWRITE);
  return p ? p : MAP_FAILED;
}
inline int mprotect(void* p, size_t n, int prot) {
  unsigned long old;
  unsigned long to = prot & PROT_EXEC ? WIN_PAGE_EXECUTE_READ : prot & PROT_WRITE ? WIN_PAGE_READWRITE
                                                                                  : WIN_PAGE_READONLY;
  return VirtualProtect(p, n, to, &old) ? 0 : -1;
}
inline int munmap(void* p, size_t) { return VirtualFree(p, 0, WIN_MEM_RELEASE) ? 0 : -1; }
