// rivr - SSA optimizations: loops, unrolling, rotation, LICM, IVs and promotion
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "opt.h"

RIVR_NOINLINE bool Opt::extendedFrom(Inst* x, u32 b, bool sign, u32 depth) {
  switch (x->op) {
  case Op::SExt: return sign && x->imm <= b;
  case Op::ZExt:
  case Op::UAddSat: return sign ? x->imm < b : x->imm <= b;
  case Op::Load:
  case Op::Arg:
    return x->size && x->size * 8u <= b && (x->sign == sign || (!x->sign && sign && x->size * 8u < b));
  case Op::Const:
    if (isFloatTy(x->ty))
      return false;
    return sign ? b >= 64 || (x->imm >= -(1ll << (b - 1)) && x->imm < (1ll << (b - 1)))
                : x->imm >= 0 && (b >= 63 || x->imm < (1ll << b));
  case Op::Phi: {
    for (const ExtStep& e : extPath)
      if (e.x == x && e.b == b && e.sign == sign)
        return true;
    if (!depth)
      return false;
    extPath.push(ExtStep{x, b, sign});
    bool ok = true;
    for (Inst* a : x->args)
      if (a != x && !extendedFrom(a, b, sign, depth - 1)) {
        ok = false;
        break;
      }
    extPath.pop();
    return ok;
  }
  case Op::Select: return depth && extendedFrom(x->args[1], b, sign, depth - 1) && extendedFrom(x->args[2], b, sign, depth - 1);
  case Op::SMin:
  case Op::SMax:
  case Op::UMin:
  case Op::UMax: return depth && extendedFrom(x->args[0], b, sign, depth - 1) && extendedFrom(x->args[1], b, sign, depth - 1);
  case Op::Add: return depth && fitsIncrement(x, b, sign, depth - 1);
  default: return false;
  }
}

RIVR_NOINLINE bool Opt::below(Inst* c, bool truth, Inst* v, u32 b, bool sign) {
  if (truth) {
    bool ok = c->op == Op::LtS ? (!c->imm || sign || (u32)c->imm > b) : (c->op == Op::LtU && !sign);
    if (ok && c->args[0] == v && extendedFrom(c->args[1], b, sign, 2))
      return true;
  }
  // An already extended counter can only overflow on increment at its maximum.
  if ((truth ? c->op == Op::Ne : c->op == Op::Eq) && isK(c->args[1], (i64)lowMask(b - sign))) {
    Inst* x = c->args[0];
    if (x == v || ((u32)c->imm == b && v->op == (sign ? Op::SExt : Op::ZExt) && (u32)v->imm == b && x == v->args[0]))
      return true;
  }
  if (!sign && isK(v, 0) && c->args.n == 2 && (truth ? c->op == Op::Ne : c->op == Op::Eq)) {
    Inst* n = isK(c->args[1], 0) ? c->args[0] : isK(c->args[0], 0) ? c->args[1]
                                                                   : nullptr;
    if (n && ((u32)c->imm == b || extendedFrom(n, b, false, 2)))
      return true;
  }
  return false;
}

// a branch on p < n with n a b-bit value dominates x
RIVR_NOINLINE bool Opt::guardedBelow(Inst* x, Inst* p, u32 b, bool sign) {
  for (i32 d = (i32)x->bb->id; d > 0 && idom[d] >= 0 && idom[d] != d; d = idom[d]) {
    Block* D = f->blocks[(u32)d];
    if (D->preds.n != 1)
      continue;
    Inst* t = D->preds[0]->term();
    if (t && t->op == Op::CondBr && t->tgt[0] != t->tgt[1] &&
        ((t->tgt[0] == D && below(t->args[0], true, p, b, sign)) ||
         (t->tgt[1] == D && below(t->args[0], false, p, b, sign))))
      return true;
  }
  return false;
}

// The branch controlling the edge, through single-predecessor blocks.
RIVR_NOINLINE static Inst* edgeTest(Block* blk, u32 k, bool& truth) {
  Block *to = blk, *p = blk->preds[k];
  for (;;) {
    Inst* t = p->term();
    if (!t)
      return nullptr;
    if (t->op == Op::CondBr && (t->tgt[0] == to) != (t->tgt[1] == to)) {
      truth = t->tgt[0] == to;
      return t->args[0];
    }
    if (p == blk || t->op != Op::Br || p->preds.n != 1)
      return nullptr;
    to = p;
    p = p->preds[0];
  }
}

RIVR_NOINLINE bool Opt::edgeBelow(Block* blk, u32 k, Inst* v, u32 b, bool sign) {
  bool truth;
  Inst* c = edgeTest(blk, k, truth);
  return c && below(c, truth, v, b, sign);
}

// If p < limit guards p + 1, or p + 1 < limit guards the backedge,
// the phi stays within max(seed, limit). Leave room for the increment
// even when the test or the update is narrower than a word.
RIVR_NOINLINE u32 Opt::inductionWidth(Inst* p) {
  u32 W = M.wordBits;
  if (p->args.n != 2 || p->bb->preds.n != 2)
    return W;
  auto bound = [&](Inst* v) { return boundsOf(v, nullptr, nullptr).u; };
  for (u32 k = 0; k < 2; k++) {
    u32 room = W;
    auto peel = [&](Inst* v) {
      if (v->op != Op::ZExt && v->op != Op::SExt)
        return v;
      room = std::min(room, (u32)v->imm - (v->op == Op::SExt));
      return v->args[0];
    };
    Inst *next = p->args[k], *add = peel(next);
    if (add->op != Op::Add || add->args[0] != p || !isK(add->args[1], 1))
      continue;
    bool truth;
    Inst* c = edgeTest(p->bb, k, truth);
    if (!c || !truth || (c->op != Op::LtU && c->op != Op::LtS))
      continue;
    Inst* v = peel(c->args[0]);
    if (v != p && v != next && v != add)
      continue;
    u32 cmp = c->imm ? (u32)c->imm : W;
    Inst* limit = c->args[1];
    // A negative offset can only lower a nonnegative signed bound. In
    // an unsigned comparison the same subtraction can wrap above it.
    if (c->op == Op::LtS && limit->op == Op::Add && isC(limit->args[1]) && canonW(limit->args[1]->imm, cmp) < 0)
      limit = limit->args[0];
    u32 bits = std::max(bound(p->args[1 - k]), bound(limit));
    if (bits < room && bits < cmp - (c->op == Op::LtS))
      return bits;
  }
  return W;
}

// x = p + 1 for a b-bit p is a b-bit value where p < n for a b-bit n: a
// branch on it dominates x, or every value entering the phi p is below
// such an n (x itself, or its extension, by induction). Then p is below
// the largest b-bit value, which x is at most.
RIVR_NOINLINE bool Opt::fitsIncrement(Inst* x, u32 b, bool sign, u32 depth) {
  if (x->op != Op::Add || x->ty != IT_W || !isK(x->args[1], 1))
    return false;
  Inst* p = x->args[0];
  auto own = [&](Inst* v) { return v == x || (v->op == (sign ? Op::SExt : Op::ZExt) && v->args[0] == x && v->imm == b); };
  if (p->op == Op::Phi) {
    for (Inst* a : p->args)
      if (a != p && !own(a) && !extendedFrom(a, b, sign, depth))
        return false;
  } else if (!extendedFrom(p, b, sign, depth)) {
    return false;
  }
  if (guardedBelow(x, p, b, sign))
    return true;
  if (p->op != Op::Phi || p->args.n != p->bb->preds.n)
    return false;
  for (u32 k = 0; k < p->args.n; k++)
    if (!edgeBelow(p->bb, k, p->args[k], b, sign))
      return false;
  return true;
}

// An extension from b bits of an increment that fits b bits is the
// increment itself (induction counters of narrow types).
void Opt::boundedIncrements() {
  dominators();
  for (Block* bb : f->blocks)
    for (Inst* i : bb->insts) {
      if (i->dead || (i->op != Op::SExt && i->op != Op::ZExt) || i->imm >= M.wordBits)
        continue;
      if (!fitsIncrement(i->args[0], (u32)i->imm, i->op == Op::SExt, 4))
        continue;
      replace(i, i->args[0]);
      changed = true;
    }
}

// v * s (an invariant, or the constant c) in D before its terminator
RIVR_NOINLINE Inst* Opt::mulAt(Block* D, Inst* v, Inst* s, i64 c) {
  if (!s && c == 1)
    return v;
  Inst* t = D->insts.back();
  Inst* m = insertAt(D, D->insts.n - 1, Op::Mul, IT_W, t->loc, v);
  addArg(m, s ? s : constBefore(m, canonW(c, M.wordBits), IT_W));
  return m;
}

bool Opt::strengthReduce() {
  bool any = false;
  if (!hasLoops())
    return false;
  Vec<u8>& body = scrByte;
  Vec<Block*>&work = scrBlocks, &latches = scrBlocks2;
  Vec<SrUse> cand;
  for (u32 hi = 0; hi < loopHeaders.n; hi++) {
    Block* H = loopHeaders[hi];
    latches.clear();
    for (Block* p : H->preds)
      if (order[p->id] >= 0 && dominates(H, p))
        latches.push(p);
    if (!latches.n || idom[H->id] < 0)
      continue;
    body.assign(f->blocks.n, 0);
    body[H->id] = 1;
    work.clear();
    for (Block* l : latches)
      if (!body[l->id]) {
        body[l->id] = 1;
        work.push(l);
      }
    while (work.n) {
      Block* b = work.back();
      work.pop();
      for (Block* p : b->preds)
        if (!body[p->id] && order[p->id] >= 0) {
          body[p->id] = 1;
          work.push(p);
        }
    }
    // invariants available on entry: dominating every edge into H (then
    // also H's immediate dominator D, where the new invariants go)
    Block* D = f->blocks[(u32)idom[H->id]];
    auto entry = [&](Inst* v) {
      if (body[v->bb->id])
        return false;
      for (Block* q : H->preds)
        if (!body[q->id] && !dominates(v->bb, q))
          return false;
      return true;
    };
    for (u32 pi = 0; pi < H->insts.n; pi++) {
      Inst* p = H->insts[pi];
      if (p->op != Op::Phi)
        break;
      if (p->dead || p->ty != IT_W || p->args.n != H->preds.n)
        continue;
      // operands from the loop: p, or p + s of one step s
      Inst* s = nullptr;
      bool ok = true;
      for (u32 k = 0; k < p->args.n && ok; k++) {
        Inst* a = p->args[k];
        if (!body[H->preds[k]->id] || a == p)
          continue;
        Inst* t = nullptr;
        if (a->op == Op::Add && (a->args[0] == p || a->args[1] == p))
          t = a->args[a->args[0] == p];
        ok = t && (isC(t) ? !isFloatTy(t->ty) && (!s || (isC(s) && s->imm == t->imm)) : (!s || s == t) && entry(t));
        s = ok ? t : s;
      }
      if (!s || !ok)
        continue;
      // the products of p and of p + c by invariants, by v
      cand.clear();
      auto collect = [&](Inst* t, i64 c) {
        for (Inst* u : t->users) {
          if (u->dead || u->op != Op::Mul || u->ty != IT_W || !body[u->bb->id])
            continue;
          Inst* v = u->args[0] == t ? u->args[1] : u->args[0];
          if (v != t && !isC(v) && entry(v))
            cand.push(SrUse{u, v, c});
        }
      };
      collect(p, 0);
      for (Inst* t : p->users)
        if (!t->dead && t->op == Op::Add && t->args[0] == p && isC(t->args[1]) && !isFloatTy(t->args[1]->ty) &&
            body[t->bb->id])
          collect(t, t->args[1]->imm);
      msort(cand, [](const SrUse& a, const SrUse& b) { return a.v->id < b.v->id; });
      for (u32 j = 0; j < cand.n;) {
        Inst* v = cand[j].v;
        Inst* sv = isC(s) ? mulAt(D, v, nullptr, s->imm) : mulAt(D, v, s, 0);
        Inst* q = insertAt(H, 0, Op::Phi, IT_W, p->loc);
        pi++;
        for (u32 k = 0; k < H->preds.n; k++) {
          Block* e = H->preds[k];
          Inst* a = p->args[k];
          Inst* val;
          if (!body[e->id])
            val = insertAt(e, e->insts.n - 1, Op::Mul, IT_W, cand[j].u->loc, a, v);
          else if (a == p)
            val = q;
          else
            val = insertAt(e, e->insts.n - 1, Op::Add, IT_W, cand[j].u->loc, q, sv);
          addArg(q, val);
        }
        for (; j < cand.n && cand[j].v == v; j++) {
          Inst* u = cand[j].u;
          if (!cand[j].c) {
            replace(u, q);
            continue;
          }
          Inst* cv = mulAt(D, v, nullptr, cand[j].c);
          Inst* x = insertAt(u->bb, indexOf(u->bb, u), Op::Add, IT_W, u->loc, q, cv);
          replace(u, x);
        }
        any = true;
      }
    }
  }
  return any;
}

// --- loop rotation ---

RIVR_NOINLINE Inst* Opt::clone(Inst* i, Block* b) {
  Inst* c = f->newInst(i->op, i->ty, b, i->loc);
  irCopyMeta(c, i);
  if (hasTgt(i->op))
    for (u32 t = 0; t < countof(c->tgt); t++)
      c->tgt[t] = i->tgt[t];
  else
    c->imm = i->imm;
  b->insts.push(c);
  return c;
}

RIVR_NOINLINE Block* Opt::blockAfter(Block* after) {
  Block* b = f->newBlock(true, false);
  u32 at = 0;
  while (f->blocks[at] != after)
    at++;
  f->blocks.insert(at + 1, b);
  f->cfgEpoch++;
  return b;
}

// the predecessors ps of H jump to a new block after the last of them
RIVR_NOINLINE Block* Opt::funnel(Block* H, const Vec<Block*>& ps) {
  stale = true;
  Vec<u32> ks;
  for (u32 k = 0; k < H->preds.n; k++)
    for (Block* p : ps)
      if (H->preds[k] == p) {
        ks.push(k);
        break;
      }
  return splitEdges(M, f, H, ks, H->preds[ks.back()], H->term()->loc);
}

// x's value, from env for loop values (inMark[block id] == inGen) and from its
// operands outside; depth bounds the walk over invariant address arithmetic
RIVR_NOINLINE Opt::EVal Opt::evalOf(Inst* x, const Vec<u32>& inMark, u32 inGen, const Vec<EVal>& env, u32 depth) {
  if (inMark[x->bb->id] == inGen)
    return x->id < env.n ? env[x->id] : EVal();
  EVal r;
  if (isC(x) && !isFloatTy(x->ty)) {
    r.k = EV_CONST;
    r.v = x->imm;
    return r;
  }
  if (x->op == Op::Global || x->op == Op::Slot) {
    r.k = EV_ADDR;
    r.slot = x->op == Op::Slot;
    r.g = (u32)x->imm;
    return r;
  }
  if (x->op == Op::Add && depth < 8) {
    EVal a = evalOf(x->args[0], inMark, inGen, env, depth + 1), b = evalOf(x->args[1], inMark, inGen, env, depth + 1);
    return add(a, b);
  }
  // a phi before the loop whose operands all have one value
  if (x->op == Op::Phi && depth < 8 && x->args.n) {
    EVal a = evalOf(x->args[0], inMark, inGen, env, depth + 1);
    for (u32 k = 1; k < x->args.n && a.k; k++) {
      EVal b = evalOf(x->args[k], inMark, inGen, env, depth + 1);
      if (b.k != a.k || b.slot != a.slot || b.g != a.g || b.v != a.v)
        a = EVal();
    }
    return a;
  }
  return r;
}

// sums wrap around as the machine's (two's complement)
RIVR_NOINLINE Opt::EVal Opt::add(EVal a, EVal b) {
  EVal r;
  i64 s = (i64)((u64)a.v + (u64)b.v);
  if (a.k == EV_CONST && b.k == EV_CONST) {
    r.k = EV_CONST;
    r.v = canonW(s, M.wordBits);
  } else if ((a.k == EV_ADDR && b.k == EV_CONST) || (a.k == EV_CONST && b.k == EV_ADDR)) {
    r = a.k == EV_ADDR ? a : b;
    r.v = s;
  }
  r.data = r.k && (a.data || b.data);
  return r;
}

// the value instruction i computes from its operands' values
RIVR_NOINLINE Opt::EVal Opt::evalInst(Inst* i, const Vec<u32>& inMark, u32 inGen, const Vec<EVal>& env) {
  EVal r;
  auto arg = [&](u32 k) { return evalOf(i->args[k], inMark, inGen, env); };
  if (isC(i) && !isFloatTy(i->ty)) {
    r.k = EV_CONST;
    r.v = i->imm;
    return r;
  }
  if (i->op == Op::Global || i->op == Op::Slot) {
    r.k = EV_ADDR;
    r.slot = i->op == Op::Slot;
    r.g = (u32)i->imm;
    return r;
  }
  if (i->op == Op::Add)
    return add(arg(0), arg(1));
  if (i->op == Op::Select) {
    EVal c = arg(0);
    if (c.k != EV_CONST)
      return r;
    r = arg(c.v ? 1 : 2);
    r.data |= r.k && c.data;
    return r;
  }
  if (i->op == Op::Load && i->ty == IT_W && !i->vol) {
    EVal a = arg(0);
    u64 v;
    if (a.k == EV_ADDR && ((!a.slot && rodata(a.g, a.v, i->size, v)) || known(a, i->size, v))) {
      r.k = EV_CONST;
      r.v = canonW(extConst((i64)v, i->size * 8, i->sign), M.wordBits);
      r.data = true;
    }
    return r;
  }
  if (binary(i->op) && i->op != Op::RotL && i->op != Op::RotR && !isFloatTy(i->args[0]->ty)) {
    EVal a = arg(0), b = arg(1);
    if (a.k == EV_CONST && b.k == EV_CONST && foldBinary(i->op, i->args[0]->ty, a.v, b.v, M.wordBits, r.v, (u32)i->imm))
      r.k = EV_CONST;
    r.data = r.k && (a.data || b.data);
    return r;
  }
  if (unary(i->op) && !isFloatTy(i->ty) && !isFloatTy(i->args[0]->ty)) {
    EVal a = arg(0);
    if (a.k == EV_CONST && foldUnary(i->op, i->ty, i->args[0]->ty, a.v, i->imm, i->sign, M.wordBits, r.v))
      r.k = EV_CONST;
    r.data = r.k && a.data;
  }
  return r;
}

bool Opt::isMainEntry() {
  if (!M.hasMain || f->index != M.mainIdx)
    return false;
  if (M.mainCalled >= 0)
    return !M.mainCalled;
  if (mainCalled < 0) {
    mainCalled = 0;
    for (IRFunc* g : M.funcs)
      for (Block* b : g->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && (i->op == Op::Call || i->op == Op::Func) && (u32)i->imm == M.mainIdx) {
            mainCalled = 1;
            return false;
          }
  }
  return !mainCalled;
}

RIVR_NOINLINE bool Opt::known(const EVal& a, u32 n, u64& v) {
  KnownMem* km = nullptr;
  for (KnownMem& k : knownMem)
    if (k.slot == a.slot && k.obj == a.g)
      km = &k;
  if (!km) {
    knownMem.add();
    km = &knownMem.back();
    km->slot = a.slot;
    km->obj = a.g;
    km->ok = memoryAt(*km);
  }
  if (!km->ok || a.v < 0 || (u64)a.v + n > km->bytes.n)
    return false;
  v = 0;
  for (u32 k = 0; k < n; k++) {
    i16 b = km->bytes[(u32)a.v + (M.bigEndian ? k : n - 1 - k)];
    if (b < 0)
      return false;
    v = v << 8 | (u64)b;
  }
  return true;
}

// whether the store or call i may change object (slot, obj); off is
// its constant offset in it when known (-1 otherwise)
RIVR_NOINLINE bool Opt::writes(Inst* i, bool slot, u32 obj, i64& off) {
  off = -1;
  if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op))
    return !slot || !slotPrivateAt(obj, i->bb);
  if (i->op != Op::Store && i->op != Op::VStore)
    return false;
  Inst* o = addrObj(i->args[0]);
  if (!o || o->op != (slot ? Op::Slot : Op::Global) || (u32)o->imm != obj)
    return false;
  i64 d;
  Inst* b = addrBase(i->args[0], d);
  if (i->op == Op::Store && b == o)
    off = d;
  return true;
}

// a slot whose address escapes only where no path leads to the loop is
// private for it
bool Opt::privateAtLoop(u32 slot) {
  if (!slotPrivateAt(slot, evalP))
    return false;
  for (Block* b : *evalLoop)
    if (!slotPrivateAt(slot, b))
      return false;
  return true;
}

RIVR_NOINLINE bool Opt::memoryAt(KnownMem& km) {
  slotEscapeAnalysis();
  bool priv = km.slot ? km.obj < slotEscapes.n && (!slotEscapes[km.obj] || privateAtLoop(km.obj))
                      : globalPrivate(km.obj);
  u64 size = km.slot ? f->slots[km.obj].size : M.globals[km.obj].size;
  if (!priv || size > 4096 || !size)
    return false;
  i64 off;
  for (Block* b : *evalLoop)
    for (Inst* i : b->insts)
      if (!i->dead && writes(i, km.slot, km.obj, off))
        return false;
  // initial data of a global at main's entry
  Vec<i16> init;
  init.assign((u32)size, -1);
  bool mainEntry = !km.slot && isMainEntry();
  if (mainEntry) {
    const Global& gl = M.globals[km.obj];
    for (u32 k = 0; k < (u32)size; k++)
      init[k] = gl.sect == Global::BSS ? 0 : k < gl.data.n ? gl.data[k]
                                                           : 0;
    // addresses are known after linking
    for (const GlobalRef& r : gl.refs)
      for (u32 k = 0; k < M.wordBits / 8; k++)
        init[r.off + k] = -1;
  }
  u32 nb = f->blocks.n;
  Vec<Vec<i16>> out;
  out.resize(nb);
  Vec<u8> done;
  done.resize(nb);
  Vec<i16> st;
  const Vec<Block*>& po = irRPO(f);
  for (bool changed = true; changed;) {
    changed = false;
    for (Block* b : po) {
      st.clear();
      if (b == f->blocks[0])
        for (i16 x : init)
          st.push(x);
      bool first = st.n == 0;
      for (Block* p : b->preds) {
        if (!done[p->id])
          continue;
        if (first) {
          for (i16 x : out[p->id])
            st.push(x);
          first = false;
          continue;
        }
        for (u32 k = 0; k < st.n; k++)
          if (st[k] != out[p->id][k])
            st[k] = -1;
      }
      if (first)
        st.assign((u32)size, -1);
      for (Inst* i : b->insts) {
        if (i->dead || !writes(i, km.slot, km.obj, off))
          continue;
        bool cst = i->op == Op::Store && off >= 0 && isC(i->args[1]) && !isFloatTy(i->args[1]->ty);
        if (off < 0 || (u64)off + i->size > size) {
          st.fill(-1);
          continue;
        }
        for (u32 k = 0; k < i->size; k++) {
          u32 sh = M.bigEndian ? 8 * (i->size - 1 - k) : 8 * k;
          st[(u32)off + k] = cst ? (i16)((u64)i->args[1]->imm >> sh & 255) : (i16)-1;
        }
      }
      bool same = done[b->id];
      for (u32 k = 0; same && k < st.n; k++)
        same = st[k] == out[b->id][k];
      if (!same) {
        out[b->id].clear();
        for (i16 x : st)
          out[b->id].push(x);
        done[b->id] = 1;
        changed = true;
      }
    }
  }
  for (i16 x : out[evalP->id])
    km.bytes.push(x);
  return true;
}

// A loop whose exit evaluation decides, from the values entering it,
// within a budget of iterations and instructions, runs those iterations
// as straight code: each iteration's path through the loop is copied with
// its branches decided (GCC's loop_niter_by_eval, generalized to paths).
// The SSA repair joins the copies' values for uses after the loop. A loop
// whose branches read constant data (an interpreter of it, as printf of
// its format) is unfolded by its static control as in partial evaluation
// (Jones, Gomard and Sestoft 1993): the budget is then of the copies'
// operations that do not fold, the evaluation bounded at 16 times that.
static Vec<u32> unrollInMark;
static u32 unrollInGen = 0;

