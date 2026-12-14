// rivr - in-out pointer argument promotion: copy-in/copy-out (value-result)
// instead of a pointer to the caller's variable
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// A pointer parameter of a function g that g only loads from and stores
// to, one scalar at offset 0, becomes the value (copied in) and an extra
// result (copied out) when every call passes a stack slot of its caller
// that is otherwise only loaded and stored the same way: then no other
// pointer reaches that memory during the call, and value-result passing
// (Ada's in out) is equivalent to the reference. The read-only case is
// LLVM's ArgumentPromotion and GCC's IPA-SRA; writing back needs several
// results. g must be private and its address never taken, so its calls
// are all known; its new signature is rivr's own, the results each in a
// register (else g stays). In g the value goes to a local slot and every
// return also returns the slot's value; the callers load their slot before
// the call and store the result back after it. The usual slot promotion
// then keeps both in registers.
#include "abi.h"

namespace {

struct Promoter {
  IRModule& M;
  Vec<Vec<Vec<Inst*>>> fnSlots;
  explicit Promoter(IRModule& m) : M(m) {}

  Inst* make(IRFunc* f, Block* b, Op op, u8 ty, Loc loc) { return f->newInst(op, ty, b, loc); }
  static void setArg(Inst* i, u32 k, Inst* v) {
    removeUser(i->args[k], i);
    i->args[k] = v;
    v->users.push(i);
    irEpoch++;
  }

  // the access a value of: its IR type and bytes, one for all uses
  struct Acc {
    u8 ty = IT_VOID;
    u8 size = 0;
  };
  static bool access(Inst* u, Inst* p, Acc& a) {
    u8 ty, size;
    if (u->op == Op::Load && u->args[0] == p && !u->vol) {
      ty = u->ty;
      size = u->size;
    } else if (u->op == Op::Store && u->args[0] == p && u->args[1] != p && !u->vol) {
      ty = u->args[1]->ty;
      size = u->size;
    } else
      return false;
    if (isVecTy(ty) || ty == IT_F16)
      return false;
    if (a.ty == IT_VOID) {
      a.ty = ty;
      a.size = size;
      return true;
    }
    return a.ty == ty && a.size == size;
  }

  // the scalar a parameter of g points to, if g only loads and stores it
  bool param(IRFunc* g, Inst* arg, Acc& a) {
    for (Inst* u : arg->users)
      if (u->op != Op::DbgValue && !access(u, arg, a))
        return false;
    return a.ty != IT_VOID;
  }
  // a caller's slot passed as argument k of call c: only loaded and stored
  // like a, else argument k of calls of g (all promoted alike), and no
  // other argument of them
  bool slotArg(IRFunc* f, Inst* c, u32 k, const Acc& a) {
    Inst* s = c->args[k];
    if (s->op != Op::Slot || f->slots[(u32)s->imm].size < a.size)
      return false;
    Acc ca = a;
    for (Inst* x : fnSlots[f->index][(u32)s->imm]) {
      if (x->dead)
        continue;
      for (Inst* u : x->users) {
        if (u->op == Op::DbgValue || access(u, x, ca))
          continue;
        if (u->op != Op::Call || u->imm != c->imm || u->args.n <= k || u->args[k] != x)
          return false;
        for (u32 j = 0; j < u->args.n; j++)
          if (j != k && (u->args[j] == x || (u->args[j]->op == Op::Slot && u->args[j]->imm == s->imm)))
            return false;
      }
    }
    return true;
  }

  bool run(u32 firstNew) {
    u32 nf = M.funcs.n;
    // functions whose address is taken: as values in code or data
    Vec<u8> taken;
    taken.assign(nf, 0);
    for (IRFunc* f : M.funcs)
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && i->op == Op::Func)
            taken[(u32)i->imm] = 1;
    for (Global& gl : M.globals)
      for (GlobalRef& r : gl.refs)
        if (r.func)
          taken[r.index] = 1;
    // the calls of each function, with their callers, and each function's slots
    Vec<Vec<Site>> calls;
    calls.resize(nf);
    fnSlots.resize(nf);
    for (IRFunc* f : M.funcs) {
      fnSlots[f->index].resize(f->slots.n);
      for (Block* b : f->blocks)
        for (Inst* i : b->insts) {
          if (i->dead)
            continue;
          if (i->op == Op::Call)
            calls[(u32)i->imm].push(Site{i, f});
          else if (i->op == Op::Slot)
            fnSlots[f->index][(u32)i->imm].push(i);
        }
    }
    Vec<u8> dirty;
    dirty.assign(nf, 0);
    bool any = false;
    for (IRFunc* g : M.funcs) {
      if (g->exported || taken[g->index] || g->sret || !calls[g->index].n)
        continue;
      bool trimmed = g->index >= firstNew && trimArgs(g, calls[g->index]);
      if (promote(g, calls[g->index]) || trimmed) {
        any = true;
        dirty[g->index] = 1;
        for (const Site& site : calls[g->index])
          dirty[site.f->index] = 1;
      }
    }
    if (any)
      for (IRFunc* f : M.funcs)
        if (dirty[f->index])
          irCleanup(f);
    return any;
  }

