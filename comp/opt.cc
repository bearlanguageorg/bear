// rivr - SSA optimizations: scalar, CFG, CSE, threading, narrowing and layout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "opt.h"

Opt::Opt(IRModule& m, IRFunc* fn) : M(m), f(fn) {}
Opt::~Opt() = default;

RIVR_NOINLINE void Opt::kill(Inst* i) {
  if (simpActive) {
    SmallVec<Inst*, 2> oldArgs;
    for (Inst* a : i->args)
      oldArgs.push(a);
    killInst(i);
    for (Inst* a : oldArgs)
      if (!a->dead && a->users.n <= 2)
        for (Inst* u : a->users)
          simpPush(u);
  } else {
    killInst(i);
  }
  changed = true;
}

RIVR_NOINLINE void Opt::replace(Inst* i, Inst* by) {
  if (simpActive) {
    simpPush(by);
    for (Inst* u : i->users)
      simpPush(u);
  }
  replaceAllUses(i, by);
  kill(i);
}

// turns i into a constant in place, keeping its users and position
RIVR_NOINLINE void Opt::toConst(Inst* i, i64 v, u8 ty) {
  bool mem = isMemOrAddrOp(i->op);
  for (Inst* u : i->users)
    mem |= isMemOrAddrOp(u->op);
  if (mem)
    memEpoch++;
  if (simpActive) {
    SmallVec<Inst*, 2> oldArgs;
    for (Inst* a : i->args)
      oldArgs.push(a);
    for (Inst* a : i->args)
      removeUser(a, i);
    i->args.clear();
    for (Inst* a : oldArgs)
      if (!a->dead && a->users.n <= 2)
        for (Inst* u : a->users)
          simpPush(u);
  } else {
    for (Inst* a : i->args)
      removeUser(a, i);
    i->args.clear();
  }
  i->op = Op::Const;
  i->ty = ty;
  i->imm = ty == IT_W ? canonW(v, M.wordBits) : v;
  changed = true;
}

// a new constant right before at, in its block
RIVR_NOINLINE Inst* Opt::constBefore(Inst* at, i64 v, u8 ty) {
  Inst* k = f->newConst(v, ty, at->bb, at->loc);
  for (u32 j = 0; j < at->bb->insts.n; j++)
    if (at->bb->insts[j] == at) {
      at->bb->insts.insert(j, k);
      break;
    }
  return k;
}

RIVR_NOINLINE void Opt::setArg(Inst* i, u32 n, Inst* v) {
  removeUser(i->args[n], i);
  i->args[n] = v;
  v->users.push(i);
}

bool Opt::binary(Op o) {
  return (o >= Op::Add && o <= Op::RotR) || isCmp(o) || (o >= Op::FAdd && o <= Op::FDiv) || isFCmp(o) ||
         o == Op::UAddSat || (o >= Op::SMin && o <= Op::UMax) || o == Op::MulHU || o == Op::MulHS || o == Op::Clmul || o == Op::ClmulH;
}

bool Opt::unary(Op o) {
  switch (o) {
  case Op::Neg:
  case Op::Not:
  case Op::SExt:
  case Op::ZExt:
  case Op::FNeg:
  case Op::IToF:
  case Op::FToI:
  case Op::FConv:
  case Op::FSqrt:
  case Op::FAbs:
  case Op::FRound:
  case Op::Ext64:
  case Op::Trunc64:
  case Op::Bitcast:
  case Op::Bswap:
  case Op::Clz:
  case Op::Ctz:
  case Op::Popcnt:
  case Op::BitRev:
  case Op::Abs:
    return true;
  default: return false;
  }
}

// !(a < b) is b <= a for integers, !(a == b) is a != b for floats
RIVR_NOINLINE bool Opt::invert(Inst* c) {
  switch (c->op) {
  case Op::Eq: c->op = Op::Ne; return true;
  case Op::Ne: c->op = Op::Eq; return true;
  case Op::FEq: c->op = Op::FNe; return true;
  case Op::FNe: c->op = Op::FEq; return true;
  case Op::LtS: c->op = Op::LeS; break;
  case Op::LeS: c->op = Op::LtS; break;
  case Op::LtU: c->op = Op::LeU; break;
  case Op::LeU: c->op = Op::LtU; break;
  default: return false;
  }
  std::swap(c->args[0], c->args[1]);
  return true;
}

// the n bytes of read-only data at global g + off in target byte order,
// false outside its data
RIVR_NOINLINE bool Opt::rodata(u32 g, i64 off, u32 n, u64& v) {
  const Global& gl = M.globals[g];
  if (gl.sect != Global::RODATA || off < 0 || (u64)off + n > gl.data.n || n > 8)
    return false;
  v = 0;
  for (u32 k = 0; k < n; k++) {
    u64 b = gl.data[(u32)off + (M.bigEndian ? k : n - 1 - k)];
    v = v << 8 | b;
  }
  return true;
}

// resolve a function pointer at constant offset off in read-only / relro data,
// following Select and Phi when every incoming vtable/table agrees on the target
RIVR_NOINLINE bool Opt::rodataFunc(Inst* b, i64 off, u32& fnIdx, u32 depth, Inst** seen, u32 nseen) {
  if (depth > 4)
    return false;
  if (b->op == Op::Global) {
    const Global& gl = M.globals[(u32)b->imm];
    if (gl.sect == Global::RELRO || gl.sect == Global::RODATA)
      for (const GlobalRef& r : gl.refs)
        if (r.func && !r.addend && (i64)r.off == off) {
          fnIdx = r.index;
          return true;
        }
    return false;
  }
  if (b->op == Op::Select) {
    u32 f1 = 0, f2 = 0;
    if (!rodataFunc(b->args[1], off, f1, depth + 1, seen, nseen) ||
        !rodataFunc(b->args[2], off, f2, depth + 1, seen, nseen) || f1 != f2)
      return false;
    fnIdx = f1;
    return true;
  }
  if (b->op == Op::Phi && b->args.n && seen && nseen < 8) {
    seen[nseen] = b;
    bool have = false;
    u32 res = 0;
    for (Inst* a : b->args) {
      bool cyc = false;
      for (u32 k = 0; k <= nseen; k++)
        if (seen[k] == a) {
          cyc = true;
          break;
        }
      if (cyc)
        continue;
      u32 fi = 0;
      if (!rodataFunc(a, off, fi, depth + 1, seen, nseen + 1))
        return false;
      if (have && fi != res)
        return false;
      res = fi;
      have = true;
    }
    if (!have)
      return false;
    fnIdx = res;
    return true;
  }
  return false;
}

// a load of read-only data at a constant address is its value; of a
// function's address in relocated read-only data (a vtable) the function
RIVR_NOINLINE bool Opt::foldLoad(Inst* i) {
  if (i->vol)
    return false;
  i64 off;
  Inst* b = addrBase(i->args[0], off);
  u64 v;
  if (i->ty == IT_W && i->size * 8u == M.wordBits) {
    u32 fnIdx = 0;
    Inst* seen[8];
    if (rodataFunc(b, off, fnIdx, 0, seen, 0)) {
      i->op = Op::Func;
      i->imm = fnIdx;
      for (Inst* a : i->args)
        removeUser(a, i);
      i->args.clear();
      i->size = 0;
      changed = true;
      return true;
    }
  }
  if (b->op != Op::Global || !rodata((u32)b->imm, off, i->size, v))
    return false;
  if (isFloatTy(i->ty)) {
    toConst(i, (i64)v, i->ty);
    return true;
  }
  if (i->ty != IT_W)
    return false;
  toConst(i, extConst((i64)v, i->size * 8, i->sign), IT_W);
  return true;
}

// Closed-world single-target vtable devirtualization (Rapid Type Analysis):
// in a whole program (M.hasMain), a virtual call (CallInd of a TC_RO vtable
// slot load) whose slot offset and signature match only one function across
// all instantiated vtables in M becomes a direct Call.
RIVR_NOINLINE bool Opt::devirtCall(Inst* i) {
  if (!M.hasMain || i->args.n < 2 || (u32)i->imm >= M.sigs.n)
    return false;
  Inst* ld = i->args[0];
  if (ld->op != Op::Load || ld->vol || ld->tc != TC_RO || ld->ty != IT_W || ld->size * 8u != M.wordBits)
    return false;
  i64 off = 0;
  addrBase(ld->args[0], off);
  if (off < 0 || (u64)off % (M.wordBits / 8) != 0)
    return false;
  const CallSig& sig = M.sigs[(u32)i->imm];
  auto sameLoc = [](const ArgLoc& a, const ArgLoc& b) {
    return a.fp == b.fp && a.single == b.single && a.ptr == b.ptr && a.byte == b.byte && a.reg == b.reg && a.off == b.off;
  };
  auto sameSig = [&](const CallSig& a, const CallSig& b) {
    if (a.argStack != b.argStack || a.pop != b.pop || a.locs.n != b.locs.n || a.rets.n != b.rets.n ||
        a.retTy.n != b.retTy.n || a.locFirst.n != b.locFirst.n)
      return false;
    for (u32 k = 0; k < a.locs.n; k++)
      if (!sameLoc(a.locs[k], b.locs[k]))
        return false;
    for (u32 k = 0; k < a.rets.n; k++)
      if (!sameLoc(a.rets[k], b.rets[k]))
        return false;
    for (u32 k = 0; k < a.retTy.n; k++)
      if (a.retTy[k] != b.retTy[k])
        return false;
    for (u32 k = 0; k < a.locFirst.n; k++)
      if (a.locFirst[k] != b.locFirst[k])
        return false;
    return true;
  };
  u32 cand = ~0u;
  for (u32 gi = 0; gi < M.globals.n; gi++) {
    if (gi < M.escapes.n && !M.escapes[gi])
      continue;
    const Global& gl = M.globals[gi];
    if (gl.sect != Global::RELRO && gl.sect != Global::RODATA)
      continue;
    std::string_view nm = S(gl.name);
    if (nm.size() <= 7 || nm.substr(nm.size() - 7) != ".vtable")
      continue;
    for (const GlobalRef& r : gl.refs) {
      if (!r.func || r.addend || (i64)r.off != off)
        continue;
      if (r.index >= M.funcs.n || !sameSig(M.funcs[r.index]->abi, sig))
        continue;
      if (cand == ~0u)
        cand = r.index;
      else if (cand != r.index)
        return false;
    }
  }
  if (cand == ~0u)
    return false;
  i->op = Op::Call;
  i->imm = cand;
  removeUser(ld, i);
  i->args.erase(0);
  changed = true;
  return true;
}

namespace {
template <typename ArgFn>
static inline Opt::ValBounds boundsOfCore(u32 W, Inst* x, ArgFn arg) {
  auto bitsOf = [](u64 v) { return v ? 64u - (u32)__builtin_clzll(v) : 0u; };
  auto max2 = [](u32 a, u32 b) { return a > b ? a : b; };
  auto min2 = [](u32 a, u32 b) { return a < b ? a : b; };
  u32 u = W, s = W;
  switch (x->op) {
  case Op::Const: {
    u = x->imm >= 0 ? bitsOf((u64)x->imm) : W;
    u64 v = x->imm < 0 ? ~(u64)x->imm : (u64)x->imm;
    s = v ? 65u - (u32)__builtin_clzll(v) : 1u;
    break;
  }
  case Op::ZExt: {
    Opt::ValBounds a = arg(0);
    u = min2(a.u, (u32)x->imm);
    break;
  }
  case Op::SExt: {
    Opt::ValBounds a = arg(0);
    u = a.u < x->imm ? (u32)a.u : W;
    s = min2(a.s, (u32)x->imm);
    break;
  }
  case Op::And: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = min2(a.u, b.u);
    s = max2(a.s, b.s);
    break;
  }
  case Op::Or:
  case Op::Xor: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = max2(a.u, b.u);
    s = max2(a.s, b.s);
    break;
  }
  case Op::Select: {
    Opt::ValBounds a = arg(1), b = arg(2);
    u = max2(a.u, b.u);
    s = max2(a.s, b.s);
    break;
  }
  case Op::Add: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = max2(a.u, b.u) + 1;
    s = max2(a.s, b.s) + 1;
    break;
  }
  case Op::Sub: {  // c - x of an x at most c is at most c
    Opt::ValBounds a = arg(0), b = arg(1);
    Inst* c = x->args[0];
    if (Opt::isC(c) && c->imm >= 0 && b.u < W && (u64)c->imm >= Opt::lowMask(b.u))
      u = bitsOf((u64)c->imm);
    s = max2(a.s, b.s) + 1;
    break;
  }
  case Op::Neg: {
    s = (u32)arg(0).s + 1;
    break;
  }
  case Op::Not: {
    s = arg(0).s;
    break;
  }
  case Op::UAddSat: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = min2(max2(a.u, b.u) + 1, (u32)x->imm);
    break;
  }
  case Op::Abs: {
    Opt::ValBounds a = arg(0);
    // |x| of k signed bits fits in k unsigned bits when k < W
    u = min2(a.u, a.s);
    s = (u32)a.s + 1;
    break;
  }
  case Op::Bswap:
  case Op::BitRev:
  case Op::Clmul:
  case Op::ClmulH: u = (u32)x->imm; break;
  case Op::RotL:
  case Op::RotR:
    if ((u32)x->imm && (u32)x->imm < W)
      u = (u32)x->imm;
    break;
  case Op::Clz:
  case Op::Ctz:
  case Op::Popcnt: u = bitsOf((u64)x->imm); break;
  case Op::Crc32: u = 32; break;
  case Op::UMin: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = min2(a.u, b.u);
    s = max2(a.s, b.s);
    break;
  }
  case Op::UMax: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = max2(a.u, b.u);
    s = max2(a.s, b.s);
    break;
  }
  case Op::SMin:
  case Op::SMax: {
    Opt::ValBounds a = arg(0), b = arg(1);
    if (a.u < W && b.u < W)
      u = x->op == Op::SMin ? min2(a.u, b.u) : max2(a.u, b.u);
    s = max2(a.s, b.s);
    break;
  }
  case Op::Mul: {
    Opt::ValBounds a = arg(0), b = arg(1);
    u = (u32)a.u + b.u;
    s = (u32)a.s + b.s;
    break;
  }
  case Op::ShrL:
    if (Opt::isC(x->args[1]) && (u64)x->args[1]->imm < W) {
      u32 a = arg(0).u, c = (u32)x->args[1]->imm;
      u = a > c ? a - c : 0;
    }
    break;
  case Op::ShrA:
    if (Opt::isC(x->args[1]) && (u64)x->args[1]->imm < W) {
      Opt::ValBounds a = arg(0);
      u32 c = (u32)x->args[1]->imm;
      if (a.u < W)
        u = a.u > c ? a.u - c : 0;
      s = a.s > c ? a.s - c : 1;
    }
    break;
  case Op::Shl:
    if (Opt::isC(x->args[1]) && (u64)x->args[1]->imm < W) {
      Opt::ValBounds a = arg(0);
      u32 c = (u32)x->args[1]->imm;
      u = (u32)a.u + c;
      s = (u32)a.s + c;
    }
    break;
  case Op::DivU: {
    u32 a = arg(0).u;
    u = x->imm && a > x->imm ? (u32)x->imm : a;
    break;
  }
  case Op::DivS:
  case Op::RemS:
    if (x->imm == 32)
      s = 32;
    break;
  case Op::RemU: {
    u32 r = x->imm ? (u32)x->imm : W, a = arg(0).u, b = arg(1).u;
    if (Opt::isC(x->args[1])) {
      u32 w = x->imm ? (u32)x->imm : W;
      u64 dv = (u64)x->args[1]->imm & Opt::lowMask(w);
      if (dv > 0) {
        u32 bw = bitsOf(dv - 1);
        if (bw < r)
          r = bw;
      }
    }
    u = min2(r, min2(a, b));
    break;
  }
  case Op::Bitcast: {
    u8 st = x->args[0]->ty;
    u = st == IT_F32 ? 32 : st == IT_F16 ? 16
                                         : W;
    break;
  }
  case Op::Load:
  case Op::Arg:
    if (x->size && x->size * 8u < W) {
      if (!x->sign)
        u = x->size * 8u;
      s = x->size * 8u + !x->sign;
    }
    break;
  case Op::Phi: {
    u = 0;
    s = 0;
    for (u32 k = 0; k < x->args.n; k++)
      if (x->args[k] != x) {
        Opt::ValBounds a = arg(k);
        u = max2(u, a.u);
        s = max2(s, a.s);
      }
    break;
  }
  default:
    if (isCmp(x->op) || isFCmp(x->op))
      u = 1;
    break;
  }
  if (u > W)
    u = W;
  if (u < W && u + 1 < s)
    s = u + 1;
  if (s > W)
    s = W;
  return Opt::ValBounds{(u8)u, (u8)s};
}

RIVR_NOINLINE static Opt::ValBounds boundsOfImpl(u32 W, Inst* x, Opt::ValBounds (*argFn)(Inst*, void*), void* ctx) {
  return boundsOfCore(W, x, [&](u32 k) {
    return argFn ? argFn(x->args[k], ctx) : Opt::ValBounds{(u8)W, (u8)W};
  });
}

static Opt::ValBounds boundsOfTab(u32 W, Inst* x, const Opt::ValBounds* p, u32 n) {
  return boundsOfCore(W, x, [&](u32 k) {
    Inst* a = x->args[k];
    return a->ty == IT_W && a->id < n ? p[a->id] : Opt::ValBounds{(u8)W, (u8)W};
  });
}
}  // namespace

Opt::ValBounds Opt::boundsOf(Inst* x, ValBounds (*argFn)(Inst*, void*), void* ctx) {
  return boundsOfImpl(M.wordBits, x, argFn, ctx);
}

void Opt::computeBounds() {
  const Vec<Block*>& po = irRPO(f);
  u32 n = f->nextId;
  btab.resize(n);
  scrByte.resize(n);
  if (n) {
    memset(btab.p, 0, (size_t)n * sizeof(ValBounds));
    memset(scrByte.p, 0, n);
  }
  ValBounds* btabP = btab.p;
  u8* byteP = scrByte.p;
  Vec<Inst*>& wl = scrWl;
  wl.clear();
  u32 W = M.wordBits;
  ValBounds full{(u8)W, (u8)W};
  static Vec<u8> indW;
  bool hasInd = false;
  for (Block* b : po)
    for (Inst* x : b->insts) {
      if (x->dead || x->ty != IT_W)
        continue;
      Op op = x->op;
      if (op == Op::Const) {
        u32 u = x->imm >= 0 ? (x->imm ? 64u - (u32)__builtin_clzll((u64)x->imm) : 0u) : W;
        u64 av = x->imm < 0 ? ~(u64)x->imm : (u64)x->imm;
        u32 s = av ? 65u - (u32)__builtin_clzll(av) : 1u;
        if (u > W)
          u = W;
        if (u < W && u + 1 < s)
          s = u + 1;
        if (s > W)
          s = W;
        byteP[x->id] = 3;
        btabP[x->id] = ValBounds{(u8)u, (u8)s};
        continue;
      }
      if (isCmp(op) || isFCmp(op)) {
        byteP[x->id] = 3;
        btabP[x->id] = ValBounds{1, 2};
        continue;
      }
      if (op == Op::Load || op == Op::Arg) {
        u32 bits = x->size * 8u;
        byteP[x->id] = 3;
        btabP[x->id] = bits && bits < W ? ValBounds{(u8)(x->sign ? W : bits), (u8)(bits + !x->sign)} : full;
        continue;
      }
      if (op == Op::Slot || op == Op::Global || op == Op::Func ||
          op == Op::Call || op == Op::CallInd || op == Op::Syscall) {
        byteP[x->id] = 3;
        btabP[x->id] = full;
        continue;
      }
      ValBounds v = boundsOfTab(W, x, btabP, n);
      if (op == Op::Phi) {
        bool back = false;
        for (Inst* a : x->args)
          if (a != x && a->ty == IT_W && a->id < n && !byteP[a->id]) {
            back = true;
            break;
          }
        if (back) {
          if (x->args.n == 2 && b->preds.n == 2) {
            u32 iw = inductionWidth(x);
            if (iw < W) {
              if (!hasInd) {
                indW.resize(n);
                memset(indW.p, 0, n);
                hasInd = true;
              }
              indW.p[x->id] = (u8)(iw + 1);
              if (iw < v.u) {
                v.u = (u8)iw;
                if (v.u < W && v.u + 1 < v.s)
                  v.s = (u8)(v.u + 1);
              }
            }
          }
          byteP[x->id] = 2;
          btabP[x->id] = v;
          wl.push(x);
          continue;
        }
      }
      byteP[x->id] = 1;
      btabP[x->id] = v;
    }
  auto widen = [&](u8 v) -> u8 {
    return v <= 8 ? 8 : v <= 16 ? 16
                    : v <= 32   ? 32
                                : (u8)W;
  };
  while (wl.n) {
    Inst* x = wl.p[--wl.n];
    byteP[x->id] = 1;
    ValBounds v = boundsOfTab(W, x, btabP, n);
    ValBounds prev = btabP[x->id];
    if (x->op == Op::Phi) {
      if (hasInd && indW.p[x->id]) {
        u8 iw = (u8)(indW.p[x->id] - 1);
        if (iw < v.u) {
          v.u = iw;
          if (v.u < W && v.u + 1 < v.s)
            v.s = (u8)(v.u + 1);
        }
      }
      if (v.u > prev.u)
        v.u = widen(v.u);
      if (v.s > prev.s)
        v.s = widen(v.s);
      if (v.u < W && v.u + 1 < v.s)
        v.s = (u8)(v.u + 1);
    }
    if (v.u != prev.u || v.s != prev.s) {
      btabP[x->id] = v;
      for (Inst* u : x->users)
        if (!u->dead && u->ty == IT_W && u->id < n && byteP[u->id] == 1) {
          byteP[u->id] = 2;
          wl.push(u);
        }
    }
  }
  if (indW.cap > 65536)
    indW.reset();
  wEpoch = irEpoch;
}

Opt::ValBounds Opt::bounds(Inst* x) {
  u8 W = (u8)M.wordBits;
  if (x->ty != IT_W)
    return ValBounds{W, W};
  Op op = x->op;
  if (op == Op::Const) {
    u32 u = x->imm >= 0 ? (x->imm ? 64u - (u32)__builtin_clzll((u64)x->imm) : 0u) : W;
    u64 av = x->imm < 0 ? ~(u64)x->imm : (u64)x->imm;
    u32 s = av ? 65u - (u32)__builtin_clzll(av) : 1u;
    if (u > W)
      u = W;
    if (u < W && u + 1 < s)
      s = u + 1;
    if (s > W)
      s = W;
    return ValBounds{(u8)u, (u8)s};
  }
  if (isCmp(op) || isFCmp(op))
    return ValBounds{1, 2};
  if (op == Op::Slot || op == Op::Global || op == Op::Func ||
      op == Op::Call || op == Op::CallInd || op == Op::Syscall)
    return ValBounds{W, W};
  if (op == Op::Load || op == Op::Arg) {
    if (!x->size || x->size * 8u >= W)
      return ValBounds{W, W};
    u8 bits = (u8)(x->size * 8u);
    return x->sign ? ValBounds{W, bits} : ValBounds{bits, (u8)(bits + 1)};
  }
  if (wEpoch != irEpoch && !(wKeep && wEpoch))
    computeBounds();
  if (x->id < btab.n) {
    ValBounds b = btab[x->id];
    return b.s ? b : ValBounds{W, W};
  }
  return boundsTo(x, 4);
}

Opt::ValBounds Opt::boundsTo(Inst* x, u32 depth) {
  u8 W = (u8)M.wordBits;
  if (x->ty != IT_W)
    return ValBounds{W, W};
  if (wEpoch && x->id < btab.n) {
    ValBounds b = btab[x->id];
    return b.s ? b : ValBounds{W, W};
  }
  if (!depth)
    return ValBounds{W, W};
  struct Ctx {
    Opt* o;
    u32 d;
  } ctx{this, depth - 1};
  return boundsOfImpl(
      W, x, [](Inst* a, void* c) { return ((Ctx*)c)->o->boundsTo(a, ((Ctx*)c)->d); }, &ctx);
}

// masked compare (x & m) == c (or !=) as a range compare when the matching
// values form one interval at an unsigned or signed domain boundary
RIVR_NOINLINE bool Opt::foldMaskedCmp(Inst* i) {
  if ((i->op != Op::Eq && i->op != Op::Ne) || i->ty != IT_W || i->imm)
    return false;
  Inst *a = i->args[0], *b = i->args[1];
  if (isC(a) && !isC(b))
    std::swap(a, b);
  if (!isC(b) || a->op != Op::And || a->ty != IT_W)
    return false;
  Inst *x = a->args[0], *km = a->args[1];
  if (isC(x) && !isC(km))
    std::swap(x, km);
  if (!isC(km) || isC(x))
    return false;
  u32 W = M.wordBits;
  u64 wmask = lowMask(W), m = (u64)km->imm & wmask, c = (u64)b->imm & wmask;
  bool eq = i->op == Op::Eq;
  if (c & ~m) {
    toConst(i, eq ? 0 : 1, IT_W);
    return true;
  }
  ValBounds bx = bounds(x);
  u32 uw = bx.u;
  u64 umask = bx.uMask(), mw = m & umask;
  if (c & ~mw) {
    toConst(i, eq ? 0 : 1, IT_W);
    return true;
  }
  if (!mw) {
    toConst(i, (c == 0) == eq ? 1 : 0, IT_W);
    return true;
  }
  auto rewrite = [&](Op op, Inst* lhs, Inst* rhs) {
    i->op = op;
    setArg(i, 0, lhs);
    setArg(i, 1, rhs);
    changed = true;
    return true;
  };
  auto k = [&](i64 v) { return constBefore(i, canonW(v, W), IT_W); };
  // signed comparison on v (sign-extended from bw bits)
  auto emitSigned = [&](Inst* v, u32 bw, u32 shift, u64 cv, bool isEq) -> bool {
    u64 sbit = 1ull << (bw - 1), step = 1ull << shift;
    if (cv == sbit) {
      u64 smin = bw == 64 ? (1ull << 63) : (~0ull << (bw - 1));
      i64 bound = canonW((i64)(smin + step), W);
      if (!bound)
        return isEq ? rewrite(Op::LtS, v, k(0)) : rewrite(Op::LeS, k(0), v);
      return isEq ? rewrite(Op::LtS, v, k(bound)) : rewrite(Op::LtS, k(bound - 1), v);
    }
    if (cv == sbit - step) {
      if (!cv)
        return isEq ? rewrite(Op::LeS, k(0), v) : rewrite(Op::LtS, v, k(0));
      return isEq ? rewrite(Op::LtS, k((i64)(cv - 1)), v) : rewrite(Op::LtS, v, k((i64)cv));
    }
    return false;
  };
  // x already sign-extended from sw bits (including full-width words)
  u32 sw = bx.s;
  if (sw < W && !(m & lowMask(sw - 1))) {
    if (c == 0)
      return eq ? rewrite(Op::LeS, k(0), x) : rewrite(Op::LtS, x, k(0));
    if (c == m)
      return eq ? rewrite(Op::LtS, x, k(0)) : rewrite(Op::LeS, k(0), x);
    toConst(i, eq ? 0 : 1, IT_W);
    return true;
  }
  if (sw <= W) {
    u32 shift = (u32)__builtin_ctzll(m);
    if (shift > 0 && shift < W) {
      u64 lo = lowMask(shift), top = m | lo;
      u32 bw = 0;
      bool hiOnes = false;
      if (top == wmask) {
        bw = sw > shift + 1 ? sw : shift + 1;
        hiOnes = bw < W;
      } else if (top < wmask && ((top + 1) & top) == 0) {
        bw = (u32)__builtin_ctzll(top + 1);
        if (bw < sw)
          bw = 0;
      }
      if (bw > shift && bw <= W) {
        u64 bmask = lowMask(bw), bm = m & bmask, bc = c & bmask;
        if (hiOnes) {
          u64 hi = wmask & ~bmask;
          u64 expect = (bc & (1ull << (bw - 1))) ? hi : 0;
          if ((c & hi) != expect) {
            toConst(i, eq ? 0 : 1, IT_W);
            return true;
          }
        }
        if (emitSigned(x, bw, shift, bc, eq))
          return true;
        if (bc == 0) {
          u64 lim = 1ull << shift;
          return eq ? rewrite(Op::LtU, x, k((i64)lim)) : rewrite(Op::LtU, k((i64)(lim - 1)), x);
        }
        if (bc == bm) {
          i64 loBound = canonW((i64)(0ull - (1ull << shift)), W);
          return eq ? rewrite(Op::LtU, k((i64)((u64)loBound - 1)), x) : rewrite(Op::LtU, x, k(loBound));
        }
      }
    }
  }
  // x unsigned within uw < W bits
  if (uw < W) {
    u32 shift = (u32)__builtin_ctzll(mw);
    if (shift > 0) {
      u64 lo = lowMask(shift), top = mw | lo;
      u32 bw = 0;
      if (top == ~0ull)
        bw = 64;
      else if (((top + 1) & top) == 0)
        bw = (u32)__builtin_ctzll(top + 1);
      if (bw >= uw && bw > shift && bw < W) {
        bool nat = bw == 8 || bw == 16 || bw == 32;
        u64 sbit = 1ull << (bw - 1), step = 1ull << shift;
        bool load = x->op == Op::Load && !x->sign && x->size * 8u == bw &&
                    (irRealUsers(x) == 1 || (x->lowBits && x->lowBits <= bw));
        // single-bit MSB tests only sign-extend a matching load (which
        // narrowLoads flips to signed); other values stay unsigned
        if (nat && (c == sbit || c == sbit - step) && (shift < bw - 1 || load)) {
          u32 at = 0;
          while (i->bb->insts[at] != i)
            at++;
          Inst* sx = insertAt(i->bb, at, Op::SExt, IT_W, i->loc);
          sx->imm = bw;
          addArg(sx, x);
          return emitSigned(sx, bw, shift, c, eq);
        }
        if (c == 0) {
          u64 lim = 1ull << shift;
          return eq ? rewrite(Op::LtU, x, k((i64)lim)) : rewrite(Op::LtU, k((i64)(lim - 1)), x);
        }
        if (c == mw)
          return eq ? rewrite(Op::LtU, k((i64)(mw - 1)), x) : rewrite(Op::LtU, x, k((i64)mw));
      }
    }
  }
  return false;
}

// Exact divisibility test x % c == 0 / != 0 via modular inverse
// (Granlund and Montgomery, PLDI 1994, sec. 9)
RIVR_NOINLINE bool Opt::foldRemZero(Inst* i) {
  if (expanded || !M.level)
    return false;
  Inst* rem = nullptr;
  if (i->op == Op::CondBr) {
    rem = i->args[0];
  } else if (i->op == Op::Eq || i->op == Op::Ne) {
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(a))
      std::swap(a, b);
    if (!isK(b, 0))
      return false;
    rem = a;
  } else {
    return false;
  }
  if (!rem || (rem->op != Op::RemU && rem->op != Op::RemS) || rem->ty != IT_W || !isC(rem->args[1]) ||
      irRealUsers(rem) != 1)
    return false;
  if (i->op != Op::CondBr && i->imm && rem->imm != 32 && M.wordBits != 32)
    return false;
  u32 w = rem->imm == 32 ? 32u : M.wordBits;
  u64 maskW = lowMask(w);
  u64 c = (u64)rem->args[1]->imm & maskW;
  bool sign = rem->op == Op::RemS;
  bool negd = sign && (c >> (w - 1) & 1);
  u64 d = negd ? (0 - c) & maskW : c;
  if (d <= 1)
    return false;
  bool power = !(d & (d - 1));
  if (!power && (M.size >= 2 || !(M.features & FT_MUL)))
    return false;
  u32 at = 0;
  while (i->bb->insts[at] != i)
    at++;
  auto ins = [&](Op op, Inst* x, Inst* y, i64 imm = 0) {
    Inst* r = insertAt(i->bb, at++, op, IT_W, i->loc);
    if (x)
      addArg(r, x);
    if (y)
      addArg(r, y);
    r->imm = imm;
    return r;
  };
  auto kc = [&](u64 v) { return ins(Op::Const, nullptr, nullptr, canonW((i64)v, M.wordBits)); };
  // The low bits test divisibility even for a negative dividend.
  if (power) {
    setArg(i, i->args[0] == rem ? 0 : 1, ins(Op::And, rem->args[0], kc(d - 1)));
    kill(rem);
    return true;
  }
  Inst* x = rem->args[0];
  if (w == 64 && (M.features & FT_CMP32) && d <= lowMask(32 - sign) &&
      bounds(x).fits(32, sign)) {
    w = 32;
    maskW = lowMask(w);
  }
  u32 k = (u32)__builtin_ctzll(d);
  u64 dodd = d >> k, inv = 1;
  for (u32 s = 0; s < 6; s++)
    inv *= 2 - dodd * inv;
  inv &= maskW;
  u64 q = sign ? ((1ull << (w - 1)) - 1) / d : maskW / d;
  u64 bound = sign ? 2 * q : q;
  Inst* val = ins(Op::Mul, x, kc(inv));
  if (sign)
    val = ins(Op::Add, val, kc((q << k) & maskW));
  if (k)
    val = ins(Op::RotR, val, kc(k), w);
  u32 cimm = 0;
  if (w == 32 && M.wordBits == 64 && !k) {
    if (M.features & FT_CMP32)
      cimm = 32;
    else
      val = ins(Op::ZExt, val, nullptr, 32);
  }
  Inst* lim = kc(bound);
  if (i->op == Op::CondBr) {
    Inst* cmp = ins(Op::LtU, lim, val, cimm);
    setArg(i, 0, cmp);
  } else {
    bool eq = i->op == Op::Eq;
    i->op = eq ? Op::LeU : Op::LtU;
    i->imm = cimm;
    setArg(i, 0, eq ? val : lim);
    setArg(i, 1, eq ? lim : val);
  }
  kill(rem);
  changed = true;
  return true;
}

// operations the known bits make redundant: masks keeping every possible
// bit, extensions of values that fit, x == 1 and x != 0 of a 0 or 1
RIVR_NOINLINE bool Opt::knownBits(Inst* i) {
  if (i->op == Op::IToF) {
    if (!i->sign && i->args[0]->ty == IT_W && bounds(i->args[0]).nonNeg(M.wordBits)) {
      i->sign = true;
      changed = true;
      return true;
    }
    return false;
  }
  if (i->ty != IT_W)
    return false;
  switch (i->op) {
  case Op::And:
    for (u32 k = 0; k < 2; k++) {
      Inst* m = i->args[1 - k];
      if (isC(m)) {
        u64 mask = bounds(i->args[k]).uMask();
        if (((u64)m->imm & mask) == mask) {
          replace(i, i->args[k]);
          return true;
        }
      }
    }
    return false;
  case Op::ZExt:
    if (bounds(i->args[0]).fitsU((u32)i->imm)) {
      replace(i, i->args[0]);
      return true;
    }
    return false;
  case Op::UAddSat:
    if (isK(i->args[1], 0) && bounds(i->args[0]).fitsU((u32)i->imm)) {
      replace(i, i->args[0]);
      return true;
    }
    return false;
  case Op::SExt:
    if (bounds(i->args[0]).fitsS((u32)i->imm)) {
      replace(i, i->args[0]);
      return true;
    }
    return false;
  case Op::DivS:
  case Op::RemS: {
    u32 w = i->imm ? (u32)i->imm : M.wordBits;
    if (bounds(i->args[0]).nonNeg(w) && bounds(i->args[1]).nonNeg(w)) {
      i->op = i->op == Op::DivS ? Op::DivU : Op::RemU;
      changed = true;
      return true;
    }
    return false;
  }
  case Op::ShrA:
    if (bounds(i->args[0]).nonNeg(M.wordBits)) {
      i->op = Op::ShrL;
      changed = true;
      return true;
    }
    return false;
  case Op::Eq:
  case Op::Ne: {
    Inst *a = i->args[0], *b = i->args[1];
    if (isC(a))
      std::swap(a, b);
    if (a->ty == IT_W && isK(b, i->op == Op::Eq ? 1 : 0) && bounds(a).isBool()) {
      replace(i, a);
      return true;
    }
    if (a->ty == IT_W && isC(b)) {
      u32 w = i->imm ? (u32)i->imm : M.wordBits;
      u64 bv = (u64)b->imm & lowMask(w);
      if (bv) {
        u32 wa = width(a);
        if (wa < w && bv > lowMask(wa)) {
          toConst(i, i->op == Op::Ne ? 1 : 0, IT_W);
          return true;
        }
      }
      if (a->op == Op::ShrL && isK(b, 0) && isC(a->args[1])) {
        u64 c = (u64)a->args[1]->imm;
        Inst* x = a->args[0];
        if (c > 0 && c < w && (w == M.wordBits || width(x) <= w)) {
          u32 at = 0;
          while (i->bb->insts[at] != i)
            at++;
          Inst* lim = insertAt(i->bb, at, Op::Const, IT_W, i->loc);
          lim->imm = canonW((i64)(1ull << c), w);
          bool eq = i->op == Op::Eq;
          i->op = eq ? Op::LtU : Op::LeU;
          setArg(i, 0, eq ? x : lim);
          setArg(i, 1, eq ? lim : x);
          changed = true;
          return true;
        }
      }
    }
    if (foldRemZero(i))
      return true;
    return foldMaskedCmp(i);
  }
  case Op::LtS:
  case Op::LeS:
  case Op::LtU:
  case Op::LeU: {
    Inst *a = i->args[0], *b = i->args[1];
    if (a->ty != IT_W || isC(a) == isC(b))
      return false;
    u32 w = i->imm ? (u32)i->imm : M.wordBits;
    bool lhsC = isC(a);
    Inst *x = lhsC ? b : a, *k = lhsC ? a : b;
    u32 wx = width(x);
    if (wx >= w)
      return false;
    u64 hi = lowMask(wx);
    bool lt = i->op == Op::LtS || i->op == Op::LtU;
    if (i->op == Op::LtU || i->op == Op::LeU) {
      u64 u = (u64)k->imm & lowMask(w);
      if (lhsC ? (lt ? u >= hi : u > hi) : (lt ? u == 0 : false)) {
        toConst(i, 0, IT_W);
        return true;
      }
      if (lhsC ? (!lt && u == 0) : (lt ? u > hi : u >= hi)) {
        toConst(i, 1, IT_W);
        return true;
      }
      return false;
    }
    i64 s = canonW(k->imm, w);
    if (lhsC ? (lt ? s >= (i64)hi : s > (i64)hi) : (lt ? s <= 0 : s < 0)) {
      toConst(i, 0, IT_W);
      return true;
    }
    if (lhsC ? (lt ? s < 0 : s <= 0) : (lt ? s > (i64)hi : s >= (i64)hi)) {
      toConst(i, 1, IT_W);
      return true;
    }
    if (s == 0 && (lhsC == lt)) {
      i->op = lhsC ? Op::Ne : Op::Eq;
      changed = true;
      return true;
    }
    return false;
  }
  default: return false;
  }
}

