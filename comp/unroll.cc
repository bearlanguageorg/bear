// rivr - runtime unrolling of small loops with a remainder loop
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// A rotated loop counted by a constant step s (a power of two) up to an
// invariant bound n,
//   do { body(i); i += s } while (i < n)
// of a trip count unknown at compile time runs K copies of its body per
// test while K iterations remain, then the original loop for the rest
// (Davidson and Jinturkar, CC 1996; LLVM's UnrollRuntimeLoopRemainder, the
// epilog form), counted by m = tc >> log2 K, tc = ((n - i0 - 1) >> log2 s) + 1:
//   if (m) { u = 0; do { body(i); ...; body(i + (K - 1) s); i += K s } while (++u < m) }
//   if (i < n) do { body(i); i += s } while (i < n)
// A loop of several blocks (no inner loops, one exit at its test) is copied
// whole; values used after it leave through phis of a dedicated exit (LCSSA).
#include "fold.h"

namespace {

struct Unroller {
  IRModule& M;
  IRFunc* f;
  // header, latch, preheader, exit; the loop's blocks in reverse postorder
  Block *H = nullptr, *L = nullptr, *P = nullptr, *X = nullptr;
  Vec<Block*> body;
  Vec<u8> in;
  Inst *iv = nullptr, *inc = nullptr, *n = nullptr, *cmp = nullptr, *tc = nullptr;
  Inst *down = nullptr, *count = nullptr;  // countdown after the step and on entry, at the tested width
  u32 pk = 0, lk = 0, ops = 0;
  bool cont = true;  // the latch continues on a true condition
  bool grd = false;  // i0 < n on entry
  i64 step = 0;
  Op lt = Op::LtS;
  Loc loc;

  Unroller(IRModule& m, IRFunc* fn) : M(m), f(fn) {}

  bool dom(Block* a, Block* b) { return irDominates(f->domIdom, a, b); }
  bool inLoop(Inst* x) { return x->bb->id < in.n && in[x->bb->id]; }
  RIVR_NOINLINE bool addrOnly(Inst* x, u32 d = 0) const {
    if (d > 4 || x->ty != IT_W || (x->op != Op::Shl && x->op != Op::Add))
      return false;
    bool any = false;
    for (Inst* u : x->users) {
      if (u->dead || u->op == Op::DbgValue)
        continue;
      any = true;
      if ((u->op == Op::Load || u->op == Op::Store) && u->args[0] == x && (u->op == Op::Load || u->args[1] != x))
        continue;
      if (u->op == Op::Add && addrOnly(u, d + 1))
        continue;
      return false;
    }
    return any;
  }

  // the loop of header h and its counter: one preheader, one latch whose
  // test is the only exit, no inner loops, nothing a copy cannot repeat
  RIVR_NOINLINE bool analyze(Block* h) {
    if (h->rem || f->domOrder[h->id] < 0 || h == f->blocks[0])
      return false;
    CountedLoop cl;
    if (!irMatchSingleLatch(h, f->domOrder, f->domIdom, cl, true))
      return false;
    Inst* pt = cl.P->term();
    if (!pt || (pt->op != Op::Br && pt->op != Op::CondBr) || pt->tgt[0] == pt->tgt[1])
      return false;
    // the counter: i += s while i < n, or i -= 1 while 0 < i
    if (!irMatchLatchCounter(cl, true))
      return false;
    H = cl.H;
    L = cl.L;
    P = cl.P;
    X = cl.X;
    pk = cl.pk;
    lk = cl.lk;
    cont = cl.cont;
    cmp = cl.cmp;
    lt = cl.lt;
    inc = cl.inc;
    n = cl.bound;
    iv = cl.iv;
    step = cl.step;
    down = cl.down;
    count = nullptr;
    if (down) {
      if (down->ty != IT_W || step != -1 || !guarded(cl.init))
        return false;
    } else if (step <= 0 || step > 0xffff || (step & (step - 1)))
      return false;
    irLoopBody(f, H, L, in, &body, &f->rpo);
    if (inLoop(n))
      return false;
    ops = 0;
    for (Block* b : body) {
      if (b->rem)
        return false;
      for (Block* s : b->succs)
        if (in[s->id] ? (s == H ? b != L : f->domOrder[s->id] <= f->domOrder[b->id]) : b != L)
          return false;
      for (Block* p : b->preds)
        if (b != H && !in[p->id])
          return false;
      for (Inst* x : b->insts) {
        if (x->dead)
          continue;
        switch (x->op) {
        case Op::Call:
        case Op::CallInd:
        case Op::CallRes:
        case Op::Syscall:
        case Op::MemCopy:
        case Op::MemSet:
        case Op::Asm:
        case Op::Switch:
        case Op::JumpTable:
        case Op::CountSet:
        case Op::CountBr:
        case Op::Ret:
        case Op::Sp:
        case Op::Pc:
        case Op::Bsp:
        case Op::BuildError: return false;
        default: break;
        }
        if (isVecTy(x->ty) || (x->op >= Op::VLen && x->op <= Op::VSwap) || x->op == Op::VField)
          return false;
        ops += x->op != Op::Phi && x->op != Op::DbgValue && x->op != Op::Const &&
               !((M.features & FT_INDEXED) && addrOnly(x));
      }
    }
    return true;
  }

