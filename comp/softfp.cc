// rivr - generic IEEE 754 soft-float lowering for targets without an FPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "fold.h"

const char* preludeSoftFloat = R"RIVR(
fn u32 __rv_round32(u32 s, i32 e, u32 sig) {
    u32 grs = sig & 7;
    u32 m = sig >> 3;
    if grs > 4 || (grs == 4 && (m & 1) != 0) {
        m += 1;
        if e == 0 && m == 0x800000 { e = 1; }
        else if m == 0x1000000 { m >>= 1; e += 1; }
    }
    if e >= 255 { return s | 0x7f800000; }
    s | ((e as u32) << 23) | (m & 0x7fffff)
}

fn u64 __rv_round64(u64 s, i32 e, u64 sig) {
    u64 grs = sig & 7;
    u64 m = sig >> 3;
    if grs > 4 || (grs == 4 && (m & 1) != 0) {
        m += 1;
        if e == 0 && m == 0x0010_0000_0000_0000 { e = 1; }
        else if m == 0x0020_0000_0000_0000 { m >>= 1; e += 1; }
    }
    if e >= 2047 { return s | 0x7ff0_0000_0000_0000; }
    s | ((e as u64) << 52) | (m & 0x000f_ffff_ffff_ffff)
}

fn u32 __rv_faddf(u32 a, u32 b) {
    u32 sa = a & 0x80000000, sb = b & 0x80000000;
    u32 ea = (a >> 23) & 0xff, eb = (b >> 23) & 0xff;
    u32 ma = a & 0x7fffff, mb = b & 0x7fffff;
    if ea == 0xff || eb == 0xff {
        if (ea == 0xff && ma != 0) || (eb == 0xff && mb != 0) { return 0x7fc00000; }
        if ea == 0xff && eb == 0xff { return if sa != sb { 0x7fc00000 } else { a }; }
        return if ea == 0xff { a } else { b };
    }
    if ea != 0 { ma |= 0x800000; } else { ea = 1; }
    if eb != 0 { mb |= 0x800000; } else { eb = 1; }
    if ea < eb || (ea == eb && ma < mb) {
        u32 ts = sa; sa = sb; sb = ts;
        u32 te = ea; ea = eb; eb = te;
        u32 tm = ma; ma = mb; mb = tm;
    }
    u32 fa = ma << 3, fb = mb << 3;
    u32 diff = ea - eb;
    if diff >= 27 { fb = if fb != 0 { 1 } else { 0 }; }
    else if diff > 0 {
        u32 st = if (fb & ((1 << diff) - 1)) != 0 { 1 } else { 0 };
        fb = (fb >> diff) | st;
    }
    if sa == sb { fa += fb; }
    else {
        fa -= fb;
        if fa == 0 { return 0; }
    }
    i32 e = ea as i32;
    if fa >= (1 << 27) {
        fa = (fa >> 1) | (fa & 1);
        e += 1;
    } else {
        while fa < (1 << 26) && e > 1 {
            fa <<= 1;
            e -= 1;
        }
        if e == 1 && fa < (1 << 26) { e = 0; }
    }
    __rv_round32(sa, e, fa)
}

fn u32 __rv_fsubf(u32 a, u32 b) { __rv_faddf(a, b ^ 0x80000000) }

fn u32 __rv_fmulf(u32 a, u32 b) {
    u32 s = (a ^ b) & 0x80000000;
    i32 ea = ((a >> 23) & 0xff) as i32, eb = ((b >> 23) & 0xff) as i32;
    u32 ma = a & 0x7fffff, mb = b & 0x7fffff;
    if ea == 255 || eb == 255 {
        if (ea == 255 && ma != 0) || (eb == 255 && mb != 0) { return 0x7fc00000; }
        if (ea == 0 && ma == 0) || (eb == 0 && mb == 0) { return 0x7fc00000; }
        return s | 0x7f800000;
    }
    if (ea == 0 && ma == 0) || (eb == 0 && mb == 0) { return s; }
    if ea != 0 { ma |= 0x800000; } else { ea = 1; while (ma & 0x800000) == 0 { ma <<= 1; ea -= 1; } }
    if eb != 0 { mb |= 0x800000; } else { eb = 1; while (mb & 0x800000) == 0 { mb <<= 1; eb -= 1; } }
    i32 e = ea + eb - 127;
    u64 p = (ma as u64) * (mb as u64);
    if (p >> 47) != 0 {
        e += 1;
        p = (p >> 1) | (p & 1);
    }
    u32 sh = 20;
    if e <= 0 {
        i32 sub = 1 - e;
        if sub >= 30 { return s; }
        sh += sub as u32;
        e = 0;
    }
    u64 mask = (1 as u64 << sh) - 1;
    u32 sig = ((p >> sh) as u32) | (if (p & mask) != 0 { 1 } else { 0 });
    __rv_round32(s, e, sig)
}

