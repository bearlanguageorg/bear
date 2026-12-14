// rivr - splits integers wider than the target's word into words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Every IT_I64 value becomes a lo/hi pair of halves; on 16-bit targets the
// halves are IT_I32, which a second pass splits into words along with the
// program's own IT_I32 values: the recursive integer expansion of LLVM's type
// legalizer (DAGTypeLegalizer::ExpandIntegerResult). Products take the
// schoolbook method on halves (Knuth, TAOCP vol. 2, 4.3.1, algorithm M).
// Operations without a short sequence of half operations (division,
// conversions to and from floats) call the runtime helpers of the builtin
// prelude; targets with FT_FCVT64 keep the conversions on word pairs.
#include "fold.h"

namespace {

struct Pair {
  static constexpr bool zeroInit = true;
  Inst* lo = nullptr;
  Inst* hi = nullptr;
};

struct Legalizer {
  IRModule& M;
  IRFunc* f;
  u8 WT, HT;        // the type split, and the type of its halves
  u32 H, lgH;       // bits of a half, log2
  Vec<Pair> parts;  // by instruction id
  Vec<i64> resIdx;  // new CallRes slot index by instruction id
  Vec<Inst*> out;   // rebuilt instruction list of the current block
  Block* cur = nullptr;
  Loc loc;  // of the instruction being expanded

  Legalizer(IRModule& m, IRFunc* fn, u8 wt, u8 ht) : M(m), f(fn), WT(wt), HT(ht) {
    H = intBits(wt, m.wordBits) / 2;
    lgH = H == 32 ? 5 : 4;
  }

  __attribute__((noinline)) Inst* mk(Op op, u8 ty, Inst* a = nullptr, Inst* b = nullptr) {
    Inst* i = f->newInst(op, ty, cur, loc, a, b);
    out.push(i);
    return i;
  }
  RIVR_NOINLINE Inst* kw(i64 v) {
    Inst* c = mk(Op::Const, IT_W);
    c->imm = canonW(v, M.wordBits);
    return c;
  }
  RIVR_NOINLINE Inst* kh(i64 v) {
    Inst* c = mk(Op::Const, HT);
    c->imm = canonTy(v, HT, M.wordBits);
    return c;
  }
  Inst* h(Op op, Inst* a, Inst* b = nullptr) { return mk(op, HT, a, b); }
  Inst* w(Op op, Inst* a, Inst* b = nullptr) { return mk(op, IT_W, a, b); }
  // a word (a flag, a mask) as a half
  RIVR_NOINLINE Inst* toH(Inst* x, bool sign) {
    if (HT == IT_W)
      return x;
    Inst* e = h(Op::Ext64, x);
    e->sign = sign;
    return e;
  }

  RIVR_NOINLINE void setPair(Inst* old, Inst* lo, Inst* hi) {
    if (parts.n <= old->id)
      parts.resize(old->id + 1);
    parts[old->id] = Pair{lo, hi};
  }
  RIVR_NOINLINE Pair P(Inst* v) {
    if (v->op == Op::Const && v->ty == WT)
      return Pair{kh(v->imm), kh(v->imm >> H)};
    if (v->id >= parts.n || !parts[v->id].lo)
      fatal("internal: wide value used before its definition");
    return parts[v->id];
  }
  // the low word of an integer
  RIVR_NOINLINE Inst* word(Inst* v) {
    if (v->ty == IT_W)
      return v;
    Inst* x = v->ty == WT ? P(v).lo : v;
    return x->ty == IT_W ? x : w(Op::Trunc64, x);
  }
  // shift amount as a word, taken modulo the width
  RIVR_NOINLINE Inst* amount(Inst* v) { return w(Op::And, word(v), kw(2 * H - 1)); }

  RIVR_NOINLINE u32 helper(const char* a, const char* b = "", const char* c = "") {
    char buf[32];
    snprintf(buf, sizeof(buf), "%s%s%s", a, b, c);
    for (u32 n = 0; n < M.funcs.n; n++)
      if (S(M.funcs[n]->name) == std::string_view(buf))
        return n;
    fatal("internal: runtime helper '%s' missing", buf);
  }
  // libgcc's mode suffix of the split type
  const char* mode() const { return H == 32 ? "di" : "si"; }

