// rivr - benchmark of Martin Richards' benchmark (lib/richards.rv,
// virtual member functions) against the same classes in C++
// (tests/bench/richardsk.cpp, bench.h's builds): every build must give the
// packet and hold counts of the C version for 10000 and 1000000 idle task
// runs; then milliseconds per 1000000 runs, median of BENCH_RUNS; argv[1] names the
// rivr build, argv[2] "c" adds the C++ rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"

#ifdef BENCH_SCALAR
#define CXX_BUILDS(X) X(o2_, "C++ -O2") X(o3_, "C++ -O3 -march=native")
#else
#define CXX_BUILDS(X) X(s_, "C++ -O2 scalar") X(o2_, "C++ -O2") X(o3_, "C++ -O3 -march=native")
#endif
#define DECL(p) void p##richards(int64_t, int64_t*);
DECL()
CXX_BUILDS(C_DECL)

typedef void (*Run)(int64_t, int64_t*);
#define CXX_NAME(p, name) name,
#define CXX_RUN(p, name) p##richards,
enum { RUNS = 1 CXX_BUILDS(C_ONE) };
static const int64_t known[2][3] = {{10000, 23246, 9297}, {1000000, 2326410, 930563}};

int main(int argc, char** argv) {
  const char* names[RUNS] = {argc > 1 ? argv[1] : "rivr", CXX_BUILDS(CXX_NAME)};
  Run runs[RUNS] = {richards, CXX_BUILDS(CXX_RUN)};
  int c = argc > 2 && !strcmp(argv[2], "c");
  int64_t out[2];
  for (int m = 0; m < (c ? RUNS : 1); m++)
    for (int k = 0; k < 2; k++) {
      runs[m](known[k][0], out);
      if (out[0] != known[k][1] || out[1] != known[k][2]) {
        fprintf(stderr, "%s: %lld runs: qpkt %lld hold %lld\n", names[m], (long long)known[k][0], (long long)out[0], (long long)out[1]);
        return 1;
      }
    }
  if (c) printf("%-22s %10s  (Richards, normalized to 1000000 idle task runs)\n", "", "ms");
  for (int m = 0; m < (c ? RUNS : 1); m++) {
    struct Timing t = MEASURE(1000000, n, TIMED(runs[m](n, out)));
    printf("%-22s %10.1f\n", names[m], t.seconds * 1e9);
    stats(&t, 1);
  }
  return 0;
}
