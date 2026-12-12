// rivr - benchmark of the UTF-8 kernels (lib/utf8.rv) against the
// same loops in C (bench.h): checks that all agree on the data, then
// prints MB/s, median throughput over 1 MiB buffers; argv[1] is the rivr
// build's name, with argv[2] "c" also the C rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"

#define DECL(p) \
  ptrdiff_t p##utf8_ascii(const uint8_t*, ptrdiff_t); \
  ptrdiff_t p##utf8_count(const uint8_t*, ptrdiff_t); \
  void p##utf8_lead(uint8_t*, const uint8_t*, ptrdiff_t); \
  void p##latin1_utf16(uint16_t*, const uint8_t*, ptrdiff_t); \
  ptrdiff_t p##utf8_valid(const uint8_t*, ptrdiff_t);
DECL()
C_BUILDS(C_DECL)

struct Impl {
  const char* name;
  ptrdiff_t (*ascii)(const uint8_t*, ptrdiff_t);
  ptrdiff_t (*count)(const uint8_t*, ptrdiff_t);
  void (*lead)(uint8_t*, const uint8_t*, ptrdiff_t);
  void (*latin1)(uint16_t*, const uint8_t*, ptrdiff_t);
  ptrdiff_t (*valid)(const uint8_t*, ptrdiff_t);
};
#define IMPL(name, p) {name, p##utf8_ascii, p##utf8_count, p##utf8_lead, p##latin1_utf16, p##utf8_valid}

enum { N = 1 << 20, REPS = 64, KERNELS = 6 };
static uint8_t ascii[N], mixed[N], out8[N];
static uint16_t out16[N];
// mostly ASCII, an eighth 2-byte, a sixteenth each 3 and 4-byte characters
static void fill(void) {
  for (int i = 0; i < N; i++) ascii[i] = 0x20 + rnd() % 95;
  int n = 0;
  while (n + 4 <= N) {
    uint32_t r = rnd(), k = r % 16, cp = 0x20 + (r >> 8) % 95;
    if (k == 12 || k == 13) cp = 0x80 + (r >> 8) % 0x780;
    if (k == 14) { cp = 0x800 + (r >> 8) % 0xf800; if (cp >= 0xd800 && cp <= 0xdfff) cp -= 0x800; }
    if (k == 15) cp = 0x10000 + (r >> 8) % 0x100000;
    if (cp < 0x80) mixed[n++] = cp;
    else if (cp < 0x800) { mixed[n++] = 0xc0 | cp >> 6; mixed[n++] = 0x80 | (cp & 0x3f); }
    else if (cp < 0x10000) { mixed[n++] = 0xe0 | cp >> 12; mixed[n++] = 0x80 | (cp >> 6 & 0x3f); mixed[n++] = 0x80 | (cp & 0x3f); }
    else {
      mixed[n++] = 0xf0 | cp >> 18; mixed[n++] = 0x80 | (cp >> 12 & 0x3f);
      mixed[n++] = 0x80 | (cp >> 6 & 0x3f); mixed[n++] = 0x80 | (cp & 0x3f);
    }
  }
  while (n < N) mixed[n++] = 0x41;
}

static void run(const struct Impl* m, int k) {
  switch (k) {
  case 0: sink = m->ascii(ascii, N); break;
  case 1: sink = m->count(mixed, N); break;
  case 2: m->lead(out8, mixed, N); break;
  case 3: m->latin1(out16, mixed, N); break;
  case 4: sink = m->valid(ascii, N); break;
  default: sink = m->valid(mixed, N); break;
  }
}

// the kernel whose results differ, null if all agree
static const char* differs(const struct Impl* a, const struct Impl* b) {
  static uint8_t o8[N];
  static uint16_t o16[N];
  if (a->ascii(ascii, N) != b->ascii(ascii, N) || a->ascii(mixed, N) != b->ascii(mixed, N)) return "ascii";
  if (a->count(mixed, N) != b->count(mixed, N)) return "count";
  if (a->valid(ascii, N) != b->valid(ascii, N) || a->valid(mixed, N) != b->valid(mixed, N) ||
      a->valid(mixed, N - 1) != b->valid(mixed, N - 1))
    return "valid";
  a->lead(out8, mixed, N);
  b->lead(o8, mixed, N);
  if (memcmp(out8, o8, N)) return "lead";
  a->latin1(out16, mixed, N);
  b->latin1(o16, mixed, N);
  return memcmp(out16, o16, sizeof o16) ? "latin1" : NULL;
}

int main(int argc, char** argv) {
  struct Impl impls[NBUILDS] = {IMPL(argc > 1 ? argv[1] : "rivr", ), C_BUILDS(C_IMPL)};
  fill();
  for (int m = 1; m < NBUILDS; m++)
    if (differs(&impls[0], &impls[m])) {
      fprintf(stderr, "%s: %s differs from %s\n", impls[0].name, differs(&impls[0], &impls[m]), impls[m].name);
      return 1;
    }
  int all = argc > 2 && !strcmp(argv[2], "c");
  if (all) printf("%-22s %8s %8s %8s %8s %8s %8s  (MB/s)\n", "", "ascii", "count", "lead", "latin1", "valid-a", "valid-m");
  for (int m = 0; m < (all ? NBUILDS : 1); m++) {
    printf("%-22s", impls[m].name);
    struct Timing times[KERNELS];
    for (int k = 0; k < KERNELS; k++) {
      times[k] = REPEAT(REPS, run(&impls[m], k));
      printf(" %8.0f", (double)N / times[k].seconds / 1e6);
    }
    printf("\n");
    STATS(times);
  }
  return 0;
}