  // call with wide arguments split, a wide result split into Call and CallRes
  RIVR_NOINLINE Inst* call(u32 fn, Inst* const* args, u32 n, u8 ty, Inst* old, Inst* templ) {
    Vec<Inst*> words;
    for (u32 j = 0; j < n; j++)
      if (args[j]->ty == WT) {
        Pair p = P(args[j]);
        words.push(p.lo);
        words.push(p.hi);
      } else
        words.push(args[j]);
    Inst* c = mk(templ ? templ->op : Op::Call, ty == WT ? HT : ty);
    c->imm = fn;
    c->aux = templ ? templ->aux : 0;
    for (Inst* a : words)
      addArg(c, a);
    // the result in pieces, CallRes may become dead
    if (ty == WT) {
      c->aux = 1;
      Inst* hi = mk(Op::CallRes, HT, c);
      hi->imm = 1;
      setPair(old, c, hi);
    }
    return c;
  }
  RIVR_NOINLINE Inst* callHelper(const char* a, const char* b, const char* c, Inst* old, u8 ty) {
    return call(helper(a, b, c), old->args.p, old->args.n, ty, old, nullptr);
  }

  // all ones in the half where the count s (mod 2H) reaches the high half
  RIVR_NOINLINE Inst* highMask(Inst* s) { return toH(w(Op::Neg, w(Op::And, w(Op::ShrL, s, kw(lgH)), kw(1))), true); }

  // the count is a word, lowering truncates it
  RIVR_NOINLINE void rotate(Inst* i) {
    Pair x = P(i->args[0]);
    Inst* amt = i->args[1];
    bool right = i->op == Op::RotR;
    if (amt->op == Op::Const) {
      u32 s = (u32)amt->imm & (2 * H - 1);
      if (right)
        s = (2 * H - s) & (2 * H - 1);
      Inst *lo = x.lo, *hi = x.hi;
      if (s >= H) {
        std::swap(lo, hi);
        s -= H;
      }
      if (!s) {
        setPair(i, lo, hi);
        return;
      }
      setPair(i, h(Op::Or, h(Op::Shl, lo, kw(s)), h(Op::ShrL, hi, kw(H - s))),
              h(Op::Or, h(Op::Shl, hi, kw(s)), h(Op::ShrL, lo, kw(H - s))));
      return;
    }
    // branchless: swap the halves when s >= H, then a funnel shift by s mod H
    Inst* s = amount(amt);
    if (right)
      s = w(Op::And, w(Op::Neg, s), kw(2 * H - 1));
    Inst* m = highMask(s);
    Inst* nm = h(Op::Not, m);
    Inst* lo = h(Op::Or, h(Op::And, x.lo, nm), h(Op::And, x.hi, m));
    Inst* hi = h(Op::Or, h(Op::And, x.hi, nm), h(Op::And, x.lo, m));
    Inst* t = w(Op::And, s, kw(H - 1));
    Inst* inv = w(Op::Xor, t, kw(H - 1));  // H - 1 - t, x >> (H - t) is (x >> 1) >> (H - 1 - t)
    setPair(i, h(Op::Or, h(Op::Shl, lo, t), h(Op::ShrL, h(Op::ShrL, hi, kw(1)), inv)),
            h(Op::Or, h(Op::Shl, hi, t), h(Op::ShrL, h(Op::ShrL, lo, kw(1)), inv)));
  }

  RIVR_NOINLINE Pair shiftK(Op op, Pair a, u32 s) {
    s &= 2 * H - 1;
    if (!s)
      return a;
    if (op == Op::Shl) {
      if (s >= H)
        return Pair{kh(0), h(Op::Shl, a.lo, kw(s - H))};
      Inst* hi = h(Op::Or, h(Op::Shl, a.hi, kw(s)), h(Op::ShrL, a.lo, kw(H - s)));
      return Pair{h(Op::Shl, a.lo, kw(s)), hi};
    }
    if (s >= H)
      return Pair{h(op, a.hi, kw(s - H)), op == Op::ShrA ? h(Op::ShrA, a.hi, kw(H - 1)) : kh(0)};
    Inst* lo = h(Op::Or, h(Op::ShrL, a.lo, kw(s)), h(Op::Shl, a.hi, kw(H - s)));
    return Pair{lo, h(op, a.hi, kw(s))};
  }
  RIVR_NOINLINE Pair addSub(Op op, Pair x, Pair y) {
    Inst* lo = h(op, x.lo, y.lo);
    // the carry against a variable y: x, often the loop-carried sum, dies at the add
    Inst* carry = op == Op::Add ? w(Op::LtU, lo, y.lo->op == Op::Const ? x.lo : y.lo) : w(Op::LtU, x.lo, y.lo);
    return Pair{lo, h(op, h(op, x.hi, y.hi), toH(carry, false))};
  }
  RIVR_NOINLINE Pair negate(Pair x) { return Pair{h(Op::Neg, x.lo), h(Op::Sub, h(Op::Neg, x.hi), toH(w(Op::Ne, x.lo, kh(0)), false))}; }
  RIVR_NOINLINE Pair andK(Pair x, i64 m) { return Pair{h(Op::And, x.lo, kh(m)), h(Op::And, x.hi, kh(m >> H))}; }