RIVR_NOINLINE bool Opt::unroll(Block* H) {
  const u32 MAXIT = 128, MAXINSTS = M.level >= 3 ? 1200 : 600;
  bool driven = false;
  static Vec<Block*> latches, outside, work, loop, path;
  Vec<u32>& inMark = unrollInMark;
  u32& inGen = unrollInGen;
  static Vec<EVal> phis;
  static Vec<u32> starts;
  struct UnrollTrim {
    ~UnrollTrim() {
      trimScratchVec(latches);
      trimScratchVec(outside);
      trimScratchVec(work);
      trimScratchVec(loop);
      trimScratchVec(path);
      trimScratchVec(phis);
      trimScratchVec(starts);
    }
  } unrollTrim;
  auto bumpGen = [&]() {
    if (inMark.n < f->blocks.n)
      inMark.resize(f->blocks.n);
    if (++inGen == 0) {
      inMark.fill(0);
      inGen = 1;
    }
  };
  latches.clear();
  outside.clear();
  for (Block* p : H->preds)
    (order[p->id] >= 0 && dominates(H, p) ? latches : outside).push(p);
  if (!latches.n || !outside.n)
    return false;
  auto hasDisq = [](Block* b) {
    for (Inst* i : b->insts) {
      if (i->dead || i->op == Op::DbgValue || i->op == Op::Phi)
        continue;
      if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->op == Op::VLen || isVecTy(i->ty))
        return true;
    }
    Inst* t = b->term();
    return !t || t->op == Op::Ret || t->op == Op::JumpTable;
  };
  if (hasDisq(H))
    return false;
  // one entry and one latch, funneled
  if (outside.n > 1 || latches.n > 1) {
    // skip un-unrollable loops before funnel() bumps cfgEpoch
    bumpGen();
    loop.clear();
    inMark[H->id] = inGen;
    loop.push(H);
    work.clear();
    for (Block* l : latches)
      if (inMark[l->id] != inGen) {
        inMark[l->id] = inGen;
        work.push(l);
      }
    while (work.n) {
      Block* b = work.back();
      work.pop();
      if (hasDisq(b))
        return false;
      loop.push(b);
      for (Block* p : b->preds)
        if (inMark[p->id] != inGen) {
          inMark[p->id] = inGen;
          work.push(p);
        }
    }
    // pre-check that the loop has a constant-evolvable exit condition before funnel() + dominators()
    Vec<u8>& ev = scrByte;
    if (ev.n < f->nextId)
      ev.resize(f->nextId);
    for (Block* b : loop)
      for (Inst* i : b->insts)
        ev[i->id] = 0;
    Vec<EVal> emptyEnv;
    auto canVal = [&](Inst* x) -> bool {
      if (inMark[x->bb->id] == inGen)
        return ev[x->id] != 0;
      return evalOf(x, inMark, inGen, emptyEnv).k != EV_NONE;
    };
    auto outsideSame = [&](Inst* phi) -> bool {
      EVal first;
      bool have = false;
      for (u32 k = 0; k < H->preds.n; k++) {
        if (inMark[H->preds[k]->id] == inGen)
          continue;
        EVal v = evalOf(phi->args[k], inMark, inGen, emptyEnv);
        if (!v.k)
          return false;
        if (!have) {
          first = v;
          have = true;
        } else if (v.k != first.k || v.slot != first.slot || v.g != first.g || v.v != first.v)
          return false;
      }
      return have;
    };
    for (bool more = true; more;) {
      more = false;
      for (Block* b : loop)
        for (Inst* i : b->insts) {
          if (i->dead || i->op == Op::DbgValue || ev[i->id])
            continue;
          bool ok = false;
          if (i->op == Op::Phi) {
            if (b == H) {
              ok = outsideSame(i);
              for (u32 k = 0; !ok && k < H->preds.n; k++)
                if (inMark[H->preds[k]->id] == inGen && canVal(i->args[k]))
                  ok = true;
            } else {
              for (Inst* a : i->args)
                if (canVal(a)) {
                  ok = true;
                  break;
                }
            }
          } else if ((isC(i) && !isFloatTy(i->ty)) || i->op == Op::Global || i->op == Op::Slot) {
            ok = true;
          } else if (i->op == Op::Add) {
            ok = canVal(i->args[0]) && canVal(i->args[1]);
          } else if (i->op == Op::Select) {
            ok = canVal(i->args[0]) && (canVal(i->args[1]) || canVal(i->args[2]));
          } else if (i->op == Op::Load) {
            ok = i->ty == IT_W && !i->vol && canVal(i->args[0]);
          } else if (binary(i->op) && i->op != Op::RotL && i->op != Op::RotR && !isFloatTy(i->args[0]->ty)) {
            ok = canVal(i->args[0]) && canVal(i->args[1]);
          } else if (unary(i->op) && !isFloatTy(i->ty) && !isFloatTy(i->args[0]->ty)) {
            ok = canVal(i->args[0]);
          }
          if (ok) {
            ev[i->id] = 1;
            more = true;
          }
        }
    }
    Inst* ht = H->term();
    if ((ht->op == Op::CondBr || ht->op == Op::Switch) && !canVal(ht->args[0]))
      return false;
    bool hasExitCond = false;
    for (Block* b : loop) {
      Inst* t = b->term();
      if ((t->op == Op::CondBr || t->op == Op::Switch) && canVal(t->args[0])) {
        hasExitCond = true;
        break;
      }
    }
    if (!hasExitCond)
      return false;
    if (outside.n > 1)
      funnel(H, outside);
    if (latches.n > 1)
      funnel(H, latches);
    dominators();
    stale = false;
    latches.clear();
    outside.clear();
    for (Block* p : H->preds)
      (order[p->id] >= 0 && dominates(H, p) ? latches : outside).push(p);
    if (latches.n != 1 || outside.n != 1)
      return false;
  }
  Block *P = outside[0], *L = latches[0];
  bumpGen();
  loop.clear();
  inMark[H->id] = inGen;
  loop.push(H);
  work.clear();
  if (inMark[L->id] != inGen) {
    inMark[L->id] = inGen;
    work.push(L);
  }
  while (work.n) {
    Block* b = work.back();
    work.pop();
    if (hasDisq(b))
      return false;
    loop.push(b);
    for (Block* p : b->preds)
      if (inMark[p->id] != inGen) {
        inMark[p->id] = inGen;
        work.push(p);
      }
  }
  knownMem.clear();
  evalP = P;
  evalLoop = &loop;
  // the iterations' paths: blocks and the block each one came from
  Vec<EVal>& env = unrollEnv;
  if (env.n < f->nextId)
    env.resize(f->nextId);
  for (Block* b : loop)
    for (Inst* i : b->insts)
      env[i->id] = EVal();
  phis.clear();
  path.clear();
  starts.clear();
  Block *exitFrom = nullptr, *exitTo = nullptr;
  u32 insts = 0, residual = 0;  // residual: copied operations of unknown value
  for (u32 it = 0; it < MAXIT && !exitTo; it++) {
    starts.push(path.n);
    Block *from = it ? L : P, *b = H;
    for (;;) {
      if (path.n > (driven ? 16 * MAXINSTS : MAXINSTS))
        return false;
      path.push(b);
      u32 pk = 0;
      while (b->preds[pk] != from)
        pk++;
      phis.clear();
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Phi)
          phis.push(evalOf(i->args[pk], inMark, inGen, env));
      u32 q = 0;
      for (Inst* i : b->insts) {
        if (i->dead || i->op == Op::DbgValue)
          continue;
        if (i->op == Op::Phi) {
          env[i->id] = phis[q++];
          continue;
        }
        if (++insts > (driven ? 16 * MAXINSTS : MAXINSTS))
          return false;
        if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->op == Op::VLen || isVecTy(i->ty))
          return false;
        env[i->id] = evalInst(i, inMark, inGen, env);
        residual += i != b->term() && !isC(i) && env[i->id].k == EV_NONE;
        if (residual > MAXINSTS)
          return false;
      }
      Inst* t = b->term();
      if (!t || t->op == Op::Ret || t->op == Op::JumpTable)
        return false;
      Block* next = t->tgt[0];
      if (t->op == Op::CondBr || t->op == Op::Switch) {
        EVal c = evalOf(t->args[0], inMark, inGen, env);
        if (c.k != EV_CONST)
          return false;
        driven |= c.data;
        next = decided(t, c.v);
      }
      if (next == H) {
        if (b != L)
          return false;
        break;
      }
      if (inMark[next->id] != inGen) {
        exitFrom = b;
        exitTo = next;
        break;
      }
      from = b;
      b = next;
    }
  }
  if (!exitTo)
    return false;
  // -Os, -Oz, -O1: only where the copies are no larger than the loop (its
  // branches included), what evaluates to constants folds away
  if (lean()) {
    u32 own = 0;
    for (Block* b : loop)
      for (Inst* i : b->insts)
        own += !i->dead && i->op != Op::Phi && i->op != Op::DbgValue && !isC(i);
    if (residual > own)
      return false;
  }
  starts.push(path.n);

  // values used after the loop, defined in each copy
  Vec<Inst*> outsideUsed;
  for (Block* b : loop) {
    for (Inst* i : b->insts) {
      if (i->dead || i->op == Op::DbgValue || i == b->term())
        continue;
      bool out = false;
      for (Inst* u : i->users)
        out |= u->op != Op::DbgValue && inMark[u->bb->id] != inGen;
      if (out)
        outsideUsed.push(i);
      else
        for (u32 q = i->users.n; q-- > 0;)
          if (i->users[q]->op == Op::DbgValue && inMark[i->users[q]->bb->id] != inGen)
            clearDbg(i->users[q]);
    }
  }
  Vec<Vec<Pair<Block*, Inst*>>> defs;
  defs.resize(outsideUsed.n);
  Vec<i32>& slotOf = unrollSlotOf;
  if (slotOf.n < f->nextId)
    slotOf.resize(f->nextId);
  Vec<Inst*>& map = unrollMap;
  if (map.n < f->nextId)
    map.resize(f->nextId);
  for (Block* b : loop)
    for (Inst* i : b->insts) {
      slotOf[i->id] = -1;
      map[i->id] = nullptr;
    }
  for (u32 k = 0; k < outsideUsed.n; k++)
    slotOf[outsideUsed[k]->id] = (i32)k;
  auto mapped = [&](Inst* a) { return a->bb->id < inMark.n && inMark[a->bb->id] == inGen && map[a->id] ? map[a->id] : a; };
  Block* prev = P;
  Vec<Inst*> vals;
  for (u32 it = 0; it + 1 < starts.n; it++) {
    Block* from = it ? L : P;
    for (u32 j = starts[it]; j < starts[it + 1]; j++) {
      Block* b = path[j];
      Block* nb = f->newBlock();
      f->cfgEpoch++;
      u32 pk = 0;
      while (b->preds[pk] != from)
        pk++;
      // phis first, all from the values before this block
      vals.clear();
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Phi)
          vals.push(from == P ? i->args[pk] : mapped(i->args[pk]));
      u32 q = 0;
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        Inst* c;
        if (i->op == Op::Phi)
          c = vals[q++];
        else if (i == b->term())
          break;
        else {
          c = clone(i, nb);
          for (Inst* a : i->args)
            addArg(c, mapped(a));
        }
        map[i->id] = c;
        if (slotOf[i->id] >= 0)
          defs[(u32)slotOf[i->id]].push(makePair(nb, c));
      }
      // the jump from the previous copy
      if (prev == P) {
        moveEdge(f, P, H, nb);
      } else {
        prev->term()->tgt[0] = nb;
        prev->succs.push(nb);
        nb->preds.push(prev);
      }
      f->emitEnd(nb, Op::Br, IT_VOID, b->term()->loc);
      prev = nb;
      from = b;
    }
  }
  // the last copy continues at the exit with the exit edge's phi values
  u32 xk = 0;
  while (exitTo->preds[xk] != exitFrom)
    xk++;
  for (Inst* x : exitTo->insts)
    if (!x->dead && x->op == Op::Phi)
      addArg(x, mapped(x->args[xk]));
  prev->term()->tgt[0] = exitTo;
  prev->succs.push(exitTo);
  exitTo->preds.push(prev);
  // the original loop has no way in left; its edges out go, and so do
  // those of outside blocks left unreachable (an exit the copies do not
  // take, also cycles behind it), before the repair walks predecessors
  bool otherExit = false;
  for (Block* b : loop)
    for (u32 s = b->succs.n; s-- > 0;) {
      Block* t = b->succs[s];
      if (t->id >= inMark.n || inMark[t->id] != inGen) {
        if (t != exitTo)
          otherExit = true;
        removeEdge(f, b, t);
      }
    }
  if (otherExit) {
    cutUnreachable(f);
  } else {
    for (Block* b : loop) {
      b->reachable = false;
      while (b->succs.n)
        removeEdge(f, b, b->succs[0]);
    }
  }
  if (outsideUsed.n) {
    Repair r(*this);
    Vec<u8> skip;
    for (u32 k = 0; k < outsideUsed.n; k++) {
      Inst* v = outsideUsed[k];
      r.reset(v->ty);
      if (!k) {
        skip.resize(f->blocks.n);
        for (Block* b : loop)
          skip[b->id] = 1;
      }
      r.dead = v;  // uses in exits the copies left unreachable
      for (auto& d : defs[k])
        r.define(d.first, d.second);
      r.rewrite(v, &skip);
    }
  }
  changed = true;
  return true;
}

bool Opt::unrollLoops() {
  if (!hasLoops())
    return false;
  bool any = false;
  Vec<Block*> heads;
  for (u32 pass = 0; pass < 16; pass++) {
    dominators();
    heads.clear();
    for (Block* b : loopHeaders)
      if (b->preds.n >= 2)
        heads.push(b);
    if (!heads.n)
      break;
    msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
    bool roundAny = false, domReady = true;
    stale = false;
    for (Block* h : heads) {
      if (!h->reachable || h->preds.n < 2)
        continue;
      if (domReady && !stale)
        for (Block* p : h->preds)
          if (p->id >= order.n) {
            stale = true;
            break;
          }
      if (!domReady || stale) {
        dominators();
        domReady = true;
        stale = false;
      }
      if (h->id >= order.n || order[h->id] < 0)
        continue;
      bool back = false;
      for (Block* p : h->preds)
        if (order[p->id] >= 0 && dominates(h, p)) {
          back = true;
          break;
        }
      if (!back)
        continue;
      if (unroll(h)) {
        roundAny = true;
        any = true;
      }
    }
    if (!roundAny)
      break;
    simplify();
    foldBranches();
    irCleanup(f, false);
  }
  trimScratchVec(unrollEnv);
  if ((size_t)unrollInMark.cap * sizeof(u32) > 16384) {
    unrollInMark.reset();
    unrollInGen = 0;
  }
  return any;
}

// the block whose branch closes a loop at latch L: L, or its predecessor
// where L only passes the edge on (splitCritical)
static Block* latchEnd(Block* L) {
  for (Inst* i : L->insts)
    if (!i->dead && i != L->term() && i->op != Op::DbgValue)
      return L;
  return L->preds.n == 1 && L->term()->op == Op::Br ? L->preds[0] : L;
}

// A loop tested at its top, header H of phis and a few operations that
// branches into the loop or out of it, gets a copy H2 of the test at its
// end: H runs once as the guard, H2 branches back into the loop, so an
// iteration takes one branch instead of a branch and a jump. For a count
// register that counts at the latch only (CL_LATCH), a latch that leaves the
// loop itself stays the test at its end: rotating again would save no branch
// and take a counted test off the latch.
static Vec<u32> rotInMark;
static u32 rotInGen = 0;

RIVR_NOINLINE bool Opt::rotate(Block* H) {
  Inst* t = H->term();
  if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1] || H == f->blocks[0] || H->preds.n < 2)
    return false;
  static Vec<Block*> latches, outside;
  static Vec<Block*> work;
  struct RotateTrim {
    ~RotateTrim() {
      trimScratchVec(latches);
      trimScratchVec(outside);
      trimScratchVec(work);
    }
  } rotateTrim;
  latches.clear();
  outside.clear();
  for (Block* p : H->preds)
    (order[p->id] >= 0 && dominates(H, p) ? latches : outside).push(p);
  if (!latches.n || !outside.n)
    return false;
  // the loop: blocks that reach a latch without passing H
  if (rotInMark.n < f->blocks.n)
    rotInMark.resize(f->blocks.n);
  if (++rotInGen == 0) {
    rotInMark.fill(0);
    rotInGen = 1;
  }
  u32 inG = rotInGen;
  rotInMark[H->id] = inG;
  work.clear();
  for (Block* l : latches)
    if (rotInMark[l->id] != inG) {
      rotInMark[l->id] = inG;
      work.push(l);
    }
  while (work.n) {
    Block* b = work.back();
    work.pop();
    for (Block* p : b->preds)
      if (rotInMark[p->id] != inG) {
        rotInMark[p->id] = inG;
        work.push(p);
      }
  }
  u32 bk = rotInMark[t->tgt[0]->id] == inG ? 0 : 1;
  Block *B = t->tgt[bk], *X = t->tgt[1 - bk];
  if (rotInMark[B->id] != inG || rotInMark[X->id] == inG || B == H)
    return false;
  Inst* lt = latchEnd(latches[0])->term();
  if ((M.features & FT_CLOOP) && (M.cloop & CL_LATCH) && latches.n == 1 && lt->op == Op::CondBr &&
      !(rotInMark[lt->tgt[0]->id] == inG && rotInMark[lt->tgt[1]->id] == inG))
    return false;
  u32 ops = 0;
  for (Inst* i : H->insts) {
    if (i->dead || i == t || i->op == Op::Phi || i->op == Op::DbgValue)
      continue;
    if (!isPure(i->op) || ++ops > 16)
      return false;
  }
  if (outside.n > 1)
    funnel(H, outside);
  Block* L = latches.n > 1 ? funnel(H, latches) : latches[0];
  u32 lk = 0;
  while (H->preds[lk] != L)
    lk++;

  // H2 copies H with phis of one operand, the latch's: a value of H the
  // latch passes is that of the iteration ending, which the repair finds
  // H dominates the loop and what follows it once it is the guard, so
  // its operations on invariants (no memory access) are shared, not copied
  Block* H2 = blockAfter(L);
  Vec<Inst*> map;
  map.resize(f->nextId);
  Vec<u8> shared;
  shared.resize(f->nextId);
  for (Inst* i : H->insts) {
    if (i->dead)
      continue;
    bool inv = i->op != Op::Phi && i != t && i->op != Op::DbgValue && isPure(i->op) && i->op != Op::Load &&
               i->op != Op::VLoad;
    for (Inst* a : i->args)
      inv = inv && (a->bb == H ? shared[a->id] != 0 : a->bb->id >= rotInMark.n || rotInMark[a->bb->id] != inG);
    if (inv) {
      shared[i->id] = 1;
      map[i->id] = i;
      continue;
    }
    map.resize(f->nextId + 1);
    map[i->id] = clone(i, H2);
  }
  auto mapped = [&](Inst* a) { return a->bb == H && a->id < map.n && map[a->id] ? map[a->id] : a; };
  for (Inst* i : H->insts) {
    if (i->dead || shared[i->id])
      continue;
    if (i->op == Op::Phi)
      addArg(map[i->id], i->args[lk]);
    else
      for (Inst* a : i->args)
        addArg(map[i->id], mapped(a));
  }
  // the targets of H2 take what H passed them
  for (Block* s : {B, X}) {
    u32 hs = 0;
    while (s->preds[hs] != H)
      hs++;
    for (Inst* x : s->insts)
      if (!x->dead && x->op == Op::Phi)
        addArg(x, mapped(x->args[hs]));
    s->preds.push(H2);
    H2->succs.push(s);
  }
  // the latch continues at H2
  moveEdge(f, L, H, H2);
  Repair r(*this);
  for (Inst* i : H->insts) {
    if (i->dead || i == t || i->op == Op::DbgValue || shared[i->id])
      continue;
    bool outsideUse = false;
    for (Inst* u : i->users)
      outsideUse |= u->op != Op::DbgValue && u->bb != H && (u->bb != H2 || u->op == Op::Phi);
    if (!outsideUse) {
      for (u32 q = i->users.n; q-- > 0;)
        if (i->users[q]->op == Op::DbgValue && i->users[q]->bb != H && i->users[q]->bb != H2)
          clearDbg(i->users[q]);
      continue;
    }
    r.reset(i->ty);
    r.define(H, i);
    r.define(H2, map[i->id]);
    r.rewrite(i);
  }
  changed = true;
  return true;
}

// An edge from a branch to a block with phis gets a block of its own, so
// the phi copies run only on that edge (loop exits after rotation).
// a block on the edge into S from its k-th predecessor, S's phis keep
// their operands
RIVR_NOINLINE Block* Opt::splitEdge(Block* S, u32 k) {
  Block* p = S->preds[k];
  Inst* pt = p->term();
  Block* E = f->newBlock(true, false);
  u32 at = 0;
  while (f->blocks[at] != S)
    at++;
  f->blocks.insert(at, E);
  E->id = f->blocks.n - 1;
  f->cfgEpoch++;
  Inst* j = f->emitEnd(E, Op::Br, IT_VOID, pt->loc);
  j->tgt[0] = S;
  for (u32 q = 0; q < countof(pt->tgt); q++)
    if (pt->tgt[q] == S) {
      pt->tgt[q] = E;
      break;
    }
  for (Block*& s : p->succs)
    if (s == S) {
      s = E;
      break;
    }
  S->preds[k] = E;
  E->preds.push(p);
  E->succs.push(S);
  return E;
}

bool Opt::splitCritical() {
  bool any = false;
  Vec<Block*> blocks;
  for (Block* b : f->blocks)
    blocks.push(b);
  for (Block* S : blocks) {
    if (S->preds.n < 2)
      continue;
    bool phis = false;
    for (Inst* i : S->insts) {
      if (i->op != Op::Phi)
        break;
      if (!i->dead) {
        phis = true;
        break;
      }
    }
    if (!phis)
      continue;
    for (u32 k = 0; k < S->preds.n; k++) {
      Block* p = S->preds[k];
      Inst* pt = p->term();
      if (p->succs.n < 2 || (pt->op == Op::CondBr && pt->tgt[0] == pt->tgt[1]))
        continue;
      splitEdge(S, k);
      any = true;
    }
  }
  return any;
}

void splitCriticalEdges(IRModule& m, IRFunc* f) {
  for (Block* s : f->blocks) {
    if (s->preds.n < 2 || !s->insts.n || s->insts[0]->op != Op::Phi)
      continue;
    for (Block* p : s->preds) {
      Inst* pt = p->term();
      if (p->succs.n > 1 && !(pt->op == Op::CondBr && pt->tgt[0] == pt->tgt[1])) {
        Opt(m, f).splitCritical();
        irCleanup(f);
        return;
      }
    }
  }
}

// A header of two nested loops (the inner one's preheader empty) has
// back edges that pass a phi its own value: those are the inner loop's,
// the other edges get a header of their own, the outer loop's (LLVM's
// LoopSimplify, separateNestedLoop). The inner loop's own headers may
// pass it on through phis not yet simplified.
RIVR_NOINLINE bool Opt::passes(Inst* v, Inst* x, u32 depth) {
  if (v == x)
    return true;
  if (v->op != Op::Phi || depth > 8)
    return false;
  for (Inst* a : v->args)
    if (a != v && !passes(a, x, depth + 1))
      return false;
  return true;
}

RIVR_NOINLINE bool Opt::separateNested(Block* H) {
  if (H->preds.n < 2)
    return false;
  Vec<u8> latch;
  latch.resize(H->preds.n);
  u32 nl = 0;
  for (u32 k = 0; k < H->preds.n; k++) {
    Block* p = H->preds[k];
    latch[k] = order[p->id] >= 0 && dominates(H, p);
    nl += latch[k];
    Inst* pt = p->term();
    if (!pt || (pt->op != Op::Br && pt->op != Op::CondBr))
      return false;
  }
  if (nl < 2)
    return false;
  Vec<Block*> outer;
  for (Inst* x : H->insts) {
    if (x->dead || x->op != Op::Phi)
      continue;
    outer.clear();
    bool self = false, outerLatch = false;
    for (u32 k = 0; k < H->preds.n; k++) {
      if (latch[k] && passes(x->args[k], x)) {
        self = true;
        continue;
      }
      outer.push(H->preds[k]);
      outerLatch |= latch[k] != 0;
    }
    if (!self || !outerLatch)
      continue;
    funnel(H, outer);
    changed = true;
    return true;
  }
  return false;
}

bool Opt::rotateLoops() {
  if (!hasLoops())
    return false;
  Vec<Block*> heads, orig;
  for (Block* b : loopHeaders)
    heads.push(b);
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  bool fresh = true, any = false, haveOrig = false;
  auto saveOrig = [&]() {
    if (haveOrig)
      return;
    orig.resize(f->blocks.n);
    for (u32 i = 0; i < f->blocks.n; i++)
      orig[i] = f->blocks[i];
    haveOrig = true;
  };
  for (u32 hi = 0; hi < heads.n; hi++) {
    Block* h = heads[hi];
    if (h->preds.n < 2)
      continue;
    if (!fresh) {
      dominators();
      fresh = true;
    }
    if (order[h->id] < 0)
      continue;
    saveOrig();
    if (separateNested(h)) {
      dominators();
      any = true;
    }
    if (rotate(h)) {
      fresh = false;
      any = true;
      Inst* t = h->term();
      if (t && t->op == Op::CondBr)
        for (Block* b : {t->tgt[0], t->tgt[1]})
          if (b->id > h->id && b->preds.n >= 2) {
            bool isOrig = false;
            for (Block* o : orig)
              if (o == b) {
                isOrig = true;
                break;
              }
            if (!isOrig)
              continue;
            bool seen = false;
            for (u32 k = hi + 1; k < heads.n; k++)
              if (heads[k] == b) {
                seen = true;
                break;
              }
            if (!seen) {
              u32 pos = heads.n;
              heads.push(b);
              while (pos > hi + 1 && heads[pos - 1]->id > b->id) {
                heads[pos] = heads[pos - 1];
                pos--;
              }
              heads[pos] = b;
            }
          }
    }
  }
  if ((size_t)rotInMark.cap * sizeof(u32) > 16384) {
    rotInMark.reset();
    rotInGen = 0;
  }
  return any;
}

// --- address induction variables: strength reduction (Allen, Cocke and
// Kennedy, "Reduction of Operator Strength", 1981) by the target's
// address modes and costs (LLVM's LoopStrengthReduce, its formulae
// reduced to the choices below), linear function test replacement and
// the placement of the steps ---
RIVR_NOINLINE Inst* Opt::make(Op op, Inst* a, Inst* b, Block* bb, const Loc& loc) {
  return f->newInst(op, IT_W, bb, loc, a, b);
}

u32 Opt::indexOf(Block* b, Inst* x) {
  for (u32 j = 0; j < b->insts.n; j++)
    if (b->insts[j] == x)
      return j;
  return b->insts.n;
}

// only addresses of accesses (fp: of floats) and prefetches, or of
// constant offsets from it
RIVR_NOINLINE bool Opt::addressOnly(Inst* a, bool fp, bool vec) {
  for (Inst* u : a->users) {
    if (u->op == Op::DbgValue || u->op == Op::Prefetch)
      continue;
    bool fl = isFloatTy((u->op == Op::Store ? u->args[1] : u)->ty);
    if ((u->op == Op::Load || u->op == Op::Store) && u->args[0] == a && !(u->args.n > 1 && u->args[1] == a) && (fl || !fp))
      continue;
    if (vec && (u->op == Op::VLoad || u->op == Op::VStore) && u->args[0] == a && !fp) {
      bool other = false;
      for (u32 k = 1; k < u->args.n; k++)
        other |= u->args[k] == a;
      if (!other)
        continue;
    }
    if (u->op == Op::Add && isC(u->args[1]) && addressOnly(u, fp, vec))
      continue;
    return false;
  }
  return true;
}

// x + k (canonical constant) before instruction j of b
RIVR_NOINLINE Inst* Opt::addK(Inst* x, i64 k, Block* b, u32& j, const Loc& loc) {
  k = canonW(k, M.wordBits);
  if (!k)
    return x;
  Inst* c = f->emitConstAt(b, j++, k, IT_W, loc);
  return insertAt(b, j++, Op::Add, IT_W, loc, x, c);
}

Inst* Opt::op2(Op op, Inst* x, Inst* y, Block* b, u32& j, const Loc& loc) {
  return insertAt(b, j++, op, IT_W, loc, x, y);
}

// the leaves of the word sum at x: its operands that are no sums of one user in its block
RIVR_NOINLINE void Opt::sumLeaves(Inst* x, Vec<Inst*>& out, u32& depth, u32 d) {
  depth = d > depth ? d : depth;
  for (Inst* a : x->args)
    if (a->op == Op::Add && a->ty == IT_W && a->bb == x->bb && irRealUsers(a) == 1)
      sumLeaves(a, out, depth, d + 1);
    else
      out.push(a);
}

// sums as balanced trees for wide in-order issue (tree-height reduction,
// Baer and Bovet, "Compilation of arithmetic expressions for parallel
// computations", IFIP 1968), level by level a shift that fuses (shAdd) with another term
bool Opt::balanceSums() {
  bool any = false;
  Vec<Inst*> items, next, fuse, rest;
  for (Block* b : f->blocks)
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* r = b->insts[k];
      if (r->dead || r->op != Op::Add || r->ty != IT_W)
        continue;
      bool inner = irRealUsers(r) == 1;
      for (Inst* u : r->users)
        inner &= u->op == Op::DbgValue || u->dead || (u->op == Op::Add && u->ty == IT_W && u->bb == b);
      u32 depth = 0, levels = 0;
      items.clear();
      if (!inner)
        sumLeaves(r, items, depth);
      while ((1u << levels) < items.n)
        levels++;
      if (inner || items.n < 4 || depth <= levels)
        continue;
      u32 j = k;
      while (items.n > 1) {
        fuse.clear();
        rest.clear();
        for (Inst* x : items) {
          bool sh = x->op == Op::Shl && isC(x->args[1]) && (u64)x->args[1]->imm < 64 && (M.shAdd >> x->args[1]->imm & 1) && irRealUsers(x) == 1;
          (sh ? fuse : rest).push(x);
        }
        // constants last, where the sum adds them
        msort(rest, [](Inst* x, Inst* y) { return !isC(x) && isC(y); });
        next.clear();
        u32 p = 0, q = 0;
        for (; p < rest.n && !isC(rest[p]) && q < fuse.n; p++, q++)
          next.push(op2(Op::Add, rest[p], fuse[q], b, j, r->loc));
        for (; q + 1 < fuse.n; q += 2)
          next.push(op2(Op::Add, fuse[q], fuse[q + 1], b, j, r->loc));
        for (; p + 1 < rest.n; p += 2)
          next.push(op2(Op::Add, rest[p], rest[p + 1], b, j, r->loc));
        if (!next.n)
          next.push(op2(Op::Add, rest[p++], fuse[q++], b, j, r->loc));
        if (p < rest.n)
          next.push(rest[p]);
        if (q < fuse.n)
          next.push(fuse[q]);
        std::swap(items, next);
      }
      if (r->ptr && items[0]->op == Op::Add)
        items[0]->ptr = true;
      replace(r, items[0]);
      k = j;
      any = true;
    }
  return any;
}

// x * m: a shift for a power of two
RIVR_NOINLINE Inst* Opt::scaleK(Inst* x, i64 m, Block* b, u32& j, const Loc& loc) {
  if (m == 1)
    return x;
  u32 s = log2of(m);
  // a shift of a shift by constants: one shift
  if (s < 64 && x->op == Op::Shl && x->ty == IT_W && !x->imm && isC(x->args[1]) && (u64)x->args[1]->imm + s < M.wordBits) {
    s += (u32)x->args[1]->imm;
    x = x->args[0];
  }
  Inst* c = f->emitConstAt(b, j++, s < 64 ? (i64)s : m, IT_W, loc);
  return op2(s < 64 ? Op::Shl : Op::Mul, x, c, b, j, loc);
}

// log2 of a power of two m > 0, else 64
u32 Opt::log2of(i64 m) {
  if (m <= 0 || (m & (m - 1)))
    return 64;
  u32 s = 0;
  while ((1ll << s) < m)
    s++;
  return s;
}

