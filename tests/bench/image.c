// rivr - benchmark of the image kernels (lib/image.rv) against the
// same loops in C (bench.h) on a 1920 x 1080 image: checks that all
// agree, then prints megapixels per second; argv[1] names the rivr build,
// argv[2] "c" adds the C rows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "bench.h"

#define DECL(p) \
  void p##rgba_gray(uint8_t*, const uint8_t*, ptrdiff_t); \
  void p##planar_gray(uint8_t*, const uint8_t*, const uint8_t*, const uint8_t*, ptrdiff_t); \
  void p##rgb_ycbcr(uint8_t*, uint8_t*, uint8_t*, const uint8_t*, ptrdiff_t); \
  void p##blend(uint8_t*, const uint8_t*, const uint8_t*, const uint8_t*, ptrdiff_t); \
  void p##adds(uint8_t*, const uint8_t*, const uint8_t*, ptrdiff_t); \
  void p##threshold(uint8_t*, const uint8_t*, uint8_t, ptrdiff_t); \
  void p##blur3x3(uint8_t*, const uint8_t*, ptrdiff_t, ptrdiff_t); \
  void p##sobel(uint8_t*, const uint8_t*, ptrdiff_t, ptrdiff_t);
DECL()
C_BUILDS(C_DECL)

struct Impl {
  const char* name;
  void (*rgba_gray)(uint8_t*, const uint8_t*, ptrdiff_t);
  void (*planar_gray)(uint8_t*, const uint8_t*, const uint8_t*, const uint8_t*, ptrdiff_t);
  void (*rgb_ycbcr)(uint8_t*, uint8_t*, uint8_t*, const uint8_t*, ptrdiff_t);
  void (*blend)(uint8_t*, const uint8_t*, const uint8_t*, const uint8_t*, ptrdiff_t);
  void (*adds)(uint8_t*, const uint8_t*, const uint8_t*, ptrdiff_t);
  void (*threshold)(uint8_t*, const uint8_t*, uint8_t, ptrdiff_t);
  void (*blur3x3)(uint8_t*, const uint8_t*, ptrdiff_t, ptrdiff_t);
  void (*sobel)(uint8_t*, const uint8_t*, ptrdiff_t, ptrdiff_t);
};
#define IMPL(name, p) {name, p##rgba_gray, p##planar_gray, p##rgb_ycbcr, p##blend, p##adds, p##threshold, p##blur3x3, p##sobel}

enum { W = 1920, H = 1080, N = W * H, REPS = 20, KERNELS = 8 };
static uint8_t rgba[4 * N], plane[3][N], out[3][N], ref[3][N];

static void run(const struct Impl* m, int k, uint8_t (*o)[N]) {
  switch (k) {
  case 0: m->rgba_gray(o[0], rgba, N); break;
  case 1: m->planar_gray(o[0], plane[0], plane[1], plane[2], N); break;
  case 2: m->rgb_ycbcr(o[0], o[1], o[2], rgba, N); break;
  case 3: m->blend(o[0], plane[0], plane[1], plane[2], N); break;
  case 4: m->adds(o[0], plane[0], plane[1], N); break;
  case 5: m->threshold(o[0], plane[0], 100, N); break;
  case 6: m->blur3x3(o[0], plane[0], W, H); break;
  default: m->sobel(o[0], plane[0], W, H); break;
  }
}

int main(int argc, char** argv) {
  struct Impl impls[NBUILDS] = {IMPL(argc > 1 ? argv[1] : "rivr", ), C_BUILDS(C_IMPL)};
  for (int i = 0; i < 4 * N; i++) rgba[i] = rnd() >> 8;
  for (int p = 0; p < 3; p++)
    for (int i = 0; i < N; i++) plane[p][i] = rnd() >> 8;
  for (int k = 0; k < KERNELS; k++)
    for (int m = 1; m < NBUILDS; m++) {
      memset(out, 0, sizeof out);
      memset(ref, 0, sizeof ref);
      run(&impls[0], k, out);
      run(&impls[m], k, ref);
      if (memcmp(out, ref, sizeof out)) {
        fprintf(stderr, "%s: kernel %d differs from %s\n", impls[0].name, k, impls[m].name);
        return 1;
      }
    }
  int c = argc > 2 && !strcmp(argv[2], "c");
  if (c)
    printf("%-22s %8s %8s %8s %8s %8s %8s %8s %8s  (Mpixel/s)\n", "", "rgba-y", "planar-y", "ycbcr", "blend", "adds",
           "thresh", "blur", "sobel");
  for (int m = 0; m < (c ? NBUILDS : 1); m++) {
    struct Timing times[KERNELS];
    printf("%-22s", impls[m].name);
    for (int k = 0; k < KERNELS; k++) {
      times[k] = REPEAT(REPS, run(&impls[m], k, out));
      printf(" %8.0f", (double)N / times[k].seconds / 1e6);
    }
    printf("\n");
    STATS(times);
  }
  return 0;
}