fn u32 __rv_fdivf(u32 a, u32 b) {
    u32 s = (a ^ b) & 0x80000000;
    i32 ea = ((a >> 23) & 0xff) as i32, eb = ((b >> 23) & 0xff) as i32;
    u32 ma = a & 0x7fffff, mb = b & 0x7fffff;
    if ea == 255 || eb == 255 {
        if (ea == 255 && ma != 0) || (eb == 255 && mb != 0) { return 0x7fc00000; }
        if ea == 255 && eb == 255 { return 0x7fc00000; }
        return if ea == 255 { s | 0x7f800000 } else { s };
    }
    if eb == 0 && mb == 0 { return if ea == 0 && ma == 0 { 0x7fc00000 } else { s | 0x7f800000 }; }
    if ea == 0 && ma == 0 { return s; }
    if ea != 0 { ma |= 0x800000; } else { ea = 1; while (ma & 0x800000) == 0 { ma <<= 1; ea -= 1; } }
    if eb != 0 { mb |= 0x800000; } else { eb = 1; while (mb & 0x800000) == 0 { mb <<= 1; eb -= 1; } }
    i32 e = ea - eb + 127;
    if ma < mb { ma <<= 1; e -= 1; }
    u64 num = (ma as u64) << 25;
    u64 den = mb as u64;
    u32 q = (num / den) as u32;
    u64 rem = num % den;
    u32 sig = (q << 1) | (if rem != 0 { 1 } else { 0 });
    if e <= 0 {
        i32 sub = 1 - e;
        if sub >= 28 { return s; }
        u32 sh = sub as u32;
        u32 st = if (sig & ((1 << sh) - 1)) != 0 { 1 } else { 0 };
        sig = (sig >> sh) | st;
        e = 0;
    }
    __rv_round32(s, e, sig)
}

fn u32 __rv_fcmpf(u32 a, u32 b) {
    if (a & 0x7fffffff) > 0x7f800000 || (b & 0x7fffffff) > 0x7f800000 { return 3; }
    if ((a | b) << 1) == 0 || a == b { return 1; }
    u32 sa = a >> 31, sb = b >> 31;
    if sa != sb { return if sa != 0 { 0 } else { 2 }; }
    if sa != 0 { return if a > b { 0 } else { 2 }; }
    if a < b { 0 } else { 2 }
}