RIVR_NOINLINE bool Opt::loopAt(Block* H, Loop& L) {
  L.H = H;
  if (!irMatchLoopHeader(H, f->domOrder, f->domIdom, L.P, L.pk, L.latches))
    return false;
  if (L.in.n == f->blocks.n && L.cfgEpoch == f->cfgEpoch) {
    for (Block* b : L.blocks)
      L.in[b->id] = 0;
  } else {
    L.in.assign(f->blocks.n, 0);
    L.cfgEpoch = f->cfgEpoch;
  }
  L.blocks.clear();
  L.in[H->id] = 1;
  L.blocks.push(H);
  for (Block* l : L.latches)
    if (!L.in[l->id]) {
      L.in[l->id] = 1;
      L.blocks.push(l);
    }
  for (u32 q = 1; q < L.blocks.n; q++) {
    Block* b = L.blocks[q];
    for (Block* p : b->preds)
      if (!L.in[p->id]) {
        L.in[p->id] = 1;
        L.blocks.push(p);
      }
  }
  u32 n = L.blocks.n;
  if (n <= 16) {
    Block** bp = L.blocks.p;
    for (u32 i = 1; i < n; i++) {
      Block* v = bp[i];
      u32 id = v->id, j = i;
      while (j > 0 && bp[j - 1]->id > id) {
        bp[j] = bp[j - 1];
        j--;
      }
      bp[j] = v;
    }
  } else {
    u32 minId = L.blocks[0]->id, maxId = minId;
    for (u32 i = 1; i < n; i++) {
      u32 id = L.blocks[i]->id;
      if (id < minId)
        minId = id;
      if (id > maxId)
        maxId = id;
    }
    if (maxId - minId <= n * 8) {
      u32 k = 0;
      const u8* inp = L.in.p;
      Block* const* fp = f->blocks.p;
      Block** bp = L.blocks.p;
      for (u32 id = minId; id <= maxId; id++)
        if (inp[id])
          bp[k++] = fp[id];
    } else
      msort(L.blocks, [](Block* a, Block* b) { return a->id < b->id; });
  }
  return true;
}

// --- loop-invariant code motion ---

// A pure operation of a loop whose operands are defined outside it (or
// by operations moved before) runs once at the end of its preheader
// (Aho, Lam, Sethi and Ullman, 2006, 9.5.2), inner loops first, so
// outer loops take it further, with its constants (selection places
// those at their uses). Not divisions (they may trap), vectors, or
// compares that only tests use (they fold into them). No pressure limit:
// a spilled invariant costs a reload, less than recomputing it.
RIVR_NOINLINE bool Opt::invariantOp(const Loop& L, Inst* x) {
  Op o = x->op;
  bool vecOp = M.vec.bytes && (o == Op::VSplat || o == Op::VPack);
  if ((!numberable(x) && !vecOp) || !x->args.n || (isVecTy(x->ty) && !M.vec.bytes))
    return false;
  if (o >= Op::DivS && o <= Op::RemU) {
    Inst* b = x->args[1];
    u32 w = x->imm ? (u32)x->imm : M.wordBits;
    u64 m = lowMask(w), bv = (u64)b->imm & m;
    if (!isC(b) || !bv || ((o == Op::DivS || o == Op::RemS) && bv == m))
      return false;
  }
  for (Inst* a : x->args)
    if (L.in[a->bb->id] && !isC(a))
      return false;
  // a displacement of its accesses costs nothing (of a register, not of
  // an address constant that selection builds with it)
  if (o == Op::Add && x->args[0]->op != Op::Global && isC(x->args[1]) && M.addr.dispFits(x->args[1]->imm) &&
      addressOnly(x))
    return false;
  if (isCmp(o) || isFCmp(o)) {
    bool tests = true;
    for (Inst* u : x->users)
      tests &= u->op == Op::CondBr || u->op == Op::Select || u->op == Op::DbgValue;
    return !tests;
  }
  return true;
}

// x (and its constants in L) to the end of P, or the equal value there: which
RIVR_NOINLINE Inst* Opt::hoistExpr(const Loop& L, Inst* x, Block* P) {
  for (Inst* a : x->args)
    if (L.in[a->bb->id])
      hoistExpr(L, a, P);
  Block* b = x->bb;
  for (u32 j = 0; j < b->insts.n; j++)
    if (b->insts[j] == x) {
      b->insts.erase(j);
      break;
    }
  P->insts.insert(P->insts.n - 1, x);
  x->bb = P;
  irEpoch++;
  if (isMemOrAddrOp(x->op))
    memEpoch++;
  changed = true;
  for (Inst* y : P->insts)
    if (y != x && !y->dead && (numberable(y) || (M.vec.bytes && (y->op == Op::VSplat || y->op == Op::VPack))) &&
        valueEqual(x, y)) {
      replace(x, y);
      return y;
    }
  return x;
}

// x computed in L only from invariants and constants (moveToEnd lifts it)
RIVR_NOINLINE bool Opt::liftable(const Loop& L, Inst* x, u32 depth) {
  Op o = x->op;
  if (!L.in[x->bb->id] || isC(x))
    return true;
  if (depth > 4 || !numberable(x) || !x->args.n || isVecTy(x->ty) || (o >= Op::DivS && o <= Op::RemU))
    return false;
  for (Inst* a : x->args)
    if (!liftable(L, a, depth + 1))
      return false;
  return true;
}

bool Opt::hoistInvariants(bool pureOnly) {
  bool any = false;
  Loop L;
  // delete single-exit finite counted loops with no side effects and no live-out uses
  for (bool del = true; del;) {
    del = false;
    dominators();
    if (!loopHeaders.n)
      return any;
    for (u32 r = rpo.n; r-- > 0;) {
      Block* H = rpo[r];
      if (H == f->blocks[0] || !loopAt(H, L) || L.latches.n != 1)
        continue;
      Block *exiting = nullptr, *exitBlock = nullptr;
      bool ok = true;
      for (Block* b : L.blocks) {
        for (Block* s : b->succs) {
          if (L.in[s->id]) {
            if (s != H && order[s->id] <= order[b->id]) {
              ok = false;
              break;
            }
          } else {
            if ((exiting && exiting != b) || (exitBlock && exitBlock != s)) {
              ok = false;
              break;
            }
            exiting = b;
            exitBlock = s;
          }
        }
        if (!ok)
          break;
        for (Inst* i : b->insts) {
          if (i->dead || i->op == Op::DbgValue)
            continue;
          bool pure = i->op == Op::Phi || i->op == Op::Br || i->op == Op::CondBr || i->op == Op::Switch ||
                      (numberable(i) && !(i->op >= Op::DivS && i->op <= Op::RemU));
          if (!pure || i->vol) {
            ok = false;
            break;
          }
          for (Inst* u : i->users)
            if (!u->dead && u->op != Op::DbgValue && !L.in[u->bb->id]) {
              ok = false;
              break;
            }
          if (!ok)
            break;
        }
        if (!ok)
          break;
      }
      if (!ok || !exiting || !exitBlock || !dominates(exiting, L.latches[0]))
        continue;
      Inst* t = exiting->term();
      if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1])
        continue;
      bool stayTrue = L.in[t->tgt[0]->id];
      if (stayTrue == L.in[t->tgt[1]->id])
        continue;
      Inst* c = t->args[0];
      if ((c->imm && c->imm != 32) || c->args.n != 2)
        continue;
      bool finite = false;
      for (Inst* iv : H->insts) {
        if (iv->op != Op::Phi)
          break;
        Inst* x = ivStep(L, iv);
        if (!x)
          continue;
        i64 step = x->args[1]->imm;
        for (Inst* v : {x, iv}) {
          if (c->args[0] != v && c->args[1] != v)
            continue;
          Inst* n = c->args[c->args[0] == v ? 1 : 0];
          if (L.in[n->bb->id])
            continue;
          if (stayTrue) {
            if ((c->op == Op::Ne && (step & 1)) ||
                ((c->op == Op::LtS || c->op == Op::LtU) &&
                 ((c->args[0] == v && step == 1) || (c->args[1] == v && step == -1))))
              finite = true;
          } else {
            if ((c->op == Op::Eq && (step & 1)) ||
                ((c->op == Op::LeS || c->op == Op::LeU) &&
                 ((c->args[1] == v && step == 1) || (c->args[0] == v && step == -1))))
              finite = true;
          }
        }
        if (finite)
          break;
      }
      if (!finite)
        continue;
      for (Block* b : L.blocks)
        for (Inst* i : b->insts)
          for (u32 k = i->users.n; k-- > 0;)
            if (!L.in[i->users[k]->bb->id])
              kill(i->users[k]);
      Loc loc = t->loc;
      for (Inst* i : H->insts)
        kill(i);
      H->insts.clear();
      Inst* br = make(Op::Br, nullptr, nullptr, H, loc);
      br->ty = IT_VOID;
      br->tgt[0] = exitBlock;
      H->insts.push(br);
      H->preds.clear();
      H->preds.push(L.P);
      H->succs.clear();
      H->succs.push(exitBlock);
      if (exiting != H) {
        for (Block*& p : exitBlock->preds)
          if (p == exiting)
            p = H;
        for (u32 k = 0; k < exiting->succs.n; k++)
          if (exiting->succs[k] == exitBlock) {
            exiting->succs[k] = exiting->succs.back();
            exiting->succs.pop();
            break;
          }
      }
      f->cfgEpoch++;
      irEpoch++;
      irCleanup(f);
      any = true;
      del = true;
      break;
    }
  }
  slotEscapeAnalysis();
  Vec<Inst*> xs, clobbers;
  Vec<Block*> rpoBlocks, exiting;
  u32 loadCap = std::max(2u, std::min(8u, M.addr.intRegs / 2u));
  auto deref = [&](Inst* ad, u32 sz) -> bool {
    i64 off = 0;
    Inst* base = addrBase(ad, off);
    if (base->op == Op::Slot)
      return off >= 0 && (u64)off + sz <= f->slots[(u32)base->imm].size;
    if (base->op == Op::Global)
      return off >= 0 && (u64)off + sz <= M.globals[(u32)base->imm].size;
    return false;
  };
  auto mayTrap = [&](Inst* i) -> bool {
    if (i->dead || i->op == Op::DbgValue)
      return false;
    Op o = i->op;
    if (isCall(o) || o == Op::Syscall || o == Op::Asm || isMemOp(o) || i->vol)
      return true;
    if (o >= Op::DivS && o <= Op::RemU) {
      Inst* b = i->args[1];
      u32 w = i->imm ? (u32)i->imm : M.wordBits;
      u64 m = lowMask(w), bv = (u64)b->imm & m;
      return !isC(b) || !bv || ((o == Op::DivS || o == Op::RemS) && bv == m);
    }
    if (o == Op::Load || o == Op::Store)
      return !i->size || !deref(i->args[0], i->size);
    return o == Op::VLoad || o == Op::VStore;
  };
  for (u32 r = rpo.n; r-- > 0;) {
    if (!loopAt(rpo[r], L) || L.P->succs.n != 1)
      continue;
    rpoBlocks.clear();
    for (Block* b : L.blocks)
      if (order[b->id] >= 0)
        rpoBlocks.push(b);
    msort(rpoBlocks, [&](Block* a, Block* b) { return order[a->id] < order[b->id]; });
    clobbers.clear();
    exiting.clear();
    bool hasLoad = false;
    for (Block* b : rpoBlocks) {
      bool ex = b->succs.n == 0;
      for (Block* s : b->succs)
        if (!L.in[s->id])
          ex = true;
      if (ex)
        exiting.push(b);
      for (Inst* i : b->insts) {
        if (i->dead || i->op == Op::DbgValue)
          continue;
        if (i->op == Op::Load && !i->vol && i->size && !isVecTy(i->ty))
          hasLoad = true;
        if (i->op == Op::Store || i->op == Op::VStore || isMemWrite(i->op) || isCall(i->op) || i->op == Op::Syscall ||
            i->op == Op::Asm || i->vol || i->op == Op::SlotEnd)
          clobbers.push(i);
      }
    }
    u32 hoistedLoads = 0;
    auto invAddr = [&](Inst* a) -> bool {
      if (!L.in[a->bb->id] || isC(a))
        return true;
      return a->op == Op::Add && a->args.n == 2 && isC(a->args[1]) &&
             (!L.in[a->args[0]->bb->id] || isC(a->args[0]));
    };
    auto canHoistLoad = [&](Inst* ld, bool uncond) -> bool {
      if (ld->vol || !ld->size || isVecTy(ld->ty) || hoistedLoads >= loadCap)
        return false;
      Inst* ad = ld->args[0];
      if (!invAddr(ad))
        return false;
      if (!deref(ad, ld->size) && !uncond)
        return false;
      Inst* obj = addrObj(ad);
      for (Inst* cl : clobbers) {
        if (cl->op == Op::SlotEnd) {
          if (obj && obj->op == Op::Slot && cl->imm == obj->imm)
            return false;
          continue;
        }
        if (isCall(cl->op) || cl->op == Op::Syscall || cl->op == Op::Asm || isMemOp(cl->op) || cl->vol) {
          if (!readOnlyObject(M, obj) && !(obj && obj->op == Op::Slot && slotPrivateAt((u32)obj->imm, cl->bb)))
            return false;
          continue;
        }
        if (mayAlias(cl->args[0], irAccessBytes(cl), ad, ld->size, cl->bb, cl->tc, ld->tc))
          return false;
      }
      return true;
    };
    for (Block* b : rpoBlocks) {
      bool uncondBlock = false;
      if (hasLoad && hoistedLoads < loadCap) {
        bool domAll = true;
        for (Block* lt : L.latches)
          if (!dominates(b, lt)) {
            domAll = false;
            break;
          }
        for (Block* ex : exiting)
          if (domAll && !dominates(b, ex)) {
            domAll = false;
            break;
          }
        if (domAll) {
          uncondBlock = true;
          for (Block* y : rpoBlocks) {
            if (dominates(b, y))
              continue;
            for (Block* s : y->succs)
              if (L.in[s->id] && order[s->id] <= order[y->id]) {
                uncondBlock = false;
                break;
              }
            for (Inst* i : y->insts)
              if (uncondBlock && mayTrap(i)) {
                uncondBlock = false;
                break;
              }
            if (!uncondBlock)
              break;
          }
        }
      }
      xs.clear();
      for (Inst* x : b->insts)
        xs.push(x);
      bool trapped = false;
      for (Inst* x : xs) {
        if (x->dead)
          continue;
        if (invariantOp(L, x)) {
          hoistExpr(L, x, L.P);
          any = true;
        } else if (!pureOnly && x->op == Op::Load && canHoistLoad(x, uncondBlock && !trapped)) {
          hoistExpr(L, x, L.P);
          hoistedLoads++;
          any = true;
        } else if (uncondBlock && !trapped) {
          trapped |= mayTrap(x);
        }
      }
    }
  }
  return any;
}

// a loop the count register may count (FT_CLOOP): innermost (no other
// block of it heads a loop), one latch, no calls or jumps through tables
// where the register does not survive them
RIVR_NOINLINE bool Opt::countable(const Loop& L) {
  if (!(M.features & FT_CLOOP) || L.latches.n != 1)
    return false;
  for (Block* b : L.blocks) {
    for (Block* p : b->preds)
      if (b != L.H && L.in[p->id] && order[p->id] >= 0 && dominates(b, p))
        return false;
    for (Inst* i : b->insts) {
      if (i->dead)
        continue;
      if ((M.cloop & CL_NOCALL) && (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || expandCalls(M, i)))
        return false;
      if ((M.cloop & CL_NOJUMP) && (i->op == Op::Switch || i->op == Op::JumpTable))
        return false;
    }
  }
  return true;
}

// the step of a basic induction variable: a word phi of H that every
// latch edge steps by the same addition of a constant
RIVR_NOINLINE Inst* Opt::ivStep(const Loop& L, Inst* iv) {
  if (iv->dead || iv->op != Op::Phi || iv->ty != IT_W)
    return nullptr;
  Inst* x = nullptr;
  for (u32 k = 0; k < L.H->preds.n; k++) {
    if (k == L.pk)
      continue;
    Inst* a = iv->args[k];
    if (a->op != Op::Add || a->args[0] != iv || !isC(a->args[1]) || (x && a != x))
      return nullptr;
    x = a;
  }
  return x;
}

// or, with reg, by a loop invariant register: an induction variable for
// the address induction variables only
RIVR_NOINLINE Inst* Opt::ivStepReg(const Loop& L, Inst* iv) {
  if (iv->dead || iv->op != Op::Phi || iv->ty != IT_W)
    return nullptr;
  Inst* x = nullptr;
  for (u32 k = 0; k < L.H->preds.n; k++) {
    Inst* a = iv->args[k];
    if (k != L.pk && (a->op != Op::Add || a->args[0] != iv || (x && a != x)))
      return nullptr;
    x = k != L.pk ? a : x;
  }
  Inst* s = x ? x->args[1] : nullptr;
  return s && !isC(s) && s->ty == IT_W && (!L.in[s->bb->id] || invOp(L, s)) ? x : ivStep(L, iv);
}

// an operation of the loop on invariants or constants only (an invariant
// step the loop computes), copied before instruction j of P by invCopy
RIVR_NOINLINE bool Opt::invOp(const Loop& L, Inst* s) {
  bool arith = s->op == Op::Add || s->op == Op::Sub || s->op == Op::Shl || s->op == Op::Mul;
  if (!arith || s->args.n != 2)
    return false;
  for (Inst* a : s->args)
    if (!isC(a) && L.in[a->bb->id])
      return false;
  return true;
}

RIVR_NOINLINE Inst* Opt::invCopy(const Loop& L, Inst* s, Block* P, u32& j) {
  if (!L.in[s->bb->id])
    return s;
  Inst* c = clone(s, P);
  P->insts.pop();
  for (u32 k = 0; k < s->args.n; k++)
    addArg(c, invCopy(L, s->args[k], P, j));
  putAt(P, j++, c);
  return c;
}

// the exit test of a loop with one latch: the latch's branch, or that of
// its only predecessor before a latch of only a jump (T), continuing
// into the loop on a compare of the step x with an invariant n: x < n
// for a step of +1, n < x for -1 (down); its compare, nullptr if none
RIVR_NOINLINE Inst* Opt::exitTest(const Loop& L, Inst* x, Inst*& n, bool& down, Block*& T, bool multi) {
  bool reg = !isC(x->args[1]);
  if (reg && !multi)
    return nullptr;
  i64 step = reg ? 0 : x->args[1]->imm;
  for (Block* b : L.blocks) {
    Inst* c = loopTest(L, b, multi && !reg);
    if (!c || irRealUsers(c) != 1)
      continue;
    if (c->op == Op::Ne) {
      if (step <= 0 || (c->args[0] != x && c->args[1] != x))
        continue;
      down = false;
      n = c->args[c->args[0] == x ? 1 : 0];
      if (!L.in[n->bb->id]) {
        T = b;
        return c;
      }
      continue;
    }
    down = !reg && c->args[1] == x;
    n = c->args[!down];
    bool stepOk = reg ? !down : multi ? (down ? step < 0 : step > 0)
                                      : step == (down ? -1 : 1);
    if (c->args[down] == x && !L.in[n->bb->id] && stepOk) {
      T = b;
      return c;
    }
  }
  return nullptr;
}

// the compare of b's branch on each iteration's path (b dominates the
// only latch) that stays in the loop on a < b (or a != b) and leaves it otherwise
RIVR_NOINLINE Inst* Opt::loopTest(const Loop& L, Block* b, bool allowNe) {
  Inst* t = L.in[b->id] && L.latches.n == 1 && dominates(b, L.latches[0]) ? b->term() : nullptr;
  if (!t || t->op != Op::CondBr || !L.in[t->tgt[0]->id] || L.in[t->tgt[1]->id])
    return nullptr;
  Inst* c = t->args[0];
  return c->op == Op::LtS || c->op == Op::LtU || (allowNe && c->op == Op::Ne) ? c : nullptr;
}

// the exit test compares words: a 32-bit compare of i0 and n extended
// from 32 bits as it compares (the counter runs between them)
RIVR_NOINLINE bool Opt::wordTest(Inst* c, Inst* i0, Inst* n) {
  bool sign = c->op == Op::LtS;
  return !c->imm || (c->imm == 32 && extendedFrom(i0, 32, sign) && extendedFrom(n, 32, sign));
}

// P is entered only where a < b holds (compare c's kind): the branch of
// its only predecessor on a < b, or the other way on b <= a (with to: P's
// own branch into to); with ranges (current dominators) also the facts at
// P's entry (factsAt) that hold either or decide it (unsigned 0 < b: b != 0)
RIVR_NOINLINE bool Opt::guarded(Block* P, Inst* c, Inst* a, Inst* b, Block* to, bool ranges) {
  // or constants that hold it
  if (isC(a) && isC(b) && !c->imm) {
    u32 sh = 64 - M.wordBits;
    return c->op == Op::LtS ? a->imm < b->imm : (u64)a->imm << sh < (u64)b->imm << sh;
  }
  Inst* gt = to ? P->term() : P->preds.n == 1 ? P->preds[0]->term()
                                              : nullptr;
  to = to ? to : P;
  Inst* g = gt && gt->op == Op::CondBr && gt->tgt[0] != gt->tgt[1] ? gt->args[0] : nullptr;
  Op le = c->op == Op::LtS ? Op::LeS : Op::LeU;
  if (g && g->imm == c->imm &&
      ((g->op == c->op && g->args[0] == a && g->args[1] == b && gt->tgt[0] == to) ||
       (g->op == le && g->args[0] == b && g->args[1] == a && gt->tgt[1] == to) ||
       (c->op == Op::LtU && isK(a, 0) &&
        ((g->op == Op::Ne && gt->tgt[0] == to) || (g->op == Op::Eq && gt->tgt[1] == to)) &&
        ((g->args[0] == b && isK(g->args[1], 0)) || (g->args[1] == b && isK(g->args[0], 0))))))
    return true;
  // d >=u (1 << s) implies 0 <u (d >> s); a 32-bit unsigned lower bound on d
  // also lower-bounds the full word since upper bits can only add >= 0
  if (g && (g->imm == c->imm || (!c->imm && g->imm == 32)) && c->op == Op::LtU && isK(a, 0) && b->op == Op::ShrL &&
      isC(b->args[1])) {
    u32 w = g->imm ? (u32)g->imm : M.wordBits;
    if ((u64)b->args[1]->imm < w) {
      u64 thr = 1ull << (u64)b->args[1]->imm;
      u64 mask = ~0ull >> (64 - w);
      Inst* x = b->args[0];
      if (g->args[0] != x && g->args[1] != x && x->op == Op::Add && isC(x->args[1]) && x->args[1]->imm < 0) {
        u64 k = 0ull - (u64)x->args[1]->imm;
        if (k <= mask - thr) {
          x = x->args[0];
          thr += k;
        }
      }
      if (gt->tgt[1] == to && g->args[0] == x && isC(g->args[1]) &&
          ((g->op == Op::LtU && ((u64)g->args[1]->imm & mask) >= thr) ||
           (g->op == Op::LeU && ((u64)g->args[1]->imm & mask) >= thr - 1)))
        return true;
      if (gt->tgt[0] == to && g->args[1] == x && isC(g->args[0]) &&
          ((g->op == Op::LeU && ((u64)g->args[0]->imm & mask) >= thr) ||
           (g->op == Op::LtU && ((u64)g->args[0]->imm & mask) >= thr - 1)))
        return true;
    }
  }
  Vec<Fact> fs;
  i64 v;
  if (!ranges || to != P)
    return false;
  factsAt(P, fs);
  // cl <=u n0 - a with a <= n0 and cl >= 1 implies a < n0 - (cl - 1)
  if (g && g->imm == c->imm && g->op == Op::LeU && gt->tgt[0] == to && b->op == Op::Sub &&
      ((g->args[1]->op == Op::Sub && g->args[1]->args[1] == a && b->args[0] == g->args[1]->args[0]) ||
       (isK(a, 0) && g->args[1] == b->args[0]))) {
    Inst *cl = g->args[0], *d = b->args[1];
    bool dIsClM1 = (d->op == Op::Sub && d->args[0] == cl && isK(d->args[1], 1)) ||
                   (d->op == Op::Add && d->args[0] == cl && isK(d->args[1], -1));
    bool clPos = cl->op == Op::VLen ||
                 (cl->op == Op::Add && cl->args[0]->op == Op::VLen && isC(cl->args[1]) && cl->args[1]->imm >= 0);
    if (dIsClM1 && clPos && decides(fs, le, a, b->args[0], (u32)c->imm, v) && v)
      return true;
  }
  // a + min_u(lim - a, span) with a < lim and span > 0 implies a < b
  if (b->op == Op::Add && (b->args[0] == a || b->args[1] == a)) {
    Inst* take = b->args[0] == a ? b->args[1] : b->args[0];
    Inst *rem = nullptr, *span = nullptr;
    if (take->op == Op::UMin) {
      rem = take->args[0];
      span = take->args[1];
      if (span->op == Op::Sub && span->args[1] == a)
        std::swap(rem, span);
    } else if (take->op == Op::Select && take->args[0]->op == Op::LtU &&
               take->args[0]->args[0] == take->args[1] && take->args[0]->args[1] == take->args[2]) {
      rem = take->args[1];
      span = take->args[2];
    }
    auto posSpan = [](Inst* s) {
      if (isC(s) && s->imm > 0)
        return true;
      if (s->op == Op::VLen)
        return true;
      if (s->op == Op::Shl && s->args[0]->op == Op::VLen && isC(s->args[1]) && s->args[1]->imm > 0 && s->args[1]->imm < 16)
        return true;
      if ((s->op == Op::Sub || s->op == Op::Add) && s->args[0]->op == Op::Shl && s->args[0]->args[0]->op == Op::VLen &&
          s->args[1] == s->args[0]->args[0] && isC(s->args[0]->args[1]) && s->args[0]->args[1]->imm > 0 && s->args[0]->args[1]->imm < 16)
        return true;
      return s->op == Op::Mul && s->args[0]->op == Op::VLen && isC(s->args[1]) && s->args[1]->imm > 0 && s->args[1]->imm <= 65536;
    };
    if (rem && rem->op == Op::Sub && rem->args[1] == a && posSpan(span)) {
      Inst* lim = rem->args[0];
      if (decides(fs, c->op, a, lim, (u32)c->imm, v) && v)
        return true;
      if (a->op == Op::Phi && a->bb == P && P->preds.n == 2) {
        bool all = true;
        for (u32 k = 0; k < P->preds.n && all; k++) {
          Block* pr = P->preds[k];
          all &= guarded(pr, c, a->args[k], lim, P, false) || guarded(pr, c, a->args[k], lim, nullptr, true);
        }
        if (all)
          return true;
      }
    }
  }
  for (const Fact& F : fs)
    if (F.c->op == le && !F.v && F.c->imm == c->imm && F.c->args.n == 2 && F.c->args[0] == b && F.c->args[1] == a)
      return true;
  return decides(fs, c->op, a, b, (u32)c->imm, v) && v;
}

// a memory access at p (plus constants, shifts or an invariant) in a block that
// runs on every iteration (dominating the latches): p stays in one object
RIVR_NOINLINE bool Opt::everyIteration(const Loop& L, Inst* p) {
  for (Inst* u : p->users) {
    bool mem = (u->op == Op::Load || u->op == Op::Store || u->op == Op::VLoad || u->op == Op::VStore) && u->args[0] == p;
    if (mem) {
      bool all = true;
      for (Block* l : L.latches)
        all &= dominates(u->bb, l);
      if (all)
        return true;
    } else if (L.in[u->bb->id] &&
               ((u->op == Op::Add && (isC(u->args[1]) || !L.in[u->args[u->args[0] == p]->bb->id])) ||
                (u->op == Op::Shl && u->args[0] == p && isC(u->args[1]) && u->args[1]->imm > 0 && u->args[1]->imm < M.wordBits)) &&
               everyIteration(L, u)) {
      return true;
    }
  }
  return false;
}

bool Opt::sameSym(const Vec<Sym>& a, const Vec<Sym>& b) {
  if (a.n != b.n)
    return false;
  for (u32 j = 0; j < a.n; j++)
    if (a[j].v != b[j].v || a[j].f != b[j].f)
      return false;
  return true;
}

RIVR_NOINLINE void Opt::accessesAt(Inst* a, i64 d, bool plain, Vec<Acc>& out) {
  for (Inst* u : a->users)
    if (u->op == Op::Load || u->op == Op::Store || u->op == Op::VLoad || u->op == Op::VStore || u->op == Op::Prefetch)
      out.push(Acc{u, d, plain});
    else if (u->op == Op::Add)
      accessesAt(u, d + u->args[1]->imm, false, out);
}