  // x depends on the counter within the loop
  RIVR_NOINLINE bool varies(Inst* x, u32 depth = 0) {
    if (x == iv)
      return true;
    if (!inLoop(x) || x->op == Op::Phi || x->op == Op::Load || depth > 8)
      return false;
    for (Inst* a : x->args)
      if (varies(a, depth + 1))
        return true;
    return false;
  }
  // the terms of address a's sum, constants and constant factors dropped
  RIVR_NOINLINE void terms(Inst* a, Vec<Inst*>& out, u32 depth = 0) {
    bool k = a->args.n == 2 && a->args[1]->op == Op::Const;
    if (a->op == Op::Const)
      return;
    if (depth < 8 && (a->op == Op::Add || a->op == Op::Sub)) {
      terms(a->args[0], out, depth + 1);
      terms(a->args[1], out, depth + 1);
    } else if (depth < 8 && k && (a->op == Op::Shl || a->op == Op::Mul))
      terms(a->args[0], out, depth + 1);
    else
      out.push(a);
  }
  // the address streams that scale the counter by an invariant: each copy
  // of the body takes a pointer of its own for them (no constant offset)
  RIVR_NOINLINE u32 streams() {
    Vec<Vec<u32>> keys;
    Vec<Inst*> ts;
    for (Block* b : body)
      for (Inst* x : b->insts) {
        if (x->dead || (x->op != Op::Load && x->op != Op::Store))
          continue;
        ts.clear();
        terms(x->args[0], ts);
        bool scaled = false;
        for (Inst* t : ts)
          for (u32 j = 0; j < 2 && (t->op == Op::Mul || t->op == Op::Shl) && t->args[1]->op != Op::Const; j++)
            scaled |= varies(t->args[j]) && !inLoop(t->args[j ^ 1]);
        if (!scaled)
          continue;
        Vec<u32> key;
        for (Inst* t : ts)
          key.push(t->id);
        msort(key, [](u32 p, u32 q) { return p < q; });
        bool seen = false;
        for (Vec<u32>& o : keys)
          if (o.n == key.n) {
            bool eq = true;
            for (u32 j = 0; j < key.n; j++)
              eq &= o[j] == key[j];
            seen |= eq;
          }
        if (!seen)
          keys.add() = std::move(key);
      }
    return keys.n;
  }

  static bool same(Inst* a, Inst* b) { return a == b || (a->op == Op::Const && b->op == Op::Const && a->imm == b->imm); }
  // c is entered only from d, but over back edges (an outer loop's header
  // entered from its guard): the values tested before stay
  bool onlyFrom(Block* c, Block* d) {
    for (Block* p : c->preds)
      if (p != d && !(f->domOrder[p->id] >= 0 && dom(c, p)))
        return false;
    return true;
  }
  // i + step cannot wrap while i < n
  RIVR_NOINLINE bool noWrap() {
    if (step == 1)
      return true;
    if (n->op != Op::Const)
      return false;
    u64 mask = M.wordBits >= 64 ? ~0ull : (1ull << M.wordBits) - 1;
    if (lt == Op::LtU)
      return ((u64)n->imm & mask) <= mask - (u64)(step - 1);
    i64 maxS = (i64)(mask >> 1);
    return n->imm <= maxS - (step - 1);
  }
  // exact trip count when both bounds are constants and i0 < n, else 0
  RIVR_NOINLINE u64 constTrips() {
    Inst* i0 = iv->args[pk];
    i64 ok = 0;
    if (down || i0->op != Op::Const || n->op != Op::Const || !foldBinary(lt, IT_W, i0->imm, n->imm, M.wordBits, ok) || !ok || !noWrap())
      return 0;
    u64 mask = M.wordBits >= 64 ? ~0ull : (1ull << M.wordBits) - 1;
    u64 d = ((u64)n->imm - (u64)i0->imm) & mask;
    return ((d - 1) >> log2u((u64)step)) + 1;
  }