// unsigned saturating add: select(a + b > M, M, a + b) for a, b fitting in
// w bits (w < W), or select(a + b <u a, M, a + b) / select(M - a <u b, M, a + b)
RIVR_NOINLINE bool Opt::foldUAddSat(Inst* i) {
  if (expanded)
    return false;
  u32 W = M.wordBits;
  Inst *c = i->args[0], *t = i->args[1], *e = i->args[2];
  if (i->ty != IT_W || !isCmp(c->op))
    return false;
  u64 wmask = W >= 64 ? ~0ull : (1ull << W) - 1;
  auto isSatWidth = [&](i64 v, u32& w) {
    u64 u = (u64)v & wmask;
    for (u32 b : {8u, 16u, 32u, W}) {
      if (b > W)
        continue;
      u64 m = b >= 64 ? ~0ull : (1ull << b) - 1;
      if (u == m) {
        w = b;
        return true;
      }
    }
    return false;
  };
  for (u32 k = 0; k < 2; k++) {
    Inst *sat = k ? e : t, *sum = k ? t : e;
    u32 w = 0;
    if (!isC(sat) || !isSatWidth(sat->imm, w))
      continue;
    u64 m = w >= 64 ? ~0ull : (1ull << w) - 1;
    bool onTrue = k == 0;
    Inst* add = sum;
    bool wrapped = false;
    if (w < W && ((sum->op == Op::ZExt && sum->imm == w) ||
                  (sum->op == Op::And && isC(sum->args[1]) && ((u64)sum->args[1]->imm & wmask) == m))) {
      add = sum->args[0];
      wrapped = true;
    }
    if (add->op != Op::Add || add->ty != IT_W)
      continue;
    Inst *x = add->args[0], *y = add->args[1];
    bool ok = false;
    if (!wrapped && w < W && (!c->imm || (c->imm == 32 && w < 32)) && width(x) <= w && width(y) <= w) {
      Inst *a = c->args[0], *b = c->args[1];
      bool gt = ((c->op == Op::LtU || c->op == Op::LtS) && b == sum && isK(a, (i64)m)) ||
                ((c->op == Op::LeU || c->op == Op::LeS) && b == sum && isK(a, (i64)(m + 1)));
      bool le = ((c->op == Op::LeU || c->op == Op::LeS) && a == sum && isK(b, (i64)m)) ||
                ((c->op == Op::LtU || c->op == Op::LtS) && a == sum && isK(b, (i64)(m + 1)));
      ok = onTrue ? gt : le;
    }
    if (!ok && (c->op == Op::LtU || c->op == Op::LeU) &&
        ((w == W && !c->imm) || (wrapped && !c->imm) || (w == 32 && c->imm == 32)) &&
        (w == W || (width(x) <= w && width(y) <= w))) {
      Inst *a = c->args[0], *b = c->args[1];
      bool ov = c->op == Op::LtU && a == sum && (b == x || b == y);
      bool no = c->op == Op::LeU && b == sum && (a == x || a == y);
      ok = onTrue ? ov : no;
    }
    if (!ok && !wrapped && (c->op == Op::LtU || c->op == Op::LeU) && !c->imm &&
        (w == W || (width(x) <= w && width(y) <= w))) {
      i64 km = canonW((i64)m, W);
      auto isComp = [&](Inst* d, Inst* v) {
        if (w == W && d->op == Op::Not && d->args[0] == v)
          return true;
        if (d->op == Op::Xor && ((d->args[0] == v && isK(d->args[1], km)) || (d->args[1] == v && isK(d->args[0], km))))
          return true;
        return d->op == Op::Sub && isK(d->args[0], km) && d->args[1] == v;
      };
      Inst *a = c->args[0], *b = c->args[1];
      bool ov = c->op == Op::LtU && ((isComp(a, x) && b == y) || (isComp(a, y) && b == x));
      bool no = c->op == Op::LeU && ((isComp(b, x) && a == y) || (isComp(b, y) && a == x));
      ok = onTrue ? ov : no;
    }
    if (!ok)
      continue;
    for (Inst* a : i->args)
      removeUser(a, i);
    i->args.clear();
    i->op = Op::UAddSat;
    i->imm = w;
    addArg(i, x);
    addArg(i, y);
    changed = true;
    return true;
  }
  return false;
}

// integer abs, smin, smax, umin, umax from select idioms
RIVR_NOINLINE bool Opt::foldAbsMinMax(Inst* i) {
  if (expanded || i->ty != IT_W)
    return false;
  Inst *c = i->args[0], *t = i->args[1], *e = i->args[2];
  if (!isCmp(c->op) || c->imm)
    return false;
  Inst *a = c->args[0], *b = c->args[1];
  auto toUn = [&](Op op, Inst* x) {
    for (Inst* o : i->args)
      removeUser(o, i);
    i->args.clear();
    i->op = op;
    i->imm = 0;
    addArg(i, x);
    changed = true;
    return true;
  };
  auto toBin = [&](Op op, Inst* x, Inst* y) {
    for (Inst* o : i->args)
      removeUser(o, i);
    i->args.clear();
    i->op = op;
    i->imm = 0;
    addArg(i, x);
    addArg(i, y);
    changed = true;
    return true;
  };
  auto isNegOf = [](Inst* n, Inst* x) {
    return (n->op == Op::Neg && n->args[0] == x) || (n->op == Op::Sub && isK(n->args[0], 0) && n->args[1] == x);
  };
  // abs(x): (x < 0 ? -x : x), (x <= 0 ? -x : x), (0 <= x ? x : -x), (0 < x ? x : -x)
  if (c->op == Op::LtS || c->op == Op::LeS) {
    if (isK(b, 0) && e == a && isNegOf(t, a))
      return toUn(Op::Abs, a);
    if (isK(a, 0) && t == b && isNegOf(e, b))
      return toUn(Op::Abs, b);
  }
  if (c->op == Op::Eq || c->op == Op::Ne)
    return false;
  bool sg = c->op == Op::LtS || c->op == Op::LeS;
  if (t == a && e == b)
    return toBin(sg ? Op::SMin : Op::UMin, a, b);
  if (t == b && e == a)
    return toBin(sg ? Op::SMax : Op::UMax, a, b);
  // off-by-one constant boundary: (x < k ? x : k - 1) -> min(x, k - 1), etc.
  u32 W = M.wordBits;
  i64 wmin = W >= 64 ? INT64_MIN : -(1ll << (W - 1));
  i64 wmax = W >= 64 ? INT64_MAX : (1ll << (W - 1)) - 1;
  u64 wmask = W >= 64 ? ~0ull : (1ull << W) - 1;
  auto canDec = [&](i64 k) { return sg ? k > wmin : ((u64)k & wmask) > 0; };
  auto canInc = [&](i64 k) { return sg ? k < wmax : ((u64)k & wmask) < wmask; };
  if ((c->op == Op::LtS || c->op == Op::LtU) && isC(b) && canDec(b->imm) && t == a && isK(e, canonW(b->imm - 1, W)))
    return toBin(sg ? Op::SMin : Op::UMin, a, e);
  if ((c->op == Op::LeS || c->op == Op::LeU) && isC(a) && canDec(a->imm) && e == b && isK(t, canonW(a->imm - 1, W)))
    return toBin(sg ? Op::SMin : Op::UMin, b, t);
  if ((c->op == Op::LtS || c->op == Op::LtU) && isC(a) && canInc(a->imm) && t == b && isK(e, canonW(a->imm + 1, W)))
    return toBin(sg ? Op::SMax : Op::UMax, b, e);
  if ((c->op == Op::LeS || c->op == Op::LeU) && isC(b) && canInc(b->imm) && e == a && isK(t, canonW(b->imm + 1, W)))
    return toBin(sg ? Op::SMax : Op::UMax, a, t);
  return false;
}

// Writing bit k of x with its old value XOR a boolean toggles just that bit.
bool Opt::foldBitToggle(Inst* i) {
  Inst* c = i->args[0];
  if (i->ty != IT_W || (c->op != Op::Ne && c->op != Op::Eq && c->op != Op::Xor))
    return false;
  Inst *set = i->args[c->op == Op::Eq ? 2 : 1], *clear = i->args[c->op == Op::Eq ? 1 : 2];
  if (set->op != Op::Or || clear->op != Op::And)
    return false;
  auto other = [](Inst* op, Inst* x) {
    return op->args[0] == x ? op->args[1] : op->args[1] == x ? op->args[0]
                                                             : nullptr;
  };
  for (u32 j = 0; j < 2; j++) {
    Inst *bit = c->args[j], *toggle = c->args[1 - j];
    if (bit->op != Op::And || bit->ty != IT_W || !isK(bit->args[1], 1))
      continue;
    Inst* shift = bit->args[0];
    if (shift->op != Op::ShrL && shift->op != Op::ShrA)
      continue;
    Inst *x = shift->args[0], *k = shift->args[1], *mask = other(set, x), *inv = other(clear, x);
    if (!mask || mask->op != Op::Shl || !isK(mask->args[0], 1) || mask->args[1] != k || !inv)
      continue;
    // A narrow complement suffices when it covers every possible set bit of x.
    Inst* ones = inv->op == Op::Xor ? other(inv, mask) : nullptr;
    if (!(inv->op == Op::Not && inv->args[0] == mask) &&
        !(ones && isC(ones) && !(bounds(x).uMask() & ~(u64)ones->imm)))
      continue;
    if (!bounds(toggle).isBool())
      continue;
    u32 pos = indexOf(i->bb, i);
    Inst* delta = op2(Op::Shl, toggle, k, i->bb, pos, i->loc);
    replace(i, op2(Op::Xor, x, delta, i->bb, pos, i->loc));
    return true;
  }
  return false;
}

// Under each arm, a select of the same condition is known. Look through
// single-use shifts so the two paths can shift independently by constants.
static Inst* selectPred(Inst* c, u32& k) {
  if ((c->op == Op::Eq || c->op == Op::Ne) && !c->imm && Opt::isK(c->args[1], 0)) {
    if (c->op == Op::Eq)
      k = 3 - k;
    return c->args[0];
  }
  return c;
}

RIVR_NOINLINE static Inst* selectArm(Inst* c, u32 which, Inst* v) {
  u32 j = which;
  return v->op == Op::Select && selectPred(v->args[0], j) == c ? v->args[j] : v;
}

bool Opt::foldSelectArms(Inst* i) {
  for (u32 k = 1; k < i->args.n; k++) {
    u32 which = k;
    Inst* c = selectPred(i->args[0], which);
    Inst* v = i->args[k];
    if (Inst* known = selectArm(c, which, v); known != v) {
      setArg(i, k, known);
      changed = true;
      return true;
    }
    if ((v->op != Op::Shl && v->op != Op::ShrL && v->op != Op::ShrA) || v->bb != i->bb || irRealUsers(v) != 1)
      continue;
    Inst *x = selectArm(c, which, v->args[0]), *n = v->args[1], *count = selectArm(c, which, n);
    if (x == v->args[0] && x->bb == i->bb && (x->op == Op::And || x->op == Op::Or || x->op == Op::Xor) && irRealUsers(x) == 1) {
      Inst *a = selectArm(c, which, x->args[0]), *b = selectArm(c, which, x->args[1]);
      if (a != x->args[0] || b != x->args[1])
        x = insertAt(i->bb, indexOf(i->bb, i), x->op, x->ty, x->loc, a, b);
    }
    if (n->op == Op::Neg) {
      Inst* a = selectArm(c, which, n->args[0]);
      i64 r;
      if (a != n->args[0] && isC(a) && foldUnary(n->op, n->ty, a->ty, a->imm, n->imm, n->sign, M.wordBits, r))
        count = constBefore(i, r, n->ty);
    }
    if (x != v->args[0] || count != n) {
      Inst* shift = insertAt(i->bb, indexOf(i->bb, i), v->op, v->ty, v->loc, x, count);
      shift->imm = v->imm;
      setArg(i, k, shift);
      changed = true;
      return true;
    }
  }
  return false;
}

bool Opt::simplifyInst(Inst* i) {
  i64 r;
  if (knownBits(i))
    return true;
  // Evaluate both constant arms, retaining the predicate when the results differ.
  if (i->ty == IT_W && isCmp(i->op)) {
    bool left = isC(i->args[0]);
    Inst *k = i->args[left ? 0 : 1], *s = i->args[left ? 1 : 0];
    if (isC(k) && s->op == Op::Select && isC(s->args[1]) && isC(s->args[2])) {
      auto compare = [&](i64 x, i64& result) {
        return foldBinary(i->op, s->ty, left ? k->imm : x, left ? x : k->imm, M.wordBits, result, (u32)i->imm);
      };
      i64 t, fval;
      if (compare(s->args[1]->imm, t) && compare(s->args[2]->imm, fval)) {
        Inst* c = s->args[0];
        if (t == fval)
          toConst(i, t, IT_W);
        else if (c->ty != IT_W)
          return false;
        else if (t && bounds(c).isBool())
          replace(i, c);
        else {
          bool invertBool = !t && bounds(c).isBool();
          i->op = invertBool ? Op::Xor : t ? Op::Ne
                                           : Op::Eq;
          i->imm = 0;
          i->ptr = false;
          setArg(i, 0, c);
          setArg(i, 1, constBefore(i, invertBool, IT_W));
          changed = true;
        }
        return true;
      }
    }
  }
  // a select on a constant, or of one value, is that value
  if (i->op == Op::Select) {
    Inst* c = i->args[0];
    if (isC(c)) {
      replace(i, i->args[c->imm ? 1 : 2]);
      return true;
    }
    if (i->args[1] == i->args[2]) {
      replace(i, i->args[1]);
      return true;
    }
    if (c->op == Op::Xor && isK(c->args[1], 1) && bounds(c->args[0]).isBool()) {
      Inst *a1 = i->args[1], *a2 = i->args[2];
      setArg(i, 0, c->args[0]);
      setArg(i, 1, a2);
      setArg(i, 2, a1);
      changed = true;
      return true;
    }
    if (i->ty == IT_W && foldSelectArms(i))
      return true;
    // of 1 and 0 on a 0 or 1 condition: the condition, or its inverse
    if (i->ty == IT_W && c->ty == IT_W && bounds(c).isBool()) {
      if (isK(i->args[1], 1) && isK(i->args[2], 0)) {
        replace(i, c);
        return true;
      }
      if (isK(i->args[1], 0) && isK(i->args[2], 1) && (isCmp(c->op) || isFCmp(c->op)) && irRealUsers(c) == 1 && invert(c)) {
        for (u32 k = c->users.n; k-- > 0;)
          if (c->users[k]->op == Op::DbgValue)
            clearDbg(c->users[k]);
        replace(i, c);
        return true;
      }
    }
    if (foldUAddSat(i))
      return true;
    if (foldAbsMinMax(i))
      return true;
    if (foldBitToggle(i))
      return true;
    // select(c, ext_b(u), ext_b(v)) -> ext_b(select(c, u, v))
    if (i->ty == IT_W) {
      Inst *x = i->args[1], *y = i->args[2];
      auto isExt = [](Inst* e) { return e->op == Op::SExt || e->op == Op::ZExt; };
      Op eop = isExt(x) ? x->op : isExt(y) ? y->op
                                           : Op::Const;
      i64 eb = isExt(x) ? x->imm : isExt(y) ? y->imm
                                            : 0;
      auto fitsExt = [&](Inst* v) {
        return (v->op == eop && v->imm == eb) ||
               (isC(v) && extConst(v->imm, (u32)eb, eop == Op::SExt) == v->imm);
      };
      if (eop != Op::Const && fitsExt(x) && fitsExt(y) &&
          ((isExt(x) && irRealUsers(x) == 1) || (isExt(y) && irRealUsers(y) == 1))) {
        Inst *ux = isExt(x) ? x->args[0] : x, *uy = isExt(y) ? y->args[0] : y;
        if (ux->ty == IT_W && uy->ty == IT_W) {
          u32 pos = 0;
          while (i->bb->insts[pos] != i)
            pos++;
          Inst* s = insertAt(i->bb, pos, Op::Select, IT_W, i->loc, c, ux, uy);
          setArg(i, 0, s);
          removeUser(i->args[1], i);
          removeUser(i->args[2], i);
          i->args.resize(1);
          i->op = eop;
          i->imm = eb;
          changed = true;
          return true;
        }
      }
    }
    return false;
  }
  // ((x >> k) & m) ==/!= 0 -> (x & (m << k)) ==/!= 0 when m << k fits in 31 bits
  auto shiftMaskZero = [&](Inst* a, u32 w) -> bool {
    if (a->ty != IT_W ||
        !((a->op == Op::And && isC(a->args[1])) ||
          (a->op == Op::ZExt && a->imm > 0 && a->imm < (i64)M.wordBits)))
      return false;
    Inst* s = a->args[0];
    if ((s->op != Op::ShrL && s->op != Op::ShrA) || s->ty != IT_W || !isC(s->args[1]))
      return false;
    u32 W = M.wordBits;
    u64 wmask = w >= 64 ? ~0ull : (1ull << w) - 1;
    u64 m = a->op == Op::And ? ((u64)a->args[1]->imm & wmask) : (((1ull << a->imm) - 1) & wmask);
    u64 k = (u64)s->args[1]->imm;
    for (Inst* u : a->users)
      if (u != i && !u->dead && u->op != Op::DbgValue && u->bb == i->bb)
        return false;
    if (!m || !k || k >= W || (m >> (W - k)) != 0)
      return false;
    u64 sm = m << k;
    if (sm > 0x7fffffff)
      return false;
    Inst* na = insertAt(i->bb, indexOf(i->bb, i), Op::And, IT_W, i->loc, s->args[0]);
    addArg(na, constBefore(na, (i64)sm, IT_W));
    setArg(i, 0, na);
    changed = true;
    return true;
  };
  if (i->op == Op::CondBr)
    return shiftMaskZero(i->args[0], M.wordBits) || foldRemZero(i);
  if (i->op == Op::Load)
    return foldLoad(i);
  // a call of a known function is direct (the types match, so the convention)
  if (i->op == Op::CallInd) {
    if (i->args[0]->op == Op::Func) {
      Inst* t = i->args[0];
      i->op = Op::Call;
      i->imm = t->imm;
      removeUser(t, i);
      i->args.erase(0);
      changed = true;
      return true;
    }
    if (devirtCall(i))
      return true;
  }
  // lane masks are no scalar truth values
  if (isVecTy(i->ty) && (isCmp(i->op) || isFCmp(i->op)))
    return false;
  if (binary(i->op)) {
    Inst *a = i->args[0], *b = i->args[1];
    u8 rty = isCmp(i->op) || isFCmp(i->op) ? (u8)IT_W : i->ty;
    Simplified s;
    if (simplifyBinary(i->op, a, b, M.wordBits, s, (u32)i->imm)) {
      if (s.value)
        replace(i, s.value);
      else
        toConst(i, s.k, rty);
      return true;
    }
    // constants of commutative operations on the right, where the rules look
    if (commutative(i->op) && isC(a) && !isC(b)) {
      std::swap(i->args[0], i->args[1]);
      irEpoch++;
      changed = true;
      return true;
    }
    Inst* x;
    if (reassociate(i->op, a, b, M.wordBits, x, r)) {
      setArg(i, 0, x);
      setArg(i, 1, constBefore(i, r, IT_W));
      changed = true;
      return true;
    }
    // exact IEEE-754 float identities: x / (±2^k) -> x * (±2^-k), FAdd/FSub/FMul with FNeg
    if (i->op == Op::FDiv && isC(b) && (i->ty == IT_F16 || i->ty == IT_F32 || i->ty == IT_F64)) {
      u32 mb = i->ty == IT_F16 ? 10 : i->ty == IT_F32 ? 23
                                                      : 52;
      u32 eb = i->ty == IT_F16 ? 5 : i->ty == IT_F32 ? 8
                                                     : 11;
      u64 maxE = (1ull << eb) - 2;
      u64 bits = i->ty == IT_F16 ? (u64)b->imm & 0xffff : i->ty == IT_F32 ? (u64)b->imm & 0xffffffff
                                                                          : (u64)b->imm;
      u64 mant = bits & ((1ull << mb) - 1);
      u64 exp = (bits >> mb) & ((1ull << eb) - 1);
      if (!mant && exp >= 1 && exp <= maxE - 1) {
        u64 sign = bits & (1ull << (mb + eb));
        i64 inv = (i64)(sign | ((maxE - exp) << mb));
        i->op = Op::FMul;
        setArg(i, 1, constBefore(i, inv, i->ty));
        changed = true;
        return true;
      }
    }
    if (i->op == Op::FAdd && (b->op == Op::FNeg || a->op == Op::FNeg)) {
      Inst *x = b->op == Op::FNeg ? a : b, *y = (b->op == Op::FNeg ? b : a)->args[0];
      i->op = Op::FSub;
      setArg(i, 0, x);
      setArg(i, 1, y);
      changed = true;
      return true;
    }
    if (i->op == Op::FSub && b->op == Op::FNeg) {
      i->op = Op::FAdd;
      setArg(i, 1, b->args[0]);
      changed = true;
      return true;
    }
    if (i->op == Op::FMul && a->op == Op::FNeg && b->op == Op::FNeg) {
      setArg(i, 0, a->args[0]);
      setArg(i, 1, b->args[0]);
      changed = true;
      return true;
    }
    // Xor(VUnpack.u(x), VSplat(2^(8*size)-1)) -> VUnpack.u(Not(x))
    if (i->op == Op::Xor && isVecTy(i->ty) && !isVecFloat(i->ty)) {
      for (u32 k = 0; k < 2; k++) {
        Inst *u = i->args[k], *sp = i->args[1 - k];
        if (u->op == Op::VUnpack && !u->sign && u->size && u->size == laneBytes(u->args[0]->ty) &&
            sp->op == Op::VSplat && isC(sp->args[0]) && (M.vec.caps[u->args[0]->ty - IT_V8] & VC_LOGIC)) {
          u64 mask = (1ull << (8 * u->size)) - 1;
          if ((u64)sp->args[0]->imm == mask) {
            Inst* nx = insertAt(i->bb, indexOf(i->bb, i), Op::Not, u->args[0]->ty, i->loc, u->args[0]);
            i->op = Op::VUnpack;
            i->imm = u->imm;
            i->size = u->size;
            i->sign = false;
            setArg(i, 0, nx);
            removeUser(i->args[1], i);
            i->args.pop();
            changed = true;
            return true;
          }
        }
      }
    }
    if (!isFloatTy(a->ty) && !isWideTy(i->ty)) {
      // (x - y) <s 0 -> x <s y (and <=s, and 0 <s/<=s (x - y)) when x - y cannot overflow
      if ((i->op == Op::LtS || i->op == Op::LeS) && a->ty == IT_W) {
        u32 w = i->imm ? (u32)i->imm : M.wordBits;
        bool rev = isK(a, 0) && b->op == Op::Sub;
        Inst* d = rev ? b : isK(b, 0) && a->op == Op::Sub ? a
                                                          : nullptr;
        if (d && irRealUsers(d) == 1 && signWidth(d->args[0]) < w && signWidth(d->args[1]) < w) {
          Inst *x = d->args[rev], *y = d->args[!rev];
          setArg(i, 0, x);
          setArg(i, 1, y);
          changed = true;
          return true;
        }
      }
      // a - (x + c) -> (a - x) + -c when a - x is already computed before i in the block
      if (i->op == Op::Sub && i->ty == IT_W && b->op == Op::Add && b->ty == IT_W && isC(b->args[1])) {
        Inst* x = b->args[0];
        for (Inst* u : a->users)
          if (u != i && !u->dead && u->op == Op::Sub && u->ty == IT_W && u->args[0] == a && u->args[1] == x &&
              u->bb == i->bb) {
            bool before = false;
            for (Inst* q : i->bb->insts) {
              if (q == u) {
                before = true;
                break;
              }
              if (q == i)
                break;
            }
            if (before) {
              setArg(i, 0, u);
              setArg(i, 1, constBefore(i, canonW((i64)(0 - (u64)b->args[1]->imm), M.wordBits), IT_W));
              i->op = Op::Add;
              changed = true;
              return true;
            }
          }
      }
      // (-x) & 2^k -> x << k (or x when k == 0) for 1-bit x
      if (i->op == Op::And && i->ty == IT_W && isC(b) && a->op == Op::Neg && a->ty == IT_W && bounds(a->args[0]).isBool()) {
        u64 wmask = M.wordBits >= 64 ? ~0ull : (1ull << M.wordBits) - 1;
        u64 u = (u64)b->imm & wmask;
        if (u && isPow2(u)) {
          if (u == 1) {
            replace(i, a->args[0]);
            return true;
          }
          i->op = Op::Shl;
          setArg(i, 0, a->args[0]);
          setArg(i, 1, constBefore(i, log2u(u), IT_W));
          changed = true;
          return true;
        }
      }
      // (2^k - 1) - x -> x ^ (2^k - 1) when x fits in k bits (no borrow)
      if (i->op == Op::Sub && i->ty == IT_W && isC(a) && a->imm > 0) {
        u64 wmask = M.wordBits >= 64 ? ~0ull : (1ull << M.wordBits) - 1;
        u64 c = (u64)a->imm & wmask;
        if ((c & (c + 1)) == 0 && (bounds(b).uMask() & ~c) == 0) {
          i->op = Op::Xor;
          setArg(i, 0, b);
          setArg(i, 1, a);
          changed = true;
          return true;
        }
      }
      // (x + y) - y -> x, (y + x) - y -> x
      if (i->op == Op::Sub && i->ty == IT_W && a->op == Op::Add && a->ty == IT_W) {
        if (a->args[1] == b) {
          replace(i, a->args[0]);
          return true;
        }
        if (a->args[0] == b) {
          replace(i, a->args[1]);
          return true;
        }
      }
      // (x - y) + y -> x, x + (-y) -> x - y
      if (i->op == Op::Add && i->ty == IT_W) {
        if (a->op == Op::Sub && a->ty == IT_W && a->args[1] == b) {
          replace(i, a->args[0]);
          return true;
        }
        if (b->op == Op::Sub && b->ty == IT_W && b->args[1] == a) {
          replace(i, b->args[0]);
          return true;
        }
        if (b->op == Op::Neg && b->ty == IT_W) {
          i->op = Op::Sub;
          setArg(i, 1, b->args[0]);
          changed = true;
          return true;
        }
        if (a->op == Op::Neg && a->ty == IT_W) {
          i->op = Op::Sub;
          setArg(i, 0, b);
          setArg(i, 1, a->args[0]);
          changed = true;
          return true;
        }
      }
      // x * -1 -> -x
      if (i->op == Op::Mul && i->ty == IT_W && isK(b, -1)) {
        removeUser(b, i);
        i->args.pop();
        i->op = Op::Neg;
        changed = true;
        return true;
      }
      // (x << c1) << c2 -> x << (c1 + c2), likewise >>u and >>s
      if (i->ty == IT_W && (i->op == Op::Shl || i->op == Op::ShrL || i->op == Op::ShrA) && isC(b) && a->op == i->op &&
          a->ty == IT_W && isC(a->args[1]) && (u64)a->args[1]->imm < M.wordBits && (u64)b->imm < M.wordBits &&
          (u64)a->args[1]->imm + (u64)b->imm < M.wordBits) {
        setArg(i, 0, a->args[0]);
        setArg(i, 1, constBefore(i, a->args[1]->imm + b->imm, IT_W));
        changed = true;
        return true;
      }
      // Cancel an exact right shift against a left shift, leaving the address scale.
      if (i->op == Op::Shl && i->ty == IT_W && isC(b) && (u64)b->imm < M.wordBits && a->op == Op::ShrL &&
          a->ty == IT_W && isC(a->args[1]) && (u64)a->args[1]->imm <= (u64)b->imm && irRealUsers(a) == 1) {
        u32 n = (u32)a->args[1]->imm;
        if (n && (knownZeroBits(a->args[0], M.wordBits) & lowMask(n)) == lowMask(n)) {
          setArg(i, 0, a->args[0]);
          setArg(i, 1, constBefore(i, b->imm - n, IT_W));
          changed = true;
          return true;
        }
      }
      // (x << c) >>u c -> ZExt/And, (x << c) >>s c -> SExt
      if (i->ty == IT_W && (i->op == Op::ShrL || i->op == Op::ShrA) && isC(b) && a->op == Op::Shl && a->ty == IT_W &&
          isC(a->args[1]) && a->args[1]->imm == b->imm && (u64)b->imm > 0 && (u64)b->imm < M.wordBits &&
          irRealUsers(a) == 1) {
        u32 rem = M.wordBits - (u32)b->imm;
        if (rem == 8 || rem == 16 || rem == 32) {
          removeUser(b, i);
          i->args.pop();
          setArg(i, 0, a->args[0]);
          i->op = i->op == Op::ShrL ? Op::ZExt : Op::SExt;
          i->imm = rem;
          changed = true;
          return true;
        }
        if (i->op == Op::ShrL) {
          i->op = Op::And;
          setArg(i, 0, a->args[0]);
          setArg(i, 1, constBefore(i, canonW((i64)((1ull << rem) - 1), M.wordBits), IT_W));
          changed = true;
          return true;
        }
      }
      // x - ((x >> k) << k) -> x & ((1 << k) - 1)
      if (i->op == Op::Sub && i->ty == IT_W && b->op == Op::Shl && b->ty == IT_W && isC(b->args[1])) {
        Inst* s = b->args[0];
        u64 k = (u64)b->args[1]->imm;
        if (k > 0 && k < M.wordBits && (s->op == Op::ShrA || s->op == Op::ShrL) && s->ty == IT_W &&
            s->args[0] == a && isC(s->args[1]) && (u64)s->args[1]->imm == k) {
          i->op = Op::And;
          setArg(i, 1, constBefore(i, canonW((i64)((1ull << k) - 1), M.wordBits), IT_W));
          changed = true;
          return true;
        }
      }
      // 0 - x becomes neg x
      if (i->op == Op::Sub && i->ty == IT_W && isK(a, 0)) {
        removeUser(a, i);
        i->args[0] = b;
        i->args.pop();
        i->op = Op::Neg;
        changed = true;
        return true;
      }
      // x - c becomes x + -c, so equal sums meet in CSE
      if (i->op == Op::Sub && isC(b)) {
        setArg(i, 1, constBefore(i, canonW((i64)(0 - (u64)b->imm), M.wordBits), b->ty));
        i->op = Op::Add;
        changed = true;
        return true;
      }
      // strength reduction of a multiplication by a power of two
      if (i->op == Op::Mul && isC(b) && b->imm > 1 && isPow2((u64)b->imm)) {
        setArg(i, 1, constBefore(i, log2u((u64)b->imm), IT_W));
        i->op = Op::Shl;
        changed = true;
        return true;
      }
      // (x ^ c) >>u k -> (x >>u k) ^ (c >>u k) when xor has one user: smaller
      // constant and exposes (x >>u k) for CSE
      if (i->op == Op::ShrL && i->ty == IT_W && isC(b) && a->op == Op::Xor && a->ty == IT_W && isC(a->args[1]) &&
          irRealUsers(a) == 1 && b->imm > 0 && b->imm < (i64)M.wordBits) {
        u32 W = M.wordBits, sh = (u32)b->imm;
        u64 wmask = W >= 64 ? ~0ull : (1ull << W) - 1;
        Inst* s = insertAt(i->bb, indexOf(i->bb, i), Op::ShrL, IT_W, i->loc, a->args[0], b);
        i->op = Op::Xor;
        setArg(i, 0, s);
        setArg(i, 1, constBefore(i, canonW((i64)(((u64)a->args[1]->imm & wmask) >> sh), W), IT_W));
        changed = true;
        return true;
      }
      // (x << c1) | (x >>u c2) -> rotl_w(x, c1) for w = 32 or 64 (c1 + c2 == w)
      if (!expanded && i->op == Op::Or && i->ty == IT_W) {
        auto strip32 = [](Inst* v) {
          if (v->op == Op::ZExt && v->imm == 32)
            return v->args[0];
          if (v->op == Op::And && isC(v->args[1]) && (u64)v->args[1]->imm == 0xffffffffull)
            return v->args[0];
          return v;
        };
        auto onlyLow32 = [&](Inst* v) {
          if (v->lowBits && v->lowBits <= 32)
            return true;
          bool any = false;
          for (Inst* u : v->users) {
            if (u->dead || u->op == Op::DbgValue)
              continue;
            any = true;
            for (u32 k = 0; k < u->args.n; k++)
              if (u->args[k] == v && needs(u, k, M.wordBits) > 32)
                return false;
          }
          return any;
        };
        for (u32 side = 0; side < 2; side++) {
          Inst *l = side ? b : a, *r = side ? a : b;
          bool maskedL = false;
          if (M.wordBits == 64 &&
              ((l->op == Op::ZExt && l->imm == 32) ||
               (l->op == Op::And && isC(l->args[1]) && (u64)l->args[1]->imm == 0xffffffffull))) {
            l = l->args[0];
            maskedL = true;
          }
          if (l->op != Op::Shl || l->ty != IT_W || !isC(l->args[1]) ||
              r->op != Op::ShrL || r->ty != IT_W || !isC(r->args[1]))
            continue;
          i64 c1 = l->args[1]->imm, c2 = r->args[1]->imm;
          if (c1 <= 0 || c2 <= 0)
            continue;
          u64 w = (u64)c1 + (u64)c2;
          if (w == 64 && M.wordBits == 64 && !maskedL && l->args[0] == r->args[0]) {
            i->op = Op::RotL;
            i->imm = 64;
            setArg(i, 0, l->args[0]);
            setArg(i, 1, l->args[1]);
            changed = true;
            return true;
          }
          if (w == 32 && (M.wordBits == 32 || width(r->args[0]) <= 32) &&
              strip32(l->args[0]) == strip32(r->args[0]) &&
              (M.wordBits == 32 || maskedL || onlyLow32(i))) {
            i->op = Op::RotL;
            i->imm = 32;
            setArg(i, 0, strip32(l->args[0]));
            setArg(i, 1, l->args[1]);
            changed = true;
            return true;
          }
        }
      }
      // (y ^ c1) | c2 -> y ^ (c1 | c2) when bits of c2 are known zero in y and c1
      if (i->op == Op::Or && i->ty == IT_W && isC(b) && a->op == Op::Xor && a->ty == IT_W && isC(a->args[1])) {
        Inst* y = a->args[0];
        u32 W = M.wordBits, wy = width(y);
        u64 wmask = W >= 64 ? ~0ull : (1ull << W) - 1;
        u64 c1 = (u64)a->args[1]->imm & wmask, c2 = (u64)b->imm & wmask;
        u64 low = wy >= 64 ? ~0ull : (1ull << wy) - 1;
        if (wy < W && (c2 & low) == 0 && (c1 & c2) == 0) {
          i->op = Op::Xor;
          setArg(i, 0, y);
          setArg(i, 1, constBefore(i, canonW((i64)(c1 | c2), W), IT_W));
          changed = true;
          return true;
        }
      }
      // (x - 1) ^ -1 -> -x
      if (i->op == Op::Xor && i->ty == IT_W && isK(b, -1) &&
          ((a->op == Op::Add && a->ty == IT_W && isK(a->args[1], -1)) ||
           (a->op == Op::Sub && a->ty == IT_W && isK(a->args[1], 1)))) {
        removeUser(b, i);
        i->args.pop();
        i->op = Op::Neg;
        setArg(i, 0, a->args[0]);
        changed = true;
        return true;
      }
      // !cmp: invert a compare with no other users
      if (((i->op == Op::Xor && isK(b, 1)) || (i->op == Op::Eq && isK(b, 0)) || (i->op == Op::Ne && isK(b, 1))) &&
          (isCmp(a->op) || isFCmp(a->op)) && irRealUsers(a) == 1 && invert(a)) {
        for (u32 k = a->users.n; k-- > 0;)
          if (a->users[k]->op == Op::DbgValue)
            clearDbg(a->users[k]);
        replace(i, a);
        return true;
      }
      if ((i->op == Op::Eq || i->op == Op::Ne) && i->ty == IT_W && isK(b, 0) &&
          shiftMaskZero(a, i->imm ? (u32)i->imm : M.wordBits))
        return true;
      // unsigned zero/one boundary compares
      if (i->ty == IT_W && (i->op == Op::LtU || i->op == Op::LeU)) {
        if (i->op == Op::LtU && isK(b, 0)) {
          toConst(i, 0, IT_W);
          return true;
        }
        if (i->op == Op::LeU && isK(a, 0)) {
          toConst(i, 1, IT_W);
          return true;
        }
        if ((i->op == Op::LeU && isK(b, 0)) || (i->op == Op::LtU && isK(b, 1))) {
          i->op = Op::Eq;
          if (!isK(b, 0))
            setArg(i, 1, constBefore(i, 0, IT_W));
          changed = true;
          return true;
        }
        if ((i->op == Op::LtU && isK(a, 0)) || (i->op == Op::LeU && isK(a, 1))) {
          Inst* z = isK(a, 0) ? a : constBefore(i, 0, IT_W);
          i->op = Op::Ne;
          setArg(i, 0, b);
          setArg(i, 1, z);
          changed = true;
          return true;
        }
      }
      // compare two addresses of the same stack slot or global within its bounds
      if ((i->op == Op::LtU || i->op == Op::LeU || i->op == Op::Eq || i->op == Op::Ne) && a->ty == IT_W &&
          (!i->imm || (u32)i->imm == M.wordBits)) {
        i64 o0, o1;
        Inst *b0 = addrBase(a, o0), *b1 = addrBase(b, o1);
        if (b0->op == b1->op && b0->imm == b1->imm && (b0->op == Op::Slot || b0->op == Op::Global)) {
          u64 sz = b0->op == Op::Slot ? (u64)f->slots[(u32)b0->imm].size : M.globals[(u32)b0->imm].size;
          if (o0 >= 0 && o1 >= 0 && (u64)o0 <= sz && (u64)o1 <= sz) {
            bool res = i->op == Op::LtU ? o0 < o1 : i->op == Op::LeU ? o0 <= o1
                                                : i->op == Op::Eq    ? o0 == o1
                                                                     : o0 != o1;
            toConst(i, res ? 1 : 0, IT_W);
            return true;
          }
        }
      }
      // min(x + y, 2^w - 1) -> uaddsat_w(x, y) when x, y fit in w bits
      if (!expanded && i->ty == IT_W && (i->op == Op::UMin || i->op == Op::SMin) && isC(b) && a->op == Op::Add && a->ty == IT_W) {
        u32 W = M.wordBits;
        u64 wmask = W >= 64 ? ~0ull : (1ull << W) - 1, u = (u64)b->imm & wmask;
        for (u32 w : {8u, 16u, 32u}) {
          if (w >= W || u != (1ull << w) - 1)
            continue;
          Inst *x = a->args[0], *y = a->args[1];
          if (width(x) <= w && width(y) <= w) {
            setArg(i, 0, x);
            setArg(i, 1, y);
            i->op = Op::UAddSat;
            i->imm = w;
            changed = true;
            return true;
          }
        }
      }
    }
    return false;
  }
  if (i->op == Op::Crc32 && isC(i->args[0]) && isC(i->args[1])) {
    toConst(i, canonTy((i64)foldCrc32((u32)i->args[0]->imm, (u64)i->args[1]->imm, i->size, i->aux != 0), i->ty, M.wordBits),
            i->ty);
    return true;
  }
  // the integer of two words (FT_FCVT64)
  if (i->op == Op::IToF && i->args.n == 2) {
    Inst *lo = i->args[0], *hi = i->args[1];
    u32 w = M.wordBits;
    if (!isC(lo) || !isC(hi) ||
        !foldUnary(Op::IToF, i->ty, IT_I64, (i64)(((u64)lo->imm & (~0ull >> (64 - w))) | (u64)hi->imm << w), 0,
                   i->sign, w, r))
      return false;
    toConst(i, r, i->ty);
    return true;
  }
  if (unary(i->op)) {
    Inst* a = i->args[0];
    if (isC(a) && foldUnary(i->op, i->ty, a->ty, a->imm, i->imm, i->sign, M.wordBits, r)) {
      toConst(i, r, i->ty);
      return true;
    }
    if ((i->op == Op::Neg || i->op == Op::Not || i->op == Op::FNeg) && a->op == i->op) {
      replace(i, a->args[0]);
      return true;
    }
    if (i->op == Op::FAbs) {
      if (a->op == Op::FAbs) {
        replace(i, a);
        return true;
      }
      if (a->op == Op::FNeg) {
        setArg(i, 0, a->args[0]);
        changed = true;
        return true;
      }
    }
    if (i->op == Op::Bitcast && a->op == Op::Bitcast && i->ty == a->args[0]->ty &&
        (isFloatTy(i->ty) ||
         (a->ty == IT_F64 && (i->ty == IT_I64 || M.wordBits == 64)) ||
         (a->ty == IT_F32 && i->ty == IT_W && M.wordBits == 32) ||
         width(a->args[0]) <= (a->ty == IT_F16 ? 16u : a->ty == IT_F32 ? 32u
                                                                       : 64u))) {
      replace(i, a->args[0]);
      return true;
    }
    // ~(x - 1) -> -x
    if (i->op == Op::Not && i->ty == IT_W &&
        ((a->op == Op::Add && a->ty == IT_W && isK(a->args[1], -1)) ||
         (a->op == Op::Sub && a->ty == IT_W && isK(a->args[1], 1)))) {
      i->op = Op::Neg;
      setArg(i, 0, a->args[0]);
      changed = true;
      return true;
    }
    if (i->op == Op::Abs && i->ty == IT_W) {
      if (a->op == Op::Abs || bounds(a).nonNeg(M.wordBits)) {
        replace(i, a);
        return true;
      }
      if (a->op == Op::Neg && a->ty == IT_W) {
        setArg(i, 0, a->args[0]);
        changed = true;
        return true;
      }
    }
    // an extension of a value already extended at most as wide
    if ((i->op == Op::SExt || i->op == Op::ZExt) && a->op == i->op && a->imm <= i->imm) {
      replace(i, a);
      return true;
    }
    if (loadExtends(i)) {
      replace(i, a);
      return true;
    }
    return false;
  }
  if (i->op == Op::Phi) {
    Inst* same = nullptr;
    bool copies = false, allSame = true;
    for (Inst* a : i->args) {
      if (a == i || a == same)
        continue;
      if (same && !(isC(a) && isC(same) && a->ty == same->ty && a->imm == same->imm)) {
        allSame = false;
        break;
      }
      copies |= same != nullptr;
      same = a;
    }
    // equal constants of several blocks: one in the phi's block
    if (allSame && same) {
      if (copies) {
        u32 k = 0;
        while (i->bb->insts[k]->op == Op::Phi)
          k++;
        same = constBefore(i->bb->insts[k], same->imm, same->ty);
      }
      replace(i, same);
      return true;
    }
    // A branch can fix its condition's value on the edge into this phi.
    if (i->ty == IT_W) {
      bool folded = false;
      for (u32 k = 0; k < i->args.n; k++) {
        i64 v;
        bool exact;
        if (!isC(i->args[k]) && edgeValue(i->bb, k, i, v, exact, 0) && exact) {
          setArg(i, k, kBefore(i->bb->preds[k], v));
          folded = true;
        }
      }
      if (folded) {
        changed = true;
        return true;
      }
    }
    if (isVecTy(i->ty) && i->args.n >= 2) {
      bool allNot = true;
      for (Inst* a : i->args)
        allNot &= a->op == Op::Not && a->bb != i->bb && a->args[0]->ty == i->ty;
      if (allNot) {
        Inst* np = insertAt(i->bb, 0, Op::Phi, i->ty, i->loc);
        for (Inst* a : i->args)
          addArg(np, a->args[0]);
        u32 k = 0;
        while (i->bb->insts[k]->op == Op::Phi)
          k++;
        Inst* nn = insertAt(i->bb, k, Op::Not, i->ty, i->loc, np);
        replace(i, nn);
        return true;
      }
    }
    // Phi(Add(inv, x1), Add(inv, x2), ...) -> Add(inv, p) when p = Phi(x1, x2, ...) exists in i->bb
    if (i->ty == IT_W && i->args.n >= 2 && i->args[0]->op == Op::Add && i->args[0]->ty == IT_W) {
      for (u32 side = 0; side < 2; side++) {
        Inst* inv = i->args[0]->args[side];
        if (inv->bb == i->bb)
          continue;
        bool ok = true;
        for (Inst* a : i->args)
          if (a->op != Op::Add || a->ty != IT_W || (a->args[0] != inv && a->args[1] != inv)) {
            ok = false;
            break;
          }
        if (!ok)
          continue;
        for (Inst* p : i->bb->insts) {
          if (p->op != Op::Phi)
            break;
          if (p == i || p->dead || p->ty != IT_W || p->args.n != i->args.n)
            continue;
          bool match = true;
          for (u32 j = 0; j < i->args.n; j++) {
            Inst* a = i->args[j];
            Inst* x = a->args[0] == inv ? a->args[1] : a->args[0];
            if (p->args[j] != x) {
              match = false;
              break;
            }
          }
          if (match) {
            u32 k = 0;
            while (i->bb->insts[k]->op == Op::Phi)
              k++;
            Inst* add = insertAt(i->bb, k, Op::Add, IT_W, i->loc, inv, p);
            replace(i, add);
            return true;
          }
        }
      }
    }
  }
  return false;
}