// the cost model of one group, for iv stepped by c (or by a register:
// reg) in block X, the exit test in T (null: none)
RIVR_NOINLINE void Opt::costs(Group& g, const Loop& L, i64 c, bool reg, Block* X, const Vec<Group>& gs, Block* T) {
  const AddrModes& am = M.addr;
  bool indexed = M.features & FT_INDEXED, none = false, shift = false, disp = false, fitDisp = false;
  u32 idxMiss = 0;
  for (Acc& a : g.acc) {
    // prefetches without an index form
    bool isSt = a.m->op == Op::Store || a.m->op == Op::VStore;
    u32 sz = (a.m->op == Op::VLoad || a.m->op == Op::VStore) ? 16 : a.m->size;
    u32 sh = indexed && a.m->op != Op::Prefetch
                 ? am.shiftsOf(sz, (isSt ? a.m->args[1] : a.m)->ty, isSt)
                 : 0;
    if (!(sh & 1))
      none = true;
    else if (g.s >= 8 || !(sh >> g.s & 1))
      shift = true;
    disp |= a.d && !a.plain && !am.indexDisp;
    if (!am.indexDisp && !am.dispFits(a.d, isFloatTy((isSt ? a.m->args[1] : a.m)->ty)))
      idxMiss++;
    else
      fitDisp = true;
  }
  // the invariant terms: one more sum; without index+disp, each out-of-range
  // displacement costs its own add (and shladd/add when unindexed)
  g.idx = (fitDisp && (none || disp)) + idxMiss * (1 + (u32)none) + (g.sym.n > 0);
  // b + (i << s) in one instruction (shAdd) where the sum is needed; a
  // factor of no power of two is a multiplication
  g.shift = g.m != 1 && (none || shift) && !(g.idx && g.s < 64 && (M.shAdd >> g.s & 1));
  // the pointer: an update form at the last access of X (post) or the
  // first (pre) takes the step; else the offset all displacements fit.
  // X: the step's block, or the one block of all accesses on every iteration
  g.at = g.acc[0].m->bb;
  for (Acc& a : g.acc)
    if (a.m->bb != g.at || L.latches.n != 1 || !dominates(g.at, L.latches[0]))
      g.at = X;
  Block* X0 = X;
  X = g.at;
  i64 cs = (i64)((u64)c * (u64)g.m);
  i32 post = -1, pre = -1;
  u32 at = 0, best = ~0u;
  // a register step's pre form steps before the group's first address
  bool inX = true;
  for (Inst* a : g.uses)
    inX &= a->bb == X;
  for (u32 k = 0; k < g.acc.n; k++) {
    Inst* m = g.acc[k].m;
    inX &= m->bb == X;
    if (m->bb != X || m->op == Op::Prefetch || m->op == Op::VLoad || m->op == Op::VStore)
      continue;
    u32 j = indexOf(X, m);
    bool st = m->op == Op::Store, fp = isFloatTy((st ? m->args[1] : m)->ty);
    if ((reg ? am.updateReg(m->size, st, false, fp) : am.update(m->size, st, cs, false, fp)) && (post < 0 || j > at))
      post = (i32)k, at = j;
    if ((reg ? am.updateReg(m->size, st, true, fp) : am.update(m->size, st, cs, true, fp)) && (pre < 0 || j < best))
      pre = (i32)k, best = j;
  }
  if (reg && !inX)
    pre = -1;
  g.ptr = 1;
  g.back = false;
  if (post >= 0 || pre >= 0) {
    g.ptr = 0;
    g.back = reg && post < 0;
    g.d0 = post >= 0 ? g.acc[(u32)post].d : g.acc[(u32)pre].d - (reg ? 0 : cs);
  } else {
    // without update forms stepped after the step of iv where only that
    // reaches the exit test, which can then move to the pointer
    if (T && !dominates(g.at, T) && dominates(X0, T))
      g.at = X0;
    best = ~0u;
    auto accFp = [](const Acc& a) { return isFloatTy((a.m->op == Op::Store ? a.m->args[1] : a.m)->ty); };
    auto tryBase = [&](i64 d0) {
      u32 miss = 0;
      for (Acc& a : g.acc)
        miss += !am.dispFits(a.d - d0, accFp(a));
      if (miss < best) {
        best = miss;
        g.d0 = d0;
      }
    };
    tryBase(0);
    for (Acc& a : g.acc)
      tryBase(a.d);
    if (best > 0 && g.acc.n) {
      i64 minD = g.acc[0].d;
      bool anyFp = false;
      for (Acc& a : g.acc) {
        if (a.d < minD)
          minD = a.d;
        anyFp |= accFp(a);
      }
      i32 lo = anyFp && (am.fpDispLo || am.fpDispHi) ? am.fpDispLo : am.dispLo;
      if (lo < 0)
        tryBase(minD - lo);
    }
  }
  for (Acc& a : g.acc)
    g.ptr += !am.dispFits(a.d - g.d0, isFloatTy((a.m->op == Op::Store ? a.m->args[1] : a.m)->ty));
  // the base: a register only while it has users in the loop besides
  // the groups at it
  Inst* b = g.b;
  g.reg = b->op == Op::Global || b->op == Op::Slot || b->op == Op::Func;
  for (Inst* u : b->users)
    if (!u->dead && L.in[u->bb->id] && u->op != Op::DbgValue) {
      bool own = false;
      for (const Group& e : gs)
        for (Inst* a : e.uses)
          own |= e.b == b && a == u;
      g.reg |= !own;
    }
}

// iv dies when the uses in `gone` (marked by id) leave: only its step,
// the exit compare and those reach it (through the arithmetic of terms)
// (with L: only its uses in L count; with X: the uses of iv and its step
// xs outside X, whose exit values are rewritten)
RIVR_NOINLINE bool Opt::dies(Inst* v, Inst* iv, Inst* cmp, const Vec<u8>& gone, u32 depth, const Loop* L, const Loop* X,
                             Inst* xs) {
  for (Inst* u : v->users) {
    if (u->dead || u->op == Op::DbgValue || u == iv || u == cmp || gone[u->id] || (L && !L->in[u->bb->id]))
      continue;
    if (X && (v == iv || v == xs) && !X->in[u->bb->id])
      continue;
    bool lin = u->op == Op::Add || u->op == Op::Sub || u->op == Op::Shl || u->op == Op::Mul;
    if (lin && depth < 8 && dies(u, iv, cmp, gone, depth + 1, L, X, xs))
      continue;
    return false;
  }
  return true;
}

// lftr() can move the exit test in T to a new pointer (groups in mask) or
// scaled induction variable: stepped by a power of two in a block
// dominating T, beyond byte steps with an access on every iteration
RIVR_NOINLINE bool Opt::testMoves(const Loop& L, Block* T, Inst* x, i64 c, u32 mask, bool sc, const Vec<Group>& gs) {
  for (u32 k = 0; k < gs.n; k++) {
    const Group& g = gs[k];
    bool p = mask >> k & 1;
    if (!p && !(sc && g.shift && !g.sym.n))
      continue;
    u64 a = (u64)(g.m < 0 ? -g.m : g.m);
    if (!a || (a & (a - 1)) || !dominates(p ? g.at : x->bb, T))
      continue;
    if (c && a == 1)
      return true;
    for (Inst* u : g.uses) {
      bool all = true;
      for (Block* l : L.latches)
        all &= dominates(u->bb, l);
      if (all)
        return true;
    }
  }
  return false;
}

bool Opt::reduceIVs() {
  if (!hasLoops())
    return false;
  bool any = false;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    heads.push(b);
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  Loop L;
  Vec<Inst*> phis;
  Vec<Group> gs;
  Vec<u8> gone;
  Vec<i64> ms;
  Vec<Inst*> scaled, syms;
  Vec<Sym> sym;
  for (Block* H : heads) {
    if (!loopAt(H, L))
      continue;
    phis.clear();
    for (Inst* x : H->insts) {
      if (x->op != Op::Phi)
        break;
      phis.push(x);
    }
    for (Inst* iv : phis) {
      Inst* x = ivStepReg(L, iv);
      if (!x)
        continue;
      // a register step: pointers stepped by its multiples
      Inst* sr = isC(x->args[1]) ? nullptr : x->args[1];
      i64 c = sr ? 0 : x->args[1]->imm;
      // the address groups
      gs.clear();
      for (Block* b : L.blocks) {
        for (Inst* a : b->insts) {
          if (a->dead || a->op != Op::Add || a->ty != IT_W || !addressOnly(a, false, true))
            continue;
          for (u32 k = 0; k < 2; k++) {
            Inst* base = a->args[1 - k];
            Affine af;
            if (isC(base) || (L.in[base->bb->id] && !symbolic(base)) || !decomposeIVTerm(a->args[k], iv, x, L.in, af, sym))
              continue;
            i64 m = af.scale, d = af.offset;
            bool plain = !af.extra;
            Group* g = nullptr;
            i64 dd;
            for (Group& e : gs)
              if (e.b == base && e.m == m && !__builtin_sub_overflow(d, e.ks[0], &dd) && M.addr.dispFits(dd) && sameSym(e.sym, sym))
                g = &e;
            if (!g) {
              g = &gs.add();
              g->b = base;
              g->m = m;
              g->s = log2of(m);
              g->sym.clear();
              for (Sym& t : sym)
                g->sym.push(t);
            }
            g->uses.push(a);
            g->ks.push(d);
            accessesAt(a, d, plain, g->acc);
            break;
          }
        }
      }
      if (gs.n > 12 && !M.addr.dispLo && !M.addr.dispHi) {
        u32 n = 0;
        for (u32 k = 0; k < gs.n; k++) {
          Group* dst = nullptr;
          for (u32 e = 0; e < n; e++)
            if (gs[e].b == gs[k].b && gs[e].m == gs[k].m && sameSym(gs[e].sym, gs[k].sym)) {
              dst = &gs[e];
              break;
            }
          if (dst) {
            for (Inst* a : gs[k].uses)
              dst->uses.push(a);
            for (i64 d : gs[k].ks)
              dst->ks.push(d);
            for (const Acc& a : gs[k].acc)
              dst->acc.push(a);
          } else {
            if (n != k)
              gs[n] = std::move(gs[k]);
            n++;
          }
        }
        gs.resize(n);
      }
      if (!gs.n || gs.n > 12)
        continue;
      // the exit: a counted loop's register (FT_CLOOP), or a test of
      // another induction variable (linear function test replacement)
      auto posRegStep = [](Inst* s) {
        if (s->op == Op::VLen)
          return true;
        if (s->op == Op::Shl && s->args[0]->op == Op::VLen && isC(s->args[1]) && s->args[1]->imm > 0 && s->args[1]->imm < 16)
          return true;
        return s->op == Op::Mul && s->args[0]->op == Op::VLen && isC(s->args[1]) && s->args[1]->imm > 0 && s->args[1]->imm <= 64;
      };
      Inst* n = nullptr;
      bool down = false;
      Block* T = nullptr;
      Inst* cmp = (!sr || posRegStep(sr)) ? exitTest(L, x, n, down, T, true) : nullptr;
      for (Group& g : gs)
        costs(g, L, c, sr, x->bb, gs, T);
      // exit values (LLVM IndVarSimplify's rewriteLoopExitValues): the
      // uses of iv and x after the loop, phis of exit edges leaving the
      // loop or others, become (q - b) >> s of a pointer q = b + iv << s
      // of the loop, so iv may die
      bool exitRw = !sr || posRegStep(sr);
      Inst* i0 = iv->args[L.pk];
      bool counted = cmp && !sr && !down && cmp->op != Op::Ne && countable(L);
      bool exitBound = cmp && cmp->op != Op::Ne && wordTest(cmp, i0, n) && guarded(L.P, cmp, down ? n : i0, down ? i0 : n, nullptr, true);
      bool exitOk = cmp && (counted || exitBound || (cmp->op == Op::Ne && !sr && wordTest(cmp, i0, n)));
      // 0: cannot rewrite exit values, 1: exact or ShrL, 2: ShrA
      auto fitsBits = [&](Inst* v, u32 b, bool sign) {
        if (!b)
          return isC(v) && !v->imm;
        if (b >= M.wordBits)
          return true;
        if (extendedFrom(v, b, sign, 4))
          return true;
        return v->zeroAbove && v->zeroAbove <= (sign ? b - 1 : b);
      };
      Vec<u8> rwMode;
      rwMode.assign(gs.n, 0);
      if (exitRw) {
        setZeroAbove();
        for (u32 k = 0; k < gs.n; k++) {
          Group& g = gs[k];
          if (g.back || g.s >= M.wordBits)
            continue;
          if (!g.s) {
            rwMode[k] = 1;
            continue;
          }
          if (sr)
            continue;
          u32 bits = M.wordBits - g.s;
          if (exitBound && (c == 1 || c == -1)) {
            if (fitsBits(i0, bits, false) && fitsBits(n, bits, false))
              rwMode[k] = 1;
            else if (cmp->op == Op::LtS && fitsBits(i0, bits, true) && fitsBits(n, bits, true))
              rwMode[k] = 2;
          }
          if (!rwMode[k] && M.wordBits == 64 && bits > 2 && c > 0 && (u64)c < (1ull << (bits - 2)) && fitsBits(i0, bits - 1, false)) {
            bool every = false;
            for (const Acc& a : g.acc) {
              bool dom = true;
              for (Block* l : L.latches)
                dom &= dominates(a.m->bb, l);
              every |= dom;
            }
            if (every)
              rwMode[k] = 1;
          }
        }
      }
      gone.resize(f->nextId);
      // every choice: groups as pointers (mask), the scaled index of the
      // other ones as induction variables of their own (sc); per
      // iteration the instructions, and the registers beside the ones
      // they free (a margin of one where there are 24 or more)
      u32 bestMask = 0;
      bool bestScaled = false, bestRw = false;
      i64 bestCost = -1;
      i32 bestRegs = 0;
      // beyond the old margin what the loop's register pressure leaves
      i32 slack = M.addr.intRegs >= 24 ? 1 : 0, room = (i32)M.addr.intRegs - loopValues(f, L.in);
      slack = room > slack ? room : slack;
      for (u32 mask = 0; mask < 1u << gs.n; mask++)
        for (u32 sc = 0; sc < 2; sc++) {
          i64 cost = 0;
          i32 regs = 0;
          bool scaledOk = true;
          ms.clear();
          gone.fill(0);
          for (u32 k = 0; k < gs.n; k++) {
            Group& g = gs[k];
            bool p = mask >> k & 1;
            if (p) {
              cost += g.ptr;
              // and a scaled register step, one per factor
              bool seen = false;
              for (u32 e = 0; e < k; e++)
                seen |= (mask >> e & 1) && gs[e].m == g.m;
              regs += 1 + (sr && g.m != 1 && !seen);
            } else {
              cost += g.idx;
              bool seen = false;
              for (i64 e : ms)
                seen |= e == g.m;
              if (g.shift && !seen)
                ms.push(g.m);
              scaledOk &= g.shift;
            }
            if (p || sc)
              for (Inst* a : g.uses)
                gone[a->id] = 1;
          }
          // a base whose groups all become pointers dies: one takes its register
          for (u32 k = 0; k < gs.n; k++) {
            bool first = true, all = !gs[k].reg;
            for (u32 e = 0; e < gs.n; e++)
              if (gs[e].b == gs[k].b) {
                first &= e >= k;
                all &= mask >> e & 1;
              }
            regs -= first && all;
          }
          // an invariant term whose uses in the loop all leave frees its register
          syms.clear();
          for (u32 k = 0; k < gs.n; k++)
            if (mask >> k & 1)
              for (Sym& t : gs[k].sym) {
                bool seen = false;
                for (Inst* v : syms)
                  seen |= v == t.v;
                if (!seen) {
                  syms.push(t.v);
                  regs -= !isC(t.v) && t.v != sr && dies(t.v, iv, nullptr, gone, 0, &L);
                }
              }
          if (sc && (sr || !scaledOk || !ms.n))
            continue;
          cost += ms.n;
          regs += sc ? (i32)ms.n : 0;
          bool rwOk = false;
          for (u32 k = 0; k < gs.n; k++)
            rwOk |= exitRw && (mask >> k & 1) && rwMode[k];
          bool plain = dies(iv, iv, cmp, gone), rw = !plain && rwOk && dies(iv, iv, cmp, gone, 0, nullptr, &L, x);
          bool dead = (cmp ? exitOk : true) && (mask || sc) && (plain || rw) && (!cmp || counted || testMoves(L, T, x, c, mask, sc, gs));
          if (cmp && dead && !counted && !mask && !sc)
            dead = false;
          rw &= dead;
          // the rewritten exit values keep the pointer's base
          if (dead)
            regs -= !rw;
          else
            cost++;
          // then fewer multiplications in the loop (LLVM's NumIVMuls), where
          // a pointer is no spill candidate (more than 8 registers)
          u32 muls = 0;
          for (i64 e : ms)
            muls += !sc && log2of(e) == 64 && M.addr.intRegs > 8;
          cost = cost * 16 + muls;
          if (regs > slack || (bestCost >= 0 && (cost > bestCost || (cost == bestCost && regs >= bestRegs))))
            continue;
          bestCost = cost;
          bestRegs = regs;
          bestMask = mask;
          bestScaled = sc;
          bestRw = rw;
        }
      if (bestCost < 0)
        continue;
      Loc loc = x->loc;
      Block* P = L.P;
      bool did = false;
      // pointers and scaled induction variables: i0 * m on entry, stepped
      // after x by c * m, or at the end of its accesses' block B
      // (a register step rs: at the end of B, or before at)
      auto newIV = [&](Inst* start, i64 step, Block* B, Inst* rs = nullptr, Inst* before = nullptr) {
        Inst* q = insertAt(H, 0, Op::Phi, IT_W, loc);
        u32 at = before ? indexOf(B, before) : B == x->bb && !rs ? indexOf(B, x) + 1
                                                                 : B->insts.n - 1;
        Inst* next = rs ? op2(Op::Add, q, rs, B, at, loc) : addK(q, step, B, at, loc);
        for (u32 e = 0; e < H->preds.n; e++)
          addArg(q, e == L.pk ? start : next);
        return q;
      };
      ms.clear();
      scaled.clear();
      Inst *rwQ = nullptr, *rwBase = nullptr;
      u32 rwS = 0;
      bool rwSign = false;
      if (sr) {
        u32 j = P->insts.n - 1;
        sr = invCopy(L, sr, P, j);
      }
      for (u32 k = 0; k < gs.n; k++) {
        Group& g = gs[k];
        i64 cm = (i64)((u64)c * (u64)g.m);
        if (bestMask >> k & 1) {
          u32 j = P->insts.n - 1;
          Inst* b = g.b;
          if (L.in[b->bb->id]) {
            b = clone(b, P);
            P->insts.pop();
            putAt(P, j++, b);
          }
          bool inb = g.uses.n > 0;
          for (Inst* a : g.uses)
            inb &= a->ptr;
          Inst* st = b;
          for (Sym& t : g.sym) {
            Inst* prev = st;
            st = t.f < 0 && t.f != INT64_MIN ? op2(Op::Sub, st, scaleK(t.v, -t.f, P, j, loc), P, j, loc)
                                             : op2(Op::Add, st, scaleK(t.v, t.f, P, j, loc), P, j, loc);
            if (inb && st != prev && st->op == Op::Add)
              st->ptr = true;
          }
          bool rwg = bestRw && !rwQ && rwMode[k];
          Inst* base = rwg ? addK(st, g.d0, P, j, loc) : nullptr;
          Inst* prev = st;
          st = op2(Op::Add, st, scaleK(i0, g.m, P, j, loc), P, j, loc);
          if (inb && st != prev && st->op == Op::Add)
            st->ptr = true;
          st = addK(st, g.d0, P, j, loc);
          Inst* rs = sr ? scaleK(sr, g.m, P, j, loc) : nullptr;
          // a pre form of a register step: the step before the first address, which the addresses take
          Inst* first = nullptr;
          if (g.back) {
            st = op2(Op::Sub, st, rs, P, j, loc);
            for (Inst* a : g.uses)
              if (!first || indexOf(g.at, a) < indexOf(g.at, first))
                first = a;
          }
          Inst* q = newIV(st, cm, g.at, rs, first);
          if (rwg) {
            rwQ = q;
            rwBase = base;
            rwS = g.s;
            rwSign = rwMode[k] == 2;
          }
          Inst* next = q->args[L.pk == 0 ? 1 : 0];
          // stepped after x: addresses after the step take it, q dies there
          bool after = !g.back && !rs && g.at == x->bb;
          for (Inst* a : g.uses)
            after &= a->bb == g.at ? indexOf(g.at, a) > indexOf(g.at, next) : dominates(g.at, a->bb);
          Inst* from = g.back || after ? next : q;
          for (u32 u = 0; u < g.uses.n; u++) {
            Inst* a = g.uses[u];
            u32 ja = indexOf(a->bb, a);
            replace(a, addK(from, (i64)((u64)g.ks[u] - (u64)g.d0 - (after ? (u64)cm : 0)), a->bb, ja, a->loc));
          }
          did = true;
          continue;
        }
        if (g.sym.n)
          continue;
        bool sc = bestScaled && g.shift;
        // the index form: one sum b + index for several addresses, the
        // accesses at displacements
        if (!sc && (!g.idx || g.uses.n < 2))
          continue;
        Block* B = g.uses[0]->bb;
        bool one = true;
        for (Inst* a : g.uses)
          one &= a->bb == B;
        if (!sc && !one)
          continue;
        Inst* j0 = nullptr;
        for (u32 e = 0; e < ms.n; e++)
          if (ms[e] == g.m)
            j0 = scaled[e];
        if (sc && !j0) {
          u32 j = P->insts.n - 1;
          j0 = newIV(scaleK(i0, g.m, P, j, loc), cm, x->bb);
          ms.push(g.m);
          scaled.push(j0);
        }
        bool inb = g.uses.n > 0;
        for (Inst* a : g.uses)
          inb &= a->ptr;
        Inst* t = nullptr;
        if (one) {
          u32 j = indexOf(B, g.uses[0]);
          for (Inst* a : g.uses)
            if (indexOf(B, a) < j)
              j = indexOf(B, a);
          t = op2(Op::Add, g.b, sc ? j0 : scaleK(iv, g.m, B, j, loc), B, j, loc);
          if (inb && t != g.b && t->op == Op::Add)
            t->ptr = true;
        }
        for (u32 u = 0; u < g.uses.n; u++) {
          Inst* a = g.uses[u];
          u32 ja = indexOf(a->bb, a);
          Inst* ta = t ? t : op2(Op::Add, g.b, j0, a->bb, ja, a->loc);
          if (!t && a->ptr && ta != g.b && ta->op == Op::Add)
            ta->ptr = true;
          replace(a, addK(ta, g.ks[u], a->bb, ja, a->loc));
        }
        did = true;
      }
      // the exit values from q, or from its step where that is defined
      if (rwQ) {
        Inst* qn = rwQ->args[L.pk == 0 ? 1 : 0];
        for (u32 e = 0; e < 2; e++) {
          Inst* v = e ? x : iv;
          Vec<Inst*> outs;
          for (Inst* u : v->users) {
            bool seen = false;
            for (Inst* o : outs)
              seen |= o == u;
            if (!u->dead && !L.in[u->bb->id] && !seen)
              outs.push(u);
          }
          for (Inst* u : outs)
            for (u32 k = 0; k < u->args.n; k++) {
              if (u->args[k] != v)
                continue;
              Block* E = u->op == Op::Phi ? u->bb->preds[k] : u->bb;
              if (u->op == Op::Phi && E->id < L.in.n && L.in[E->id])
                E = splitEdge(u->bb, k);
              u32 j = u->op == Op::Phi ? E->insts.n - 1 : indexOf(E, u);
              bool nx = dominates(qn->bb, E->id < L.in.n ? E : E->preds[0]);
              Inst* d = op2(Op::Sub, nx ? qn : rwQ, rwBase, E, j, loc);
              if (rwS) {
                Inst* sh = f->emitConstAt(E, j++, rwS, IT_W, loc);
                d = op2(rwSign ? Op::ShrA : Op::ShrL, d, sh, E, j, loc);
              }
              Inst* val = d;
              if (sr) {
                if (e != nx)
                  val = op2(e ? Op::Add : Op::Sub, d, sr, E, j, loc);
              } else {
                val = addK(d, (i64)((e ? (u64)c : 0) - (nx ? (u64)c : 0)), E, j, loc);
              }
              setArg(u, k, val);
            }
        }
      }
      if (!did)
        continue;
      any = true;
      irCleanup(f);
      dominators();
      if (!loopAt(H, L))
        break;
    }
  }
  return any;
}

// Linear function test replacement (Cocke and Kennedy, "An algorithm
// for reduction of operator strength", CACM 1977; LLVM's IndVarSimplify
// linearFunctionTestReplace): a counter i that is only stepped by +-1
// and tested against an invariant n (x < n, or n < x down), entered only
// where i0 < n (n < i0) holds, leaves at x == n; another induction
// variable q stepped by +-2^k in a block before the test then leaves at
// q0 +- ((n - i0) << k), and the test becomes y != that for q's step y.
// Exact for k = 0; for k > 0 an access at q on every iteration keeps
// its values in one object (fewer than 2^(w-k) steps; as LLVM's inbounds)
bool Opt::lftr() {
  if (!hasLoops())
    return false;
  bool any = false;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    heads.push(b);
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  Loop L;
  for (Block* H : heads) {
    if (!loopAt(H, L))
      continue;
    for (Inst* iv : H->insts) {
      if (iv->op != Op::Phi)
        break;
      Inst* x = ivStepReg(L, iv);
      Inst* sr = x && !isC(x->args[1]) ? x->args[1] : nullptr;
      auto posRegStep = [](Inst* s) {
        if (s->op == Op::VLen)
          return true;
        if (s->op == Op::Shl && s->args[0]->op == Op::VLen && isC(s->args[1]) && s->args[1]->imm > 0 && s->args[1]->imm < 16)
          return true;
        return s->op == Op::Mul && s->args[0]->op == Op::VLen && isC(s->args[1]) && s->args[1]->imm > 0 && s->args[1]->imm <= 64;
      };
      if (sr && !posRegStep(sr))
        continue;
      Inst* n = nullptr;
      bool down = false;
      Block* T = nullptr;
      Inst* cmp = x ? exitTest(L, x, n, down, T, true) : nullptr;
      if (!cmp)
        continue;
      bool only = true;
      for (Inst* u : iv->users)
        only &= u == x || u->op == Op::DbgValue;
      for (Inst* u : x->users)
        only &= u == iv || u == cmp || u->op == Op::DbgValue;
      Inst* i0 = iv->args[L.pk];
      if (!only || !wordTest(cmp, i0, n) ||
          (cmp->op != Op::Ne && !guarded(L.P, cmp, down ? n : i0, down ? i0 : n, nullptr, true)))
        continue;
      i64 step = sr ? 0 : x->args[1]->imm;
      u64 astep = step < 0 ? 0 - (u64)step : (u64)step;
      u64 wmask = M.wordBits == 64 ? ~0ull : (1ull << M.wordBits) - 1;
      auto isMult = [&](Inst* y, u64 s) {
        bool p2 = (s & (s - 1)) == 0;
        if (isC(y) && ((u64)y->imm & wmask) % s == 0)
          return true;
        if (p2 && y->op == Op::And && isC(y->args[1]) && ((u64)y->args[1]->imm & (s - 1)) == 0)
          return true;
        if (p2 && y->op == Op::Mul && isC(y->args[1]) && ((u64)y->args[1]->imm & (s - 1)) == 0)
          return true;
        return p2 && y->op == Op::Shl && isC(y->args[1]) && (u64)y->args[1]->imm < M.wordBits &&
               ((1ull << y->args[1]->imm) & (s - 1)) == 0;
      };
      auto diffMult = [&](Inst* a, Inst* b, u64 s) {
        if (s == 1)
          return true;
        bool p2 = (s & (s - 1)) == 0;
        if (isC(a) && isC(b) && (((u64)a->imm - (u64)b->imm) & wmask) % s == 0)
          return true;
        if ((b->op == Op::RemS || b->op == Op::RemU) && b->args[0] == a && isC(b->args[1]) &&
            b->args[1]->imm > 0 && (u64)b->args[1]->imm == s)
          return true;
        if (p2 && b->op == Op::And &&
            ((b->args[0] == a && isC(b->args[1]) && (u64)b->args[1]->imm == s - 1) ||
             (b->args[1] == a && isC(b->args[0]) && (u64)b->args[0]->imm == s - 1)))
          return true;
        if (b->op == Op::Sub && b->args[0] == a && isMult(b->args[1], s))
          return true;
        return isC(b) && !b->imm && isMult(a, s);
      };
      if (!sr && cmp->op != Op::Ne && !diffMult(down ? i0 : n, down ? n : i0, astep))
        continue;
      auto ptrAccess = [&](auto& self, Inst* p) -> bool {
        for (Inst* u : p->users) {
          bool mem = (u->op == Op::Load || u->op == Op::Store || u->op == Op::VLoad || u->op == Op::VStore) && u->args[0] == p;
          if (mem) {
            bool all = true;
            for (Block* l : L.latches)
              all &= dominates(u->bb, l);
            if (all)
              return true;
          } else if (L.in[u->bb->id] && u->op == Op::Add && isC(u->args[1]) && self(self, u)) {
            return true;
          }
        }
        return false;
      };
      Inst *q = nullptr, *y = nullptr;
      bool qUnsigned = false;
      u32 k = 64;
      for (Inst* p : H->insts) {
        if (p->op != Op::Phi)
          break;
        Inst* s = p == iv ? nullptr : (sr ? ivStepReg(L, p) : ivStep(L, p));
        if (!s || !dominates(s->bb, T))
          continue;
        u32 e = 64;
        bool pUnsigned = false;
        if (sr) {
          if (isC(s->args[1]))
            continue;
          Inst* st = s->args[1];
          if (st == sr)
            e = 0;
          else if (st->op == Op::Shl && st->args[0] == sr && isC(st->args[1]) && st->args[1]->imm > 0 && st->args[1]->imm < 63)
            e = (u32)st->args[1]->imm;
          else if (st->op == Op::Mul && st->args[0] == sr && isC(st->args[1]))
            e = log2of(st->args[1]->imm);
          if (e >= 63 || e >= k || (!everyIteration(L, p) && !everyIteration(L, s)))
            continue;
          Inst* p0 = p->args[L.pk];
          bool isPtr = ptrAccess(ptrAccess, p) || ptrAccess(ptrAccess, s) || p0->ptr || p0->op == Op::Slot || p0->op == Op::Global;
          bool nonNeg = (isC(p0) && p0->imm >= 0) ||
                        (cmp->op == Op::LtU && ((p0 == i0 && !e) || (e && p0->op == Op::Shl && p0->args[0] == i0 &&
                                                                     isC(p0->args[1]) && p0->args[1]->imm == (i64)e)));
          if (cmp->op == Op::LtU && !isPtr && !nonNeg)
            continue;
          pUnsigned = cmp->op == Op::LtU || isPtr || nonNeg;
        } else {
          i64 st = s->args[1]->imm;
          u64 a = st < 0 ? 0 - (u64)st : (u64)st;
          if (!a || a % astep)
            continue;
          a /= astep;
          e = 0;
          while (e < 63 && (1ull << e) < a)
            e++;
          Inst *lo = down ? n : i0, *hi = down ? i0 : n;
          bool fits = cmp->op != Op::Ne && isC(lo) && !lo->imm && hi->op == Op::ShrL && isC(hi->args[1]) &&
                      hi->args[1]->imm >= (i64)e && hi->args[1]->imm < M.wordBits;
          if (e >= 63 || (1ull << e) != a || e >= k || (e && !fits && !everyIteration(L, p) && !everyIteration(L, s)))
            continue;
        }
        q = p;
        y = s;
        qUnsigned = pUnsigned;
        k = e;
      }
      if (!q)
        continue;
      Loc loc = cmp->loc;
      Block* P = L.P;
      u32 j = P->insts.n - 1;
      Inst* q0 = q->args[L.pk];
      bool up = sr ? true : (y->args[1]->imm > 0) == !down;
      Inst* end;
      if (up && !down && k && q0->op == Op::Shl && q0->args[0] == i0 && isC(q0->args[1]) && q0->args[1]->imm == (i64)k) {
        end = scaleK(n, (i64)(1ull << k), P, j, loc);
      } else {
        Inst* span;
        if (!sr && !down && k && isC(i0) && !i0->imm && n->op == Op::ShrL && isC(n->args[1]) && n->args[1]->imm == (i64)k &&
            dominates(n->args[0]->bb, P)) {
          Inst* mask = f->emitConstAt(P, j++, -(i64)(1ull << k), IT_W, loc);
          span = op2(Op::And, n->args[0], mask, P, j, loc);
        } else
          span = scaleK(op2(Op::Sub, n, i0, P, j, loc), (i64)(1ull << k), P, j, loc);
        end = op2(up ? Op::Add : Op::Sub, q0, span, P, j, loc);
      }
      Inst* t = T->term();
      u32 jt = T->insts.n - 1;
      Inst* ne = op2(sr ? (qUnsigned ? Op::LtU : cmp->op) : Op::Ne, y, end, T, jt, loc);
      setArg(t, 0, ne);
      any = true;
      break;
    }
  }
  return any;
}