  // i0 < n (0 < i0 for a countdown) holds on entry: a branch on it into H or a dominator of P, the
  // blocks between entered only from their dominator or over back edges
  RIVR_NOINLINE bool guarded(Inst* i0) {
    if (constTrips())
      return true;
    for (Block *c = H, *d = P;; c = d, d = f->blocks[(u32)f->domIdom[d->id]]) {
      Inst* t = d->term();
      if (c != H && !onlyFrom(c, d))
        t = nullptr;
      Inst* q = t && t->op == Op::CondBr && t->tgt[0] != t->tgt[1] ? t->args[0] : nullptr;
      if (!q || q->imm || q->args.n != 2) {
        if (!d->id)
          return false;
        continue;
      }
      bool less = q->op == lt && t->tgt[0] == c;
      bool le = q->op == (lt == Op::LtS ? Op::LeS : Op::LeU) && t->tgt[1] == c;
      if (less || le) {
        Inst *a = q->args[le], *b = q->args[less];
        if (!down && same(a, i0) && same(b, n))
          return true;
        // A positive countdown cannot wrap. Match any extension on both tests.
        if (down && same(a, n)) {
          bool match = down == inc ? same(b, i0)
                                   : b->op == down->op && b->imm == down->imm && same(b->args[0], i0);
          if (match) {
            count = b;
            return true;
          }
        }
      }
      if (!d->id)
        return false;
    }
  }

  Inst* make(Block* b, Op op, u8 ty, Inst* a = nullptr, Inst* c = nullptr, Inst* d = nullptr) {
    return f->emitEnd(b, op, ty, loc, a, c, d);
  }
  // x, made last in b, moved before b's terminator
  RIVR_NOINLINE static Inst* before(Block* b, Inst* x) {
    b->insts.pop();
    b->insts.insert(b->insts.n - 1, x);
    return x;
  }
  Inst* k(Block* b, i64 v) { return f->emitConstEnd(b, canonW(v, M.wordBits), IT_W, loc); }
  RIVR_NOINLINE Inst* clone(Inst* i, Block* b) {
    Inst* c = make(b, i->op, i->ty);
    c->size = i->size;
    c->sign = i->sign;
    c->vol = i->vol;
    c->ptr = i->ptr;
    c->tc = i->tc;
    c->aux = i->aux;
    c->loc = i->loc;
    if (hasTgt(i->op)) {
      c->tgt[0] = i->tgt[0];
      c->tgt[1] = i->tgt[1];
    } else
      c->imm = i->imm;
    return c;
  }
  RIVR_NOINLINE Block* block(u32& at) {
    Block* b = f->newBlock(true, false);
    b->id = f->blocks.n;
    f->blocks.insert(at++, b);
    f->cfgEpoch++;
    return b;
  }
  RIVR_NOINLINE void edge(Block* a, Block* b) {
    a->succs.push(b);
    b->preds.push(a);
  }
  RIVR_NOINLINE void br(Block* a, Block* t) {
    Inst* x = make(a, Op::Br, IT_VOID);
    x->tgt[0] = t;
    edge(a, t);
  }
  RIVR_NOINLINE void condbr(Block* a, Inst* c, Block* t, Block* e) {
    Inst* x = make(a, Op::CondBr, IT_VOID, c);
    x->tgt[0] = t;
    x->tgt[1] = e;
    edge(a, t);
    edge(a, e);
  }
  RIVR_NOINLINE static void replace(SmallVec<Block*, 2>& v, Block* from, Block* to) {
    for (Block*& b : v)
      if (b == from) {
        b = to;
        return;
      }
  }

  // the unrolled loop's steps: the trip count ceil((n - i0) / s) over K
  // (0 unless i0 < n), without overflow for every n - i0
  RIVR_NOINLINE Inst* steps(Block* b, u32 K) {
    Inst *i0 = iv->args[pk], *d = make(b, Op::Sub, IT_W, n, i0);
    if (step > 1) {
      Inst* q = make(b, Op::ShrL, IT_W, make(b, Op::Sub, IT_W, d, k(b, 1)), k(b, log2u((u64)step)));
      d = make(b, Op::Add, IT_W, q, k(b, 1));
    }
    tc = d;
    Inst* m = make(b, Op::ShrL, IT_W, d, k(b, log2u(K)));
    if (!grd)
      m = make(b, Op::And, IT_W, m, make(b, Op::Neg, IT_W, make(b, lt, IT_W, i0, n)));
    return m;
  }

  // Whether header phi p is an associative reduction that can be split across
  // K independent accumulators (integer Add/Xor/Or/And, or FP FAdd/FMul/FMA
  // under -fassociative-math).
  RIVR_NOINLINE bool reductionOp(Inst* p, Op& comb) {
    if (p == iv)
      return false;
    Inst* acc = p->args[lk];
    if (!acc || acc->dead || !inLoop(acc) || acc->ty != p->ty || !dom(acc->bb, L))
      return false;
    if (p->ty == IT_W && (acc->op == Op::Add || acc->op == Op::Xor || acc->op == Op::Or || acc->op == Op::And)) {
      comb = acc->op;
    } else if (M.assoc && (p->ty == IT_F32 || p->ty == IT_F64)) {
      if (acc->op == Op::FAdd || acc->op == Op::FMul)
        comb = acc->op;
      else if (acc->op == Op::FMA && acc->args.n == 3 && acc->args[2] == p && acc->args[0] != p && acc->args[1] != p)
        comb = Op::FAdd;
      else
        return false;
    } else {
      return false;
    }
    u32 occ = 0;
    for (Inst* a : acc->args)
      occ += a == p;
    if (occ != 1)
      return false;
    for (Inst* u : p->users)
      if (!u->dead && u->op != Op::DbgValue && u != acc)
        return false;
    for (Inst* u : acc->users)
      if (!u->dead && u->op != Op::DbgValue && inLoop(u) && u != p)
        return false;
    return true;
  }

