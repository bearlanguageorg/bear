// rivr - builtin runtime support in rivr, compiled into programs for 32- and 16-bit targets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// 64-bit division and int/float conversions for targets whose words are
// narrower, called by legalization; the names follow libgcc. Functions not
// reachable from main are not emitted.
#include "util.h"
#include <string>

// words without multiplication and 16-bit ones divide two words bit by bit
static const char* div64Bits = R"RIVR(
fn u64 __udivmoddi4(u64 n, u64 d, *u64 rem) {
    if (d == 0) { *rem = n; return 0xffff_ffff_ffff_ffff; }
    if (n >> 32 == 0 && d >> 32 == 0) {
        u32 a = n as u32;
        u32 b = d as u32;
        *rem = (a % b) as u64;
        return (a / b) as u64;
    }
    u64 q = 0;
    u64 r = 0;
    i32 i = 63;
    while (i >= 0) {
        r = r << 1 | n >> i as u64 & 1;
        if (r >= d) { r -= d; q |= 1 << i as u64; }
        i -= 1;
    }
    *rem = r;
    return q;
}
)RIVR";

// 32-bit words with multiplication divide by the reciprocal of the divisor
// (Möller and Granlund, "Improved division by invariant integers", IEEE
// Trans. Computers 60(2), 2011): __rv_recip is floor((2^64 - 1) / d) - 2^32
// for a d with its top bit set (algorithm 3, from the table __rv_rtab of
// floor((2^24 - 2^14 + 2^9) / d9) for d's top 10 bits d9), __rv_div21 the
// quotient (high word) and remainder of the two words (u1 u0), u1 < d, by d
// and its reciprocal v (algorithm 4). A divisor of two words takes its top 32
// bits for an estimate that one multiplication corrects (Warren, "Hacker's
// Delight", 2nd edition, 9-5); n / 0 is ~0, n % 0 n
static const char* div64Recip = R"RIVR(
inline fn u32 __rv_recip(u32 d) {
    u32 v0 = __rv_rtab[(d >> 22) - 512] as u32, d0 = d & 1;
    u32 v1 = (v0 << 4) - ((v0 * v0) as u64 * ((d >> 11) + 1) as u64 >> 32) as u32 - 1;
    u32 e = ((v1 >> 1) & (0 - d0)) - v1 * ((d >> 1) + d0);
    u32 v2 = (v1 << 15) + ((v1 as u64 * e as u64 >> 32) as u32 >> 1);
    v2 - ((v2 as u64 * d as u64 + d as u64 >> 32) as u32 + d)
}

inline fn u64 __rv_div21(u32 u1, u32 u0, u32 d, u32 v) {
    u64 q = v as u64 * u1 as u64 + (u1 as u64 << 32 | u0 as u64);
    u32 q1 = (q >> 32) as u32 + 1, r = u0 - q1 * d;
    if (r > q as u32) { q1 -= 1; r += d; }
    if (r >= d) { q1 += 1; r -= d; }
    q1 as u64 << 32 | r as u64
}

fn u64 __udivmoddi4(u64 n, u64 d, *u64 rem) {
    u32 dh = (d >> 32) as u32, dl = d as u32, nh = (n >> 32) as u32, nl = n as u32;
    if (dh == 0) {
        if (dl == 0) { *rem = n; return 0xffff_ffff_ffff_ffff; }
        if (nh == 0) { *rem = (nl % dl) as u64; return (nl / dl) as u64; }
        u32 s = clz(dl), x = dl << s, v = __rv_recip(x);
        u64 h = __rv_div21((nh >> 1) >> (31 - s), nh << s | (nl >> 1) >> (31 - s), x, v);
        u64 l = __rv_div21(h as u32, nl << s, x, v);
        *rem = (l as u32 >> s) as u64;
        return h >> 32 << 32 | l >> 32;
    }
    if (n < d) { *rem = n; return 0; }
    u32 s = clz(dh), x = dh << s | (dl >> 1) >> (31 - s);
    u32 q = (__rv_div21(nh >> 1, nh << 31 | nl >> 1, x, __rv_recip(x)) >> 32) as u32 >> (31 - s);
    if (q != 0) q -= 1;
    u64 m = n - q as u64 * d;
    if (m >= d) { q += 1; m -= d; }
    *rem = m;
    return q as u64;
}
)RIVR";