RIVR_NOINLINE static bool simplifiableOp(Op op) {
  switch (op) {
  case Op::Const:
  case Op::Arg:
  case Op::Slot:
  case Op::Global:
  case Op::Func:
  case Op::Br:
  case Op::Ret:
  case Op::Store:
  case Op::DbgValue:
  case Op::SlotEnd:
    return false;
  default: return true;
  }
}

void Opt::simpPush(Inst* x) {
  if (!x || x->dead || !simplifiableOp(x->op))
    return;
  if (x->id >= simpIn.n)
    simpIn.resize(f->nextId);
  if (!simpIn[x->id]) {
    simpIn[x->id] = 1;
    simpWl.push(x);
  }
}

// the known widths stay true while the rules keep every value
void Opt::simplify() {
  if (simpEpoch == irEpoch && simpCfgEpoch == f->cfgEpoch)
    return;
  if (wEpoch != irEpoch)
    wEpoch = 0;
  wKeep = true;
  u32 next0 = f->nextId;
  simpWl.clear();
  simpIn.resize(f->nextId);
  if (simpIn.n)
    memset(simpIn.p, 0, simpIn.n);
  simpActive = true;
  auto notify = [&](Inst* i, u32 id0) {
    if (!i->dead) {
      simpPush(i);
      for (Inst* u : i->users)
        simpPush(u);
      if (f->nextId > id0)
        for (Inst* a : i->args)
          if (a->id >= id0)
            simpPush(a);
    }
  };
  for (Block* b : f->blocks)
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (i->dead || !simplifiableOp(i->op))
        continue;
      u32 id0 = f->nextId;
      if (simplifyInst(i))
        notify(i, id0);
    }
  while (simpWl.n) {
    Inst* i = simpWl.back();
    simpWl.pop();
    simpIn[i->id] = 0;
    if (i->dead || !simplifiableOp(i->op))
      continue;
    u32 id0 = f->nextId;
    if (simplifyInst(i))
      notify(i, id0);
  }
  simpActive = false;
  wKeep = false;
  if (wEpoch && f->nextId == next0)
    wEpoch = irEpoch;
  simpEpoch = irEpoch;
  simpCfgEpoch = f->cfgEpoch;
}

u64 Opt::rankOf(Inst* x) { return isC(x) ? 0 : x->id < rank.n ? rank[x->id]
                                                              : 0; }

Inst* Opt::emit(Op op, Inst* x, Inst* y, Block* b, u32& j, Loc loc) {
  Inst* a = op2(op, x, y, b, j, loc);
  a->ty = x->ty;
  rank.resize(f->nextId);
  rank[a->id] = (rankOf(x) > rankOf(y) ? rankOf(x) : rankOf(y)) + 1;
  return a;
}

RIVR_NOINLINE void Opt::ranks() {
  const Vec<Block*>& po = irRPO(f);
  rank.assign(f->nextId, 0);
  for (u32 n = 0; n < po.n; n++)
    for (Inst* i : po[n]->insts) {
      u64 r = (u64)(n + 1) << 32;
      // phis, loads and effects rank as their block (no expressions); x and ~x alike
      bool expr = i->op != Op::Phi && i->op != Op::Load && isPure(i);
      u32 d = i->op != Op::Not && i->op != Op::Neg;
      for (Inst* a : i->args)
        if (expr && rankOf(a) + d > r)
          r = rankOf(a) + d;
      rank[i->id] = r;
    }
}

// by block id: the header of the outermost natural loop around it, -1 none.
// Loops of different headers are disjoint or nested, so the first header in
// reverse postorder whose loop reaches a block is its outermost one's.
RIVR_NOINLINE void Opt::outerLoops() {
  outerLoop.assign(f->blocks.n, -1);
  Vec<Block*> work;
  for (Block* h : rpo) {
    if (outerLoop[h->id] >= 0)
      continue;
    for (Block* p : h->preds)
      if (order[p->id] >= 0 && dominates(h, p)) {
        outerLoop[h->id] = (i32)h->id;
        if (outerLoop[p->id] < 0) {
          outerLoop[p->id] = (i32)h->id;
          work.push(p);
        }
      }
    while (work.n) {
      Block* x = work.back();
      work.pop();
      for (Block* p : x->preds)
        if (order[p->id] >= 0 && outerLoop[p->id] < 0) {
          outerLoop[p->id] = (i32)h->id;
          work.push(p);
        }
    }
  }
}

// the phis r feeds through operations of the same iteration: a recurrence
// adds them last. Those asked for are read in r's tree or head its block:
// they dominate r, so what leads from r to them stays in the loops around
// r (each operation's block dominates the next one's, up to a latch).
RIVR_NOINLINE void Opt::feeds(Inst* r, Vec<Inst*>& wl) {
  stamp++;
  fedAt.resize(f->nextId);
  seenAt.resize(f->nextId);
  i32 top = outerLoop[r->bb->id];
  if (top < 0)
    return;
  wl.clear();
  wl.push(r);
  while (wl.n) {
    Inst* x = wl.back();
    wl.pop();
    for (Inst* u : x->users)
      if (u->dead || u->id >= fedAt.n || outerLoop[u->bb->id] != top)
        continue;
      else if (u->op == Op::Phi)
        fedAt[u->id] = stamp;
      else if (seenAt[u->id] != stamp) {
        seenAt[u->id] = stamp;
        wl.push(u);
      }
  }
}

// x in y out x in z as x in (y out z) among the leaves of an out tree
RIVR_NOINLINE bool Opt::factor(Op out, Vec<Inst*>& ls, Block* b, u32& j, const Loc& loc) {
  bool any = false;
  for (u32 p = 0; p < ls.n; p++)
    for (u32 q = p + 1; q < ls.n; q++) {
      Inst *x = ls[p], *y = ls[q];
      if (x->op != y->op || x->ty != IT_W || y->ty != IT_W || !distributes(x->op, out) || irRealUsers(x) != 1 || irRealUsers(y) != 1)
        continue;
      for (u32 s = 0; s < 4; s++) {
        Inst* c = x->args[s >> 1];
        if (c != y->args[s & 1])
          continue;
        Inst* t = emit(out, x->args[1 - (s >> 1)], y->args[1 - (s & 1)], b, j, loc);
        ls[p] = emit(x->op, c, t, b, j, loc);
        ls.erase(q);
        q = p;
        any = true;
        break;
      }
    }
  return any;
}

// the new operations [from, to) each right after its operands, not before the tree's first
RIVR_NOINLINE void Opt::place(Block* b, u32 lo, u32 from, u32 to) {
  for (u32 j = from; j < to; j++) {
    Inst* x = b->insts[j];
    u32 at = lo;
    for (u32 p = lo; p < j; p++)
      for (Inst* a : x->args)
        if (b->insts[p] == a)
          at = p + 1;
    if (at < j) {
      memmove(b->insts.p + at + 1, b->insts.p + at, (size_t)(j - at) * sizeof(Inst*));
      b->insts[at] = x;
    }
  }
}

// the most leaves of b[lo..k] live at once, from definition to use: the
// tree's operations (old) or a chain placed as early as its leaves allow
RIVR_NOINLINE u32 Opt::liveLeaves(const Vec<Inst*>& xs, Block* b, u32 lo, u32 k, bool chain) {
  Vec<i32>& def = scrI32;
  Vec<i32>& use = scrI32b;
  def.clear();
  use.clear();
  i32 c = -1;
  for (u32 p = 0; p < xs.n; p++) {
    i32 d = -1;
    for (u32 q = lo; q <= k; q++)
      if (b->insts[q] == xs[p])
        d = (i32)q;
    def.push(d);
  }
  for (u32 p = 0; p < xs.n; p++) {
    i32 u = -1;
    if (chain) {
      c = def[p] > c ? def[p] : c;
      u = p ? c : def[1] > def[0] ? def[1]
                                  : def[0];
    } else
      for (u32 q = lo; q <= k; q++)
        for (Inst* a : b->insts[q]->args)
          u = a == xs[p] && treeAt[b->insts[q]->id] == tree ? (i32)q : u;
    use.push(u);
  }
  u32 most = 0;
  for (i32 t : def) {
    u32 n = 0;
    for (u32 p = 0; p < xs.n; p++)
      n += def[p] >= 0 && def[p] <= t && t < use[p];
    most = n > most ? n : most;
  }
  return most;
}

// chains of an associative and commutative integer operation combine the
// earliest available operands first, constants last for immediates and addresses
bool Opt::reassociateByRank() {
  ranks();
  outerLoops();
  bool any = false;
  Vec<Inst*>&ls = scrInsts, &st = scrInsts2, &sorted = scrInsts3;
  Vec<u64>& key = scrU64;
  for (Block* b : f->blocks)
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* r = b->insts[k];
      bool fa = M.assoc && r->op == Op::FAdd && (r->ty == IT_F32 || r->ty == IT_F64);
      if (r->dead || ((!associative(r->op) || r->ty != IT_W) && !fa) || r->args.n != 2)
        continue;
      Inst* u = nullptr;
      for (Inst* x : r->users)
        if (!x->dead && x->op != Op::DbgValue)
          u = x;
      if (u && innerOf(r, u))
        continue;
      if (!innerOf(r->args[0], r) && !innerOf(r->args[1], r)) {
        Inst *a = r->args[0], *c = r->args[1];
        if (a->op != c->op || a->ty != IT_W || c->ty != IT_W || !distributes(a->op, r->op) ||
            irRealUsers(a) != 1 || irRealUsers(c) != 1)
          continue;
      }
      // the leaves, in chain order when the tree is a chain
      ls.clear();
      treeAt.resize(f->nextId);
      tree++;
      bool chain = true;
      u32 ops = 0;  // the tree's operations: all in b, before r
      for (Inst* n = r; n;) {
        treeAt[n->id] = tree;
        ops++;
        bool i0 = innerOf(n->args[0], r), i1 = innerOf(n->args[1], r);
        chain &= !(i0 && i1);
        if (i0 && i1)
          break;
        if (!i0)
          ls.push(n->args[0]);
        if (!i1)
          ls.push(n->args[1]);
        n = i0 ? n->args[0] : i1 ? n->args[1]
                                 : nullptr;
      }
      if (!chain) {
        ls.clear();
        st.clear();
        st.push(r);
        tree++;
        ops = 0;
        while (st.n) {
          Inst* n = st.back();
          st.pop();
          ops += treeAt[n->id] != tree;
          treeAt[n->id] = tree;
          for (Inst* a : n->args)
            (innerOf(a, r) ? st : ls).push(a);
        }
      }
      for (u32 p = 0, q = ls.n - 1; p < q; p++, q--)
        std::swap(ls[p], ls[q]);
      if (ls.n < 2 || (ls.n == 2 && !distributes(ls[0]->op, r->op)))
        continue;
      bool phi = false, hasPhi = b->insts.n && b->insts[0]->op == Op::Phi;
      for (Inst* x : ls)
        phi |= x->op == Op::Phi;
      if (phi || hasPhi)
        feeds(r, st);
      // leaves complete at their rank, values fed by a recurrence's phis later
      // in order of their depth from those phis; the tree's height
      auto depFed = [&](auto& self, Inst* x, u32 dep) -> bool {
        if (x->op == Op::Phi)
          return x->id < fedAt.n && fedAt[x->id] == stamp;
        if (x->bb != b || !isPure(x) || dep > 16)
          return false;
        // memoized by depth: a search from deeper finds no more, one from
        // higher no less (unmemoized it is exponential in shared operands)
        u64 m = fedMemo[x->id];
        u32 no = 17, yes = 0;
        if (m >> 16 == tree) {
          no = m >> 8 & 0xff;
          yes = m & 0xff;
        }
        if (dep < yes || dep >= no)
          return dep < yes;
        bool fed = false;
        for (Inst* a : x->args)
          if (self(self, a, dep + 1)) {
            fed = true;
            break;
          }
        if (fed)
          yes = dep + 1;
        else
          no = dep;
        fedMemo[x->id] = (u64)tree << 16 | no << 8 | yes;
        return fed;
      };
      u64 late = 0, h = 0;
      for (Inst* x : ls)
        late = rankOf(x) > late ? rankOf(x) : late;
      auto isFed = [&](Inst* x) {
        if (!phi && !hasPhi)
          return false;
        if (fedMemo.n < f->nextId)
          fedMemo.resize(f->nextId);
        return depFed(depFed, x, 0);
      };
      auto at = [&](Inst* x) { return isFed(x) ? late + ls.n + (rankOf(x) & 0xffffffffu) : rankOf(x); };
      u32 lo = k;
      for (u32 left = ops - 1; left;)
        left -= treeAt[b->insts[--lo]->id] == tree;
      height.resize(f->nextId);
      for (u32 p = lo; p <= k; p++) {
        Inst* n = b->insts[p];
        if (treeAt[n->id] != tree)
          continue;
        h = 0;
        for (Inst* a : n->args) {
          u64 t = treeAt[a->id] == tree ? height[a->id] : at(a);
          h = t > h ? t : h;
        }
        height[n->id] = ++h;
      }
      u32 j = k;
      bool factored = factor(r->op, ls, b, j, r->loc);
      key.resize(f->nextId);
      for (Inst* x : ls)
        key[x->id] = isC(x) ? ~0ull : isFed(x) ? (1ull << 62) | rankOf(x)
                                               : rankOf(x);
      sorted.clear();
      for (Inst* x : ls)
        sorted.push(x);
      msort(sorted, [&](Inst* x, Inst* y) { return key[x->id] < key[y->id]; });
      // rewritten when lower (tree height, Baer and Bovet 1968) or with fewer operations
      u64 g = at(sorted[0]);
      for (u32 p = 1; p < sorted.n; p++)
        g = (at(sorted[p]) > g ? at(sorted[p]) : g) + 1;
      if (!factored && g >= h)
        continue;
      // a recurrence's or with registers to spare; else not more leaves live
      // at once (a factored tree is already rewritten in place)
      bool rec = false, loopRec = false;
      for (Inst* x : ls)
        rec |= isFed(x);
      if (hasPhi && !rec)
        for (Inst* p : b->insts) {
          if (p->op != Op::Phi)
            break;
          if (!p->dead && fedAt[p->id] == stamp) {
            loopRec = true;
            break;
          }
        }
      if (fa && !rec)
        continue;
      if (!factored && !rec && !loopRec && M.addr.intRegs < 24 &&
          liveLeaves(sorted, b, lo, k, true) > liveLeaves(ls, b, lo, k, false))
        continue;
      Inst* acc = sorted[0];
      for (u32 p = 1; p < sorted.n; p++) {
        acc = emit(r->op, acc, sorted[p], b, j, r->loc);
        if (r->op == Op::Add && r->ptr)
          acc->ptr = true;
      }
      replace(r, acc);
      place(b, lo, k, j);
      k = j;
      any = true;
    }
  return any;
}

// constant conditions become jumps, the other edge disappears
void Opt::foldBranches() {
  for (Block* b : f->blocks) {
    Inst* t = b->term();
    if (t && t->op == Op::Switch) {
      foldSwitch(b, t);
      continue;
    }
    if (!t || t->op != Op::CondBr)
      continue;
    Inst* c = t->args[0];
    Block *keep, *drop;
    if (t->tgt[0] == t->tgt[1]) {
      keep = t->tgt[0];
      drop = t->tgt[1];
    } else if (isC(c)) {
      keep = c->imm ? t->tgt[0] : t->tgt[1];
      drop = c->imm ? t->tgt[1] : t->tgt[0];
    } else {
      auto emptyTgt = [](Block* x, Block*& pred) -> Block* {
        for (u32 steps = 0; steps < 4; steps++) {
          Inst* tr = x->term();
          if (!tr || tr->op != Op::Br || tr->tgt[0] == x)
            break;
          bool empty = true;
          for (Inst* i : x->insts)
            if (!i->dead && i != tr && i->op != Op::DbgValue) {
              empty = false;
              break;
            }
          if (!empty)
            break;
          pred = x;
          x = tr->tgt[0];
        }
        return x;
      };
      Block *p0 = b, *p1 = b;
      Block *m0 = emptyTgt(t->tgt[0], p0), *m1 = emptyTgt(t->tgt[1], p1);
      if (m0 != m1)
        continue;
      bool same = true;
      if (p0 != p1) {
        u32 i0 = ~0u, i1 = ~0u;
        for (u32 k = 0; k < m0->preds.n; k++) {
          if (m0->preds[k] == p0)
            i0 = k;
          if (m0->preds[k] == p1)
            i1 = k;
        }
        if (i0 == ~0u || i1 == ~0u)
          same = false;
        for (Inst* p : m0->insts) {
          if (!same || p->op != Op::Phi)
            break;
          if (!p->dead && p->args[i0] != p->args[i1])
            same = false;
        }
      }
      if (!same)
        continue;
      bool dir1 = t->tgt[1] == m1 && t->tgt[0] != m0;
      keep = dir1 ? t->tgt[1] : t->tgt[0];
      drop = dir1 ? t->tgt[0] : t->tgt[1];
    }
    removeEdge(f, b, drop);
    removeUser(c, t);
    t->args.clear();
    t->op = Op::Br;
    t->tgt[0] = keep;
    t->tgt[1] = nullptr;
    changed = true;
  }
}

// a switch on a constant, or with one target, is a jump
RIVR_NOINLINE void Opt::foldSwitch(Block* b, Inst* t) {
  Block* keep = nullptr;
  if (isC(t->args[0]))
    keep = decided(t, t->args[0]->imm);
  else {
    bool one = true;
    for (Block* s : b->succs)
      one &= s == b->succs[0];
    if (one)
      keep = b->succs[0];
  }
  if (!keep)
    return;
  Vec<Block*> ss;
  for (Block* s : b->succs)
    ss.push(s);
  bool kept = false;
  for (Block* s : ss) {
    if (s == keep && !kept) {
      kept = true;
      continue;
    }
    removeEdge(f, b, s);
  }
  for (Inst* a : t->args)
    removeUser(a, t);
  t->args.clear();
  t->op = Op::Br;
  t->tgt[0] = keep;
  changed = true;
}

// s's operations if it is a side from B to J that may run unconditionally
RIVR_NOINLINE static bool ifcSafe(Inst* i) {
  return i->op != Op::Phi && isPure(i) && i->op != Op::Load && i->op != Op::VLoad && !isVecTy(i->ty) &&
         i->op != Op::DivS && i->op != Op::DivU && i->op != Op::RemS && i->op != Op::RemU;
}

RIVR_NOINLINE bool Opt::side(Block* s, Block* B, Block* J, u32& cost) {
  Inst* t = s->term();
  if (s->preds.n != 1 || s->preds[0] != B || !t || t->op != Op::Br || t->tgt[0] != J)
    return false;
  for (Inst* i : s->insts) {
    if (i->dead || i == t || i->op == Op::DbgValue || isC(i))
      continue;
    if (!ifcSafe(i) || ++cost > IFC_MAX)
      return false;
  }
  return true;
}

RIVR_NOINLINE void Opt::hoist(Block* s, Block* B) {
  for (Inst* i : s->insts) {
    if (i->dead || i == s->term())
      continue;
    // markers of one path describe values the other does not have
    if (i->op == Op::DbgValue) {
      kill(i);
      continue;
    }
    i->bb = B;
    B->insts.insert(B->insts.n - 1, i);
  }
  Inst* st = s->term();
  s->insts.clear();
  s->insts.push(st);
}

// Count serial selects, not independent ones. The side checks before
// this walk limit it to IFC_MAX pure instructions without phis.
static RIVR_NOINLINE u32 selectDepth(Block* side, Inst* v) {
  if (v->bb != side || v->op == Op::Const)
    return 0;
  u32 d = 0;
  for (Inst* a : v->args)
    d = std::max(d, selectDepth(side, a));
  return d + (v->op == Op::Select);
}

void Opt::ifConvert() {
  if (f->blocks.n <= 1)
    return;
  auto expensive = [](Block* side, Inst* v, u32 cost) {
    return cost && cost + selectDepth(side, v) > IFC_MAX;
  };
  auto sideStore = [&](Block* s, Block* B, Block* J, u32& cost, Inst*& st) -> bool {
    Inst* t = s->term();
    if (s->preds.n != 1 || s->preds[0] != B || !t || t->op != Op::Br || t->tgt[0] != J)
      return false;
    for (Inst* i : s->insts) {
      if (i->dead || i == t || i->op == Op::DbgValue || isC(i))
        continue;
      if (i->op == Op::Store && !i->vol && !st && i->args[1]->ty == IT_W) {
        st = i;
        if (++cost > IFC_MAX)
          return false;
        continue;
      }
      if (!ifcSafe(i) || ++cost > IFC_MAX)
        return false;
    }
    return true;
  };
  auto retSide = [&](Block* s, Block* B, u32& cost, bool& hoistIt, Inst*& val) -> bool {
    Inst* t = s->term();
    if (!t)
      return false;
    Block* pred = B;
    if (t->op == Op::Br && s->preds.n == 1 && s->preds[0] == B) {
      for (Inst* i : s->insts)
        if (!i->dead && i != t && i->op != Op::DbgValue)
          return false;
      pred = s;
      s = t->tgt[0];
      t = s->term();
      if (!t)
        return false;
    }
    if (t->op != Op::Ret || t->imm == RET_NEVER || t->args.n != 1 ||
        (t->args[0]->ty != IT_W && t->args[0]->ty != IT_F32 && t->args[0]->ty != IT_F64))
      return false;
    if (pred == B && s->preds.n == 1 && s->preds[0] == B) {
      for (Inst* i : s->insts) {
        if (i->dead || i == t || i->op == Op::DbgValue || isC(i))
          continue;
        if (!ifcSafe(i) || ++cost > IFC_MAX)
          return false;
      }
      hoistIt = true;
      val = t->args[0];
      return true;
    }
    u32 k = 0;
    while (k < s->preds.n && s->preds[k] != pred)
      k++;
    if (k == s->preds.n)
      return false;
    for (Inst* i : s->insts)
      if (!i->dead && i != t && i->op != Op::Phi && i->op != Op::DbgValue)
        return false;
    Inst* r = t->args[0];
    val = r->op == Op::Phi && r->bb == s ? r->args[k] : r;
    if (val->bb == s)
      return false;
    hoistIt = false;
    return true;
  };
  Vec<Inst*> phiVals;
  for (Block* B : f->blocks) {
    Inst* t = B->term();
    if ((B != f->blocks[0] && !B->preds.n) || !t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1])
      continue;
    Block *s0 = t->tgt[0], *s1 = t->tgt[1], *J = nullptr;
    u32 cost = 0, cost1 = 0;
    bool h0 = false, h1 = false;
    Inst *j0 = s0->term(), *j1 = s1->term(), *st0 = nullptr, *st1 = nullptr;
    Inst *v0 = nullptr, *v1 = nullptr;
    if (retSide(s0, B, cost, h0, v0) && retSide(s1, B, cost1, h1, v1) && v0->ty == v1->ty) {
      Inst* c = t->args[0];
      if (v0 != v1 && ((h0 && expensive(s0, v0, cost)) || (h1 && expensive(s1, v1, cost1))))
        continue;
      bool isFmm = (v0->ty == IT_F32 || v0->ty == IT_F64) && (M.features & FT_FMINMAX) && c->op == Op::FLt &&
                   ((v0 == c->args[0] && v1 == c->args[1]) || (v0 == c->args[1] && v1 == c->args[0]));
      bool isFSel = (v0->ty == IT_F32 || v0->ty == IT_F64) && (M.features & FT_FSELECT) && (postVec || lean());
      if (v0->ty == IT_W ? (M.features & FT_SELECT) : (v0 == v1 || isFmm || isFSel)) {
        if (h0)
          hoist(s0, B);
        if (h1)
          hoist(s1, B);
        Inst* r = v0;
        if (v0 != v1) {
          if (isFmm)
            r = insertAt(B, B->insts.n - 1, v0 == c->args[0] ? Op::FMin : Op::FMax, v0->ty, t->loc, v0, v1);
          else
            r = insertAt(B, B->insts.n - 1, Op::Select, v0->ty, t->loc, c, v0, v1);
        }
        while (B->succs.n)
          removeEdge(f, B, B->succs[0]);
        removeUser(c, t);
        t->args.clear();
        t->op = Op::Ret;
        t->tgt[0] = t->tgt[1] = nullptr;
        addArg(t, r);
        changed = true;
        continue;
      }
    }
    cost = cost1 = 0;
    h0 = h1 = false;
    if (j0 && j1 && j0->op == Op::Br && j1->op == Op::Br && j0->tgt[0] == j1->tgt[0]) {
      J = j0->tgt[0];
      h0 = h1 = true;
      if (!sideStore(s0, B, J, cost, st0) || !sideStore(s1, B, J, cost1, st1))
        continue;
    } else if (j0 && j0->op == Op::Br && j0->tgt[0] == s1) {
      J = s1;
      h0 = true;
      if (!sideStore(s0, B, J, cost, st0))
        continue;
    } else if (j1 && j1->op == Op::Br && j1->tgt[0] == s0) {
      J = s0;
      h1 = true;
      if (!sideStore(s1, B, J, cost, st1))
        continue;
    } else {
      continue;
    }
    if (J == B || J->preds.n < 2)
      continue;
    bool bothStores = st0 && st1;
    // a single conditional store overwriting an unconditional store to the same
    // address in B, or matching stores on both branches, becomes store(p, select(...))
    Inst *stSide = !bothStores ? (st0 ? st0 : st1) : nullptr, *stPrior = nullptr;
    if ((st0 && expensive(s0, st0->args[1], cost)) || (st1 && expensive(s1, st1->args[1], cost1)))
      continue;
    if (bothStores) {
      if ((M.size >= 2 && !(M.features & FT_SELECT)) || st0->args[0] != st1->args[0] || st0->size != st1->size ||
          st0->imm != st1->imm || st0->args[1]->ty != IT_W || st1->args[1]->ty != IT_W)
        continue;
    } else if (stSide) {
      if (M.size >= 2 && !(M.features & FT_SELECT))
        continue;
      for (u32 k = B->insts.n - 1; k-- > 0;) {
        Inst* i = B->insts[k];
        if (i->dead || i->op == Op::DbgValue)
          continue;
        if (i->op == Op::Store && !i->vol && i->args[0] == stSide->args[0] && i->size == stSide->size &&
            i->args[1]->ty == IT_W) {
          stPrior = i;
          break;
        }
        if (!isPure(i) || i->op == Op::Load || i->op == Op::VLoad)
          break;
      }
      if (!stPrior)
        continue;
    }
    Block *p0 = h0 ? s0 : B, *p1 = h1 ? s1 : B;
    u32 k0 = ~0u, k1 = ~0u;
    bool hasB = false;
    for (u32 k = 0; k < J->preds.n; k++) {
      if (J->preds[k] == p0)
        k0 = k;
      if (J->preds[k] == p1)
        k1 = k;
      if (J->preds[k] == B)
        hasB = true;
    }
    bool ok = k0 != ~0u && k1 != ~0u && k0 != k1 && !(h0 && h1 && hasB);
    u32 nphis = (bothStores || stPrior) ? 1u : 0u;
    Inst* c = t->args[0];
    auto fminmax = [&](Inst* p, Inst* a0, Inst* a1) {
      return (p->ty == IT_F32 || p->ty == IT_F64) && (M.features & FT_FMINMAX) && c->op == Op::FLt &&
             ((a0 == c->args[0] && a1 == c->args[1]) || (a0 == c->args[1] && a1 == c->args[0]));
    };
    auto fsel = [&](Inst* p) {
      return (p->ty == IT_F32 || p->ty == IT_F64) && (M.features & FT_FSELECT) && (postVec || lean());
    };
    for (Inst* p : J->insts)
      if (!p->dead && p->op == Op::Phi && p->args[k0] != p->args[k1]) {
        nphis++;
        if ((h0 && expensive(s0, p->args[k0], cost)) || (h1 && expensive(s1, p->args[k1], cost1))) {
          ok = false;
          break;
        }
        ok &= p->ty == IT_W || fminmax(p, p->args[k0], p->args[k1]) || fsel(p);
        Inst* q[8] = {p};
        u32 qh = 0, qt = 1;
        while (qh < qt && ok) {
          Inst* cur = q[qh++];
          for (Inst* u : cur->users) {
            if (u->dead)
              continue;
            if (u->op == Op::Switch && u->args[0] == cur) {
              ok = false;
              break;
            }
            if (u->op == Op::Phi && qt < countof(q)) {
              bool seen = false;
              for (u32 qi = 0; qi < qt; qi++)
                if (q[qi] == u)
                  seen = true;
              if (!seen)
                q[qt++] = u;
            }
          }
        }
      }
    if (!ok || !nphis)
      continue;
    // on register-tight targets too many simultaneous phis cause spills
    // (especially without hardware select, where each expands to mask ops)
    if (M.addr.intRegs <= 8 && nphis > ((M.features & FT_SELECT) ? 2u : 1u))
      continue;
    Inst *stAddr = nullptr, *stV0 = nullptr, *stV1 = nullptr;
    u32 stSize = 0, stTc = 0, stAux = 0;
    i64 stImm = 0;
    Loc stLoc;
    if (bothStores) {
      stAddr = st0->args[0];
      stV0 = st0->args[1];
      stV1 = st1->args[1];
      stSize = st0->size;
      stTc = st0->tc == st1->tc ? st0->tc : (u8)TC_ANY;
      stAux = st0->aux | st1->aux;
      stImm = st0->imm;
      stLoc = st0->loc;
      kill(st0);
      kill(st1);
    } else if (stPrior) {
      stAddr = stPrior->args[0];
      stV0 = st0 ? stSide->args[1] : stPrior->args[1];
      stV1 = st0 ? stPrior->args[1] : stSide->args[1];
      stSize = stPrior->size;
      stTc = stPrior->tc == stSide->tc ? stPrior->tc : (u8)TC_ANY;
      stAux = stPrior->aux;
      stImm = stPrior->imm;
      stLoc = stPrior->loc;
      kill(stPrior);
      kill(stSide);
    }
    if (h0)
      hoist(s0, B);
    if (h1)
      hoist(s1, B);
    if (stAddr) {
      Inst* sv = stV0;
      if (stV0 != stV1)
        sv = insertAt(B, B->insts.n - 1, Op::Select, IT_W, t->loc, c, stV0, stV1);
      Inst* ns = insertAt(B, B->insts.n - 1, Op::Store, IT_VOID, stLoc);
      ns->size = stSize;
      ns->tc = stTc;
      ns->aux = stAux;
      ns->imm = stImm;
      addArg(ns, stAddr);
      addArg(ns, sv);
    }
    phiVals.clear();
    for (Inst* p : J->insts) {
      if (p->dead || p->op != Op::Phi)
        continue;
      Inst *a0 = p->args[k0], *a1 = p->args[k1], *sel = a0;
      if (a0 != a1) {
        if (fminmax(p, a0, a1))
          sel = insertAt(B, B->insts.n - 1, a0 == c->args[0] ? Op::FMin : Op::FMax, p->ty, t->loc, a0, a1);
        else
          sel = insertAt(B, B->insts.n - 1, Op::Select, p->ty, t->loc, c, a0, a1);
      }
      if (J->preds.n == 2)
        replace(p, sel);
      else
        phiVals.push(sel);
    }
    bool multi = J->preds.n > 2;
    // B jumps to J, the sides are left unreachable
    if (h0)
      removeEdge(f, s0, J);
    if (h1)
      removeEdge(f, s1, J);
    while (B->succs.n)
      removeEdge(f, B, B->succs[0]);
    removeUser(c, t);
    t->args.clear();
    t->op = Op::Br;
    t->tgt[0] = J;
    t->tgt[1] = nullptr;
    B->succs.push(J);
    J->preds.push(B);
    if (multi) {
      u32 vi = 0;
      for (Inst* p : J->insts)
        if (!p->dead && p->op == Op::Phi)
          addArg(p, phiVals[vi++]);
    }
    changed = true;
  }
}