  RIVR_NOINLINE Inst* identityConst(Block* b, u8 ty, Op comb) {
    Inst* c = before(b, make(b, Op::Const, ty));
    if (comb == Op::And)
      c->imm = canonW(-1, M.wordBits);
    else if (comb == Op::FMul)
      c->imm = ty == IT_F32 ? 0x3f800000ll : 0x3ff0000000000000ll;
    else
      c->imm = 0;
    return c;
  }

  RIVR_NOINLINE Inst* combineTree(Block* b, Op comb, u8 ty, const Vec<Inst*>& vals, bool atTop) {
    Vec<Inst*> cur;
    for (Inst* v : vals)
      cur.push(v);
    u32 ins = 0;
    if (atTop)
      while (ins < b->insts.n && b->insts[ins]->op == Op::Phi)
        ins++;
    while (cur.n > 1) {
      Vec<Inst*> next;
      for (u32 i = 0; i + 1 < cur.n; i += 2) {
        Inst* m = make(b, comb, ty, cur[i], cur[i + 1]);
        if (atTop) {
          b->insts.pop();
          b->insts.insert(ins++, m);
        } else {
          before(b, m);
        }
        next.push(m);
      }
      if (cur.n & 1)
        next.push(cur.back());
      cur = std::move(next);
    }
    return cur[0];
  }

  RIVR_NOINLINE void findReductions(const Vec<Inst*>& hphis, u32 K, i32 room, Vec<Op>& redOp) {
    redOp.assign(hphis.n, Op::Const);
    u32 nSplit = 0, nInt = 0;
    for (u32 q = 0; q < hphis.n && nSplit < 2; q++) {
      Op comb = Op::Const;
      if (!reductionOp(hphis[q], comb))
        continue;
      if (hphis[q]->ty == IT_W) {
        if ((i32)((nInt + 1) * (K - 1)) > room)
          continue;
        nInt++;
      }
      redOp[q] = comb;
      nSplit++;
    }
  }