std::string preludeDiv64(bool recip) {
  if (!recip)
    return div64Bits;
  std::string s = "const [512]u16 __rv_rtab = [";
  for (u32 d9 = 512; d9 < 1024; d9++)
    s += std::to_string(0xffc200u / d9) + (d9 < 1023 ? "," : "];\n");
  return s + div64Recip;
}

const char* prelude32 = R"RIVR(
fn u64 __udivdi3(u64 a, u64 b) { u64 r = 0; return __udivmoddi4(a, b, &r); }
fn u64 __umoddi3(u64 a, u64 b) { u64 r = 0; __udivmoddi4(a, b, &r); return r; }

fn i64 __divdi3(i64 a, i64 b) {
    u64 ua = a as u64;
    if (a < 0) ua = 0 - ua;
    u64 ub = b as u64;
    if (b < 0) ub = 0 - ub;
    u64 r = 0;
    u64 q = __udivmoddi4(ua, ub, &r);
    if ((a < 0) != (b < 0)) q = 0 - q;
    return q as i64;
}

fn i64 __moddi3(i64 a, i64 b) {
    u64 ua = a as u64;
    if (a < 0) ua = 0 - ua;
    u64 ub = b as u64;
    if (b < 0) ub = 0 - ub;
    u64 r = 0;
    __udivmoddi4(ua, ub, &r);
    if (a < 0) r = 0 - r;
    return r as i64;
}
)RIVR";

// int/float conversions, for targets with floating point
const char* prelude32Float = R"RIVR(
// both halves convert exactly, the sum rounds once
fn f64 __floatundidf(u64 x) return (((x >> 32) as u32) as f64 * 4294967296.0 + (x as u32) as f64) as f64;

fn f64 __floatdidf(i64 x) {
    if (x < 0) return -__floatundidf(0 - x as u64);
    return __floatundidf(x as u64);
}

// above 2^53 the dropped bits are kept as sticky bit, so f32 rounds once
fn f32 __floatundisf(u64 x) {
    if (x >> 53 != 0) return (__floatundidf(x >> 11 | (x & 0x7ff != 0) as u64) * 2048.0) as f32;
    return __floatundidf(x) as f32;
}

fn f32 __floatdisf(i64 x) {
    if (x < 0) return -__floatundisf(0 - x as u64);
    return __floatundisf(x as u64);
}

fn u32 __fixunsdfsi(f64 x) {
    if (x >= 2147483648.0) return (x - 2147483648.0) as i32 as u32 | 0x8000_0000;
    return x as i32 as u32;
}

fn u32 __fixunssfsi(f32 x) return __fixunsdfsi(x as f64);

fn u64 __fixunsdfdi(f64 x) {
    if (x < 4294967296.0) return __fixunsdfsi(x) as u64;
    u32 hi = __fixunsdfsi(x / 4294967296.0);
    return (hi as u64) << 32 | __fixunsdfsi(x - hi as f64 * 4294967296.0) as u64;
}

fn i64 __fixdfdi(f64 x) {
    if (x < 0.0) return 0 - __fixunsdfdi(-x) as i64;
    return __fixunsdfdi(x) as i64;
}

fn i64 __fixsfdi(f32 x) return __fixdfdi(x as f64);
fn u64 __fixunssfdi(f32 x) return __fixunsdfdi(x as f64);
)RIVR";

// word multiplication and division for targets without them, called by the
// generic expansion; $U/$I are the word types, $B its bits, $S the libgcc
// size suffix. Only shifts, additions and compares, no recursion into helpers.
static const char* softMul = R"RIVR(
fn $U __mul$S3($U a, $U b) {
    $U p = 0;
    while b != 0 {
        if (b & 1 != 0) p += a;
        a <<= 1;
        b >>= 1;
    }
    p
}
)RIVR";

static const char* softDiv = R"RIVR(
fn $U __udivmod$S4($U n, $U d, *$U rem) {
    $U q = 0;
    if (d == 0) { *rem = n; return ~q; }
    if (n < d) { *rem = n; return 0; }
    $U r = 0;
    $I i = $B - 1;
    while (i >= 0) {
        r = r << 1 | n >> i & 1;
        if (r >= d) { r -= d; q |= 1 << i; }
        i -= 1;
    }
    *rem = r;
    q
}

fn $U __udiv$S3($U a, $U b) { $U r = 0; __udivmod$S4(a, b, &r) }
fn $U __umod$S3($U a, $U b) { $U r = 0; __udivmod$S4(a, b, &r); r }