// a copy of v (fixedAddr) before instruction j of b
RIVR_NOINLINE Inst* Opt::fixedCopy(Inst* v, Block* b, u32& j) {
  Inst* c = op2(v->op, nullptr, nullptr, b, j, v->loc);
  c->ty = v->ty;
  c->imm = v->imm;
  c->aux = v->aux;
  return c;
}

// x in iteration t of L as a + t * s, a and s invariant (s null: 0); with
// emit computed before instruction j of G (constants of the loop copied)
[[gnu::noinline]] Inst* Opt::affineOp(Op o, Inst* p, Inst* q, Inst* x, bool emit, Block* G, u32& j) {
  if (!emit)
    return x;
  // constant strides fold, so their sign is known
  i64 r;
  bool k = p && isC(p) &&
           (q ? isC(q) && foldBinary(o, IT_W, p->imm, q->imm, M.wordBits, r)
              : foldUnary(o, IT_W, IT_W, p->imm, 0, false, M.wordBits, r));
  Inst* y = op2(k ? Op::Const : o, k ? nullptr : p, k ? nullptr : q, G, j, x->loc);
  y->imm = k ? r : 0;
  return y;
}

// the loads of X in blocks bs become the value reaching them, its stores
// define it: loaded at the end of pre, stored on every edge leaving bs
RIVR_NOINLINE void Opt::promoteIn(const Vec<Block*>& bs, Block* pre, Inst* X, u32 sz, u8 ty, u8 tc, u8 aux, const Vec<u8>* flush, bool packed) {
  for (u32 k = 0; k < f->blocks.n; k++)
    f->blocks[k]->id = k;
  Vec<u8> in;
  in.resize(f->blocks.n);
  for (Block* b : bs)
    in[b->id] = 1;
  Vec<Block*> exits;
  for (Block* b : bs)
    for (u32 q = 0; q < b->succs.n; q++) {
      Block* s = b->succs[q];
      if (s->id < in.n && in[s->id])
        continue;
      u32 k = 0;
      while (s->preds[k] != b)
        k++;
      exits.push(splitEdge(s, k));
    }
  u32 j = pre->insts.n - 1;
  Inst* A = fixedAddr(X) ? fixedCopy(X, pre, j) : X;
  Op load = isVecTy(ty) ? Op::VLoad : Op::Load, store = isVecTy(ty) ? Op::VStore : Op::Store;
  Inst* v0 = insertAt(pre, j, load, ty, pre->term()->loc);
  v0->size = (u8)(packed ? 2 * sz : sz);
  v0->tc = packed ? (u8)TC_ANY : tc;
  v0->aux = aux;
  addArg(v0, A);
  Inst* vl = isVecTy(ty) ? constBefore(v0, M.vec.width(ty) / sz, IT_W) : nullptr;
  if (vl)
    addArg(v0, vl);
  Repair r(*this, ty);
  r.define(pre, v0);
  auto at = [&](Inst* i) {
    return !i->dead && (i->op == load || i->op == store) && sameAddr(i->args[0], X);
  };
  for (Block* b : bs)
    for (Inst* i : b->insts)
      if (at(i) && i->op == store)
        r.define(b, i->args[1]);
  // The first field of a packed word is its high half on big endian.
  auto head = [&](Inst* before, Inst* v) {
    if (!packed || !M.bigEndian)
      return v;
    Inst* bits = constBefore(before, sz * 8, IT_W);
    u32 j = indexOf(before->bb, before);
    return op2(Op::ShrL, v, bits, before->bb, j, before->loc);
  };
  for (Block* E : exits) {
    Inst* st = insertAt(E, 0, store, IT_VOID, E->term()->loc);
    st->size = (u8)sz;
    st->tc = tc;
    st->aux = aux;
    addArg(st, A);
    addArg(st, head(st, r.atEnd(E)));
    if (vl)
      addArg(st, vl);
  }
  for (Block* b : bs) {
    Inst* cur = nullptr;
    // a phi the repair inserts here shifts the instructions
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (i->dead || i->op == Op::DbgValue)
        continue;
      if (at(i)) {
        if (i->op == store) {
          cur = i->args[1];
          kill(i);
          continue;
        }
        Inst* v = cur ? cur : r.atEntry(b);
        if (vl || i->size * 8u >= M.wordBits || isFloatTy(ty)) {
          r.subst(i, v);
          replace(i, v);
        } else
          toExt(i, head(i, v));
        k = indexOf(b, i);
        continue;
      }
      if (flush && i->id < flush->n && (*flush)[i->id]) {
        Inst* v = cur ? cur : r.atEntry(b);
        u32 p = indexOf(b, i);
        Inst* st = insertAt(b, p, Op::Store, IT_VOID, i->loc);
        st->size = (u8)sz;
        st->tc = tc;
        st->aux = aux;
        addArg(st, A);
        addArg(st, v);
        k = p + 1;
      }
    }
  }
}

// a copy cb of the loop body (header H, entered from outside by its pk-th
// predecessor) entered from P2; the loop's values used after it come from
// either
RIVR_NOINLINE void Opt::cloneLoop(const Vec<Block*>& body, Block* H, u32 pk, Block* P2, Vec<Block*>& cb) {
  Block* after = body[body.n - 1];
  for (u32 q = 0; q < body.n; q++)
    cb.push(after = blockAfter(after));
  for (u32 k = 0; k < f->blocks.n; k++)
    f->blocks[k]->id = k;
  Vec<i32> idx;
  idx.assign(f->blocks.n, -1);
  for (u32 q = 0; q < body.n; q++)
    idx[body[q]->id] = (i32)q;
  auto copyOf = [&](Block* b) { return idx[b->id] >= 0 ? cb[idx[b->id]] : nullptr; };
  Vec<Inst*> map, out;
  for (u32 q = 0; q < body.n; q++)
    for (Inst* x : body[q]->insts)
      if (!x->dead) {
        Inst* y = clone(x, cb[q]);
        map.resize(f->nextId);
        map[x->id] = y;
        bool outside = false;
        for (Inst* u : x->users)
          outside |= u->op != Op::DbgValue && idx[u->bb->id] < 0;
        if (outside)
          out.push(x);
        else
          for (u32 q = x->users.n; q-- > 0;)
            if (x->users[q]->op == Op::DbgValue && idx[x->users[q]->bb->id] < 0)
              clearDbg(x->users[q]);
      }
  auto mapped = [&](Inst* a) { return a->id < map.n && map[a->id] ? map[a->id] : a; };
  for (u32 q = 0; q < body.n; q++) {
    Block *b = body[q], *c = cb[q];
    for (Inst* x : b->insts)
      if (!x->dead) {
        Inst* y = map[x->id];
        for (Inst* a : x->args)
          addArg(y, mapped(a));
        if (hasTgt(y->op))
          for (u32 t = 0; t < countof(y->tgt); t++)
            if (y->tgt[t] && copyOf(y->tgt[t]))
              y->tgt[t] = copyOf(y->tgt[t]);
      }
    for (u32 k = 0; k < b->preds.n; k++)
      c->preds.push(b == H && k == pk ? P2 : copyOf(b->preds[k]));
    for (u32 e = 0; e < b->succs.n; e++) {
      Block* s = b->succs[e];
      c->succs.push(copyOf(s) ? copyOf(s) : s);
      bool seen = false;
      for (u32 d = 0; d < e; d++)
        seen |= b->succs[d] == s;
      if (copyOf(s) || seen)
        continue;
      // an exit: its phis take the copy's values on the copy's edges
      for (u32 k = 0, n = s->preds.n; k < n; k++) {
        if (s->preds[k] != b)
          continue;
        s->preds.push(c);
        for (Inst* x : s->insts)
          if (!x->dead && x->op == Op::Phi)
            addArg(x, mapped(x->args[k]));
      }
    }
  }
  P2->term()->tgt[0] = copyOf(H);
  P2->succs.push(copyOf(H));
  if (out.n) {
    Repair r(*this);
    Vec<u8> skip;
    for (u32 i = 0; i < out.n; i++) {
      Inst* x = out[i];
      r.reset(x->ty);
      if (!i) {
        skip.resize(f->blocks.n);
        for (u32 q = 0; q < body.n; q++)
          skip[body[q]->id] = skip[cb[q]->id] = 1;
      }
      r.dead = x;
      r.define(x->bb, x);
      r.define(map[x->id]->bb, map[x->id]);
      r.rewrite(x, &skip);
    }
  }
}

// L's preheader (of one successor) branches on c to the loop (P1) or to
// a copy cb of its body (P2)
RIVR_NOINLINE void Opt::versionLoop(const Loop& L, const Vec<Block*>& body, Inst* c, Block*& P1, Block*& P2, Vec<Block*>& cb) {
  Block* P = L.P;
  Inst* t = P->term();
  P1 = blockAfter(P);
  P2 = blockAfter(P1);
  for (Block* b : {P1, P2}) {
    clone(t, b);
    b->preds.push(P);
  }
  t->op = Op::CondBr;
  addArg(t, c);
  t->tgt[0] = P1;
  t->tgt[1] = P2;
  P->succs.clear();
  P->succs.push(P1);
  P->succs.push(P2);
  P1->succs.push(L.H);
  L.H->preds[L.pk] = P1;
  cloneLoop(body, L.H, L.pk, P2, cb);
}

// --- loop unswitching ---

// A loop that branches on a condition invariant in it runs in two
// copies, one per outcome, behind a test of it before the loop (Allen and
// Cocke, "A catalogue of optimizing transformations", 1971; Muchnick
// 1997, ch. 18): the outermost such loop of at most 64 operations (-O3
// 128), the copies at most doubling the function (-O2).
bool Opt::unswitchLoops(i32& budget, bool early) {
  if (!hasLoops())
    return false;
  auto mixed = [](Inst* x) {
    return (x->op == Op::And || x->op == Op::Or) && x->ty == IT_W &&
           isCmp(x->args[0]->op) && isCmp(x->args[1]->op);
  };
  u32 limit = M.level >= 3 ? 128 : 64;
  bool any = false;
  Loop L;
  for (bool again = true; again;) {
    again = false;
    dominators();
    for (Block* H : loopHeaders) {
      if (early) {
        Inst* t = H->term();
        if (!t || t->op != Op::CondBr || (t->args[0]->op != Op::LtS && t->args[0]->op != Op::LtU))
          continue;
      }
      if (!loopAt(H, L))
        continue;
      const Vec<Block*>& body = L.blocks;
      Inst *c = nullptr, *cs = nullptr, *part = nullptr;
      bool memory = false;
      i32 ops = 0;
      for (Block* b : body)
        for (Inst* i : b->insts) {
          if (i->dead || i->op == Op::Phi || i->op == Op::DbgValue || isC(i))
            continue;
          ops++;
          memory |= i->op == Op::Load || i->op == Op::Store;
          if (!c && i->op == Op::CondBr && i->tgt[0] != i->tgt[1] && !isC(i->args[0]) &&
              (!early || (L.in[i->tgt[0]->id] && L.in[i->tgt[1]->id])) && liftable(L, i->args[0]))
            c = i->args[0];
          else if (!early && !cs && i->op == Op::Select && i->args[0]->ty == IT_W && !isC(i->args[0]) &&
                   liftable(L, i->args[0]) && (!liftable(L, i->args[1]) || !liftable(L, i->args[2])))
            cs = i->args[0];
          // Unswitch an invariant comparison in a mixed condition. One arm can
          // discard the whole test, the other still tests the varying operand.
          if (!early && !c && !part && i->op == Op::CondBr) {
            Inst* test = i->args[0];
            if (mixed(test))
              for (Inst* a : test->args)
                if (liftable(L, a)) {
                  part = a;
                  break;
                }
          }
        }
      if (!c)
        c = cs ? cs : part;
      if (!c || ops > (i32)limit || (early && !memory))
        continue;
      // Both passes spend the same function-wide growth budget.
      if (budget < 0) {
        budget = 0;
        for (Block* b : f->blocks)
          for (Inst* i : b->insts)
            budget += !i->dead && i->op != Op::Phi && i->op != Op::DbgValue && !isC(i);
      }
      if (ops > budget)
        continue;
      budget -= ops;
      if (L.P->succs.n != 1) {
        L.P = splitEdge(H, L.pk);
        L.in.resize(f->blocks.n + 1);
      }
      if (L.in[c->bb->id])
        c = hoistExpr(L, c, L.P);
      Block *P1, *P2;
      Vec<Block*> cb;
      versionLoop(L, body, c, P1, P2, cb);
      // the copies' tests of c decided
      for (u32 side = 0; side < 2; side++)
        for (Block* b : side ? cb : body)
          for (u32 j = 0; j < b->insts.n; j++) {
            Inst* i = b->insts[j];
            if (i->dead || (i->op != Op::CondBr && i->op != Op::Select))
              continue;
            Inst* test = i->args[0];
            if (test != c) {
              if (!mixed(test) || (test->args[0] != c && test->args[1] != c))
                continue;
              bool useOther = test->op == Op::And ? side == 0 : side == 1;
              if (useOther) {
                setArg(i, 0, test->args[test->args[0] == c ? 1 : 0]);
                continue;
              }
            }
            setArg(i, 0, constBefore(i, side ? 0 : 1, IT_W));
            j++;
          }
      any = again = changed = true;
      break;
    }
  }
  return any;
}

// a loop's counted exit test as its only exit (see exitTest), entered
// where i0 < n (n < i0 down): n - i0 iterations
RIVR_NOINLINE bool Opt::countedTest(const Loop& L, Inst*& i0, Inst*& n, bool& down) {
  u32 exits = 0;
  for (Block* b : L.blocks)
    for (Block* s : b->succs)
      exits += !L.in[s->id];
  Inst *iv = nullptr, *tst = nullptr;
  Block* T = nullptr;
  for (Inst* p : L.H->insts) {
    if (p->op != Op::Phi || tst)
      break;
    Inst* x = ivStep(L, p);
    tst = x ? exitTest(L, x, n, down, T) : nullptr;
    iv = p;
  }
  i0 = tst ? iv->args[L.pk] : nullptr;
  Block* to = L.P->succs.n > 1 ? L.H : nullptr;
  return tst && exits == 1 && wordTest(tst, i0, n) && guarded(L.P, tst, down ? n : i0, down ? i0 : n, to);
}

RIVR_NOINLINE void Opt::nest(Loop& L, Inst* i0, Inst* n, bool down, Vec<Level>& ls) {
  Level& z = ls.add();
  loopAt(L.H, z.L);
  z.i0 = i0;
  z.n = n;
  z.g = nullptr;
  z.down = down;
  for (i32 d = idom[L.H->id]; d >= 0; d = d && idom[d] != d ? idom[d] : -1) {
    Level& o = ls.add();
    Block* p = ls[ls.n - 2].L.P;
    if (!loopAt(f->blocks[(u32)d], o.L) || !o.L.in[L.H->id]) {
      ls.pop();
      continue;
    }
    Block* l = o.L.latches.n == 1 ? o.L.latches[0] : nullptr;
    Inst* t = p->preds.n == 1 ? p->preds[0]->term() : nullptr;
    bool each = l && dominates(p, l);
    o.g = l && !each && t && t->op == Op::CondBr && dominates(p->preds[0], l) ? t->args[0] : nullptr;
    o.down = false;
    if (!(each || o.g) || !countedTest(o.L, o.i0, o.n, o.down)) {
      ls.pop();
      return;
    }
  }
}

// x as a + the sum of s[l] times the iteration of ls[l] (or *single) for l < m,
// a and s[l] invariant in the outermost loop; with emit computed before j of G
RIVR_NOINLINE bool Opt::affineOf(const Loop* single, const Vec<Level>* ls, u32 m, Inst* x, Inst*& a, Vec<Inst*>& s, bool emit, Block* G, u32& j, u32 depth) {
  const Loop& top = single ? *single : (*ls)[m - 1].L;
  auto inv = [&](Inst* v) { return emit && (single ? top.in[v->bb->id] : fixedAddr(v)) ? fixedCopy(v, G, j) : v; };
  s.assign(m, nullptr);
  if (x->ty != IT_W)
    return false;
  if (invariant(top, x)) {
    a = inv(x);
    return true;
  }
  if (!single && depth > 8)
    return false;
  if (x->op == Op::Phi) {
    for (u32 l = 0; l < m; l++) {
      const Loop& L = single ? *single : (*ls)[l].L;
      if (x->bb != L.H)
        continue;
      Inst* nx = L.H->preds.n == 2 ? x->args[!L.pk] : nullptr;
      if (!nx || nx->op != Op::Add || nx->args[0] != x || !invariant(top, nx->args[1]))
        return false;
      if (single)
        a = x->args[L.pk];
      else if (!affineOf(nullptr, ls, m, x->args[L.pk], a, s, emit, G, j, depth + 1) || s[l])
        return false;
      s[l] = inv(nx->args[1]);
      return true;
    }
    return false;
  }
  if (depth > 8 || x->args.n != 2)
    return false;
  Inst *e = x->args[0], *b = x->args[1], *a2;
  if (x->op == Op::Mul && invariant(top, e)) {
    e = b;
    b = x->args[0];
  }
  if ((x->op == Op::Mul && !invariant(top, b)) || (x->op == Op::Shl && (!isC(b) || (u64)b->imm >= M.wordBits)) ||
      !affineOf(single, ls, m, e, a, s, emit, G, j, depth + 1))
    return false;
  switch (x->op) {
  case Op::Add:
  case Op::Sub: {
    Vec<Inst*> s2;
    if (!affineOf(single, ls, m, b, a2, s2, emit, G, j, depth + 1))
      return false;
    a = affineOp(x->op, a, a2, x, emit, G, j);
    for (u32 l = 0; l < m; l++)
      if (s2[l])
        s[l] = s[l]               ? affineOp(x->op, s[l], s2[l], x, emit, G, j)
               : x->op == Op::Add ? s2[l]
                                  : affineOp(Op::Neg, s2[l], nullptr, x, emit, G, j);
    return true;
  }
  case Op::Shl:
  case Op::Mul:
    b = inv(b);
    a = affineOp(x->op, a, b, x, emit, G, j);
    for (u32 l = 0; l < m; l++)
      s[l] = s[l] ? affineOp(x->op, s[l], b, x, emit, G, j) : nullptr;
    return true;
  default: return false;
  }
}

// over the iterations of ls[0 .. m) the bytes of no promoted X overlap
// those of an access that may alias it: the check (bad where some may),
// with emit computed before instruction j of G; false if not affine
RIVR_NOINLINE bool Opt::nestCheck(const Vec<Level>& ls, u32 m, const Vec<Promo>& ps, const Vec<Inst*>& chk, bool emit, Block* G, u32& j, Inst*& bad) {
  const Loop& top = ls[m - 1].L;
  Loc loc = emit ? G->term()->loc : Loc();
  auto K = [&](i64 v) {
    Inst* c = op2(Op::Const, nullptr, nullptr, G, j, loc);
    c->imm = canonW(v, M.wordBits);
    return c;
  };
  auto sub = [&](Inst* x, Inst* y) { return op2(Op::Sub, x, y, G, j, loc); };
  auto add = [&](Inst* x, Inst* y) { return op2(Op::Add, x, y, G, j, loc); };
  auto fixed = [](const Vec<Inst*>& s) {
    for (Inst* x : s)
      if (x)
        return false;
    return true;
  };
  Vec<Inst*> tm1, s;
  for (u32 l = 0; l < m; l++) {
    Inst *i0, *n;
    if ((ls[l].g && !invariant(top, ls[l].g)) || !nestAffine(ls, m, ls[l].i0, i0, s, emit, G, j) || !fixed(s) ||
        !nestAffine(ls, m, ls[l].n, n, s, emit, G, j) || !fixed(s))
      return false;
    if (emit)
      tm1.push(sub(ls[l].down ? sub(i0, n) : sub(n, i0), K(1)));
  }
  u64 wm = M.wordBits == 64 ? ~0ull : (1ull << M.wordBits) - 1;
  bad = nullptr;
  auto addBad = [&](Inst* c) { bad = bad ? op2(Op::Or, bad, c, G, j, loc) : c; };
  // the bytes [lo, lo + len) at x (size sz) over the iterations: each
  // step's distance d to the last iteration's, k its sign as a mask:
  // lo = a + the sum of d & k, len = the sum of |d| + sz
  auto range = [&](Inst* x, u32 sz, Inst*& lo, Inst*& len) {
    if (!nestAffine(ls, m, x, lo, s, emit, G, j))
      return false;
    if (!emit)
      return true;
    len = K(sz);
    for (u32 l = 0; l < m; l++)
      if (s[l]) {
        Inst* ad;
        if (isC(s[l])) {
          bool neg = s[l]->imm < 0;
          u64 uas = (neg ? 0 - (u64)s[l]->imm : (u64)s[l]->imm) & wm;
          ad = uas == 1 ? tm1[l] : op2(Op::Mul, tm1[l], K((i64)uas), G, j, loc);
          if (uas > 1)
            addBad(op2(Op::LtU, K((i64)(wm / uas)), tm1[l], G, j, loc));
          if (neg)
            lo = sub(lo, ad);
        } else {
          Inst* ks = op2(Op::ShrA, s[l], K(M.wordBits - 1), G, j, loc);
          Inst* as = sub(op2(Op::Xor, s[l], ks, G, j, loc), ks);
          ad = op2(Op::Mul, tm1[l], as, G, j, loc);
          addBad(op2(Op::Ne, op2(Op::MulHU, tm1[l], as, G, j, loc), K(0), G, j, loc));
          lo = sub(lo, op2(Op::And, ad, ks, G, j, loc));
        }
        Inst* nlen = add(len, ad);
        addBad(op2(Op::LtU, nlen, len, G, j, loc));
        len = nlen;
      }
    return true;
  };
  for (const Promo& p : ps) {
    Inst *lx, *nx, *la, *na, *nx1 = nullptr;
    if (!p.cn)
      continue;
    if (!range(p.X, p.sz, lx, nx))
      return false;
    if (emit)
      nx1 = isC(nx) ? K(nx->imm - 1) : sub(nx, K(1));
    // X's bytes and the access's overlap: lx - la + nx - 1 <u na + nx - 1
    for (u32 k = p.c0; k < p.c0 + p.cn; k++) {
      if (!range(chk[k]->args[0], chk[k]->size, la, na))
        return false;
      if (!emit)
        continue;
      Inst* sum = add(na, nx1);
      addBad(op2(Op::LtU, sum, na, G, j, loc));
      addBad(op2(Op::LtU, add(sub(lx, la), nx1), sum, G, j, loc));
    }
  }
  return true;
}

RIVR_NOINLINE bool Opt::promoteLoop(Loop& L) {
  Block* H = L.H;
  const Vec<Block*>& body = L.blocks;
  Vec<Inst*> acc;
  bool vectors = false;
  u32 ops = 0;
  for (Block* b : body) {
    for (Block* p : b->preds)
      if (b != H && L.in[p->id] && order[p->id] >= 0 && dominates(b, p))
        return false;
    for (Inst* i : b->insts) {
      if (i->dead || i->op == Op::DbgValue)
        continue;
      ops += i->op != Op::Phi && !isC(i);
      if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->op == Op::SlotEnd || i->vol)
        return false;
      bool vec = i->op == Op::VLoad || i->op == Op::VStore;
      vectors |= vec;
      if (vec || i->op == Op::Load || i->op == Op::Store)
        acc.push(i);
    }
  }
  if (ops > (M.level >= 3 ? 128u : 64u))
    return false;
  // the counted exit test as the only exit: checks over T iterations
  Inst *i0 = nullptr, *n = nullptr;
  bool down = false, counted = countedTest(L, i0, n, down);
  Vec<Promo> ps;
  Vec<Inst*> chk;
  for (Inst* s : acc) {
    Inst* X = s->args[0];
    bool seen = false, sure = false;
    for (Promo& p : ps)
      seen |= sameAddr(p.X, X);
    if (s->op != (vectors ? Op::VStore : Op::Store) || !invariant(L, X) || seen)
      continue;
    Promo p{X, s->size, s->args[1]->ty, chk.n, 0, s->tc, (u8)s->aux};
    // A full private slot can carry a vector across either arm of an unswitched loop.
    // Writing its original value on paths without a store is unobservable.
    if (vectors) {
      u32 bytes = M.vec.width(p.ty);
      if (!bytes || X->op != Op::Slot || !privateObject(X) || f->slots[X->imm].size != bytes || p.sz != laneBytes(p.ty))
        continue;
      bool ok = true, reads = false;
      for (Inst* i : acc) {
        if (!sameAddr(i->args[0], X)) {
          ok &= !mayAlias(X, 0, i->args[0], 0);
          continue;
        }
        reads |= i->op == Op::VLoad;
        ok &= (i->op == Op::VLoad ? i->ty == p.ty : i->op == Op::VStore && i->args[1]->ty == p.ty) &&
              !i->imm && !i->aux && i->size == p.sz && isK(i->args.back(), bytes / p.sz);
      }
      p.tc = TC_ANY;
      if (ok && reads)
        ps.push(p);
      continue;
    }
    for (Inst* i : acc)
      if (sameAddr(i->args[0], X)) {
        if (i->tc != p.tc)
          p.tc = TC_ANY;
        p.aux |= (u8)i->aux;
      }
    bool ok = isFloatTy(p.ty) ? floatBits(p.ty) == p.sz * 8 : p.ty == IT_W && p.sz * 8 <= M.wordBits;
    for (Inst* i : acc) {
      Inst* a = i->args[0];
      if (!sameAddr(a, X)) {
        if (mayAlias(X, p.sz, a, i->size, nullptr, p.tc, i->tc))
          chk.push(i);
        continue;
      }
      Inst* v = i->op == Op::Store ? i->args[1] : i;
      ok &= i->size == p.sz && v->ty == p.ty && v != X;
      bool all = i->op == Op::Store;
      for (Block* b : body)
        for (Block* x : b->succs)
          all &= L.in[x->id] || dominates(i->bb, b);
      sure |= all;
    }
    // affine accesses of every iteration, at most 8 checks (LLVM's
    // runtime-memory-check-threshold)
    u32 j = 0;
    Vec<Inst*> st;
    for (u32 k = p.c0; k < chk.n; k++) {
      Inst *i = chk[k], *a;
      ok &= counted && dominates(i->bb, L.latches[0]) && affineOf(&L, nullptr, 1, i->args[0], a, st, false, nullptr, j);
    }
    p.cn = chk.n - p.c0;
    if (ok && sure && chk.n <= 8)
      ps.push(p);
    else
      while (chk.n > p.c0)
        chk.pop();
  }
  if (!ps.n)
    return false;
  // the outermost loop around L (ls[m - 1]) over whose iterations the checks hold
  Vec<Level> ls;
  u32 m = 1, j = 0;
  Inst* bad = nullptr;
  if (chk.n) {
    nest(L, i0, n, down, ls);
    if (!nestCheck(ls, 1, ps, chk, false, nullptr, j, bad))
      return false;
    for (u32 k = 2; k <= ls.n; k++)
      if (nestCheck(ls, k, ps, chk, false, nullptr, j, bad))
        m = k;
  }
  if (L.P->succs.n != 1)
    L.P = splitEdge(H, L.pk);
  if (!chk.n) {
    for (Promo& p : ps)
      promoteIn(body, L.P, p.X, p.sz, p.ty, p.tc, p.aux);
    return true;
  }
  // the checks before that loop (or P), then P enters the loop (P1) or
  // the copy that promotes (P2)
  Block* G = m > 1 ? ls[m - 1].L.P : L.P;
  if (G->succs.n != 1)
    G = splitEdge(ls[m - 1].L.H, ls[m - 1].L.pk);
  j = G->insts.n - 1;
  nestCheck(ls, m, ps, chk, true, G, j, bad);
  Block *P1, *P2;
  Vec<Block*> cb;
  versionLoop(L, body, bad, P1, P2, cb);
  for (Promo& p : ps) {
    if (!p.cn)
      promoteIn(body, P1, p.X, p.sz, p.ty, p.tc, p.aux);
    promoteIn(cb, P2, p.X, p.sz, p.ty, p.tc, p.aux);
  }
  return true;
}