  RIVR_NOINLINE void transform(u32 K, i32 room) {
    loc = L->term()->loc;
    grd = !down && guarded(iv->args[pk]) && noWrap();
    if (down)
      cmp->op = cont ? Op::Ne : Op::Eq;  // nonnegative even on the last step
    // constants move to P: shared by the copies, no exit phis (operands
    // such as a vector length stay constants)
    for (Block* b : body)
      for (u32 k = 0; k < b->insts.n;) {
        Inst* c = b->insts[k];
        if (c->dead || c->op != Op::Const) {
          k++;
          continue;
        }
        b->insts.erase(k);
        c->bb = P;
        P->insts.insert(P->insts.n - 1, c);
      }
    u32 at = 0;
    while (f->blocks[at] != L)
      at++;
    at++;
    // the exit X gets a block of its own, with phis of the loop's values used after it
    Block* XE = block(at);
    Inst* lt0 = L->term();
    lt0->tgt[cont ? 1 : 0] = XE;
    replace(L->succs, X, XE);
    replace(X->preds, L, XE);
    XE->preds.push(L);
    {
      Inst* j = make(XE, Op::Br, IT_VOID);
      j->tgt[0] = X;
      XE->succs.push(X);
    }
    Vec<Inst*> outs, xphis, users;
    for (Block* b : body)
      for (Inst* v : b->insts) {
        if (v->dead || v == b->term())
          continue;
        users.clear();
        bool realOut = false;
        for (Inst* u : v->users)
          if (!inLoop(u)) {
            realOut |= u->op != Op::DbgValue;
            bool seen = false;
            for (Inst* w : users)
              seen |= w == u;
            if (!seen)
              users.push(u);
          }
        if (!realOut) {
          for (Inst* u : users)
            clearDbg(u);
          continue;
        }
        Inst* p = make(XE, Op::Phi, v->ty);
        XE->insts.pop();
        XE->insts.insert(0, p);
        addArg(p, v);
        for (Inst* u : users) {
          for (Inst*& a : u->args)
            if (a == v) {
              a = p;
              p->users.push(u);
            }
          for (u32 q = v->users.n; q-- > 0;)
            if (v->users[q] == u)
              v->users.erase(q);
        }
        outs.push(v);
        xphis.push(p);
      }

    // the entry test, K copies of the loop counted by u up to m, the test
    // for a remainder and its preheader RJ joining both ways into the loop
    at = 0;
    while (f->blocks[at] != H)
      at++;
    Block* PE = block(at);
    // A countdown supplies the remaining trip count directly: enter and repeat while K - 1 < count.
    Inst *m = down ? count : steps(PE, K), *zero = down ? nullptr : k(PE, 0);
    Inst* limit = down ? k(PE, K - 1) : zero;
    Inst* enter = make(PE, Op::LtU, IT_W, limit, m);
    Inst* pt = P->term();
    for (u32 q = 0; q < countof(pt->tgt); q++)
      if (pt->tgt[q] == H)
        pt->tgt[q] = PE;
    replace(P->succs, H, PE);
    PE->preds.push(P);

    Vec<Inst*> hphis, map, hv, phis0;
    for (Inst* x : H->insts)
      if (!x->dead && x->op == Op::Phi)
        hphis.push(x);
    Vec<Op> redOp;
    findReductions(hphis, K, room, redOp);
    Vec<Vec<Inst*>> accPhis, accFin;
    accPhis.resize(hphis.n);
    accFin.resize(hphis.n);
    Vec<Block*> cb;
    Vec<u32> idx;
    idx.resize(f->blocks.n);
    for (u32 q = 0; q < body.n; q++)
      idx[body[q]->id] = q;
    auto mapped = [&](Inst* a) { return inLoop(a) && a->id < map.n && map[a->id] ? map[a->id] : a; };
    Block *H0 = nullptr, *prevL = nullptr;
    Inst* u = nullptr;
    for (u32 j = 0; j < K; j++) {
      hv.clear();
      for (u32 q = 0; q < hphis.n; q++)
        hv.push(j && redOp[q] == Op::Const ? mapped(hphis[q]->args[lk]) : nullptr);
      cb.clear();
      for (u32 q = 0; q < body.n; q++)
        cb.push(block(at));
      H0 = j ? H0 : cb[0];
      for (u32 q = 0; q < hphis.n; q++) {
        Inst* x = hphis[q];
        map.resize(f->nextId + 1);
        if (!j) {
          if (redOp[q] != Op::Const) {
            for (u32 r = 0; r < K; r++)
              accPhis[q].push(make(H0, Op::Phi, x->ty));
            phis0.push(accPhis[q][0]);
          } else {
            phis0.push(make(H0, Op::Phi, x->ty));
          }
        }
        map[x->id] = redOp[q] != Op::Const ? accPhis[q][j] : (j ? hv[q] : phis0[q]);
      }
      if (!j && !down)
        u = make(H0, Op::Phi, IT_W);
      for (u32 b = 0; b < body.n; b++)
        for (Inst* x : body[b]->insts) {
          if (x->dead || (body[b] == H && x->op == Op::Phi) || x == lt0)
            continue;
          Inst* c = clone(x, cb[b]);
          map.resize(f->nextId);
          map[x->id] = c;
        }
      for (u32 b = 0; b < body.n; b++) {
        Block* o = body[b];
        for (Inst* x : o->insts) {
          if (x->dead || (o == H && x->op == Op::Phi) || x == lt0)
            continue;
          Inst* c = map[x->id];
          for (Inst* a : x->args)
            addArg(c, mapped(a));
          if (hasTgt(c->op))
            for (u32 t = 0; t < countof(c->tgt); t++)
              if (c->tgt[t])
                c->tgt[t] = cb[idx[c->tgt[t]->id]];
        }
        if (o != H)
          for (Block* p : o->preds)
            cb[b]->preds.push(cb[idx[p->id]]);
        if (o != L)
          for (Block* s : o->succs)
            cb[b]->succs.push(cb[idx[s->id]]);
      }
      for (u32 q = 0; q < hphis.n; q++)
        if (redOp[q] != Op::Const)
          accFin[q].push(mapped(hphis[q]->args[lk]));
      if (prevL)
        br(prevL, cb[0]);
      prevL = cb[idx[L->id]];
    }
    // guarded ascending loops run the remainder tc mod K times, counted by a counter
    // of its own after a test of that count (the guard of counted loops)
    Block *R = block(at), *RJ = block(at), *RH = grd ? block(at) : nullptr;
    Inst* u1 = down ? nullptr : make(prevL, Op::Add, IT_W, u, k(prevL, 1));
    Inst* more = down ? make(prevL, Op::LtU, IT_W, limit, mapped(down)) : make(prevL, Op::LtU, IT_W, u1, m);
    condbr(prevL, more, H0, R);
    condbr(PE, enter, H0, RJ);
    // closed-form exit value of the counted IV after m unrolled iterations
    Inst* iExit = nullptr;
    u32 sh = step > 1 ? log2u(K) + log2u((u64)step) : 0;
    if (!down && !inc->imm && sh < M.wordBits) {
      Inst* delta = step == 1 ? make(R, Op::And, IT_W, tc, k(R, -(i64)K))
                              : make(R, Op::Shl, IT_W, m, k(R, sh));
      iExit = make(R, Op::Add, IT_W, iv->args[pk], delta);
    }
    if (grd)
      br(R, RJ);
    else if (iExit)
      condbr(R, make(R, lt, IT_W, iExit, n), RJ, XE);
    else if (cont)
      condbr(R, mapped(cmp), RJ, XE);
    else
      condbr(R, mapped(cmp), XE, RJ);
    if (u)
      for (Block* p : H0->preds)
        addArg(u, p == PE ? zero : u1);
    // a loop value after the loop from PE (only where i0 < n fails: never)
    Vec<Inst*> none;
    for (Inst* v : outs) {
      Inst* z = v->bb == H && v->op == Op::Phi ? v->args[pk] : make(PE, Op::Const, v->ty);
      if (z->bb == PE) {
        PE->insts.pop();
        PE->insts.insert(PE->insts.n - 1, z);
      }
      none.push(z);
    }
    Vec<Inst*> redComb;
    redComb.assign(f->nextId, nullptr);
    if (iExit)
      redComb[inc->id] = iExit;
    for (u32 q = 0; q < hphis.n; q++) {
      Inst *x = hphis[q], *init = x->args[pk], *fin = nullptr;
      if (redOp[q] != Op::Const) {
        Inst* id = identityConst(PE, x->ty, redOp[q]);
        for (u32 j = 0; j < K; j++)
          for (Block* p : H0->preds)
            addArg(accPhis[q][j], p == PE ? (j ? id : init) : accFin[q][j]);
        fin = combineTree(R, redOp[q], x->ty, accFin[q], false);
        redComb[x->args[lk]->id] = fin;
      } else {
        fin = mapped(x->args[lk]);
        for (Block* p : H0->preds)
          addArg(phis0[q], p == PE ? init : fin);
        if (x == iv && iExit)
          fin = iExit;
      }
      Inst* r = make(RJ, Op::Phi, x->ty);
      for (Block* p : RJ->preds)
        addArg(r, p == PE ? init : fin);
      removeUser(init, x);
      x->args[pk] = r;
      r->users.push(x);
    }
    for (u32 j = 0; j < outs.n; j++) {
      Inst* v = outs[j]->id < redComb.n && redComb[outs[j]->id] ? redComb[outs[j]->id] : mapped(outs[j]);
      if (grd) {
        Inst* r = make(RJ, Op::Phi, v->ty);
        for (Block* p : RJ->preds)
          addArg(r, p == PE ? none[j] : v);
        v = r;
      }
      outs[j] = v;
    }
    Block* RL = RJ;
    Inst* r = nullptr;
    if (grd) {
      Inst* km = before(PE, k(PE, K - 1));
      r = before(PE, make(PE, Op::And, IT_W, tc, km));
      condbr(RJ, make(RJ, Op::LtU, IT_W, zero, r), RH, XE);
      RL = RH;
    }
    br(RL, H);
    H->preds.pop();
    H->preds[pk] = RL;
    if (r) {
      Inst* v = make(H, Op::Phi, IT_W);
      H->insts.pop();
      H->insts.insert(0, v);
      Inst* lt0 = L->term();
      Inst* one = before(L, k(L, 1));
      Inst* v1 = before(L, make(L, Op::Add, IT_W, v, one));
      Inst* c = before(L, make(L, cont ? Op::LtU : Op::LeU, IT_W, cont ? v1 : r, cont ? r : v1));
      for (Block* p : H->preds)
        addArg(v, p == L ? v1 : zero);
      removeUser(lt0->args[0], lt0);
      lt0->args[0] = c;
      c->users.push(lt0);
    }
    for (u32 j = 0; j < outs.n; j++)
      addArg(xphis[j], outs[j]);
    for (Block* b : body)
      b->rem = true;
  }

