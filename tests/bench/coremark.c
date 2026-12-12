// rivr - benchmark of the CoreMark workloads (lib/coremark.rv, a
// port; no CoreMark scores) against EEMBC's C sources (tests/bench/coremark,
// bench.h's builds): each build must give EEMBC's known CRCs of the 2K
// performance and validation runs, and the C -O2 build's final CRC; then
// iterations per second of the performance run, median of BENCH_RUNS; argv[1] names
// the rivr build, argv[2] "c" adds the C rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"

#define DECL(p) void p##coremark_run(int16_t, int16_t, int16_t, uint32_t, uint16_t*);
DECL()
C_BUILDS(C_DECL)

typedef void (*Run)(int16_t, int16_t, int16_t, uint32_t, uint16_t*);
struct Impl { const char* name; Run run; };
#define IMPL(name, p) {name, p##coremark_run}
enum { ITER = 20000 };
static const uint16_t known[2][3] = {{0xe714, 0x1fd7, 0x8e3a}, {0xe3c1, 0x0747, 0x8d84}};

int main(int argc, char** argv) {
  struct Impl impls[NBUILDS] = {IMPL(argc > 1 ? argv[1] : "rivr", ), C_BUILDS(C_IMPL)};
  uint16_t ref[4], out[4];
  o2_coremark_run(0, 0, 0x66, 100, ref);
  int c = argc > 2 && !strcmp(argv[2], "c");
  for (int m = 0; m < (c ? NBUILDS : 1); m++)
    for (int v = 0; v < 2; v++) {
      impls[m].run(v ? 0x3415 : 0, v ? 0x3415 : 0, 0x66, 100, out);
      if (out[0] != known[v][0] || out[1] != known[v][1] || out[2] != known[v][2] || (!v && out[3] != ref[3])) {
        fprintf(stderr, "%s: CRCs %04x %04x %04x %04x\n", impls[m].name, out[0], out[1], out[2], out[3]);
        return 1;
      }
    }
  if (c) printf("%-22s %10s  (CoreMark workloads, a port: no CoreMark scores)\n", "", "iter/s");
  for (int m = 0; m < (c ? NBUILDS : 1); m++) {
    struct Timing t = MEASURE(ITER, n, TIMED(impls[m].run(0, 0, 0x66, n, out)));
    printf("%-22s %10.0f\n", impls[m].name, 1 / t.seconds);
    stats(&t, 1);
  }
  return 0;
}