// the values of x where compare c holds, x a value plus a constant; false
// for an empty set or another condition
RIVR_NOINLINE bool Opt::condSet(Inst* c, Inst*& x, Ival& s) {
  if (!isCmp(c->op) || c->imm || c->args[0]->ty != IT_W)
    return false;
  u64 m = wmask(), smin = (m >> 1) + 1, smax = m >> 1;
  bool left = isC(c->args[1]);
  if (!left && !isC(c->args[0]))
    return false;
  Inst* v = c->args[left ? 0 : 1];
  u64 k = (u64)c->args[left ? 1 : 0]->imm & m;
  switch (c->op) {
  case Op::Eq: s = Ival{k, 0}; break;
  case Op::Ne: s = Ival{(k + 1) & m, m - 1}; break;
  case Op::LtU:
    if (left ? !k : k == m)
      return false;
    s = left ? Ival{0, k - 1} : Ival{(k + 1) & m, m - k - 1};
    break;
  case Op::LeU: s = left ? Ival{0, k} : Ival{k, m - k}; break;
  case Op::LtS:
    if (left ? k == smin : k == smax)
      return false;
    s = left ? Ival{smin, (k - 1 - smin) & m} : Ival{(k + 1) & m, (smax - k - 1) & m};
    break;
  case Op::LeS: s = left ? Ival{smin, (k - smin) & m} : Ival{k, (smax - k) & m}; break;
  default: return false;
  }
  // x + k2 in s: x in s - k2
  x = v;
  if (v->op == Op::Add && isC(v->args[1]) && v->args[1]->ty == IT_W) {
    x = v->args[0];
    s.lo = (s.lo - (u64)v->args[1]->imm) & m;
  }
  return true;
}

Opt::Ival Opt::complement(Ival s) {
  u64 m = wmask();
  return Ival{(s.lo + s.len + 1) & m, m - s.len - 1};
}

// a ∪ b as one interval (len m: all values); false if they are apart
RIVR_NOINLINE bool Opt::unite(Ival a, Ival b, Ival& u) {
  u64 m = wmask();
  for (u32 k = 0; k < 2; k++, std::swap(a, b)) {
    u64 d = (b.lo - a.lo) & m;
    if (a.len != m && d > a.len + 1)
      continue;
    // b's end as an offset from a.lo, at most m
    u64 e = b.len > m - d ? m : d + b.len;
    u = Ival{a.lo, e > a.len ? e : a.len};
    return true;
  }
  return false;
}

// x in s as a compare before the terminator of A
RIVR_NOINLINE Inst* Opt::inSet(Block* A, Inst* x, Ival s) {
  u64 m = wmask();
  Inst* t = A->term();
  auto k = [&](u64 v) { return constBefore(t, canonW((i64)(v & m), M.wordBits), IT_W); };
  auto op = [&](Op o, Inst* a, Inst* b) {
    Inst* i = insertAt(A, A->insts.n - 1, o, IT_W, t->loc, a, b);
    return i;
  };
  if (!s.len)
    return op(Op::Eq, x, k(s.lo));
  if (!s.lo)
    return op(Op::LeU, x, k(s.len));
  if (s.lo + s.len == m)
    return op(Op::LeU, k(s.lo), x);
  return op(Op::LeU, op(Op::Add, x, k(0 - s.lo)), k(s.len));
}

RIVR_NOINLINE void Opt::toRanges(Ival s, Vec<Range>& r) {
  u64 m = wmask();
  r.clear();
  if (s.len == m) {
    r.push(Range{0, m});
    return;
  }
  u64 hi = (s.lo + s.len) & m;
  if (hi >= s.lo)
    r.push(Range{s.lo, hi});
  else {
    r.push(Range{0, hi});
    r.push(Range{s.lo, m});
  }
}

RIVR_NOINLINE void Opt::uniteRanges(Vec<Range>& a, const Vec<Range>& b) {
  for (const Range& x : b)
    a.push(x);
  msort(a, [](const Range& x, const Range& y) { return x.lo < y.lo; });
  u32 k = 0;
  for (u32 i = 0; i < a.n; i++) {
    if (k && (a[k - 1].hi == wmask() || a[i].lo <= a[k - 1].hi + 1)) {
      if (a[i].hi > a[k - 1].hi)
        a[k - 1].hi = a[i].hi;
    } else
      a[k++] = a[i];
  }
  a.resize(k);
}

RIVR_NOINLINE void Opt::complementRanges(const Vec<Range>& a, Vec<Range>& c) {
  u64 m = wmask(), next = 0;
  c.clear();
  for (const Range& x : a) {
    if (x.lo > next)
      c.push(Range{next, x.lo - 1});
    if (x.hi == m)
      return;
    next = x.hi + 1;
  }
  c.push(Range{next, m});
}

// the set as one wrapped interval
RIVR_NOINLINE bool Opt::asIval(const Vec<Range>& r, Ival& s) {
  u64 m = wmask();
  if (r.n == 1) {
    s = Ival{r[0].lo, r[0].hi - r[0].lo};
    return true;
  }
  if (r.n == 2 && !r[0].lo && r[1].hi == m) {
    s = Ival{r[1].lo, (r[0].hi - r[1].lo) & m};
    return true;
  }
  return false;
}

Inst* Opt::opBeforeTerm(Block* A, Op o, Inst* a, Inst* b) {
  Inst* t = A->term();
  Inst* i = insertAt(A, A->insts.n - 1, o, IT_W, t->loc, a, b);
  return i;
}

// the set as such tests: intervals (one wrapping around the end), pairs
RIVR_NOINLINE void Opt::testsOf(const Vec<Range>& r, Vec<Test>& t) {
  u64 m = wmask();
  t.clear();
  u32 from = 0, to = r.n;
  if (r.n >= 2 && !r[0].lo && r[r.n - 1].hi == m) {
    t.push(Test{Ival{r[r.n - 1].lo, (r[0].hi - r[r.n - 1].lo) & m}, 0});
    from = 1;
    to = r.n - 1;
  }
  for (u32 k = from; k < to; k++) {
    if (k + 1 < to && r[k].lo == r[k].hi && r[k + 1].lo == r[k + 1].hi) {
      u64 d = r[k + 1].lo - r[k].lo;
      if (!(d & (d - 1))) {
        t.push(Test{Ival{r[k].lo, 0}, d});
        k++;
        continue;
      }
    }
    t.push(Test{Ival{r[k].lo, r[k].hi - r[k].lo}, 0});
  }
}

// one test before A's terminator: an interval, or a pair
// (x - lo) & ~d == 0, x & ~d == lo where lo lacks d
RIVR_NOINLINE Inst* Opt::emitTest(Block* A, Inst* x, const Test& te) {
  if (!te.d)
    return inSet(A, x, te.iv);
  u64 lo = te.iv.lo, d = te.d;
  Inst* v = x;
  if (lo & d) {
    v = opBeforeTerm(A, Op::Add, x, kBefore(A, 0 - lo));
    lo = 0;
  }
  Inst *km = kBefore(A, ~d), *kl = kBefore(A, lo);
  return opBeforeTerm(A, Op::Eq, opBeforeTerm(A, Op::And, v, km), kl);
}

// A chain of branches on compares of x with constants, each to O or to
// the next, the last one to F: x reaches O for the union of the sets
// (LLVM's FoldBranchToCommonDest and switch lowering by clusters). The
// set or its complement, whichever needs fewer, is tested one interval
// per branch (c >= '0' && c <= '9' one, st == 3 || st == 0 || st == 1
// two); the prefix of the chain that saves the most branches.
void Opt::mergeConditions() {
  if (f->blocks.n <= 1)
    return;
  u64 m = wmask();
  Vec<Block*> chain, finals;
  Vec<Vec<Range>> sets;
  Vec<Range> q, cur, neg;
  Vec<Test> ts, tn;
  for (u32 ai = 0; ai < f->blocks.n; ai++) {
    Block* A = f->blocks[ai];
    Inst* ta = A->term();
    // blocks a merge left without a way in keep their branches until cleanup
    if ((A != f->blocks[0] && !A->preds.n) || !ta || ta->op != Op::CondBr || ta->tgt[0] == ta->tgt[1])
      continue;
    for (u32 bi = 0; bi < 2; bi++) {
      Block* O = ta->tgt[1 - bi];
      Inst* x;
      Ival p;
      if (!condSet(ta->args[0], x, p) || isC(x) || p.len == m)
        continue;
      toRanges(bi == 0 ? complement(p) : p, cur);
      u32 ka = 0;
      while (ka < O->preds.n && O->preds[ka] != A)
        ka++;
      if (ka == O->preds.n)
        continue;
      chain.clear();
      finals.clear();
      sets.clear();
      for (Block *prev = A, *b = ta->tgt[bi];;) {
        Inst* tb = b->term();
        if (b == A || b->preds.n != 1 || b->preds[0] != prev || !tb || tb->op != Op::CondBr || tb->tgt[0] == tb->tgt[1])
          break;
        u32 oi = tb->tgt[0] == O ? 0 : tb->tgt[1] == O ? 1
                                                       : 2;
        if (oi == 2)
          break;
        Block* F = tb->tgt[1 - oi];
        bool dup = F == b || F == A;
        for (Block* c : chain)
          dup |= F == c;
        Inst* c2 = tb->args[0];
        u32 uses = 0;
        for (Inst* u2 : c2->users)
          uses += u2->op != Op::DbgValue;
        bool only = !dup && c2->bb == b && uses == 1;
        for (Inst* i : b->insts)
          only &= i->dead || i == tb || i == c2 || isC(i) || i->op == Op::DbgValue;
        Inst* x2;
        Ival qi;
        if (!only || !condSet(c2, x2, qi) || x2 != x || qi.len == m)
          break;
        // O's phis take the same value from A and from b
        u32 kb = 0;
        while (O->preds[kb] != b)
          kb++;
        bool same = true;
        for (Inst* i : O->insts)
          if (!i->dead && i->op == Op::Phi)
            same &= i->args[ka] == i->args[kb];
        if (!same)
          break;
        toRanges(oi == 1 ? complement(qi) : qi, q);
        uniteRanges(cur, q);
        chain.push(b);
        finals.push(F);
        sets.add();
        for (Range& r : cur)
          sets.back().push(r);
        prev = b;
        b = F;
      }
      // the prefix saving the most branches (n + 1 compares before)
      u32 best = 0, saved = 0;
      bool toO = true;
      for (u32 n = chain.n; n > 0; n--) {
        if (sets[n - 1].n == 1 && sets[n - 1][0].lo == 0 && sets[n - 1][0].hi == m)
          continue;
        complementRanges(sets[n - 1], neg);
        testsOf(sets[n - 1], ts);
        testsOf(neg, tn);
        u32 k = ts.n < tn.n ? ts.n : tn.n;
        if (k < n + 1 && n + 1 - k > saved) {
          saved = n + 1 - k;
          best = n;
        }
      }
      if (!best)
        continue;
      u32 n = best;
      complementRanges(sets[n - 1], neg);
      testsOf(sets[n - 1], ts);
      testsOf(neg, tn);
      // fewer tests; of one interval each, the shorter (as before)
      toO = ts.n < tn.n;
      if (ts.n == tn.n) {
        toO = true;
        if (ts.n == 1 && !ts[0].d && !tn[0].d)
          toO = !(tn[0].iv.len < ts[0].iv.len || (tn[0].iv.len == ts[0].iv.len && tn[0].iv.lo < ts[0].iv.lo));
      }
      Vec<Test>& tests = toO ? ts : tn;
      Block *F = finals[n - 1], *last = chain[n - 1];
      Block *T = toO ? O : F, *E = toO ? F : O;
      // what T and E's phis take: O's from A, F's from the last block
      // (its constants made in A)
      u32 kf = 0;
      while (F->preds[kf] != last)
        kf++;
      // constants of the chain that value numbering shares with other blocks move to A
      for (u32 k = 0; k < n; k++)
        for (u32 j = chain[k]->insts.n; j-- > 0;) {
          Inst* i = chain[k]->insts[j];
          bool out = false;
          for (Inst* u : i->users)
            out |= !i->dead && isC(i) && u->op != Op::DbgValue && u->bb != chain[k];
          if (!out)
            continue;
          chain[k]->insts.erase(j);
          A->insts.insert(indexOf(A, ta), i);
          i->bb = A;
        }
      Vec<Inst*> vo, vf;
      for (Inst* i : O->insts)
        if (!i->dead && i->op == Op::Phi)
          vo.push(i->args[ka]);
      for (Inst* i : F->insts)
        if (!i->dead && i->op == Op::Phi) {
          Inst* v = i->args[kf];
          vf.push(v->bb == last ? constBefore(ta, v->imm, v->ty) : v);
        }
      Vec<Inst*>&vt = toO ? vo : vf, &ve = toO ? vf : vo;
      // the chain is left without a way in
      for (u32 k = 0; k < n; k++)
        for (Inst* i : chain[k]->insts)
          if (!i->dead && i->op == Op::DbgValue)
            kill(i);
      for (u32 k = 0; k < n; k++)
        removeEdge(f, chain[k], O);
      removeEdge(f, last, F);
      for (u32 k = n; k-- > 1;)
        removeEdge(f, chain[k - 1], chain[k]);
      removeEdge(f, A, chain[0]);
      removeEdge(f, A, O);
      removeUser(ta->args[0], ta);
      ta->args.clear();
      // a block per test: to T where it holds, else on to the next, the
      // last one to E
      auto edge = [&](Block* from, Block* to, Vec<Inst*>& vals) {
        from->succs.push(to);
        to->preds.push(from);
        u32 j = 0;
        for (Inst* i : to->insts)
          if (!i->dead && i->op == Op::Phi)
            addArg(i, vals[j++]);
      };
      Block* b = A;
      for (u32 k = 0; k < tests.n; k++) {
        Inst* c = emitTest(b, x, tests[k]);
        Inst* t = b->term();
        addArg(t, c);
        t->tgt[0] = T;
        edge(b, T, vt);
        if (k + 1 == tests.n) {
          t->tgt[1] = E;
          edge(b, E, ve);
          break;
        }
        Block* nb = blockAfter(b);
        f->emitEnd(nb, Op::CondBr, IT_VOID, ta->loc);
        t->tgt[1] = nb;
        b->succs.push(nb);
        nb->preds.push(b);
        b = nb;
      }
      changed = true;
      break;
    }
  }
}

// a block ending in a jump to its only successor, which has no other
// predecessor, takes over that successor's instructions
void Opt::mergeBlocks() {
  if (f->blocks.n <= 1)
    return;
  for (Block* b : f->blocks) {
    for (;;) {
      Inst* t = b->term();
      if (!t || t->op != Op::Br)
        break;
      Block* s = t->tgt[0];
      if (s == b || s == f->blocks[0] || s->preds.n != 1)
        break;
      for (Inst* p : s->insts)
        if (p->op == Op::Phi && !p->dead)
          replace(p, p->args[0]);
      b->insts.pop();
      t->dead = true;
      irEpoch++;
      for (Inst* i : s->insts)
        if (!i->dead) {
          i->bb = b;
          b->insts.push(i);
        }
      s->insts.clear();
      b->succs.clear();
      for (Block* x : s->succs) {
        b->succs.push(x);
        for (Block*& p : x->preds)
          if (p == s)
            p = b;
      }
      s->succs.clear();
      s->preds.clear();
      f->cfgEpoch++;
      changed = true;
    }
  }
}

// a block of only a jump: its predecessors jump to the target directly,
// the target's phis take the block's value for each of them; only: just
// the blocks it marks (by id), into targets without phis
RIVR_NOINLINE void Opt::forward(const Vec<u8>* only) {
  if (f->blocks.n <= 1)
    return;
  for (Block* X : f->blocks) {
    Inst* t = X->term();
    if (!t || t->op != Op::Br || X == f->blocks[0] || !X->preds.n || (only && !(*only)[X->id]))
      continue;
    Block* S = t->tgt[0];
    if (S == X)
      continue;
    bool empty = true, ends = false;
    for (Inst* i : X->insts) {
      ends |= !i->dead && i->op == Op::SlotEnd;
      empty &= i->dead || i == t || i->op == Op::DbgValue || i->op == Op::SlotEnd;
    }
    if (!empty)
      continue;
    u32 xs = 0;
    while (S->preds[xs] != X)
      xs++;
    bool phis = false;
    for (Inst* i : S->insts)
      phis |= !i->dead && i->op == Op::Phi;
    if (only && phis)
      continue;
    for (u32 k = X->preds.n; k-- > 0;) {
      Block* p = X->preds[k];
      // a predecessor of S already would need two values in S's phis
      bool already = false;
      for (Block* q : S->preds)
        already |= q == p;
      // the ends of slots move to a predecessor without other ways; one
      // with others keeps X on its edge (else the slots live to the end)
      if ((already && phis) || (ends && p->succs.n > 1))
        continue;
      for (Inst* i : X->insts)
        if (!i->dead && i->op == Op::SlotEnd)
          insertAt(p, p->insts.n - 1, Op::SlotEnd, IT_VOID, i->loc)->imm = i->imm;
      Inst* pt = p->term();
      if (pt && hasTgt(pt->op))
        for (u32 q = 0; q < countof(pt->tgt); q++)
          if (pt->tgt[q] == X) {
            pt->tgt[q] = S;
            break;
          }
      for (Block*& s : p->succs)
        if (s == X) {
          s = S;
          break;
        }
      X->preds.erase(k);
      S->preds.push(p);
      f->cfgEpoch++;
      for (Inst* i : S->insts)
        if (!i->dead && i->op == Op::Phi)
          addArg(i, i->args[xs]);
      changed = true;
    }
    // unreachable now, irCleanup removes it and its phi operands
    if (!X->preds.n)
      for (Inst* i : X->insts)
        if (i->op == Op::DbgValue && !i->dead)
          kill(i);
  }
}

// after loop passes and splitCritical: collapse blocks of only phis (and
// debug/slot markers) + br S into S along unconditional incoming edges
bool Opt::collapsePhiBlocks() {
  bool any = false;
  for (bool again = true; again;) {
    again = false;
    for (Block* X : f->blocks) {
      Inst* t = X->term();
      if (!t || t->op != Op::Br || X == f->blocks[0] || !X->preds.n)
        continue;
      Block* S = t->tgt[0];
      if (S == X)
        continue;
      bool ok = true, hasPhi = false;
      for (Inst* i : X->insts) {
        if (i->dead || i == t || i->op == Op::DbgValue || i->op == Op::SlotEnd)
          continue;
        if (i->op == Op::Phi) {
          hasPhi = true;
          continue;
        }
        ok = false;
        break;
      }
      if (!ok || !hasPhi)
        continue;
      u32 xs = 0, xcnt = 0;
      for (u32 k = 0; k < S->preds.n; k++)
        if (S->preds[k] == X) {
          xs = k;
          xcnt++;
        }
      if (xcnt != 1)
        continue;
      for (Inst* px : X->insts) {
        if (px->dead || px->op != Op::Phi)
          continue;
        if (px->args.n != X->preds.n) {
          ok = false;
          break;
        }
        for (Inst* u : px->users) {
          if (u->dead || u->op == Op::DbgValue)
            continue;
          if (u->op != Op::Phi || u->bb != S || u->args.n != S->preds.n || u->args[xs] != px) {
            ok = false;
            break;
          }
          for (u32 j = 0; j < u->args.n; j++)
            if (j != xs && u->args[j] == px) {
              ok = false;
              break;
            }
          if (!ok)
            break;
        }
        if (!ok)
          break;
      }
      if (!ok)
        continue;
      for (u32 k = X->preds.n; k-- > 0;) {
        Block* p = X->preds[k];
        Inst* pt = p->term();
        if (!pt || pt->op != Op::Br || p->succs.n != 1)
          continue;
        bool already = false;
        for (Block* q : S->preds)
          already |= q == p;
        if (already)
          continue;
        for (Inst* i : X->insts)
          if (!i->dead && i->op == Op::SlotEnd)
            insertAt(p, p->insts.n - 1, Op::SlotEnd, IT_VOID, i->loc)->imm = i->imm;
        pt->tgt[0] = S;
        p->succs[0] = S;
        X->preds.erase(k);
        S->preds.push(p);
        f->cfgEpoch++;
        for (Inst* i : S->insts)
          if (!i->dead && i->op == Op::Phi) {
            Inst* v = i->args[xs];
            if (v->op == Op::Phi && v->bb == X)
              v = v->args[k];
            addArg(i, v);
          }
        for (Inst* px : X->insts)
          if (!px->dead && px->op == Op::Phi) {
            removeUser(px->args[k], px);
            px->args.erase(k);
          }
        irEpoch++;
        any = again = true;
      }
      if (!X->preds.n) {
        for (Inst* i : X->insts)
          if (i->op == Op::DbgValue && !i->dead)
            kill(i);
        for (Inst* i : S->insts)
          if (!i->dead && i->op == Op::Phi) {
            removeUser(i->args[xs], i);
            i->args.erase(xs);
          }
        S->preds.erase(xs);
        X->succs.clear();
        t->dead = true;
        f->cfgEpoch++;
        for (Inst* px : X->insts)
          if (!px->dead && px->op == Op::Phi)
            kill(px);
      }
    }
  }
  return any;
}

RIVR_NOINLINE void Opt::dominators() {
  if (domEpoch == f->cfgEpoch && rpo.n && idom.n == f->blocks.n && rpo.p == f->rpo.p && idom.p == f->domIdom.p &&
      firstKid.n == f->blocks.n)
    return;
  ensureDominators(f);
  u32 nb = f->blocks.n;
  rpo = Slice<Block*>{f->rpo.p, f->rpo.n};
  order = Slice<i32>{f->domOrder.p, f->domOrder.n};
  idom = Slice<i32>{f->domIdom.p, f->domIdom.n};
  if (nb <= 1) {
    firstKid.resize(nb);
    nextSib.resize(nb);
    domIn.resize(nb);
    domOut.resize(nb);
    if (nb) {
      firstKid[0] = -1;
      nextSib[0] = -1;
      domIn[0] = 1;
      domOut[0] = 2;
    }
    loopHeaders.clear();
    loopHeadersEpoch = f->cfgEpoch;
    domEpoch = f->cfgEpoch;
    return;
  }
  firstKid.assign(nb, -1);
  nextSib.assign(nb, -1);
  for (u32 k = rpo.n; k-- > 0;) {
    Block* b = rpo[k];
    if (b->id && idom[b->id] >= 0) {
      i32 p = idom[b->id];
      nextSib[b->id] = firstKid[p];
      firstKid[p] = (i32)b->id;
    }
  }
  domIn.resize(nb);
  domOut.resize(nb);
  domIn.fill(0);
  domOut.fill(0);
  if (rpo.n) {
    static Vec<Pair<u32, i32>> stk;
    stk.clear();
    u32 t = 1;
    u32 root = rpo[0]->id;
    domIn[root] = t++;
    stk.push(makePair(root, firstKid[root]));
    while (stk.n) {
      auto& top = stk.back();
      u32 u = top.first;
      i32 v = top.second;
      if (v >= 0) {
        top.second = nextSib[v];
        domIn[v] = t++;
        stk.push(makePair((u32)v, firstKid[v]));
      } else {
        domOut[u] = t;
        stk.pop();
      }
    }
    trimScratchVec(stk);
  }
  domEpoch = f->cfgEpoch;
}

RIVR_NOINLINE void Opt::ensureLoopHeaders() {
  dominators();
  if (loopHeadersEpoch == f->cfgEpoch)
    return;
  loopHeaders.clear();
  if (!f->domTree) {
    for (Block* b : rpo)
      for (Block* p : b->preds)
        if (order[p->id] >= 0 && dominates(b, p)) {
          loopHeaders.push(b);
          break;
        }
  }
  loopHeadersEpoch = f->cfgEpoch;
}

RIVR_NOINLINE bool Opt::samePhi(Inst* x, Inst* y) {
  if (x->op != Op::Phi || x->bb != y->bb || x->ty != y->ty || x->args.n != y->args.n)
    return false;
  for (u32 k = 0; k < x->args.n; k++) {
    Inst *a = x->args[k], *c = y->args[k];
    if (a != c && !(isC(a) && isC(c) && a->ty == c->ty && a->imm == c->imm))
      return false;
  }
  return true;
}

// vector values stay in their block: they have no spill slots, and the
// vectorizer counts their registers per block
void Opt::cseBlock(Block* b) {
  u32 mark = ents.n;
  u32 mask = heads.n - 1;
  u32 callGen = 0;
  for (Inst* i : b->insts) {
    if (!i->dead && (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm))
      callGen++;
    // phis of one block with equal operands are one value
    if (i->op == Op::Phi && !i->dead) {
      u64 h = ((u64)(uintptr_t)b >> 3) * 0x9E3779B97F4A7C15ull;
      for (Inst* a : i->args)
        h = h * 31 + (isC(a) ? (u64)a->imm ^ a->ty : ((u64)(uintptr_t)a >> 3));
      Inst* found = nullptr;
      for (i32 e = heads[h & mask]; e >= 0 && !found; e = ents[e].next)
        if (ents[e].h == h && samePhi(ents[e].i, i))
          found = ents[e].i;
      if (found) {
        replace(i, found);
        continue;
      }
      ents.p[ents.n++] = Entry{h, i, heads[h & mask], callGen};
      heads[h & mask] = (i32)ents.n - 1;
      continue;
    }
    bool vecConst = !i->dead && M.vec.bytes && (i->op == Op::VSplat || i->op == Op::VPack);
    if (!numberable(i) && !vecConst)
      continue;
    u64 h = valueHash(i);
    Inst* found = nullptr;
    u32 foundCallGen = 0;
    for (i32 e = heads[h & mask]; e >= 0; e = ents[e].next)
      if (ents[e].h == h && valueEqual(ents[e].i, i)) {
        found = ents[e].i;
        foundCallGen = ents[e].callGen;
        break;
      }
    if (found && (!isVecTy(i->ty) || (found->bb == b && (M.vec.bytes || foundCallGen == callGen)))) {
      replace(i, found);
      continue;
    }
    ents.p[ents.n++] = Entry{h, i, heads[h & mask], callGen};
    heads[h & mask] = (i32)ents.n - 1;
  }
  for (i32 k = firstKid[b->id]; k >= 0; k = nextSib[k])
    cseBlock(f->blocks[k]);
  while (ents.n > mark) {
    heads[ents.back().h & mask] = ents.back().next;
    ents.pop();
  }
}

void Opt::cse() {
  if (cseEpoch == irEpoch && cseCfgEpoch == f->cfgEpoch)
    return;
  u64 e0 = irEpoch, c0 = f->cfgEpoch;
  bool keepW = wEpoch == irEpoch;
  if (f->blocks.n > 1)
    dominators();
  else {
    firstKid.resize(1);
    firstKid[0] = -1;
  }
  u32 n = 64;
  while (n < f->nextId)
    n *= 2;
  heads.clear();
  heads.resize(n);
  heads.fill(-1);
  ents.clear();
  ents.reserve(f->nextId);
  cseBlock(f->blocks[0]);
  if (keepW)
    wEpoch = irEpoch;
  if (irEpoch == e0 && f->cfgEpoch == c0) {
    cseEpoch = e0;
    cseCfgEpoch = c0;
  }
}

bool Opt::ordered(Inst* i) {
  return i->op == Op::Load || i->op == Op::DivS || i->op == Op::DivU || i->op == Op::RemS || i->op == Op::RemU;
}

// i computes its value from operands available at the end of s's predecessor
bool Opt::hoistable(Inst* i, Block* s) {
  if (i->dead || i->op == Op::Phi || leaf(i) || isVecTy(i->ty) ||
      !(numberable(i) || (i->op == Op::Load && !i->vol)))
    return false;
  for (Inst* a : i->args)
    if (a->bb == s && !leaf(a))
      return false;
  return true;
}

u64 Opt::hoistKey(Inst* i) {
  u64 h = (u64)i->op * 1000003u ^ (u64)i->ty * 7919u ^ (u64)i->imm * 31u ^ (u64)i->size << 8 ^ (u64)i->sign;
  u64 sum = 0, seq = 0;
  for (Inst* a : i->args) {
    u64 k = leaf(a) ? valueHash(a) : ((u64)(uintptr_t)a >> 3) * 0xC2B2AE3D27D4EB4Full;
    sum += k;
    seq = seq * 31 ^ k;
  }
  return h ^ (commutative(i->op) ? sum : seq);
}

bool Opt::sameOp(Inst* x, Inst* y) {
  if (x->op != y->op || x->ty != y->ty || x->imm != y->imm || x->size != y->size || x->sign != y->sign ||
      x->aux != y->aux || x->args.n != y->args.n)
    return false;
  if (x->args.n == 1)
    return sameOperand(x->args[0], y->args[0]);
  if (x->args.n > 2) {
    for (u32 k = 0; k < x->args.n; k++)
      if (!sameOperand(x->args[k], y->args[k]))
        return false;
    return true;
  }
  return (sameOperand(x->args[0], y->args[0]) && sameOperand(x->args[1], y->args[1])) ||
         (commutative(x->op) && sameOperand(x->args[0], y->args[1]) && sameOperand(x->args[1], y->args[0]));
}

void Opt::moveToEnd(Inst* i, Block* B) {
  if (isMemOrAddrOp(i->op))
    memEpoch++;
  i->bb = B;
  B->insts.insert(B->insts.n - 1, i);
}

void Opt::hoistCommon() {
  if (f->blocks.n <= 1)
    return;
  Vec<u8>& late = scrByte;
  Vec<HEnt>& ents = scrHEnts;
  Vec<i32>& heads = scrI32;
  for (Block* B : f->blocks) {
    Inst* t = B->term();
    if (!t || t->op != Op::CondBr)
      continue;
    Block *s0 = t->tgt[0], *s1 = t->tgt[1];
    if (s0 == s1 || s0 == B || s1 == B || s0->preds.n != 1 || s1->preds.n != 1)
      continue;
    late.resize(f->nextId);
    u32 n = 16;
    while (n < 2 * s1->insts.n)
      n *= 2;
    heads.assign(n, -1);
    ents.clear();
    // s1's candidates, more as their operands are hoisted
    auto offer = [&](Inst* j) {
      if (j->bb != s1 || !hoistable(j, s1) || (late[j->id] && ordered(j)))
        return;
      u64 h = hoistKey(j);
      ents.push(HEnt{h, j, heads[h & (n - 1)]});
      heads[h & (n - 1)] = (i32)ents.n - 1;
    };
    bool side = false;
    for (Inst* j : s1->insts) {
      late[j->id] = side;
      side |= effect(j);
    }
    for (Inst* j : s1->insts)
      offer(j);
    side = false;
    bool any = false;
    for (Inst* i : s0->insts) {
      if (i->dead)
        continue;
      bool now = side;
      side |= effect(i);
      if (!hoistable(i, s0) || (now && ordered(i)))
        continue;
      u64 h = hoistKey(i);
      Inst* j = nullptr;
      for (i32 e = heads[h & (n - 1)]; e >= 0 && !j; e = ents[e].next)
        if (ents[e].h == h && !ents[e].i->dead && sameOp(i, ents[e].i))
          j = ents[e].i;
      if (!j)
        continue;
      for (Inst* a : i->args)
        if (a->bb == s0)
          moveToEnd(a, B);
      moveToEnd(i, B);
      if (i->lowBits != j->lowBits)
        i->lowBits = 0;
      if (i->tc != j->tc)
        i->tc = TC_ANY;
      replace(j, i);
      any = true;
      for (u32 u = 0; u < i->users.n; u++)
        offer(i->users[u]);
    }
    if (!any)
      continue;
    u32 w = 0;
    for (Inst* i : s0->insts)
      if (i->bb == s0)
        s0->insts[w++] = i;
    s0->insts.resize(w);
  }
}

