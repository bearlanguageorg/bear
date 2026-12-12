// rivr - the GCC builtins and POSIX types the sources use, for Microsoft's
// compiler (included by util.h; unistd.h and sys/mman.h beside it)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <intrin.h>
#include <io.h>
#include <cstdint>

#define __attribute__(x)
typedef intptr_t ssize_t;
typedef int mode_t;

// as GCC's: undefined for 0
inline int __builtin_ctz(unsigned v) {
  unsigned long i;
  _BitScanForward(&i, v);
  return (int)i;
}
inline int __builtin_ctzll(unsigned long long v) {
  return (unsigned)v ? __builtin_ctz((unsigned)v) : 32 + __builtin_ctz((unsigned)(v >> 32));
}
inline int __builtin_clz(unsigned v) {
  unsigned long i;
  _BitScanReverse(&i, v);
  return 31 - (int)i;
}
inline int __builtin_clzll(unsigned long long v) {
  return v >> 32 ? __builtin_clz((unsigned)(v >> 32)) : 32 + __builtin_clz((unsigned)v);
}
// bit tricks, not the popcnt instruction: it is no part of the x86-64 baseline
inline int __builtin_popcountll(unsigned long long v) {
  v -= v >> 1 & 0x5555555555555555ull;
  v = (v & 0x3333333333333333ull) + (v >> 2 & 0x3333333333333333ull);
  return (int)(((v + (v >> 4)) & 0x0f0f0f0f0f0f0f0full) * 0x0101010101010101ull >> 56);
}
inline int __builtin_popcount(unsigned v) { return __builtin_popcountll(v); }
inline void __builtin___clear_cache(char*, char*) {}

// the signed 64-bit forms the sources use: the wrapped result, true on overflow
inline bool __builtin_add_overflow(int64_t a, int64_t b, int64_t* r) {
  *r = (int64_t)((uint64_t)a + (uint64_t)b);
  return ((a ^ *r) & (b ^ *r)) < 0;
}
inline bool __builtin_sub_overflow(int64_t a, int64_t b, int64_t* r) {
  *r = (int64_t)((uint64_t)a - (uint64_t)b);
  return ((a ^ b) & (a ^ *r)) < 0;
}
// a * b in 128 bits by 32-bit halves, as a 32-bit host has no wider multiply
inline uint64_t mulWide(uint64_t a, uint64_t b, uint64_t* hi) {
  uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
  uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
  *hi = ah * bh + (lh >> 32) + (hl >> 32) + (mid >> 32);
  return mid << 32 | (uint32_t)ll;
}
inline bool __builtin_mul_overflow(int64_t a, int64_t b, int64_t* r) {
  uint64_t hi, lo = mulWide((uint64_t)a, (uint64_t)b, &hi);
  hi -= (a < 0 ? (uint64_t)b : 0) + (b < 0 ? (uint64_t)a : 0);
  *r = (int64_t)lo;
  return (int64_t)hi != *r >> 63;
}

// GCC's __int128, with the operations the sources use
struct Int128 {
  uint64_t lo;
  int64_t hi;
  template <class T>
  Int128(T v) : lo((uint64_t)v), hi(v < 0 ? -1 : 0) {}
  Int128(uint64_t l, int64_t h) : lo(l), hi(h) {}
};
inline Int128 operator+(Int128 a, Int128 b) {
  uint64_t lo = a.lo + b.lo;
  return Int128(lo, (int64_t)((uint64_t)a.hi + (uint64_t)b.hi + (lo < a.lo)));
}
inline Int128 operator-(Int128 a, Int128 b) {
  return Int128(a.lo - b.lo, (int64_t)((uint64_t)a.hi - (uint64_t)b.hi - (a.lo < b.lo)));
}
inline Int128 operator*(Int128 a, Int128 b) {
  uint64_t hi, lo = mulWide(a.lo, b.lo, &hi);
  return Int128(lo, (int64_t)(hi + a.lo * (uint64_t)b.hi + (uint64_t)a.hi * b.lo));
}
// n below 128
inline Int128 operator<<(Int128 a, unsigned n) {
  if (n >= 64)
    return Int128(0, (int64_t)(a.lo << (n - 64)));
  return n ? Int128(a.lo << n, (int64_t)((uint64_t)a.hi << n | a.lo >> (64 - n))) : a;
}
inline bool operator<=(Int128 a, Int128 b) { return a.hi != b.hi ? a.hi < b.hi : a.lo <= b.lo; }
#define __int128 Int128