  // exact in-place unrolling when the trip count is a known multiple of K:
  // no entry guard, remainder loop, or extra counter
  RIVR_NOINLINE void transformExact(u32 K, i32 room) {
    loc = L->term()->loc;
    for (Block* b : body)
      for (u32 k = 0; k < b->insts.n;) {
        Inst* c = b->insts[k];
        if (c->dead || c->op != Op::Const) {
          k++;
          continue;
        }
        b->insts.erase(k);
        c->bb = P;
        P->insts.insert(P->insts.n - 1, c);
      }
    Vec<Inst*> outs;
    Vec<Vec<Inst*>> outUsers;
    for (Block* b : body)
      for (Inst* v : b->insts) {
        if (v->dead || v == b->term())
          continue;
        Vec<Inst*> users;
        for (Inst* u : v->users)
          if (!inLoop(u)) {
            bool seen = false;
            for (Inst* w : users)
              seen |= w == u;
            if (!seen)
              users.push(u);
          }
        if (users.n) {
          outs.push(v);
          outUsers.add() = std::move(users);
        }
      }
    u32 at = 0;
    while (f->blocks[at] != L)
      at++;
    at++;
    Vec<u32> idx;
    idx.resize(f->blocks.n);
    for (u32 q = 0; q < body.n; q++)
      idx[body[q]->id] = q;
    Vec<Inst*> hphis, map, hv;
    for (Inst* x : H->insts)
      if (!x->dead && x->op == Op::Phi)
        hphis.push(x);
    Vec<Op> redOp;
    if (X->preds.n == 1)
      findReductions(hphis, K, room, redOp);
    else
      redOp.assign(hphis.n, Op::Const);
    Vec<Vec<Inst*>> accPhis, accFin;
    Vec<Inst*> accIds;
    accPhis.resize(hphis.n);
    accFin.resize(hphis.n);
    accIds.assign(hphis.n, nullptr);
    for (u32 q = 0; q < hphis.n; q++)
      if (redOp[q] != Op::Const) {
        Inst* x = hphis[q];
        accIds[q] = identityConst(P, x->ty, redOp[q]);
        accPhis[q].push(x);
        accFin[q].push(x->args[lk]);
        for (u32 r = 1; r < K; r++) {
          Inst* np = make(H, Op::Phi, x->ty);
          H->insts.pop();
          H->insts.insert(0, np);
          accPhis[q].push(np);
        }
      }
    map.resize(f->nextId);
    for (Block* b : body)
      for (Inst* x : b->insts)
        if (!x->dead)
          map[x->id] = x;
    auto mapped = [&](Inst* a) { return inLoop(a) && a->id < map.n && map[a->id] ? map[a->id] : a; };
    Inst* lt0 = L->term();
    removeUser(lt0->args[0], lt0);
    lt0->args.clear();
    lt0->dead = true;
    L->insts.pop();
    L->succs.clear();
    Block *prevL = L, *firstCb = nullptr;
    Vec<Block*> cb;
    for (u32 j = 1; j < K; j++) {
      hv.clear();
      for (u32 q = 0; q < hphis.n; q++)
        hv.push(redOp[q] == Op::Const ? mapped(hphis[q]->args[lk]) : accPhis[q][j]);
      cb.clear();
      for (u32 q = 0; q < body.n; q++) {
        Block* nb = block(at);
        nb->rem = true;
        cb.push(nb);
      }
      for (u32 q = 0; q < hphis.n; q++) {
        map.resize(f->nextId);
        map[hphis[q]->id] = hv[q];
      }
      for (u32 b = 0; b < body.n; b++)
        for (Inst* x : body[b]->insts) {
          if (x->dead || (body[b] == H && x->op == Op::Phi))
            continue;
          Inst* c = clone(x, cb[b]);
          map.resize(f->nextId);
          map[x->id] = c;
        }
      for (u32 b = 0; b < body.n; b++) {
        Block* o = body[b];
        for (Inst* x : o->insts) {
          if (x->dead || (o == H && x->op == Op::Phi))
            continue;
          Inst* c = map[x->id];
          for (Inst* a : x->args)
            addArg(c, mapped(a));
          if (hasTgt(c->op))
            for (u32 t = 0; t < countof(c->tgt); t++)
              if (c->tgt[t])
                c->tgt[t] = cb[idx[c->tgt[t]->id]];
        }
        if (o != H)
          for (Block* p : o->preds)
            cb[b]->preds.push(cb[idx[p->id]]);
        if (o != L)
          for (Block* s : o->succs)
            cb[b]->succs.push(cb[idx[s->id]]);
      }
      for (u32 q = 0; q < hphis.n; q++)
        if (redOp[q] != Op::Const)
          accFin[q].push(mapped(hphis[q]->args[lk]));
      if (prevL == L)
        firstCb = cb[0];
      else
        br(prevL, cb[0]);
      prevL = cb[idx[L->id]];
    }
    br(L, firstCb);
    Inst* nt = make(prevL, Op::CondBr, IT_VOID, mapped(cmp));
    nt->tgt[0] = cont ? H : X;
    nt->tgt[1] = cont ? X : H;
    prevL->succs.push(nt->tgt[0]);
    prevL->succs.push(nt->tgt[1]);
    replace(H->preds, L, prevL);
    replace(X->preds, L, prevL);
    Vec<Inst*> redComb;
    redComb.assign(f->nextId, nullptr);
    for (u32 q = 0; q < hphis.n; q++) {
      Inst* x = hphis[q];
      if (redOp[q] != Op::Const) {
        for (u32 j = 1; j < K; j++)
          for (u32 pi = 0; pi < H->preds.n; pi++)
            addArg(accPhis[q][j], pi == pk ? accIds[q] : accFin[q][j]);
        for (Inst* ov : outs)
          if (ov == x->args[lk]) {
            redComb[ov->id] = combineTree(X, redOp[q], x->ty, accFin[q], true);
            break;
          }
        continue;
      }
      Inst *old = x->args[lk], *nv = mapped(old);
      if (nv != old) {
        removeUser(old, x);
        x->args[lk] = nv;
        nv->users.push(x);
      }
    }
    for (u32 q = 0; q < outs.n; q++) {
      Inst *v = outs[q], *nv = v->id < redComb.n && redComb[v->id] ? redComb[v->id] : mapped(v);
      if (nv == v)
        continue;
      for (Inst* u : outUsers[q]) {
        for (Inst*& a : u->args)
          if (a == v) {
            a = nv;
            nv->users.push(u);
          }
        for (u32 k = v->users.n; k-- > 0;)
          if (v->users[k] == u)
            v->users.erase(k);
      }
    }
    for (Block* b : body)
      b->rem = true;
  }
};

}  // namespace

