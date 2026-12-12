// rivr - C calling a rivr shared object (tests/shared/lib.rv), linked
// with it or, with -DDL, loaded by dlopen
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#define FUNCS(X) \
  X(int64_t, apply, (int64_t, int64_t)) \
  X(int64_t, applyPtr, (int64_t)) \
  X(int64_t, bump, (int64_t)) \
  X(int64_t, viaPtr, (void)) \
  X(bool, same, (int64_t*)) \
  X(double, scaled, (double)) \
  X(unsigned char, letter, (int64_t)) \
  X(int32_t, tableSum, (void)) \
  X(int64_t, classify, (int64_t, int64_t))

#ifdef DL
#ifdef _WIN32
// a DLL (i386: rivr's functions are stdcall, cl /Gz)
#include <windows.h>
#define dlopen(path, how) ((void*)LoadLibraryA(path))
#define dlsym(h, s) ((void*)GetProcAddress((HMODULE)(h), s))
#define dlerror() "not found"
#else
#include <dlfcn.h>
#endif
#define FPTR(t, n, a) static t (*n) a;
FUNCS(FPTR)
static int64_t* counterp;
static int64_t** counterPtrp;
static const char* const* namep;
static double* factorp;
static int32_t* tablep;
#define counter (*counterp)
#define counterPtr (*counterPtrp)
#define name (*namep)
#define factor (*factorp)
#define table tablep
static void* need(void* h, const char* s) {
  void* p = dlsym(h, s);
  if (!p) { printf("dlsym %s: %s\n", s, dlerror()); return NULL; }
  return p;
}
#else
#define FDECL(t, n, a) t n a;
FUNCS(FDECL)
extern int64_t counter;
extern int64_t* counterPtr;
extern const char* const name;
extern double factor;
extern int32_t table[4];
#endif

int main(int argc, char** argv) {
#ifdef DL
  void* h = dlopen(argc > 1 ? argv[1] : "./libshared.so", RTLD_NOW);
  if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
#define FLOAD(t, n, a) if (!(*(void**)&n = need(h, #n))) return 1;
  FUNCS(FLOAD)
  if (!(counterp = need(h, "counter")) || !(counterPtrp = need(h, "counterPtr")) || !(namep = need(h, "name")) ||
      !(factorp = need(h, "factor")) || !(tablep = need(h, "table")))
    return 1;
#else
  (void)argc; (void)argv;
#endif
  printf("%lld %lld %lld\n", (long long)apply(0, 21), (long long)apply(1, 7), (long long)apply(2, 5));
  printf("%lld\n", (long long)applyPtr(6));
  counter = 37;
  long long b = bump(5);
  printf("%lld %lld %lld\n", b, (long long)counter, (long long)viaPtr());
  *counterPtr = 3;
  printf("%lld %d\n", (long long)counter, same(&counter));
  printf("%g %c%c %d\n", scaled(2.0), letter(0), letter(3), tableSum());
  table[2] = 30;
  factor = 4.0;
  printf("%d %g\n", tableSum(), scaled(1.0));
  printf("%s %lld %lld %lld\n", name, (long long)classify(3, 2), (long long)classify(9, 0), (long long)classify(6, 1));
  return 0;
}