fn u64 __rv_fadd(u64 a, u64 b) {
    u64 sa = a & 0x8000_0000_0000_0000, sb = b & 0x8000_0000_0000_0000;
    u32 ea = ((a >> 52) & 0x7ff) as u32, eb = ((b >> 52) & 0x7ff) as u32;
    u64 ma = a & 0x000f_ffff_ffff_ffff, mb = b & 0x000f_ffff_ffff_ffff;
    if ea == 0x7ff || eb == 0x7ff {
        if (ea == 0x7ff && ma != 0) || (eb == 0x7ff && mb != 0) { return 0x7ff8_0000_0000_0000; }
        if ea == 0x7ff && eb == 0x7ff { return if sa != sb { 0x7ff8_0000_0000_0000 } else { a }; }
        return if ea == 0x7ff { a } else { b };
    }
    if ea != 0 { ma |= 0x0010_0000_0000_0000; } else { ea = 1; }
    if eb != 0 { mb |= 0x0010_0000_0000_0000; } else { eb = 1; }
    if ea < eb || (ea == eb && ma < mb) {
        u64 ts = sa; sa = sb; sb = ts;
        u32 te = ea; ea = eb; eb = te;
        u64 tm = ma; ma = mb; mb = tm;
    }
    u64 fa = ma << 3, fb = mb << 3;
    u32 diff = ea - eb;
    if diff >= 56 { fb = if fb != 0 { 1 } else { 0 }; }
    else if diff > 0 {
        u64 st = if (fb & ((1 as u64 << diff) - 1)) != 0 { 1 } else { 0 };
        fb = (fb >> diff) | st;
    }
    if sa == sb { fa += fb; }
    else {
        fa -= fb;
        if fa == 0 { return 0; }
    }
    i32 e = ea as i32;
    if fa >= (1 as u64 << 56) {
        fa = (fa >> 1) | (fa & 1);
        e += 1;
    } else {
        while fa < (1 as u64 << 55) && e > 1 {
            fa <<= 1;
            e -= 1;
        }
        if e == 1 && fa < (1 as u64 << 55) { e = 0; }
    }
    __rv_round64(sa, e, fa)
}

fn u64 __rv_fsub(u64 a, u64 b) { __rv_fadd(a, b ^ 0x8000_0000_0000_0000) }

fn u64 __rv_fmul(u64 a, u64 b) {
    u64 s = (a ^ b) & 0x8000_0000_0000_0000;
    i32 ea = ((a >> 52) & 0x7ff) as i32, eb = ((b >> 52) & 0x7ff) as i32;
    u64 ma = a & 0x000f_ffff_ffff_ffff, mb = b & 0x000f_ffff_ffff_ffff;
    if ea == 2047 || eb == 2047 {
        if (ea == 2047 && ma != 0) || (eb == 2047 && mb != 0) { return 0x7ff8_0000_0000_0000; }
        if (ea == 0 && ma == 0) || (eb == 0 && mb == 0) { return 0x7ff8_0000_0000_0000; }
        return s | 0x7ff0_0000_0000_0000;
    }
    if (ea == 0 && ma == 0) || (eb == 0 && mb == 0) { return s; }
    if ea != 0 { ma |= 0x0010_0000_0000_0000; } else { ea = 1; while (ma & 0x0010_0000_0000_0000) == 0 { ma <<= 1; ea -= 1; } }
    if eb != 0 { mb |= 0x0010_0000_0000_0000; } else { eb = 1; while (mb & 0x0010_0000_0000_0000) == 0 { mb <<= 1; eb -= 1; } }
    i32 e = ea + eb - 1023;
    // 53x53 -> 106-bit product as hi:lo (each 64-bit)
    u64 al = ma & 0xffffffff, ah = ma >> 32;
    u64 bl = mb & 0xffffffff, bh = mb >> 32;
    u64 p0 = al * bl, p1 = al * bh, p2 = ah * bl, p3 = ah * bh;
    u64 mid = (p0 >> 32) + (p1 & 0xffffffff) + (p2 & 0xffffffff);
    u64 lo = (p0 & 0xffffffff) | (mid << 32);
    u64 hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    // bit 104 or 105 is set (hi bit 40 or 41)
    if (hi >> 41) != 0 {
        e += 1;
        lo = (lo >> 1) | (hi << 63) | (lo & 1);
        hi >>= 1;
    }
    // shift right by 49 so bit 104 lands at bit 55 (53 bits + 3 grs)
    u64 sig = (hi << 15) | (lo >> 49) | (if (lo & ((1 as u64 << 49) - 1)) != 0 { 1 } else { 0 });
    if e <= 0 {
        i32 sub = 1 - e;
        if sub >= 58 { return s; }
        u32 sh = sub as u32;
        u64 st = if (sig & ((1 as u64 << sh) - 1)) != 0 { 1 } else { 0 };
        sig = (sig >> sh) | st;
        e = 0;
    }
    __rv_round64(s, e, sig)
}

