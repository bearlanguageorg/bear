// rivr - generic expansion of operations a target lacks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Runs on every function after optimization, so the front end and the
// optimizer use rotates, byte swaps, leading zero counts, wide accesses,
// multiplication and division freely. What the target's Feature bits do not
// cover becomes shifts and masks, byte accesses, shift-add sequences or calls to the
// runtime helpers of the builtin soft prelude (libgcc names).
#include "simplify.h"

static u64 lowMask(u32 bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

// the bits of x as an unsigned value: its known zero high bits
static u32 unsignedBits(Inst* x, u32 W) {
  u32 b = x->zeroAbove ? x->zeroAbove : W;
  if (x->op == Op::ZExt && x->imm < b)
    b = (u32)x->imm;
  if ((x->op == Op::Load || x->op == Op::Arg) && !x->sign && x->size && x->size * 8u < b)
    b = x->size * 8u;
  if (x->op == Op::Const)
    b = 64 - (u32)__builtin_clzll(((u64)x->imm & lowMask(W)) | 1);
  return b;
}

// FT_MULSTEP: a product inline by multiply steps, by a constant or a
// multiplier of at most 16 bits, shorter than the helper's call
static bool fewSteps(Inst* x, Inst* y, u32 W) {
  return x->op == Op::Const || y->op == Op::Const || unsignedBits(x, W) <= 16 || unsignedBits(y, W) <= 16;
}

namespace {

using DivHelpers = const char* const[4];  // div, udiv, mod, umod

struct Expander {
  IRModule& M;
  IRFunc* f;
  Vec<Inst*> out;   // rebuilt instruction list of the current block
  Vec<Inst*> dead;  // replaced instructions removed after the block walk
  Block* cur = nullptr;
  u32 curIdx = 0;
  Loc loc;
  u32 W;

  Expander(IRModule& m, IRFunc* fn) : M(m), f(fn), W(m.wordBits) {}

  bool has(u64 ft) const { return (M.features & ft) != 0; }
  // the target's own helper of the word or the double word product: its
  // word products are the target's sequences
  bool ownProduct() const {
    std::string_view n = S(f->name);
    return M.ownHelpers && (n == (W == 64 ? "__muldi3" : W == 32 ? "__mulsi3"
                                                                 : "__mulhi3") ||
                            (W < 64 && n == "__muldi3"));
  }

  [[gnu::noinline]] Inst* raw(Op op, Inst* a, Inst* b) {
    Inst* i = f->newInst(op, IT_W, cur, loc, a, b);
    out.push(i);
    return i;
  }
  [[gnu::noinline]] Inst* k(i64 v) {
    Inst* c = raw(Op::Const, nullptr, nullptr);
    c->imm = canonW(v, W);
    return c;
  }
  // word operation, folded when its operands allow
  [[gnu::noinline]] Inst* w(Op op, Inst* a, Inst* b = nullptr) {
    if (b) {
      Simplified s;
      if (simplifyBinary(op, a, b, W, s))
        return s.value ? s.value : k(s.k);
    } else if (a->op == Op::Const) {
      i64 r;
      if (foldUnary(op, IT_W, IT_W, a->imm, 0, false, W, r))
        return k(r);
    }
    return raw(op, a, b);
  }
  [[gnu::noinline]] Inst* at(Inst* addr, u32 off) { return off ? w(Op::Add, addr, k(off)) : addr; }
  static u64 mask(u32 bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

  RIVR_NOINLINE u32 helper(const char* name) {
    for (u32 n = 0; n < M.funcs.n; n++)
      if (S(M.funcs[n]->name) == std::string_view(name))
        return n;
    fatal("internal: runtime helper '%s' missing", name);
  }
  RIVR_NOINLINE Inst* call(const char* name, Inst* a, Inst* b) {
    Inst* c = raw(Op::Call, a, b);
    c->imm = helper(name);
    return c;
  }

  // x << s | x >> (-s mod w) on the low w bits, counts stay below w. A
  // value rotated twice or more in the block on a word of twice its width
  // or more: the doubled value d = x << w | x once, each rotation the low
  // w bits of d >> s (a rotation is a funnel shift of x with itself: LLVM's
  // fshr(x, x, s); Hacker's Delight, 2nd ed., "Rotate Shifts")
  struct Doubled {
    Inst *x, *d;
    u32 wb;
  };
  Vec<Doubled> doubled;  // of the block
  RIVR_NOINLINE Inst* rotate(Inst* i) {
    u32 wb = (u32)i->imm, n = 0;
    Inst* x0 = i->args[0];
    Inst* s = w(Op::And, i->args[1], k(wb - 1));
    Inst* r = w(Op::And, w(Op::Neg, s), k(wb - 1));
    if (i->op == Op::RotR)
      std::swap(s, r);
    for (Inst* u : x0->users)
      n += !u->dead && u->bb == cur && (u->op == Op::RotL || u->op == Op::RotR) && u->args[0] == x0 && u->imm == wb;
    Inst* d = nullptr;
    for (Doubled& e : doubled)
      d = e.x == x0 && e.wb == wb ? e.d : d;
    if (d || (2 * wb <= W && n >= 2)) {
      if (!d) {
        Inst* hi = w(Op::Shl, x0, k(wb));
        Inst* lo = (x0->zeroAbove && x0->zeroAbove <= wb) ? x0
                   : 2 * wb == W                          ? w(Op::ShrL, hi, k(wb))
                                                          : w(Op::And, x0, k((i64)mask(wb)));
        d = w(Op::Or, hi, lo);
        doubled.push(Doubled{x0, d, wb});
      }
      return w(Op::And, w(Op::ShrL, d, r), k((i64)mask(wb)));
    }
    Inst* x = wb < W ? w(Op::And, x0, k((i64)mask(wb))) : x0;
    Inst* v = w(Op::Or, w(Op::Shl, x, s), w(Op::ShrL, x, r));
    return wb < W ? w(Op::And, v, k((i64)mask(wb))) : v;
  }

  RIVR_NOINLINE Inst* bswap(Inst* x, u32 bytes) {
    Inst* v = nullptr;
    for (u32 j = 0; j < bytes; j++) {
      Inst* b = w(Op::ShrL, x, k(8 * j));
      if (!(j + 1 == bytes && 8 * bytes == W))
        b = w(Op::And, b, k(0xff));
      b = w(Op::Shl, b, k(8 * (bytes - 1 - j)));
      v = v ? w(Op::Or, v, b) : b;
    }
    return v;
  }

  // a wide access as bytes, in target order or reversed
  bool firstHigh(bool reversed) const { return M.bigEndian != reversed; }
  // sign: the top byte extends its sign
  RIVR_NOINLINE Inst* loadBytes(Inst* addr, u32 bytes, bool reversed, bool sign = false) {
    Inst* v = nullptr;
    for (u32 j = 0; j < bytes; j++) {
      Inst* b = raw(Op::Load, at(addr, j), nullptr);
      b->size = 1;
      u32 sh = 8 * (firstHigh(reversed) ? bytes - 1 - j : j);
      b->sign = sign && sh == 8 * (bytes - 1);
      b = w(Op::Shl, b, k(sh));
      v = v ? w(Op::Or, v, b) : b;
    }
    return v;
  }
  RIVR_NOINLINE void storeBytes(Inst* addr, Inst* val, u32 bytes, bool reversed) {
    for (u32 j = 0; j < bytes; j++) {
      u32 sh = 8 * (firstHigh(reversed) ? bytes - 1 - j : j);
      Inst* s = raw(Op::Store, at(addr, j), w(Op::ShrL, val, k(sh)));
      s->ty = IT_VOID;
      s->size = 1;
    }
  }

  static bool misaligned(Inst* m) { return (m->op == Op::Load || m->op == Op::Store) && m->aux == 1; }
  // the known low bits of x: x mod 2^n == v, n returned (the trailing bits
  // of LLVM's computeKnownBits, as for its getKnownAlignment)
  RIVR_NOINLINE u32 knownLow(Inst* x, u64& v, u32 depth = 6) {
    auto tz = [](u64 a) { return a ? (u32)__builtin_ctzll(a) : 64u; };
    v = 0;
    if (x->op == Op::Const)
      v = (u64)x->imm;
    if (x->op == Op::Const || x->op == Op::Slot || x->op == Op::Global)
      return x->op == Op::Const ? 64 : tz(x->op == Op::Slot ? f->slots[(u32)x->imm].align : M.globals[(u32)x->imm].align) & 63;
    Inst* c = x->args.n == 2 && x->args[1]->op == Op::Const ? x->args[1] : nullptr;
    bool add = x->op == Op::Add || x->op == Op::Sub;
    if (!depth || !(add || (c && (x->op == Op::Mul || x->op == Op::And || (x->op == Op::Shl && (u64)c->imm < W)))))
      return 0;
    u64 a, b;
    u32 n = knownLow(x->args[0], a, depth - 1), m;
    if (add) {
      m = knownLow(x->args[1], b, depth - 1);
      v = x->op == Op::Add ? a + b : a - b;
      return n < m ? n : m;
    }
    u64 k = x->op == Op::Shl ? 1ull << c->imm : (u64)c->imm;
    if (x->op == Op::And) {
      v = a & k;
      return n > tz(k) ? n : tz(k);
    }
    v = a * k;
    return n + tz(k) < 64 ? n + tz(k) : 64;
  }
  // an integer access whose known address bits are not a multiple of its size
  bool provablyMisaligned(Inst* m) {
    u64 v;
    u32 n = knownLow(m->args[0], v);
    bool w = (m->op == Op::Load ? m->ty : m->args[1]->ty) == IT_W;
    return w && !m->vol && m->size > 1 && (v & (m->size - 1u) & mask(n));
  }
  RIVR_NOINLINE static Inst* onlyUser(Inst* i) {
    Inst* x = nullptr;
    for (Inst* u : i->users) {
      if (u->op == Op::DbgValue)
        continue;
      if (x)
        return nullptr;
      x = u;
    }
    return x;
  }
  // a misaligned load that its byte swap reads in reversed order
  bool swappedLoad(Inst* ld, Inst* next) {
    if (ld->vol)
      return false;
    Inst* u = onlyUser(ld);
    return u && u == next && u->op == Op::Bswap && u->imm == ld->size * 8u;
  }
  RIVR_NOINLINE bool canSinkLoad(Inst* ld, Inst* use) {
    if (ld->bb != use->bb || ld->vol)
      return false;
    bool after = false;
    for (Inst* x : ld->bb->insts) {
      if (x == ld) {
        after = true;
        continue;
      }
      if (x == use)
        return after;
      if (!after || x->dead || x->op == Op::DbgValue)
        continue;
      if (x->op == Op::Store) {
        if (mayAlias(M, x->args[0], x->size, ld->args[0], ld->size, [](Inst*) { return false; }, x->tc, ld->tc))
          return false;
      } else if (x->op == Op::VStore || isMemWrite(x->op) || isCall(x->op) || x->op == Op::Syscall || x->op == Op::Asm || x->op == Op::Bsp || x->vol) {
        return false;
      }
    }
    return false;
  }
  // a byte swap whose stores all write its operand's bytes reversed
  RIVR_NOINLINE bool swappedStores(Inst* s) {
    bool any = false;
    for (Inst* u : s->users) {
      if (u->op == Op::DbgValue)
        continue;
      if (!(u->op == Op::Store && misaligned(u) && u->args[1] == s && u->args[0] != s && u->size * 8u == s->imm))
        return false;
      any = true;
    }
    return any;
  }

  // the steps from an odd n > 1 to a smaller odd m, f(m, sh, s, factor):
  // n = (m << sh) + s or n = m (2^sh + s), s = 1 or -1
  template <class F>
  void mulSteps(u64 n, F f) {
    for (i32 s = -1; s <= 1; s += 2) {
      u64 m = n - (u64)(i64)s;
      if (m) {
        u32 sh = (u32)__builtin_ctzll(m);
        f(m >> sh, sh, s, false);
      }
      for (u32 sh = 1; sh < W; sh++) {
        u64 d = ((u64)1 << sh) + (u64)(i64)s;
        if (d > 1 && d < n && n % d == 0)
          f(n / d, sh, s, true);
      }
    }
  }
  // a step's instructions: one for an add or subtract with a shift that shAdd or shSub has
  u32 stepOps(u32 sh, i32 s) { return ((s > 0 ? M.shAdd : M.shSub) >> sh & 1) ? 1 : 2; }
  // the fewest instructions computing x n for an odd n by shifts, adds and
  // subtracts, branch and bound, above bound if none fits (Bernstein,
  // "Multiplication by Integer Constants", Software: Practice and Experience 16(7), 1986)
  RIVR_NOINLINE u32 mulCost(u64 n, u32 bound) {
    if (n == 1)
      return 0;
    u32 best = bound + 1;
    mulSteps(n, [&](u64 m, u32 sh, i32 s, bool) {
      u32 c = stepOps(sh, s);
      if (c < best)
        c += mulCost(m, best - 1 - c);
      if (c < best)
        best = c;
    });
    return best;
  }
  RIVR_NOINLINE Inst* mulChain(Inst* x, u64 n, u32 cost) {
    if (n == 1)
      return x;
    Inst* r = nullptr;
    mulSteps(n, [&](u64 m, u32 sh, i32 s, bool factor) {
      u32 c = stepOps(sh, s);
      if (r || c > cost || c + mulCost(m, cost - c) != cost)
        return;
      Inst* y = mulChain(x, m, cost - c);
      r = w(s > 0 ? Op::Add : Op::Sub, w(Op::Shl, y, k(sh)), factor ? y : x);
    });
    return r;
  }
  // a product with a constant by at most budget instructions: the odd
  // part's chain and a shift, or the negated constant's and a negation
  RIVR_NOINLINE Inst* mulConst(Inst* x, u64 c, u32 budget) {
    u64 neg = (0 - c) & mask(W);
    u32 t = (u32)__builtin_ctzll(c), tn = (u32)__builtin_ctzll(neg);
    u32 cp = mulCost(c >> t, budget) + (t > 0), cn = mulCost(neg >> tn, budget) + (tn > 0) + 1;
    if (cp > budget && cn > budget)
      return nullptr;
    bool p = cp <= cn;
    u32 sh = p ? t : tn;
    Inst* r = mulChain(x, (p ? c : neg) >> sh, (p ? cp : cn - 1) - (sh > 0));
    r = sh ? w(Op::Shl, r, k(sh)) : r;
    return p ? r : w(Op::Neg, r);
  }
  // a product with a constant as shifts and adds where they are cheaper, or
  // null: what mulDigits signed digits take (d shifts, d - 1 adds; of a
  // constant that fits mulImm bits mulImmDigits), at least two instructions
  RIVR_NOINLINE Inst* mulK(Inst* x, u64 c) {
    if (!c)
      return k(0);
    i64 sc = (i64)(c << (64 - W)) >> (64 - W);
    bool imm = M.mulImm && sc >= -(1ll << (M.mulImm - 1)) && sc < 1ll << (M.mulImm - 1);
    u32 d = !has(FT_MUL) ? 4 : imm ? M.mulImmDigits
                                   : M.mulDigits;
    if (has(FT_MUL) && !d && !M.shAdd)
      return nullptr;
    return mulConst(x, c, d > 1 ? 2 * d - 1 : 2);
  }

  // a constant divisor's quotient or remainder by shifts or a
  // multiplication, null for other divisors
  RIVR_NOINLINE Inst* divConst(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    bool sign = i->op == Op::DivS || i->op == Op::RemS, rem = i->op == Op::RemS || i->op == Op::RemU;
    u64 c = b->op == Op::Const ? (u64)b->imm & mask(W) : 0;
    if (!c)
      return nullptr;
    bool negd = sign && c >> (W - 1) & 1;
    u64 ad = negd ? (0 - c) & mask(W) : c;
    // a nonnegative dividend (known zero high bits) divides unsigned
    if (sign && !negd && a->zeroAbove)
      sign = false;
    if (ad == 1)
      return rem ? k(0) : negd ? w(Op::Neg, a)
                               : a;
    if (!(ad & (ad - 1))) {
      u32 sh = (u32)__builtin_ctzll(ad);
      if (!sign)
        return rem ? w(Op::And, a, k((i64)(c - 1))) : w(Op::ShrL, a, k(sh));
      // round toward zero: add |d| - 1 to negative dividends first
      Inst* bias = w(Op::ShrL, w(Op::ShrA, a, k(W - 1)), k(W - sh));
      Inst* t = w(Op::Add, a, bias);
      if (rem)
        return w(Op::Sub, a, w(Op::And, t, k((i64)(0 - ad))));
      Inst* q = w(Op::ShrA, t, k(sh));
      return negd ? w(Op::Neg, q) : q;
    }
    // other constants by a multiplication (Granlund and Montgomery,
    // "Division by Invariant Integers using Multiplication", PLDI 1994);
    // -Oz keeps hardware divide/remainder to avoid the multi-op magic sequence
    if (M.size >= 2 && has(FT_DIV) && (!rem || has(FT_REM)))
      return nullptr;
    if (!has(FT_MUL) && !has(FT_MULSTEP))
      return nullptr;
    Inst* q = sign ? divSigned(a, ad) : divUnsigned(a, c);
    if (!rem)
      return negd ? w(Op::Neg, q) : q;
    remQuot = has(FT_REM) ? nullptr : q;
    Inst* p = mulK(q, ad);
    return w(Op::Sub, a, p ? p : w(Op::Mul, q, k((i64)ad)));
  }
  // with a divide instruction: the sequence where its latency on the
  // critical path, by the CPU model, is below the divide's (or no model);
  // a remainder weighs its quotient alone where a divide needs the same
  // product and difference after it (no FT_REM)
  Inst* remQuot = nullptr;
  RIVR_NOINLINE Inst* divFast(Inst* i) {
    u32 mark = out.n;
    remQuot = nullptr;
    Inst* r = divConst(i);
    if (!r || !M.latDiv)
      return r;
    Vec<u32> depth;
    depth.resize(out.n - mark);
    u32 d = 0;
    for (u32 j = mark; j < out.n; j++) {
      Op o = out[j]->op;
      u32 in = 0, lat = o == Op::Const                                     ? 0
                        : o == Op::Mul || o == Op::MulHU || o == Op::MulHS ? M.latMul
                        : o == Op::Shl || o == Op::ShrL || o == Op::ShrA   ? M.latShift
                                                                           : M.latAlu;
      for (Inst* y : out[j]->args)
        for (u32 t = mark; t < j; t++)
          if (out[t] == y && depth[t - mark] > in)
            in = depth[t - mark];
      depth[j - mark] = in + lat;
      if (remQuot ? out[j] == remQuot : in + lat > d)
        d = in + lat;
    }
    if (d < M.latDiv)
      return r;
    for (u32 j = out.n; j-- > mark;)
      for (Inst* y : out[j]->args)
        removeUser(y, out[j]);
    out.resize(mark);
    return nullptr;
  }

  RIVR_NOINLINE Inst* divide(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    bool sign = i->op == Op::DivS || i->op == Op::RemS, rem = i->op == Op::RemS || i->op == Op::RemU;
    if (Inst* r = divConst(i))
      return r;
    static const DivHelpers names[] = {
        {"__divhi3", "__udivhi3", "__modhi3", "__umodhi3"},
        {"__divsi3", "__udivsi3", "__modsi3", "__umodsi3"},
        {"__divdi3", "__udivdi3", "__moddi3", "__umoddi3"},
    };
    const char* h = names[W == 64 ? 2 : W == 32][(rem ? 2 : 0) + !sign];
    // the target's own helper is its sequence for the operation
    if (M.ownHelpers && S(f->name) == std::string_view(h))
      return nullptr;
    // the generic ones (64-bit words with multiplication) divide unsigned
    // words by the reciprocal, when called
    if (!M.ownHelpers && W == 64 && has(FT_MUL) && divHelper(f, names[2])) {
      if (sign)
        fatal("internal: signed division in '%s'", S(f->name));
      return divCalled(names[2]) ? divRecip(a, b, rem) : nullptr;
    }
    return call(h, a, b);
  }
  static bool divHelper(IRFunc* g, const DivHelpers& names) {
    for (const char* n : names)
      if (S(g->name) == std::string_view(n))
        return true;
    return false;
  }
  // whether a reachable function other than the helpers divides by a
  // variable or calls one
  RIVR_NOINLINE bool divCalled(const DivHelpers& names) {
    auto helper = [&](IRFunc* g) { return divHelper(g, names); };
    for (IRFunc* g : M.funcs) {
      if (helper(g) || (g->index < M.reach.n && !M.reach[g->index]))
        continue;
      for (Block* b : g->blocks)
        for (Inst* i : b->insts) {
          if (i->dead)
            continue;
          if (i->op == Op::Call && helper(M.funcs[i->imm]))
            return true;
          bool div = i->op == Op::DivS || i->op == Op::DivU || i->op == Op::RemS || i->op == Op::RemU;
          if (div && i->ty == IT_W && !(i->args[1]->op == Op::Const && (u64)i->args[1]->imm & mask(W)))
            return true;
        }
    }
    return false;
  }
  // the leading zeros s of a word x (W - 1 for 0) by a binary search, and x << s
  RIVR_NOINLINE Inst* clzSearch(Inst* x, Inst*& norm) {
    Inst* s = k(0);
    for (i32 l = (i32)log2u(W) - 1; l >= 0; l--) {
      Inst* sh = w(Op::Shl, w(Op::Eq, w(Op::ShrL, x, k(W - (1u << l))), k(0)), k(l));
      x = w(Op::Shl, x, sh);
      s = w(Op::Add, s, sh);
    }
    norm = x;
    return s;
  }
  // the low n bits at the top and ones below them, so that 0 counts n
  RIVR_NOINLINE Inst* clz(Inst* x, u32 n) {
    Inst* norm;
    if (n < W)
      return clzSearch(w(Op::Or, w(Op::Shl, x, k(W - n)), k((i64)mask(W - n))), norm);
    Inst* s = clzSearch(x, norm);
    return w(Op::Add, s, w(Op::Xor, w(Op::ShrL, norm, k(W - 1)), k(1)));
  }
  // trailing zeros via clz(x & -x): x == 0 ? n : (n - 1) - clz(x & -x, n)
  RIVR_NOINLINE Inst* ctz(Inst* x, u32 n) {
    if (n < W)
      x = w(Op::And, x, k((i64)mask(n)));
    Inst* lsb = w(Op::And, x, w(Op::Neg, x));
    Inst* c;
    if (has(FT_CLZ)) {
      c = raw(Op::Clz, lsb, nullptr);
      c->imm = n;
    } else {
      c = clz(lsb, n);
    }
    Inst* isz = w(Op::Eq, x, k(0));
    Inst* nz = w(Op::Sub, k(n - 1), c);
    if (has(FT_SELECT)) {
      Inst* sel = raw(Op::Select, isz, k(n));
      addArg(sel, nz);
      return sel;
    }
    return w(Op::Add, nz, w(Op::And, k(n + 1), w(Op::Neg, isz)));
  }
  // branchless SWAR parallel bit-count (Hacker's Delight, 2nd ed., Fig. 5-2)
  RIVR_NOINLINE Inst* popcnt(Inst* x, u32 n) {
    if (n < W)
      x = w(Op::And, x, k((i64)mask(n)));
    u64 m1 = 0x5555555555555555ull & mask(n);
    u64 m2 = 0x3333333333333333ull & mask(n);
    u64 m4 = 0x0f0f0f0f0f0f0f0full & mask(n);
    x = w(Op::Sub, x, w(Op::And, w(Op::ShrL, x, k(1)), k((i64)m1)));
    x = w(Op::Add, w(Op::And, x, k((i64)m2)), w(Op::And, w(Op::ShrL, x, k(2)), k((i64)m2)));
    x = w(Op::And, w(Op::Add, x, w(Op::ShrL, x, k(4))), k((i64)m4));
    if (n >= 16)
      x = w(Op::Add, x, w(Op::ShrL, x, k(8)));
    if (n >= 32)
      x = w(Op::Add, x, w(Op::ShrL, x, k(16)));
    if (n == 64)
      x = w(Op::Add, x, w(Op::ShrL, x, k(32)));
    return n == 8 ? x : w(Op::And, x, k(0x7f));
  }
  // byte swap plus three SWAR intra-byte bit swaps
  RIVR_NOINLINE Inst* bitrev(Inst* x, u32 n) {
    if (n > 8) {
      if (has(FT_BSWAP)) {
        Inst* s = raw(Op::Bswap, x, nullptr);
        s->imm = n;
        x = s;
      } else {
        x = bswap(x, n / 8);
      }
    } else if (n < W) {
      x = w(Op::And, x, k(0xff));
    }
    u64 m1 = 0x5555555555555555ull & mask(n);
    u64 m2 = 0x3333333333333333ull & mask(n);
    u64 m4 = 0x0f0f0f0f0f0f0f0full & mask(n);
    x = w(Op::Or, w(Op::Shl, w(Op::And, x, k((i64)m1)), k(1)), w(Op::And, w(Op::ShrL, x, k(1)), k((i64)m1)));
    x = w(Op::Or, w(Op::Shl, w(Op::And, x, k((i64)m2)), k(2)), w(Op::And, w(Op::ShrL, x, k(2)), k((i64)m2)));
    return w(Op::Or, w(Op::Shl, w(Op::And, x, k((i64)m4)), k(4)), w(Op::And, w(Op::ShrL, x, k(4)), k((i64)m4)));
  }
  RIVR_NOINLINE Inst* crc32(Inst* crc, Inst* val, u32 bytes, bool castagnoli) {
    Inst* tbl = raw(Op::Global, nullptr, nullptr);
    tbl->imm = crc32Table(M, castagnoli);
    if (W > 32)
      crc = w(Op::And, crc, k(0xffffffffll));
    for (u32 j = 0; j < bytes; j++) {
      Inst* byte = j ? w(Op::ShrL, val, k(8 * j)) : val;
      Inst* idx = w(Op::And, w(Op::Xor, crc, byte), k(0xff));
      Inst* addr = w(Op::Add, tbl, w(Op::Shl, idx, k(2)));
      Inst* entry = raw(Op::Load, addr, nullptr);
      entry->size = 4;
      entry->sign = false;
      crc = w(Op::Xor, w(Op::ShrL, crc, k(8)), entry);
    }
    return crc;
  }
  // high word of unsigned word product without hardware multiply
  RIVR_NOINLINE Inst* mulHU(Inst* a, Inst* b) {
    u32 h = W / 2;
    Inst* hm = k((i64)mask(h));
    const char* fn = W == 64 ? "__muldi3" : W == 32 ? "__mulsi3"
                                                    : "__mulhi3";
    Inst *a0 = w(Op::And, a, hm), *a1 = w(Op::ShrL, a, k(h));
    Inst *b0 = w(Op::And, b, hm), *b1 = w(Op::ShrL, b, k(h));
    Inst *p00 = call(fn, a0, b0), *p01 = call(fn, a0, b1);
    Inst *p10 = call(fn, a1, b0), *p11 = call(fn, a1, b1);
    Inst* mid = w(Op::Add, w(Op::Add, w(Op::ShrL, p00, k(h)), w(Op::And, p01, hm)), w(Op::And, p10, hm));
    return w(Op::Add, w(Op::Add, p11, w(Op::Add, w(Op::ShrL, p01, k(h)), w(Op::ShrL, p10, k(h)))),
             w(Op::ShrL, mid, k(h)));
  }
  // carry-less multiplication over GF(2) by an inline loop over the multiplier's bits
  RIVR_NOINLINE Inst* clmul(Inst* a, Inst* b, u32 n, bool hi) {
    if (n < W) {
      a = w(Op::And, a, k((i64)mask(n)));
      b = w(Op::And, b, k((i64)mask(n)));
    }
    Inst* z = k(0);
    Inst* b0 = hi ? w(Op::ShrL, b, k(1)) : b;
    Inst* k0 = hi ? k(1) : nullptr;
    auto mkBlk = [&]() { return f->newBlock(); };
    auto addInst = [&](Block* blk, Op op, Inst* x = nullptr, Inst* y = nullptr) {
      return f->emitEnd(blk, op, IT_W, loc, x, y);
    };
    Block *pre = cur, *hdr = mkBlk(), *body = mkBlk(), *exit = mkBlk();
    for (Block* s : pre->succs) {
      exit->succs.push(s);
      for (u32 p = 0; p < s->preds.n; p++)
        if (s->preds[p] == pre)
          s->preds[p] = exit;
    }
    pre->succs.clear();
    pre->succs.push(hdr);
    Inst* pbr = raw(Op::Br, nullptr, nullptr);
    pbr->ty = IT_VOID;
    pbr->tgt[0] = hdr;
    pre->insts.clear();
    for (Inst* x : out) {
      x->bb = pre;
      pre->insts.push(x);
    }
    out.clear();
    doubled.clear();

    hdr->preds.push(pre);
    hdr->preds.push(body);
    hdr->succs.push(body);
    hdr->succs.push(exit);
    body->preds.push(hdr);
    body->succs.push(hdr);
    exit->preds.push(hdr);

    Inst* pRes = addInst(hdr, Op::Phi);
    Inst* pB = addInst(hdr, Op::Phi);
    Inst* pA = hi ? nullptr : addInst(hdr, Op::Phi);
    Inst* pK = hi ? addInst(hdr, Op::Phi) : nullptr;
    Inst* k0h = addInst(hdr, Op::Const);
    k0h->imm = 0;
    Inst* cond = addInst(hdr, Op::Ne, pB, k0h);
    Inst* cbr = addInst(hdr, Op::CondBr, cond);
    cbr->ty = IT_VOID;
    cbr->tgt[0] = body;
    cbr->tgt[1] = exit;

    Inst* k1 = addInst(body, Op::Const);
    k1->imm = 1;
    Inst* bit = addInst(body, Op::And, pB, k1);
    Inst* msk = addInst(body, Op::Neg, bit);
    Inst *term, *nA = nullptr, *nK = nullptr;
    if (hi) {
      Inst* kn = addInst(body, Op::Const);
      kn->imm = canonW((i64)n, W);
      Inst* sh = addInst(body, Op::Sub, kn, pK);
      term = addInst(body, Op::ShrL, a, sh);
      nK = addInst(body, Op::Add, pK, k1);
    } else {
      term = pA;
      nA = addInst(body, Op::Shl, pA, k1);
    }
    Inst* nRes = addInst(body, Op::Xor, pRes, addInst(body, Op::And, term, msk));
    Inst* nB = addInst(body, Op::ShrL, pB, k1);
    Inst* bbr = addInst(body, Op::Br);
    bbr->ty = IT_VOID;
    bbr->tgt[0] = hdr;

    addArg(pRes, z);
    addArg(pRes, nRes);
    addArg(pB, b0);
    addArg(pB, nB);
    if (hi) {
      addArg(pK, k0);
      addArg(pK, nK);
    } else {
      addArg(pA, a);
      addArg(pA, nA);
    }

    cur = exit;
    f->cfgEpoch++;
    return !hi && n < W ? w(Op::And, pRes, k((i64)mask(n))) : pRes;
  }

  RIVR_NOINLINE bool wordAligned(Inst* a) const {
    u32 wb = W / 8;
    if (a->op == Op::Slot)
      return f->slots[(u32)a->imm].align >= wb;
    return a->op == Op::Add && a->args[0]->op == Op::Slot && f->slots[(u32)a->args[0]->imm].align >= wb &&
           a->args[1]->op == Op::Const && ((u64)a->args[1]->imm % wb) == 0;
  }

  RIVR_NOINLINE Block* splitForLoop(Block*& hdr, Block*& body) {
    Block* pre = cur;
    hdr = f->newBlock();
    body = f->newBlock();
    Block* exit = f->newBlock();
    for (Block* s : pre->succs) {
      exit->succs.push(s);
      for (u32 p = 0; p < s->preds.n; p++)
        if (s->preds[p] == pre)
          s->preds[p] = exit;
    }
    pre->succs.clear();
    pre->succs.push(hdr);
    Inst* pbr = raw(Op::Br, nullptr, nullptr);
    pbr->ty = IT_VOID;
    pbr->tgt[0] = hdr;
    pre->insts.clear();
    for (Inst* x : out) {
      x->bb = pre;
      pre->insts.push(x);
    }
    out.clear();
    doubled.clear();
    hdr->preds.push(pre);
    hdr->preds.push(body);
    hdr->succs.push(body);
    hdr->succs.push(exit);
    body->preds.push(hdr);
    body->succs.push(hdr);
    exit->preds.push(hdr);
    return exit;
  }

  Inst* addBlkInst(Block* blk, Op op, u8 ty = IT_W, Inst* x = nullptr, Inst* y = nullptr) {
    return f->emitEnd(blk, op, ty, loc, x, y);
  }

  RIVR_NOINLINE void expandMemSet(Inst* i) {
    Inst *dst = i->args[0], *val = i->args[1], *len = i->args[2];
    if (len->op == Op::Const && len->imm == 0)
      return;
    u32 wb = W / 8;
    bool wordMode = val->op == Op::Const && len->op == Op::Const && len->imm > 0 && ((u64)len->imm % wb) == 0 && (has(FT_MISALIGNED) || wordAligned(dst));
    u32 step = wordMode ? wb : 1;
    Inst* sv = val;
    if (wordMode) {
      u64 b = (u8)val->imm;
      sv = k((i64)(b * 0x0101010101010101ull));
      if ((u64)len->imm <= 64) {
        for (u64 off = 0; off < (u64)len->imm; off += wb) {
          Inst* st = raw(Op::Store, at(dst, (u32)off), sv);
          st->ty = IT_VOID;
          st->size = (u8)wb;
        }
        return;
      }
    }
    Block *hdr = nullptr, *body = nullptr;
    Block* exit = splitForLoop(hdr, body);
    Inst* pD = addBlkInst(hdr, Op::Phi);
    Inst* pN = addBlkInst(hdr, Op::Phi);
    Inst* k0 = addBlkInst(hdr, Op::Const);
    k0->imm = 0;
    Inst* cond = addBlkInst(hdr, Op::Ne, IT_W, pN, k0);
    Inst* cbr = addBlkInst(hdr, Op::CondBr, IT_VOID, cond);
    cbr->tgt[0] = body;
    cbr->tgt[1] = exit;

    Inst* st = addBlkInst(body, Op::Store, IT_VOID, pD, sv);
    st->size = (u8)step;
    Inst* ks = addBlkInst(body, Op::Const);
    ks->imm = (i64)step;
    Inst* nD = addBlkInst(body, Op::Add, IT_W, pD, ks);
    Inst* nN = addBlkInst(body, Op::Sub, IT_W, pN, ks);
    Inst* bbr = addBlkInst(body, Op::Br, IT_VOID);
    bbr->tgt[0] = hdr;

    addArg(pD, dst);
    addArg(pD, nD);
    addArg(pN, len);
    addArg(pN, nN);
    cur = exit;
    f->cfgEpoch++;
  }

  RIVR_NOINLINE void expandMemCopy(Inst* i) {
    Inst *dst = i->args[0], *src = i->args[1], *len = i->args[2];
    if (len->op == Op::Const && len->imm == 0)
      return;
    u32 wb = W / 8;
    bool wordMode = len->op == Op::Const && len->imm > 0 && ((u64)len->imm % wb) == 0 && (has(FT_MISALIGNED) || (wordAligned(dst) && wordAligned(src)));
    u32 step = wordMode ? wb : 1;
    if (wordMode && (u64)len->imm <= 64) {
      for (u64 off = 0; off < (u64)len->imm; off += wb) {
        Inst* ld = raw(Op::Load, at(src, (u32)off), nullptr);
        ld->size = (u8)wb;
        Inst* st = raw(Op::Store, at(dst, (u32)off), ld);
        st->ty = IT_VOID;
        st->size = (u8)wb;
      }
      return;
    }
    Block *hdr = nullptr, *body = nullptr;
    Block* exit = splitForLoop(hdr, body);
    Inst* pD = addBlkInst(hdr, Op::Phi);
    Inst* pS = addBlkInst(hdr, Op::Phi);
    Inst* pN = addBlkInst(hdr, Op::Phi);
    Inst* k0 = addBlkInst(hdr, Op::Const);
    k0->imm = 0;
    Inst* cond = addBlkInst(hdr, Op::Ne, IT_W, pN, k0);
    Inst* cbr = addBlkInst(hdr, Op::CondBr, IT_VOID, cond);
    cbr->tgt[0] = body;
    cbr->tgt[1] = exit;

    Inst* ld = addBlkInst(body, Op::Load, IT_W, pS);
    ld->size = (u8)step;
    Inst* st = addBlkInst(body, Op::Store, IT_VOID, pD, ld);
    st->size = (u8)step;
    Inst* ks = addBlkInst(body, Op::Const);
    ks->imm = (i64)step;
    Inst* nD = addBlkInst(body, Op::Add, IT_W, pD, ks);
    Inst* nS = addBlkInst(body, Op::Add, IT_W, pS, ks);
    Inst* nN = addBlkInst(body, Op::Sub, IT_W, pN, ks);
    Inst* bbr = addBlkInst(body, Op::Br, IT_VOID);
    bbr->tgt[0] = hdr;

    addArg(pD, dst);
    addArg(pD, nD);
    addArg(pS, src);
    addArg(pS, nS);
    addArg(pN, len);
    addArg(pN, nN);
    cur = exit;
    f->cfgEpoch++;
  }
  // the table of the reciprocal's first 11 bits, floor((2^19 - 3 * 2^8) / d9)
  // for the top 9 bits d9 of the normalized divisor
  RIVR_NOINLINE u32 recipTable() {
    Sym nm = strtab.intern(".Lrecip");
    for (u32 g = 0; g < M.globals.n; g++)
      if (M.globals[g].name == nm)
        return g;
    Global& g = M.globals.add();
    g.name = nm;
    g.align = 2;
    for (u32 d9 = 256; d9 < 512; d9++) {
      u32 v = 0x7fd00 / d9;
      g.data.push((u8)(M.bigEndian ? v >> 8 : v));
      g.data.push((u8)(M.bigEndian ? v : v >> 8));
    }
    return M.globals.n - 1;
  }
  // n / d or n % d of 64-bit words, branch free: d normalized by its leading
  // zeros (Clz or a binary search), its reciprocal floor((2^128 - 1) / d) - 2^64
  // and the 2/1 division by it (Möller and Granlund, "Improved division by
  // invariant integers", IEEE Trans. Computers 60(2), 2011, algorithms 2
  // and 4, as GMP's invert_limb and udiv_qrnnd_preinv); n / 0 is ~0, n % 0 n
  RIVR_NOINLINE Inst* divRecip(Inst* n, Inst* d, bool rem) {
    Inst *x, *s;
    if (has(FT_CLZ)) {
      s = raw(Op::Clz, d, nullptr);
      s->imm = 64;
      x = w(Op::Shl, d, s);
    } else {
      s = clzSearch(d, x);
    }
    Inst* u1 = w(Op::ShrL, w(Op::ShrL, n, k(1)), w(Op::Sub, k(63), s));
    Inst* u0 = w(Op::Shl, n, s);
    Inst* tab = raw(Op::Global, nullptr, nullptr);
    tab->imm = recipTable();
    Inst* v0 = raw(Op::Load, w(Op::Add, tab, w(Op::And, w(Op::ShrL, x, k(54)), k(0x1fe))), nullptr);
    v0->size = 2;
    Inst* d40 = w(Op::Add, w(Op::ShrL, x, k(24)), k(1));
    Inst* v1 = w(Op::Sub, w(Op::Sub, w(Op::Shl, v0, k(11)), w(Op::ShrL, w(Op::Mul, w(Op::Mul, v0, v0), d40), k(40))), k(1));
    Inst* v2 = w(Op::Add, w(Op::Shl, v1, k(13)),
                 w(Op::ShrL, w(Op::Mul, v1, w(Op::Sub, k(1ll << 60), w(Op::Mul, v1, d40))), k(47)));
    Inst* d0 = w(Op::And, x, k(1));
    Inst* e = w(Op::Sub, w(Op::And, w(Op::ShrL, v2, k(1)), w(Op::Neg, d0)), w(Op::Mul, v2, w(Op::Add, w(Op::ShrL, x, k(1)), d0)));
    Inst* v3 = w(Op::Add, w(Op::Shl, v2, k(31)), w(Op::ShrL, w(Op::MulHU, v2, e), k(1)));
    Inst* t = w(Op::Add, w(Op::Mul, v3, x), x);
    Inst* v = w(Op::Sub, v3, w(Op::Add, w(Op::Add, w(Op::MulHU, v3, x), x), w(Op::LtU, t, x)));
    // the quotient estimate of (u1 u0) / x, corrected at most twice
    Inst* q0 = w(Op::Add, w(Op::Mul, v, u1), u0);
    Inst* q = w(Op::Add, w(Op::Add, w(Op::MulHU, v, u1), w(Op::Add, u1, k(1))), w(Op::LtU, q0, u0));
    Inst* r = w(Op::Sub, u0, w(Op::Mul, q, x));
    Inst* c = w(Op::LtU, q0, r);
    q = w(Op::Sub, q, c);
    r = w(Op::Add, r, w(Op::And, w(Op::Neg, c), x));
    c = w(Op::LeU, x, r);
    q = w(Op::Add, q, c);
    r = w(Op::Sub, r, w(Op::And, w(Op::Neg, c), x));
    Inst* z = w(Op::Neg, w(Op::Eq, d, k(0)));
    if (!rem)
      return w(Op::Or, q, z);
    r = w(Op::ShrL, r, s);
    return w(Op::Xor, r, w(Op::And, w(Op::Xor, r, n), z));
  }
  // a value of N + 1 bits: top is bit N
  struct Wide {
    bool top;
    u64 lo;
  };
  // floor((hi * 2^N + lo) / d) for d < 2^N, the quotient at most N + 1 bits
  static Wide divWide(u64 hi, u64 lo, u64 d, u32 N) {
    u64 r = 0, q = 0;
    bool top = false;
    for (u32 j = 2 * N; j-- > 0;) {
      bool carry = r >> (N - 1) & 1;
      r = ((r << 1) | (j >= N ? hi >> (j - N) & 1 : lo >> j & 1)) & mask(N);
      top = top || (q >> (N - 1) & 1);
      q = q << 1 & mask(N);
      if (carry || r >= d) {
        r = (r - d) & mask(N);
        q |= 1;
      }
    }
    return {top, q};
  }
  RIVR_NOINLINE static u32 ceilLog2(u64 d) {
    u32 l = 0;
    while (l < 64 && (1ull << l) < d)
      l++;
    return l;
  }
  static Wide half(Wide v, u32 N) { return Wide{false, v.lo >> 1 | (u64)v.top << (N - 1)}; }
  // CHOOSE_MULTIPLIER (figure 6.2) for N-bit words, 1 < d < 2^N, d <= 2^prec:
  // the multiplier m of N + 1 bits and the shift sh, n / d = m * n >> (N + sh)
  // for every n < 2^prec; every multiplier above low up to m does (theorem 4.2)
  RIVR_NOINLINE static Wide chooseMultiplier(u64 d, u32 N, u32 prec, u32& sh, Wide* low = nullptr) {
    u32 l = ceilLog2(d), x = N + l - prec;
    sh = l;
    Wide lo = divWide(1ull << l, 0, d, N);
    Wide hi = divWide((1ull << l) + (x >= N ? 1ull << (x - N) : 0), x >= N ? 0 : 1ull << x, d, N);
    while (sh > 0 && half(lo, N).lo < half(hi, N).lo) {
      lo = half(lo, N);
      hi = half(hi, N);
      sh--;
    }
    if (low)
      *low = lo;
    return hi;
  }
  u32 constCost(u64 v) const { return M.cost ? M.cost->constCost(canonW((i64)v, W)) : 1; }
  // the multiplier of the lowest constant cost in (lo, hi]: hi with low bits
  // cleared, the most where equal
  u64 cheapest(u64 lo, u64 hi) const {
    u64 best = hi;
    for (u32 t = 1; t < W && (hi >> t << t) > lo; t++)
      if (constCost(hi >> t << t) <= constCost(best))
        best = hi >> t << t;
    return best;
  }
  // the bits of x as an unsigned value, and as a signed one (|x| <= 2^(b - 1))
  u32 unsignedBits(Inst* x) const { return ::unsignedBits(x, W); }
  RIVR_NOINLINE u32 signedBits(Inst* x) const {
    u32 b = unsignedBits(x);
    b = b < W ? b + 1 : W;
    if (x->op == Op::SExt && x->imm < b)
      b = (u32)x->imm;
    if ((x->op == Op::Load || x->op == Op::Arg) && x->sign && x->size && x->size * 8u < b)
      b = x->size * 8u;
    return b;
  }
  // n / d by figure 4.2 for a dividend of p bits (its known zero high bits),
  // even divisors whose multiplier exceeds the precision shifting n first.
  // With a high-word multiply the multiplier of the lowest constant cost
  // (a p <= W / 2 bit dividend: one MulHU, no shift); else, with 2p <= W,
  // the p-bit multiplier and the product's low word (Hacker's Delight 10-8)
  RIVR_NOINLINE Inst* divUnsigned(Inst* n, u64 d) {
    u32 p = unsignedBits(n), sh, pre = 0;
    // n < 2^p <= 2d: the quotient is 0 or 1
    if (ceilLog2(d) >= p)
      return w(Op::LeU, k((i64)d), n);
    u32 N = M.cost && M.cost->mulHighCost() > 1 && 2 * p <= W ? p : W;
    Wide lo, m = chooseMultiplier(d, N, p, sh, &lo);
    if (m.top && !(d & 1)) {
      pre = (u32)__builtin_ctzll(d);
      m = chooseMultiplier(d >> pre, N, p - pre, sh, &lo);
    }
    Inst* x = pre ? w(Op::ShrL, n, k(pre)) : n;
    if (N < W) {
      u64 mm = m.lo | (u64)m.top << N;
      if (!m.top || 2 * p < W)
        return w(Op::ShrL, w(Op::Mul, x, k((i64)mm)), k(N + sh));
      // m of N + 1 bits and 2N = W: figure 4.2's correction
      Inst* t = w(Op::ShrL, w(Op::Mul, n, k((i64)m.lo)), k(N));
      Inst* s = w(Op::Add, t, w(Op::ShrL, w(Op::Sub, n, t), k(1)));
      return sh > 1 ? w(Op::ShrL, s, k(sh - 1)) : s;
    }
    if (!m.top) {
      Inst* t = w(Op::MulHU, x, k((i64)cheapest(lo.lo, m.lo)));
      return sh ? w(Op::ShrL, t, k(sh)) : t;
    }
    Inst* t = w(Op::MulHU, n, k((i64)m.lo));
    Inst* s = w(Op::Add, t, w(Op::ShrL, w(Op::Sub, n, t), k(1)));
    return sh > 1 ? w(Op::ShrL, s, k(sh - 1)) : s;
  }
  // n / d by figure 5.2. A dividend of s bits with 2s <= W: the s-bit m and
  // the product's low word, m * n >> (s + sh) plus 1 where n is negative;
  // else floor(m * n / 2^W) as MULUH(m, n) minus m where n is negative
  // (m < 2^W: also its form with MULSH(m - 2^W, n) + n)
  RIVR_NOINLINE Inst* divSigned(Inst* n, i64 d) {
    u64 ad = d < 0 ? (0 - (u64)d) & mask(W) : (u64)d;
    u32 s = signedBits(n), sh;
    Inst *neg = w(Op::ShrA, n, k(W - 1)), *q;
    Wide m;
    if (2 * s <= W && ceilLog2(ad) < s && !(m = chooseMultiplier(ad, s, s - 1, sh)).top) {
      q = w(Op::Sub, w(Op::ShrA, w(Op::Mul, n, k((i64)m.lo)), k(s + sh)), neg);
    } else {
      m = chooseMultiplier(ad, W, W - 1, sh);
      Inst* mk = k((i64)m.lo);
      Inst* hs;
      if (has(FT_MULHS)) {
        hs = w(Op::MulHS, n, mk);
        if (m.lo >> (W - 1))
          hs = w(Op::Add, hs, n);
      } else
        hs = w(Op::Sub, w(Op::MulHU, n, mk), w(Op::And, neg, mk));
      q = w(Op::Sub, sh ? w(Op::ShrA, hs, k(sh)) : hs, neg);
    }
    return d < 0 ? w(Op::Neg, q) : q;
  }

  static bool sameOpnd(Inst* x, Inst* y) {
    return x == y || (x->op == Op::Const && y->op == Op::Const && x->ty == y->ty && x->imm == y->imm);
  }
  // remainder without FT_REM: a - (a / b) * b, sharing an existing Div of the
  // same operands in the block (before or after i)
  RIVR_NOINLINE Inst* expandRem(Inst* i) {
    Inst *a = i->args[0], *b = i->args[1];
    Op divOp = i->op == Op::RemS ? Op::DivS : Op::DivU;
    auto match = [&](Inst* x) {
      return !x->dead && x->op == divOp && x->ty == i->ty && x->imm == i->imm && sameOpnd(x->args[0], a) &&
             sameOpnd(x->args[1], b);
    };
    Inst* q = nullptr;
    for (Inst* x : out)
      if (match(x)) {
        q = x;
        q->lowBits = 0;
        break;
      }
    if (!q) {
      q = raw(divOp, a, b);
      q->imm = i->imm;
      for (u32 m = curIdx + 1; m < cur->insts.n; m++) {
        Inst* x = cur->insts[m];
        if (match(x)) {
          replaceAllUses(x, q);
          x->dead = true;
          dead.push(x);
        }
      }
    }
    Inst* r = w(Op::Sub, a, w(Op::Mul, q, b));
    if (i->imm == 32) {
      Inst* ext = raw(i->op == Op::RemS ? Op::SExt : Op::ZExt, r, nullptr);
      ext->imm = 32;
      return ext;
    }
    return r;
  }

  // the replacement of i, or null to keep it
  RIVR_NOINLINE Inst* expand(Inst* i, Inst* next) {
    Inst* a = i->args.n ? i->args[0] : nullptr;
    switch (i->op) {
    case Op::RotL:
    case Op::RotR:
      if (i->ty != IT_W || (i->imm == 32 && has(FT_ROT32)) || (i->imm == 64 && W == 64 && has(FT_ROT64)))
        return nullptr;
      return rotate(i);
    case Op::Bswap:
      if (misaligned(a) && !has(FT_MISALIGNED) && a->size * 8u == i->imm && onlyUser(a) == i && canSinkLoad(a, i))
        return loadBytes(a->args[0], a->size, true);
      if (!has(FT_MISALIGNED) && swappedStores(i))
        return nullptr;
      if (has(FT_BSWAP) || (has(FT_BSWAP_MEM) && (swapLoad(i) || swapStores(i))))
        return nullptr;
      return bswap(a, (u32)i->imm / 8);
    case Op::Clz:
      if (i->ty != IT_W || has(FT_CLZ))
        return nullptr;
      return clz(a, (u32)i->imm);
    case Op::Ctz:
      if (i->ty != IT_W || has(FT_CTZ))
        return nullptr;
      return ctz(a, (u32)i->imm);
    case Op::Popcnt:
      if (i->ty != IT_W || has(FT_POPCNT))
        return nullptr;
      return popcnt(a, (u32)i->imm);
    case Op::BitRev:
      if (i->ty != IT_W || has(FT_BITREV))
        return nullptr;
      return bitrev(a, (u32)i->imm);
    case Op::Crc32:
      if (i->aux ? has(FT_CRC32C) : has(FT_CRC32))
        return nullptr;
      return crc32(a, i->args[1], i->size, i->aux != 0);
    case Op::Clmul:
    case Op::ClmulH:
      if (i->ty != IT_W || has(FT_CLMUL))
        return nullptr;
      return clmul(a, i->args[1], (u32)i->imm, i->op == Op::ClmulH);
    case Op::UAddSat: {
      if (i->ty != IT_W || has(FT_UADDSAT))
        return nullptr;
      u32 wb = (u32)i->imm;
      Inst* x = wb < W && unsignedBits(a) > wb ? w(Op::And, a, k((i64)mask(wb))) : a;
      Inst* y = wb < W && unsignedBits(i->args[1]) > wb ? w(Op::And, i->args[1], k((i64)mask(wb))) : i->args[1];
      Inst* s = w(Op::Add, x, y);
      if (wb >= W) {
        Inst* ov = w(Op::LtU, s, x);
        return w(Op::Or, s, w(Op::Neg, ov));
      }
      Inst* m = k((i64)mask(wb));
      if (has(FT_SELECT)) {
        Inst* sel = raw(Op::Select, w(Op::LtU, m, s), m);
        addArg(sel, s);
        return sel;
      }
      Inst* ov = w(Op::ShrL, s, k((i64)wb));
      return w(Op::And, w(Op::Or, s, w(Op::Neg, ov)), m);
    }
    case Op::Abs: {
      if (i->ty != IT_W || has(FT_ABS))
        return nullptr;
      if (has(FT_SELECT)) {
        Inst *c = w(Op::LtS, a, k(0)), *n = w(Op::Neg, a);
        Inst* sel = raw(Op::Select, c, n);
        addArg(sel, a);
        return sel;
      }
      Inst* s = w(Op::ShrA, a, k(W - 1));
      return w(Op::Sub, w(Op::Xor, a, s), s);
    }
    case Op::SMin:
    case Op::SMax:
    case Op::UMin:
    case Op::UMax: {
      if (i->ty != IT_W || has(FT_MINMAX))
        return nullptr;
      Op cmpOp = i->op == Op::SMin || i->op == Op::SMax ? Op::LtS : Op::LtU;
      bool isMin = i->op == Op::SMin || i->op == Op::UMin;
      Inst *x = a, *y = i->args[1];
      if (x->op == Op::Const && y->op != Op::Const)
        std::swap(x, y);
      Inst *c = w(cmpOp, x, y), *tv = isMin ? x : y, *fv = isMin ? y : x;
      if (has(FT_SELECT)) {
        Inst* sel = raw(Op::Select, c, tv);
        addArg(sel, fv);
        return sel;
      }
      return w(Op::Xor, fv, w(Op::And, w(Op::Xor, tv, fv), w(Op::Neg, c)));
    }
    case Op::Load:
      // of a size no load has (the three bytes of a struct's image): its bytes
      if (i->size & (i->size - 1))
        return loadBytes(a, i->size, false, i->sign);
      if (!misaligned(i) || has(FT_MISALIGNED) || swappedLoad(i, next))
        return nullptr;
      return loadBytes(a, i->size, false, i->sign);
    case Op::Mul: {
      if (i->ty != IT_W)
        return nullptr;
      Inst *x = i->args[0], *y = i->args[1];
      if (x->op == Op::Const || (y->zeroAbove == 1 && y->op != Op::Const))
        std::swap(x, y);
      // A bit times a word is a mask. Prefer a single shift or shifted add where possible.
      if (x->zeroAbove == 1 && y->zeroAbove == 1)
        return w(Op::And, x, y);
      bool bit = x->zeroAbove == 1 && (!has(FT_MUL) || (!M.size && (!M.latMul || M.latMul > 2 * M.latAlu)));
      if (y->op == Op::Const) {
        u64 c = (u64)y->imm & mask(W);
        if (Inst* r = bit && c ? mulConst(x, c, 1) : mulK(x, c))
          return r;
      }
      if (bit)
        return w(Op::And, w(Op::Neg, x), y);
      if (has(FT_MUL) || ownProduct() || (has(FT_MULSTEP) && fewSteps(x, y, W)))
        return nullptr;
      return call(W == 64 ? "__muldi3" : W == 32 ? "__mulsi3"
                                                 : "__mulhi3",
                  i->args[0], i->args[1]);
    }
    // square root, fused multiply-add and division without instructions:
    // the helpers, those of the target are its sequences for the operation
    // (vector lanes: the unit's)
    case Op::FSqrt:
    case Op::FMA:
    case Op::FDiv: {
      if (isVecTy(i->ty) || (i->op == Op::FMA ? hasFMA(M.features, i->ty) : has(i->op == Op::FSqrt ? FT_FSQRT : FT_FDIV)) ||
          (i->op == Op::FMA && i->aux && has(FT_MADD)))
        return nullptr;
      bool sg = i->ty == IT_F32;
      const char* h = i->op == Op::FSqrt ? (sg ? "__rv_sqrtf" : "__rv_sqrt")
                      : i->op == Op::FMA ? (sg ? "__rv_fmaf" : "__rv_fma")
                                         : (sg ? "__rv_fdivf" : "__rv_fdiv");
      if (S(f->name) == std::string_view(h))
        return nullptr;
      Inst* c = call(h, a, i->args.n > 1 ? i->args[1] : nullptr);
      if (i->args.n > 2)
        addArg(c, i->args[2]);
      c->ty = i->ty;
      return c;
    }
    // rounding to integral values: the prelude's integer code per mode
    case Op::FRound: {
      if (has(FT_FROUND) && M.froundModes >> i->imm & 1)
        return nullptr;
      static const char* const hs[][FR_COUNT] = {{"__rv_trunc", "__rv_floor", "__rv_ceil", "__rv_round", "__rv_rint"},
                                                 {"__rv_truncf", "__rv_floorf", "__rv_ceilf", "__rv_roundf", "__rv_rintf"}};
      const char* h = hs[i->ty == IT_F32][i->imm];
      if (S(f->name) == std::string_view(h))
        return nullptr;
      Inst* c = call(h, a, nullptr);
      c->ty = i->ty;
      return c;
    }
    // without register moves: stored and loaded back through a stack slot
    case Op::Bitcast: {
      if (has(FT_FMOVE))
        return nullptr;
      u32 n = floatBits(isFloatTy(i->ty) ? i->ty : a->ty) / 8;
      Inst* s = raw(Op::Slot, nullptr, nullptr);
      s->imm = f->slots.n;
      f->slots.push(Slot{n, n});
      Inst* st = raw(Op::Store, s, a);
      st->ty = IT_VOID;
      st->size = (u8)n;
      Inst* l = raw(Op::Load, s, nullptr);
      l->ty = i->ty;
      l->size = (u8)n;
      if (M.level) {
        Inst* e = raw(Op::SlotEnd, nullptr, nullptr);
        e->ty = IT_VOID;
        e->imm = s->imm;
      }
      return l;
    }
    // without selects: branch-free mask arithmetic; simplify when an arm is 0
    // or a delta of the other, and use the sign bit directly for x <s 0
    case Op::Select: {
      if (i->ty != IT_W || has(FT_SELECT))
        return nullptr;
      Inst* c = isCmp(a->op) ? a : w(Op::Ne, a, k(0));
      Inst *t = i->args[1], *e = i->args[2];
      bool sign = c->op == Op::LtS && c->args[1]->op == Op::Const && !c->args[1]->imm && (!c->imm || c->imm == 32);
      auto mkMask = [&](bool inv) -> Inst* {
        if (sign) {
          Inst* x = c->args[0];
          bool w32 = c->imm == 32 || (W > 32 && x->op == Op::SExt && x->imm == 32);
          u32 sh = w32 ? 31 : W - 1;
          if (w32 && W > 32 && (x->op != Op::SExt || x->imm != 32)) {
            Inst* ext = raw(Op::SExt, x, nullptr);
            ext->imm = 32;
            x = ext;
          }
          Inst* m = w(Op::ShrA, x, k(sh));
          return inv ? w(Op::Xor, m, k(-1)) : m;
        }
        return inv ? w(Op::Add, c, k(-1)) : w(Op::Neg, c);
      };
      if (e->op == Op::Const && !e->imm)
        return w(Op::And, t, mkMask(false));
      if (t->op == Op::Const && !t->imm)
        return w(Op::And, e, mkMask(true));
      auto deltaOp = [&](Inst* alt, Inst* base, bool inv) -> Inst* {
        Op op = alt->op;
        if (op != Op::Add && op != Op::Sub && op != Op::Or && op != Op::Xor)
          return nullptr;
        Inst* d = alt->args[0] == base                    ? alt->args[1]
                  : op != Op::Sub && alt->args[1] == base ? alt->args[0]
                                                          : nullptr;
        return d ? w(op, base, w(Op::And, d, mkMask(inv))) : nullptr;
      };
      if (Inst* r = deltaOp(t, e, false))
        return r;
      if (Inst* r = deltaOp(e, t, true))
        return r;
      return w(Op::Xor, e, w(Op::And, w(Op::Xor, t, e), mkMask(false)));
    }
    case Op::MulHU:
      if (!has(FT_MUL | FT_MULSTEP) && !ownProduct())
        return mulHU(a, i->args[1]);
      return nullptr;
    case Op::DivS:
    case Op::DivU:
    case Op::RemS:
    case Op::RemU:
      if (i->ty != IT_W)
        return nullptr;
      if (!has(FT_DIV))
        return divide(i);
      if (Inst* r = divFast(i))
        return r;
      if ((i->op == Op::RemS || i->op == Op::RemU) && !has(FT_REM) && has(FT_MUL))
        return expandRem(i);
      return nullptr;
    default: return nullptr;
    }
  }

  RIVR_NOINLINE void run() {
    dead.clear();
    if (!has(FT_MISALIGNED))
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if ((i->op == Op::Load || i->op == Op::Store) && !i->dead && provablyMisaligned(i))
            i->aux = 1;
    u32 nb = f->blocks.n;
    Vec<Inst*> orig;
    for (u32 bi = 0; bi < nb; bi++) {
      Block* b = f->blocks[bi];
      cur = b;
      out.clear();
      doubled.clear();
      orig.clear();
      for (Inst* i : b->insts)
        orig.push(i);
      for (u32 j = 0; j < orig.n; j++) {
        curIdx = j;
        Inst* i = orig[j];
        if (i->dead)
          continue;
        loc = i->loc;
        if (i->op == Op::Prefetch && !has(FT_PREFETCH)) {
          dead.push(i);
          continue;
        }
        if (i->op == Op::MemSet || i->op == Op::MemCopy) {
          i64 clen = i->args[2]->op == Op::Const ? i->args[2]->imm : -1;
          if (!wantMemOp(M, i->op, clen)) {
            if (i->op == Op::MemSet)
              expandMemSet(i);
            else
              expandMemCopy(i);
            dead.push(i);
            continue;
          }
        }
        // a misaligned store as bytes, of a stored byte swap's operand reversed
        // unless the swap stays its operand's swapped load (the load's only user)
        if (i->op == Op::Store && ((misaligned(i) && !has(FT_MISALIGNED)) || (i->size & (i->size - 1)))) {
          Inst* v = i->args[1];
          bool rev = v->op == Op::Bswap && v->imm == i->size * 8u && (has(FT_BSWAP) || swappedStores(v) || !swapLoad(v));
          storeBytes(i->args[0], rev ? v->args[0] : v, i->size, rev);
          dead.push(i);
          continue;
        }
        u32 k = j + 1;
        while (k < orig.n && orig[k]->op == Op::DbgValue)
          k++;
        Inst* r = expand(i, k < orig.n ? orig[k] : nullptr);
        if (!r) {
          i->bb = cur;
          out.push(i);
          continue;
        }
        replaceAllUses(i, r);
        dead.push(i);
      }
      cur->insts.clear();
      for (Inst* i : out) {
        i->bb = cur;
        cur->insts.push(i);
      }
    }
    for (Inst* i : dead) {
      for (Inst* a : i->args)
        removeUser(a, i);
      i->args.clear();
      i->dead = true;
      irEpoch++;
    }
    irCleanup(f);
  }
};

}  // namespace

static Inst* nonDbgUser(Inst* i, u32& n) {
  Inst* x = nullptr;
  n = 0;
  for (Inst* u : i->users)
    if (u->op != Op::DbgValue) {
      x = u;
      n++;
    }
  return x;
}

RIVR_NOINLINE bool swapLoad(Inst* s) {
  Inst* a = s->args[0];
  u32 n;
  if (a->op != Op::Load || a->vol || a->ty != IT_W || a->size * 8u != s->imm || a->bb != s->bb)
    return false;
  if (nonDbgUser(a, n) != s || n != 1)
    return false;
  // the load can move to its swap: nothing between them writes memory
  bool after = false;
  for (Inst* x : a->bb->insts) {
    if (x == s)
      return after;
    if (x == a)
      after = true;
    else if (after && !x->dead && x->op != Op::DbgValue && !isPure(x))
      return false;
  }
  return false;
}

bool swapStores(Inst* s) {
  bool any = false;
  for (Inst* u : s->users) {
    if (u->op == Op::DbgValue)
      continue;
    if (u->op != Op::Store || u->vol || u->args[1] != s || u->args[0] == s || u->size * 8u != s->imm)
      return false;
    any = true;
  }
  return any;
}

bool expandCalls(const IRModule& m, const Inst* i) {
  // f16 without conversion instructions: the soft prelude's (comp/half.cc)
  bool half = i->ty == IT_F16 || (i->args.n && i->args[0]->ty == IT_F16);
  if (half && !(m.features & (FT_F16 | FT_F16CVT)) && i->op >= Op::FAdd && i->op <= Op::FRound)
    return true;
  switch (i->op) {
  case Op::Mul: return i->ty == IT_W && !(m.features & FT_MUL) && !((m.features & FT_MULSTEP) && fewSteps(i->args[0], i->args[1], m.wordBits));
  case Op::FSqrt: return !isVecTy(i->ty) && !(m.features & FT_FSQRT);
  case Op::FMA: return !isVecTy(i->ty) && !hasFMA(m.features, i->ty) && !(i->aux && (m.features & FT_MADD));
  case Op::FDiv: return !isVecTy(i->ty) && !(m.features & FT_FDIV);
  case Op::FRound: return !(m.features & FT_FROUND) || !(m.froundModes >> i->imm & 1);
  case Op::DivS:
  case Op::DivU:
  case Op::RemS:
  case Op::RemU: return i->ty == IT_W && !(m.features & FT_DIV);
  default: return false;
  }
}

void expand(IRModule& m, IRFunc* f) {
  expandHalf(m, f);
  lowerSwitches(m, f);
  Expander e(m, f);
  e.run();
}

// The constant of x & c, x | c, x ^ c and x + c, of whose bits only those
// below b matter (the users' demanded bits; of a mask also x's known zero
// high bits), becomes the one of the target's lowest immediate cost among
// those with the same low b bits: zero, one or sign filled above (LLVM's
// TargetLowering::ShrinkDemandedConstant and targetShrinkDemandedConstant).
void shrinkConstants(IRModule& m, IRFunc* f) {
  u32 W = m.wordBits;
  auto cost = [&](Op op, u64 v) { return m.cost ? m.cost->immCost(op, canonW((i64)v, W)) : 1; };
  for (Block* bb : f->blocks)
    for (u32 j = 0; j < bb->insts.n; j++) {
      Inst* i = bb->insts[j];
      bool andOp = i->op == Op::And;
      if (i->dead || i->ty != IT_W || !(andOp || i->op == Op::Or || i->op == Op::Xor || i->op == Op::Add))
        continue;
      Inst *x = i->args[0], *c = i->args[1];
      if (c->op != Op::Const || x->op == Op::Const)
        continue;
      // the bits that matter: those users read, of a mask those x may have set
      // x's known zeros only below the bits its users read: above them the
      // backend leaves x's register undefined (Alpha's ldl for an unsigned load)
      u32 b = i->lowBits ? i->lowBits : W;
      if (andOp && unsignedBits(x, W) < b && (!x->lowBits || x->lowBits >= b))
        b = unsignedBits(x, W);
      if (b >= W)
        continue;
      u64 care = lowMask(b), v = (u64)c->imm & lowMask(W), best = v;
      u64 cand[] = {v & care, (v | ~care) & lowMask(W), (u64)extConst((i64)v, b, true) & lowMask(W)};
      for (u64 k : cand)
        if (cost(i->op, k) < cost(i->op, best))
          best = k;
      // all bits that matter kept, or none changed
      if ((andOp && (best | ~care) == ~0ull) || (!andOp && !(best & care))) {
        replaceAllUses(i, x);
        continue;
      }
      if (best == v)
        continue;
      // keep a shared constant unless the shrunk value folds as an immediate
      if (cost(i->op, best) > 0) {
        bool shared = false;
        for (Inst* u : c->users)
          if (u != i && !u->dead && u->op != Op::DbgValue) {
            shared = true;
            break;
          }
        if (shared)
          continue;
      }
      Inst* k = f->newConst(canonW((i64)best, W), IT_W, bb, i->loc);
      bb->insts.insert(j++, k);
      removeUser(c, i);
      i->args[1] = k;
      k->users.push(i);
      irEpoch++;
    }
  irCleanup(f);
}

// Add with carry and subtract with borrow (FT_CARRY) from the carry of the
// legalized wide sums (LLVM's DAGCombiner folds the same compare into
// ADDCARRY): (a + b) + (s <u y) for s = x + y is AddC(a, b, s), (a - b) -
// (x <u y) for s = x - y is SubC(a, b, s); right after s, which moves down
// to its user when a or b come later. x - k that became x + -k is a
// subtraction again (the add's carry is no borrow)
void formCarries(IRModule& m, IRFunc* f) {
  if (!(m.features & FT_CARRY))
    return;
  u32 W = m.wordBits;
  bool any = false;
  auto pos = [](Block* bb, Inst* i) {
    for (u32 j = 0; j < bb->insts.n; j++)
      if (bb->insts[j] == i)
        return j;
    return bb->insts.n;
  };
  for (Block* bb : f->blocks)
    for (u32 j = 0; j < bb->insts.n; j++) {
      Inst *c = bb->insts[j], *s = nullptr;
      bool eq0 = c->op == Op::Eq && c->args[1]->op == Op::Const && !c->args[1]->imm;
      if (c->dead || (!eq0 && c->op != Op::LtU) || c->imm || c->ty != IT_W)
        continue;
      Inst *x = c->args[0], *y = c->args[1];
      auto isY = [&](Inst* v) { return eq0 ? v->op == Op::Const && canonW(v->imm, W) == 1 : v == y; };
      i64 yImm = eq0 ? 1 : (y->op == Op::Const ? canonW(y->imm, W) : 0);
      bool yConst = eq0 || (y->op == Op::Const && yImm);
      bool sub = false, negK = false;
      if (x->op == Op::Add && x->bb == bb && (isY(x->args[0]) || isY(x->args[1])))
        s = x;
      for (Inst* w : x->users)
        if (!s && !w->dead && w->op == Op::Sub && w->bb == bb && w->args[0] == x && isY(w->args[1]))
          s = w, sub = true;
      for (Inst* w : x->users) {
        Inst* k = w->op == Op::Add && w->args[0] == x ? w->args[1] : nullptr;
        if (!s && !w->dead && k && w->bb == bb && k->op == Op::Const && yConst &&
            canonW((i64)(0 - (u64)yImm), W) == canonW(k->imm, W))
          s = w, sub = negK = true;
      }
      u32 n;
      Inst* u = s ? nonDbgUser(c, n) : nullptr;
      if (!u || n != 1 || u->bb != bb || u->ty != IT_W || u->op != (sub ? Op::Sub : Op::Add) || u->args[0] == u->args[1] ||
          (sub && u->args[1] != c) || s->ty != IT_W)
        continue;
      for (Inst* w : s->users)
        u = w->op == Op::AddC || w->op == Op::SubC ? nullptr : u;
      if (!u)
        continue;
      Inst *p = u->args[u->args[0] == c ? 1 : 0], *a = p, *b = nullptr;
      if (p->op == u->op && p->bb == bb && p->ty == IT_W && nonDbgUser(p, n) == u && n == 1) {
        a = p->args[0];
        b = p->args[1];
      }
      u32 P = pos(bb, s), Q = pos(bb, u);
      bool up = P < Q, down = P < Q;
      for (Inst* o : {a, b})
        up &= !o || o->bb != bb || pos(bb, o) < P;
      for (Inst* w : s->users)
        down &= w == c || w->op == Op::DbgValue || w->bb != bb || pos(bb, w) > Q;
      if (!up && !down)
        continue;
      if (!up) {
        bb->insts.erase(P);
        bb->insts.insert(--Q, s);
        // s's debug markers move along behind it
        for (u32 k = Q; k-- > P;) {
          Inst* d = bb->insts[k];
          bool of = false;
          for (Inst* o : d->args)
            of |= o == s;
          if (d->op != Op::DbgValue || !of)
            continue;
          bb->insts.erase(k);
          bb->insts.insert(Q--, d);
        }
        P = Q;
      }
      auto konst = [&](i64 v) {
        Inst* k = f->newConst(v, IT_W, bb, u->loc);
        bb->insts.insert(P++, k);
        return k;
      };
      if (!b)
        b = konst(0);
      if (negK) {
        Inst* k = konst(yImm);
        removeUser(s->args[1], s);
        s->op = Op::Sub;
        s->args[1] = k;
        k->users.push(s);
      }
      Inst* r = f->emitAt(bb, P + 1, sub ? Op::SubC : Op::AddC, IT_W, u->loc, a, b, s);
      r->lowBits = u->lowBits;
      replaceAllUses(u, r);
      any = true;
      j = P;
    }
  if (any)
    irCleanup(f);
}

u32 crc32Table(IRModule& M, bool castagnoli) {
  Sym nm = strtab.intern(castagnoli ? ".Lcrc32_c" : ".Lcrc32_ieee");
  for (u32 g = 0; g < M.globals.n; g++)
    if (M.globals[g].name == nm)
      return g;
  Global& g = M.globals.add();
  g.name = nm;
  g.align = 4;
  g.size = 1024;
  u32 poly = castagnoli ? 0x82f63b78u : 0xedb88320u;
  for (u32 idx = 0; idx < 256; idx++) {
    u32 c = idx;
    for (u32 b = 0; b < 8; b++)
      c = (c >> 1) ^ ((c & 1) ? poly : 0u);
    for (u32 k = 0; k < 4; k++)
      g.data.push((u8)(c >> (8 * (M.bigEndian ? 3 - k : k))));
  }
  if (M.escapes.n)
    M.escapes.push((u8)0);
  return M.globals.n - 1;
}
