// rivr - benchmark of Adler-32 (lib/adler32.rv) against the same
// loops in C (bench.h) and zlib's adler32: checks that all agree, then
// prints MB/s over 1 MiB buffers; argv[1] names the rivr build, argv[2] "c" adds
// the C rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"
#include <zlib.h>

#define DECL(p) \
  uint32_t p##adler32_bytes(uint32_t, const uint8_t*, ptrdiff_t); \
  uint32_t p##adler32_sums(uint32_t, const uint8_t*, ptrdiff_t);
DECL()
C_BUILDS(C_DECL)

typedef uint32_t (*Fn)(uint32_t, const uint8_t*, ptrdiff_t);
struct Impl { const char* name; Fn bytes, sums; };
#define IMPL(name, p) {name, p##adler32_bytes, p##adler32_sums}
enum { N = 1 << 20, REPS = 64 };
static uint8_t data[N];

static uint32_t zlibAdler(uint32_t a, const uint8_t* p, ptrdiff_t n) { return (uint32_t)adler32(a, p, (uInt)n); }

static void row(const char* name, Fn classic, Fn sums) {
  printf("%-22s", name);
  Fn f[] = {classic, sums};
  struct Timing times[COUNT(f)];
  int n = 0;
  for (size_t k = 0; k < COUNT(f); k++) {
    if (!f[k]) { printf(" %8s", "-"); continue; }
    times[n] = REPEAT(REPS, sink = f[k](1, data, N));
    printf(" %8.0f", (double)N / times[n++].seconds / 1e6);
  }
  printf("\n");
  stats(times, n);
}

int main(int argc, char** argv) {
  for (int i = 0; i < N; i++) data[i] = rnd() >> 8;
  uint32_t want = zlibAdler(1, data, N);
  struct Impl impls[NBUILDS + 1] = {IMPL(argc > 1 ? argv[1] : "rivr", ), C_BUILDS(C_IMPL) {"zlib", zlibAdler, 0}};
  for (int m = 0; m < NBUILDS; m++)
    for (int k = 0; k < 2; k++) {
      Fn f = k ? impls[m].sums : impls[m].bytes;
      if (f(1, data, N) == want && f(1, data + 3, N - 7) == zlibAdler(1, data + 3, N - 7)) continue;
      fprintf(stderr, "adler32: %s %s differs from zlib\n", impls[m].name, k ? "sums" : "bytes");
      return 1;
    }
  int c = argc > 2 && !strcmp(argv[2], "c");
  if (c) printf("%-22s %8s %8s  (MB/s)\n", "", "bytes", "sums");
  for (int m = 0; m < (c ? NBUILDS + 1 : 1); m++) row(impls[m].name, impls[m].bytes, impls[m].sums);
  return 0;
}