fn u64 __rv_fdiv(u64 a, u64 b) {
    u64 s = (a ^ b) & 0x8000_0000_0000_0000;
    i32 ea = ((a >> 52) & 0x7ff) as i32, eb = ((b >> 52) & 0x7ff) as i32;
    u64 ma = a & 0x000f_ffff_ffff_ffff, mb = b & 0x000f_ffff_ffff_ffff;
    if ea == 2047 || eb == 2047 {
        if (ea == 2047 && ma != 0) || (eb == 2047 && mb != 0) { return 0x7ff8_0000_0000_0000; }
        if ea == 2047 && eb == 2047 { return 0x7ff8_0000_0000_0000; }
        return if ea == 2047 { s | 0x7ff0_0000_0000_0000 } else { s };
    }
    if eb == 0 && mb == 0 { return if ea == 0 && ma == 0 { 0x7ff8_0000_0000_0000 } else { s | 0x7ff0_0000_0000_0000 }; }
    if ea == 0 && ma == 0 { return s; }
    if ea != 0 { ma |= 0x0010_0000_0000_0000; } else { ea = 1; while (ma & 0x0010_0000_0000_0000) == 0 { ma <<= 1; ea -= 1; } }
    if eb != 0 { mb |= 0x0010_0000_0000_0000; } else { eb = 1; while (mb & 0x0010_0000_0000_0000) == 0 { mb <<= 1; eb -= 1; } }
    i32 e = ea - eb + 1023;
    if ma < mb { ma <<= 1; e -= 1; }
    u64 q = 0, rem = ma;
    for (u32 k = 0; k < 55; k += 1) {
        q <<= 1;
        if rem >= mb {
            rem -= mb;
            q |= 1;
        }
        rem <<= 1;
    }
    u64 sig = (q << 1) | (if rem != 0 { 1 } else { 0 });
    if e <= 0 {
        i32 sub = 1 - e;
        if sub >= 58 { return s; }
        u32 sh = sub as u32;
        u64 st = if (sig & ((1 as u64 << sh) - 1)) != 0 { 1 } else { 0 };
        sig = (sig >> sh) | st;
        e = 0;
    }
    __rv_round64(s, e, sig)
}

fn u32 __rv_fcmp(u64 a, u64 b) {
    if (a & 0x7fff_ffff_ffff_ffff) > 0x7ff0_0000_0000_0000 || (b & 0x7fff_ffff_ffff_ffff) > 0x7ff0_0000_0000_0000 { return 3; }
    if ((a | b) << 1) == 0 || a == b { return 1; }
    u64 sa = a >> 63, sb = b >> 63;
    if sa != sb { return if sa != 0 { 0 } else { 2 }; }
    if sa != 0 { return if a > b { 0 } else { 2 }; }
    if a < b { 0 } else { 2 }
}

fn u64 __rv_f32_to_f64(u32 a) {
    u64 s = ((a >> 31) as u64) << 63;
    u32 e = (a >> 23) & 0xff;
    u32 m = a & 0x7fffff;
    if e == 0xff {
        if m != 0 { return 0x7ff8_0000_0000_0000; }
        return s | 0x7ff0_0000_0000_0000;
    }
    if e == 0 {
        if m == 0 { return s; }
        i32 exp = 1023 - 126;
        while (m & 0x800000) == 0 { m <<= 1; exp -= 1; }
        return s | ((exp as u64) << 52) | (((m & 0x7fffff) as u64) << 29);
    }
    s | (((e + 896) as u64) << 52) | ((m as u64) << 29)
}

fn u32 __rv_f64_to_f32(u64 a) {
    u32 s = ((a >> 32) as u32) & 0x80000000;
    i32 e = ((a >> 52) & 0x7ff) as i32;
    u64 m = a & 0x000f_ffff_ffff_ffff;
    if e == 2047 {
        if m != 0 { return 0x7fc00000; }
        return s | 0x7f800000;
    }
    if e == 0 { return s; }
    i32 ne = e - 896;
    u64 full = m | 0x0010_0000_0000_0000;
    u32 sig = ((full >> 26) as u32) | (if (full & ((1 as u64 << 26) - 1)) != 0 { 1 } else { 0 });
    if ne <= 0 {
        i32 sub = 1 - ne;
        if sub >= 28 { return s; }
        u32 sh = sub as u32;
        u32 st = if (sig & ((1 << sh) - 1)) != 0 { 1 } else { 0 };
        sig = (sig >> sh) | st;
        ne = 0;
    }
    __rv_round32(s, ne, sig)
}