bool Opt::promoteLoops() {
  if (!hasLoops())
    return false;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    if (b->preds.n >= 2)
      heads.push(b);
  if (!heads.n)
    return false;
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  bool any = false, fresh = true, escFresh = false;
  Loop L;
  for (Block* H : heads) {
    if (!fresh)
      dominators();
    fresh = true;
    if (order[H->id] < 0 || !loopAt(H, L))
      continue;
    if (!escFresh) {
      slotEscapeAnalysis();
      escFresh = true;
    }
    if (!promoteLoop(L))
      continue;
    any = changed = true;
    fresh = false;
  }
  return any;
}

// Loop store sinking: for an invariant writable global or slot address X
// stored in one size and value type in an innermost single-entry loop,
// keep X's stored value in SSA and flush right before aliasing barriers in
// the loop and on exit edges; sound when every may-write barrier is killed
// by an exact store in the same block, profitable when flushes < stores.
bool Opt::sinkLoopStores() {
  if (!hasLoops())
    return false;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    if (b->preds.n >= 2)
      heads.push(b);
  if (!heads.n)
    return false;
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  bool any = false, fresh = true, escFresh = false;
  Loop L;
  for (u32 hi = 0; hi < heads.n; hi++) {
    Block* H = heads[hi];
    if (!fresh) {
      dominators();
      fresh = true;
      escFresh = false;
    }
    if (order[H->id] < 0 || !loopAt(H, L))
      continue;
    if (!escFresh) {
      slotEscapeAnalysis();
      escFresh = true;
    }
    const Vec<Block*>& body = L.blocks;
    bool inner = true;
    for (Block* b : body)
      if (b != H)
        for (Block* p : b->preds)
          if (!L.in[p->id] || (order[p->id] >= 0 && dominates(b, p)))
            inner = false;
    if (!inner)
      continue;
    Vec<Inst*> cands;
    for (Block* b : body)
      for (Inst* s : b->insts) {
        if (s->dead || s->op != Op::Store || s->vol || !invariant(L, s->args[0]))
          continue;
        Inst* X = s->args[0];
        bool seen = false;
        for (Inst* c : cands)
          seen |= sameAddr(c->args[0], X);
        if (seen)
          continue;
        i64 off = 0;
        Inst* base = addrBase(X, off);
        bool writable = false;
        if (base->op == Op::Global) {
          const Global& gl = M.globals[(u32)base->imm];
          writable = (gl.sect == Global::DATA || gl.sect == Global::BSS) && off >= 0 && (u64)off + s->size <= gl.size;
        } else if (base->op == Op::Slot) {
          writable = off >= 0 && (u64)off + s->size <= f->slots[(u32)base->imm].size;
        }
        u8 ty = s->args[1]->ty;
        if (writable && (isFloatTy(ty) ? floatBits(ty) == s->size * 8 : ty == IT_W && s->size * 8 <= M.wordBits))
          cands.push(s);
      }
    for (Inst* s : cands) {
      Inst* X = s->args[0];
      u32 sz = s->size;
      u8 ty = s->args[1]->ty, tc = s->tc, aux = (u8)s->aux;
      i64 off = 0;
      Inst* base = addrBase(X, off);
      for (Block* b : body)
        for (Inst* i : b->insts)
          if (!i->dead && (i->op == Op::Load || i->op == Op::Store) && sameAddr(i->args[0], X)) {
            if (i->tc != tc)
              tc = TC_ANY;
            aux |= (u8)i->aux;
          }
      Vec<Inst*> flushes, wide;
      u32 nStores = 0;
      bool ok = true;
      for (Block* b : body) {
        bool dirty = true, needKill = false;
        u32 nLoads = 0, firstWide = wide.n;
        for (Inst* i : b->insts) {
          if (i->dead || i->op == Op::DbgValue)
            continue;
          if (base->op == Op::Slot && i->op == Op::SlotEnd && i->imm == base->imm) {
            ok = false;
            break;
          }
          bool exact = (i->op == Op::Load || i->op == Op::Store) && sameAddr(i->args[0], X);
          if (exact) {
            Inst* v = i->op == Op::Store ? i->args[1] : i;
            if (i->vol || v->ty != ty || (i->op == Op::Store && v == X))
              ok = false;
            if (i->op == Op::Load && ty == IT_W && i->size == 2 * sz && i->size * 8u == M.wordBits &&
                base->op == Op::Slot && (u64)off + i->size <= f->slots[base->imm].size)
              wide.push(i);
            else if (i->size != sz)
              ok = false;
            else
              nLoads += i->op == Op::Load;
            if (i->op == Op::Store) {
              nStores++;
              dirty = true;
              needKill = false;
            } else if (needKill) {
              ok = false;
            }
            continue;
          }
          bool mr = false, mw = false;
          if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->vol) {
            if (!(base->op == Op::Slot && slotPrivateAt((u32)base->imm, b)))
              mr = mw = true;
          } else if (i->op == Op::Load || i->op == Op::VLoad) {
            mr = mayAlias(X, sz, i->args[0], irAccessBytes(i), b, tc, i->tc);
          } else if (i->op == Op::Store || i->op == Op::VStore) {
            mw = mayAlias(i->args[0], irAccessBytes(i), X, sz, b, i->tc, tc);
          }
          if (mr || mw) {
            if (needKill)
              ok = false;
            if (dirty) {
              flushes.push(i);
              dirty = false;
            }
            if (mw)
              needKill = true;
          } else if (needKill && (i->op == Op::DivS || i->op == Op::DivU || i->op == Op::RemS || i->op == Op::RemU)) {
            ok = false;
          }
        }
        // Pay for rebuilding a word only where a narrow load also goes away.
        if (needKill || !ok || wide.n - firstWide > nLoads) {
          ok = false;
          break;
        }
      }
      if (!ok || flushes.n >= nStores)
        continue;
      // A word copied one field forward shifts its first half into the
      // second. Keep both in one register if nothing else writes there.
      auto shiftsWord = [&](Inst* l) {
        if (l->bb != s->bb || indexOf(s->bb, l) >= indexOf(s->bb, s))
          return false;
        bool found = false;
        for (Block* b : body)
          for (Inst* i : b->insts) {
            if (i->dead || i == s)
              continue;
            if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->vol)
              return false;
            if (i->op != Op::Store && i->op != Op::VStore)
              continue;
            i64 dst = 0;
            if (i->op == Op::Store && i->args[1] == l && i->bb == l->bb && i->size == l->size &&
                sameAddr(addrBase(i->args[0], dst), base) && dst == off + sz)
              found = true;
            else if (mayAlias(i->args[0], irAccessBytes(i), X, l->size, b))
              return false;
          }
        return found;
      };
      bool packed = wide.n == 1 && nStores == 1 && !flushes.n && shiftsWord(wide[0]);
      if (packed) {
        Inst* l = wide[0];
        Inst *bits = constBefore(s, sz * 8, IT_W), *next = s->args[1];
        u32 j = indexOf(s->bb, s);
        Inst* lo;
        if (M.bigEndian)
          lo = op2(Op::ShrL, l, bits, s->bb, j, s->loc);
        else {
          lo = op2(Op::ZExt, next, nullptr, s->bb, j, s->loc);
          lo->imm = sz * 8;
        }
        Inst* hi = op2(Op::Shl, M.bigEndian ? next : l, bits, s->bb, j, s->loc);
        setArg(s, 1, op2(Op::Or, hi, lo, s->bb, j, s->loc));
        wide.clear();
      }
      // Split a word read that also covers the next field. Promotion
      // supplies the first half, leaving only the other half in memory.
      for (Inst* l : wide) {
        Block* b = l->bb;
        Inst *delta = constBefore(l, sz, IT_W), *bits = constBefore(l, sz * 8, IT_W);
        u32 j = indexOf(b, l);
        Inst* addr = op2(Op::Add, l->args[0], delta, b, j, l->loc);
        Inst* a = op2(Op::Load, l->args[0], nullptr, b, j, l->loc);
        Inst* z = op2(Op::Load, addr, nullptr, b, j, l->loc);
        a->size = z->size = sz;
        a->aux = z->aux = l->aux;
        if (M.bigEndian)
          std::swap(a, z);
        Inst* hi = op2(Op::Shl, z, bits, b, j, l->loc);
        replace(l, op2(Op::Or, a, hi, b, j, l->loc));
      }
      Vec<u8> isFlush;
      isFlush.resize(f->nextId);
      for (Inst* fl : flushes)
        isFlush[fl->id] = 1;
      if (L.P->succs.n != 1)
        L.P = splitEdge(H, L.pk);
      promoteIn(body, L.P, X, sz, ty, tc, aux, &isFlush, packed);
      any = changed = true;
      fresh = false;
      hi--;
      break;
    }
  }
  return any;
}

// the value type of a word (or narrow integer load) or full-width float access, else IT_VOID
u8 Opt::accessTy(Inst* i) {
  u8 ty = i->op == Op::Load ? i->ty : i->args[1]->ty;
  bool ok = isFloatTy(ty) ? floatBits(ty) == i->size * 8u
                          : ty == IT_W && i->size && (i->op == Op::Load ? i->size * 8u <= M.wordBits : i->size * 8u == M.wordBits);
  return ok ? ty : (u8)IT_VOID;
}

// Predictive commoning beyond affine addresses (Callahan, Carr and Kennedy,
// PLDI 1990). In a read-only loop, find the header expressions that already
// compute next iteration's value, including operations on a loaded word.
RIVR_NOINLINE bool Opt::carryLoads(Loop& L, const Vec<Inst*>& ivs, u32 budget) {
  Block* H = L.H;
  u32 loads = 0, work = 0;
  for (Inst* i : H->insts)
    if (!i->dead && i->op != Op::DbgValue) {
      work += 4;
      loads += i->op == Op::Load && i->ty == IT_W;
    }
  if (loads < 2 || !ivs.n || (L.P->succs.n != 1 && L.P->term()->op != Op::CondBr))
    return false;

  Vec<Inst*>&next = scrInsts, &seed = scrInsts2;
  next.resize(f->nextId);
  seed.resize(f->nextId);
  for (Inst* i : H->insts)
    next[i->id] = seed[i->id] = nullptr;
  for (Inst* iv : ivs)
    next[iv->id] = ivStep(L, iv);

  // Translate operands in definition order. Look up a match among users
  // of a translated operand, bounding the work for high fanout values.
  Inst key;
  for (Inst* i : H->insts) {
    if (i->dead || i->op == Op::DbgValue)
      continue;
    if ((ordered(i) && i->op != Op::Load) || effect(i))
      break;
    if (i->ty != IT_W || !i->args.n || i->args.n > 2 || (i->op != Op::Load && !numberable(i)))
      continue;
    key.args.clear();
    Inst* pivot = nullptr;
    for (Inst* a : i->args) {
      if (a->bb == H && !leaf(a)) {
        a = next[a->id];
        if (!a)
          break;
        pivot = a;
      }
      key.args.push(a);
    }
    if (!pivot || key.args.n != i->args.n)
      continue;
    key.op = i->op;
    key.ty = i->ty;
    key.imm = i->imm;
    key.aux = i->aux;
    key.size = i->size;
    key.sign = i->sign;
    for (Inst* u : pivot->users) {
      if (u->dead || u->op == Op::DbgValue)
        continue;
      if (!work--)
        return false;
      if (u->bb == H && u != i && i->ptr == u->ptr && i->tc == u->tc && sameOp(&key, u)) {
        next[i->id] = u;
        break;
      }
    }
  }

  Vec<Inst*> roots;
  for (Inst* i : H->insts) {
    if (i->dead || i->op != Op::Load || !next[i->id])
      continue;
    // Carry the last single-use transformation, saving its inputs too.
    Inst* x = i;
    while (Inst* u = irSoleUser(x)) {
      if (u->bb != H || u->op == Op::Phi || !next[u->id])
        break;
      x = u;
    }
    if (!seed[x->id]) {
      roots.push(x);
      seed[x->id] = x;
    }
    if (roots.n == budget)
      break;
  }
  if (!roots.n)
    return false;

  // Seed only on the entry edge. Copy each required instruction once.
  for (u32 j = H->insts.n; j--;) {
    Inst* i = H->insts[j];
    if (seed[i->id] && i->op != Op::Phi)
      for (Inst* a : i->args)
        if (a->bb == H)
          seed[a->id] = a;
  }
  Block* P = L.P->succs.n == 1 ? L.P : splitEdge(H, L.pk);
  Inst* t = P->term();
  P->insts.pop();
  for (Inst* i : H->insts)
    if (seed[i->id]) {
      if (i->op == Op::Phi) {
        seed[i->id] = i->args[L.pk];
        continue;
      }
      Inst* c = seed[i->id] = clone(i, P);
      for (Inst* a : i->args)
        addArg(c, a->bb == H ? seed[a->id] : a);
    }
  P->insts.push(t);
  for (Inst* x : roots) {
    Inst* p = insertAt(H, 0, Op::Phi, IT_W, x->loc);
    for (u32 k = 0; k < H->preds.n; k++)
      addArg(p, k == L.pk ? seed[x->id] : next[x->id]);
    seed[x->id] = p;
  }
  for (Inst* x : roots)
    replace(x, seed[x->id]);
  return true;
}

RIVR_NOINLINE bool Opt::replaceRefs(Loop& L, const u32* budget) {
  Block* H = L.H;
  if (L.latches.n != 1 || H->preds.n != 2)
    return false;
  Vec<Block*> exits;
  Vec<Inst*> st, ivs, repl, phis;
  Vec<u8> inner;
  inner.resize(f->blocks.n);
  bool hasInner = false;
  for (Block* b : L.blocks) {
    for (Block* p : b->preds)
      if (b != H && L.in[p->id] && order[p->id] >= 0 && dominates(b, p)) {
        hasInner = true;
        Vec<u8> sub;
        irLoopBody(f, b, p, sub);
        for (u32 id = 0; id < sub.n; id++)
          if (sub[id])
            inner[id] = 1;
      }
    for (Block* s : b->succs)
      if (!L.in[s->id]) {
        exits.push(b);
        break;
      }
    for (Inst* i : b->insts) {
      if (i->dead)
        continue;
      if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->op == Op::VStore || i->op == Op::SlotEnd || i->vol)
        return false;
      if (i->op == Op::Store)
        st.push(i);
    }
  }
  for (Inst* iv : H->insts)
    if (iv->op == Op::Phi && ivStep(L, iv))
      ivs.push(iv);
  // the accesses of every iteration, iteration 0 included
  auto every = [&](Block* b) {
    bool all = dominates(b, L.latches[0]);
    for (Block* x : exits)
      all &= dominates(b, x);
    return all;
  };
  Block* P = L.P;
  Loc loc = H->insts[0]->loc;
  Vec<Ref> refs, ch;
  Vec<u32> gen, gs;
  Vec<i64> dist;
  u32 used[2] = {};
  bool any = false;
  for (Inst* iv : ivs) {
    i64 c = ivStep(L, iv)->args[1]->imm;
    refs.clear();
    for (Block* b : L.blocks) {
      if (inner[b->id] || !every(b))
        continue;
      for (u32 q = 0; q < b->insts.n; q++) {
        Inst* i = b->insts[q];
        Affine af;
        if (!i->dead && (i->op == Op::Load || i->op == Op::Store) && accessTy(i) != IT_VOID &&
            decomposeAffine(i->args[0], iv, L.in, af) && af.scale)
          refs.push(Ref{i, af.base, af.scale, af.offset, order[b->id], q});
      }
    }
    for (u32 a = 0; a < refs.n; a++) {
      Ref r = refs[a];
      i64 mc;
      if (!r.i || __builtin_mul_overflow(r.m, c, &mc) || mc == 0 || mc == INT64_MIN || (mc < 0 ? -mc : mc) < r.i->size)
        continue;
      // a chain: the accesses of the same bytes in some iteration
      ch.clear();
      Inst* tl = nullptr;
      u8 ty = accessTy(r.i);
      bool ok = true;
      for (u32 q = a; q < refs.n; q++) {
        Ref& o = refs[q];
        i64 dk;
        if (!o.i || !sameBase(o.B, r.B) || o.m != r.m || __builtin_sub_overflow(o.k, r.k, &dk) || (dk == INT64_MIN && mc == -1) || dk % mc)
          continue;
        ok &= o.i->size == r.i->size && accessTy(o.i) == ty;
        if (o.i->op == Op::Load) {
          tl = tl ? tl : o.i;
          ok &= o.i->sign == tl->sign && o.i->aux == tl->aux && o.i->imm == tl->imm;
        }
        ch.push(o);
        o.i = nullptr;
      }
      if (!ok || !tl || ch.n < 2)
        continue;
      // no other store writes the chain's object, or with its stride its bytes
      for (Inst* s : st) {
        bool in = false;
        for (Ref& o : ch)
          in |= o.i == s;
        if (in)
          continue;
        Affine sa;
        i64 dk;
        if (decomposeAffine(s->args[0], iv, L.in, sa) && sameBase(sa.base, r.B) && sa.scale == r.m &&
            !__builtin_sub_overflow(sa.offset, r.k, &dk)) {
          ok &= modDisjoint(dk, (u64)(mc < 0 ? -mc : mc), s->size, r.i->size);
          continue;
        }
        for (Ref& o : ch)
          ok &= !mayAlias(s->args[0], 0, o.i->args[0], 0, nullptr, s->tc, o.i->tc);
      }
      if (!ok)
        continue;
      // each load's latest earlier access of its bytes: d iterations before
      gen.clear();
      dist.clear();
      for (Ref& l : ch) {
        u32 g = ~0u;
        i64 bd = 0;
        for (u32 q = 0; q < ch.n; q++) {
          Ref& o = ch[q];
          i64 dk;
          if (o.i == l.i || __builtin_sub_overflow(o.k, l.k, &dk) || (dk == INT64_MIN && mc == -1))
            continue;
          i64 d = dk / mc;
          if (d < 0 || (d == 0 && !o.before(l)))
            continue;
          if (g == ~0u || d < bd || (d == bd && ch[g].before(o))) {
            g = q;
            bd = d;
          }
        }
        gen.push(l.i->op == Op::Load && bd > 0 ? g : ~0u);
        dist.push(bd);
      }
      // generators by loads saved per carried value, stores first (Carr
      // and Kennedy's greedy choice under register pressure)
      gs.clear();
      for (u32 g = 0; g < ch.n; g++) {
        i64 dm = 0, n = 0;
        for (u32 q = 0; q < ch.n; q++)
          if (gen[q] == g) {
            dm = std::max(dm, dist[q]);
            n++;
          }
        i64 maxDm = hasInner ? std::min((i64)budget[isFloatTy(ty)], (i64)1) : (i64)budget[isFloatTy(ty)];
        if (!dm || dm > maxDm)
          continue;
        // every preloaded distance 1..dm must be accessed on iteration 0, or
        // lie strictly within one 4 KiB page of the iteration-0 endpoints
        bool contig = true;
        for (i64 d = 1; d <= dm && contig; d++) {
          bool hit = false;
          for (u32 q = 0; q < ch.n && !hit; q++)
            hit = gen[q] == g && dist[q] == d;
          contig = hit;
        }
        u64 amc = mc < 0 ? 0 - (u64)mc : (u64)mc;
        if (!contig && ((amc && (u64)dm > 4095 / amc) || (!tl->aux && amc % tl->size)))
          continue;
        auto better = [&](u32 o) {
          i64 dn = 0, nn = 0;
          for (u32 q = 0; q < ch.n; q++)
            if (gen[q] == o) {
              dn = std::max(dn, dist[q]);
              nn++;
            }
          return n * dn > nn * dm || (n * dn == nn * dm && ch[g].i->op == Op::Store && ch[o].i->op != Op::Store);
        };
        u32 at = gs.n;
        while (at && better(gs[at - 1]))
          at--;
        gs.insert(at, g);
      }
      if (!gs.n)
        continue;
      // the phis rotating each generator's value, preloaded in P
      if (P->succs.n != 1) {
        P = L.P = splitEdge(H, L.pk);
        L.in.resize(f->blocks.n + 1);
        inner.resize(f->blocks.n + 1);
      }
      Inst* base0 = nullptr;
      u32 j = P->insts.n - 1;
      auto K = [&](i64 v) {
        Inst* k = op2(Op::Const, nullptr, nullptr, P, j, loc);
        k->imm = canonW(v, M.wordBits);
        return k;
      };
      u32& u = used[isFloatTy(ty)];
      for (u32 g : gs) {
        i64 dm = 0;
        for (u32 q = 0; q < ch.n; q++)
          if (gen[q] == g)
            dm = std::max(dm, dist[q]);
        if (u + dm > budget[isFloatTy(ty)])
          continue;
        u += (u32)dm;
        if (!base0) {
          Inst* iv0 = iv->args[L.pk];
          base0 = r.m == 1 ? iv0 : op2(Op::Mul, iv0, K(r.m), P, j, loc);
          if (r.B)
            base0 = op2(Op::Add, fixedAddr(r.B) ? fixedCopy(r.B, P, j) : r.B, base0, P, j, loc);
        }
        Inst* gi = ch[g].i;
        Inst* v = gi->op == Op::Store ? gi->args[1] : gi;
        if (v == gi && gi->id < repl.n && repl[gi->id])
          v = repl[gi->id];
        phis.clear();
        for (i64 d = 1; d <= dm; d++) {
          Inst* ad = op2(Op::Add, base0, K(ch[g].k - d * mc), P, j, loc);
          Inst* l = insertAt(P, j++, Op::Load, ty, loc);
          l->size = tl->size;
          l->sign = tl->sign;
          l->tc = tl->tc;
          l->aux = tl->aux;
          l->imm = tl->imm;
          addArg(l, ad);
          Inst* p = insertAt(H, 0, Op::Phi, ty, gi->loc);
          for (u32 q = 0; q < 2; q++)
            addArg(p, q == L.pk ? l : v);
          phis.push(v = p);
        }
        for (u32 q = 0; q < ch.n; q++) {
          if (gen[q] != g)
            continue;
          Inst* by = phis[(u32)dist[q] - 1];
          repl.resize(f->nextId);
          repl[ch[q].i->id] = by;
          replace(ch[q].i, by);
          any = true;
        }
      }
    }
  }
  if (!any && !hasInner && !st.n)
    return carryLoads(L, ivs, budget[0]);
  return any;
}

bool Opt::replaceArrayRefs() {
  if (!hasLoops())
    return false;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    heads.push(b);
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  bool any = false, fresh = true, escDone = false;
  Loop L;
  // the carried values per loop: at most a third of the registers of their class
  u32 budget[2] = {std::max(1u, M.addr.intRegs / 3u), std::max(1u, M.addr.fpRegs / 3u)};
  for (Block* H : heads) {
    if (!fresh)
      dominators();
    fresh = true;
    if (order[H->id] < 0 || !loopAt(H, L))
      continue;
    if (!escDone) {
      slotEscapeAnalysis();
      escDone = true;
    }
    if (!replaceRefs(L, budget))
      continue;
    any = changed = true;
    fresh = false;
  }
  return any;
}

// The steps of induction variables after the old value's last use, so
// value and successor are not live at once (a copy on the back edge):
// the step x = p + c moves past the last use of p in its block, the
// uses of x it passes take p + c; or the uses of p after x take x - c.
// Uses through address arithmetic count where their access is, and a
// rewritten access must fold the constant (a displacement, or an index
// with one). Targets with pre-update forms only rewrite: an access at x
// then takes the step
// u folds into the accesses at v's chain end (where uses count)
RIVR_NOINLINE bool Opt::foldOp(Inst* u, Inst* v) {
  if (u->op == Op::Add && u->args[0] == v && isC(u->args[1]))
    return true;
  if (!(M.features & FT_INDEXED) || !M.addr.shifts[0])
    return false;
  if (u->op == Op::Shl && u->args[0] == v && isC(u->args[1]) && (u64)u->args[1]->imm < 8) {
    bool any = false;
    for (u8 s : M.addr.shifts)
      any |= s >> u->args[1]->imm & 1;
    return any;
  }
  return u->op == Op::Add && addressOnly(u, M.addr.fpIndex, true);
}

RIVR_NOINLINE void Opt::endUses(Inst* v, Inst* stop, Vec<Inst*>& out) {
  for (Inst* u : v->users) {
    if (u->dead || u->op == Op::DbgValue || u == stop)
      continue;
    if (foldOp(u, v)) {
      endUses(u, stop, out);
      continue;
    }
    bool dup = false;
    for (Inst* o : out)
      dup |= o == u;
    if (!dup)
      out.push(u);
  }
}

// the users of v reached through address arithmetic lie in b up to last
RIVR_NOINLINE bool Opt::within(Inst* v, Block* b, u32 last) {
  for (Inst* u : v->users) {
    if (u->dead || u->op == Op::DbgValue)
      continue;
    if (foldOp(u, v) ? !within(u, b, last) : u->bb != b || indexOf(b, u) > last)
      return false;
  }
  return true;
}

RIVR_NOINLINE bool Opt::dependsOn(Inst* v, Inst* from, u32 depth) {
  if (v == from)
    return true;
  if (depth > 8 || (v->op != Op::Add && v->op != Op::Shl))
    return false;
  return dependsOn(v->args[0], from, depth + 1) || dependsOn(v->args[1], from, depth + 1);
}

// access u's address with `from` as from' + k folds k
RIVR_NOINLINE bool Opt::foldsRebased(Inst* u, Inst* from, i64 k) {
  if ((u->op != Op::Load && u->op != Op::Store) || (u->op == Op::Store && dependsOn(u->args[1], from)))
    return false;
  bool scaled = false;
  for (Inst* v = u->args[0]; v != from;) {
    if (v->op != Op::Add && v->op != Op::Shl)
      return false;
    bool d0 = dependsOn(v->args[0], from), d1 = dependsOn(v->args[1], from);
    if (d0 && d1)
      return false;
    u32 ai = d0 ? 0 : 1;
    scaled |= v->op == Op::Shl || !isC(v->args[1 - ai]);
    v = v->args[ai];
  }
  return scaled ? (M.features & FT_INDEXED) && M.addr.indexDisp : M.addr.dispFits(k);
}