fn $I __div$S3($I a, $I b) {
    $U ua = a as $U;
    if (a < 0) ua = 0 - ua;
    $U ub = b as $U;
    if (b < 0) ub = 0 - ub;
    $U r = 0;
    $U q = __udivmod$S4(ua, ub, &r);
    if ((a < 0) != (b < 0)) q = 0 - q;
    q as $I
}

fn $I __mod$S3($I a, $I b) {
    $U ua = a as $U;
    if (a < 0) ua = 0 - ua;
    $U ub = b as $U;
    if (b < 0) ub = 0 - ub;
    $U r = 0;
    __udivmod$S4(ua, ub, &r);
    if (a < 0) r = 0 - r;
    r as $I
}
)RIVR";

static void instantiate(std::string& out, const char* tmpl, u32 bits) {
  std::string b = std::to_string(bits);
  for (const char* p = tmpl; *p; p++) {
    if (*p != '$') {
      out += *p;
      continue;
    }
    switch (*++p) {
    case 'U': out += "u" + b; break;
    case 'I': out += "i" + b; break;
    case 'B': out += b; break;
    case 'S':
      out += bits == 64 ? "di" : bits == 32 ? "si"
                                            : "hi";
      break;
    default: fatal("internal: bad soft prelude template");
    }
  }
}

// 64-bit words with multiplication: the generic expansion divides in these
// helpers by the reciprocal of the divisor (comp/expand.cc)
static const char* recipDiv = R"RIVR(
fn u64 __udivdi3(u64 a, u64 b) { if a < b { return 0; } a / b }
fn u64 __umoddi3(u64 a, u64 b) { if a < b { return a; } a % b }

fn i64 __divdi3(i64 a, i64 b) {
    u64 ua = if a < 0 { 0 - a as u64 } else a as u64;
    u64 ub = if b < 0 { 0 - b as u64 } else b as u64;
    if ua < ub { return 0; }
    u64 q = ua / ub;
    if (a ^ b) < 0 { 0 - q as i64 } else q as i64
}

fn i64 __moddi3(i64 a, i64 b) {
    u64 ua = if a < 0 { 0 - a as u64 } else a as u64;
    u64 ub = if b < 0 { 0 - b as u64 } else b as u64;
    if ua < ub { return a; }
    u64 r = ua % ub;
    if a < 0 { 0 - r as i64 } else r as i64
}
)RIVR";

// 32-bit words with multiplication: by __rv_recip and __rv_div21, the
// quotient (high word) and remainder of a / b from __rv_udivmod
static const char* recipDiv32 = R"RIVR(
inline fn u64 __rv_udivmod(u32 a, u32 b) {
    if b == 0 { return 0xffff_ffff_0000_0000 | a as u64; }
    u32 s = clz(b), x = b << s;
    u64 t = __rv_div21((a >> 1) >> (31 - s), a << s, x, __rv_recip(x));
    t >> 32 << 32 | (t as u32 >> s) as u64
}

fn u32 __udivsi3(u32 a, u32 b) { if a < b { return 0; } (__rv_udivmod(a, b) >> 32) as u32 }
fn u32 __umodsi3(u32 a, u32 b) { if a < b { return a; } __rv_udivmod(a, b) as u32 }

fn i32 __divsi3(i32 a, i32 b) {
    u32 ua = if a < 0 { 0 - a as u32 } else a as u32;
    u32 ub = if b < 0 { 0 - b as u32 } else b as u32;
    if ua < ub { return 0; }
    u32 q = (__rv_udivmod(ua, ub) >> 32) as u32;
    if (a ^ b) < 0 { 0 - q as i32 } else q as i32
}

fn i32 __modsi3(i32 a, i32 b) {
    u32 ua = if a < 0 { 0 - a as u32 } else a as u32;
    u32 ub = if b < 0 { 0 - b as u32 } else b as u32;
    if ua < ub { return a; }
    u32 r = __rv_udivmod(ua, ub) as u32;
    if a < 0 { 0 - r as i32 } else r as i32
}
)RIVR";

std::string preludeSoft(u32 wordBits, bool mul, bool wideMul, bool div, bool recip) {
  std::string s;
  if (mul)
    instantiate(s, softMul, wordBits);
  if (div && (recip || (wordBits == 64 && !mul)))
    s += recip ? recipDiv32 : recipDiv;
  else if (div)
    instantiate(s, softDiv, wordBits);
  // wider products and 32-bit division of narrower words, called by legalization
  for (u32 b = 2 * wordBits; b <= 64; b *= 2)
    if (wideMul)
      instantiate(s, softMul, b);
  if (wordBits < 32)
    instantiate(s, softDiv, 32);
  return s;
}