  // by a constant power of two or its negation: masks and shifts, as
  // expand.cc's divConst on words; false for other divisors
  RIVR_NOINLINE bool divPow2(Inst* i) {
    Inst* b = i->args[1];
    if (b->op != Op::Const)
      return false;
    bool sign = i->op == Op::DivS || i->op == Op::RemS, rem = i->op == Op::RemS || i->op == Op::RemU;
    u32 n = 2 * H;
    u64 m = n < 64 ? (1ull << n) - 1 : ~0ull, c = (u64)b->imm & m;
    bool neg = sign && c >> (n - 1) & 1;
    u64 ad = neg ? (0 - c) & m : c;
    if (!c || (ad & (ad - 1)))
      return false;
    Pair a = P(i->args[0]), r;
    u32 sh = (u32)__builtin_ctzll(ad);
    if (!sign)
      r = rem ? andK(a, (i64)(c - 1)) : shiftK(Op::ShrL, a, sh);
    else if (!sh)
      r = rem ? Pair{kh(0), kh(0)} : neg ? negate(a)
                                         : a;
    else {
      // round toward zero: add |d| - 1 to negative dividends first
      Pair t = addSub(Op::Add, a, shiftK(Op::ShrL, shiftK(Op::ShrA, a, n - 1), n - sh));
      r = rem ? addSub(Op::Sub, a, andK(t, (i64)(0 - ad))) : shiftK(Op::ShrA, t, sh);
      if (!rem && neg)
        r = negate(r);
    }
    setPair(i, r.lo, r.hi);
    return true;
  }

  RIVR_NOINLINE void shift(Inst* i) {
    Pair a = P(i->args[0]);
    Inst* amt = i->args[1];
    Op op = i->op;
    bool ar = op == Op::ShrA;
    if (amt->op == Op::Const) {
      u32 s = (u32)amt->imm & (2 * H - 1);
      if (op != Op::Shl && s > 0 && s < H && i->users.n) {
        bool narrow = true;
        u64 lim = 1ull << (H - s);
        for (Inst* u : i->users)
          if (!u->dead && u->op != Op::DbgValue &&
              !(u->op == Op::And && u->args[1]->op == Op::Const && (u64)u->args[1]->imm < lim) &&
              !(u->op == Op::ZExt && (u32)u->imm + s <= H)) {
            narrow = false;
            break;
          }
        if (narrow) {
          setPair(i, h(Op::ShrL, a.lo, kw(s)), kh(0));
          return;
        }
      }
      Pair r = shiftK(op, a, (u32)amt->imm);
      setPair(i, r.lo, r.hi);
      return;
    }
    // branchless: t = s mod H, m all ones when s >= H; shifts stay below H
    Inst* s = amount(amt);
    Inst* t = w(Op::And, s, kw(H - 1));
    Inst* m = highMask(s);
    Inst* nm = h(Op::Not, m);
    Inst* inv = w(Op::Xor, t, kw(H - 1));  // H - 1 - t
    if (op == Op::Shl) {
      Inst* los = h(Op::Shl, a.lo, t);
      Inst* his = h(Op::Or, h(Op::Shl, a.hi, t), h(Op::ShrL, h(Op::ShrL, a.lo, kw(1)), inv));
      setPair(i, h(Op::And, los, nm), h(Op::Or, h(Op::And, his, nm), h(Op::And, los, m)));
      return;
    }
    Inst* his = h(op, a.hi, t);
    Inst* los = h(Op::Or, h(Op::ShrL, a.lo, t), h(Op::Shl, h(Op::Shl, a.hi, kw(1)), inv));
    Inst* lo = h(Op::Or, h(Op::And, los, nm), h(Op::And, his, m));
    Inst* fill = ar ? h(Op::And, h(Op::ShrA, a.hi, kw(H - 1)), m) : kh(0);
    setPair(i, lo, h(Op::Or, h(Op::And, his, nm), fill));
  }