void Opt::sinkCommon() {
  if (f->blocks.n <= 1 && (!f->blocks.n || !f->blocks[0]->preds.n))
    return;
  bool haveDom = false;
  Vec<u32> idx;
  Vec<Inst*> cand;
  for (Block* J : f->blocks) {
    u32 np = J->preds.n;
    if (np < 2)
      continue;
    bool allBr = true;
    for (Block* P : J->preds) {
      Inst* t = P->term();
      if (P == J || !t || t->op != Op::Br || t->tgt[0] != J) {
        allBr = false;
        break;
      }
      if (!haveDom) {
        dominators();
        haveDom = true;
      }
      if (dominates(J, P)) {
        allBr = false;
        break;
      }
    }
    if (!allBr)
      continue;
    idx.resize(np);
    cand.resize(np);
    for (u32 k = 0; k < np; k++)
      idx[k] = J->preds[k]->insts.n - 1;
    u32 addedPhis = 0;
    const u32 maxPhis = 4;
    for (;;) {
      bool ok = true;
      for (u32 k = 0; k < np; k++) {
        Inst* x = nullptr;
        while (idx[k] > 0) {
          Inst* y = J->preds[k]->insts[--idx[k]];
          if (!y->dead && y->op != Op::DbgValue) {
            x = y;
            break;
          }
        }
        if (!x) {
          ok = false;
          break;
        }
        cand[k] = x;
      }
      if (!ok)
        break;
      Inst* ref = cand[0];
      bool isSt = ref->op == Op::Store && !ref->vol;
      bool isPureOp = !isSt && numberable(ref) && ref->args.n > 0 && !isVecTy(ref->ty) && !ref->vol &&
                      !(ref->op >= Op::DivS && ref->op <= Op::RemU);
      if (!isSt && !isPureOp)
        break;
      u32 na = ref->args.n;
      for (u32 k = 1; k < np && ok; k++) {
        Inst* x = cand[k];
        if (x->op != ref->op || x->ty != ref->ty || x->size != ref->size || x->sign != ref->sign ||
            x->imm != ref->imm || x->aux != ref->aux || x->vol != ref->vol || x->args.n != na) {
          ok = false;
          break;
        }
        for (u32 a = 0; a < na; a++)
          if (x->args[a]->ty != ref->args[a]->ty) {
            ok = false;
            break;
          }
      }
      if (!ok)
        break;
      Inst* phi = nullptr;
      if (isPureOp) {
        for (u32 k = 0; k < np; k++) {
          Inst* u = nullptr;
          for (Inst* usr : cand[k]->users) {
            if (usr->dead || usr->op == Op::DbgValue)
              continue;
            if (u) {
              u = nullptr;
              break;
            }
            u = usr;
          }
          if (!u || u->op != Op::Phi || u->bb != J || u->args[k] != cand[k]) {
            phi = nullptr;
            break;
          }
          u32 cnt = 0;
          for (Inst* pa : u->args)
            if (pa == cand[k])
              cnt++;
          if (cnt != 1) {
            phi = nullptr;
            break;
          }
          if (k == 0)
            phi = u;
          else if (u != phi) {
            phi = nullptr;
            break;
          }
        }
        if (!phi)
          break;
      }
      u8 argKind[4] = {};  // 0: same, 1: equal const, 2: needs phi
      u32 needPhis = 0;
      if (na > countof(argKind))
        break;
      for (u32 a = 0; a < na; a++) {
        bool allSame = true, allConst = ref->args[a]->op == Op::Const;
        for (u32 k = 1; k < np; k++) {
          Inst* v = cand[k]->args[a];
          if (v != ref->args[a])
            allSame = false;
          if (v->op != Op::Const || v->imm != ref->args[a]->imm || v->ty != ref->args[a]->ty)
            allConst = false;
        }
        if (allSame)
          argKind[a] = 0;
        else if (allConst)
          argKind[a] = 1;
        else {
          argKind[a] = 2;
          needPhis++;
        }
      }
      if ((isPureOp && needPhis > 1) || addedPhis + needPhis > maxPhis)
        break;
      u32 at = 0;
      while (at < J->insts.n && J->insts[at]->op == Op::Phi)
        at++;
      Inst* opArgs[4] = {};
      for (u32 a = 0; a < na; a++) {
        if (argKind[a] == 0) {
          opArgs[a] = ref->args[a];
        } else if (argKind[a] == 2) {
          Inst* p = insertAt(J, at++, Op::Phi, ref->args[a]->ty, ref->loc);
          for (u32 k = 0; k < np; k++)
            addArg(p, cand[k]->args[a]);
          opArgs[a] = p;
          addedPhis++;
        }
      }
      Inst* sunk = insertAt(J, at, ref->op, ref->ty, ref->loc);
      sunk->size = ref->size;
      sunk->sign = ref->sign;
      sunk->imm = ref->imm;
      sunk->aux = ref->aux;
      sunk->vol = ref->vol;
      sunk->tc = ref->tc;
      sunk->lowBits = ref->lowBits;
      sunk->ptr = ref->ptr;
      for (u32 k = 1; k < np; k++) {
        if (cand[k]->tc != sunk->tc)
          sunk->tc = TC_ANY;
        if (cand[k]->lowBits != sunk->lowBits)
          sunk->lowBits = 0;
        sunk->ptr &= cand[k]->ptr;
      }
      for (u32 a = 0; a < na; a++) {
        if (argKind[a] == 1)
          opArgs[a] = constBefore(sunk, ref->args[a]->imm, ref->args[a]->ty);
        addArg(sunk, opArgs[a]);
      }
      if (isPureOp)
        replace(phi, sunk);
      for (u32 k = 0; k < np; k++) {
        for (u32 m = cand[k]->users.n; m-- > 0;)
          if (cand[k]->users[m]->op == Op::DbgValue) {
            Inst* d = cand[k]->users[m];
            for (Inst* da : d->args)
              removeUser(da, d);
            d->args.clear();
          }
        kill(cand[k]);
      }
      changed = true;
    }
  }
}

void Opt::Repair::reset(u8 t) {
  ty = t;
  none = nullptr;
  dead = nullptr;
  u32 n = o.f->blocks.n;
  if (!numbered) {
    for (u32 k = 0; k < n; k++)
      o.f->blocks[k]->id = k;
    numbered = true;
  }
  if (end.n < n) {
    end.resize(n);
    phi.resize(n);
    endGen.resize(n);
    phiGen.resize(n);
    defGen.resize(n);
  }
  if (!++gen) {
    endGen.fill(0);
    phiGen.fill(0);
    defGen.fill(0);
    gen = 1;
  }
}

Inst* Opt::Repair::atEntry(Block* b) {
  u32 base = chain.n;
  Inst* v = nullptr;
  Block* at = b;
  while (at->preds.n == 1) {
    Block* p = at->preds[0];
    if (Inst* e = getEnd(p->id)) {
      v = e;
      break;
    }
    if (p == b || chain.n - base >= o.f->blocks.n) {
      if (dead)
        v = dead;
      else if (!none)
        fatal("internal: SSA repair without a reaching definition");
      else
        v = none;
      break;
    }
    chain.push(p);
    at = p;
  }
  if (!v && !at->preds.n) {
    if (dead && at != o.f->blocks[0])
      v = dead;
    else if (!none)
      fatal("internal: SSA repair without a reaching definition");
    else
      v = none;
  }
  if (!v) {
    Inst* ph = getPhi(at->id);
    if (!ph) {
      Inst* x = o.f->emitAt(at, 0, Op::Phi, ty, at->insts.n ? at->insts[0]->loc : Loc());
      setPhi(at->id, x);
      if (!isDef(at->id))
        setEnd(at->id, x);
      for (Block* p : at->preds)
        addArg(x, atEnd(p));
      ph = x;
    }
    v = ph;
  }
  for (u32 k = base; k < chain.n; k++)
    setEnd(chain[k]->id, v);
  chain.n = base;
  if (at != b && !isDef(b->id) && b->preds.n == 1)
    setEnd(b->id, v);
  return v;
}

RIVR_NOINLINE void Opt::Repair::rewrite(Inst* v, const Vec<u8>* skip) {
  us.clear();
  if (seen.n < o.f->nextId)
    seen.resize(o.f->nextId);
  if (!++seenGen) {
    seen.fill(0);
    seenGen = 1;
  }
  for (Inst* u : v->users)
    if ((!skip || u->bb->id >= skip->n || !(*skip)[u->bb->id]) && seen[u->id] != seenGen) {
      seen[u->id] = seenGen;
      us.push(u);
    }
  if (v->op == Op::Const) {
    if (v->bb == o.f->blocks[0])
      return;
    Inst* c = nullptr;
    auto entryConst = [&]() -> Inst* {
      if (!c) {
        Block* e = o.f->blocks[0];
        u32 at = 0;
        while (at < e->insts.n && (e->insts[at]->op == Op::Arg || e->insts[at]->op == Op::Slot))
          at++;
        c = o.insertAt(e, at, Op::Const, v->ty, v->loc);
        c->imm = v->imm;
      }
      return c;
    };
    for (Inst* u : us) {
      if (u->dead)
        continue;
      if (u->op == Op::Phi) {
        for (u32 k = 0; k < u->args.n; k++)
          if (u->args[k] == v)
            o.setArg(u, k, entryConst());
      } else if (!isDef(u->bb->id)) {
        o.swapArg(u, v, entryConst());
      }
    }
    return;
  }
  for (Inst* u : us) {
    if (u->dead || u->op == Op::Phi)
      continue;
    if (isDef(u->bb->id))
      continue;
    Inst* r = atEntry(u->bb);
    if (r != v)
      o.swapArg(u, v, r);
  }
  for (Inst* u : us) {
    if (u->dead || u->op != Op::Phi || getPhi(u->bb->id) == u)
      continue;
    for (u32 k = 0; k < u->args.n; k++) {
      if (u->args[k] != v)
        continue;
      Inst* r = atEnd(u->bb->preds[k]);
      if (r != v)
        o.setArg(u, k, r);
    }
  }
}

// every operand v of u becomes r
void Opt::swapArg(Inst* u, Inst* v, Inst* r) {
  for (u32 k = 0; k < u->args.n; k++)
    if (u->args[k] == v)
      setArg(u, k, r);
}

// --- jump threading ---

// The value x of block T on the edge from its k-th predecessor p, when
// known: a constant, or p's own branch condition, which the edge decides
// (exact for compares, else only nonzero).
bool Opt::edgeValue(Block* T, u32 k, Inst* x, i64& v, bool& exact, u32 depth) {
  Block* p = T->preds[k];
  exact = true;
  if (isC(x) && !isFloatTy(x->ty)) {
    v = x->imm;
    return true;
  }
  if (x->bb != T || depth > 4)
    return false;
  if (x->op == Op::Phi) {
    Inst* a = x->args[k];
    if (isC(a) && !isFloatTy(a->ty)) {
      v = a->imm;
      return true;
    }
    Inst* t = p->term();
    if (t && t->op == Op::CondBr && t->args[0] == a && t->tgt[0] != t->tgt[1]) {
      v = t->tgt[0] == T ? 1 : 0;
      exact = !v || isCmp(a->op) || isFCmp(a->op);
      return true;
    }
    return false;
  }
  if (!binary(x->op) || x->op == Op::RotL || x->op == Op::RotR || isFloatTy(x->args[0]->ty))
    return false;
  i64 a, b;
  bool ea, eb;
  if (!edgeValue(T, k, x->args[0], a, ea, depth + 1) || !edgeValue(T, k, x->args[1], b, eb, depth + 1) || !ea || !eb)
    return false;
  return foldBinary(x->op, x->args[0]->ty, a, b, M.wordBits, v, (u32)x->imm);
}

// facts on the edge from T's k-th predecessor: its branch, then those at
// the entry of each dominator reached through a single conditional edge
void Opt::edgeFacts(Block* T, u32 k, Vec<Fact>& fs) {
  Block* p = T->preds[k];
  Inst* t = p->term();
  if (t && t->op == Op::CondBr && t->tgt[0] != t->tgt[1])
    fs.push(Fact{t->args[0], t->tgt[0] == T});
  factsAt(p, fs);
}

// facts at b's entry: the branches into each dominator entered over a
// single conditional edge (current dominators)
void Opt::factsAt(Block* b, Vec<Fact>& fs) {
  for (u32 d = 0; d < 16 && b != f->blocks[0] && b->id < idom.n && f->blocks[b->id] == b; d++) {
    if (b->preds.n == 1) {
      Inst* q = b->preds[0]->term();
      if (q && q->op == Op::CondBr && q->tgt[0] != q->tgt[1])
        fs.push(Fact{q->args[0], q->tgt[0] == b});
    }
    i32 id = idom[b->id];
    if (id < 0 || id == (i32)b->id)
      break;
    b = f->blocks[(u32)id];
  }
}

// x op c with x not constant: x, c and whether the operands were swapped
bool Opt::cmpConst(Op op, Inst* a0, Inst* a1, Inst*& x, i64& c, bool& swapped) {
  if (!isCmp(op))
    return false;
  swapped = isC(a0);
  x = swapped ? a1 : a0;
  Inst* k = swapped ? a0 : a1;
  if (!isC(k) || isC(x) || isFloatTy(k->ty))
    return false;
  c = k->imm;
  return true;
}

// whether x (op) c holds for x = v, all values in the compare's width
bool Opt::holds(Op op, bool swapped, i64 v, i64 c) {
  i64 a = swapped ? c : v, b = swapped ? v : c;
  switch (op) {
  case Op::Eq: return a == b;
  case Op::Ne: return a != b;
  case Op::LtS: return a < b;
  case Op::LeS: return a <= b;
  case Op::LtU: return (u64)a < (u64)b;
  default: return (u64)a <= (u64)b;
  }
}

// the outcome of compare q on the edge into T from its k-th predecessor
bool Opt::edgeDecides(Block* T, u32 k, Inst* q, i64& out) {
  if (q->args.n != 2)
    return false;
  scrFacts.clear();
  edgeFacts(T, k, scrFacts);
  Inst *a0 = q->args[0], *a1 = q->args[1];
  if (a0->op == Op::Phi && a0->bb == T)
    a0 = a0->args[k];
  if (a1->op == Op::Phi && a1->bb == T)
    a1 = a1->args[k];
  return decides(scrFacts, q->op, a0, a1, (u32)q->imm, out);
}

// the outcome of compare op a0, a1 (imm 32: of the low 32 bits) under fs
RIVR_NOINLINE bool Opt::decides(const Fact* fp, u32 nf, Op op, Inst* a0, Inst* a1, u32 imm, i64& out, bool rev) {
  if (!nf)
    return false;
  if (rev) {
    for (u32 fi = nf; fi-- > 0;) {
      const Fact& F = fp[fi];
      if (F.c->op == op && F.c->imm == imm && F.c->args.n == 2 && F.c->args[0] == a0 && F.c->args[1] == a1) {
        out = F.v;
        return true;
      }
    }
  } else {
    for (u32 fi = 0; fi < nf; fi++) {
      const Fact& F = fp[fi];
      if (F.c->op == op && F.c->imm == imm && F.c->args.n == 2 && F.c->args[0] == a0 && F.c->args[1] == a1) {
        out = F.v;
        return true;
      }
    }
  }
  if (isCmp(op)) {
    u32 w = imm == 32 ? 32 : M.wordBits;
    auto relMask = [](Op o, bool sw, bool v) -> u8 {
      u8 m = o == Op::Eq ? 2 : o == Op::Ne                  ? 5
                           : (o == Op::LtS || o == Op::LtU) ? 1
                                                            : 3;
      if (sw)
        m = (u8)((m & 2) | ((m & 1) << 2) | ((m & 4) >> 2));
      return v ? m : (u8)(m ^ 7);
    };
    u8 sm = 7, um = 7;
    for (u32 fi = 0; fi < nf; fi++) {
      const Fact& F = fp[fi];
      if (!isCmp(F.c->op) || F.c->args.n != 2 || (F.c->imm == 32 ? 32u : M.wordBits) != w)
        continue;
      bool sw;
      if (F.c->args[0] == a0 && F.c->args[1] == a1)
        sw = false;
      else if (F.c->args[0] == a1 && F.c->args[1] == a0)
        sw = true;
      else
        continue;
      u8 m = relMask(F.c->op, sw, F.v);
      if (F.c->op == Op::Eq || F.c->op == Op::Ne) {
        sm &= m;
        um &= m;
      } else if (F.c->op == Op::LtS || F.c->op == Op::LeS) {
        sm &= m;
      } else {
        um &= m;
      }
      if (!(sm & 2))
        um &= 5;
      else if (sm == 2)
        um &= 2;
      if (!(um & 2))
        sm &= 5;
      else if (um == 2)
        sm &= 2;
    }
    if (!sm || !um)
      return false;
    u8 qm = relMask(op, false, true);
    u8 dom = (op == Op::LtU || op == Op::LeU) ? um : sm;
    if ((dom & qm) == dom) {
      out = 1;
      return true;
    }
    if (!(dom & qm)) {
      out = 0;
      return true;
    }
  }
  Inst* x;
  i64 c;
  bool sw;
  if (!cmpConst(op, a0, a1, x, c, sw))
    return false;
  u32 w = imm == 32 ? 32 : M.wordBits;
  u64 mask = w >= 64 ? ~0ull : (1ull << w) - 1;
  auto sx = [&](i64 v) { return w >= 64 ? v : (i64)((u64)v << (64 - w)) >> (64 - w); };
  Known K{w >= 64 ? INT64_MIN : -(1ll << (w - 1)), w >= 64 ? INT64_MAX : (1ll << (w - 1)) - 1, 0, mask, {}, 0};
  for (u32 fi = 0; fi < nf; fi++) {
    const Fact& F = fp[fi];
    Inst* y;
    i64 d;
    bool fsw;
    if (F.c->args.n != 2 || !cmpConst(F.c->op, F.c->args[0], F.c->args[1], y, d, fsw) || y != x ||
        (F.c->imm == 32 ? 32u : M.wordBits) != w)
      continue;
    Op o = F.c->op;
    bool v = F.v;
    // normalized to x o d, true when v
    if (fsw && o != Op::Eq && o != Op::Ne) {
      // d < x is !(x <= d), d <= x is !(x < d)
      o = o == Op::LtS ? Op::LeS : o == Op::LeS ? Op::LtS
                               : o == Op::LtU   ? Op::LeU
                                                : Op::LtU;
      v = !v;
    }
    if (o == Op::Ne) {
      o = Op::Eq;
      v = !v;
    }
    i64 s = sx(d);
    u64 u = (u64)d & mask;
    // an edge no execution takes: nothing to decide
    if ((o == Op::LtS && v && s == sx((i64)(mask ^ (mask >> 1)))) || (o == Op::LeS && !v && s == (i64)(mask >> 1)) ||
        (o == Op::LtU && v && !u) || (o == Op::LeU && !v && u == mask))
      return false;
    switch (o) {
    case Op::Eq:
      if (v) {
        K.slo = std::max(K.slo, s);
        K.shi = std::min(K.shi, s);
        K.ulo = std::max(K.ulo, u);
        K.uhi = std::min(K.uhi, u);
      } else if (K.nNe < countof(K.ne))
        K.ne[K.nNe++] = s;
      break;
    case Op::LtS:  // x < s, or x >= s
      if (v)
        K.shi = std::min(K.shi, s - 1);
      else
        K.slo = std::max(K.slo, s);
      break;
    case Op::LeS:
      if (v)
        K.shi = std::min(K.shi, s);
      else
        K.slo = std::max(K.slo, s + 1);
      break;
    case Op::LtU:
      if (v)
        K.uhi = std::min(K.uhi, u - 1);
      else
        K.ulo = std::max(K.ulo, u);
      break;
    default:
      if (v)
        K.uhi = std::min(K.uhi, u);
      else
        K.ulo = std::max(K.ulo, u + 1);
      break;
    }
  }
  if (K.slo > K.shi || K.ulo > K.uhi)
    return false;
  auto trim = [&](auto& lo, auto& hi, auto v) {
    if (v == lo)
      return lo == hi ? -1 : (++lo, 1);
    if (v == hi)
      return (--hi, 1);
    return 0;
  };
  for (bool prog = K.nNe != 0; prog;) {
    prog = false;
    for (u32 q = 0; q < K.nNe; q++) {
      i64 e = K.ne[q];
      int a = trim(K.ulo, K.uhi, (u64)e & mask), b = trim(K.slo, K.shi, e);
      if (a < 0 || b < 0)
        return false;
      prog |= a > 0 || b > 0;
    }
  }
  // the non-negative parts of both views agree
  if (K.slo >= 0) {
    K.ulo = std::max(K.ulo, (u64)K.slo);
    K.uhi = std::min(K.uhi, (u64)K.shi);
  }
  if (K.uhi <= (mask >> 1)) {
    K.slo = std::max(K.slo, (i64)K.ulo);
    K.shi = std::min(K.shi, (i64)K.uhi);
  }
  if (K.slo > K.shi || K.ulo > K.uhi)
    return false;
  Op o = op;
  bool sgn = o == Op::LtS || o == Op::LeS;
  i64 cs = sgn ? sx(c) : (i64)((u64)c & mask);
  if (o == Op::Eq || o == Op::Ne) {
    i64 s = sx(c);
    u64 u = (u64)c & mask;
    bool never = s < K.slo || s > K.shi || u < K.ulo || u > K.uhi;
    for (u32 q = 0; q < K.nNe; q++)
      never |= K.ne[q] == s;
    if (never) {
      out = o == Op::Ne;
      return true;
    }
    if (K.slo == K.shi) {
      out = (o == Op::Eq) == (K.slo == s);
      return true;
    }
    return false;
  }
  // monotone in x: decided where both ends of the range agree
  bool lo = sgn ? holds(o, sw, K.slo, cs) : holds(o, sw, (i64)K.ulo, cs);
  bool hi = sgn ? holds(o, sw, K.shi, cs) : holds(o, sw, (i64)K.uhi, cs);
  if (lo != hi)
    return false;
  out = lo;
  return true;
}

// A branch or select whose condition the branches into its block's
// dominators decide (factsAt: the edge dominates it) takes the known
// value, so a loop's test of an invariant its guard tested folds.
void Opt::dominatingConditions() {
  if (f->blocks.n <= 1)
    return;
  if (domCondEpoch == irEpoch && domCondCfgEpoch == f->cfgEpoch)
    return;
  u64 e0 = irEpoch, c0 = f->cfgEpoch;
  dominators();
  if (!rpo.n)
    return;
  struct Frame {
    i32 nextKid;
    u32 stackMark;
    u32 eqMark;
  };
  struct EqFact {
    u32 id;
    i32 prev;
    i64 v;
  };
  static Vec<Frame> dfs;
  static Vec<u32> depthStart;
  static Vec<EqFact> eqs;
  static Vec<i32> eqSlot;
  static Vec<u32> factCnt;
  dfs.clear();
  depthStart.clear();
  eqs.clear();
  Vec<Fact>& fs = scrFacts;
  fs.clear();
  u32 maxId = f->nextId;
  if (eqSlot.n < maxId) {
    u32 old = eqSlot.n;
    eqSlot.resize(maxId);
    for (u32 k = old; k < maxId; k++)
      eqSlot.p[k] = -1;
  }
  if (factCnt.n < maxId) {
    u32 old = factCnt.n;
    factCnt.resize(maxId);
    memset(factCnt.p + old, 0, (size_t)(maxId - old) * sizeof(u32));
  }
  i32* eqSlotP = eqSlot.p;
  u32* factCntP = factCnt.p;
  auto pushEq = [&](Inst* x, i64 v) {
    if (x->id < maxId) {
      eqs.push(EqFact{x->id, eqSlotP[x->id], v});
      eqSlotP[x->id] = (i32)eqs.n - 1;
    }
  };
  auto pushFact = [&](Inst* c, bool v) {
    fs.push(Fact{c, v});
    if (c->id < maxId)
      factCntP[c->id]++;
    if (c->args.n == 2) {
      if (!isC(c->args[0]) && c->args[0]->id < maxId)
        factCntP[c->args[0]->id]++;
      if (!isC(c->args[1]) && c->args[1]->id < maxId)
        factCntP[c->args[1]->id]++;
    }
  };
  auto popFacts = [&](u32 mark) {
    while (fs.n > mark) {
      Inst* c = fs.back().c;
      fs.pop();
      if (c->id < maxId)
        factCntP[c->id]--;
      if (c->args.n == 2) {
        if (!isC(c->args[0]) && c->args[0]->id < maxId)
          factCntP[c->args[0]->id]--;
        if (!isC(c->args[1]) && c->args[1]->id < maxId)
          factCntP[c->args[1]->id]--;
      }
    }
  };
  auto popEqs = [&](u32 mark) {
    while (eqs.n > mark) {
      EqFact e = eqs.back();
      eqs.pop();
      eqSlotP[e.id] = e.prev;
    }
  };
  auto hasFact = [&](Inst* x) { return x->id < maxId && factCntP[x->id] != 0; };
  auto enter = [&](Block* b) {
    u32 d = dfs.n;
    u32 mark = fs.n;
    u32 eqMark = eqs.n;
    depthStart.push(mark);
    if (d > 0 && b->preds.n) {
      Block* p = nullptr;
      bool uniq = true;
      for (Block* pr : b->preds) {
        if (order[pr->id] < 0 || dominates(b, pr))
          continue;
        if (p) {
          uniq = false;
          break;
        }
        p = pr;
      }
      Inst* q = uniq && p ? p->term() : nullptr;
      if (q && q->op == Op::CondBr && q->tgt[0] != q->tgt[1]) {
        auto recordCond = [&](auto&& self, Inst* cond, bool taken, u32 depth) -> void {
          if (cond->dead || cond->ty != IT_W || isC(cond))
            return;
          pushFact(cond, taken);
          if (!taken || boundsTo(cond, 4).isBool())
            pushEq(cond, taken ? 1 : 0);
          if (!cond->imm && ((cond->op == Op::Eq && taken) || (cond->op == Op::Ne && !taken)) &&
              cond->args.n == 2 && cond->args[0]->ty == IT_W) {
            Inst *x = isC(cond->args[0]) ? cond->args[1] : cond->args[0],
                 *k = isC(cond->args[0]) ? cond->args[0] : cond->args[1];
            if (!isC(x) && isC(k))
              pushEq(x, k->imm);
          }
          if (depth < 4 && cond->args.n == 2 && ((!taken && cond->op == Op::Or) || (taken && cond->op == Op::And))) {
            self(self, cond->args[0], taken, depth + 1);
            self(self, cond->args[1], taken, depth + 1);
          }
        };
        recordCond(recordCond, q->args[0], q->tgt[0] == b, 0);
      } else if (q && q->op == Op::Switch && q->args.n > 1 && q->args[0]->ty == IT_W && !isC(q->args[0]) &&
                 p->succs.n && p->succs[0] != b) {
        u32 hits = 0, hit = 0;
        for (u32 si = 1; si < p->succs.n && si < q->args.n; si++)
          if (p->succs[si] == b) {
            hits++;
            hit = si;
          }
        if (hits == 1 && isC(q->args[hit]))
          pushEq(q->args[0], q->args[hit]->imm);
      }
    }
    u32 lo = d > 16 ? depthStart[d - 15] : 0;
    const Fact* fp = fs.p + lo;
    u32 nf = fs.n - lo;
    for (u32 j = 0; j < b->insts.n; j++) {
      Inst* i = b->insts[j];
      if (i->dead || !i->args.n)
        continue;
      if (eqs.n && i->op != Op::Phi && i->op != Op::DbgValue && i->op != Op::BuildError) {
        for (u32 ai = 0; ai < i->args.n; ai++) {
          Inst* a = i->args[ai];
          if (a->ty != IT_W || isC(a) || a->id >= maxId)
            continue;
          i32 ei = eqSlotP[a->id];
          if (ei >= 0) {
            setArg(i, ai, constBefore(i, eqs.p[ei].v, IT_W));
            changed = true;
            j++;
          }
        }
      }
      bool div = false, nonNeg = false, ucmp = false, cmp = false, cz = false;
      switch (i->op) {
      case Op::DivS:
      case Op::RemS:
        div = isC(i->args[1]) && (i->imm == 32 ? (i32)i->args[1]->imm > 0 : i->args[1]->imm > 0);
        if (!div)
          continue;
        break;
      case Op::ShrA:
      case Op::Abs:
        if (i->ty != IT_W)
          continue;
        nonNeg = true;
        break;
      case Op::IToF:
        if (i->sign || i->args.n != 1 || i->args[0]->ty != IT_W)
          continue;
        nonNeg = true;
        break;
      case Op::LtU:
      case Op::LeU:
        if (i->args.n != 2 || i->args[0]->ty != IT_W)
          continue;
        ucmp = cmp = true;
        break;
      case Op::Eq:
      case Op::Ne:
      case Op::LtS:
      case Op::LeS:
        if (i->args.n != 2 || i->args[0]->ty != IT_W)
          continue;
        cmp = true;
        break;
      case Op::Clz:
      case Op::Ctz:
        if (i->sign || i->ty != IT_W)
          continue;
        cz = true;
        break;
      case Op::CondBr:
        if (i->tgt[0] == i->tgt[1] || isC(i->args[0]))
          continue;
        break;
      case Op::Select:
        if (isC(i->args[0]))
          continue;
        break;
      default: continue;
      }
      if (cz) {
        Inst* a = i->args[0];
        u64 mask = i->imm >= 64 ? ~0ull : (1ull << i->imm) - 1;
        bool nz = a->op == Op::Or && a->args.n == 2 &&
                  ((isC(a->args[0]) && ((u64)a->args[0]->imm & mask)) ||
                   (isC(a->args[1]) && ((u64)a->args[1]->imm & mask)));
        if (!nz && nf && hasFact(a) && (i->imm == 32 || (u32)i->imm == M.wordBits)) {
          Inst zero{};
          zero.op = Op::Const;
          zero.ty = IT_W;
          i64 v = 0;
          u32 w = i->imm == 32 ? 32u : 0u;
          nz = decides(fp, nf, Op::Ne, a, &zero, w, v, true) && v;
        }
        if (nz) {
          i->sign = true;
          changed = true;
        }
        continue;
      }
      if (ucmp) {
        Inst* sum;
        i64 k, v = 0;
        bool sw;
        if (cmpConst(i->op, i->args[0], i->args[1], sum, k, sw)) {
          // unsigned compare of zext_n(x) against c < 2^(n-1) (or <= 2^(n-1) for
          // strict z < c / c <= z) matches x directly when x is sign-extended from n bits
          if (!i->imm && sum->op == Op::ZExt && sum->imm > 0 && (u32)sum->imm < M.wordBits &&
              extendedFrom(sum->args[0], (u32)sum->imm, true)) {
            u64 ku = (u64)k & wmask(), half = 1ull << (sum->imm - 1);
            bool strict = (i->op == Op::LtU && !sw) || (i->op == Op::LeU && sw);
            if (strict ? ku <= half : ku < half) {
              setArg(i, sw ? 1 : 0, sum->args[0]);
              changed = true;
            }
          } else if (nf && (sum->op == Op::Add || sum->op == Op::Sub) && sum->ty == IT_W &&
                     (!sum->imm || (i->imm == 32 && sum->imm == 32))) {
            Inst* x = sum->op == Op::Add && isC(sum->args[0]) ? sum->args[1]
                      : isC(sum->args[1])                     ? sum->args[0]
                                                              : nullptr;
            if (x && !isC(x) && hasFact(x)) {
              i64 c = (x == sum->args[0] ? sum->args[1] : sum->args[0])->imm;
              u64 mask = i->imm == 32 ? 0xffffffffull : wmask();
              u64 lo2 = (sum->op == Op::Add ? 0ull - (u64)c : (u64)c) & mask, ku = (u64)k & mask;
              Inst loK{};
              loK.op = Op::Const, loK.ty = IT_W, loK.imm = (i64)lo2;
              if (lo2 && ku <= mask - lo2 && decides(fp, nf, Op::LtU, x, &loK, (u32)i->imm, v, true) && !v) {
                setArg(i, sw ? 1 : 0, x);
                setArg(i, sw ? 0 : 1, constBefore(i, canonW((i64)(lo2 + ku), M.wordBits), IT_W));
                changed = true;
                j++;
              }
            }
          }
        }
      }
      if (!nf)
        continue;
      if (cmp) {
        if (!hasFact(i->args[0]) && !hasFact(i->args[1]))
          continue;
        i64 v = 0;
        if (decides(fp, nf, i->op, i->args[0], i->args[1], (u32)i->imm, v, true)) {
          toConst(i, v, IT_W);
          changed = true;
        }
        continue;
      }
      if (div) {
        if (!hasFact(i->args[0]))
          continue;
        Inst zero{};
        zero.op = Op::Const;
        zero.ty = IT_W;
        i64 v = 0;
        if (decides(fp, nf, Op::LtS, i->args[0], &zero, (u32)i->imm, v, true) && !v) {
          i->op = i->op == Op::DivS ? Op::DivU : Op::RemU;
          changed = true;
        }
        continue;
      }
      if (nonNeg) {
        if (!hasFact(i->args[0]))
          continue;
        Inst zero{};
        zero.op = Op::Const;
        zero.ty = IT_W;
        i64 v = 0;
        if (decides(fp, nf, Op::LtS, i->args[0], &zero, 0, v, true) && !v) {
          if (i->op == Op::ShrA)
            i->op = Op::ShrL;
          else if (i->op == Op::IToF)
            i->sign = true;
          else
            replace(i, i->args[0]);
          changed = true;
        }
        continue;
      }
      Inst* c = i->args[0];
      i64 v = 0;
      bool known = false;
      if (hasFact(c)) {
        for (u32 fi = 0; fi < nf; fi++)
          if (fp[fi].c == c) {
            v = fp[fi].v;
            known = true;
            break;
          }
      }
      if (!known && !(isCmp(c->op) && (hasFact(c->args[0]) || hasFact(c->args[1])) &&
                      decides(fp, nf, c->op, c->args[0], c->args[1], (u32)c->imm, v, true)))
        continue;
      setArg(i, 0, constBefore(i, v, IT_W));
      changed = true;
      j++;
    }
    dfs.push(Frame{firstKid[b->id], mark, eqMark});
  };
  enter(rpo[0]);
  while (dfs.n) {
    i32 kid = dfs.back().nextKid;
    if (kid >= 0) {
      dfs.back().nextKid = nextSib[(u32)kid];
      enter(f->blocks[(u32)kid]);
    } else {
      popFacts(dfs.back().stackMark);
      popEqs(dfs.back().eqMark);
      depthStart.pop();
      dfs.pop();
    }
  }
  trimScratchVec(dfs);
  trimScratchVec(depthStart);
  trimScratchVec(eqs);
  if (eqSlot.cap > 65536)
    eqSlot.reset();
  if (factCnt.cap > 65536)
    factCnt.reset();
  if (irEpoch == e0 && f->cfgEpoch == c0) {
    domCondEpoch = e0;
    domCondCfgEpoch = c0;
  }
}

void Opt::thread() {
  if (f->blocks.n <= 1)
    return;
  if (threadBudget < 0) {
    threadBudget = 0;
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        threadBudget += !i->dead && i->op != Op::DbgValue;
    threadBudget = 16 + threadBudget / 8;
  }
  bool domDirty = true;
  auto needDom = [&]() {
    if (domDirty) {
      dominators();
      domDirty = false;
    }
  };
  struct ThreadPlan {
    Block *T, *p, *S;
  };
  Vec<ThreadPlan> plans;
  for (u32 bi = 0; bi < f->blocks.n; bi++) {
    Block* T = f->blocks[bi];
    Inst* t = T->term();
    if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1] || T == f->blocks[0])
      continue;
    bool ok = true;
    u32 ops = 0, maxOps = M.size >= 2 ? 0 : M.size ? 1
                                                   : 4;
    for (Inst* i : T->insts) {
      if (i->dead || i == t || i->op == Op::Phi || i->op == Op::DbgValue)
        continue;
      if (!numberable(i) || ++ops > maxOps) {
        ok = false;
        break;
      }
    }
    if (!ok)
      continue;
    bool headerChecked = false;
    auto isHeader = [&]() {
      if (!headerChecked) {
        needDom();
        headerChecked = true;
        for (Block* p : T->preds)
          if (order[p->id] >= 0 && dominates(T, p))
            return true;
      }
      return false;
    };
    for (u32 k = T->preds.n; k-- > 0;) {
      Block* p = T->preds[k];
      Inst* pt = p->term();
      if (!pt || (hasTgt(pt->op) && pt->tgt[0] == pt->tgt[1]) || p == T)
        continue;
      i64 v;
      bool exact;
      if (!edgeValue(T, k, t->args[0], v, exact, 0)) {
        if (threadBudget < (i32)ops || t->args[0]->args.n != 2)
          continue;
        if (isHeader())
          break;
        needDom();
        if (!edgeDecides(T, k, t->args[0], v))
          continue;
        threadBudget -= (i32)ops + 1;
      } else if (isHeader())
        break;
      plans.push(ThreadPlan{T, p, t->tgt[v ? 0 : 1]});
    }
  }
  bool threaded = false;
  for (ThreadPlan& pl : plans) {
    Block *T = pl.T, *p = pl.p, *S = pl.S;
    u32 k = UINT32_MAX;
    for (u32 i = 0; i < T->preds.n; i++)
      if (T->preds[i] == p) {
        k = i;
        break;
      }
    if (k == UINT32_MAX)
      continue;
    Inst* pt = p->term();
    if (!pt || (hasTgt(pt->op) && pt->tgt[0] == pt->tgt[1]) || p == T)
      continue;
    bool hasTS = false;
    for (Block* sp : S->preds)
      if (sp == T) {
        hasTS = true;
        break;
      }
    if (!hasTS)
      continue;
    threadEdge(T, k, S);
    threaded = true;
    changed = true;
  }
  if (threaded)
    domDirty = true;
}