// targets without a square root instruction: fdlibm 5.3's __ieee754_sqrt
// (Sun Microsystems 1993, freely distributable), bit by bit and correctly
// rounded; float through it (53 >= 2 * 24 + 2 bits round once)
static const char* softSqrt = R"RIVR(
union __RvF64 { f64 d; u64 u; }
fn u64 __rv_bits(f64 x) { __RvF64 b; b.d = x; b.u }
fn f64 __rv_float(u64 u) { __RvF64 b; b.u = u; b.d }

fn f64 __rv_sqrt(f64 x) {
    i32 sign = (0x80000000 as u32) as i32;
    u64 bx = __rv_bits(x);
    i32 ix0 = (bx >> 32) as i32;
    u32 ix1 = bx as u32;
    // inf and NaN, zeros and negatives
    if (ix0 & 0x7ff00000) == 0x7ff00000 { return x * x + x; }
    if ix0 <= 0 {
        if ((ix0 & ~sign) as u32 | ix1) == 0 { return x; }
        if ix0 < 0 { return (x - x) / (x - x); }
    }
    // normalize; fdlibm's shift by 32 - i for i = 0 only sets bits it masks off next
    i32 m = ix0 >> 20;
    if m == 0 {
        while ix0 == 0 { m -= 21; ix0 |= (ix1 >> 11) as i32; ix1 <<= 21; }
        i32 i = 0;
        while (ix0 & 0x00100000) == 0 { ix0 <<= 1; i += 1; }
        m -= i - 1;
        if i > 0 { ix0 |= (ix1 >> (32 - i) as u32) as i32; }
        ix1 <<= i as u32;
    }
    m -= 1023;
    ix0 = (ix0 & 0x000fffff) | 0x00100000;
    if (m & 1) != 0 {
        ix0 += ix0 + ((ix1 & sign as u32) >> 31) as i32;
        ix1 += ix1;
    }
    m >>= 1;
    // the root bit by bit
    ix0 += ix0 + ((ix1 & sign as u32) >> 31) as i32;
    ix1 += ix1;
    i32 q = 0;
    u32 q1 = 0;
    i32 s0 = 0;
    u32 s1 = 0;
    u32 r = 0x00200000;
    while r != 0 {
        i32 t = s0 + r as i32;
        if t <= ix0 { s0 = t + r as i32; ix0 -= t; q += r as i32; }
        ix0 += ix0 + ((ix1 & sign as u32) >> 31) as i32;
        ix1 += ix1;
        r >>= 1;
    }
    r = sign as u32;
    while r != 0 {
        u32 t1 = s1 + r;
        i32 t = s0;
        if t < ix0 || (t == ix0 && t1 <= ix1) {
            s1 = t1 + r;
            if (t1 & sign as u32) == sign as u32 && (s1 & sign as u32) == 0 { s0 += 1; }
            ix0 -= t;
            if ix1 < t1 { ix0 -= 1; }
            ix1 -= t1;
            q1 += r;
        }
        ix0 += ix0 + ((ix1 & sign as u32) >> 31) as i32;
        ix1 += ix1;
        r >>= 1;
    }
    // round to nearest
    if (ix0 as u32 | ix1) != 0 {
        if q1 == 0xffffffff { q1 = 0; q += 1; } else { q1 += q1 & 1; }
    }
    ix0 = (q >> 1) + 0x3fe00000;
    ix1 = q1 >> 1;
    if (q & 1) == 1 { ix1 |= sign as u32; }
    ix0 += m << 20;
    __rv_float((ix0 as u32 as u64) << 32 | ix1 as u64)
}

fn f32 __rv_sqrtf(f32 x) { __rv_sqrt(x as f64) as f32 }
)RIVR";

// targets without fused multiply-add: musl's fma, fmaf and scalbn (MIT
// license, Copyright 2005-2020 Rich Felker et al.), rounded once; the
// floating-point environment's underflow flag is not raised
static const char* softFma = R"RIVR(
union __RvF64 { f64 d; u64 u; }
fn u64 __rv_bits(f64 x) { __RvF64 b; b.d = x; b.u }
fn f64 __rv_float(u64 u) { __RvF64 b; b.u = u; b.d }