  RIVR_NOINLINE Inst* compare(Inst* i) {
    Pair a = P(i->args[0]), b = P(i->args[1]);
    switch (i->op) {
    case Op::Eq:
    case Op::Ne:
      return w(i->op, h(Op::Or, h(Op::Xor, a.lo, b.lo), h(Op::Xor, a.hi, b.hi)), kh(0));
    default: {
      Op hiLt = i->op == Op::LtS || i->op == Op::LeS ? Op::LtS : Op::LtU;
      Op loOp = i->op == Op::LtS || i->op == Op::LtU ? Op::LtU : Op::LeU;
      Inst* lt = w(hiLt, a.hi, b.hi);
      Inst* eq = w(Op::Eq, a.hi, b.hi);
      return w(Op::Or, lt, w(Op::And, eq, w(loOp, a.lo, b.lo)));
    }
    }
  }

  // the high half of the product of two wide values: the four half
  // products with their carries (algorithm M for two digits)
  RIVR_NOINLINE void mulHigh(Inst* i) {
    Pair a = P(i->args[0]), b = P(i->args[1]);
    Inst* t = h(Op::MulHU, a.lo, b.lo);
    Inst* s1 = h(Op::Add, t, h(Op::Mul, a.hi, b.lo));
    Inst* s2 = h(Op::Add, s1, h(Op::Mul, a.lo, b.hi));
    Inst* c = w(Op::Add, w(Op::LtU, s1, t), w(Op::LtU, s2, s1));
    Inst* q = h(Op::Mul, a.hi, b.hi);
    Inst* r0 = h(Op::Add, q, h(Op::MulHU, a.hi, b.lo));
    Inst* r1 = h(Op::Add, r0, h(Op::MulHU, a.lo, b.hi));
    Inst* r2 = h(Op::Add, r1, toH(c, false));
    Inst* k = w(Op::Add, w(Op::Add, w(Op::LtU, r0, q), w(Op::LtU, r1, r0)), w(Op::LtU, r2, r1));
    setPair(i, r2, h(Op::Add, h(Op::MulHU, a.hi, b.hi), toH(k, false)));
  }

  // byte order decides which half is the high one
  RIVR_NOINLINE void load(Inst* i) {
    Inst* a = i->args[0];
    Inst* a2 = w(Op::Add, a, kw(H / 8));
    Inst *first = h(Op::Load, a), *second = h(Op::Load, a2);
    first->size = second->size = (u8)(H / 8);
    first->vol = second->vol = i->vol;
    first->aux = second->aux = i->aux;
    first->tc = second->tc = i->tc;
    if (M.bigEndian)
      setPair(i, second, first);
    else
      setPair(i, first, second);
  }
  RIVR_NOINLINE void store(Inst* i) {
    Inst* a = i->args[0];
    Pair v = P(i->args[1]);
    Inst* a2 = w(Op::Add, a, kw(H / 8));
    Inst* s1 = mk(Op::Store, IT_VOID, a, M.bigEndian ? v.hi : v.lo);
    Inst* s2 = mk(Op::Store, IT_VOID, a2, M.bigEndian ? v.lo : v.hi);
    s1->size = s2->size = (u8)(H / 8);
    s1->vol = s2->vol = i->vol;
    s1->aux = s2->aux = i->aux;
    s1->tc = s2->tc = i->tc;
  }

  // a float of the split width loaded only for its bits is loaded as
  // halves, without a float register (the 68881 converts on loading,
  // signaling NaNs become quiet); debug values are no users
  RIVR_NOINLINE bool wordsLoad(Inst* i) {
    if (i->op != Op::Load || !isFloatTy(i->ty) || floatBits(i->ty) != 2 * H || i->vol)
      return false;
    u32 n = 0;
    for (Inst* u : i->users) {
      if (u->op == Op::DbgValue)
        continue;
      if (u->op != Op::Bitcast || u->ty != WT)
        return false;
      n++;
    }
    return n;
  }
  // a float whose halves are known (its loaded halves, or the pair it is
  // made of): its bits as an integer are those, without the round trip
  bool wordsOf(Inst* i) { return isFloatTy(i->ty) && i->id < parts.n && parts[i->id].lo; }
  RIVR_NOINLINE bool usesWide(Inst* i) {
    if (i->ty == WT)
      return true;
    if (i->op == Op::CallRes && i->id < resIdx.n && resIdx[i->id] != i->imm)
      return true;
    for (Inst* a : i->args)
      if (a->ty == WT)
        return true;
    // unsigned conversion to a 32-bit word is a helper too
    return i->op == Op::FToI && !i->sign && i->ty == IT_W && HT == IT_W && H == 32 && !cvt(i->args[0]->ty);
  }
  // a conversion between a float and an integer of two words (or an
  // unsigned word) the target keeps as an operation (FT_FCVT64)
  bool cvt(u8 ft) {
    return (M.features & FT_FCVT64) && HT == IT_W && (ft == IT_F32 || ft == IT_F64);
  }