void Opt::threadEdge(Block* T, u32 k, Block* S) {
  Block* p = T->preds[k];
  Block* Tp = f->newBlock(true, false);
  if (!++stamp) {
    seenAt.fill(0);
    fedAt.fill(0);
    stamp = 1;
  }
  u32 mark = stamp;
  Vec<Inst*>& map = scrInsts;
  if (map.n < f->nextId)
    map.resize(f->nextId);
  if (seenAt.n < f->nextId)
    seenAt.resize(f->nextId);
  auto has = [&](u32 id) { return id < seenAt.n && seenAt[id] == mark; };
  for (Inst* i : T->insts)
    if (!i->dead && i->op == Op::Phi) {
      seenAt[i->id] = mark;
      map[i->id] = i->args[k];
    }
  auto mapped = [&](Inst* a) { return has(a->id) && a->bb == T ? map[a->id] : a; };
  for (Inst* i : T->insts) {
    if (i->dead || i->op == Op::Phi || i == T->term())
      continue;
    Inst* c = f->newInst(i->op, i->ty, Tp, i->loc);
    irCopyMeta(c, i);
    c->imm = i->imm;
    for (Inst* a : i->args)
      addArg(c, mapped(a));
    Tp->insts.push(c);
    seenAt[i->id] = mark;
    map[i->id] = c;
  }
  Inst* j = f->newInst(Op::Br, IT_VOID, Tp, T->term()->loc);
  j->tgt[0] = S;
  Tp->insts.push(j);
  // S's phis take the values that came from T
  u32 ts = 0;
  while (S->preds[ts] != T)
    ts++;
  for (Inst* x : S->insts)
    if (!x->dead && x->op == Op::Phi)
      addArg(x, mapped(x->args[ts]));
  S->preds.push(Tp);
  Tp->succs.push(S);
  // p's edge moves from T to Tp
  moveEdge(f, p, T, Tp);
  u32 at = 0;
  while (f->blocks[at] != p)
    at++;
  f->blocks.insert(at + 1, Tp);
  // T without a way in left: so is what only it reached, whose edges go
  // before the repair walks predecessors
  if (!T->preds.n)
    cutUnreachable(f);
  // T's values now also come from Tp
  Repair r(*this);
  for (Inst* i : T->insts) {
    if (i->dead || i == T->term() || !has(i->id) || !map[i->id])
      continue;
    bool outside = false;
    for (Inst* u : i->users)
      outside |= u->op != Op::DbgValue && u->bb != T;
    if (!outside) {
      for (u32 q = i->users.n; q-- > 0;)
        if (i->users[q]->op == Op::DbgValue && i->users[q]->bb != T)
          clearDbg(i->users[q]);
      continue;
    }
    r.reset(i->ty);
    r.dead = i;  // uses in blocks left unreachable
    r.define(T, i);
    r.define(Tp, map[i->id]);
    r.rewrite(i);
  }
}

RIVR_NOINLINE bool Opt::dfaKnown(DfaPath& d, Inst* x, i64& v) {
  if (isC(x) && !isFloatTy(x->ty)) {
    v = x->imm;
    return true;
  }
  if (x->id < d.known.n && d.known[x->id]) {
    v = d.val[x->id];
    return true;
  }
  if (x == d.state && !d.stateGone) {
    v = d.stateV;
    return true;
  }
  return false;
}

void Opt::dfaSet(DfaPath& d, Inst* x, i64 v) {
  d.val[x->id] = v;
  d.known[x->id] = 1;
  d.setVals.push(x);
}

// the path continues into b from 'from'; true once the switch X is decided
RIVR_NOINLINE bool Opt::dfaSearch(DfaPath& d, Block* from, Block* b, Block* X) {
  if (d.self && d.canReachX[b->id] != d.reachGen)
    return false;
  if (d.on[b->id] || d.blocks.n >= DFA_PATH)
    return false;
  u32 pk = 0, edges = 0;
  for (u32 k = 0; k < b->preds.n; k++)
    if (b->preds[k] == from) {
      if (!edges)
        pk = k;
      edges++;
    }
  if (edges != 1)
    return false;
  d.blocks.push(b);
  d.on[b->id] = 1;
  u32 setMark = d.setVals.n;
  u32 added = 0;
  bool ok = true, gone = false;
  for (Inst* i : b->insts) {
    if (i->dead || i->op == Op::DbgValue)
      continue;
    if (isVecTy(i->ty) || i->op == Op::VLen) {
      ok = false;
      break;
    }
    i64 a, c, r;
    if (i->op == Op::Phi) {
      if (i->ty == IT_W && dfaKnown(d, i->args[pk], a))
        dfaSet(d, i, a);
      else if (i == d.state && !d.stateGone)
        gone = d.stateGone = true;
      continue;
    }
    if (i == b->term() || isC(i))
      continue;
    if (i->ty == IT_W && !(i->args.n && isFloatTy(i->args[0]->ty))) {
      if (binary(i->op) && dfaKnown(d, i->args[0], a) && dfaKnown(d, i->args[1], c) &&
          foldBinary(i->op, i->args[0]->ty, a, c, M.wordBits, r, (u32)i->imm)) {
        dfaSet(d, i, r);
        continue;
      }
      if (unary(i->op) && dfaKnown(d, i->args[0], a) && foldUnary(i->op, i->ty, i->args[0]->ty, a, i->imm, i->sign, M.wordBits, r)) {
        dfaSet(d, i, r);
        continue;
      }
      if (i->op == Op::Select && dfaKnown(d, i->args[0], a) && dfaKnown(d, i->args[a ? 1 : 2], r)) {
        dfaSet(d, i, r);
        continue;
      }
    }
    added++;
  }
  d.insts += added;
  Inst* t = b->term();
  i64 c;
  if (ok && d.insts <= DFA_INSTS && t) {
    if (b == X) {
      if (dfaKnown(d, t->args[0], c) && (!d.self || decided(t, c) == d.blocks[0])) {
        d.target = decided(t, c);
        return true;
      }
    } else if (t->op == Op::Br) {
      if (dfaSearch(d, b, t->tgt[0], X))
        return true;
    } else if (t->op == Op::CondBr || t->op == Op::Switch) {
      if (dfaKnown(d, t->args[0], c)) {
        Block* to = decided(t, c);
        if (dfaSearch(d, b, to, X))
          return true;
        if (!d.self && t->op == Op::CondBr && !d.on[to->id]) {
          d.target = to;
          return true;
        }
      } else if (t->op == Op::CondBr && t->tgt[0] != t->tgt[1]) {
        if (dfaSearch(d, b, t->tgt[0], X) || dfaSearch(d, b, t->tgt[1], X))
          return true;
      }
    }
  }
  d.insts -= added;
  if (gone)
    d.stateGone = false;
  for (u32 k = setMark; k < d.setVals.n; k++)
    d.known[d.setVals[k]->id] = 0;
  d.setVals.resize(setMark);
  d.on[b->id] = 0;
  d.blocks.pop();
  return false;
}

// P's edge into the path goes to a copy of it ending in a jump to target
void Opt::dfaClone(Block* P, DfaPath& d) {
  u32 n = d.blocks.n;
  Vec<Block*> cl;
  for (u32 i = 0; i < n; i++)
    cl.push(f->newBlock(true, false));
  Vec<Inst*>& map = d.map;
  if (map.n < f->nextId)
    map.resize(f->nextId);
  auto mapped = [&](Inst* a) { return a->id < map.n && map[a->id] ? map[a->id] : a; };
  auto predIdx = [](Block* b, Block* p) { u32 k = 0; while (b->preds[k] != p) k++; return k; };
  auto edge = [&](Block* from, Block* orig, Block* to) {
    // to's phis take what orig's edge into it carries
    u32 k = predIdx(to, orig);
    for (Inst* x : to->insts)
      if (!x->dead && x->op == Op::Phi)
        addArg(x, mapped(x->args[k]));
    from->succs.push(to);
    to->preds.push(from);
  };
  for (u32 i = 0; i < n; i++) {
    Block *b = d.blocks[i], *c = cl[i];
    u32 pk = predIdx(b, i ? d.blocks[i - 1] : P);
    for (Inst* x : b->insts)
      if (!x->dead && x->op == Op::Phi)
        map[x->id] = mapped(x->args[pk]);
    Inst* t = b->term();
    for (Inst* x : b->insts) {
      if (x->dead || x->op == Op::Phi || x == t)
        continue;
      Inst* y = f->newInst(x->op, x->ty, c, x->loc);
      irCopyMeta(y, x);
      y->imm = x->imm;
      for (Inst* a : x->args)
        addArg(y, mapped(a));
      c->insts.push(y);
      map[x->id] = y;
    }
    Block* next = i + 1 < n ? d.blocks[i + 1] : nullptr;
    // a path from the switch back to its case loops in the copy
    Block* last = d.self ? cl[0] : d.target;
    Inst* j = f->newInst(Op::Br, IT_VOID, c, t->loc);
    i64 v;
    bool cond = t->op == Op::CondBr && next && !dfaKnown(d, t->args[0], v);
    if (cond) {
      // an undecided branch: the path's side continues in the copy
      j->op = Op::CondBr;
      addArg(j, mapped(t->args[0]));
      for (u32 q = 0; q < countof(j->tgt); q++)
        j->tgt[q] = t->tgt[q] == next ? cl[i + 1] : t->tgt[q];
    } else {
      j->op = Op::Br;
      j->tgt[0] = next ? cl[i + 1] : last;
    }
    c->insts.push(j);
    for (u32 q = 0; q < (cond ? 2u : 1u); q++) {
      Block* to = j->tgt[q];
      bool copy = false;
      for (Block* x : cl)
        copy |= x == to;
      if (copy) {
        c->succs.push(to);
        to->preds.push(c);
      } else
        edge(c, b, to);
    }
  }
  u32 at = 0;
  while (f->blocks[at] != P)
    at++;
  u32 oldN = f->blocks.n, pos = at + 1;
  f->blocks.resize(oldN + n);
  dfaMade.resize(oldN + n);
  if (pos < oldN) {
    memmove(f->blocks.p + pos + n, f->blocks.p + pos, (oldN - pos) * sizeof(Block*));
    memmove(dfaMade.p + pos + n, dfaMade.p + pos, (oldN - pos) * sizeof(u8));
  }
  for (u32 i = 0; i < n; i++) {
    f->blocks[pos + i] = cl[i];
    dfaMade[pos + i] = 1;
  }
  moveEdge(f, P, d.blocks[0], cl[0]);
  // the path's values now also come from the copies
  Repair& r = d.repair;
  r.numbered = false;
  for (u32 i = 0; i < n; i++)
    for (Inst* x : d.blocks[i]->insts) {
      if (x->id >= map.n || !map[x->id])
        continue;
      Inst* mx = map[x->id];
      map[x->id] = nullptr;
      if (x->dead || x == d.blocks[i]->term() || mx == x)
        continue;
      bool outside = false;
      for (Inst* u : x->users)
        outside |= u->op != Op::DbgValue && u->bb != d.blocks[i];
      if (!outside) {
        for (u32 q = x->users.n; q-- > 0;)
          if (x->users[q]->op == Op::DbgValue && x->users[q]->bb != d.blocks[i])
            clearDbg(x->users[q]);
        continue;
      }
      r.reset(x->ty);
      r.dead = x;
      r.define(d.blocks[i], x);
      r.define(cl[i], mx);
      r.rewrite(x);
    }
}

bool Opt::dfaThread() {
  Vec<Block*> switches;
  for (Block* X : f->blocks) {
    Inst* t = X->term();
    if (t && t->op == Op::Switch && t->args[0]->op == Op::Phi)
      switches.push(X);
  }
  if (!switches.n)
    return false;
  u32 grown = 0, ops = 0;
  bool any = false;
  dfaMade.assign(f->blocks.n, 0);
  for (Block* b : f->blocks)
    for (Inst* i : b->insts)
      ops += !i->dead && i->op != Op::Phi && i->op != Op::DbgValue && !isC(i);
  const u32 budget = ops * 2;
  DfaPath d(*this);
  auto clearOn = [&]() {
    for (Block* blk : d.blocks)
      d.on[blk->id] = 0;
  };
  auto clearKnown = [&]() {
    d.blocks.clear();
    for (Inst* x : d.setVals)
      d.known[x->id] = 0;
    d.setVals.clear();
    d.insts = 0;
    d.target = nullptr;
    d.state = nullptr;
    d.stateV = 0;
    d.stateGone = false;
    d.self = false;
  };
  for (bool again = true; again && grown < budget;) {
    again = false;
    for (u32 k = 0; k < f->blocks.n; k++)
      f->blocks[k]->id = k;
    if (d.on.n < f->blocks.n)
      d.on.resize(f->blocks.n);
    if (d.canReachX.n < f->blocks.n)
      d.canReachX.resize(f->blocks.n);
    if (d.val.n < f->nextId)
      d.val.resize(f->nextId);
    if (d.known.n < f->nextId)
      d.known.resize(f->nextId);
    for (u32 si = 0; si < switches.n && !again; si++) {
      Block* X = switches[si];
      Inst* t = X->term();
      if (!t || t->op != Op::Switch || t->args[0]->op != Op::Phi)
        continue;
      // the state's phis, and the constants on edges into them
      Vec<Inst*> web;
      web.push(t->args[0]);
      for (u32 w = 0; w < web.n && web.n < 64; w++)
        for (Inst* a : web[w]->args)
          if (a->op == Op::Phi && a->ty == IT_W) {
            bool seen = false;
            for (Inst* x : web)
              seen |= x == a;
            if (!seen)
              web.push(a);
          }
      bool haveReach = false;
      // a case edge whose path keeps the state: the case's own loop
      for (u32 k = 1; k < t->args.n && !again; k++) {
        Block* T = X->succs[k];
        u32 edges = 0;
        for (Block* x : X->succs)
          edges += x == T;
        if (edges != 1 || T == X || dfaMade[T->id])
          continue;
        if (!haveReach) {
          // backward BFS from X to prune self-loops that cannot reach X
          if (!++d.reachGen) {
            d.canReachX.fill(0);
            d.reachGen = 1;
          }
          Vec<Block*>& bfs = scrBlocks;
          bfs.clear();
          d.canReachX[X->id] = d.reachGen;
          bfs.push(X);
          for (u32 q = 0; q < bfs.n; q++)
            for (Block* p : bfs[q]->preds)
              if (d.canReachX[p->id] != d.reachGen) {
                d.canReachX[p->id] = d.reachGen;
                bfs.push(p);
              }
          haveReach = true;
        }
        d.state = t->args[0];
        d.stateV = t->args[k]->imm;
        d.self = true;
        bool found = dfaSearch(d, X, T, X);
        clearOn();
        if (found && grown + d.insts <= budget) {
          grown += d.insts;
          dfaClone(X, d);
          again = any = changed = true;
        }
        clearKnown();
      }
      for (u32 w = 0; w < web.n && !again; w++) {
        Inst* phi = web[w];
        Block* B = phi->bb;
        for (u32 k = 0; k < phi->args.n && !again; k++) {
          if (!isC(phi->args[k]))
            continue;
          Block* P = B->preds[k];
          Inst* pt = P->term();
          if (P == B || !pt || (pt->op == Op::CondBr && pt->tgt[0] == pt->tgt[1]) || pt->op == Op::Switch)
            continue;
          d.on[P->id] = 1;
          bool found = dfaSearch(d, P, B, X);
          d.on[P->id] = 0;
          clearOn();
          if (found && grown + d.insts <= budget) {
            grown += d.insts;
            dfaClone(P, d);
            again = any = changed = true;
          }
          clearKnown();
        }
      }
    }
  }
  return any;
}

// --- demanded bits ---

// low bits of operand k that user u needs, given its own demand du
u32 Opt::needs(Inst* u, u32 k, u32 du) {
  u32 W = M.wordBits;
  switch (u->op) {
  case Op::Add:
  case Op::Sub:
  case Op::Mul:
  case Op::Or:
  case Op::Xor:
  case Op::Not:
  case Op::Neg:
  case Op::Phi:
    return du;
  // result bits below du of x << c read x's bits below du - c
  case Op::Shl:
    if (k)
      return W;
    return isC(u->args[1]) && (u64)u->args[1]->imm < W ? (du > (u32)u->args[1]->imm ? du - (u32)u->args[1]->imm : 0) : du;
  // result bits below du of x >> c read x's bits below c + du (ShrA
  // copies x's sign bit only past the word)
  case Op::ShrL:
  case Op::ShrA:
    if (k || !isC(u->args[1]) || (u64)u->args[1]->imm >= W)
      return W;
    return du + (u32)u->args[1]->imm < W ? du + (u32)u->args[1]->imm : W;
  // a rotate count is taken modulo the width
  case Op::RotL:
  case Op::RotR: return k ? (u->imm == 64 ? 6 : u->imm == 32 ? 5
                                            : u->imm == 16   ? 4
                                                             : 3)
                          : (u32)u->imm;
  case Op::SExt:
  case Op::ZExt: return du < u->imm ? du : (u32)u->imm;
  case Op::Bswap:
  case Op::Clz:
  case Op::Ctz:
  case Op::Popcnt:
  case Op::BitRev:
  case Op::Clmul:
  case Op::ClmulH:
  case Op::UAddSat: return (u32)u->imm;
  case Op::Crc32: return k ? u->size * 8u : 32u;
  case Op::DivS:
  case Op::DivU:
  case Op::RemS:
  case Op::RemU: return u->imm ? (u32)u->imm : W;
  case Op::Select: return k ? du : W;
  case Op::Eq:
  case Op::Ne:
  case Op::LtS:
  case Op::LeS:
  case Op::LtU:
  case Op::LeU: return u->imm ? (u32)u->imm : W;
  case Op::Store: return k ? u->size * 8u : W;
  case Op::And: {
    Inst* m = u->args[1 - k];
    if (!isC(m) || m->imm < 0)
      return du;
    u32 n = m->imm ? 64u - (u32)__builtin_clzll((u64)m->imm) : 0u;
    return n < du ? n : du;
  }
  case Op::Bitcast: return u->ty == IT_F32 ? 32 : u->ty == IT_F16 ? 16
                                                                  : W;
  case Op::VPack:
  case Op::VSplat: {
    u32 b = isVecTy(u->ty) && !isVecFloat(u->ty) ? laneBytes(u->ty) * 8u : W;
    return b < W ? b : W;
  }
  case Op::DbgValue: return 0;
  default: return W;
  }
}

// Narrow values are kept sign or zero extended in registers. An extension
// whose users only read the bits it keeps is removed, so narrow arithmetic
// runs at word width and is extended where a full value is needed.
void Opt::setZeroAbove() {
  if (zeroEpoch == irEpoch)
    return;
  u32 W = M.wordBits;
  if (wEpoch != irEpoch)
    computeBounds();
  const ValBounds* btabP = btab.p;
  u32 btabN = btab.n;
  for (Block* bb : f->blocks)
    for (Inst* i : bb->insts) {
      if (i->dead || i->ty != IT_W)
        continue;
      u32 wd = i->id < btabN && btabP[i->id].s ? (u32)btabP[i->id].u : W;
      i->zeroAbove = wd && wd < W ? (u8)wd : 0;
    }
  zeroEpoch = irEpoch;
}

RIVR_NOINLINE void Opt::narrow(bool setZero) {
  if (narrowEpoch == irEpoch && narrowCfgEpoch == f->cfgEpoch) {
    if (setZero)
      setZeroAbove();
    return;
  }
  u64 e0 = irEpoch, c0 = f->cfgEpoch;
  u32 W = M.wordBits;
  Vec<u8>& dem = scrDem;
  dem.resize(f->nextId);
  if (dem.n)
    memset(dem.p, 0, dem.n);
  // push-based backward worklist: seeded from non-IT_W and side-effecting/trapping roots
  Vec<Inst*>& wl = scrInsts;
  wl.clear();
  wl.reserve(f->nextId);
  Vec<u8>& queued = scrByte;
  queued.resize(f->nextId);
  if (queued.n)
    memset(queued.p, 0, queued.n);
  u8* demP = dem.p;
  u8* queuedP = queued.p;
  static Vec<Inst*> cands;
  cands.clear();
  bool hasSExt = false, hasExt = false, hasNarrow = false, hasLowBits = false;
  auto skipLeaf = [](Op op) { return op == Op::Const || op == Op::Slot || op == Op::Global || op == Op::Func; };
  auto pushArg = [&](Inst* a, u32 n) {
    if (n <= demP[a->id] || a->dead || a->ty != IT_W)
      return;
    if (n < W)
      hasNarrow = true;
    demP[a->id] = (u8)n;
    if (!skipLeaf(a->op) && !queuedP[a->id]) {
      queuedP[a->id] = 1;
      wl.p[wl.n++] = a;
    }
  };
  auto pushUser = [&](Inst* u, u32 du) {
    Inst** ap = u->args.p;
    u32 na = u->args.n;
    Op op = u->op;
    if (op == Op::Add || op == Op::Sub || op == Op::Mul || op == Op::Or || op == Op::Xor || op == Op::Not ||
        op == Op::Neg || op == Op::Phi) {
      if (!du)
        return;
      for (u32 k = 0; k < na; k++) {
        Inst* a = ap[k];
        if (a->ty == IT_W && du > demP[a->id])
          pushArg(a, du);
      }
      return;
    }
    for (u32 k = 0; k < na; k++) {
      Inst* a = ap[k];
      if (a->ty == IT_W && demP[a->id] < W) {
        u32 n = needs(u, k, du);
        if (n > demP[a->id])
          pushArg(a, n);
      }
    }
  };
  for (Block* bb : f->blocks)
    for (Inst* i : bb->insts) {
      if (i->dead)
        continue;
      Op op = i->op;
      if (op == Op::DbgValue)
        continue;
      if (i->ty != IT_W) {
        pushUser(i, W);
        continue;
      }
      if (i->lowBits)
        hasLowBits = true;
      if (op == Op::SExt || op == Op::ZExt || (op == Op::And && (isC(i->args[0]) || isC(i->args[1])))) {
        if (op == Op::SExt)
          hasSExt = true;
        if (op == Op::SExt || op == Op::ZExt)
          hasExt = true;
        hasNarrow = true;
        cands.push(i);
      } else if (!hasNarrow &&
                 ((op == Op::Shl && isC(i->args[1]) && (u64)i->args[1]->imm > 0 && (u64)i->args[1]->imm < W) ||
                  op == Op::RotL || op == Op::RotR || op == Op::Crc32 ||
                  ((op == Op::Bswap || op == Op::Clz || op == Op::Ctz || op == Op::Popcnt || op == Op::BitRev ||
                    op == Op::Clmul || op == Op::ClmulH || op == Op::UAddSat || op == Op::DivS || op == Op::DivU ||
                    op == Op::RemS || op == Op::RemU || isCmp(op)) &&
                   i->imm && (u64)i->imm < W))) {
        hasNarrow = true;
      }
      if (!isPure(op) || i->vol || op == Op::Load || op == Op::VLoad || op == Op::DivS || op == Op::DivU ||
          op == Op::RemS || op == Op::RemU)
        pushUser(i, 0);
    }
  auto propagate = [&]() {
    while (wl.n) {
      Inst* u = wl.p[--wl.n];
      queuedP[u->id] = 0;
      pushUser(u, demP[u->id]);
    }
  };
  if (hasNarrow)
    propagate();
  // a user that reads only bits an extension or a mask keeps takes its
  // operand (per use; markers keep the extended value)
  if (cands.n) {
    static Vec<Inst*> us;
    for (Inst* a : cands) {
      if (a->dead || !a->users.n)
        continue;
      us.resize(a->users.n);
      memcpy(us.p, a->users.p, (size_t)a->users.n * sizeof(Inst*));
      for (Inst* u : us) {
        if (u->dead || u->op == Op::DbgValue || u->id >= dem.n)
          continue;
        u32 du = u->ty == IT_W ? demP[u->id] : W;
        for (u32 k = 0; k < u->args.n; k++) {
          if (u->args[k] != a)
            continue;
          u32 n = needs(u, k, du);
          if (n >= W)
            continue;
          Inst* x = nullptr;
          if ((a->op == Op::SExt || a->op == Op::ZExt) && n <= a->imm)
            x = a->args[0];
          else if (a->op == Op::And)
            for (u32 j = 0; j < 2 && !x; j++) {
              Inst* m = a->args[1 - j];
              if (isC(m) && ((u64)m->imm & lowMask(n)) == lowMask(n))
                x = a->args[j];
            }
          if (x && x->ty == IT_W) {
            setArg(u, k, x);
            changed = true;
          }
        }
      }
    }
    trimScratchVec(us);
  }
  bool needSign = false;
  if (hasSExt)
    for (Inst* i : cands)
      if (!i->dead && i->op == Op::SExt && demP[i->id] > i->imm && i->args[0]->ty == IT_W && i->args[0]->op != Op::Load) {
        needSign = true;
        break;
      }
  if (needSign && wEpoch != irEpoch)
    computeBounds();
  // a value that is the sign extension of its low bits already (of loads:
  // loadExtends, so narrowLoads keeps their sign); its operands then feed
  // the extension's users: their demanded bits are propagated again
  if (needSign) {
    bool boundsValid = wEpoch == irEpoch;
    // computeBounds used the scratch flags
    queued.resize(f->nextId);
    queuedP = queued.p;
    if (queued.n)
      memset(queuedP, 0, queued.n);
    for (Inst* i : cands) {
      Inst* x = i->dead || i->op != Op::SExt ? nullptr : i->args[0];
      if (!x || demP[i->id] <= i->imm || x->ty != IT_W || x->op == Op::Load || x->id >= btab.n || !btab[x->id].s ||
          !btab[x->id].fitsS((u32)i->imm))
        continue;
      replace(i, x);
      pushArg(x, demP[i->id]);
    }
    if (boundsValid)
      wEpoch = irEpoch;
    propagate();
  }
  if (hasNarrow || hasLowBits)
    for (Block* bb : f->blocks)
      for (Inst* i : bb->insts)
        if (!i->dead && i->ty == IT_W)
          i->lowBits = demP[i->id] < W ? demP[i->id] : 0;
  if (setZero)
    setZeroAbove();
  for (Inst* i : cands) {
    if (i->dead)
      continue;
    if ((i->op == Op::SExt || i->op == Op::ZExt) && demP[i->id] <= i->imm)
      replace(i, i->args[0]);
    // a mask that keeps every bit the users read (LLVM's SimplifyDemandedBits)
    else if (i->op == Op::And && demP[i->id] < W)
      for (u32 k = 0; k < 2; k++) {
        Inst* m = i->args[1 - k];
        if (isC(m) && ((u64)m->imm & lowMask(demP[i->id])) == lowMask(demP[i->id])) {
          replace(i, i->args[k]);
          break;
        }
      }
  }
  if (hasExt)
    splitPhis(dem);
  trimScratchVec(cands);
  if (irEpoch == e0 && f->cfgEpoch == c0) {
    narrowEpoch = irEpoch;
    narrowCfgEpoch = f->cfgEpoch;
  }
}

// A loop header's phi of b-bit extended values, some of them extensions,
// whose users in the loop need only its low b bits: those keep it, the
// users after the loop get its extension at the use (for a
// phi, at the end of the edge's block). Its extended operands then need
// no extension: a narrow accumulator of a loop is extended where the
// loop is left.
void Opt::splitPhis(const Vec<u8>& dem) {
  static const u32 widths[] = {8, 16, 32};
  bool haveDom = false;
  Vec<u8>& body = scrByte;
  Vec<Block*>& work = scrBlocks;
  Vec<Inst*>& phis = scrInsts;
  phis.clear();
  for (Block* bb : f->blocks)
    for (Inst* p : bb->insts) {
      if (p->op != Op::Phi)
        break;
      if (!p->dead && p->ty == IT_W)
        phis.push(p);
    }
  for (Inst* p : phis) {
    // only an extension among its operands gains: counters have none
    auto extMask = [&](Inst* a, auto& self) -> u32 {
      if (a->op == Op::SExt || a->op == Op::ZExt) {
        for (u32 k = 0; k < countof(widths); k++)
          if ((u32)a->imm == widths[k])
            return 1u << (k * 2 + (a->op == Op::ZExt ? 1u : 0u));
        return 0;
      }
      return a->op == Op::Select ? (self(a->args[1], self) | self(a->args[2], self)) : 0;
    };
    u32 mask = 0;
    for (Inst* a : p->args)
      mask |= extMask(a, extMask);
    if (!mask)
      continue;
    u32 b = 0;
    bool sign = false;
    for (u32 k = 0; k < countof(widths) && !b; k++) {
      u32 w = widths[k];
      if (w >= M.wordBits)
        continue;
      if ((mask & (1u << (k * 2))) && extendedFrom(p, w, true)) {
        b = w;
        sign = true;
      } else if ((mask & (1u << (k * 2 + 1))) && extendedFrom(p, w, false))
        b = w;
    }
    if (!b)
      continue;
    if (!haveDom) {
      dominators();
      haveDom = true;
    }
    // the phi heads a loop, and the users needing more are outside it
    Block* H = p->bb;
    body.resize(f->blocks.n);
    if (body.n)
      memset(body.p, 0, body.n);
    work.clear();
    for (Block* q : H->preds)
      if (order[q->id] >= 0 && dominates(H, q) && !body[q->id]) {
        body[q->id] = 1;
        work.push(q);
      }
    if (!work.n)
      continue;
    body[H->id] = 1;
    while (work.n) {
      Block* x = work.back();
      work.pop();
      for (Block* q : x->preds)
        if (!body[q->id] && order[q->id] >= 0) {
          body[q->id] = 1;
          work.push(q);
        }
    }
    // the phi and what its latches pass it (a rotated loop is left there)
    Vec<Inst*> web;
    web.push(p);
    for (u32 k = 0; k < H->preds.n; k++) {
      Inst* a = p->args[k];
      bool seen = false;
      for (Inst* w : web)
        seen |= w == a;
      if (!seen && body[H->preds[k]->id] && body[a->bb->id] && a->ty == IT_W)
        web.push(a);
    }
    auto isWeb = [&](Inst* u) { for (Inst* w : web) if (w == u) return true; return false; };
    bool low = false, high = false, inside = false;
    for (Inst* w : web)
      for (Inst* u : w->users)
        if (u->op != Op::DbgValue)
          for (u32 k = 0; k < u->args.n; k++)
            if (u->args[k] == w) {
              u32 du = isWeb(u) ? b : (u->ty == IT_W && u->id < dem.n ? dem[u->id] : M.wordBits);
              u32 n = needs(u, k, du);
              if (n <= b) {
                low = true;
                continue;
              }
              high = true;
              inside |= body[u->bb->id];
            }
    if (!low || !high || inside)
      continue;
    // a new block invalidates the dominators: the rest waits a round
    bool split = false;
    for (Inst* w : web) {
      Vec<Inst*> us;
      for (Inst* u : w->users)
        if (!isWeb(u) && u->op != Op::DbgValue)
          us.push(u);
      for (Inst* u : us)
        for (u32 k = 0; k < u->args.n; k++) {
          if (u->args[k] != w || needs(u, k, u->ty == IT_W && u->id < dem.n ? dem[u->id] : M.wordBits) <= b)
            continue;
          Block* at = u->op == Op::Phi ? u->bb->preds[k] : u->bb;
          // on an exit edge from the loop, in a block of its own
          if (u->op == Op::Phi && at->id < body.n && body[at->id] && at->succs.n > 1) {
            at = splitEdge(u->bb, k);
            split = true;
          }
          u32 pos = u->op == Op::Phi ? at->insts.n - 1 : 0;
          while (u->op != Op::Phi && at->insts[pos] != u)
            pos++;
          Inst* e = insertAt(at, pos, sign ? Op::SExt : Op::ZExt, IT_W, u->loc);
          e->imm = b;
          addArg(e, w);
          setArg(u, k, e);
          changed = true;
        }
      if (split)
        return;
    }
    // every user of web now needs at most b bits: unwrap the loop's own
    // extensions before simplify() can fold away the new exit extension
    Op extOp = sign ? Op::SExt : Op::ZExt;
    auto unwrap = [&](Inst* x, auto& self) -> void {
      if (x->dead)
        return;
      if (x->op == extOp && (u32)x->imm == b)
        replace(x, x->args[0]);
      else if (x->op == Op::Select)
        for (u32 k = 1; k <= 2; k++)
          if (irRealUsers(x->args[k]) == 1)
            self(x->args[k], self);
    };
    for (Inst* w : web)
      unwrap(w, unwrap);
  }
}

// A word compare of two values extended from 32 bits compares their low
// 32 bits, so their extensions may go (32-bit instruction forms): signed
// order of sign extended values is that of i32, unsigned order that of
// u32, either for zero extended ones; last, so earlier passes see words.
bool Opt::narrowCompares() {
  if (M.wordBits != 64 || !(M.features & FT_CMP32))
    return false;
  bool any = false;
  for (Block* bb : f->blocks)
    for (Inst* i : bb->insts) {
      if (i->dead || !isCmp(i->op) || i->imm || i->args[0]->ty != IT_W)
        continue;
      Inst *a = i->args[0], *b = i->args[1];
      bool s = extendedFrom(a, 32, true) && extendedFrom(b, 32, true);
      bool z = !s && extendedFrom(a, 32, false) && extendedFrom(b, 32, false);
      // range check (x + c) <u k or <=u k (or swapped) where x is 32-bit
      // extended and [lo, hi] fits in its 32-bit range: 32-bit compare matches
      auto range32 = [&](Inst* sum, Inst* kc, bool strict) {
        if (sum->op != Op::Add || !isC(kc) || kc->imm < (strict ? 1 : 0) || (u64)kc->imm > 0xffffffffull)
          return false;
        Inst* x = isC(sum->args[1]) ? sum->args[0] : isC(sum->args[0]) ? sum->args[1]
                                                                       : nullptr;
        if (!x)
          return false;
        i64 c = (x == sum->args[0] ? sum->args[1] : sum->args[0])->imm;
        u64 span = (u64)(strict ? kc->imm - 1 : kc->imm);
        if (extendedFrom(x, 32, true) && c >= -0x7fffffffll && c <= 0x80000000ll && -c + (i64)span <= 0x7fffffffll)
          return true;
        u64 lo = 0ull - (u64)c;
        return extendedFrom(x, 32, false) && lo <= 0xffffffffull && lo + span <= 0xffffffffull;
      };
      if (!s && !z &&
          !((i->op == Op::LeU || i->op == Op::LtU) &&
            (range32(a, b, i->op == Op::LtU) || range32(b, a, i->op == Op::LeU))))
        continue;
      if (z && i->op == Op::LtS)
        i->op = Op::LtU;
      else if (z && i->op == Op::LeS)
        i->op = Op::LeU;
      i->imm = 32;
      any = true;
    }
  if (any)
    irEpoch++;
  return any;
}

// Likewise a division of such values by a variable (FT_DIV32: 32-bit
// divide instructions, faster than the 64-bit ones; constant divisors
// multiply): signed of sign extended values, unsigned of zero extended ones
bool Opt::narrowDivisions() {
  if (M.wordBits != 64 || (M.features & (FT_DIV | FT_DIV32)) != (FT_DIV | FT_DIV32))
    return false;
  bool any = false;
  for (Block* bb : f->blocks)
    for (Inst* i : bb->insts) {
      if (i->dead || i->imm || i->ty != IT_W || i->op < Op::DivS || i->op > Op::RemU || isC(i->args[1]))
        continue;
      Inst *a = i->args[0], *b = i->args[1];
      bool s = i->op == Op::DivS || i->op == Op::RemS;
      // signed division of zero extended values is unsigned
      if (s) {
        if (extendedFrom(a, 32, false) && extendedFrom(b, 32, false)) {
          i->op = i->op == Op::DivS ? Op::DivU : Op::RemU;
        } else if (extendedFrom(a, 32, true) && extendedFrom(b, 32, true)) {
          // 32-bit signed divide traps/wraps on INT32_MIN / -1, defined in 64-bit
          bool safeA = (isC(a) && a->imm != INT32_MIN) || extendedFrom(a, 31, true) || extendedFrom(a, 32, false);
          bool safeB = (isC(b) && b->imm != -1) || extendedFrom(b, 32, false);
          if (!safeA && !safeB)
            continue;
        } else {
          continue;
        }
      } else if (!(extendedFrom(a, 32, false) && extendedFrom(b, 32, false))) {
        continue;
      }
      i->imm = 32;
      any = true;
    }
  if (any)
    irEpoch++;
  return any;
}

