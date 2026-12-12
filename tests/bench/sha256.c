// rivr - SHA-256 benchmark: lib/std/crypto/sha.rv as an object against the
// same algorithm in C (sha256k.c by cc -O2 and, with BENCH_TCC, tcc);
// checks first that all digests agree with the C reference; argv[1] MiB of
// data (64), argv[2] the sample count (BENCH_RUNS, 3)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "timing.h"

// rivr
void sha256_init(uint32_t* h);
void sha256_blocks(uint32_t* h, const uint8_t* p, ptrdiff_t n);
void sha256(const uint8_t* p, ptrdiff_t n, uint8_t* out);

// the portable C reference (sha256k.c) by the C compiler, with BENCH_TCC by tcc
void o2_c_blocks(uint32_t* h, const uint8_t* p, ptrdiff_t n);
void t_c_blocks(uint32_t* h, const uint8_t* p, ptrdiff_t n);

typedef void (*BlocksFn)(uint32_t*, const uint8_t*, ptrdiff_t);

// one-shot hash over a blocks function, padding as in FIPS 180-4 5.1.1
static void hashWith(BlocksFn fn, const uint8_t* p, size_t n, uint8_t* out) {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  size_t full = n / 64, r = n % 64, len = r < 56 ? 64 : 128;
  uint8_t tail[128] = {0};
  fn(h, p, (ptrdiff_t)full);
  memcpy(tail, p + full * 64, r);
  tail[r] = 0x80;
  for (int i = 0; i < 8; i++) tail[len - 1 - i] = (uint8_t)((uint64_t)n * 8 >> (i * 8));
  fn(h, tail, (ptrdiff_t)(len / 64));
  for (int i = 0; i < 32; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - i % 4 * 8));
}

static void rivrHash(const uint8_t* p, size_t n, uint8_t* out) { sha256(p, (ptrdiff_t)n, out); }
static void rivrBlocksHash(const uint8_t* p, size_t n, uint8_t* out) { hashWith(sha256_blocks, p, n, out); }
static void cHash(const uint8_t* p, size_t n, uint8_t* out) { hashWith(o2_c_blocks, p, n, out); }
#ifdef BENCH_TCC
static void tccHash(const uint8_t* p, size_t n, uint8_t* out) { hashWith(t_c_blocks, p, n, out); }
#endif

typedef void (*HashFn)(const uint8_t*, size_t, uint8_t*);
static const struct { const char* name; HashFn fn; } impls[] = {
  {"rivr", rivrHash}, {"rivr blocks", rivrBlocksHash}, {"C cc", cHash},
#ifdef BENCH_TCC
  {"C tcc", tccHash},
#endif
};
enum { NIMPL = sizeof impls / sizeof impls[0] };

int main(int argc, char** argv) {
  size_t size = (argc > 1 ? strtoull(argv[1], NULL, 0) : 64) << 20;
  if (argc > 2 && setenv("BENCH_RUNS", argv[2], 1)) { perror("setenv"); return 1; }
  if (!size) { fprintf(stderr, "empty SHA-256 input\n"); return 1; }
  uint8_t* buf = (uint8_t*)malloc(size);
  if (!buf) { perror("malloc"); return 2; }
  uint64_t x = 0x9e3779b97f4a7c15ull;
  for (size_t i = 0; i < size; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; buf[i] = (uint8_t)x; }

  // the C reference against FIPS 180-2 appendix B.1 and B.2
  static const struct { const char* msg; uint8_t d[32]; } kat[] = {
    {"abc", {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
             0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad}},
    {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
     {0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8, 0xe5, 0xc0, 0x26, 0x93, 0x0c, 0x3e, 0x60, 0x39,
      0xa3, 0x3c, 0xe4, 0x59, 0x64, 0xff, 0x21, 0x67, 0xf6, 0xec, 0xed, 0xd4, 0x19, 0xdb, 0x06, 0xc1}},
  };
  for (size_t i = 0; i < sizeof kat / sizeof kat[0]; i++) {
    uint8_t d[32];
    cHash((const uint8_t*)kat[i].msg, strlen(kat[i].msg), d);
    if (memcmp(d, kat[i].d, 32)) { fprintf(stderr, "C reference: wrong digest of \"%s\"\n", kat[i].msg); return 1; }
  }

  // every length up to 1 KiB at varying offsets, then the whole buffer
  int bad = 0;
  for (size_t n = 0; n <= 1024 + 1 && !bad; n++) {
    size_t len = n <= 1024 ? n : size;
    const uint8_t* p = n <= 1024 ? buf + n * 37 % 4096 : buf;
    uint8_t want[32], got[32];
    cHash(p, len, want);
    for (int k = 0; k < NIMPL; k++) {
      impls[k].fn(p, len, got);
      if (memcmp(want, got, 32)) { fprintf(stderr, "%s: wrong digest for %zu bytes\n", impls[k].name, len); bad = 1; }
    }
  }
  if (bad) return 1;
  printf("digests agree for 0..1024 bytes and %zu MiB\n", size >> 20);

  struct Timing times[NIMPL];
  for (int k = 0; k < NIMPL; k++) {
    uint8_t d[32];
    times[k] = REPEAT(1, impls[k].fn(buf, size, d));
  }
  printf("%-12s %10s %10s %8s %10s %9s\n", "impl", "MB/s", "ns/block", "vs C", timeLabel(), "spread %");
  for (int k = 0; k < NIMPL; k++) {
    double t = times[k].seconds;
    printf("%-12s %10.1f %10.1f %7.2fx %10.1f %9.1f\n", impls[k].name, size / t * 1e-6, t * 1e9 / (size / 64.0),
           times[2].seconds / t, t * times[k].count * 1e3, times[k].spread);
  }
  free(buf);
  return 0;
}