  // returns the replacement for a narrower or float result, or null
  RIVR_NOINLINE Inst* expand(Inst* i) {
    Inst* a = i->args.n ? i->args[0] : nullptr;
    Inst* b = i->args.n > 1 ? i->args[1] : nullptr;
    const char* sfx = mode();
    switch (i->op) {
    case Op::Const: setPair(i, kh(i->imm), kh(i->imm >> H)); return nullptr;
    case Op::Arg: {
      Inst *lo = h(Op::Arg, nullptr), *hi = h(Op::Arg, nullptr);
      u32 at = i->aux ? 2 * (i->aux - 1) : 0;
      lo->imm = hi->imm = i->imm;
      lo->aux = at + 1;
      hi->aux = at + 2;
      setPair(i, lo, hi);
      return nullptr;
    }
    case Op::CallRes: {
      Inst* c = a->ty == WT ? P(a).lo : a;
      i64 idx = i->id < resIdx.n ? resIdx[i->id] : i->imm;
      if (i->ty != WT) {
        Inst* r = mk(Op::CallRes, i->ty, c);
        r->imm = idx;
        return r;
      }
      Inst *lo = h(Op::CallRes, c), *hi = h(Op::CallRes, c);
      lo->imm = idx;
      hi->imm = idx + 1;
      setPair(i, lo, hi);
      return nullptr;
    }
    case Op::Add:
    case Op::Sub: {
      Pair r = addSub(i->op, P(a), P(b));
      setPair(i, r.lo, r.hi);
      return nullptr;
    }
    case Op::Mul: {
      // without multiplication there is no MulHU either, but in the target's
      // own helper of the product, whose word products it selects itself,
      // and by a constant with multiply steps (FT_MULSTEP)
      // FT_MULDIV64: variables by the backend's inline helper call
      const char* mulName = H == 32 ? "__muldi3" : "__mulsi3";
      bool k = a->op == Op::Const || b->op == Op::Const, steps = (M.features & FT_MULSTEP) && k;
      bool wide = (M.features & FT_MULDIV64) && !k && S(f->name) != std::string_view(mulName);
      if ((!(M.features & FT_MUL) && !steps && !(M.ownHelpers && S(f->name) == std::string_view(mulName))) || wide) {
        callHelper(mulName, "", "", i, WT);
        return nullptr;
      }
      Pair x = P(a), y = P(b);
      Inst* cross = h(Op::Add, h(Op::Mul, x.lo, y.hi), h(Op::Mul, x.hi, y.lo));
      setPair(i, h(Op::Mul, x.lo, y.lo), h(Op::Add, h(Op::MulHU, x.lo, y.lo), cross));
      return nullptr;
    }
    case Op::MulHU: mulHigh(i); return nullptr;
    // a select of wide values selects each half on the word condition
    case Op::Select: {
      Pair x = P(b), y = P(i->args[2]);
      Inst *lo = h(Op::Select, a, x.lo), *hi = h(Op::Select, a, x.hi);
      addArg(lo, y.lo);
      addArg(hi, y.hi);
      setPair(i, lo, hi);
      return nullptr;
    }
    case Op::And:
    case Op::Or:
    case Op::Xor: {
      Pair x = P(a), y = P(b);
      setPair(i, h(i->op, x.lo, y.lo), h(i->op, x.hi, y.hi));
      return nullptr;
    }
    case Op::Not: {
      Pair x = P(a);
      setPair(i, h(Op::Not, x.lo), h(Op::Not, x.hi));
      return nullptr;
    }
    case Op::Neg: {
      Pair r = negate(P(a));
      setPair(i, r.lo, r.hi);
      return nullptr;
    }
    case Op::Shl:
    case Op::ShrL:
    case Op::ShrA:
      // a narrower shift by a wide amount only needs its low word
      if (i->ty != WT)
        return mk(i->op, i->ty, a, word(b));
      shift(i);
      return nullptr;
    case Op::RotL:
    case Op::RotR: rotate(i); return nullptr;
    // the high half's, plus the low half's when the high half is 0
    case Op::Clz: {
      Pair x = P(a);
      Inst *hc = h(Op::Clz, x.hi), *lc = h(Op::Clz, x.lo);
      hc->imm = lc->imm = H;
      setPair(i, h(Op::Add, hc, h(Op::And, toH(w(Op::Neg, w(Op::Eq, x.hi, kh(0))), true), lc)), kh(0));
      return nullptr;
    }
    case Op::Ctz: {
      Pair x = P(a);
      Inst *lc = h(Op::Ctz, x.lo), *hc = h(Op::Ctz, x.hi);
      lc->imm = hc->imm = H;
      setPair(i, h(Op::Add, lc, h(Op::And, toH(w(Op::Neg, w(Op::Eq, x.lo, kh(0))), true), hc)), kh(0));
      return nullptr;
    }
    case Op::Popcnt: {
      Pair x = P(a);
      Inst *lc = h(Op::Popcnt, x.lo), *hc = h(Op::Popcnt, x.hi);
      lc->imm = hc->imm = H;
      setPair(i, h(Op::Add, lc, hc), kh(0));
      return nullptr;
    }
    case Op::Bswap: {
      Pair x = P(a);
      Inst *lo = h(Op::Bswap, x.hi), *hi = h(Op::Bswap, x.lo);
      lo->imm = hi->imm = H;
      setPair(i, lo, hi);
      return nullptr;
    }
    case Op::BitRev: {
      Pair x = P(a);
      Inst *lo = h(Op::BitRev, x.hi), *hi = h(Op::BitRev, x.lo);
      lo->imm = hi->imm = H;
      setPair(i, lo, hi);
      return nullptr;
    }
    case Op::Crc32: {
      if (WT == IT_I64) {
        Pair x = P(b);
        Inst* c1 = mk(Op::Crc32, HT, a, x.lo);
        c1->size = (u8)(H / 8);
        c1->aux = i->aux;
        Inst* c2 = mk(Op::Crc32, HT, c1, x.hi);
        c2->size = (u8)(H / 8);
        c2->aux = i->aux;
        return c2;
      }
      // 16-bit target: expand 32-bit CRC step over word pairs via the 256-entry table
      Pair crc = P(a);
      Pair val = b->ty == WT ? P(b) : Pair{b, nullptr};
      Inst* tbl = mk(Op::Global, IT_W);
      tbl->imm = crc32Table(M, i->aux != 0);
      for (u32 j = 0; j < i->size; j++) {
        Inst* half = j < 2 ? val.lo : val.hi;
        Inst* byte = (j & 1) ? w(Op::ShrL, half, kw(8)) : half;
        Inst* idx = w(Op::And, w(Op::Xor, crc.lo, byte), kw(0xff));
        Inst* addr = w(Op::Add, tbl, w(Op::Shl, idx, kw(2)));
        Inst* a0 = mk(Op::Load, IT_W, addr);
        a0->size = 2;
        Inst* a1 = mk(Op::Load, IT_W, w(Op::Add, addr, kw(2)));
        a1->size = 2;
        Inst *eLo = M.bigEndian ? a1 : a0, *eHi = M.bigEndian ? a0 : a1;
        crc.lo = w(Op::Xor, w(Op::Or, w(Op::ShrL, crc.lo, kw(8)), w(Op::Shl, crc.hi, kw(8))), eLo);
        crc.hi = w(Op::Xor, w(Op::ShrL, crc.hi, kw(8)), eHi);
      }
      setPair(i, crc.lo, crc.hi);
      return nullptr;
    }
    case Op::Clmul: {
      Pair x = P(a), y = P(b);
      Inst *ll = h(Op::Clmul, x.lo, y.lo), *llh = h(Op::ClmulH, x.lo, y.lo);
      Inst *lh = h(Op::Clmul, x.lo, y.hi), *hl = h(Op::Clmul, x.hi, y.lo);
      ll->imm = llh->imm = lh->imm = hl->imm = H;
      setPair(i, ll, h(Op::Xor, llh, h(Op::Xor, lh, hl)));
      return nullptr;
    }
    case Op::ClmulH: {
      Pair x = P(a), y = P(b);
      Inst *lhh = h(Op::ClmulH, x.lo, y.hi), *hlh = h(Op::ClmulH, x.hi, y.lo);
      Inst *hh = h(Op::Clmul, x.hi, y.hi), *hhh = h(Op::ClmulH, x.hi, y.hi);
      lhh->imm = hlh->imm = hh->imm = hhh->imm = H;
      setPair(i, h(Op::Xor, hh, h(Op::Xor, lhh, hlh)), hhh);
      return nullptr;
    }
    case Op::DivS:
    case Op::DivU:
    case Op::RemS:
    case Op::RemU: {
      if (divPow2(i))
        return nullptr;
      const char* name = i->op == Op::DivS ? "__div" : i->op == Op::DivU ? "__udiv"
                                                   : i->op == Op::RemS   ? "__mod"
                                                                         : "__umod";
      callHelper(name, sfx, "3", i, WT);
      return nullptr;
    }
    case Op::Eq:
    case Op::Ne:
    case Op::LtS:
    case Op::LeS:
    case Op::LtU:
    case Op::LeU: return compare(i);
    case Op::Ext64: {
      Inst* lo = a;
      if (a->ty != HT) {
        lo = h(Op::Ext64, a);
        lo->sign = i->sign;
      }
      setPair(i, lo, i->sign ? h(Op::ShrA, lo, kw(H - 1)) : kh(0));
      return nullptr;
    }
    case Op::Trunc64: {
      Inst* lo = P(a).lo;
      return i->ty == HT ? lo : mk(Op::Trunc64, i->ty, lo);
    }
    case Op::DbgValue:
    case Op::Ret: {
      Vec<Inst*> xs;
      for (Inst* x : i->args) {
        if (x->ty != WT && !(x->op == Op::Load && wordsOf(x))) {
          xs.push(x);
          continue;
        }
        Pair p = P(x);
        xs.push(p.lo);
        xs.push(p.hi);
      }
      Inst* d = mk(i->op, IT_VOID);
      d->imm = i->imm;
      for (Inst* x : xs)
        addArg(d, x);
      return nullptr;
    }
    case Op::Load: load(i); return nullptr;
    case Op::Store: store(i); return nullptr;
    case Op::Call:
    case Op::CallInd: {
      Inst* c = call((u32)i->imm, i->args.p, i->args.n, i->ty, i, i);
      return i->ty == WT ? nullptr : c;
    }
    // float bits and a pair of halves through a stack slot, in memory order
    case Op::Bitcast: {
      if (i->ty == WT && wordsOf(a)) {
        Pair x = P(a);
        setPair(i, x.lo, x.hi);
        return nullptr;
      }
      u32 n = 2 * H / 8;
      Inst* s = mk(Op::Slot, IT_W);
      s->imm = f->slots.n;
      f->slots.push(Slot{n, n});
      Inst* s2 = w(Op::Add, s, kw(n / 2));
      if (i->ty == WT) {
        Inst* st = mk(Op::Store, IT_VOID, s, a);
        st->size = (u8)n;
        Inst *first = h(Op::Load, s), *second = h(Op::Load, s2);
        first->size = second->size = (u8)(n / 2);
        if (M.level)
          mk(Op::SlotEnd, IT_VOID)->imm = s->imm;
        if (M.bigEndian)
          setPair(i, second, first);
        else
          setPair(i, first, second);
        return nullptr;
      }
      Pair x = P(a);
      Inst* t1 = mk(Op::Store, IT_VOID, s, M.bigEndian ? x.hi : x.lo);
      Inst* t2 = mk(Op::Store, IT_VOID, s2, M.bigEndian ? x.lo : x.hi);
      t1->size = t2->size = (u8)(n / 2);
      Inst* l = mk(Op::Load, i->ty, s);
      l->size = (u8)n;
      if (M.level)
        mk(Op::SlotEnd, IT_VOID)->imm = s->imm;
      setPair(l, x.lo, x.hi);
      return l;
    }
    case Op::IToF: {
      bool f16 = i->ty == IT_F16;
      u8 dst = f16 ? (u8)IT_F32 : i->ty;
      Inst* r;
      if (cvt(dst)) {
        Pair x = P(a);
        r = mk(Op::IToF, dst, x.lo, x.hi);
        r->sign = i->sign;
      } else {
        r = callHelper(i->sign ? "__float" : "__floatun", sfx, dst == IT_F32 ? "sf" : "df", i, dst);
      }
      return f16 ? mk(Op::FConv, IT_F16, r) : r;
    }
    case Op::FToI: {
      Inst* src = a->ty == IT_F16 ? mk(Op::FConv, IT_F32, a) : a;
      const char* fm = src->ty == IT_F32 ? "sf" : "df";
      if (i->ty != WT)
        return call(helper("__fixuns", fm, "si"), &src, 1, IT_W, i, nullptr);
      if (cvt(src->ty)) {
        Inst *lo = h(Op::FToI, src), *hi = h(Op::FToI, src);
        lo->sign = hi->sign = i->sign;
        lo->imm = 1;
        hi->imm = 2;
        setPair(i, lo, hi);
        return nullptr;
      }
      call(helper(i->sign ? "__fix" : "__fixuns", fm, sfx), &src, 1, WT, i, nullptr);
      return nullptr;
    }
    default: fatal("internal: cannot legalize %u-bit '%s'", 2 * H, opName(i->op));
    }
  }