  struct Site {
    Inst* c;
    IRFunc* f;
  };
  // Specialization can leave holes in the parameter list. Reclassify
  // the surviving IR pieces together, including any moved off the stack.
  bool trimArgs(IRFunc* g, const Vec<Site>& cs) {
    if (!g->blocks.n || !g->nparams || g->abi.pop)
      return false;
    for (const Site& site : cs)
      if (site.c->args.n != g->nparams)
        return false;
    Vec<u32> map;
    map.assign(g->nparams, ~0u);
    for (Block* b : g->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Arg)
          map[(u32)i->imm] = 0;
    Vec<AbiArg> ps;
    for (u32 k = 0; k < g->nparams; k++)
      if (map[k] != ~0u) {
        map[k] = ps.n;
        ps.add().ty = g->paramTy[k];
      }
    if (ps.n == g->nparams)
      return false;
    AbiSig sig;
    abiSignature(M, ps, AbiArg{}, sig);
    if (sig.sret || sig.pop || sig.params.n != ps.n)
      return false;
    for (u32 k = 0; k < ps.n; k++)
      if (sig.params[k].pieces.n != 1 || sig.params[k].pieces[0].ty != ps[k].ty)
        return false;
    for (Block* b : g->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Arg)
          i->imm = map[(u32)i->imm];
    for (const Site& site : cs) {
      Inst* c = site.c;
      for (u32 k = 0; k < map.n; k++)
        if (map[k] == ~0u)
          removeUser(c->args[k], c);
        else
          c->args[map[k]] = c->args[k];
      c->args.resize(ps.n);
    }
    g->nparams = ps.n;
    g->paramTy.resize(ps.n);
    for (u32 k = 0; k < ps.n; k++)
      g->paramTy[k] = ps[k].ty;
    g->abi.locs = std::move(sig.locs);
    g->abi.locFirst = std::move(sig.locFirst);
    g->abi.argStack = sig.argStack;
    return true;
  }

