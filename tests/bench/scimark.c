// rivr - SciMark 2.0 benchmark (lib/scimark.rv) against its C
// kernels (tests/bench/scimark, bench.h's builds) on the default problems:
// FFT of 1024, SOR 100 x 100, Monte Carlo, sparse 1000 x 1000 with 5000
// nonzeros, LU 100 x 100; MFLOPS by SciMark's counts, median of BENCH_RUNS
// samples, and the composite (their mean). The input data
// comes from the C generator; each build's results must equal the C -O2
// build's within 1e-10 (C builds may contract into fused multiply-adds);
// argv[1] names the rivr build, argv[2] "c" adds the C rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"
#include <math.h>

typedef struct { int m[17], seed, i, j, haveRange; double left, right, width; } Rnd;

// sizes and counts ptrdiff_t in both, rivr's isize
#define DECLN(p, fft, inv, sor, mc, sp, lu, copy) \
  void p##fft(ptrdiff_t, double*); void p##inv(ptrdiff_t, double*); \
  void p##sor(ptrdiff_t, ptrdiff_t, double, double**, ptrdiff_t); double p##mc(ptrdiff_t); \
  void p##sp(ptrdiff_t, double*, double*, int*, int*, double*, ptrdiff_t); \
  int p##lu(ptrdiff_t, ptrdiff_t, double**, int*); void p##copy(ptrdiff_t, ptrdiff_t, double**, double**);
DECLN(, fft_transform, fft_inverse, sor_execute, montecarlo_integrate, sparse_matmult, lu_factor, array2d_copy)
#define DECL(p) DECLN(p, FFT_transform, FFT_inverse, SOR_execute, MonteCarlo_integrate, SparseCompRow_matmult, LU_factor, \
                      Array2D_double_copy)
C_BUILDS(C_DECL)
Rnd* o2_new_Random_seed(int);
double o2_Random_nextDouble(Rnd*);

struct Impl {
  const char* name;
  void (*fft)(ptrdiff_t, double*);
  void (*inv)(ptrdiff_t, double*);
  void (*sor)(ptrdiff_t, ptrdiff_t, double, double**, ptrdiff_t);
  double (*mc)(ptrdiff_t);
  void (*sp)(ptrdiff_t, double*, double*, int*, int*, double*, ptrdiff_t);
  int (*lu)(ptrdiff_t, ptrdiff_t, double**, int*);
  void (*copy)(ptrdiff_t, ptrdiff_t, double**, double**);
};
#define IMPLN(name, p, a, b, c, d, e, f, g) {name, p##a, p##b, p##c, p##d, p##e, p##f, p##g}
#define IMPL(name, p) IMPLN(name, p, FFT_transform, FFT_inverse, SOR_execute, MonteCarlo_integrate, \
                            SparseCompRow_matmult, LU_factor, Array2D_double_copy)

enum { FFTN = 1024, SORN = 100, SPN = 1000, SPNZ = 5000, LUN = 100 };
static double fft0[2 * FFTN], fftx[2 * FFTN], sor0[SORN * SORN], sorg[SORN * SORN], spx[SPN], spy[SPN], spval[SPNZ];
static double lua[LUN * LUN], lulu[LUN * LUN];
static double *sorRows[SORN], *luA[LUN], *luLU[LUN];
static int spcol[SPNZ], sprow[SPN + 1], pivot[LUN];
// cycles per run, then SciMark's flops of one cycle
static const int cycles[] = {2000, 1000, 4000000, 4000, 200};
enum { KERNELS = COUNT(cycles) };

static double flops(int k) {
  double n = FFTN, logn = 10;
  switch (k) {
  case 0: return (5.0 * n - 2) * logn + 2 * (n + 1);
  case 1: return (SORN - 1.0) * (SORN - 1.0) * 6.0;
  case 2: return 4.0;
  case 3: return (double)(SPNZ / SPN * SPN) * 2.0;
  default: return 2.0 * LUN * LUN * LUN / 3.0;
  }
}

// one run of kernel k: cycles c
static double run(const struct Impl* m, int k, int c) {
  double r = 0;
  switch (k) {
  case 0:
    for (int i = 0; i < c; i++) { m->fft(2 * FFTN, fftx); m->inv(2 * FFTN, fftx); }
    break;
  case 1:
    memcpy(sorg, sor0, sizeof sorg);
    m->sor(SORN, SORN, 1.25, sorRows, c);
    break;
  case 2: r = m->mc(c); break;
  case 3: m->sp(SPN, spy, spval, sprow, spcol, spx, c); break;
  default:
    // LU swaps row pointers; each run starts from the rows in order (the
    // cycles keep the permutation, as SciMark's harness does)
    for (int i = 0; i < LUN; i++) luLU[i] = &lulu[LUN * i];
    for (int i = 0; i < c; i++) { m->copy(LUN, LUN, luLU, luA); m->lu(LUN, LUN, luLU, pivot); }
    break;
  }
  return r;
}