fn i32 __rv_f32_to_i32(u32 a) {
    i32 e = ((a >> 23) & 0xff) as i32 - 127;
    if e < 0 { return 0; }
    u32 m = (a & 0x7fffff) | 0x800000;
    if e >= 31 { return if (a >> 31) != 0 { -2147483647 - 1 } else { 2147483647 }; }
    u32 v = if e >= 23 { m << ((e - 23) as u32) } else { m >> ((23 - e) as u32) };
    if (a >> 31) != 0 { -(v as i32) } else { v as i32 }
}

fn u32 __rv_f32_to_u32(u32 a) {
    if (a >> 31) != 0 { return 0; }
    i32 e = ((a >> 23) & 0xff) as i32 - 127;
    if e < 0 { return 0; }
    if e >= 32 { return 0xffffffff; }
    u32 m = (a & 0x7fffff) | 0x800000;
    if e >= 23 { m << ((e - 23) as u32) } else { m >> ((23 - e) as u32) }
}

fn i32 __rv_f64_to_i32(u64 a) {
    i32 e = ((a >> 52) & 0x7ff) as i32 - 1023;
    if e < 0 { return 0; }
    if e >= 31 { return if (a >> 63) != 0 { -2147483647 - 1 } else { 2147483647 }; }
    u64 m = (a & 0x000f_ffff_ffff_ffff) | 0x0010_0000_0000_0000;
    u32 v = (m >> ((52 - e) as u32)) as u32;
    if (a >> 63) != 0 { -(v as i32) } else { v as i32 }
}

fn u32 __rv_f64_to_u32(u64 a) {
    if (a >> 63) != 0 { return 0; }
    i32 e = ((a >> 52) & 0x7ff) as i32 - 1023;
    if e < 0 { return 0; }
    if e >= 32 { return 0xffffffff; }
    u64 m = (a & 0x000f_ffff_ffff_ffff) | 0x0010_0000_0000_0000;
    (m >> ((52 - e) as u32)) as u32
}

fn u32 __rv_u32_to_f32(u32 a) {
    if a == 0 { return 0; }
    i32 e = 127 + 31;
    u32 x = a;
    while (x & 0x80000000) == 0 { x <<= 1; e -= 1; }
    // bit 31 is leading 1; shift right by 5 to put at bit 26 with sticky
    u32 sig = (x >> 5) | (if (x & 0x1f) != 0 { 1 } else { 0 });
    __rv_round32(0, e, sig)
}

fn u32 __rv_i32_to_f32(i32 a) {
    if a == 0 { return 0; }
    if a < 0 { return 0x80000000 | __rv_u32_to_f32(0 - (a as u32)); }
    __rv_u32_to_f32(a as u32)
}

fn u64 __rv_u32_to_f64(u32 a) {
    if a == 0 { return 0; }
    i32 e = 1023 + 31;
    u32 x = a;
    while (x & 0x80000000) == 0 { x <<= 1; e -= 1; }
    ((e as u64) << 52) | (((x & 0x7fffffff) as u64) << 21)
}

fn u64 __rv_i32_to_f64(i32 a) {
    if a == 0 { return 0; }
    if a < 0 { return 0x8000_0000_0000_0000 | __rv_u32_to_f64(0 - (a as u32)); }
    __rv_u32_to_f64(a as u32)
}
)RIVR";

namespace {

struct SoftFP {
  IRModule& M;
  IRFunc* f;
  Block* cur = nullptr;
  Loc loc;
  Vec<Inst*> out;
  Vec<u8> arg0Orig;

  SoftFP(IRModule& m, IRFunc* fn) : M(m), f(fn) {}