fn f64 __rv_scalbn(f64 x, i32 n) {
    f64 y = x;
    if n > 1023 {
        y *= __rv_float(0x7fe0000000000000);
        n -= 1023;
        if n > 1023 {
            y *= __rv_float(0x7fe0000000000000);
            n -= 1023;
            if n > 1023 { n = 1023; }
        }
    } else if n < -1022 {
        // the final n below -53: no double rounding in the subnormal range
        y *= __rv_float(0x0010000000000000) * __rv_float(0x4340000000000000);
        n += 1022 - 53;
        if n < -1022 {
            y *= __rv_float(0x0010000000000000) * __rv_float(0x4340000000000000);
            n += 1022 - 53;
            if n < -1022 { n = -1022; }
        }
    }
    y * __rv_float(((0x3ff + n) as u64) << 52)
}

fn i32 __rv_clz64(u64 x) {
    i32 n = 0;
    if x >> 32 == 0 { n += 32; x <<= 32; }
    if x >> 48 == 0 { n += 16; x <<= 16; }
    if x >> 56 == 0 { n += 8; x <<= 8; }
    if x >> 60 == 0 { n += 4; x <<= 4; }
    if x >> 62 == 0 { n += 2; x <<= 2; }
    if x >> 63 == 0 { n += 1; }
    n
}

// m with the top 10 bits and the last bit 0, e, sign
struct __RvNum { u64 m; i32 e; i32 sign; }
fn __rv_normalize(f64 x, *__RvNum r) {
    u64 ix = __rv_bits(x);
    i32 e = (ix >> 52) as i32;
    i32 sign = e & 0x800;
    e &= 0x7ff;
    if e == 0 {
        ix = __rv_bits(x * 9223372036854775808.0);
        e = (ix >> 52) as i32 & 0x7ff;
        e = if e != 0 { e - 63 } else { 0x800 };
    }
    ix &= (1 << 52) - 1;
    ix |= 1 << 52;
    ix <<= 1;
    e -= 0x3ff + 52 + 1;
    r.m = ix;
    r.e = e;
    r.sign = sign;
}

fn __rv_mul(*u64 hi, *u64 lo, u64 x, u64 y) {
    u64 xlo = x as u32 as u64;
    u64 xhi = x >> 32;
    u64 ylo = y as u32 as u64;
    u64 yhi = y >> 32;
    u64 t1 = xlo * ylo;
    u64 t2 = xlo * yhi + xhi * ylo;
    u64 t3 = xhi * yhi;
    *lo = t1 + (t2 << 32);
    *hi = t3 + (t2 >> 32) + (t1 > *lo) as u64;
}

