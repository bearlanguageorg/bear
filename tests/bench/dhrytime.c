// rivr - time each standalone Dhrystone executable, including startup
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "timing.h"
#include <sys/wait.h>
#include <unistd.h>

static double run(const char* exe, const char* output, int n) {
  if (n > INT_MAX - 10) { fprintf(stderr, "Dhrystone counter overflow\n"); exit(1); }
  char count[sizeof(int) * CHAR_BIT + 1];
  snprintf(count, sizeof(count), "%d", n);
  double start = now();
  pid_t pid = fork();
  if (pid < 0) { perror("fork"); exit(1); }
  if (!pid) {
    if (freopen(output, "w", stdout)) execl(exe, exe, count, (char*)NULL);
    perror(exe);
    _exit(1);
  }
  int status;
  if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) {
    fprintf(stderr, "%s failed\n", exe);
    exit(1);
  }
  return now() - start;
}

int main(int argc, char** argv) {
  if (argc == 2 && !strcmp(argv[1], "--label")) { puts(timeLabel()); return 0; }
  if (argc != 3) return 1;
  const char* runs = getenv("RUNS");
  int fixed = 100000000, ms = targetMs();
  if (runs && *runs) {
    fixed = number("RUNS", runs, 1);
    ms = 0;
  }
  // Start above process launch noise.
  struct Timing t = MEASURE_FROM(ms, 100000, fixed, n, run(argv[1], argv[2], n));
  printf("%d %.12g %.1f\n", t.count, t.seconds, t.spread);
  return 0;
}