static int near(const double* a, const double* b, int n) {
  for (int i = 0; i < n; i++)
    if (fabs(a[i] - b[i]) > 1e-10 * (1 + fabs(b[i]))) return 0;
  return 1;
}

static const char* const kernels[5] = {"FFT", "SOR", "Monte Carlo", "sparse", "LU"};
// the kernel where m does not compute what ref does on one cycle, -1 if none
static int differs(const struct Impl* m, const struct Impl* ref) {
  static double a[2 * FFTN], b[SORN * SORN];
  memcpy(fftx, fft0, sizeof fftx);
  ref->fft(2 * FFTN, fftx);
  memcpy(a, fftx, sizeof a);
  memcpy(fftx, fft0, sizeof fftx);
  m->fft(2 * FFTN, fftx);
  if (!near(fftx, a, 2 * FFTN)) return 0;
  run(ref, 1, 10);
  memcpy(b, sorg, sizeof b);
  run(m, 1, 10);
  if (!near(sorg, b, SORN * SORN)) return 1;
  // as doubles: x87 returns may carry 80-bit bits beyond them
  volatile double mc = run(m, 2, 100000), mcref = run(ref, 2, 100000);
  if (mc != mcref) return 2;
  run(ref, 3, 1);
  memcpy(a, spy, sizeof spy);
  run(m, 3, 1);
  if (!near(spy, a, SPN)) return 3;
  run(ref, 4, 1);
  memcpy(b, lulu, sizeof lulu);
  run(m, 4, 1);
  return near(lulu, b, LUN * LUN) ? -1 : 4;
}

int main(int argc, char** argv) {
  struct Impl impls[NBUILDS] = {
    IMPLN(argc > 1 ? argv[1] : "rivr", , fft_transform, fft_inverse, sor_execute, montecarlo_integrate, sparse_matmult,
          lu_factor, array2d_copy),
    C_BUILDS(C_IMPL)};
  // SciMark's data in its order, from its generator
  Rnd* R = o2_new_Random_seed(101010);
  for (int i = 0; i < 2 * FFTN; i++) fft0[i] = o2_Random_nextDouble(R);
  for (int i = 0; i < SORN * SORN; i++) sor0[i] = o2_Random_nextDouble(R);
  for (int i = 0; i < SPN; i++) spx[i] = o2_Random_nextDouble(R);
  int nr = SPNZ / SPN;
  for (int i = 0; i < nr * SPN; i++) spval[i] = o2_Random_nextDouble(R);
  sprow[0] = 0;
  for (int r = 0; r < SPN; r++) {
    int step = r / nr < 1 ? 1 : r / nr;
    sprow[r + 1] = sprow[r] + nr;
    for (int i = 0; i < nr; i++) spcol[sprow[r] + i] = i * step;
  }
  for (int i = 0; i < LUN * LUN; i++) lua[i] = o2_Random_nextDouble(R);
  for (int i = 0; i < SORN; i++) sorRows[i] = &sorg[SORN * i];
  for (int i = 0; i < LUN; i++) { luA[i] = &lua[LUN * i]; luLU[i] = &lulu[LUN * i]; }
  int c = argc > 2 && !strcmp(argv[2], "c");
  for (int m = 0; m < (c ? NBUILDS : 1); m++)
    if (m != REF && differs(&impls[m], &impls[REF]) >= 0) {
      fprintf(stderr, "%s: %s differs from %s\n", impls[m].name, kernels[differs(&impls[m], &impls[REF])], impls[REF].name);
      return 1;
    }
  if (c) printf("%-22s %8s %8s %8s %8s %8s %9s  (MFLOPS)\n", "", "FFT", "SOR", "MC", "sparse", "LU", "composite");
  for (int m = 0; m < (c ? NBUILDS : 1); m++) {
    printf("%-22s", impls[m].name);
    double sum = 0;
    struct Timing times[KERNELS];
    for (int k = 0; k < KERNELS; k++) {
      times[k] = MEASURE(cycles[k], n, (memcpy(fftx, fft0, sizeof fftx),
                                        TIMED(sink = (int64_t)run(&impls[m], k, n))));
      double mf = flops(k) / times[k].seconds / 1e6;
      sum += mf;
      printf(" %8.0f", mf);
    }
    printf(" %9.0f\n", sum / KERNELS);
    STATS(times);
  }
  return 0;
}