  RIVR_NOINLINE u8 intTy(u8 ty) const {
    if (ty == IT_F32)
      return M.wordBits >= 32 ? (u8)IT_W : (u8)IT_I32;
    if (ty == IT_F64)
      return M.wordBits == 64 ? (u8)IT_W : (u8)IT_I64;
    return ty;
  }

  RIVR_NOINLINE Inst* mk(Op op, u8 ty, Inst* a = nullptr, Inst* b = nullptr) {
    Inst* i = f->newInst(op, ty, cur, loc, a, b);
    out.push(i);
    return i;
  }
  RIVR_NOINLINE Inst* kc(u8 ty, i64 v) {
    Inst* c = mk(Op::Const, ty);
    c->imm = canonTy(v, ty, M.wordBits);
    return c;
  }
  RIVR_NOINLINE Inst* call(const char* name, u8 ty, Inst* a, Inst* b = nullptr, Inst* c = nullptr) {
    Inst* r = mk(Op::Call, ty, a, b);
    if (c)
      addArg(r, c);
    for (u32 n = 0; n < M.funcs.n; n++)
      if (S(M.funcs[n]->name) == std::string_view(name)) {
        r->imm = n;
        return r;
      }
    fatal("internal: soft-float helper '%s' missing", name);
  }

  RIVR_NOINLINE Inst* fcmp(bool is32, Inst* a, Inst* b) {
    u8 rt = M.wordBits == 16 ? (u8)IT_I32 : (u8)IT_W;
    Inst* c = call(is32 ? "__rv_fcmpf" : "__rv_fcmp", rt, a, b);
    return M.wordBits == 16 ? mk(Op::Trunc64, IT_W, c) : c;
  }