// the address chain v again, `from` as to + k, before instruction j of b
RIVR_NOINLINE Inst* Opt::rebase(Inst* v, Inst* from, Inst* to, i64 k, Block* b, u32& j) {
  if (v == from)
    return addK(to, k, b, j, v->loc);
  u32 ai = dependsOn(v->args[0], from) ? 0 : 1;
  Inst* r = rebase(v->args[ai], from, to, k, b, j);
  return op2(v->op, ai ? v->args[0] : r, ai ? r : v->args[1], b, j, v->loc);
}

void Opt::rebaseAccess(Inst* u, Inst* from, Inst* to, i64 k) {
  u32 j = indexOf(u->bb, u);
  setArg(u, 0, rebase(u->args[0], from, to, k, u->bb, j));
}

// x after a in its block, its debug markers following it
RIVR_NOINLINE void Opt::moveAfter(Block* B, Inst* x, Inst* a) {
  B->insts.erase(indexOf(B, x));
  putAt(B, indexOf(B, a) + 1, x);
  for (Inst* u : x->users)
    if (u->op == Op::DbgValue && u->bb == B && indexOf(B, u) < indexOf(B, x)) {
      B->insts.erase(indexOf(B, u));
      putAt(B, indexOf(B, x) + 1, u);
    }
}

bool Opt::placeSteps() {
  if (!hasLoops())
    return false;
  bool any = false;
  Loop L;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    heads.push(b);
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  Vec<Inst*> ps, xs, rs, phis;
  bool preOnly = M.addr.pre && !M.addr.post;
  for (Block* H : heads) {
    if (!loopAt(H, L))
      continue;
    // the phis first: rebased accesses insert into the header's block
    phis.clear();
    for (Inst* p : H->insts) {
      if (p->op != Op::Phi)
        break;
      phis.push(p);
    }
    for (Inst* p : phis) {
      Inst* x = ivStep(L, p);
      if (!x)
        continue;
      Block* B = x->bb;
      i64 c = x->args[1]->imm;
      u32 px = indexOf(B, x), last = 0;
      Inst* lastUse = nullptr;
      bool other = false;
      auto effUse = [&](Inst* u) -> Inst* {
        if (!M.addr.memOps || u->op != Op::Load || u->bb != B)
          return u;
        Inst* c = nullptr;
        for (Inst* v : u->users) {
          if (v->dead || v->op == Op::DbgValue)
            continue;
          if (c)
            return u;
          c = v;
        }
        return c && c->bb == B && c->op != Op::Phi && c != x && c != B->term() ? c : u;
      };
      ps.clear();
      endUses(p, x, ps);
      for (Inst* u : ps) {
        if (u->bb != B || u->op == Op::Phi) {
          other |= u->op == Op::Phi || dominates(B, u->bb);
        } else {
          Inst* e = effUse(u);
          if (indexOf(B, e) > px && indexOf(B, e) >= last) {
            last = indexOf(B, e);
            lastUse = e;
          }
        }
      }
      if (!lastUse && !other) {
        // no use after x: x right after p's last use, as far as can be
        // from the next iteration's address (address generation interlocks)
        Inst* a = nullptr;
        for (Inst* u : ps) {
          if (u->bb != B)
            continue;
          Inst* e = effUse(u);
          if (indexOf(B, e) < px && (!a || indexOf(B, e) > indexOf(B, a)))
            a = e;
        }
        bool between = false;
        for (u32 k = a ? indexOf(B, a) + 1 : px; k < px; k++)
          between |= B->insts[k]->op != Op::DbgValue;
        if (between) {
          Inst* k = x->args[1];
          if (k->bb == B && indexOf(B, k) > indexOf(B, a)) {
            moveAfter(B, k, a);
            a = k;
          }
          moveAfter(B, x, a);
          any = true;
        }
        continue;
      }
      if (other)
        continue;
      // sink x after p's last use
      bool ok = !preOnly && lastUse != B->term();
      for (Inst* u : x->users)
        if (ok && !u->dead && u->op != Op::DbgValue && u != p && u->bb == B && indexOf(B, u) <= last)
          ok = foldOp(u, x) ? within(u, B, last) : u->op == Op::Load || u->op == Op::Store;
      xs.clear();
      rs.clear();
      endUses(x, nullptr, xs);
      for (Inst* u : xs)
        if (u != p && u->bb == B && indexOf(B, u) <= last) {
          ok = ok && foldsRebased(u, x, c);
          rs.push(u);
        }
      if (ok) {
        for (Inst* u : rs)
          rebaseAccess(u, x, p, c);
        moveAfter(B, x, lastUse);
        any = true;
        continue;
      }
      // or p's uses after x take x - c
      ok = true;
      rs.clear();
      for (Inst* u : ps)
        if (u->bb == B && indexOf(B, u) > px) {
          ok = ok && foldsRebased(u, p, -c);
          rs.push(u);
        }
      if (!ok)
        continue;
      for (Inst* u : rs)
        rebaseAccess(u, p, x, -c);
      any = true;
    }
  }
  return any;
}

// Counted loops (FT_CLOOP): an innermost loop with one latch, reached
// from a test that continues while i + 1 < n (signed or unsigned, of
// words or their low 32 bits) for a basic induction variable i from i0
// and a loop invariant n, takes that edge v < n ? n - v : 0 times for
// v = i0 + 1 (wrapping like the test's operands; 32-bit ones extended
// for the difference); the entry sets the count register to it and the
// test becomes a CountBr. Entered through a branch on i0 < n, v <= n
// and the count is n - v. A count register tested as signed (CL_SIGNED)
// takes counts below 2^(w-1): unless known (v >= 0 for a signed test, n
// below it for an unsigned one), a larger one (negative: no back edge)
// also goes to a header phi r; the exit continues while r != 0, one back
// edge now and min(r - 1, 2^(w-1) - 1) in the register, the rest in r.
// A register lost across calls (CL_NOCALL) counts only loops without
// (nor system calls or helper calls of the expansion); CL_DEC sets it
// to the count plus one, CL_NOJUMP leaves loops with a Switch.
// Prefetching (FT_PREFETCH; Mowry, Lam and Gupta, ASPLOS 1992): in an
// innermost loop, the accesses at one base expression stepped by a
// constant stride (a pointer phi, or invariant + iv * scale) form a
// stream; one Prefetch per iteration and stream fetches the line
// prefetchAhead bytes (at least a stride) beyond its leading access.
// Strides below a quarter line would prefetch each line too often.
bool Opt::prefetchLoops() {
  if (!hasLoops())
    return false;
  bool any = false;
  u32 nb = f->blocks.n;
  Vec<u8> in;
  Vec<Block*> work, heads;
  struct Stream {
    Inst* base;
    i64 stride, lead;
    Inst* at;
    bool store;
  };
  Vec<Stream> streams;
  for (Block* b : f->blocks)
    heads.push(b);
  for (Block* H : heads) {
    Block *L = nullptr, *P = nullptr;
    bool bad = false;
    for (Block* p : H->preds) {
      if (order[p->id] >= 0 && dominates(H, p)) {
        bad |= L != nullptr;
        L = p;
      } else {
        bad |= P != nullptr;
        P = p;
      }
    }
    if (bad || !L || !P)
      continue;
    in.assign(nb, 0);
    in[H->id] = 1;
    if (L != H) {
      in[L->id] = 1;
      work.push(L);
    }
    while (work.n) {
      Block* b = work.back();
      work.pop();
      for (Block* p : b->preds)
        if (!in[p->id]) {
          in[p->id] = 1;
          work.push(p);
        }
    }
    bool inner = true;
    for (u32 k = 0; k < nb && inner; k++) {
      Block* b = f->blocks[k];
      if (!in[b->id] || b == H)
        continue;
      for (Block* p : b->preds)
        if (in[p->id] && order[p->id] >= 0 && dominates(b, p))
          inner = false;
    }
    if (!inner)
      continue;
    streams.clear();
    for (u32 k = 0; k < nb; k++) {
      Block* b = f->blocks[k];
      if (!in[b->id])
        continue;
      for (Inst* i : b->insts) {
        bool st = i->op == Op::Store || i->op == Op::VStore;
        if (i->dead || i->vol || !(st || i->op == Op::Load || i->op == Op::VLoad))
          continue;
        Inst* x = i->args[0];
        i64 disp = 0;
        while (x->op == Op::Add && isC(x->args[1]) && in[x->bb->id]) {
          disp += x->args[1]->imm;
          x = x->args[0];
        }
        i64 s = loopStride(x, H, in);
        if (!s || (u64)(s < 0 ? -s : s) * 4 < M.prefetchLine)
          continue;
        Stream* g = nullptr;
        for (Stream& e : streams)
          if (e.base == x)
            g = &e;
        if (!g) {
          streams.push(Stream{x, s, disp, i, st});
          continue;
        }
        g->store |= st;
        if (s > 0 ? disp > g->lead : disp < g->lead) {
          g->lead = disp;
          g->at = i;
        }
      }
    }
    for (Stream& e : streams) {
      i64 a = (i64)M.prefetchAhead, s = e.stride < 0 ? -e.stride : e.stride;
      if (a < s)
        a = s;
      Block* b = e.at->bb;
      u32 j = indexOf(b, e.at);
      Inst* c = f->emitConstAt(b, j, e.lead + (e.stride < 0 ? -a : a), IT_W, e.at->loc);
      Inst* ad = insertAt(b, j + 1, Op::Add, IT_W, e.at->loc, e.base, c);
      insertAt(b, j + 2, Op::Prefetch, IT_VOID, e.at->loc, ad)->imm = e.store;
      any = true;
    }
  }
  return any;
}

// x as a W-bit unsigned value is below 2^b
bool Opt::below(Inst* x, u32 b, u32 W) {
  if (isC(x))
    return ((u64)x->imm << (64 - W) >> (64 - W)) < (1ull << b);
  return x->zeroAbove && x->zeroAbove <= b;
}

bool Opt::countedLoops() {
  if (!hasLoops())
    return false;
  bool any = false;
  Loop lp;
  Vec<Block*> heads;
  for (Block* b : loopHeaders)
    heads.push(b);
  msort(heads, [](Block* a, Block* b) { return a->id < b->id; });
  for (Block* H : heads) {
    if (any)
      dominators();
    if (!loopAt(H, lp) || !countable(lp))
      continue;
    Block* P = lp.P;
    Vec<u8>& in = lp.in;
    // the test: the branch of a block on each iteration's path (one that
    // dominates the latch) staying while i + 1 < n; other exits of the
    // loop leave the count register behind
    u32 pk = 0, lk = 0;
    for (u32 k = 0; k < H->preds.n; k++)
      (H->preds[k] == P ? pk : lk) = k;
    Block* T = nullptr;
    Inst *t = nullptr, *c = nullptr, *n = nullptr, *i0 = nullptr;
    for (Block* b : lp.blocks) {
      c = loopTest(lp, b);
      if (!c)
        continue;
      t = b->term();
      Inst* nx = c->args[0];
      n = c->args[1];
      if (nx->op != Op::Add || !isK(nx->args[1], 1) || in[n->bb->id])
        continue;
      Inst* iv = nx->args[0];
      if (iv->op == Op::Phi && iv->bb == H && iv->args[lk] == nx) {
        T = b;
        i0 = iv->args[pk];
        break;
      }
    }
    if (!T || ((M.cloop & CL_LATCH) && T != latchEnd(H->preds[lk])))
      continue;
    bool w32 = c->imm == 32;
    bool split = false;
    if (M.cloop & CL_SIGNED) {
      u32 W = w32 ? 32 : M.wordBits;
      i64 s0 = (i64)((u64)i0->imm << (64 - W)) >> (64 - W);
      split = W >= M.wordBits && !(c->op == Op::LtU ? below(n, W - 1, W)
                                                    : (isC(i0) && s0 >= -1 && s0 <= (i64)((1ull << (W - 1)) - 2)) || below(i0, W - 2, W));
    }
    if (split && T != H->preds[lk])
      continue;
    Loc loc = t->loc;
    u32 at = P->insts.n - 1;
    Inst* one = make(Op::Const, nullptr, nullptr, P, loc);
    one->imm = 1;
    Inst* v = make(Op::Add, i0, one, P, loc);
    Vec<Inst*> seq;
    seq.push(one);
    seq.push(v);
    Inst *a = v, *b = n;
    if (w32) {
      Op e = c->op == Op::LtS ? Op::SExt : Op::ZExt;
      a = make(e, v, nullptr, P, loc);
      b = make(e, n, nullptr, P, loc);
      a->imm = b->imm = 32;
      seq.push(a);
      seq.push(b);
    }
    Inst* cnt = make(Op::Sub, b, a, P, loc);
    seq.push(cnt);
    // the guard: P only after a branch on i0 < n (or not n <= i0)
    bool guard = guarded(P, c, i0, n, nullptr, true);
    if (!guard) {
      Inst* lt = make(c->op, v, n, P, loc);
      lt->imm = c->imm;
      seq.push(lt);
      Inst* neg = make(Op::Neg, lt, nullptr, P, loc);
      Inst* m = make(Op::And, cnt, neg, P, loc);
      seq.push(neg);
      seq.push(m);
      cnt = m;
    }
    Inst* r0 = nullptr;
    if (split) {
      Inst* sh = make(Op::Const, nullptr, nullptr, P, loc);
      sh->imm = M.wordBits - 1;
      Inst* sg = make(Op::ShrA, cnt, sh, P, loc);
      r0 = make(Op::And, cnt, sg, P, loc);
      for (Inst* x : {sh, sg, r0})
        seq.push(x);
    }
    // CL_DEC: one more (guarded word counts: n - i0), one (no back edge)
    // where the split leaves the count to r
    if (M.cloop & CL_DEC) {
      if (split) {
        cnt = make(Op::Sub, cnt, r0, P, loc);
        seq.push(cnt);
      }
      cnt = guard && !w32 && !split ? make(Op::Sub, n, i0, P, loc) : make(Op::Add, cnt, one, P, loc);
      seq.push(cnt);
    }
    Inst* set = make(Op::CountSet, cnt, nullptr, P, loc);
    set->ty = IT_VOID;
    seq.push(set);
    for (Inst* x : seq)
      P->insts.insert(at++, x);
    Block* E = t->tgt[1];
    Inst* br = make(Op::CountBr, nullptr, nullptr, T, loc);
    br->ty = IT_VOID;
    br->tgt[0] = t->tgt[0];
    br->tgt[1] = E;
    kill(t);
    T->insts.back() = br;
    any = true;
    if (!split)
      continue;
    Block* X = newBlock(T);
    Block* Xr = newBlock(f->blocks.back());
    Inst* rr = make(Op::Phi, nullptr, nullptr, H, loc);
    for (Block* p : H->preds)
      addArg(rr, p == P ? r0 : rr);
    H->insts.insert(0, rr);
    Inst* zero = make(Op::Const, nullptr, nullptr, X, loc);
    Inst* ne = make(Op::Ne, rr, zero, X, loc);
    Inst* cb = make(Op::CondBr, ne, nullptr, X, loc);
    cb->ty = IT_VOID;
    cb->aux = 1;
    cb->tgt[0] = Xr;
    cb->tgt[1] = E;
    for (Inst* x : {zero, ne, cb})
      X->insts.push(x);
    br->tgt[1] = X;
    for (Block*& s : T->succs)
      if (s == E)
        s = X;
    for (Block*& p : E->preds)
      if (p == T)
        p = X;
    X->preds.push(T);
    X->succs.push(Xr);
    X->succs.push(E);
    Inst* one1 = make(Op::Const, nullptr, nullptr, Xr, loc);
    one1->imm = 1;
    Inst* t1 = make(Op::Sub, rr, one1, Xr, loc);
    Inst* mx = make(Op::Const, nullptr, nullptr, Xr, loc);
    mx->imm = (i64)((1ull << (M.wordBits - 1)) - 1);
    Inst* sh1 = make(Op::Const, nullptr, nullptr, Xr, loc);
    sh1->imm = M.wordBits - 1;
    Inst* over = make(Op::Sub, t1, mx, Xr, loc);
    Inst* sg1 = make(Op::ShrA, t1, sh1, Xr, loc);
    Inst* r1 = make(Op::And, over, sg1, Xr, loc);
    Inst* k1 = make(Op::Sub, t1, r1, Xr, loc);
    for (Inst* x : {one1, t1, mx, sh1, over, sg1, r1, k1})
      Xr->insts.push(x);
    if (M.cloop & CL_DEC) {
      k1 = make(Op::Add, k1, one1, Xr, loc);
      Xr->insts.push(k1);
    }
    Inst* set1 = make(Op::CountSet, k1, nullptr, Xr, loc);
    set1->ty = IT_VOID;
    Inst* j = make(Op::Br, nullptr, nullptr, Xr, loc);
    j->ty = IT_VOID;
    j->tgt[0] = H;
    Xr->insts.push(set1);
    Xr->insts.push(j);
    Xr->preds.push(X);
    Xr->succs.push(H);
    H->preds.push(Xr);
    for (Inst* x : H->insts) {
      if (x->dead || x->op != Op::Phi)
        continue;
      addArg(x, x == rr ? r1 : x->args[lk]);
    }
    irCleanup(f);
    dominators();
  }
  return any;
}

// Recognize reflected CRC-32 (IEEE 0xedb88320, Castagnoli 0x82f63b78) 8-bit
// loops into hardware Op::Crc32(1) or (for IEEE without FT_CRC32) a 256-entry
// rodata table lookup, reflected CRC-16 (8-bit or 16-bit) loops into a
// 256-entry u16 rodata table lookup, and widen hardware byte loops into
// 8-byte Op::Crc32(8) + tail.
static constexpr u32 CRC_POLY_IEEE = 0xedb88320u, CRC_POLY_C = 0x82f63b78u;

static Inst* stripCrcExt(Inst* x, u32 minW, bool allowSExt = false) {
  while ((x->op == Op::ZExt || (allowSExt && x->op == Op::SExt)) &&
         (x->imm == 8 || x->imm == 16 || x->imm == 32) && x->imm >= (i64)minW)
    x = x->args[0];
  return x;
}

[[gnu::noinline]] static u32 crcTable(IRModule& M, u32 poly, u32 es) {
  char buf[32];
  if (es == 4)
    snprintf(buf, sizeof(buf), ".Lcrc32_ieee");
  else
    snprintf(buf, sizeof(buf), ".Lcrc16_%04x", poly);
  ::Sym nm = strtab.intern(buf);
  for (u32 g = 0; g < M.globals.n; g++)
    if (M.globals[g].name == nm)
      return g;
  Global& g = M.globals.add();
  g.name = nm;
  g.align = es;
  g.size = 256 * es;
  for (u32 i = 0; i < 256; i++) {
    u32 c = i;
    for (u32 b = 0; b < 8; b++)
      c = (c >> 1) ^ ((c & 1) ? poly : 0u);
    for (u32 k = 0; k < es; k++)
      g.data.push((u8)(c >> (8 * (M.bigEndian ? es - 1 - k : k))));
  }
  if (M.escapes.n)
    M.escapes.push((u8)0);
  return M.globals.n - 1;
}

static bool crcHasCycle(Block* H, const Vec<u8>& in, Vec<u8>& color, Block* b) {
  color[b->id] = 1;
  for (Block* s : b->succs) {
    if (s == H || !in[s->id])
      continue;
    if (color[s->id] == 1 || (color[s->id] == 0 && crcHasCycle(H, in, color, s)))
      return true;
  }
  color[b->id] = 2;
  return false;
}

[[gnu::noinline]] static u32 crcCountIters(Inst* iv, Inst* t, u32 pk, u32 lk, u32 bk, u32 wordBits) {
  if (!Opt::isC(iv->args[pk]))
    return 0;
  Inst* c = t->args[0];
  if (c->args.n != 2)
    return 0;
  auto evalCond = [&](i64 v, bool& takeBody) {
    i64 a, b, r = 0;
    if (c->args[0] == iv && Opt::isC(c->args[1])) {
      a = v;
      b = c->args[1]->imm;
    } else if (c->args[1] == iv && Opt::isC(c->args[0])) {
      a = c->args[0]->imm;
      b = v;
    } else
      return false;
    if (!foldBinary(c->op, c->args[0]->ty, a, b, wordBits, r, (u32)c->imm))
      return false;
    takeBody = (r != 0) == (bk == 0);
    return true;
  };
  auto evalStep = [&](Inst* x, i64 v, i64& out) {
    Vec<Inst*> exts;
    while (x->op == Op::SExt || x->op == Op::ZExt) {
      exts.push(x);
      x = x->args[0];
    }
    if ((x->op != Op::Add && x->op != Op::Sub) || x->args.n != 2)
      return false;
    i64 a, b;
    if (x->args[0] == iv && Opt::isC(x->args[1])) {
      a = v;
      b = x->args[1]->imm;
    } else if (x->op == Op::Add && x->args[1] == iv && Opt::isC(x->args[0])) {
      a = x->args[0]->imm;
      b = v;
    } else
      return false;
    if (!foldBinary(x->op, x->ty, a, b, wordBits, out))
      return false;
    for (u32 k = exts.n; k-- > 0;) {
      Inst* e = exts[k];
      if (!foldUnary(e->op, e->ty, e->args[0]->ty, out, e->imm, false, wordBits, out))
        return false;
    }
    return true;
  };
  i64 v = iv->args[pk]->imm;
  for (u32 iter = 0; iter < 16; iter++) {
    bool takeBody = false;
    if (!evalCond(v, takeBody))
      return 0;
    if (!takeBody)
      return iter == 8 ? 8 : 0;
    if (!evalStep(iv->args[lk], v, v))
      return 0;
  }
  bool takeBody = false;
  return evalCond(v, takeBody) && !takeBody ? 16 : 0;
}

RIVR_NOINLINE static bool crcMatchPoly(Inst* x, u32 iters, bool can16, u32 mw, u32& p, bool& p16) {
  if (!Opt::isC(x))
    return false;
  u64 v = mw ? (u64)(u32)x->imm : (u64)x->imm;
  if (iters == 8 && (v == CRC_POLY_IEEE || v == CRC_POLY_C)) {
    p = (u32)v;
    p16 = false;
    return true;
  }
  if (!can16)
    return false;
  if (mw) {
    if (mw <= 16 && (u16)x->imm > 0) {
      p = (u16)x->imm;
      p16 = true;
      return true;
    }
  } else if (v > 0 && v <= 0xffffu) {
    p = (u32)v;
    p16 = true;
    return true;
  }
  return false;
}

[[gnu::noinline]] static bool crcIsBit0(Inst* x, Inst* cPhi, Inst* dPhi, bool& inv) {
  inv = false;
  auto and1Of = [](Inst* y, Inst* target) {
    return y->op == Op::And &&
           ((stripCrcExt(y->args[0], 8) == target && Opt::isK(y->args[1], 1)) ||
            (stripCrcExt(y->args[1], 8) == target && Opt::isK(y->args[0], 1)));
  };
  auto and1 = [&](Inst* y) {
    if (!dPhi)
      return and1Of(y, cPhi);
    if (y->op == Op::And) {
      for (u32 k = 0; k < 2; k++)
        if (Opt::isK(y->args[k], 1)) {
          Inst* xr = stripCrcExt(y->args[1 - k], 8);
          if (xr->op == Op::Xor) {
            Inst *sa = stripCrcExt(xr->args[0], 8), *sb = stripCrcExt(xr->args[1], 8);
            if ((sa == cPhi && sb == dPhi) || (sa == dPhi && sb == cPhi))
              return true;
          }
        }
      return false;
    }
    if (y->op == Op::Xor)
      return (and1Of(y->args[0], cPhi) && and1Of(y->args[1], dPhi)) ||
             (and1Of(y->args[0], dPhi) && and1Of(y->args[1], cPhi));
    return false;
  };
  if (and1(x))
    return true;
  if (x->op == Op::Ne || x->op == Op::Eq) {
    for (u32 k = 0; k < 2; k++) {
      if ((and1(x->args[0]) && Opt::isK(x->args[1], k)) || (and1(x->args[1]) && Opt::isK(x->args[0], k))) {
        inv = (x->op == Op::Eq) ^ (k != 0);
        return true;
      }
    }
  }
  return false;
}

[[gnu::noinline]] static bool crcMatchDiamond(Inst* phi, Inst* cPhi, Inst* dPhi, Inst*& tVal, Inst*& fVal) {
  if (phi->op != Op::Phi || phi->args.n != 2)
    return false;
  Block* J = phi->bb;
  auto climb = [](Block* p) {
    return p->preds.n == 1 && p->preds[0]->term() && p->preds[0]->term()->op == Op::CondBr ? p->preds[0] : p;
  };
  Block *p0 = J->preds[0], *p1 = J->preds[1];
  Block* brB = climb(p0);
  if (brB != climb(p1))
    return false;
  Inst* bt = brB->term();
  if (!bt || bt->op != Op::CondBr)
    return false;
  bool inv = false;
  if (!crcIsBit0(bt->args[0], cPhi, dPhi, inv))
    return false;
  bool p0True = p0 == bt->tgt[0];
  bool p1True = p1 == bt->tgt[0];
  if (p0True == p1True)
    return false;
  tVal = (p0True ^ inv) ? phi->args[0] : phi->args[1];
  fVal = (p0True ^ inv) ? phi->args[1] : phi->args[0];
  return true;
}