bool Opt::calls(Block* b) {
  for (Inst* i : b->insts)
    if (!i->dead && (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op)))
      return true;
  return false;
}

bool Opt::stores(Block* b) {
  for (Inst* i : b->insts)
    if (!i->dead && (i->op == Op::Store || i->op == Op::VStore || isMemWrite(i->op)))
      return true;
  return false;
}

bool Opt::returns(Block* b) {
  Inst* t = b->term();
  return t && t->op == Op::Ret && t->imm != RET_NEVER;
}

bool Opt::throws(Block* b) {
  Inst* t = b->term();
  return t && t->op == Op::Ret && t->imm == RET_NEVER;
}

// the block a jump of only b passes control to, else null
Block* Opt::jumpsTo(Block* b) {
  Inst* t = b->term();
  return t && t->op == Op::Br ? t->tgt[0] : nullptr;
}

// b past blocks of only a jump
Block* Opt::through(Block* b) {
  for (u32 k = 0; k < f->blocks.n; k++) {
    Block* t = jumpsTo(b);
    bool only = t != nullptr && t != b;
    for (Inst* i : b->insts)
      only &= i->op == Op::Br || i->op == Op::DbgValue;
    if (!only)
      break;
    b = t;
  }
  return b;
}

void Opt::postDominators() {
  u32 nb = f->blocks.n;
  ipdom.assign(nb + 1, -1);
  Vec<u32> exits;
  for (Block* b : f->blocks)
    if (order[b->id] >= 0 && !b->succs.n)
      exits.push(b->id);
  ipdom[nb] = (i32)nb;
  pdomIn.resize(nb + 1);
  pdomOut.resize(nb + 1);
  pdomIn.fill(0);
  pdomOut.fill(0);
  if (!exits.n)
    return;
  // Semi-NCA on the reverse CFG rooted at the virtual exit node nb
  struct SemiNode {
    u32 semi, anc, label, parent;
  };
  struct DfsFrame {
    u32 x, next, dfn;
  };
  static Vec<u32> dfnum, vertex, path;
  static Vec<SemiNode> sn;
  static Vec<DfsFrame> st;
  u32 cap = nb + 2;
  dfnum.resize(nb + 1);
  memset(dfnum.p, 0, (size_t)(nb + 1) * sizeof(u32));
  vertex.resize(cap);
  sn.resize(cap);
  st.reserve(nb + 1);
  u32 *dfnumP = dfnum.p, *vertexP = vertex.p;
  SemiNode* snP = sn.p;
  DfsFrame* stP = st.p;
  u32 stN = 0;
  snP[0] = SemiNode{0, 0, 0, 0};
  u32 N = 1;
  dfnumP[nb] = 1;
  vertexP[1] = nb;
  snP[1] = SemiNode{1, 0, 1, 0};
  u32 cur = nb, idx = 0, curD = 1;
  Block** bp = f->blocks.p;
  i32* orderP = order.p;
  for (;;) {
    u32 cnt = cur == nb ? exits.n : bp[cur]->preds.n;
    bool pushed = false;
    while (idx < cnt) {
      u32 y = cur == nb ? exits[idx++] : bp[cur]->preds[idx++]->id;
      if (!dfnumP[y] && orderP[y] >= 0) {
        u32 d = ++N;
        dfnumP[y] = d;
        vertexP[d] = y;
        snP[d] = SemiNode{d, 0, d, curD};
        if (bp[y]->preds.n) {
          stP[stN++] = DfsFrame{cur, idx, curD};
          cur = y;
          idx = 0;
          curD = d;
          pushed = true;
          break;
        }
      }
    }
    if (pushed)
      continue;
    if (!stN)
      break;
    DfsFrame top = stP[--stN];
    cur = top.x;
    idx = top.next;
    curD = top.dfn;
  }
  if (N > 1) {
    auto compress = [&](u32 v) {
      if (!snP[snP[v].anc].anc)
        return;
      path.clear();
      for (u32 u = v; snP[snP[u].anc].anc; u = snP[u].anc)
        path.push(u);
      for (u32 k = path.n; k-- > 0;) {
        u32 u = path[k], p = snP[u].anc;
        if (snP[p].label < snP[u].label)
          snP[u].label = snP[p].label;
        snP[u].anc = snP[p].anc;
      }
    };
    for (u32 w = N; w >= 2; w--) {
      Block* bw = bp[vertexP[w]];
      u32 sw = w;
      if (!bw->succs.n)
        sw = 1;
      else {
        u32 ns = bw->succs.n;
        Block** ss = bw->succs.p;
        for (u32 si = 0; si < ns; si++) {
          u32 v = dfnumP[ss[si]->id];
          if (!v)
            continue;
          u32 u;
          if (v <= w)
            u = v;
          else {
            compress(v);
            u = snP[v].label;
          }
          if (u < sw)
            sw = u;
        }
      }
      snP[w].semi = sw;
      snP[w].label = sw;
      snP[w].anc = snP[w].parent;
    }
    i32* ipdomP = ipdom.p;
    for (u32 w = 2; w <= N; w++) {
      u32 d = snP[w].parent, sw = snP[w].semi;
      while (d > sw)
        d = snP[d].parent;
      snP[w].parent = d;
      ipdomP[vertexP[w]] = (i32)vertexP[d];
    }
    static Vec<i32> pFirstKid, pNextSib;
    static Vec<Pair<u32, i32>> pStk;
    pFirstKid.assign(nb + 1, -1);
    pNextSib.assign(nb + 1, -1);
    for (u32 w = N; w >= 2; w--) {
      u32 v = vertexP[w];
      i32 p = ipdomP[v];
      pNextSib[v] = pFirstKid[p];
      pFirstKid[p] = (i32)v;
    }
    pStk.clear();
    u32 t = 1;
    pdomIn[nb] = t++;
    pStk.push(makePair(nb, pFirstKid[nb]));
    while (pStk.n) {
      auto& top = pStk.back();
      u32 u = top.first;
      i32 v = top.second;
      if (v >= 0) {
        top.second = pNextSib[v];
        pdomIn[v] = t++;
        pStk.push(makePair((u32)v, pFirstKid[v]));
      } else {
        pdomOut[u] = t;
        pStk.pop();
      }
    }
    trimScratchVec(pFirstKid);
    trimScratchVec(pNextSib);
    trimScratchVec(pStk);
  }
  trimScratchVec(dfnum);
  trimScratchVec(vertex);
  trimScratchVec(path);
  trimScratchVec(sn);
  trimScratchVec(st);
}

// the probability of two-way branch b to its successor succs[0]
double Opt::branchProb(Block* b) {
  const double LBH = 0.88, PH = 0.60, CH = 0.78, OH = 0.84, LEH = 0.80, RH = 0.72, SH = 0.55, LHH = 0.75, GH = 0.62;
  Inst* t = b->term();
  if (t->aux) {
    double q = (t->aux - 1) / 1000.0;
    return b->succs[0] == t->tgt[0] ? q : 1 - q;
  }
  Block *s = through(b->succs[0]), *o = through(b->succs[1]);
  bool st = throws(s), ot = throws(o);
  if (st != ot)
    return st ? 1.0 / (1 << 20) : 1 - 1.0 / (1 << 20);
  bool sb = dominates(s, b), ob = dominates(o, b);
  if (sb || ob)
    return sb == ob ? 0.5 : sb ? LBH
                               : 1 - LBH;
  double p = 0.5;
  // evidence for s with probability q (Dempster-Shafer for two outcomes)
  auto ds = [&](double q) { p = p * q / (p * q + (1 - p) * (1 - q)); };
  // a property of exactly one successor predicts it taken (q) or not
  auto one = [&](bool hs, bool ho, double q) {
    if (hs != ho)
      ds(hs ? q : 1 - q);
  };
  // the condition predicted to hold with probability q
  bool sTrue = b->succs[0] == t->tgt[0];
  auto holds = [&](bool h, double q) { ds(h == sTrue ? q : 1 - q); };
  Inst* c = t->op == Op::CondBr ? t->args[0] : nullptr;
  if (c && (c->op == Op::Eq || c->op == Op::Ne) && c->ptr)
    holds(c->op == Op::Ne, PH);
  // calls (the successor's, or of a block it passes control to and dominates)
  auto call = [&](Block* x) {
    Block* y = jumpsTo(x);
    return (calls(x) || (y && dominates(x, y) && calls(y))) && !postdominates(x, b);
  };
  one(call(s), call(o), 1 - CH);
  // integers less than or equal to zero, equal to a constant; floats equal
  if (c && !c->ptr && (c->op == Op::Eq || c->op == Op::Ne || c->op == Op::LtS || c->op == Op::LeS)) {
    Inst *x = c->args[0], *y = c->args[1];
    bool zx = isC(x) && !x->imm && !isFloatTy(x->ty), zy = isC(y) && !y->imm && !isFloatTy(y->ty);
    if (c->op == Op::Eq || c->op == Op::Ne) {
      if ((isC(x) && !isFloatTy(x->ty)) || (isC(y) && !isFloatTy(y->ty)))
        holds(c->op == Op::Ne, OH);
    } else if (zy || zx)
      holds(zx, OH);
  } else if (c && (c->op == Op::FEq || c->op == Op::FNe))
    holds(c->op == Op::FNe, OH);
  i32 l = innermost[b->id];
  bool sh = loopOfHead[s->id] >= 0, oh = loopOfHead[o->id] >= 0;
  if (l >= 0 && !sh && !oh)
    one(inLoop(l, s), inLoop(l, o), LEH);
  auto ret = [&](Block* x) {
    Block* y = jumpsTo(x);
    return returns(x) || (y && returns(y));
  };
  one(ret(s), ret(o), 1 - RH);
  auto store = [&](Block* x) { return stores(x) && !postdominates(x, b); };
  one(store(s), store(o), 1 - SH);
  // loop headers and preheaders
  auto head = [&](Block* x) {
    Block* y = jumpsTo(x);
    return (loopOfHead[x->id] >= 0 || (y && loopOfHead[y->id] >= 0 && dominates(x, y))) && !postdominates(x, b);
  };
  one(head(s), head(o), LHH);
  // the compared values used in a successor (guarded uses)
  if (c) {
    auto guard = [&](Block* x) {
      if (postdominates(x, b))
        return false;
      auto used = [&](Inst* v) {
        if (isC(v))
          return false;
        for (Inst* u : v->users)
          if (u->bb == x && u->op != Op::Phi && u->op != Op::DbgValue && !isCmp(u->op) && !isFCmp(u->op))
            return true;
        return false;
      };
      if (!isCmp(c->op) && !isFCmp(c->op))
        return used(c);
      for (Inst* a : c->args)
        if (used(a))
          return true;
      return false;
    };
    one(guard(s), guard(o), GH);
  }
  return p;
}

void Opt::branchProbs() {
  prob.resize(f->blocks.n);
  for (Block* b : rpo) {
    Vec<double>& p = prob[b->id];
    p.clear();
    Inst* t = b->term();
    u32 n = b->succs.n;
    if (t && (t->op == Op::CondBr || t->op == Op::CountBr) && n == 2 && b->succs[0] != b->succs[1]) {
      double q = branchProb(b);
      p.push(q);
      p.push(1 - q);
    } else
      for (u32 k = 0; k < n; k++)
        p.push(1.0 / n);
  }
}

// A value of a loop that only code after it uses moves to the latest
// block dominating its uses, where that is in fewer loops (Click, "Global
// code motion / global value numbering", PLDI 1995: scheduled late, in
// the block of least loop depth); a phi uses its operand at the end of
// the predecessor (the exit edge's block, split for the phi copies).
// A guard can also defer work to a preheader at the same loop depth.
// Debug markers of it that the new place does not dominate are dropped.
void Opt::sinkFromLoops() {
  if (f->blocks.n <= 1 && (!f->blocks.n || !f->blocks[0]->preds.n))
    return;
  if (!hasLoops())
    return;
  Vec<u32> depth;
  loopDepth(depth);
  Vec<u8> preheader;
  preheader.assign(f->blocks.n, 0);
  for (Block* h : loopHeaders)
    for (Block* p : h->preds)
      if (p->preds.n == 1 && p->succs.n == 1 && !dominates(h, p))
        preheader[p->id] = 1;
  auto lca = [&](Block* a, Block* b) {
    while (a != b) {
      while (order[a->id] > order[b->id])
        a = f->blocks[(u32)idom[a->id]];
      while (order[b->id] > order[a->id])
        b = f->blocks[(u32)idom[b->id]];
    }
    return a;
  };
  for (u32 r = rpo.n; r-- > 0;) {
    Block* b = rpo[r];
    bool guard = b->succs.n == 2 && b->term()->op == Op::CondBr &&
                 (preheader[b->succs[0]->id] || preheader[b->succs[1]->id]);
    if (!depth[b->id] && !guard)
      continue;
    for (u32 j = b->insts.n; j-- > 0;) {
      Inst* x = b->insts[j];
      Op o = x->op;
      if (!numberable(x) || !x->args.n || isVecTy(x->ty) || (o >= Op::DivS && o <= Op::RemU))
        continue;
      // after the expansion a byte swap is one with its load where only loads and stores swap
      if (expanded && o == Op::Bswap && !(M.features & FT_BSWAP))
        continue;
      Block* l = nullptr;
      for (Inst* u : x->users) {
        if (u->op == Op::DbgValue)
          continue;
        Block* ub = u->bb;
        if (u->op == Op::Phi)
          for (u32 k = 0; k < u->args.n; k++)
            if (u->args[k] == x) {
              ub = u->bb->preds[k];
              l = l ? lca(l, ub) : ub;
            }
        if (u->op != Op::Phi)
          l = l ? lca(l, ub) : ub;
      }
      if (!l || l == b || !dominates(b, l))
        continue;
      if (depth[l->id] >= depth[b->id]) {
        // Delay setup until the loop is entered, without carrying two inputs past the guard.
        if (!guard || x->ty != IT_W || o > Op::Not || (x->args.n == 2 && !isC(x->args[1])))
          continue;
        Block* p = dominates(b->succs[0], l) ? b->succs[0] : b->succs[1];
        if (!preheader[p->id] || depth[p->id] != depth[b->id] || !dominates(p, l))
          continue;
        l = p;
      }
      Vec<Inst*> dbg;
      for (Inst* u : x->users)
        if (u->op == Op::DbgValue && !dominates(l, u->bb))
          dbg.push(u);
      for (Inst* u : dbg)
        kill(u);
      b->insts.erase(j);
      u32 at = 0;
      while (at < l->insts.n && l->insts[at]->op == Op::Phi)
        at++;
      l->insts.insert(at, x);
      x->bb = l;
      changed = true;
    }
  }
}

// by block id: the number of natural loops the block is in (after dominators())
void Opt::loopDepth(Vec<u32>& depth) {
  u32 nb = f->blocks.n;
  depth.assign(nb, 0);
  if (!hasLoops())
    return;
  Vec<u32> in;
  in.assign(nb, 0);
  u32 gen = 0;
  Vec<Block*> work;
  for (Block* h : loopHeaders) {
    bool hasBack = false;
    for (Block* p : h->preds)
      if (p != h && order[p->id] >= 0 && dominates(h, p)) {
        hasBack = true;
        break;
      }
    if (!hasBack)
      continue;
    gen++;
    in[h->id] = gen;
    depth[h->id]++;
    for (Block* p : h->preds)
      if (order[p->id] >= 0 && dominates(h, p) && in[p->id] != gen) {
        in[p->id] = gen;
        depth[p->id]++;
        work.push(p);
      }
    while (work.n) {
      Block* x = work.back();
      work.pop();
      for (Block* p : x->preds)
        if (order[p->id] >= 0 && in[p->id] != gen) {
          in[p->id] = gen;
          depth[p->id]++;
          work.push(p);
        }
    }
  }
}

// A compare only branches and selects use, some in other blocks, is
// computed again right before each block's tests, so the backends branch and select on
// the compare itself (LLVM's CodeGenPrepare, sinkCmpExpression); a loop's
// test of a value from outside it stays a test of a register. A branch on
// a constant compared with a value tests the value: c < x as !(x <= c).
void Opt::sinkCompares() {
  bool sel = M.features & FT_SELECT;
  if (f->blocks.n > 1) {
    bool haveDepth = false;
    Vec<u32> depth;
    auto test = [&](Inst* u, Inst* c) {
      return u->op == Op::CondBr || (sel && u->op == Op::Select && u->args[0] == c && u->args[1] != c && u->args[2] != c);
    };
    Vec<Inst*> cmps, tests;
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && (isCmp(i->op) || isFCmp(i->op)) && !isVecTy(i->ty))
          cmps.push(i);
    for (Inst* c : cmps) {
      bool cross = false;
      for (Inst* u : c->users)
        if (u->op != Op::DbgValue && u->bb != c->bb) {
          cross = true;
          break;
        }
      if (!cross)
        continue;
      if (!haveDepth) {
        dominators();
        loopDepth(depth);
        haveDepth = true;
      }
      // a 0/1 value that stays: its register tests are no longer than compares
      bool value = false;
      for (Inst* u : c->users)
        value |= u->op != Op::DbgValue && (!test(u, c) || depth[u->bb->id] > depth[c->bb->id]);
      while (!value) {
        tests.clear();
        for (Inst* u : c->users)
          if (u->op != Op::DbgValue && u->bb != c->bb)
            tests.push(u);
        if (!tests.n)
          break;
        // a copy for the first one's block, before its first test there
        Block* b = tests[0]->bb;
        u32 at = b->insts.n;
        for (Inst* u : tests)
          if (u->bb == b && indexOf(b, u) < at)
            at = indexOf(b, u);
        Inst* d = insertAt(b, at, c->op, c->ty, c->loc);
        d->imm = c->imm;
        d->size = c->size;
        d->sign = c->sign;
        d->ptr = c->ptr;
        for (Inst* a : c->args)
          addArg(d, a);
        for (Inst* u : tests)
          if (u->bb == b)
            setArg(u, 0, d);
      }
    }
  }
  for (Block* b : f->blocks)
    for (Inst* c : b->insts) {
      if (c->dead || !isCmp(c->op) || !isC(c->args[0]) || isC(c->args[1]))
        continue;
      bool only = true;
      for (Inst* u : c->users)
        only &= u->op == Op::DbgValue || u->op == Op::CondBr;
      if (only && (c->op == Op::Eq || c->op == Op::Ne))
        std::swap(c->args[0], c->args[1]);
      if (!only || c->op == Op::Eq || c->op == Op::Ne || !invert(c))
        continue;
      // its debug markers say the variable is unavailable
      for (u32 k = c->users.n; k-- > 0;) {
        Inst* u = c->users[k];
        if (u->op == Op::DbgValue) {
          for (Inst* a : u->args)
            removeUser(a, u);
          u->args.clear();
        }
      }
      for (Inst* u : c->users)
        if (u->op == Op::CondBr) {
          std::swap(u->tgt[0], u->tgt[1]);
          u->aux = u->aux ? 1002 - u->aux : 0;
        }
    }
}

// every natural loop gets a preheader (LLVM's LoopSimplify): one block
// that enters it from outside, for the code moved out of it after selection
void Opt::preheaders() {
  if (f->blocks.n <= 1 && (!f->blocks.n || !f->blocks[0]->preds.n))
    return;
  if (!hasLoops())
    return;
  Vec<Block*>& latches = scrBlocks;
  Vec<Block*>& outside = scrBlocks2;
  for (Block* H : loopHeaders) {
    latches.clear();
    outside.clear();
    for (Block* p : H->preds)
      (order[p->id] >= 0 && dominates(H, p) ? latches : outside).push(p);
    if (latches.n && outside.n && (outside.n > 1 || outside[0]->succs.n > 1))
      funnel(H, outside);
  }
}

void Opt::layout() {
  u32 nb = f->blocks.n;
  if (nb < 3)
    return;
  dominators();
  // natural loops of the back edges, by header
  innermost.assign(nb, -1);
  u32 nLoops = 0;
  for (Vec<u32>& v : loopBlocks)
    v.clear();
  loopOfHead.assign(nb, -1);
  Vec<u32>& lmark = scrU32;
  lmark.assign(nb, 0);
  u32 lgen = 0;
  Vec<Block*> loopHeads, latches, work;
  Vec<i32> latchHead, latchNext;
  for (Block* b : rpo)
    for (Block* h : b->succs) {
      if (!dominates(h, b))
        continue;
      i32 l = loopOfHead[h->id];
      if (l < 0) {
        l = (i32)nLoops++;
        loopOfHead[h->id] = l;
        if (nLoops > loopBlocks.n)
          loopBlocks.add();
        loopHeads.push(h);
        latchHead.push(-1);
      }
      if (b != h) {
        latchNext.push(latchHead[(u32)l]);
        latchHead[(u32)l] = (i32)latches.n;
        latches.push(b);
      }
    }
  for (u32 l = 0; l < nLoops; l++) {
    if (!++lgen) {
      lmark.fill(0);
      lgen = 1;
    }
    Vec<u32>& blks = loopBlocks[l];
    Block* h = loopHeads[l];
    lmark[h->id] = lgen;
    blks.push(h->id);
    work.clear();
    for (i32 li = latchHead[l]; li >= 0; li = latchNext[(u32)li]) {
      Block* b = latches[(u32)li];
      if (lmark[b->id] != lgen) {
        lmark[b->id] = lgen;
        blks.push(b->id);
        work.push(b);
      }
    }
    while (work.n) {
      Block* x = work.back();
      work.pop();
      for (Block* p : x->preds)
        if (order[p->id] >= 0 && lmark[p->id] != lgen) {
          lmark[p->id] = lgen;
          blks.push(p->id);
          work.push(p);
        }
    }
  }
  loopParent.resize(nLoops);
  if (nLoops)
    loopParent.fill(-1);
  for (u32 l = 0; l < nLoops; l++) {
    u32 sz = loopBlocks[l].n;
    for (u32 k : loopBlocks[l]) {
      if (innermost[k] < 0 || sz < loopBlocks[(u32)innermost[k]].n)
        innermost[k] = (i32)l;
      i32 c = loopOfHead[k];
      if (c >= 0 && c != (i32)l && (loopParent[(u32)c] < 0 || sz < loopBlocks[(u32)loopParent[(u32)c]].n))
        loopParent[(u32)c] = (i32)l;
    }
  }
  postDominators();
  branchProbs();
  // frequencies in reverse postorder over the forward edges
  Vec<double> freq;
  freq.assign(nb, 0);
  freq[0] = 1;
  for (Block* b : rpo) {
    if (b->id) {
      double v = 0;
      for (Block* p : b->preds) {
        if (order[p->id] < 0 || dominates(b, p))
          continue;
        for (u32 k = 0; k < p->succs.n; k++)
          if (p->succs[k] == b)
            v += freq[p->id] * edgeProb(p, k);
      }
      freq[b->id] = v;
    }
    if (loopOfHead[b->id] >= 0)
      freq[b->id] *= 8;
  }
  // the branches' probabilities of tgt[0], in permille plus one (aux),
  // for targets' hints
  for (Block* b : rpo) {
    Inst* t = b->term();
    if (!t || (t->op != Op::CondBr && t->op != Op::CountBr) || b->succs.n != 2)
      continue;
    u32 k0 = b->succs[0] == t->tgt[0] ? 0 : 1;
    t->aux = 1 + (u32)(edgeProb(b, k0) * 1000 + 0.5);
  }
  struct Edge {
    double w;
    u32 from, to, seq;
  };
  // each edge's frequency, also for the machine code's placement (IRFunc::blockWeights)
  f->blockWeights.clear();
  f->edgeWeights.clear();
  Vec<Edge> es;
  for (Block* b : rpo) {
    u32 off = f->edgeWeights.n;
    for (u32 k = 0; k < b->succs.n; k++) {
      Block* s = b->succs[k];
      double w = freq[b->id] * edgeProb(b, k);
      f->edgeWeights.push(w);
      // a back edge stays a branch: as a fallthrough it would put the
      // latch above its loop's head, and the exit edge would need a jump
      if (s == b || !s->id || dominates(s, b))
        continue;
      es.push(Edge{w, b->id, s->id, es.n});
    }
    if (b->succs.n)
      f->blockWeights.push(BlockWeight{b, off, b->succs.n});
  }
  msort(es, [](const Edge& x, const Edge& y) { return x.w > y.w || (x.w == y.w && x.seq < y.seq); });
  // chains as linked blocks: next, the chain's head and tail
  Vec<i32> next, head, tail;
  next.assign(nb, -1);
  head.resize(nb);
  tail.resize(nb);
  for (u32 k = 0; k < nb; k++)
    head[k] = tail[k] = (i32)k;
  auto join = [&]() {
    for (const Edge& e : es) {
      u32 hu = (u32)head[e.from], hv = (u32)head[e.to];
      if (hu == hv || (u32)tail[hu] != e.from || hv != e.to)
        continue;
      next[e.from] = (i32)e.to;
      tail[hu] = tail[hv];
      for (i32 x = (i32)e.to; x >= 0; x = next[(u32)x])
        head[(u32)x] = (i32)hu;
    }
  };
  join();
  // a loop's run in a chain, from a header that tests for the exit to a
  // latch branching back to it, is rotated, the header last (LLVM's
  // rotateLoop): the latch falls into the header, the exit may fall out
  // of it; the block before enters by a jump
  bool rotated = false;
  Vec<i32> prev;
  prev.assign(nb, -1);
  for (u32 k = 0; k < nb; k++)
    if (next[k] >= 0)
      prev[(u32)next[k]] = (i32)k;
  for (u32 h = 1; h < nb; h++) {
    i32 l = loopOfHead[h];
    if (l < 0 || next[h] < 0)
      continue;
    Block* H = f->blocks[h];
    bool exits = false;
    for (Block* s2 : H->succs)
      exits |= !inLoop(l, s2);
    if (!exits)
      continue;
    // the loop's run after H, its last block a latch
    i32 t = -1;
    for (i32 x = next[h]; x >= 0 && inLoop(l, (u32)x); x = next[(u32)x])
      for (Block* s2 : f->blocks[(u32)x]->succs)
        if (s2 == H)
          t = x;
    if (t < 0)
      continue;
    i32 p = prev[h], first = next[h], after = next[(u32)t];
    // ..., p, H, first .. t, after  becomes  ..., p, first .. t, H, after
    if (p >= 0)
      next[(u32)p] = first;
    prev[(u32)first] = p;
    next[(u32)t] = (i32)h;
    prev[h] = t;
    next[h] = after;
    if (after >= 0)
      prev[(u32)after] = (i32)h;
    u32 c = (u32)head[h];
    if (c == h) {
      for (i32 x = first; x >= 0; x = next[(u32)x])
        head[(u32)x] = first;
      c = (u32)first;
    }
    if (after < 0)
      tail[c] = (i32)h;
    rotated = true;
  }
  if (rotated)
    join();
  // chains placed from the entry's
  Vec<Vec<u32>> adj;
  adj.resize(nb);
  for (u32 i = 0; i < es.n; i++)
    if (head[es[i].to] == (i32)es[i].to)
      adj[es[i].from].push(i);
  Vec<u32> heap;
  auto pushHeap = [&](u32 v) {
    u32 i = heap.n;
    heap.push(v);
    while (i && heap[(i - 1) / 2] > v) {
      heap[i] = heap[(i - 1) / 2];
      i = (i - 1) / 2;
    }
    heap[i] = v;
  };
  auto popHeap = [&]() {
    u32 r = heap[0], v = heap.back();
    heap.pop();
    if (heap.n) {
      u32 i = 0;
      for (;;) {
        u32 l = 2 * i + 1, ri = l + 1, m = i;
        if (l < heap.n && heap[l] < v)
          m = l;
        if (ri < heap.n && heap[ri] < (m == i ? v : heap[m]))
          m = ri;
        if (m == i)
          break;
        heap[i] = heap[m];
        i = m;
      }
      heap[i] = v;
    }
    return r;
  };
  Vec<u8> placed;
  placed.resize(nb);
  Vec<Block*> out;
  u32 scan = 0;
  for (u32 c = 0;;) {
    for (i32 x = (i32)c; x >= 0; x = next[(u32)x]) {
      placed[(u32)x] = 1;
      out.push(f->blocks[(u32)x]);
      for (u32 i : adj[(u32)x])
        if (!placed[es[i].to])
          pushHeap(i);
    }
    i32 pick = -1;
    while (heap.n) {
      u32 i = popHeap();
      if (!placed[es[i].to]) {
        pick = (i32)es[i].to;
        break;
      }
    }
    for (; scan < nb && pick < 0; scan++)
      if (!placed[scan] && head[scan] == (i32)scan)
        pick = (i32)scan;
    if (pick < 0)
      break;
    c = (u32)pick;
  }
  if (out.n != nb)
    return;
  bool same = true;
  for (u32 k = 0; k < nb; k++)
    same &= out[k] == f->blocks[k];
  if (same)
    return;
  for (u32 k = 0; k < nb; k++) {
    f->blocks[k] = out[k];
    out[k]->id = k;
  }
  f->cfgEpoch++;
}

// an empty block after block a in the layout
Block* Opt::newBlock(Block* a) {
  Block* B = f->newBlock(true, false);
  u32 at = 0;
  while (f->blocks[at] != a)
    at++;
  f->blocks.insert(at + 1, B);
  B->id = f->blocks.n - 1;
  f->cfgEpoch++;
  return B;
}

RIVR_NOINLINE void Opt::tidy() {
  if (M.level < 2) {
    changed = false;
    simplify();
    if (changed)
      irCleanup(f, false);
    return;
  }
  for (u32 round = 0; round < 4; round++) {
    bool any = false;
    auto clean = [&]() {
      if (changed) {
        bool keepW = wEpoch == irEpoch;
        u32 prevNext = f->nextId;
        irCleanup(f, false);
        if (keepW && f->nextId == prevNext)
          wEpoch = irEpoch;
        any = true;
        changed = false;
      }
    };
    changed = false;
    simplify();
    cse();
    clean();
    narrow(false);
    clean();
    changed = any;
    if (!changed)
      break;
  }
}

namespace {

struct TableLoad {
  u32 g;
  Inst* idx;
  u64 stride;
  i64 baseOff;
  u8 size;
  bool sign;
};

struct TablePred {
  Inst* val;
  Op cmpOp;
  u32 cmpBits;
  bool hasMask;
  i64 mask;
  bool constLeft;
  i64 cmpK;
};

bool peelGlobal(Opt& O, Inst* x, u32& g, i64& off) {
  i64 d = 0;
  for (u32 step = 0; step < 4; step++) {
    if (x->op == Op::Global) {
      const Global& gl = O.M.globals[(u32)x->imm];
      if (gl.sect != Global::RODATA || gl.refs.n || !gl.data.n)
        return false;
      g = (u32)x->imm;
      off += d;
      return true;
    }
    if (x->op == Op::Add && x->args.n == 2 && Opt::isC(x->args[1]) && !isFloatTy(x->args[1]->ty)) {
      d += x->args[1]->imm;
      x = x->args[0];
    } else if (x->op == Op::Sub && x->args.n == 2 && Opt::isC(x->args[1]) && !isFloatTy(x->args[1]->ty)) {
      d -= x->args[1]->imm;
      x = x->args[0];
    } else {
      return false;
    }
  }
  return false;
}

RIVR_NOINLINE bool matchTableLoad(Opt& O, Inst* L, TableLoad& tl) {
  if (!L || L->dead || L->op != Op::Load || L->vol || L->ty != IT_W || !L->size || L->size > 8)
    return false;
  i64 baseOff = 0;
  Inst* a = L->args[0];
  if (a->op == Op::Add && a->args.n == 2 && Opt::isC(a->args[1]) && !isFloatTy(a->args[1]->ty)) {
    baseOff += a->args[1]->imm;
    a = a->args[0];
  } else if (a->op == Op::Sub && a->args.n == 2 && Opt::isC(a->args[1]) && !isFloatTy(a->args[1]->ty)) {
    baseOff -= a->args[1]->imm;
    a = a->args[0];
  }
  if (a->op != Op::Add || a->args.n != 2)
    return false;
  u32 g = 0;
  Inst* scaled = nullptr;
  if (peelGlobal(O, a->args[0], g, baseOff))
    scaled = a->args[1];
  else if (peelGlobal(O, a->args[1], g, baseOff))
    scaled = a->args[0];
  else
    return false;
  if (scaled->op == Op::Add && scaled->args.n == 2 && Opt::isC(scaled->args[1]) && !isFloatTy(scaled->args[1]->ty)) {
    baseOff += scaled->args[1]->imm;
    scaled = scaled->args[0];
  } else if (scaled->op == Op::Sub && scaled->args.n == 2 && Opt::isC(scaled->args[1]) && !isFloatTy(scaled->args[1]->ty)) {
    baseOff -= scaled->args[1]->imm;
    scaled = scaled->args[0];
  }
  Inst* idx = scaled;
  u64 stride = 1;
  if (scaled->op == Op::Shl && scaled->args.n == 2 && Opt::isC(scaled->args[1]) && !isFloatTy(scaled->args[1]->ty) &&
      (u64)scaled->args[1]->imm < 64) {
    idx = scaled->args[0];
    stride = 1ull << (u32)scaled->args[1]->imm;
  } else if (scaled->op == Op::Mul && scaled->args.n == 2 && Opt::isC(scaled->args[1]) && !isFloatTy(scaled->args[1]->ty) &&
             scaled->args[1]->imm > 0) {
    idx = scaled->args[0];
    stride = (u64)scaled->args[1]->imm;
  }
  if (!idx || idx->dead || idx->ty != IT_W || Opt::isC(idx))
    return false;
  const Global& gl = O.M.globals[g];
  if (baseOff < 0 || (u64)baseOff + L->size > gl.data.n)
    return false;
  tl = TableLoad{g, idx, stride, baseOff, L->size, L->sign};
  return true;
}

bool matchTablePred(Inst* cmp, TablePred& tp) {
  if (!cmp || cmp->dead || !isCmp(cmp->op) || cmp->ty != IT_W || cmp->args.n != 2)
    return false;
  Inst* x = nullptr;
  i64 k = 0;
  bool swapped = false;
  if (!Opt::cmpConst(cmp->op, cmp->args[0], cmp->args[1], x, k, swapped) || x->ty != IT_W)
    return false;
  bool hasMask = false;
  i64 mask = 0;
  Inst* val = x;
  if (x->op == Op::And && x->ty == IT_W && x->args.n == 2) {
    if (Opt::isC(x->args[1]) && !isFloatTy(x->args[1]->ty)) {
      hasMask = true;
      mask = x->args[1]->imm;
      val = x->args[0];
    } else if (Opt::isC(x->args[0]) && !isFloatTy(x->args[0]->ty)) {
      hasMask = true;
      mask = x->args[0]->imm;
      val = x->args[1];
    }
  }
  if (!val || val->dead || val->ty != IT_W)
    return false;
  tp = TablePred{val, cmp->op, (u32)cmp->imm, hasMask, mask, swapped, k};
  return true;
}

bool evalTablePred(Opt& O, const TablePred& tp, i64 v) {
  i64 x = canonW(v, O.M.wordBits);
  if (tp.hasMask)
    foldBinary(Op::And, IT_W, x, tp.mask, O.M.wordBits, x);
  i64 r = 0;
  foldBinary(tp.cmpOp, IT_W, tp.constLeft ? tp.cmpK : x, tp.constLeft ? x : tp.cmpK, O.M.wordBits, r, tp.cmpBits);
  return r != 0;
}

// exact unsigned upper bound: (cond == truth) iff (u64)idx < N
RIVR_NOINLINE bool condUpperBound(Opt& O, Inst* cond, bool truth, Inst* idx, u64& N) {
  if (!cond || cond->dead || !isCmp(cond->op) || cond->ty != IT_W || cond->args.n != 2)
    return false;
  if (cond->imm == 32 && O.width(idx) > 32)
    return false;
  Inst* x = nullptr;
  i64 c = 0;
  bool swapped = false;
  if (!Opt::cmpConst(cond->op, cond->args[0], cond->args[1], x, c, swapped) || x != idx)
    return false;
  u32 cw = cond->imm == 32 ? 32u : O.M.wordBits;
  u64 uval = cond->imm == 32 ? (u64)(u32)c : ((u64)c & O.wmask());
  i64 sval = cond->imm == 32 ? (i64)(i32)c : c;
  bool nonNeg = O.width(idx) < cw;
  if (truth) {
    if (cond->op == Op::LtU && !swapped && uval > 0) {
      N = uval;
      return true;
    }
    if (cond->op == Op::LeU && !swapped && uval < ~0ull) {
      N = uval + 1;
      return true;
    }
    if (cond->op == Op::LtS && !swapped && nonNeg && sval > 0) {
      N = (u64)sval;
      return true;
    }
    if (cond->op == Op::LeS && !swapped && nonNeg && sval >= 0) {
      N = (u64)sval + 1;
      return true;
    }
  } else {
    if (cond->op == Op::LeU && swapped && uval > 0) {
      N = uval;
      return true;
    }
    if (cond->op == Op::LtU && swapped && uval < ~0ull) {
      N = uval + 1;
      return true;
    }
    if (cond->op == Op::LeS && swapped && nonNeg && sval > 0) {
      N = (u64)sval;
      return true;
    }
    if (cond->op == Op::LtS && swapped && nonNeg && sval >= 0) {
      N = (u64)sval + 1;
      return true;
    }
  }
  return false;
}

bool matchGuardPhi(Inst* phi, Inst*& loadSide, Inst*& constSide, Inst*& cond, bool& loadOnTrue) {
  if (!phi || phi->dead || phi->op != Op::Phi || phi->ty != IT_W || phi->args.n != 2 || phi->bb->preds.n != 2)
    return false;
  u32 k = 2;
  if (Opt::isC(phi->args[1]) && !isFloatTy(phi->args[1]->ty) && !Opt::isC(phi->args[0]))
    k = 0;
  else if (Opt::isC(phi->args[0]) && !isFloatTy(phi->args[0]->ty) && !Opt::isC(phi->args[1]))
    k = 1;
  else
    return false;
  loadSide = phi->args[k];
  constSide = phi->args[1 - k];
  Block *pL = phi->bb->preds[k], *pD = phi->bb->preds[1 - k];
  if (pL->preds.n != 1)
    return false;
  Block* G = pL->preds[0];
  Inst* t = G->term();
  if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1])
    return false;
  // diamond: G -> pL, pD -> phi->bb
  if (pD->preds.n == 1 && pD->preds[0] == G) {
    if (t->tgt[0] == pL && t->tgt[1] == pD) {
      cond = t->args[0];
      loadOnTrue = true;
      return true;
    }
    if (t->tgt[1] == pL && t->tgt[0] == pD) {
      cond = t->args[0];
      loadOnTrue = false;
      return true;
    }
  }
  // triangle: G (= pD) -> pL -> phi->bb, and G -> phi->bb directly
  if (G == pD) {
    if (t->tgt[0] == pL && t->tgt[1] == phi->bb) {
      cond = t->args[0];
      loadOnTrue = true;
      return true;
    }
    if (t->tgt[1] == pL && t->tgt[0] == phi->bb) {
      cond = t->args[0];
      loadOnTrue = false;
      return true;
    }
  }
  return false;
}

