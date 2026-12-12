// rivr - benchmark of the half precision layer (lib/nn16.rv) against the
// same loops in C (bench.h, _Float16; without it, BENCH_NOC, rivr only):
// checks that the outputs agree within 2 f16 ulps (relative 2^-9; f32 sums
// contracted or not, libm's expf and tanhf; products near 0 within 2^-14), then prints MFLOPS of the
// products and Melem/s of the vector kernels; f16 values as their bits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"
#include <math.h>

typedef uint16_t h;
#define DECL(p) \
  void p##matvec(h*, const h*, const h*, ptrdiff_t, ptrdiff_t); \
  void p##matmul(h*, const h*, const h*, ptrdiff_t); \
  void p##relu(h*, const h*, ptrdiff_t); \
  void p##gelu(h*, const h*, ptrdiff_t); \
  void p##softmax(h*, const h*, ptrdiff_t);
DECL()
C_BUILDS(C_DECL)

struct Impl {
  const char* name;
  void (*matvec)(h*, const h*, const h*, ptrdiff_t, ptrdiff_t);
  void (*matmul)(h*, const h*, const h*, ptrdiff_t);
  void (*relu)(h*, const h*, ptrdiff_t);
  void (*gelu)(h*, const h*, ptrdiff_t);
  void (*softmax)(h*, const h*, ptrdiff_t);
};
#define IMPL(name, p) {name, p##matvec, p##matmul, p##relu, p##gelu, p##softmax}

enum { MV = 256, MM = 64, N = 4096, KERNELS = 5 };
static const int reps[KERNELS] = {2000, 200, 2000, 200, 200};
static const double work[KERNELS] = {2.0 * MV * MV, 2.0 * MM * MM * MM, N, N, N};
static h w[MV * MV], x[N], out[N], ref[N];

static h rndh(int emax) { return (rnd() & 0x83ff) | (10 + rnd() % (emax - 9)) << 10; }

static float tof(h b) {
  int e = b >> 10 & 31, m = b & 1023;
  float v = e ? ldexpf(1024 + m, e - 25) : ldexpf(m, -24);
  return b >> 15 ? -v : v;
}

static void run(const struct Impl* m, int k, h* o) {
  switch (k) {
  case 0: m->matvec(o, w, x, MV, MV); break;
  case 1: m->matmul(o, w, w + MM * MM, MM); break;
  case 2: m->relu(o, x, N); break;
  case 3: m->gelu(o, x, N); break;
  default: m->softmax(o, x, N); break;
  }
}

int main(int argc, char** argv) {
  struct Impl impls[NBUILDS] = {IMPL(argc > 1 ? argv[1] : "rivr", ), C_BUILDS(C_IMPL)};
  // weights in +-[2^-5, 1), activations in +-[2^-5, 8)
  for (int i = 0; i < MV * MV; i++) w[i] = rndh(14);
  for (int i = 0; i < N; i++) x[i] = rndh(17);
  for (int k = 0; k < KERNELS; k++)
    for (int m = 1; m < NBUILDS; m++) {
      run(&impls[0], k, out);
      run(&impls[m], k, ref);
      for (int i = 0; i < (k == 1 ? MM * MM : k == 0 ? MV : N); i++) {
        float a = tof(out[i]), b = tof(ref[i]);
        if (fabsf(a - b) > fmaxf(fabsf(b) * 0x1p-9f, k < 2 ? 0x1p-14f : 0x1p-23f)) {
          fprintf(stderr, "%s: kernel %d differs from %s at %d: %g %g\n", impls[0].name, k, impls[m].name, i, a, b);
          return 1;
        }
      }
    }
  int c = argc > 2 && !strcmp(argv[2], "c");
  if (c)
    printf("%-22s %8s %8s %8s %8s %8s  (MFLOPS mv mm, Melem/s)\n", "", "matvec", "matmul", "relu", "gelu", "softmax");
#ifdef BENCH_NOC
  if (c) printf("%-22s n/a (no _Float16)\n", "C");
#endif
  for (int m = 0; m < (c ? NBUILDS : 1); m++) {
    struct Timing times[KERNELS];
    printf("%-22s", impls[m].name);
    for (int k = 0; k < KERNELS; k++) {
      times[k] = REPEAT(reps[k], run(&impls[m], k, out));
      printf(" %8.0f", work[k] / times[k].seconds / 1e6);
    }
    printf("\n");
    STATS(times);
  }
  return 0;
}
