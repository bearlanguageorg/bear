// rivr - expansion of IEEE 754-2019 binary16 (f16) operations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Targets without f16 arithmetic (FT_F16) compute each operation in f32
// and round the result to f16 once: exact for + - * / and sqrt, f32 having
// more than 2p + 2 bits of f16's p = 11 (Figueroa 1995, "When is double
// rounding innocuous?"; Roux 2014). With f16 conversions (FT_F16CVT) the
// values stay in float registers; without them they are their bits in
// words, converted by the soft prelude's __extendhfsf2 and __trunc[sd]fhf2.
#include "fold.h"

namespace {

struct Half {
  IRModule& M;
  IRFunc* f;
  bool conv;
  Block* cur = nullptr;
  Loc loc;
  Vec<Inst*> out, wides;  // the block's new instructions, f32 values by f16 value id
  Vec<u8> words;          // f16 values replaced by words, by id

  Half(IRModule& m, IRFunc* fn) : M(m), f(fn), conv(m.features & FT_F16CVT) {}

  bool half(Inst* x) const { return x->ty == IT_F16 || (x->id < words.n && words[x->id]); }

  Inst* mk(Op op, u8 ty, Inst* a = nullptr, Inst* b = nullptr) {
    Inst* i = f->A.make<Inst>();
    i->op = op;
    i->ty = ty;
    i->id = f->nextId++;
    i->bb = cur;
    i->loc = loc;
    if (a)
      addArg(i, a);
    if (b)
      addArg(i, b);
    out.push(i);
    return i;
  }
  Inst* call(const char* name, u8 ty, Inst* a) {
    Inst* c = mk(Op::Call, ty, a);
    for (u32 n = 0; n < M.funcs.n; n++)
      if (S(M.funcs[n]->name) == std::string_view(name)) {
        c->imm = n;
        return c;
      }
    fatal("internal: runtime helper '%s' missing", name);
  }

  // the f32 value of f16 x, once per block
  Inst* wide(Inst* x) {
    if (x->id < wides.n && wides[x->id])
      return wides[x->id];
    Inst* r;
    if (x->op == Op::Const) {
      r = mk(Op::Const, IT_F32);
      r->imm = encodeFloat(IT_F32, decodeFloat(IT_F16, x->imm));
    } else if (conv)
      r = mk(Op::FConv, IT_F32, x);
    else
      r = call("__extendhfsf2", IT_F32, x);
    if (x->id >= wides.n)
      wides.resize(x->id + 1);
    wides[x->id] = r;
    return r;
  }
  // v (f32 or f64) rounded to f16
  // (without a direct f64 conversion, F16C, by the soft rounding to odd)
  Inst* narrow(Inst* v) {
    if (conv && (v->ty == IT_F32 || M.halfFromDouble))
      return mk(Op::FConv, IT_F16, v);
    Inst* c = call(v->ty == IT_F32 ? "__truncsfhf2" : "__truncdfhf2", IT_W, v);
    return conv ? mk(Op::Bitcast, IT_F16, c) : c;
  }

  // the replacement of i, null if it stays
  Inst* expand(Inst* i) {
    Inst* a = i->args.n ? i->args[0] : nullptr;
    bool from = a && half(a), to = i->ty == IT_F16;
    switch (i->op) {
    case Op::FAdd:
    case Op::FSub:
    case Op::FMul:
    case Op::FDiv:
    case Op::FMin:
    case Op::FMax:
      if (!to)
        return nullptr;
      return narrow(mk(i->op, IT_F32, wide(a), wide(i->args[1])));
    // integral values of f16 are exact in f32
    case Op::FSqrt:
    case Op::FRound: {
      if (!to)
        return nullptr;
      Inst* x = mk(i->op, IT_F32, wide(a));
      x->imm = i->imm;
      return narrow(x);
    }
    // sign bit operations on the bits
    case Op::FNeg:
    case Op::FAbs: {
      if (!to)
        return nullptr;
      if (conv)
        return narrow(mk(i->op, IT_F32, wide(a)));
      Inst* k = mk(Op::Const, IT_W);
      k->imm = i->op == Op::FNeg ? 0x8000 : 0x7fff;
      return mk(i->op == Op::FNeg ? Op::Xor : Op::And, IT_W, a, k);
    }
    case Op::FEq:
    case Op::FNe:
    case Op::FLt:
    case Op::FLe: return from ? mk(i->op, IT_W, wide(a), wide(i->args[1])) : nullptr;
    case Op::FMA:
      if (to)
        fatal("internal: f16 fused multiply-add");
      return nullptr;
    // integers through f32: exact below 65520, rounded to infinity above
    case Op::IToF:
    case Op::FToI: {
      if (!(i->op == Op::IToF ? to : from))
        return nullptr;
      Inst* x = mk(i->op, to ? (u8)IT_F32 : i->ty, to ? a : wide(a));
      x->sign = i->sign;
      x->imm = i->imm;
      return to ? narrow(x) : x;
    }
    case Op::FConv:
      if ((conv && !(to && a->ty == IT_F64 && !M.halfFromDouble)) || (!from && !to))
        return nullptr;
      if (to)
        return narrow(a);
      return i->ty == IT_F32 ? wide(a) : mk(Op::FConv, i->ty, wide(a));
    // bits of words: f16 ones zero extended
    case Op::Bitcast: {
      if (conv || (!from && !to))
        return nullptr;
      if (from)
        return a;
      Inst* z = mk(Op::ZExt, IT_W, a);
      z->imm = 16;
      return z;
    }
    default: return nullptr;
    }
  }

  void run() {
    Vec<Inst*> dead;
    for (Block* b : f->blocks) {
      cur = b;
      out.clear();
      wides.clear();
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        loc = i->loc;
        bool to16 = i->ty == IT_F16;
        Inst* r = expand(i);
        if (!r) {
          out.push(i);
          continue;
        }
        replaceAllUses(i, r);
        if (to16 && r->ty != IT_F16) {
          if (r->id >= words.n)
            words.resize(r->id + 1);
          words[r->id] = 1;
        }
        dead.push(i);
      }
      b->insts.clear();
      for (Inst* i : out)
        b->insts.push(i);
    }
    for (Inst* i : dead) {
      for (Inst* a : i->args)
        removeUser(a, i);
      i->args.clear();
      i->dead = true;
      irEpoch++;
    }
    // without conversions the remaining values (constants, loads, phis) are words
    if (!conv)
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if (i->ty == IT_F16)
            i->ty = IT_W;
    irCleanup(f);
  }
};

}  // namespace

void expandHalf(IRModule& m, IRFunc* f) {
  if (m.features & FT_F16)
    return;
  bool any = false;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts)
      any |= !i->dead && (i->ty == IT_F16 || (i->args.n && i->args[0]->ty == IT_F16));
  if (any) {
    Half h(m, f);
    h.run();
  }
}