  bool promote(IRFunc* g, const Vec<Site>& cs) {
    // the parameters and their accesses, the returns
    Vec<Inst*> args, rets;
    args.assign(g->nparams, nullptr);
    for (Block* b : g->blocks)
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (i->op == Op::Arg)
          args[(u32)i->imm] = i;
        if (i->op == Op::Ret && i->imm != RET_NEVER)
          rets.push(i);
      }
    if (!rets.n)
      return false;
    u32 old = rets[0]->args.n;
    for (Inst* r : rets)
      if (r->args.n != old)
        return false;
    Vec<u32> ks;
    Vec<Acc> accs;
    for (u32 k = 0; k < g->nparams; k++) {
      Acc a;
      if (!args[k] || g->paramTy[k] != IT_W || !param(g, args[k], a))
        continue;
      bool ok = true;
      for (const Site& c : cs)
        ok &= c.c->args.n == g->nparams && slotArg(c.f, c.c, k, a);
      if (ok) {
        ks.push(k);
        accs.push(a);
      }
    }
    if (!ks.n)
      return false;
    // the new signature: the parameters' pieces, the old and new results
    // (several each in its register, or none of it)
    Vec<AbiArg> ps;
    for (u32 k = 0; k < g->nparams; k++)
      ps.add().ty = g->paramTy[k];
    for (u32 j = 0; j < ks.n; j++)
      ps[ks[j]].ty = accs[j].ty;
    Vec<u8> rts;
    for (Inst* x : rets[0]->args)
      rts.push(x->ty);
    for (const Acc& a : accs)
      rts.push(a.ty);
    AbiArg r;
    if (rts.n == 1)
      r.ty = rts[0];
    else {
      r.multi = true;
      for (u8 t : rts) {
        u8 size = isFloatTy(t) ? (t == IT_F32 ? 4 : 8) : isWideTy(t) ? (u8)(t == IT_I64 ? 8 : 4)
                                                                     : (u8)(M.wordBits / 8);
        r.leaves.push(AbiLeaf{r.size, size, isFloatTy(t) ? (u8)AK_FLOAT : (u8)AK_UINT});
        r.size += 8;
      }
    }
    AbiSig sig;
    abiSignature(M, ps, r, sig);
    if (sig.sret || sig.ret.pieces.n != rts.n)
      return false;
    for (u32 j = 0; j < rts.n; j++)
      if (sig.ret.pieces[j].ty != rts[j])
        return false;
    for (u32 k = 0; k < ps.n; k++)
      if (sig.params[k].pieces.n != 1 || sig.params[k].pieces[0].ty != ps[k].ty)
        return false;
    // the function: each value into a local slot its accesses use, every
    // return also giving the slots' values
    Block* entry = g->blocks[0];
    u32 at = 0;
    while (at < entry->insts.n && entry->insts[at]->op == Op::Arg)
      at++;
    Vec<Inst*> slots;
    for (u32 j = 0; j < ks.n; j++) {
      Inst* a = args[ks[j]];
      for (u32 q = a->users.n; q-- > 0;) {
        Inst* u = a->users[q];
        if (u->op != Op::DbgValue)
          continue;
        // a marker of the pointer: unavailable now
        for (Inst* x : u->args)
          if (x != a)
            removeUser(x, u);
        removeUser(a, u);
        u->args.clear();
      }
      g->slots.push(Slot{accs[j].size, accs[j].size});
      Inst* s = make(g, entry, Op::Slot, IT_W, a->loc);
      s->imm = g->slots.n - 1;
      replaceAllUses(a, s);
      a->ty = accs[j].ty;
      g->paramTy[ks[j]] = accs[j].ty;
      Inst* st = make(g, entry, Op::Store, IT_VOID, a->loc);
      st->size = accs[j].size;
      addArg(st, s);
      addArg(st, a);
      entry->insts.insert(at++, s);
      entry->insts.insert(at++, st);
      fnSlots[g->index].add().push(s);
      slots.push(s);
    }
    for (Inst* ret : rets) {
      Block* b = ret->bb;
      u32 ri = 0;
      while (b->insts[ri] != ret)
        ri++;
      for (u32 j = 0; j < ks.n; j++) {
        Inst* l = make(g, b, Op::Load, accs[j].ty, ret->loc);
        l->size = accs[j].size;
        addArg(l, slots[j]);
        b->insts.insert(ri++, l);
        addArg(ret, l);
      }
    }
    g->retVal = true;
    g->retTy = rts[0];
    g->abi.locs.clear();
    g->abi.rets.clear();
    g->abi.locFirst.clear();
    g->abi.retTy.clear();
    for (ArgLoc& l : sig.locs)
      g->abi.locs.push(l);
    for (ArgLoc& l : sig.rets)
      g->abi.rets.push(l);
    for (u32 x : sig.locFirst)
      g->abi.locFirst.push(x);
    for (u8 t : rts)
      g->abi.retTy.push(t);
    g->abi.argStack = sig.argStack;
    // the calls: the value loaded before, the results stored after (the
    // result pieces right after the call)
    for (const Site& site : cs) {
      Inst* c = site.c;
      IRFunc* f = site.f;
      Block* b = c->bb;
      u32 ci = 0;
      while (b->insts[ci] != c)
        ci++;
      u32 after = ci + 1;
      while (after < b->insts.n && b->insts[after]->op == Op::CallRes)
        after++;
      Vec<Inst*> addrs;
      for (u32 j = 0; j < ks.n; j++) {
        Inst* s = c->args[ks[j]];
        addrs.push(s);
        Inst* l = make(f, b, Op::Load, accs[j].ty, c->loc);
        l->size = accs[j].size;
        addArg(l, s);
        b->insts.insert(ci++, l);
        after++;
        setArg(c, ks[j], l);
      }
      Vec<Inst*> vs;
      for (u32 j = 0; j < ks.n; j++) {
        if (!old && !j) {
          c->ty = accs[0].ty;
          vs.push(c);
          continue;
        }
        Inst* v = make(f, b, Op::CallRes, accs[j].ty, c->loc);
        v->imm = old + j;
        addArg(v, c);
        b->insts.insert(after++, v);
        vs.push(v);
      }
      for (u32 j = 0; j < ks.n; j++) {
        Inst* st = make(f, b, Op::Store, IT_VOID, c->loc);
        st->size = accs[j].size;
        addArg(st, addrs[j]);
        addArg(st, vs[j]);
        b->insts.insert(after++, st);
      }
    }
    return true;
  }
};

}  // namespace

void promoteArgs(IRModule& m, u32 firstNew) {
  Promoter p(m);
  p.run(firstNew);
}
