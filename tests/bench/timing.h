// rivr - time a calibrated amount of work, then reuse it for every sample
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void) {
  struct timespec t;
  if (clock_gettime(CLOCK_MONOTONIC, &t)) { perror("clock_gettime"); exit(1); }
  return t.tv_sec + t.tv_nsec * 1e-9;
}

static int number(const char* name, const char* value, int min) {
  char* end;
  errno = 0;
  long n = strtol(value, &end, 10);
  if (errno || end == value || *end || n < min || n > INT_MAX) {
    fprintf(stderr, "invalid %s: %s\n", name, value);
    exit(1);
  }
  return n;
}

enum { THOROUGH_MS = 500 };

static int targetMs(void) {
  const char* s = getenv("BENCH_MS");
  if (!s || !*s || !strcmp(s, "default")) return 100;
  if (!strcmp(s, "quick")) return 50;
  if (!strcmp(s, "thorough")) return THOROUGH_MS;
  return number("BENCH_MS", s, 0);
}

static int useMedian(void) {
  return targetMs() >= THOROUGH_MS;
}

static const char* timeLabel(void) {
  return useMedian() ? "median ms" : "best ms";
}

static int samples(void) {
  const char* s = getenv("BENCH_RUNS");
  return s && *s ? number("BENCH_RUNS", s, 1) : 3;
}

struct Timing {
  double seconds, spread; // selected time per iteration, range as a percentage of the median
  int count;
};

static int compareTimes(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return (x > y) - (x < y);
}

static struct Timing summarize(double* times, int runs, int count) {
  qsort(times, runs, sizeof(*times), compareTimes);
  double median = (times[(runs - 1) / 2] + times[runs / 2]) * .5;
  double selected = useMedian() ? median : times[0];
  if (selected <= 0) { fprintf(stderr, "benchmark below clock resolution\n"); exit(1); }
  return (struct Timing){selected / count, (times[runs - 1] - times[0]) * 100 / median, count};
}

// Grow short pilots geometrically. Once measurable, scale to the target in one step.
static int nextCount(int n, double t, double target) {
  double scale = t > 0 ? target / t : 32;
  if (scale > 32) scale = 32;
  double next = n * scale + .5;
  if (next >= INT_MAX) return INT_MAX;
  return next < 1 ? 1 : (int)next;
}

// elapsed evaluates to seconds for n iterations. LINPACK supplies its own timer.
#define MEASURE(fixed, n, elapsed) MEASURE_FROM(targetMs(), 1, fixed, n, elapsed)
#define MEASURE_FROM(ms, first, fixed, n, elapsed) ({ \
  int runs_ = samples(); \
  double target_ = .001 * (ms); \
  int n = target_ ? (first) : (fixed); \
  while (target_ && n < INT_MAX) { \
    double pilot_ = (elapsed); \
    int ready_ = pilot_ >= target_ / 16; \
    n = nextCount(n, pilot_, ready_ ? target_ : target_ / 8); \
    if (ready_) break; \
  } \
  double* times_ = calloc(runs_, sizeof(*times_)); \
  if (!times_) { perror("benchmark samples"); exit(1); } \
  for (int i_ = 0; i_ < runs_; i_++) times_[i_] = (elapsed); \
  struct Timing result_ = summarize(times_, runs_, n); \
  free(times_); \
  result_; })
#define TIMED(stmt) ({ double start_ = now(); stmt; now() - start_; })
#define REPEAT(fixed, stmt) MEASURE(fixed, count_, TIMED(for (int r_ = 0; r_ < count_; r_++) stmt))