  RIVR_NOINLINE void run() {
    Vec<Block*> rpo;
    reversePostorder(f, rpo);
    // phis first, their operands may be defined later in loops
    Vec<Inst*> phis;
    for (Block* b : rpo)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Phi && i->ty == WT) {
          Inst* lo = f->newInst(Op::Phi, HT, b, i->loc);
          Inst* hi = f->newInst(Op::Phi, HT, b, i->loc);
          setPair(i, lo, hi);
          phis.push(i);
        }
    // and the halves of floats loaded for their bits, in their place
    for (Block* b : rpo) {
      cur = b;
      for (u32 k = 0; k < b->insts.n; k++) {
        Inst* i = b->insts[k];
        if (i->dead || !wordsLoad(i))
          continue;
        out.clear();
        loc = i->loc;
        load(i);
        for (u32 j = 0; j < out.n; j++)
          b->insts.insert(k + 1 + j, out[j]);
        k += out.n;
      }
    }
    // compute shifted CallRes slot indices from the callee's return types
    // so dead/removed CallRes instructions do not shift later pieces
    auto mapCallRes = [&](Inst* c, i64 imm) -> i64 {
      if (c->op != Op::Call && c->op != Op::CallInd)
        return imm;
      const Vec<u8>& rts = c->op == Op::CallInd ? M.sigs[(u32)c->imm].retTy : M.funcs[(u32)c->imm]->abi.retTy;
      i64 pre = 0, post = 0;
      for (u8 t : rts) {
        if (WT == IT_I64) {
          if (imm == pre)
            return post;
          pre += 1;
          post += t == IT_I64 ? 2 : 1;
        } else {
          u32 n = t == IT_I64 ? 2u : 1u;
          u32 w = t == IT_I64 || t == IT_I32 ? 2u : 1u;
          if (imm >= pre && imm < pre + n)
            return post + (imm - pre) * w;
          pre += n;
          post += n * w;
        }
      }
      return imm;
    };
    resIdx.resize(f->nextId);
    for (Block* b : rpo)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::CallRes)
          resIdx[i->id] = mapCallRes(i->args[0], i->imm);
    Vec<Inst*> dead;
    for (Block* b : rpo) {
      cur = b;
      out.clear();
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (i->op == Op::Load && wordsOf(i)) {
          dead.push(i);
          continue;
        }
        if (i->op == Op::Phi && i->ty == WT) {
          out.push(parts[i->id].lo);
          out.push(parts[i->id].hi);
          dead.push(i);
          continue;
        }
        // the debug value of a double loaded as halves: those halves
        bool words = i->op == Op::DbgValue && i->args.n == 1 && i->args[0]->op == Op::Load && wordsOf(i->args[0]);
        if (!usesWide(i) && !words) {
          out.push(i);
          continue;
        }
        loc = i->loc;
        Inst* r = expand(i);
        if (r)
          replaceAllUses(i, r);
        dead.push(i);
      }
      b->insts.clear();
      for (Inst* i : out)
        b->insts.push(i);
    }
    // constant phi operands get their halves in the entry block after Op::Arg
    Block* entry = f->blocks[0];
    u32 ins = 0;
    while (ins < entry->insts.n && entry->insts[ins]->op == Op::Arg)
      ins++;
    Vec<Inst*> ccache;
    auto entryK = [&](i64 v) {
      i64 cv = canonTy(v, HT, M.wordBits);
      for (Inst* c : ccache)
        if (c->imm == cv)
          return c;
      cur = entry;
      out.clear();
      loc = f->loc;
      Inst* c = kh(v);
      entry->insts.insert(ins++, c);
      ccache.push(c);
      return c;
    };
    for (Inst* p : phis)
      for (Inst* a : p->args) {
        Pair x = a->op == Op::Const ? Pair{entryK(a->imm), entryK(a->imm >> H)} : P(a);
        addArg(parts[p->id].lo, x.lo);
        addArg(parts[p->id].hi, x.hi);
      }
    for (Inst* i : dead) {
      for (Inst* a : i->args)
        removeUser(a, i);
      i->args.clear();
      i->dead = true;
      irEpoch++;
    }
  }
};

}  // namespace

void legalize(IRModule& m, IRFunc* f) {
  // 64-bit integers into halves of 32 bits, those into words on 16-bit targets
  {
    Legalizer L(m, f, IT_I64, m.wordBits == 32 ? (u8)IT_W : (u8)IT_I32);
    L.run();
  }
  irCleanup(f);
  if (m.wordBits == 16) {
    Legalizer L(m, f, IT_I32, IT_W);
    L.run();
    irCleanup(f);
  }
}