fn f64 __rv_fma(f64 x, f64 y, f64 z) {
    i32 zeroinfnan = 0x7ff - 0x3ff - 52 - 1;
    __RvNum nx;
    __RvNum ny;
    __RvNum nz;
    __rv_normalize(x, &nx);
    __rv_normalize(y, &ny);
    __rv_normalize(z, &nz);
    if nx.e >= zeroinfnan || ny.e >= zeroinfnan { return x * y + z; }
    if nz.e >= zeroinfnan {
        if nz.e > zeroinfnan { return x * y; }
        return z;
    }
    // r = x * y
    u64 rhi = 0;
    u64 rlo = 0;
    u64 zhi = 0;
    u64 zlo = 0;
    __rv_mul(&rhi, &rlo, nx.m, ny.m);
    // the exponents aligned: z << kz, r >> kr, kz + kr == d, e = e + kr
    i32 e = nx.e + ny.e;
    i32 d = nz.e - e;
    if d > 0 {
        if d < 64 {
            zlo = nz.m << d as u64;
            zhi = nz.m >> (64 - d) as u64;
        } else {
            zlo = 0;
            zhi = nz.m;
            e = nz.e - 64;
            d -= 64;
            if d == 0 {
            } else if d < 64 {
                rlo = rhi << (64 - d) as u64 | rlo >> d as u64 | (rlo << (64 - d) as u64 != 0) as u64;
                rhi = rhi >> d as u64;
            } else {
                rlo = 1;
                rhi = 0;
            }
        }
    } else {
        zhi = 0;
        d = -d;
        if d == 0 {
            zlo = nz.m;
        } else if d < 64 {
            zlo = nz.m >> d as u64 | (nz.m << (64 - d) as u64 != 0) as u64;
        } else {
            zlo = 1;
        }
    }
    // add
    i32 sign = nx.sign ^ ny.sign;
    bool samesign = (sign ^ nz.sign) == 0;
    bool nonzero = true;
    if samesign {
        rlo += zlo;
        rhi += zhi + (rlo < zlo) as u64;
    } else {
        u64 t = rlo;
        rlo -= zlo;
        rhi = rhi - zhi - (t < rlo) as u64;
        if rhi >> 63 != 0 {
            rlo = 0 - rlo;
            rhi = 0 - rhi - (rlo != 0) as u64;
            sign = if sign != 0 { 0 } else { 1 };
        }
        nonzero = rhi != 0;
    }
    // rhi the top 63 bits of the result (the last bit sticky)
    if nonzero {
        e += 64;
        d = __rv_clz64(rhi) - 1;
        rhi = rhi << d as u64 | rlo >> (64 - d) as u64 | (rlo << d as u64 != 0) as u64;
    } else if rlo != 0 {
        d = __rv_clz64(rlo) - 1;
        if d < 0 { rhi = rlo >> 1 | (rlo & 1); } else { rhi = rlo << d as u64; }
    } else {
        // exactly +-0
        return x * y + z;
    }
    e -= d;
    // to double: |r| in [2^62, 2^63]
    i64 i = rhi as i64;
    if sign != 0 { i = -i; }
    f64 r = i as f64;
    if e < -1022 - 62 {
        // subnormal before rounding
        if e == -1022 - 63 {
            f64 c = 9223372036854775808.0;
            if sign != 0 { c = -c; }
            if r == c {
                // the smallest normal after rounding, through a float
                // conversion as musl (0x0.ffffff8p-63 * FLT_MIN, DBL_MIN / FLT_MIN)
                f32 fltmin = (__rv_float(0x3bfffffff0000000) * __rv_float(0x3810000000000000) * r) as f32;
                return __rv_float(0x07f0000000000000) * fltmin as f64;
            }
            // one bit is lost when scaled: another top bit so the conversion rounds once
            if rhi << 53 != 0 {
                i = (rhi >> 1 | (rhi & 1) | 1 << 62) as i64;
                if sign != 0 { i = -i; }
                r = i as f64;
                r = 2.0 * r - c;
            }
        } else {
            // round once when scaled
            d = 10;
            i = ((rhi >> d as u64 | (rhi << (64 - d) as u64 != 0) as u64) << d as u64) as i64;
            if sign != 0 { i = -i; }
            r = i as f64;
        }
    }
    __rv_scalbn(r, e)
}

fn f32 __rv_fmaf(f32 x, f32 y, f32 z) {
    f64 xy = x as f64 * y as f64;
    f64 ur = (xy + z as f64) as f64;
    u64 ui = __rv_bits(ur);
    i32 e = (ui >> 52) as i32 & 0x7ff;
    // |r| > 2^-126 halfway cases, and tiny inexact or halfway cases
    bool halfway = (ui & 0x1fffffff) == 0x10000000;
    bool tiny = e <= 0x3ff - 126 && e >= 0x3ff - 149;
    if !halfway && !tiny { return ur as f32; }
    if e != 0x7ff {
        // r + t == x * y + z exactly when rounding to nearest
        u64 s = ui >> 63;
        f64 t = if s == (xy < z as f64) as u64 { xy - ur + z as f64 } else { z as f64 - ur + xy };
        if t != 0.0 {
            // toward r + t if r % 2 == 0 (round to odd)
            ui -= s ^ (t < 0.0) as u64;
            ui |= 1;
        }
    }
    __rv_float(ui) as f32
}
)RIVR";

// targets without FRound: IEEE 754 roundToIntegral on the significand m
// (with the implicit bit) as integers, q = m >> s and the fraction r below;
// s up to 54 covers |x| < 0.5, zero and subnormals; NaN and infinities stay
static const char* softRound = R"RIVR(
inline fn f64 __rv_fround(f64 x, i32 mode) {
    u64 u = bitcast(x);
    i32 ex = (u >> 52 & 0x7ff) as i32;
    if (ex >= 0x3ff + 52)
        return x;
    u64 m = u & 0xfffffffffffff;
    if (ex != 0)
        m |= 0x10000000000000;
    i32 s = min(0x3ff + 52 - ex, 54);
    u64 q = m >> s;
    u64 r = m & ((1 as u64 << s) - 1);
    u64 half = 1 as u64 << (s - 1);
    bool neg = u >> 63 != 0;
    bool up = false;
    if ((mode == 1 && neg) || (mode == 2 && !neg))
        up = r != 0;
    if (mode == 3)
        up = r >= half;
    if (mode == 4)
        up = r > half || (r == half && q & 1 != 0);
    if (up)
        q += 1;
    f64 v = q as i64 as f64;
    u64 b = bitcast(v);
    f64 y = bitcast(b | u & 0x8000000000000000);
    y
}