bool tryFoldTableRange(Opt& O, Inst* target, const TableLoad& tl, const TablePred& tp, u64 N, bool hasFixedDef, bool defPred,
                       u32& insertedBefore) {
  const u64 MAX_SCAN = 4096;
  insertedBefore = 0;
  if (!N || N > MAX_SCAN)
    return false;
  const Global& gl = O.M.globals[tl.g];
  if (tl.baseOff < 0 || (u64)tl.baseOff + tl.size > gl.data.n)
    return false;
  if ((N - 1) > (gl.data.n - (u64)tl.baseOff - tl.size) / tl.stride)
    return false;
  if (!O.dominates(tl.idx->bb, target->bb))
    return false;
  u32 tCnt = 0, fCnt = 0;
  u64 tLo = 0, tHi = 0, fLo = 0, fHi = 0;
  bool inT = false, inF = false;
  for (u64 k = 0; k < N; k++) {
    u64 raw = 0;
    if (!O.rodata(tl.g, tl.baseOff + (i64)(k * tl.stride), tl.size, raw))
      return false;
    bool pv = evalTablePred(O, tp, extConst((i64)raw, tl.size * 8, tl.sign));
    if (pv) {
      if (!inT) {
        if (++tCnt > 1 && (hasFixedDef && !defPred))
          return false;
        tLo = k;
        inT = true;
      }
      tHi = k;
      inF = false;
    } else {
      if (!inF) {
        if (++fCnt > 1 && (hasFixedDef && defPred))
          return false;
        fLo = k;
        inF = true;
      }
      fHi = k;
      inT = false;
    }
    if (tCnt > 1 && fCnt > 1)
      return false;
  }
  bool isConst = false, constVal = false, invert = false;
  u64 lo = 0, hi = 0;
  if (hasFixedDef) {
    if (!defPred) {
      if (tCnt == 0) {
        isConst = true;
        constVal = false;
      } else if (tCnt == 1) {
        lo = tLo;
        hi = tHi;
        invert = false;
      } else {
        return false;
      }
    } else if (fCnt == 0) {
      isConst = true;
      constVal = true;
    } else if (fCnt == 1) {
      lo = fLo;
      hi = fHi;
      invert = true;
    } else {
      return false;
    }
  } else if (tCnt == 0) {
    isConst = true;
    constVal = false;
  } else if (fCnt == 0) {
    isConst = true;
    constVal = true;
  } else if (tCnt == 1) {
    lo = tLo;
    hi = tHi;
    invert = false;
  } else if (fCnt == 1) {
    lo = fLo;
    hi = fHi;
    invert = true;
  } else {
    return false;
  }
  Block* b = target->bb;
  u32 pos = 0;
  if (target->op == Op::Phi)
    while (pos < b->insts.n && b->insts[pos]->op == Op::Phi)
      pos++;
  else
    pos = Opt::indexOf(b, target);
  u32 pos0 = pos;
  auto emitK = [&](u64 v) {
    Inst* c = O.insertAt(b, pos++, Op::Const, IT_W, target->loc);
    c->imm = canonW((i64)(v & O.wmask()), O.M.wordBits);
    return c;
  };
  auto emitBin = [&](Op op, Inst* a, Inst* c) {
    Inst* r = O.insertAt(b, pos++, op, IT_W, target->loc);
    addArg(r, a);
    addArg(r, c);
    return r;
  };
  Inst* res = nullptr;
  if (isConst) {
    res = emitK(constVal ? 1 : 0);
  } else if (lo == hi) {
    res = emitBin(invert ? Op::Ne : Op::Eq, tl.idx, emitK(lo));
  } else if (lo == 0) {
    Inst* kh = emitK(hi);
    res = invert ? emitBin(Op::LtU, kh, tl.idx) : emitBin(Op::LeU, tl.idx, kh);
  } else {
    Inst* sub = emitBin(Op::Add, tl.idx, emitK(0 - lo));
    // keep narrow unsigned wrap width explicit so EarlyExit can vectorize byte/halfword lane ranges
    u32 w = O.width(tl.idx);
    if (w <= 8 && hi < 256) {
      Inst* z = O.insertAt(b, pos++, Op::ZExt, IT_W, target->loc);
      z->imm = 8;
      addArg(z, sub);
      sub = z;
    } else if (w <= 16 && hi < 65536) {
      Inst* z = O.insertAt(b, pos++, Op::ZExt, IT_W, target->loc);
      z->imm = 16;
      addArg(z, sub);
      sub = z;
    }
    Inst* kl = emitK(hi - lo);
    res = invert ? emitBin(Op::LtU, kl, sub) : emitBin(Op::LeU, sub, kl);
  }
  if (target->op != Op::Phi)
    insertedBefore = pos - pos0;
  O.replace(target, res);
  return true;
}

// immutable .rodata table predicates that hold on one contiguous interval
// [lo, hi] become a single range test (idx - lo) <=u (hi - lo)
void foldTableLookups(Opt& O) {
  bool haveDom = false;
  Vec<Opt::Fact>& fs = O.scrFacts;
  for (Block* b : irRPO(O.f)) {
    bool gotFacts = false;
    for (u32 j = 0; j < b->insts.n; j++) {
      Inst* i = b->insts[j];
      if (i->dead)
        continue;
      u32 ins = 0;
      TablePred tp{};
      TableLoad tl{};
      if (isCmp(i->op) && matchTablePred(i, tp)) {
        if (tp.val->op == Op::Load && matchTableLoad(O, tp.val, tl)) {
          u64 N = 0;
          u32 w = O.width(tl.idx);
          if (w <= 12)
            N = 1ull << w;
          if (!gotFacts) {
            if (!haveDom) {
              O.dominators();
              haveDom = true;
            }
            fs.clear();
            O.factsAt(b, fs);
            gotFacts = true;
          }
          for (const Opt::Fact& F : fs) {
            u64 cand = 0;
            if (condUpperBound(O, F.c, F.v, tl.idx, cand) && (!N || cand < N))
              N = cand;
          }
          if (N && tryFoldTableRange(O, i, tl, tp, N, false, false, ins))
            j += ins;
        } else if (tp.val->op == Op::Select && tp.val->args.n == 3) {
          Inst* sel = tp.val;
          Inst *loadArm = nullptr, *constArm = nullptr;
          bool loadOnTrue = false;
          if (Opt::isC(sel->args[2]) && !isFloatTy(sel->args[2]->ty)) {
            loadArm = sel->args[1];
            constArm = sel->args[2];
            loadOnTrue = true;
          } else if (Opt::isC(sel->args[1]) && !isFloatTy(sel->args[1]->ty)) {
            loadArm = sel->args[2];
            constArm = sel->args[1];
            loadOnTrue = false;
          }
          u64 N = 0;
          if (loadArm && matchTableLoad(O, loadArm, tl) && condUpperBound(O, sel->args[0], loadOnTrue, tl.idx, N) &&
              tryFoldTableRange(O, i, tl, tp, N, true, evalTablePred(O, tp, constArm->imm), ins))
            j += ins;
        } else if (tp.val->op == Op::Phi) {
          Inst *loadArm = nullptr, *constArm = nullptr, *cond = nullptr;
          bool loadOnTrue = false;
          u64 N = 0;
          if (matchGuardPhi(tp.val, loadArm, constArm, cond, loadOnTrue) && matchTableLoad(O, loadArm, tl) &&
              condUpperBound(O, cond, loadOnTrue, tl.idx, N) &&
              tryFoldTableRange(O, i, tl, tp, N, true, evalTablePred(O, tp, constArm->imm), ins))
            j += ins;
        }
      } else if (i->op == Op::Select && i->ty == IT_W && i->args.n == 3) {
        Inst *predArm = nullptr, *constArm = nullptr;
        bool loadOnTrue = false;
        if (Opt::isC(i->args[2]) && !isFloatTy(i->args[2]->ty) && (i->args[2]->imm == 0 || i->args[2]->imm == 1)) {
          predArm = i->args[1];
          constArm = i->args[2];
          loadOnTrue = true;
        } else if (Opt::isC(i->args[1]) && !isFloatTy(i->args[1]->ty) && (i->args[1]->imm == 0 || i->args[1]->imm == 1)) {
          predArm = i->args[2];
          constArm = i->args[1];
          loadOnTrue = false;
        }
        u64 N = 0;
        if (predArm && matchTablePred(predArm, tp) && tp.val->op == Op::Load && matchTableLoad(O, tp.val, tl) &&
            condUpperBound(O, i->args[0], loadOnTrue, tl.idx, N) &&
            tryFoldTableRange(O, i, tl, tp, N, true, constArm->imm != 0, ins))
          j += ins;
      } else if (i->op == Op::Phi) {
        Inst *predArm = nullptr, *constArm = nullptr, *cond = nullptr;
        bool loadOnTrue = false;
        u64 N = 0;
        if (matchGuardPhi(i, predArm, constArm, cond, loadOnTrue) && (constArm->imm == 0 || constArm->imm == 1) &&
            matchTablePred(predArm, tp) && tp.val->op == Op::Load && matchTableLoad(O, tp.val, tl) &&
            condUpperBound(O, cond, loadOnTrue, tl.idx, N) &&
            tryFoldTableRange(O, i, tl, tp, N, true, constArm->imm != 0, ins))
          j += ins;
      }
    }
  }
}

}  // namespace

RIVR_NOINLINE void Opt::fixpoint(bool late) {
  if (M.level < 2) {
    changed = false;
    sroa();
    promote();
    deadSlots();
    if (changed)
      irCleanup(f);
    for (u32 round = 0; round < 8; round++) {
      changed = false;
      simplify();
      foldBranches();
      mergeBlocks();
      forward();
      if (!changed)
        break;
      irCleanup(f);
    }
    changed = false;
    cse();
    if (changed) {
      simplify();
      irCleanup(f);
    }
    return;
  }
  bool didAny = false;
  for (u32 round = 0; round < 4; round++) {
    bool any = false;
    auto clean = [&](bool cyc = false) {
      if (changed) {
        bool keepW = wEpoch == irEpoch;
        u32 prevNext = f->nextId;
        irCleanup(f, cyc);
        if (keepW && f->nextId == prevNext)
          wEpoch = irEpoch;
        any = true;
        didAny = true;
        changed = false;
      }
    };
    u64 c1 = f->cfgEpoch;
    changed = false;
    simplify();
    dominatingConditions();
    if (!late)
      foldTableLookups(*this);
    foldBranches();
    if (f->cfgEpoch != c1) {
      clean();
      c1 = f->cfgEpoch;
    }
    mergeBlocks();
    forward();
    if (f->cfgEpoch != c1)
      clean();
    cse();
    hoistCommon();
    sinkCommon();
    if (!late) {
      sroa();
      promote();
      deadSlots();
    }
    loads();
    thread();
    clean();
    u64 c4 = f->cfgEpoch;
    boundedIncrements();
    mergeConditions();
    ifConvert();
    if (f->cfgEpoch != c4)
      clean();
    narrow(false);
    narrowLoads();
    clean();
    changed = any;
    if (!changed)
      break;
  }
  if (didAny && !f->cleanCyclic)
    irCleanup(f, true);
}

// Factors common constant left-shifts and groups unshifted terms in integer Add
// trees within a block: (a<<k)+(b<<k) -> (a+b)<<k, building balanced trees so
// vectorization and widening-add selection fuse pairs and cut critical-path depth.
bool Opt::factorAddShifts() {
  bool any = false;
  struct Term {
    Inst *base, *orig;
    u32 sh;
  };
  Vec<Term> terms;
  Vec<Inst*> work, created, consts, groups, items;
  Vec<u32> shifts;
  for (Block* b : f->blocks) {
    for (u32 idx = 0; idx < b->insts.n; idx++) {
      Inst* root = b->insts[idx];
      if (root->dead || root->op != Op::Add || isVecTy(root->ty) || isFloatTy(root->ty))
        continue;
      auto isChildAdd = [&](Inst* x) { return x->op == Op::Add && x->ty == root->ty && x->bb == b && irSoleUser(x) != nullptr; };
      if (!isChildAdd(root->args[0]) && !isChildAdd(root->args[1]))
        continue;
      // Only process the top of an Add tree in this block
      bool isRoot = true;
      for (Inst* u : root->users)
        if (!u->dead && u->op == Op::Add && u->ty == root->ty && u->bb == b) {
          isRoot = false;
          break;
        }
      if (!isRoot)
        continue;
      terms.clear();
      work.clear();
      work.push(root);
      while (work.n && terms.n < 32) {
        Inst* x = work.back();
        work.pop();
        if (x->op == Op::Add && x->ty == root->ty && x->bb == b && (x == root || irSoleUser(x))) {
          work.push(x->args[1]);
          work.push(x->args[0]);
          continue;
        }
        if (x->op == Op::Shl && x->ty == root->ty && x->bb == b && irSoleUser(x) && isC(x->args[1]) &&
            x->args[1]->imm > 0 && x->args[1]->imm < (i64)M.wordBits)
          terms.push(Term{x->args[0], x, (u32)x->args[1]->imm});
        else
          terms.push(Term{x, x, 0});
      }
      if (work.n || terms.n < 3)
        continue;
      // Check if any shift > 0 has >= 2 terms or unshifted terms are split by shifted ones
      bool worth = false;
      u32 nZero = 0;
      bool sawShift = false, zeroAfterShift = false;
      for (u32 i = 0; i < terms.n; i++) {
        if (terms[i].sh == 0) {
          nZero++;
          if (sawShift)
            zeroAfterShift = true;
        } else {
          sawShift = true;
          for (u32 j = i + 1; j < terms.n; j++)
            if (terms[j].sh == terms[i].sh) {
              worth = true;
              break;
            }
        }
      }
      if (!worth && !(nZero >= 2 && zeroAfterShift))
        continue;

      created.clear();
      auto mkAdd = [&](Inst* x, Inst* y) -> Inst* {
        Inst* a = f->newInst(Op::Add, root->ty, b, root->loc, x, y);
        created.push(a);
        return a;
      };
      auto sumBalanced = [&](Vec<Inst*>& v) -> Inst* {
        u32 n = v.n;
        while (n > 1) {
          u32 o = 0;
          for (u32 k = 0; k + 1 < n; k += 2)
            v[o++] = mkAdd(v[k], v[k + 1]);
          if (n & 1)
            v[o++] = v[n - 1];
          n = o;
        }
        return v[0];
      };

      // Collect distinct shift amounts in ascending order (0 first)
      shifts.clear();
      for (const Term& t : terms) {
        bool seen = false;
        for (u32 s : shifts)
          if (s == t.sh) {
            seen = true;
            break;
          }
        if (!seen)
          shifts.push(t.sh);
      }
      for (u32 i = 0; i < shifts.n; i++)
        for (u32 j = i + 1; j < shifts.n; j++)
          if (shifts[j] < shifts[i])
            std::swap(shifts[i], shifts[j]);

      // Keep constant terms at the root so (sum + (1 << (s-1))) >> s still fuses to rshrn
      consts.clear();
      groups.clear();
      for (u32 sh : shifts) {
        items.clear();
        Inst* singleOrig = nullptr;
        for (const Term& t : terms)
          if (t.sh == sh) {
            if (sh == 0 && isC(t.base))
              consts.push(t.base);
            else {
              items.push(t.base);
              singleOrig = t.orig;
            }
          }
        if (!items.n)
          continue;
        if (sh == 0) {
          groups.push(sumBalanced(items));
        } else if (items.n == 1) {
          groups.push(singleOrig);
        } else {
          Inst* s = sumBalanced(items);
          Inst* c = f->newConst(sh, IT_W, b, root->loc);
          created.push(c);
          Inst* sl = f->newInst(Op::Shl, root->ty, b, root->loc, s, c);
          created.push(sl);
          groups.push(sl);
        }
      }
      if (!groups.n)
        continue;
      Inst* res = sumBalanced(groups);
      for (Inst* c : consts)
        res = mkAdd(res, c);
      // Insert created instructions right before root
      u32 oldN = b->insts.n;
      b->insts.resize(oldN + created.n);
      for (u32 k = oldN; k > idx; k--)
        b->insts[k + created.n - 1] = b->insts[k - 1];
      for (u32 k = 0; k < created.n; k++)
        b->insts[idx + k] = created[k];
      idx += created.n;
      replace(root, res);
      kill(root);
      any = true;
    }
  }
  return any;
}

// -Os and -O1 leave out what copies code for speed: vector loops (with their
// scalar remainders), unrolling that grows, rotation, DFA path copies
void Opt::run() {
  if (!f->blocks.n)
    return;
  fixpoint();
  i32 unswitchBudget = -1;
  if (!lean()) {
    // Split invariant branches while the vectorizer still sees counted loop headers.
    if ((M.features & FT_VEC) && M.vec.regs && unswitchLoops(unswitchBudget, true)) {
      irCleanup(f, false);
      fixpoint();
    }
    if (factorAddShifts())
      irCleanup(f, false);
    changed = false;
    for (Block* b : f->blocks) {
      combineLoads(b);
      combineStores(b);
    }
    if (changed)
      irCleanup(f, false);
    if (hoistInvariants(true)) {
      irCleanup(f, false);
      tidy();
    }
  }
  if ((M.features & FT_REP_MEM) && (M.size || (M.level >= 2 && (M.features & (FT_ERMS | FT_FSRM)))) && recognizeMemLoops()) {
    irCleanup(f, false);
    fixpoint();
  }
  if (!lean() && (M.features & FT_VEC) && M.vec.regs)
    setZeroAbove();
  bool dirty = !lean() && vectorize(M, f);
  postVec = true;
  if (!lean() && (M.features & FT_FSELECT)) {
    changed = false;
    ifConvert();
    if (changed) {
      irCleanup(f, false);
      dirty = true;
    }
  }
  if (((M.features & (FT_CRC32 | FT_CRC32C)) || (!lean() && M.level >= 2)) && recognizeCrc32()) {
    irCleanup(f, false);
    fixpoint();
    dirty = true;
  }
  // unrolled code simplified may decide further loops (-Os: those that
  // shrink, unroll())
  for (u32 round = 0; round < 4; round++) {
    bool any = unrollLoops();
    if (!any && !dirty)
      break;
    dirty = false;
    irCleanup(f);
    fixpoint();
    if (!any)
      break;
  }
  if (!lean()) {
    if (rotateLoops()) {
      irCleanup(f, false);
      fixpoint(true);
    }
    if (promoteLoops()) {
      irCleanup(f);
      changed = false;
      loads();
      if (changed)
        irCleanup(f, false);
      tidy();
    }
    if (unswitchLoops(unswitchBudget, false)) {
      irCleanup(f, false);
      fixpoint(true);
    }
    if (hoistInvariants()) {
      irCleanup(f, false);
      changed = false;
      loads();
      if (changed)
        irCleanup(f, false);
      tidy();
    }
    if (unrollRuntime(M, f)) {
      irCleanup(f, false);
      fixpoint(true);
    }
  }
  if (M.level >= 2) {
    if (strengthReduce()) {
      irCleanup(f, false);
      tidy();
    }
    if (reassociateByRank()) {
      irCleanup(f, false);
      tidy();
    }
  }
  if (!lean() && dfaThread()) {
    irCleanup(f, false);
    fixpoint(true);
  }
  // branches decided by ranges known on edges, once range compares and
  // the DFA paths have their shape
  if (!lean()) {
    threadBudget = -1;
    changed = false;
    thread();
    if (changed) {
      irCleanup(f, false);
      fixpoint(true);
    }
  }
  if (M.level >= 2) {
    changed = false;
    bool stable = loads(true);
    if (changed)
      irCleanup(f, false);
    if (M.size < 2 && (changed || stable) && loadPRE(!changed)) {
      irCleanup(f, false);
      tidy();
    }
    if (!lean() && sinkLoopStores()) {
      irCleanup(f);
      changed = false;
      loads();
      if (changed)
        irCleanup(f, false);
      tidy();
    }
  }
  if (!lean() && replaceArrayRefs()) {
    irCleanup(f, false);
    tidy();
    if (reassociateByRank()) {
      irCleanup(f, false);
      tidy();
    }
  }
  changed = false;
  if (M.level >= 2) {
    loadIn.reset();
    loadOut.reset();
    loadOutValid = false;
    deadStores();
    dseIn.reset();
  }
  for (Block* b : f->blocks) {
    combineLoads(b);
    combineStores(b);
    combineConstStores(b);
  }
  if (changed)
    irCleanup(f, false);
  if (M.level >= 2 && (narrowCompares() | narrowDivisions())) {
    narrow();
    irCleanup(f, false);
  }
  if ((M.features & FT_PREFETCH) && !M.size && M.level >= 3 && prefetchLoops())
    irCleanup(f, false);
  if (!lean() && slpVectorize(M, f))
    irCleanup(f, false);
  // as GCC, from -O2 on (its widening_mul pass)
  if (M.contract && M.level >= 2) {
    changed = false;
    contract();
    if (changed)
      irCleanup(f, false);
  }
  if (splitCritical())
    irCleanup(f, false);
  if (!f->cleanCyclic)
    irCleanup(f, true);
  setZeroAbove();
}

void Opt::trimScratch() {
  trimNestedVec(loadIn, 64, 1024);
  trimNestedVec(loadOut, 64, 1024);
  loadOutValid = false;
  trimNestedVec(dseIn, 64, 1024);
  rpo = {};
  order = {};
  idom = {};
  static constexpr TrimSlot slots[] = {
      TRIM_SLOT(Opt, btab),
      TRIM_SLOT(Opt, simpWl),
      TRIM_SLOT(Opt, simpIn),
      TRIM_SLOT(Opt, rank),
      TRIM_SLOT(Opt, fedAt),
      TRIM_SLOT(Opt, seenAt),
      TRIM_SLOT(Opt, treeAt),
      TRIM_SLOT(Opt, height),
      TRIM_SLOT(Opt, fedMemo),
      TRIM_SLOT(Opt, outerLoop),
      TRIM_SLOT(Opt, loopHeaders),
      TRIM_SLOT(Opt, firstKid),
      TRIM_SLOT(Opt, nextSib),
      TRIM_SLOT(Opt, domIn),
      TRIM_SLOT(Opt, domOut),
      TRIM_SLOT(Opt, ents),
      TRIM_SLOT(Opt, heads),
      TRIM_SLOT(Opt, dfaMade),
      TRIM_SLOT(Opt, slotEscapes),
      TRIM_SLOT(Opt, slotReachBits),
      TRIM_SLOT(Opt, slotBit),
      TRIM_SLOT(Opt, aoVal),
      TRIM_SLOT(Opt, blkMem),
      TRIM_SLOT(Opt, scrMemOps),
      TRIM_SLOT(Opt, memOpIdx),
      TRIM_SLOT(Opt, scrDem),
      TRIM_SLOT(Opt, scrByte),
      TRIM_SLOT(Opt, scrByte2),
      TRIM_SLOT(Opt, scrU32),
      TRIM_SLOT(Opt, scrU32b),
      TRIM_SLOT(Opt, scrI32),
      TRIM_SLOT(Opt, scrI32b),
      TRIM_SLOT(Opt, scrI16),
      TRIM_SLOT(Opt, scrU64),
      TRIM_SLOT(Opt, scrBlocks),
      TRIM_SLOT(Opt, scrBlocks2),
      TRIM_SLOT(Opt, scrInsts),
      TRIM_SLOT(Opt, scrInsts2),
      TRIM_SLOT(Opt, scrInsts3),
      TRIM_SLOT(Opt, scrAv),
      TRIM_SLOT(Opt, scrWl),
      TRIM_SLOT(Opt, scrFacts),
      TRIM_SLOT(Opt, scrHEnts),
      TRIM_SLOT(Opt, scrBytes),
      TRIM_SLOT(Opt, scrBytes2),
      TRIM_SLOT(Opt, dseOps),
      TRIM_SLOT(Opt, availSeen),
      TRIM_SLOT(Opt, unrollEnv),
      TRIM_SLOT(Opt, unrollSlotOf),
      TRIM_SLOT(Opt, unrollMap),
  };
  trimVecTable(this, slots, countof(slots));
  if (!aoVal.n || (size_t)aoSeen.cap * sizeof(u32) > 16384) {
    aoVal.reset();
    aoSeen.reset();
    aoGen = 0;
  }
  if (!fedAt.n && !seenAt.n)
    stamp = 0;
  if (!treeAt.n)
    tree = 0;
  if (!aoSeen.n)
    aoGen = 0;
  if (!availSeen.n)
    availGen = 0;
}

static Opt& getOpt(IRModule& m, IRFunc* f) {
  static Opt* pool = nullptr;
  if (!pool || &pool->M != &m) {
    delete pool;
    pool = new Opt(m, f);
    return *pool;
  }
  Opt& o = *pool;
  o.f = f;
  o.resetEpochs();
  if (o.stamp > 0x7fffffffu) {
    o.fedAt.fill(0);
    o.seenAt.fill(0);
    o.stamp = 0;
  }
  if (o.tree > 0x7fffffffu) {
    o.treeAt.fill(0);
    o.tree = 0;
  }
  o.extPath.clear();
  o.knownMem.clear();
  return o;
}

// after the generic expansion (-O1): its shifts, masks and constants
// simplified, shared and narrowed like the optimizer's own code; the
// address induction variables by the target's address modes
void tidyExpanded(IRModule& m, IRFunc* f, u32 level) {
  if (!level)
    return;
  Opt& o = getOpt(m, f);
  o.expanded = true;
  irCleanup(f, false);
  o.tidy();
  if (level >= 2) {
    o.preheaders();
    if (o.hoistInvariants())
      irCleanup(f, false);
    if (o.reduceIVs()) {
      irCleanup(f, false);
      o.tidy();
    }
    if (m.features & FT_CLOOP) {
      o.setZeroAbove();
      if (o.countedLoops()) {
        irCleanup(f, false);
        o.tidy();
      }
    }
    if (o.lftr()) {
      irCleanup(f, false);
      o.tidy();
    }
    if (m.balance && !m.size && o.balanceSums())
      irCleanup(f, false);
    if (o.placeSteps())
      irCleanup(f, false);
    o.preheaders();
    if (o.hoistInvariants())
      irCleanup(f, false);
    o.sinkFromLoops();
  }
  // the edge blocks kept for slot ends are bypassed where they are empty now
  Vec<u8> emptied;
  if (colorSlots(f, emptied)) {
    o.forward(&emptied);
    irCleanup(f, false);
  }
  if (o.collapsePhiBlocks())
    irCleanup(f, false);
  if (!f->cleanCyclic)
    irCleanup(f, true);
  o.layout();
  o.sinkCompares();
  o.setZeroAbove();
  o.trimScratch();
}

void optimize(IRModule& m, IRFunc* f, u32 level) {
  if (!level)
    return;
  Opt& o = getOpt(m, f);
  o.run();
  o.trimScratch();
}

// Stack slot coloring (LLVM's StackColoring): a slot is live from each use
// of its address (through address arithmetic: a load, store, call, any
// effect) forward to its SlotEnd markers, a dataflow over the CFG; a slot
// whose address only loads and stores use also only up to its last use.
// Slots live at one point interfere (Chaitin et al., "Register allocation
// via coloring", 1981), colored greedily, the largest slot first.
bool colorSlots(IRFunc* f, Vec<u8>& emptied) {
  u32 ns = f->slots.n, nb = f->blocks.n;
  if (!ns)
    return false;
  Vec<Inst*> addrs, work, occs;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts)
      if (!i->dead && i->op == Op::Slot && f->slots[(u32)i->imm].size)
        addrs.push(i);
  msort(addrs, [](Inst* a, Inst* b) { return a->imm < b->imm; });
  // candidates by slot (those with uses), whether their address escapes,
  // and by instruction the chain of the candidates whose address it uses,
  // (candidate, next) in link
  Vec<i32> cand;
  cand.assign(ns, -1);
  Vec<u32> slot, stamp, head;
  Vec<u8> esc;
  stamp.assign(f->nextId, 0);
  head.assign(f->nextId, 0);
  Vec<Pair<u32, u32>> link;
  link.add();
  for (u32 k = 0; k < addrs.n; k++) {
    u32 s = (u32)addrs[k]->imm, mark = s + 1;
    stamp[addrs[k]->id] = mark;
    work.push(addrs[k]);
    while (work.n) {
      Inst* x = work.back();
      work.pop();
      for (Inst* u : x->users) {
        if (u->dead || u->op == Op::DbgValue || stamp[u->id] == mark)
          continue;
        stamp[u->id] = mark;
        if (isPure(u) && u->op != Op::Load && u->op != Op::VLoad)
          work.push(u);
        else
          occs.push(u);
      }
    }
    if ((k + 1 < addrs.n && addrs[k + 1]->imm == (i64)s) || !occs.n)
      continue;
    cand[s] = (i32)slot.n;
    slot.push(s);
    esc.push((u8)0);
    for (Inst* u : occs) {
      Op o = u->op;
      bool access = o == Op::Load || o == Op::VLoad || o == Op::Prefetch || o == Op::Store || o == Op::VStore;
      for (u32 j = 1; j < u->args.n; j++)
        access &= stamp[u->args[j]->id] != mark;
      esc.back() |= !access;
      link.push(makePair(slot.n - 1, head[u->id]));
      head[u->id] = link.n - 1;
    }
    occs.clear();
  }
  Vec<u32> to;
  to.resize(ns);
  for (u32 s = 0; s < ns; s++)
    to[s] = s;
  // without candidates nothing interferes
  auto color = [&]() {
    u32 n = slot.n, W = (n + 63) / 64;
    auto on = [](u64* v, u32 c) { v[c / 64] |= 1ull << (c % 64); };
    auto off = [](u64* v, u32 c) { v[c / 64] &= ~(1ull << (c % 64)); };
    auto has = [](const u64* v, u32 c) { return (v[c / 64] >> (c % 64) & 1) != 0; };
    auto events = [&](Block* b, auto fn) {
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (i->op == Op::SlotEnd && cand[(u32)i->imm] >= 0)
          fn((u32)cand[(u32)i->imm], true);
        for (u32 l = head[i->id]; l; l = link[l].second)
          fn(link[l].first, false);
      }
    };
    // per block the candidates it makes live and those it ends; live in and
    // out forward to the fixpoint, and backward the blocks from which a use
    // follows, which limit those that do not escape
    Vec<u64> gen, kill, in, out, use, escs, row, live;
    gen.resize(nb * W);
    kill.resize(nb * W);
    in.resize(nb * W);
    out.resize(nb * W);
    use.resize(nb * W);
    escs.resize(W);
    for (u32 c = 0; c < n; c++)
      if (esc[c])
        on(escs.p, c);
    for (u32 k = 0; k < nb; k++) {
      Block* b = f->blocks[k];
      b->id = k;
      u64 *g = &gen[k * W], *e = &kill[k * W];
      events(b, [&](u32 c, bool end) {
        on(end ? e : g, c);
        off(end ? g : e, c);
        if (!end)
          on(&use[k * W], c);
      });
    }
    const Vec<Block*>& rpo = irRPO(f);
    for (bool again = true; again;) {
      again = false;
      for (Block* b : rpo) {
        u32 at = b->id * W;
        for (u32 w = 0; w < W; w++) {
          u64 iv = in[at + w];
          for (Block* p : b->preds)
            iv |= out[p->id * W + w];
          in[at + w] = iv;
          u64 o = gen[at + w] | (iv & ~kill[at + w]);
          if (o != out[at + w]) {
            out[at + w] = o;
            again = true;
          }
        }
      }
    }
    for (bool again = true; again;) {
      again = false;
      for (u32 r = rpo.n; r-- > 0;) {
        Block* b = rpo[r];
        u32 at = b->id * W;
        for (u32 w = 0; w < W; w++) {
          u64 u = use[at + w];
          for (Block* s : b->succs)
            u |= use[s->id * W + w];
          if (u != use[at + w]) {
            use[at + w] = u;
            again = true;
          }
        }
      }
    }
    // interference: what is live where a candidate becomes live
    row.resize(n * W);
    live.resize(W);
    for (Block* b : f->blocks) {
      u64* m = &use[b->id * W];
      for (u32 w = 0; w < W; w++) {
        m[w] |= escs[w];
        live[w] = in[b->id * W + w] & m[w];
      }
      for (u32 w = 0; w < W; w++)
        for (u64 x = live[w]; x; x &= x - 1)
          for (u32 v = 0; v < W; v++)
            row[(w * 64 + (u32)__builtin_ctzll(x)) * W + v] |= live[v];
      events(b, [&](u32 c, bool end) {
        if (end) {
          off(live.p, c);
        } else if (!has(live.p, c)) {
          for (u32 w = 0; w < W; w++)
            row[c * W + w] |= live[w];
          on(live.p, c);
        }
      });
    }
    Vec<u32> order, rep;
    for (u32 c = 0; c < n; c++)
      order.push(c);
    msort(order, [&](u32 a, u32 b) { return f->slots[slot[a]].size > f->slots[slot[b]].size; });
    // a color's members and what interferes with them
    Vec<u64> mem, crow;
    for (u32 c : order) {
      u32 k = 0;
      for (; k < rep.n; k++) {
        bool clash = has(&crow[k * W], c);
        for (u32 w = 0; w < W && !clash; w++)
          clash = (row[c * W + w] & mem[k * W + w]) != 0;
        if (!clash)
          break;
      }
      if (k == rep.n) {
        rep.push(slot[c]);
        mem.resize(rep.n * W);
        crow.resize(rep.n * W);
      }
      on(&mem[k * W], c);
      for (u32 w = 0; w < W; w++)
        crow[k * W + w] |= row[c * W + w];
      Slot &r = f->slots[rep[k]], &s = f->slots[slot[c]];
      if (rep[k] == slot[c])
        continue;
      to[slot[c]] = rep[k];
      r.align = r.align > s.align ? r.align : s.align;
      s = Slot{0, 1};
    }
  };
  if (slot.n >= 2)
    color();
  // slots nothing uses need no memory
  for (u32 s = 0; s < ns; s++)
    if (cand[s] < 0)
      f->slots[s] = Slot{0, 1};
  for (DbgVar& v : f->dbgVars)
    if (v.slot >= 0)
      v.slot = cand[v.slot] < 0 ? -1 : (i32)to[v.slot];
  // the blocks that lose ends, by id
  bool any = false;
  emptied.assign(nb, 0);
  for (u32 j = 0; j < nb; j++) {
    Block* b = f->blocks[j];
    b->id = j;
    u32 k = 0;
    for (Inst* i : b->insts) {
      if (i->op == Op::Slot)
        i->imm = to[(u32)i->imm];
      if (i->op != Op::SlotEnd)
        b->insts[k++] = i;
    }
    emptied[j] = k < b->insts.n;
    any |= k < b->insts.n;
    b->insts.resize(k);
  }
  return any;
}