  Inst* lower(Inst* i) {
    Inst* a = i->args.n ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    u8 wt = intTy(i->ty);
    switch (i->op) {
    case Op::Const:
      if (isFloatTy(i->ty)) {
        i->ty = wt;
        i->imm = canonTy(i->imm, wt, M.wordBits);
      }
      return nullptr;
    case Op::Bitcast:
      if (M.wordBits == 64 && (i->ty == IT_F32 || arg0Orig[i->id] == IT_F32)) {
        Inst* z = mk(Op::ZExt, IT_W, a);
        z->imm = 32;
        return z;
      }
      return a;
    case Op::FNeg:
      return mk(Op::Xor, wt, a, kc(wt, i->ty == IT_F32 ? (i64)0x80000000u : (i64)0x8000000000000000ull));
    case Op::FAbs:
      return mk(Op::And, wt, a, kc(wt, i->ty == IT_F32 ? (i64)0x7fffffffu : (i64)0x7fffffffffffffffull));
    case Op::FAdd:
      return call(i->ty == IT_F32 ? "__rv_faddf" : "__rv_fadd", wt, a, b);
    case Op::FSub:
      return call(i->ty == IT_F32 ? "__rv_fsubf" : "__rv_fsub", wt, a, b);
    case Op::FMul:
      return call(i->ty == IT_F32 ? "__rv_fmulf" : "__rv_fmul", wt, a, b);
    case Op::FDiv:
      return call(i->ty == IT_F32 ? "__rv_fdivf" : "__rv_fdiv", wt, a, b);
    case Op::FSqrt:
      return call(i->ty == IT_F32 ? "__rv_sqrtf" : "__rv_sqrt", wt, a);
    case Op::FMA:
      return call(i->ty == IT_F32 ? "__rv_fmaf" : "__rv_fma", wt, a, b, i->args[2]);
    case Op::FRound: {
      static const char* const hs[][FR_COUNT] = {{"__rv_trunc", "__rv_floor", "__rv_ceil", "__rv_round", "__rv_rint"},
                                                 {"__rv_truncf", "__rv_floorf", "__rv_ceilf", "__rv_roundf", "__rv_rintf"}};
      return call(hs[i->ty == IT_F32][i->imm], wt, a);
    }
    case Op::FMin:
    case Op::FMax: {
      // a < b ? a : b (or a > b ? a : b); note: compares are already lowered
      Inst* c = fcmp(i->ty == IT_F32, a, b);
      Inst* cond = mk(Op::Eq, IT_W, c, kc(IT_W, i->op == Op::FMin ? 0 : 2));
      Inst* sel = mk(Op::Select, wt, cond, a);
      addArg(sel, b);
      return sel;
    }
    case Op::FEq:
    case Op::FNe:
    case Op::FLt:
    case Op::FLe: {
      u8 ot = arg0Orig[i->id];
      Inst* c = fcmp(ot != IT_F64 && ot != IT_I64, a, b);
      if (i->op == Op::FEq)
        return mk(Op::Eq, IT_W, c, kc(IT_W, 1));
      if (i->op == Op::FNe)
        return mk(Op::Ne, IT_W, c, kc(IT_W, 1));
      if (i->op == Op::FLt)
        return mk(Op::Eq, IT_W, c, kc(IT_W, 0));
      return mk(Op::LeU, IT_W, c, kc(IT_W, 1));
    }
    case Op::FConv:
      if (i->ty == IT_F64)
        return call("__rv_f32_to_f64", wt, a);
      return call("__rv_f64_to_f32", wt, a);
    case Op::FToI: {
      u8 ot = arg0Orig[i->id];
      bool from32 = ot != IT_F64 && ot != IT_I64;
      bool to64 = i->ty == IT_I64 || (M.wordBits == 64 && i->ty == IT_W);
      const char* h = to64 ? (from32 ? (i->sign ? "__fixsfdi" : "__fixunssfdi") : (i->sign ? "__fixdfdi" : "__fixunsdfdi"))
                           : (from32 ? (i->sign ? "__rv_f32_to_i32" : "__rv_f32_to_u32")
                                     : (i->sign ? "__rv_f64_to_i32" : "__rv_f64_to_u32"));
      if (!to64 && M.wordBits == 16 && i->ty == IT_W)
        return mk(Op::Trunc64, IT_W, call(h, IT_I32, a));
      return call(h, i->ty, a);
    }
    case Op::IToF: {
      u8 ot = arg0Orig[i->id];
      bool to32 = i->ty == IT_F32;
      bool from64 = ot == IT_I64 || (M.wordBits == 64 && ot == IT_W);
      const char* h = from64 ? (to32 ? (i->sign ? "__floatdisf" : "__floatundisf") : (i->sign ? "__floatdidf" : "__floatundidf"))
                             : (to32 ? (i->sign ? "__rv_i32_to_f32" : "__rv_u32_to_f32")
                                     : (i->sign ? "__rv_i32_to_f64" : "__rv_u32_to_f64"));
      if (!from64 && M.wordBits == 16 && ot == IT_W) {
        Inst* e = mk(Op::Ext64, IT_I32, a);
        e->sign = i->sign;
        a = e;
      }
      return call(h, wt, a);
    }
    default:
      if (isFloatTy(i->ty))
        i->ty = wt;
      return nullptr;
    }
  }

  void run() {
    arg0Orig.resize(f->nextId);
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->id < arg0Orig.n && i->args.n)
          arg0Orig[i->id] = i->args[0]->ty;
    if (isFloatTy(f->retTy))
      f->retTy = intTy(f->retTy);
    for (u8& t : f->paramTy)
      if (isFloatTy(t))
        t = intTy(t);
    for (u32 k = 0; k < f->abi.locs.n; k++)
      f->abi.locs[k].fp = false;
    for (u32 k = 0; k < f->abi.rets.n; k++)
      f->abi.rets[k].fp = false;
    for (u8& t : f->abi.retTy)
      if (isFloatTy(t))
        t = intTy(t);
    Vec<Inst*> dead;
    for (Block* b : f->blocks) {
      cur = b;
      out.clear();
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        loc = i->loc;
        Inst* r = lower(i);
        if (!r) {
          out.push(i);
          continue;
        }
        replaceAllUses(i, r);
        dead.push(i);
      }
      b->insts.clear();
      for (Inst* i : out)
        b->insts.push(i);
    }
    for (Inst* i : dead)
      killInst(i);
    irCleanup(f);
  }
};

}  // namespace

void lowerSoftFloat(IRModule& m, IRFunc* f) {
  SoftFP s(m, f);
  s.run();
}