[[gnu::noinline]] bool Opt::recognizeCrc32Bit(bool& hasCrc) {
  bool anyBit = false;
  for (bool progress = true; progress;) {
    progress = false;
    dominators();
    for (u32 bi = 1; bi < f->blocks.n; bi++) {
      Block* H = f->blocks[bi];
      if (!H->reachable || H->preds.n != 2)
        continue;
      bool d0 = dominates(H, H->preds[0]), d1 = dominates(H, H->preds[1]);
      if (d0 == d1)
        continue;
      u32 lk = d0 ? 0 : 1, pk = 1 - lk;
      Block* L = H->preds[lk];
      Inst* t = H->term();
      if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1])
        continue;
      Vec<u8> in;
      Vec<Block*> body;
      irLoopBody(f, H, L, in, &body);
      if (body.n > 6)
        continue;
      u32 bk = in[t->tgt[0]->id] ? 0 : 1;
      Block *B = t->tgt[bk], *Exit = t->tgt[1 - bk];
      if (!in[B->id] || in[Exit->id] || B == H)
        continue;

      bool pure = true;
      for (Block* b : body) {
        if (b != H)
          for (Block* s : b->succs)
            if (!in[s->id])
              pure = false;
        for (Inst* i : b->insts) {
          if (i->dead || i == b->term() || i->op == Op::Phi || i->op == Op::DbgValue)
            continue;
          if (!isPure(i) || i->op == Op::Load || isVecTy(i->ty))
            pure = false;
        }
      }
      if (!pure)
        continue;
      // reject internal control-flow cycles (body minus back-edges to H must be a DAG)
      Vec<u8> color;
      color.resize(f->blocks.n);
      for (Block* b : body)
        if (b != H && color[b->id] == 0 && crcHasCycle(H, in, color, b)) {
          pure = false;
          break;
        }
      if (!pure)
        continue;

      Vec<Inst*> phis;
      for (Inst* i : H->insts)
        if (!i->dead && i->op == Op::Phi)
          phis.push(i);
      if (phis.n < 2 || phis.n > 3)
        continue;

      u32 iters = 0, ivIdx = ~0u;
      for (u32 k = 0; k < phis.n; k++)
        if (u32 n = crcCountIters(phis[k], t, pk, lk, bk, M.wordBits)) {
          iters = n;
          ivIdx = k;
          break;
        }
      if (!iters)
        continue;

      Inst *cPhi = nullptr, *dPhi = nullptr;
      if (phis.n == 2) {
        cPhi = phis[1 - ivIdx];
      } else {
        Inst *p0 = phis[ivIdx == 0 ? 1 : 0], *p1 = phis[ivIdx == 2 ? 1 : 2];
        u32 dMin = iters == 16 ? 16 : 8;
        auto isDataPhi = [&](Inst* p) {
          if (width(p->args[pk]) > iters)
            return false;
          Inst* nx = stripCrcExt(p->args[lk], dMin);
          return nx->op == Op::ShrL && stripCrcExt(nx->args[0], dMin) == p && isK(nx->args[1], 1);
        };
        if (isDataPhi(p0)) {
          dPhi = p0;
          cPhi = p1;
        } else if (isDataPhi(p1)) {
          dPhi = p1;
          cPhi = p0;
        } else
          continue;
      }
      if (cPhi->ty != IT_W || (dPhi && dPhi->ty != IT_W))
        continue;

      // only cPhi (and constants in H, which is kept) may escape the loop
      bool escapes = false;
      for (Block* b : body)
        for (Inst* i : b->insts) {
          if (i->dead || i == cPhi || i->op == Op::DbgValue || (b == H && i->op == Op::Const))
            continue;
          for (Inst* u : i->users)
            if (!u->dead && u->op != Op::DbgValue && !in[u->bb->id])
              escapes = true;
        }
      if (escapes)
        continue;

      Inst* cIn = cPhi->args[pk];
      bool can16 = width(cIn) <= 16;
      if (width(cIn) > 32 || (iters == 16 && !can16))
        continue;
      u32 cMin = can16 ? 16 : 32;
      Inst* cNext = stripCrcExt(cPhi->args[lk], cMin);

      auto isShr1 = [&](Inst* x) {
        x = stripCrcExt(x, cMin);
        return x->op == Op::ShrL && stripCrcExt(x->args[0], cMin) == cPhi && isK(x->args[1], 1);
      };
      auto isXorPoly = [&](Inst* x, u32& p, bool& p16) {
        x = stripCrcExt(x, cMin);
        return x->op == Op::Xor &&
               ((isShr1(x->args[0]) && crcMatchPoly(x->args[1], iters, can16, 0, p, p16)) ||
                (isShr1(x->args[1]) && crcMatchPoly(x->args[0], iters, can16, 0, p, p16)));
      };

      u32 poly = 0;
      bool p16 = false, matched = false;
      if (cNext->op == Op::Xor) {
        for (u32 s = 0; s < 2 && !matched; s++) {
          if (!isShr1(cNext->args[s]))
            continue;
          Inst* m = stripCrcExt(cNext->args[1 - s], cMin);
          bool inv = false;
          if (m->op == Op::And && width(m) <= 32) {
            u32 mw = width(m);
            for (u32 k = 0; k < 2; k++) {
              if (!crcMatchPoly(m->args[k], iters, can16, mw, poly, p16))
                continue;
              Inst* neg = stripCrcExt(m->args[1 - k], 32, true);
              Inst* b0 = neg->op == Op::Neg ? neg->args[0] : (neg->op == Op::Sub && isK(neg->args[0], 0) ? neg->args[1] : nullptr);
              if (b0 && crcIsBit0(b0, cPhi, dPhi, inv) && !inv)
                matched = true;
            }
          } else if (m->op == Op::Mul) {
            for (u32 k = 0; k < 2; k++)
              if (crcMatchPoly(m->args[k], iters, can16, 0, poly, p16) && crcIsBit0(m->args[1 - k], cPhi, dPhi, inv) && !inv)
                matched = true;
          } else if (m->op == Op::Select && crcIsBit0(m->args[0], cPhi, dPhi, inv)) {
            Inst *tv = inv ? m->args[2] : m->args[1], *fv = inv ? m->args[1] : m->args[2];
            matched = crcMatchPoly(tv, iters, can16, 0, poly, p16) && isK(fv, 0);
          } else {
            Inst *tv = nullptr, *fv = nullptr;
            if (crcMatchDiamond(m, cPhi, dPhi, tv, fv))
              matched = crcMatchPoly(tv, iters, can16, 0, poly, p16) && isK(fv, 0);
          }
        }
      } else if (cNext->op == Op::Select) {
        bool inv = false;
        if (crcIsBit0(cNext->args[0], cPhi, dPhi, inv)) {
          Inst *tv = inv ? cNext->args[2] : cNext->args[1], *fv = inv ? cNext->args[1] : cNext->args[2];
          matched = isXorPoly(tv, poly, p16) && isShr1(fv);
        }
      } else {
        Inst *tv = nullptr, *fv = nullptr;
        if (crcMatchDiamond(cNext, cPhi, dPhi, tv, fv))
          matched = isXorPoly(tv, poly, p16) && isShr1(fv);
      }
      if (!matched)
        continue;

      bool castagnoli = !p16 && poly == CRC_POLY_C;
      bool hasHw = !p16 && (M.features & (castagnoli ? FT_CRC32C : FT_CRC32)) != 0;
      if (p16 && (lean() || M.level < 2))
        continue;
      if (!p16 && !hasHw && (castagnoli || lean() || M.level < 2))
        continue;

      auto emitH = [&](Op o, Inst* a, Inst* b, i64 imm = 0) {
        Inst* x = make(o, a, b, H, t->loc);
        x->imm = imm;
        H->insts.insert(H->insts.n - 1, x);
        return x;
      };
      Inst* res = nullptr;
      if (hasHw) {
        Inst *crcArg = cIn, *byteArg = dPhi ? dPhi->args[pk] : nullptr;
        if (!byteArg) {
          if (cIn->op == Op::Xor && width(cIn->args[1]) <= 8) {
            crcArg = cIn->args[0];
            byteArg = cIn->args[1];
          } else if (cIn->op == Op::Xor && width(cIn->args[0]) <= 8) {
            crcArg = cIn->args[1];
            byteArg = cIn->args[0];
          } else
            byteArg = emitH(Op::Const, nullptr, nullptr, 0);
        }
        res = emitH(Op::Crc32, crcArg, byteArg);
        res->size = 1;
        res->aux = castagnoli ? 1 : 0;
        hasCrc = true;
      } else {
        // Software 256-entry rodata table lookup (u16 for CRC-16, u32 for CRC-32)
        Inst* cur = dPhi ? emitH(Op::Xor, cIn, dPhi->args[pk]) : cIn;
        u32 es = p16 ? 2 : 4;
        u32 gi = crcTable(M, p16 ? poly : CRC_POLY_IEEE, es);
        Inst* kff = emitH(Op::Const, nullptr, nullptr, 255);
        Inst* ksh = emitH(Op::Const, nullptr, nullptr, p16 ? 1 : 2);
        Inst* k8 = emitH(Op::Const, nullptr, nullptr, 8);
        Inst* tab = emitH(Op::Global, nullptr, nullptr, gi);
        for (u32 step = 0; step < iters / 8; step++) {
          Inst* idx = emitH(Op::And, cur, kff);
          Inst* off = emitH(Op::Shl, idx, ksh);
          Inst* addr = emitH(Op::Add, tab, off);
          Inst* ent = emitH(Op::Load, addr, nullptr);
          ent->size = (u8)es;
          ent->tc = TC_ANY;
          Inst* hi = emitH(Op::ShrL, cur, k8);
          cur = emitH(Op::Xor, hi, ent);
        }
        res = cur;
      }

      Vec<Inst*> outUsers;
      for (Inst* u : cPhi->users)
        if (!u->dead && !in[u->bb->id])
          outUsers.push(u);
      for (Inst* u : outUsers)
        for (u32 k = 0; k < u->args.n; k++)
          if (u->args[k] == cPhi)
            setArg(u, k, res);

      removeEdge(f, H, B);
      removeUser(t->args[0], t);
      t->args.clear();
      t->op = Op::Br;
      t->tgt[0] = Exit;
      t->tgt[1] = nullptr;
      t->aux = 0;
      cutUnreachable(f);
      anyBit = true;
      progress = true;
      break;
    }
  }
  return anyBit;
}

[[gnu::noinline]] bool Opt::widenCrc32Loops() {
  bool anyWide = false;
  dominators();
  u32 nb0 = f->blocks.n;
  for (u32 bi = 1; bi < nb0; bi++) {
    Block* H = f->blocks[bi];
    if (!H->reachable || H->rem || H->preds.n != 2)
      continue;
    bool d0 = dominates(H, H->preds[0]), d1 = dominates(H, H->preds[1]);
    if (d0 == d1)
      continue;
    u32 lk = d0 ? 0 : 1, pk = 1 - lk;
    Block *P = H->preds[pk], *B = H->preds[lk];
    Inst* pt = P->term();
    if (!pt || (pt->op != Op::Br && pt->op != Op::CondBr))
      continue;
    u32 phEdges = 0;
    for (Block* s : P->succs)
      phEdges += s == H;
    if (phEdges != 1 || B == H || B->preds.n != 1 || B->preds[0] != H || B->succs.n != 1 || B->succs[0] != H)
      continue;
    Inst* t = H->term();
    if (!t || t->op != Op::CondBr || t->tgt[0] != B || t->tgt[1] == B)
      continue;
    Inst* cond = t->args[0];
    if ((cond->op != Op::LtU && cond->op != Op::LtS) || cond->imm != 0)
      continue;

    Vec<Inst*> phis;
    bool hOk = true;
    for (Inst* i : H->insts) {
      if (i->dead || i == t || i == cond || i->op == Op::Const || i->op == Op::DbgValue)
        continue;
      if (i->op == Op::Phi)
        phis.push(i);
      else
        hOk = false;
    }
    if (!hOk || phis.n != 2)
      continue;

    Inst *iPhi = nullptr, *cPhi = nullptr;
    if (cond->args[0] == phis[0]) {
      iPhi = phis[0];
      cPhi = phis[1];
    } else if (cond->args[0] == phis[1]) {
      iPhi = phis[1];
      cPhi = phis[0];
    } else
      continue;
    Inst* n = cond->args[1];
    if (n->bb == H || n->bb == B)
      continue;

    Inst *iNext = iPhi->args[lk], *cNext = cPhi->args[lk];
    if (iNext->bb != B || iNext->op != Op::Add || iNext->args[0] != iPhi || !isK(iNext->args[1], 1))
      continue;
    if (cNext->bb != B || cNext->op != Op::Crc32 || cNext->size != 1 || cNext->args[0] != cPhi)
      continue;
    Inst* ld = cNext->args[1];
    if (ld->bb != B || ld->op != Op::Load || ld->size != 1 || ld->sign || ld->vol)
      continue;
    Inst *addr = ld->args[0], *base = nullptr;
    if (addr != iPhi) {
      if (addr->bb != B || addr->op != Op::Add)
        continue;
      if (addr->args[0] == iPhi)
        base = addr->args[1];
      else if (addr->args[1] == iPhi)
        base = addr->args[0];
      else
        continue;
      if (base->bb == H || base->bb == B)
        continue;
    }

    bool bOk = true;
    for (Inst* i : B->insts) {
      if (i->dead || i == B->term() || i->op == Op::DbgValue)
        continue;
      if (!isPure(i))
        bOk = false;
      for (Inst* u : i->users)
        if (!u->dead && u->op != Op::DbgValue && u->bb != H && u->bb != B)
          bOk = false;
    }
    if (!bOk)
      continue;

    Inst *i0 = iPhi->args[pk], *c0 = cPhi->args[pk];
    Loc loc = cNext->loc;
    Block* E8 = blockAfter(P);
    Block* G8 = blockAfter(E8);
    Block* H8 = blockAfter(G8);
    Block* B8 = blockAfter(H8);

    if (pt->tgt[0] == H)
      pt->tgt[0] = E8;
    if (pt->tgt[1] == H)
      pt->tgt[1] = E8;
    for (Block*& s : P->succs)
      if (s == H)
        s = E8;
    E8->preds.push(P);
    H->preds[pk] = E8;

    auto emit = [&](Block* blk, Op o, Inst* a, Inst* b, i64 imm = 0) {
      Inst* x = make(o, a, b, blk, loc);
      x->imm = imm;
      blk->insts.push(x);
      return x;
    };
    auto emitBr = [&](Block* blk, Inst* c, Block* t0, Block* t1) {
      Inst* br = emit(blk, c ? Op::CondBr : Op::Br, c, nullptr);
      br->ty = IT_VOID;
      br->tgt[0] = t0;
      br->tgt[1] = t1;
      blk->succs.push(t0);
      if (t1)
        blk->succs.push(t1);
    };

    Inst* enter = emit(E8, cond->op, i0, n);
    emitBr(E8, enter, G8, H);

    G8->preds.push(E8);
    Inst* avail = emit(G8, Op::Sub, n, i0);
    Inst* m8 = emit(G8, Op::Const, nullptr, nullptr, -8);
    Inst* bytes8 = emit(G8, Op::And, avail, m8);
    Inst* end8 = emit(G8, Op::Add, i0, bytes8);
    emitBr(G8, nullptr, H8, nullptr);

    H8->preds.push(G8);
    H8->preds.push(B8);
    Inst* i8 = emit(H8, Op::Phi, i0, nullptr);
    Inst* c8 = emit(H8, Op::Phi, c0, nullptr);
    Inst* cond8 = emit(H8, Op::Ne, i8, end8);
    emitBr(H8, cond8, B8, H);

    B8->preds.push(H8);
    Inst* addr8 = base ? emit(B8, Op::Add, base, i8) : i8;
    Inst* val8 = emit(B8, Op::Load, addr8, nullptr);
    val8->size = 8;
    val8->tc = TC_ANY;
    Inst* c8n = emit(B8, Op::Crc32, c8, val8);
    c8n->size = 8;
    c8n->aux = cNext->aux;
    Inst* k8 = emit(B8, Op::Const, nullptr, nullptr, 8);
    Inst* i8n = emit(B8, Op::Add, i8, k8);
    emitBr(B8, nullptr, H8, nullptr);

    addArg(i8, i8n);
    addArg(c8, c8n);
    H->preds.push(H8);
    addArg(iPhi, i8);
    addArg(cPhi, c8);
    H->rem = true;
    B->rem = true;
    f->cfgEpoch++;
    irEpoch++;
    anyWide = true;
    dominators();
  }
  return anyWide;
}

bool Opt::recognizeCrc32() {
  if (!hasLoops())
    return false;
  bool hasShr1 = false, hasXor = false, hasCrc = false;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts) {
      if (i->dead)
        continue;
      if (i->op == Op::ShrL && isC(i->args[1]) && i->args[1]->imm == 1)
        hasShr1 = true;
      else if (i->op == Op::Xor)
        hasXor = true;
      else if (i->op == Op::Crc32)
        hasCrc = true;
    }
  bool hasBit = hasShr1 && hasXor;
  if (!hasBit && !hasCrc)
    return false;
  bool anyBit = hasBit ? recognizeCrc32Bit(hasCrc) : false;
  if (anyBit) {
    irCleanup(f);
    fixpoint();
  }
  if (!hasCrc || lean() || M.wordBits != 64 || M.bigEndian || !(M.features & FT_MISALIGNED))
    return anyBit;
  return widenCrc32Loops() || anyBit;
}

bool Opt::recognizeMemLoops() {
  if (!(M.features & FT_REP_MEM))
    return false;
  bool any = false;
  auto mkInst = [&](Block* blk, u32 at, Op op, u8 ty, const Loc& loc, Inst* a = nullptr, Inst* b = nullptr, Inst* c = nullptr) {
    Inst* ins = insertAt(blk, at, op, ty, loc);
    if (a)
      addArg(ins, a);
    if (b)
      addArg(ins, b);
    if (c)
      addArg(ins, c);
    return ins;
  };
  auto mkConst = [&](Block* blk, u32 at, i64 v, const Loc& loc) {
    Inst* c = insertAt(blk, at, Op::Const, IT_W, loc);
    c->imm = canonW(v, M.wordBits);
    return c;
  };
  auto mat = [&](Block* blk, u32& at, Inst* x, const Loc& loc) {
    if (x->op != Op::Const)
      return x;
    Inst* c = insertAt(blk, at++, Op::Const, x->ty, loc);
    c->imm = x->imm;
    return c;
  };
  auto isInv = [&](Inst* x, const Vec<u8>& in) {
    return x->op == Op::Const || !in[x->bb->id];
  };
  // Matches addr == base + iv * sz (or base + iv when sz == 1), returning base
  auto matchIndexed = [&](Inst* addr, Inst* iv, u32 sz, const Vec<u8>& in) -> Inst* {
    if (addr->op != Op::Add || addr->ty != IT_W)
      return nullptr;
    auto isScaled = [&](Inst* x) {
      if (sz == 1)
        return x == iv;
      if (x->op == Op::Shl && x->args[0] == iv && x->args[1]->op == Op::Const &&
          x->args[1]->imm >= 1 && x->args[1]->imm <= 3 && (1ull << x->args[1]->imm) == sz)
        return true;
      if (x->op == Op::Mul && ((x->args[0] == iv && isK(x->args[1], sz)) || (x->args[1] == iv && isK(x->args[0], sz))))
        return true;
      return false;
    };
    if (isScaled(addr->args[1]) && isInv(addr->args[0], in))
      return addr->args[0];
    if (isScaled(addr->args[0]) && isInv(addr->args[1], in))
      return addr->args[1];
    return nullptr;
  };

  for (bool progress = true; progress;) {
    progress = false;
    dominators();
    for (u32 bi = 1; bi < f->blocks.n; bi++) {
      Block* H = f->blocks[bi];
      if (!H->reachable || H->rem || H->preds.n != 2)
        continue;
      bool d0 = dominates(H, H->preds[0]), d1 = dominates(H, H->preds[1]);
      if (d0 == d1)
        continue;
      u32 lk = d0 ? 0 : 1, pk = 1 - lk;
      Block *L = H->preds[lk], *P = H->preds[pk];
      Inst* t = H->term();
      if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1])
        continue;
      Vec<u8> in;
      Vec<Block*> body;
      irLoopBody(f, H, L, in, &body);
      if (body.n > 2)
        continue;
      u32 bk = in[t->tgt[0]->id] ? 0 : 1;
      Block *B = t->tgt[bk], *X = t->tgt[1 - bk];
      if (!in[B->id] || in[X->id])
        continue;
      if (body.n == 2 && (B != L || B->preds.n != 1 || B->preds[0] != H || B->succs.n != 1 || B->succs[0] != H))
        continue;

      Vec<Inst*> phis;
      for (Inst* i : H->insts)
        if (!i->dead && i->op == Op::Phi)
          phis.push(i);
      if (!phis.n || phis.n > 3)
        continue;

      // Scan loop body for loads, stores, and side effects
      Inst *ld = nullptr, *st = nullptr;
      bool ok = true;
      for (Block* blk : body) {
        for (Inst* i : blk->insts) {
          if (i->dead || i == blk->term() || i->op == Op::Phi || i->op == Op::DbgValue)
            continue;
          if (i->vol || isVecTy(i->ty)) {
            ok = false;
            break;
          }
          if (i->op == Op::Load) {
            if (ld) {
              ok = false;
              break;
            }
            ld = i;
          } else if (i->op == Op::Store) {
            if (st) {
              ok = false;
              break;
            }
            st = i;
          } else if (!isPure(i)) {
            ok = false;
            break;
          }
        }
      }
      if (!ok)
        continue;

      // Counted MemSet / MemCopy loop (2-block header-tested loop: H -> B -> H)
      if (body.n != 2 || !st || st->bb != B || (ld && ld->bb != B))
        continue;
      u32 sz = st->size;
      if (sz != 1 && sz != 2 && sz != 4 && sz != 8)
        continue;
      bool isCopy = ld != nullptr;
      if (isCopy) {
        if (ld->size != sz || ld->ty != IT_W || st->args[1]->ty != IT_W)
          continue;
        Inst* sv = st->args[1];
        while ((sv->op == Op::ZExt || sv->op == Op::SExt) && sv->imm >= sz * 8)
          sv = sv->args[0];
        if (sv != ld)
          continue;
      } else {
        Inst* sv = st->args[1];
        if (sv->ty != IT_W || !isInv(sv, in))
          continue;
        if (sz != 1 && !isK(sv, 0))
          continue;
      }

      // No loop-defined value may be used outside the loop
      bool extUse = false;
      for (Block* blk : body)
        for (Inst* i : blk->insts)
          if (!i->dead)
            for (Inst* u : i->users)
              if (!u->dead && u->op != Op::DbgValue && !in[u->bb->id])
                extUse = true;
      if (extUse)
        continue;

      // Match header compare: iv < bound (with bk == 0)
      CountedLoop cl;
      if (!irMatchHeaderTest(H, cl))
        continue;
      cl.L = B;
      if (!irFindLatchEdge(cl) || cl.X != X || !cl.cont)
        continue;
      if (!isInv(cl.bound, in))
        continue;
      i64 step = 0;
      if (!irMatchConstStep(cl.inc, cl.iv, step))
        continue;

      Inst *dst0 = nullptr, *src0 = nullptr;
      bool ptrBound = false;
      if (step == 1) {
        // Index-driven: addr is base + iv * sz, or companion pointer phi stepping by sz
        auto matchPtr = [&](Inst* addr) -> Inst* {
          if (Inst* b = matchIndexed(addr, cl.iv, sz, in))
            return b;
          if (addr->op == Op::Phi && addr->bb == H) {
            i64 pstep = 0;
            if (irMatchConstStep(addr->args[lk], addr, pstep) && pstep == (i64)sz)
              return addr->args[pk];
          }
          return nullptr;
        };
        bool dIsPhi = st->args[0]->op == Op::Phi && st->args[0]->bb == H;
        bool sIsPhi = isCopy && ld->args[0]->op == Op::Phi && ld->args[0]->bb == H;
        dst0 = matchPtr(st->args[0]);
        if (!dst0)
          continue;
        if (isCopy) {
          src0 = matchPtr(ld->args[0]);
          if (!src0)
            continue;
        }
        // Only handle init != 0 when companion phis aren't mixed (or offset base by init * sz)
        if (!isK(cl.init, 0) && (dIsPhi || sIsPhi))
          continue;
      } else if (step == (i64)sz && cl.lt == Op::LtU && st->args[0] == cl.iv && !isCopy && sz == 1) {
        // Pointer-driven byte fill: for (p = dst; p < end; p++) *p = val
        dst0 = cl.init;
        ptrBound = true;
      } else {
        continue;
      }

      i64 constBytes = -1;
      if (!ptrBound && cl.init->op == Op::Const && cl.bound->op == Op::Const) {
        i64 n = cl.lt == Op::LtU ? (i64)((u64)cl.bound->imm - (u64)cl.init->imm) : cl.bound->imm - cl.init->imm;
        if (cl.lt == Op::LtS ? cl.bound->imm <= cl.init->imm : (u64)cl.bound->imm <= (u64)cl.init->imm)
          continue;
        if (n > 0 && n <= (1ll << 30))
          constBytes = n * (i64)sz;
      }
      Op memOp = isCopy ? Op::MemCopy : Op::MemSet;
      if (!wantMemOp(M, memOp, constBytes))
        continue;

      // For MemCopy, check whether dst and src are statically disjoint
      bool disjoint = true;
      if (isCopy) {
        Inst *od = addrObject(dst0), *os = addrObject(src0);
        disjoint = (od && os && (od->op != os->op || od->imm != os->imm)) || readOnlyObject(M, os);
        if (!disjoint && constBytes > 0) {
          i64 dd = 0, ds = 0;
          Inst *bd = addrBase(dst0, dd), *bs = addrBase(src0, ds);
          if (bd == bs && (dd + constBytes <= ds || ds + constBytes <= dd))
            disjoint = true;
        }
        if (!disjoint && M.size)
          continue;
      }

      Loc loc = st->loc;
      SmallVec<Inst*, 4> phiInits;
      for (Inst* p : phis)
        phiInits.push(p->args[pk]);
      if (disjoint) {
        // Replace loop body B with a single MemSet/MemCopy -> Br X,
        // keeping H's init < bound branch to guard n <= 0 cleanly.
        removeEdge(f, B, H);
        // Replace all phi uses in H with their preheader values
        for (u32 k = 0; k < phis.n; k++) {
          replace(phis[k], phiInits[k]);
          kill(phis[k]);
        }
        // Clear B's instructions (keep its terminator to rewrite to Br X)
        Inst* bt = B->term();
        for (Inst* i : B->insts)
          if (i != bt && !i->dead)
            kill(i);
        B->insts.clear();
        B->insts.push(bt);
        u32 at = 0;
        Inst* len = nullptr;
        Inst* bnd = mat(B, at, cl.bound, loc);
        Inst* dstStart = mat(B, at, dst0, loc);
        Inst* srcStart = isCopy ? mat(B, at, src0, loc) : nullptr;
        if (ptrBound) {
          len = mkInst(B, at++, Op::Sub, IT_W, loc, bnd, dstStart);
        } else {
          Inst* ini = isK(cl.init, 0) ? nullptr : mat(B, at, cl.init, loc);
          Inst* cnt = ini ? mkInst(B, at++, Op::Sub, IT_W, loc, bnd, ini) : bnd;
          if (sz == 1) {
            len = cnt;
          } else {
            Inst* sh = mkConst(B, at++, __builtin_ctz(sz), loc);
            len = mkInst(B, at++, Op::Shl, IT_W, loc, cnt, sh);
          }
          if (ini) {
            Inst* off = ini;
            if (sz != 1) {
              Inst* sh = mkConst(B, at++, __builtin_ctz(sz), loc);
              off = mkInst(B, at++, Op::Shl, IT_W, loc, ini, sh);
            }
            dstStart = mkInst(B, at++, Op::Add, IT_W, loc, dstStart, off);
            if (isCopy)
              srcStart = mkInst(B, at++, Op::Add, IT_W, loc, srcStart, off);
          }
        }
        if (isCopy)
          mkInst(B, at++, Op::MemCopy, IT_VOID, loc, dstStart, srcStart, len);
        else {
          Inst* val = mat(B, at, st->args[1], loc);
          mkInst(B, at++, Op::MemSet, IT_VOID, loc, dstStart, val, len);
        }
        // Redirect B -> X (adding phi args in X matching H -> X)
        u32 hx = 0;
        while (hx < X->preds.n && X->preds[hx] != H)
          hx++;
        bt->op = Op::Br;
        bt->tgt[0] = X;
        bt->tgt[1] = nullptr;
        B->succs.clear();
        B->succs.push(X);
        X->preds.push(B);
        for (Inst* i : X->insts)
          if (!i->dead && i->op == Op::Phi)
            addArg(i, i->args[hx]);
        f->cfgEpoch++;
        irEpoch++;
        any = true;
        progress = true;
        break;
      } else {
        // Runtime non-overlap guard on entry P -> G -> (Fast -> X | H)
        Block* G = f->newBlock();
        Block* Fast = f->newBlock();
        // Reroute P -> H to P -> G
        moveEdge(f, P, H, G);
        // Build guard in G
        u32 at = 0;
        Inst* bnd = mat(G, at, cl.bound, loc);
        Inst* ini = mat(G, at, cl.init, loc);
        Inst* dstStart = mat(G, at, dst0, loc);
        Inst* srcStart = mat(G, at, src0, loc);
        if (!isK(cl.init, 0)) {
          Inst* off = ini;
          if (sz != 1) {
            Inst* sh = mkConst(G, at++, __builtin_ctz(sz), loc);
            off = mkInst(G, at++, Op::Shl, IT_W, loc, ini, sh);
          }
          dstStart = mkInst(G, at++, Op::Add, IT_W, loc, dstStart, off);
          srcStart = mkInst(G, at++, Op::Add, IT_W, loc, srcStart, off);
        }
        Inst* cnt = isK(cl.init, 0) ? bnd : mkInst(G, at++, Op::Sub, IT_W, loc, bnd, ini);
        Inst* len = cnt;
        if (sz != 1) {
          Inst* sh = mkConst(G, at++, __builtin_ctz(sz), loc);
          len = mkInst(G, at++, Op::Shl, IT_W, loc, cnt, sh);
        }
        Inst* pos = mkInst(G, at++, cl.lt, IT_W, loc, ini, bnd);
        Inst* d1 = mkInst(G, at++, Op::Sub, IT_W, loc, dstStart, srcStart);
        Inst* d2 = mkInst(G, at++, Op::Sub, IT_W, loc, srcStart, dstStart);
        Inst* ok1 = mkInst(G, at++, Op::LeU, IT_W, loc, len, d1);
        Inst* ok2 = mkInst(G, at++, Op::LeU, IT_W, loc, len, d2);
        Inst* ok12 = mkInst(G, at++, Op::And, IT_W, loc, ok1, ok2);
        Inst* cond = mkInst(G, at++, Op::And, IT_W, loc, pos, ok12);
        Inst* gbr = mkInst(G, at++, Op::CondBr, IT_VOID, loc, cond);
        gbr->tgt[0] = Fast;
        gbr->tgt[1] = H;
        G->succs.push(Fast);
        G->succs.push(H);
        Fast->preds.push(G);
        // Re-add G as predecessor of H with the same phi values P had
        H->preds.push(G);
        for (u32 k = 0; k < phis.n; k++)
          addArg(phis[k], phiInits[k]);
        // Build Fast block: MemCopy -> Br X
        u32 fat = 0;
        mkInst(Fast, fat++, Op::MemCopy, IT_VOID, loc, dstStart, srcStart, len);
        Inst* fbr = mkInst(Fast, fat++, Op::Br, IT_VOID, loc);
        fbr->tgt[0] = X;
        Fast->succs.push(X);
        u32 hx = 0;
        while (hx < X->preds.n && X->preds[hx] != H)
          hx++;
        X->preds.push(Fast);
        for (Inst* i : X->insts)
          if (!i->dead && i->op == Op::Phi)
            addArg(i, i->args[hx]);
        H->rem = true;
        B->rem = true;
        f->cfgEpoch++;
        irEpoch++;
        any = true;
        progress = true;
        break;
      }
    }
  }
  return any;
}
