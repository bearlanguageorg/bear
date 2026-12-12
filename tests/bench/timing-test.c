// rivr - deterministic checks for benchmark sampling, independent of host speed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "timing.h"
#include <assert.h>

static void checkScore(double seconds, const char* label) {
  double times[] = {3, 100, 1};
  struct Timing t = summarize(times, sizeof(times) / sizeof(*times), 2);
  assert(t.seconds == seconds && t.spread == 3300);
  assert(!strcmp(timeLabel(), label));
}

int main(void) {
  double start = now();
  assert(now() >= start);
  unsetenv("BENCH_MS");
  unsetenv("BENCH_RUNS");
  assert(samples() == 3);
  checkScore(.5, "best ms");
  struct Timing fast = MEASURE(20, n, n * .00005);
  assert(fast.count == 2000 && fast.spread == 0);
  struct Timing slow = MEASURE(20, n, n * .02);
  assert(slow.count == 5);

  setenv("BENCH_MS", "default", 1);
  checkScore(.5, "best ms");
  setenv("BENCH_MS", "quick", 1);
  checkScore(.5, "best ms");
  struct Timing quick = MEASURE(1, n, n * .001);
  assert(quick.count == 50);
  setenv("BENCH_MS", "thorough", 1);
  checkScore(1.5, "median ms");
  double even[] = {5, 3, 1, 4};
  struct Timing b = summarize(even, sizeof(even) / sizeof(*even), 1);
  assert(b.seconds == 3.5);
  struct Timing thorough = MEASURE(1, n, n * .001);
  assert(thorough.count == 500);
  struct Timing whole = MEASURE(1, n, n * .75);
  assert(whole.count == 1);

  setenv("BENCH_MS", "500", 1);
  checkScore(1.5, "median ms");
  setenv("BENCH_MS", "250", 1);
  checkScore(.5, "best ms");
  struct Timing custom = MEASURE(1, n, n * .001);
  assert(custom.count == 250);
  setenv("BENCH_MS", "0", 1);
  checkScore(.5, "best ms");
  int calls = 0;
  struct Timing fixed = MEASURE(20, n, (++calls, n * .25));
  assert(calls == 3 && fixed.count == 20 && fixed.seconds == .25);
  setenv("BENCH_RUNS", "1", 1);
  struct Timing one = MEASURE(1, n, (++calls, n * .2));
  assert(calls == 4 && one.seconds == .2 && one.spread == 0);
  assert(nextCount(INT_MAX / 2, 0, 1) == INT_MAX);
  return 0;
}