// loops of at most UNROLL_BODY operations, by the factor halved while the
// copies exceed UNROLL_OPS operations or their pointers the registers left
// (Davidson and Jinturkar: unrolling bounded by register pressure); loops of
// a known constant trip count divisible by K need no remainder and allow a
// larger body. A count register that counts for free at the latch (CL_LATCH)
// leaves a test nothing to save: only those are unrolled, for what their
// copies share
const u32 UNROLL_BODY = 16, UNROLL_OPS = 64, UNROLL_CONST_BODY = 48, UNROLL_CONST_OPS = 192;

bool unrollRuntime(IRModule& m, IRFunc* f) {
  if (m.unroll < 2 || m.size || m.level < 2)
    return false;
  Vec<Block*> heads;
  for (u32 k = 1; k < f->blocks.n; k++) {
    Block* b = f->blocks[k];
    if (b->reachable && !b->rem && b->preds.n == 2)
      heads.push(b);
  }
  if (!heads.n)
    return false;
  bool any = false, stale = true, free = (m.features & FT_CLOOP) && (m.cloop & CL_LATCH);
  Unroller u(m, f);
  for (Block* h : heads) {
    if (!h->reachable || h->rem || h->preds.n != 2)
      continue;
    if (stale) {
      ensureDominators(f);
      stale = false;
    }
    if (!u.analyze(h))
      continue;
    u64 ctc = u.constTrips();
    bool exact = ctc >= 2 && u.ops <= UNROLL_CONST_BODY;
    if (!exact && (free || u.ops > UNROLL_BODY))
      continue;
    u32 maxOps = exact ? UNROLL_CONST_OPS : UNROLL_OPS;
    u32 K = m.unroll;
    if (!exact && !u.down)
      if (Inst* i0 = u.iv->args[u.pk]; i0->op == Op::Const && i0->imm == 0) {
        i64 bound = -1;
        if ((u.n->op == Op::RemS || u.n->op == Op::RemU) && u.n->args[1]->op == Op::Const && u.n->args[1]->imm > 0)
          bound = u.n->args[1]->imm - 1;
        else if (u.n->op == Op::And && u.n->args[1]->op == Op::Const && u.n->args[1]->imm >= 0)
          bound = u.n->args[1]->imm;
        if (bound >= 0) {
          u64 trips = bound ? ((u64)bound + (u64)u.step - 1) / (u64)u.step : 0;
          while (K >= 2 && trips < 2 * (u64)K)
            K /= 2;
          if (K < 2)
            continue;
        }
      }
    while (K > 2 && K * u.ops > maxOps)
      K /= 2;
    if (exact) {
      while (K >= 2 && (ctc < K || (ctc % K) != 0))
        K /= 2;
      if (K < 2) {
        if (free || u.ops > UNROLL_BODY)
          continue;
        exact = false;
        K = m.unroll;
        while (K > 2 && K * u.ops > UNROLL_OPS)
          K /= 2;
      }
    }
    u32 rs = u.streams();
    i32 room = (i32)m.addr.intRegs - loopValues(f, u.in, (m.features & FT_INDEXED) != 0, false);
    if (rs) {
      while (K >= 2 && (i32)((K - 1) * rs) > room)
        K /= 2;
      if (K < 2)
        continue;
    } else if (room < -2) {
      continue;
    }
    if (exact && ctc >= K && !(ctc % K))
      u.transformExact(K, room);
    else if (u.ops <= UNROLL_BODY)
      u.transform(K, room);
    else
      continue;
    f->cfgEpoch++;
    any = stale = true;
  }
  return any;
}