fn f64 __rv_trunc(f64 x) { __rv_fround(x, 0) }
fn f64 __rv_floor(f64 x) { __rv_fround(x, 1) }
fn f64 __rv_ceil(f64 x) { __rv_fround(x, 2) }
fn f64 __rv_round(f64 x) { __rv_fround(x, 3) }
fn f64 __rv_rint(f64 x) { __rv_fround(x, 4) }
fn f32 __rv_truncf(f32 x) { __rv_fround(x as f64, 0) as f32 }
fn f32 __rv_floorf(f32 x) { __rv_fround(x as f64, 1) as f32 }
fn f32 __rv_ceilf(f32 x) { __rv_fround(x as f64, 2) as f32 }
fn f32 __rv_roundf(f32 x) { __rv_fround(x as f64, 3) as f32 }
fn f32 __rv_rintf(f32 x) { __rv_fround(x as f64, 4) as f32 }
)RIVR";

// the float helpers a target without square root, fused multiply-add or
// rounding instructions calls, sharing their bit cast helpers
std::string preludeFloat(bool sqrt, bool fma, bool round) {
  std::string s;
  if (round)
    s += softRound;
  if (fma)
    s += softFma;
  if (sqrt) {
    std::string q = softSqrt;
    // the bit casts once
    if (fma)
      q = q.substr(q.find("fn f64 __rv_sqrt"));
    s += q;
  }
  return s;
}

// IEEE 754-2019 binary16 conversions (libgcc's names) of targets without
// f16 conversion instructions, the f16 values their bits in words
const char* preludeHalf = R"RIVR(
fn f32 __extendhfsf2(u32 h) {
    u32 s = (h & 0x8000) << 16, a = h & 0x7fff;
    if (a >= 0x7c00)
        return bitcast(s | 0x7f80_0000 | (a & 0x3ff) << 13);
    if (a >= 0x400)
        return bitcast(s | (a << 13) + 0x3800_0000);
    // subnormal: exact, 2^-24 units
    f32 v = a as f32 * 0.000000059604644775390625;
    if (s != 0) -v else v
}

// rounded to nearest even once
fn u32 __truncsfhf2(f32 x) {
    u32 b = bitcast(x);
    u32 s = b >> 16 & 0x8000, a = b & 0x7fff_ffff;
    if (a > 0x7f80_0000)
        return s | 0x7e00 | (a >> 13 & 0x3ff);
    // from 65520 on infinite
    if (a >= 0x477f_f000)
        return s | 0x7c00;
    // normal from 2^-14: rebiased, 13 bits rounded off (a carry moves into the exponent)
    if (a >= 0x3880_0000) {
        u32 r = a - 0x3800_0000;
        return s | (r + 0xfff + (r >> 13 & 1)) >> 13;
    }
    // subnormal: m * 2^(e - 150) in 2^-24 units, 2^-25 and less round to zero
    if (a <= 0x3300_0000)
        return s;
    u32 e = a >> 23, m = a & 0x7f_ffff | 0x80_0000;
    u32 sh = 126 - e;
    u32 q = m >> sh, rem = m & ((1 << sh) - 1), half = 1 << (sh - 1);
    if (rem > half || (rem == half && (q & 1) != 0))
        q += 1;
    s | q
}

// f64 rounded to odd into f32, then to f16: correct as f32 has p + 2 bits
// (Boldo and Melquiond 2008, "Emulation of FMA and correctly rounded sums")
fn u32 __truncdfhf2(f64 x) {
    f32 r = x as f32;
    u32 b = bitcast(r);
    if (x == x && r as f64 != x && (b & 1) == 0) {
        if (abs(r as f64) > abs(x))
            b -= 1;
        else
            b += 1;
    }
    __truncsfhf2(bitcast(b))
}
)RIVR";
