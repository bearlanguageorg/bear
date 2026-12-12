// rivr - LINPACK benchmark (lib/linpack.rv) against netlib's C code
// (tests/bench/linpackk.c, bench.h's builds): MFLOPS of dgefa and dgesl,
// rolled and unrolled, on the original 100 x 100 system (lda 200) and on
// 500 x 500 (lda 1000), median of BENCH_RUNS; each build's solution must be all ones
// within 1e-9 (C builds may contract into fused multiply-adds, so the bits
// differ); argv[1] names the rivr build, argv[2] "c" adds the C rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"
#include <math.h>

// sizes and indices ptrdiff_t in both, rivr's isize
#define DECL(p) \
  void p##matgen(double*, ptrdiff_t, ptrdiff_t, double*, double*); \
  void p##dgefa(double*, ptrdiff_t, ptrdiff_t, int*, int*, int); \
  void p##dgesl(double*, ptrdiff_t, ptrdiff_t, int*, double*, int, int);
DECL()
C_BUILDS(C_DECL)

struct Impl {
  const char* name;
  void (*matgen)(double*, ptrdiff_t, ptrdiff_t, double*, double*);
  void (*dgefa)(double*, ptrdiff_t, ptrdiff_t, int*, int*, int);
  void (*dgesl)(double*, ptrdiff_t, ptrdiff_t, int*, double*, int, int);
};
#define IMPL(name, p) {name, p##matgen, p##dgefa, p##dgesl}

static double a[1000 * 1000], b[1000];
static int ipvt[1000];

// seconds of dgefa and dgesl for reps solves of n x n, the largest error
static double solve(const struct Impl* m, int lda, int n, int roll, int reps, double* err) {
  double t = 0, norma;
  int info;
  for (int r = 0; r < reps; r++) {
    m->matgen(a, lda, n, b, &norma);
    double t0 = now();
    m->dgefa(a, lda, n, ipvt, &info, roll);
    m->dgesl(a, lda, n, ipvt, b, 0, roll);
    t += now() - t0;
  }
  *err = 0;
  for (int i = 0; i < n; i++)
    if (fabs(b[i] - 1.0) > *err) *err = fabs(b[i] - 1.0);
  return t;
}

int main(int argc, char** argv) {
  struct Impl impls[NBUILDS] = {IMPL(argc > 1 ? argv[1] : "rivr", ), C_BUILDS(C_IMPL)};
  static const int sizes[][3] = {{200, 100, 400}, {1000, 500, 6}};  // lda, n, solves per run
  int c = argc > 2 && !strcmp(argv[2], "c");
  for (int m = 0; m < (c ? NBUILDS : 1); m++)
    for (size_t s = 0; s < COUNT(sizes); s++)
      for (int roll = 1; roll >= 0; roll--) {
        double err;
        solve(&impls[m], sizes[s][0], sizes[s][1], roll, 1, &err);
        if (err > 1e-9) {
          fprintf(stderr, "%s: solution off by %g\n", impls[m].name, err);
          return 1;
        }
      }
  if (c) printf("%-22s %8s %8s %8s %8s  (MFLOPS)\n", "", "100", "100-u", "500", "500-u");
  for (int m = 0; m < (c ? NBUILDS : 1); m++) {
    printf("%-22s", impls[m].name);
    struct Timing times[2 * COUNT(sizes)];
    int k = 0;
    for (size_t s = 0; s < COUNT(sizes); s++)
      for (int roll = 1; roll >= 0; roll--) {
        int lda = sizes[s][0], n = sizes[s][1], reps = sizes[s][2];
        double err, ops = (2.0 * n * n * n) / 3.0 + 2.0 * n * n;
        times[k] = MEASURE(reps, count, solve(&impls[m], lda, n, roll, count, &err));
        printf(" %8.0f", ops / times[k++].seconds / 1e6);
      }
    printf("\n");
    STATS(times);
  }
  return 0;
}
