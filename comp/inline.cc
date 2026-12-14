// rivr - function inlining
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Bottom-up over the call graph (strongly connected components, callees
// first), a call to a function outside the caller's component becomes a
// copy of the callee's IR: for small callees, for a function called once
// in a program, and for 'inline' hints. Recursion is never inlined. The
// copy keeps its source positions under a new inline site and its
// variables, so debug information describes inlined frames.
#include "abi.h"
#include "opt.h"

namespace {

const u32 SMALL = 40;           // callees up to this cost are inlined
const u32 GROWTH = 4000;        // a caller grows to at most this cost
const u32 HINT_GROWTH = 20000;  // and for 'inline' hints
const u32 SIZE_SMALL = 8;       // -Os: about what a call sequence costs
const u32 TINY_SMALL = 5;       // -Oz: only trivial getters/wrappers
const u32 SPEC_MAX = 400;       // max callee cost for specialization
const u32 SPEC_CLONES = 4;      // max specialized clones per callee

bool isTailCall(Inst* call) {
  Block* b = call->bb;
  bool seen = false;
  Inst* t = nullptr;
  for (Inst* i : b->insts) {
    if (i->dead || i->op == Op::DbgValue || i->op == Op::SlotEnd)
      continue;
    if (i == call) {
      seen = true;
      continue;
    }
    if (!seen)
      continue;
    t = i;
    break;
  }
  if (!t)
    return false;
  if (t->op == Op::Br) {
    Block* j = t->tgt[0];
    t = j->term();
    if (!t || t->op != Op::Ret || t->imm == RET_NEVER)
      return false;
    for (Inst* i : j->insts)
      if (!i->dead && i != t && i->op != Op::Phi && i->op != Op::DbgValue)
        return false;
    if (t->args.n == 0)
      return call->ty == IT_VOID;
    if (t->args.n != 1)
      return false;
    Inst* r = t->args[0];
    if (r == call)
      return true;
    if (r->op == Op::Phi && r->bb == j)
      for (u32 k = 0; k < j->preds.n; k++)
        if (j->preds[k] == b)
          return r->args[k] == call;
    return false;
  }
  if (t->op != Op::Ret || t->imm == RET_NEVER)
    return false;
  return t->args.n == 0 ? call->ty == IT_VOID : t->args.n == 1 && t->args[0] == call;
}

bool isRodataAddr(const IRModule& M, Inst* p) {
  if (p->op == Op::Add && p->args[1]->op == Op::Const)
    p = p->args[0];
  return p->op == Op::Global && (u64)p->imm < M.globals.n && M.globals[(u32)p->imm].sect == Global::RODATA;
}

RIVR_NOINLINE u32 instCost(const IRModule& M, Inst* i) {
  switch (i->op) {
  case Op::DbgValue:
  case Op::Const:
  case Op::Arg:
  case Op::Slot:
  case Op::SlotEnd:
  case Op::Global:
  case Op::Br:
  case Op::Phi: return 0;
  case Op::Load: return isRodataAddr(M, i->args[0]) ? 0 : 1;
  case Op::Add:
    if (i->args[0]->op == Op::Global && i->args[1]->op == Op::Const && isRodataAddr(M, i)) {
      bool onlyLoad = false;
      for (Inst* u : i->users) {
        if (u->dead || u->op == Op::DbgValue)
          continue;
        if (u->op != Op::Load) {
          onlyLoad = false;
          break;
        }
        onlyLoad = true;
      }
      if (onlyLoad)
        return 0;
    }
    return 1;
  case Op::Call:
  case Op::CallInd: return 1 + i->args.n;
  // 64-bit signed-u32 ABIs (RV64/MIPS64/Alpha) wrap 32-bit args/returns in sext32/zext32
  case Op::SExt:
  case Op::ZExt:
    if (M.wordBits == 64 && i->imm == 32) {
      Op aop = i->args[0]->op;
      if (aop == Op::Arg || aop == Op::Const || aop == Op::Call)
        return 0;
      Inst* sole = nullptr;
      for (Inst* u : i->users) {
        if (u->dead || u->op == Op::DbgValue)
          continue;
        if (sole || (u->op != Op::Call && u->op != Op::Ret))
          return 1;
        sole = u;
      }
      if (sole)
        return 0;
    }
    return 1;
  default: return 1;
  }
}

u32 cost(const IRModule& M, IRFunc* f) {
  u32 c = 0;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts)
      if (!i->dead)
        c += instCost(M, i);
  return c;
}

struct Binding {
  u32 param;
  Op op;
  i64 value;

  bool operator==(const Binding& b) const { return param == b.param && op == b.op && value == b.value; }
};

struct SpecEntry {
  static constexpr bool relocatable = true;
  Vec<Binding> spec;
  IRFunc* fn = nullptr;
};

struct Inliner {
  IRModule& M;
  Vec<u32> ccSeen, ccKnown;
  Vec<i64> ccVal;
  Vec<Block*> ccWork;
  u32 ccGen = 0;
  Vec<Block*> inlBm;
  Vec<Inst*> inlIm, inlPieces, inlSpliced;
  Vec<Pair<Block*, Inst*>> inlRets;
  bool hasBuildError = false;
  explicit Inliner(IRModule& m) : M(m) {}

  // cost of g's blocks reachable under call's constant arguments
  RIVR_NOINLINE u32 callCost(IRFunc* g, Inst* call, u32 full, u64 params = 0) {
    if (g->blocks.n <= 1 || full <= TINY_SMALL || (!params && full > 8 * SMALL))
      return full;
    bool hasConst = false;
    for (Inst* a : call->args)
      if (a->op == Op::Const) {
        hasConst = true;
        break;
      }
    if (!hasConst)
      return full;
    for (u32 k = 0; k < g->blocks.n; k++)
      g->blocks[k]->id = k;
    if (!++ccGen) {
      ccSeen.fill(0);
      ccKnown.fill(0);
      ccGen = 1;
    }
    if (ccSeen.n < g->blocks.n)
      ccSeen.resize(g->blocks.n);
    if (ccKnown.n < g->nextId)
      ccKnown.resize(g->nextId);
    if (ccVal.n < g->nextId)
      ccVal.resize(g->nextId);
    ccWork.clear();
    u32 gen = ccGen;
    auto push = [&](Block* b) {
      if (b && ccSeen[b->id] != gen) {
        ccSeen[b->id] = gen;
        ccWork.push(b);
      }
    };
    push(g->blocks[0]);
    u32 c = 0;
    for (u32 wi = 0; wi < ccWork.n; wi++) {
      Block* b = ccWork[wi];
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        c += instCost(M, i);
        if (i->op == Op::Const) {
          ccKnown[i->id] = gen;
          ccVal[i->id] = i->imm;
        } else if (i->op == Op::Arg && (u64)i->imm < call->args.n && call->args[(u32)i->imm]->op == Op::Const &&
                   (!params || ((u64)i->imm < 64 && (params >> i->imm & 1)))) {
          ccKnown[i->id] = gen;
          ccVal[i->id] = call->args[(u32)i->imm]->imm;
        } else if (i->args.n == 1 && ccKnown[i->args[0]->id] == gen) {
          i64 r;
          if (foldUnary(i->op, i->ty, i->args[0]->ty, ccVal[i->args[0]->id], i->imm, i->sign, M.wordBits, r)) {
            ccKnown[i->id] = gen;
            ccVal[i->id] = r;
          }
        } else if (i->args.n == 2 && ccKnown[i->args[0]->id] == gen && ccKnown[i->args[1]->id] == gen) {
          i64 r;
          if (foldBinary(i->op, i->args[0]->ty, ccVal[i->args[0]->id], ccVal[i->args[1]->id], M.wordBits, r, (u32)i->imm)) {
            ccKnown[i->id] = gen;
            ccVal[i->id] = r;
          }
        }
      }
      Inst* t = b->term();
      if (!t)
        continue;
      if (t->op == Op::CondBr && ccKnown[t->args[0]->id] == gen) {
        push(t->tgt[ccVal[t->args[0]->id] ? 0 : 1]);
      } else if (t->op == Op::Switch && ccKnown[t->args[0]->id] == gen && b->succs.n) {
        i64 v = ccVal[t->args[0]->id];
        Block* dst = b->succs[0];
        for (u32 k = 1; k < t->args.n && k < b->succs.n; k++)
          if (t->args[k]->op == Op::Const && t->args[k]->imm == v) {
            dst = b->succs[k];
            break;
          }
        push(dst);
      } else {
        for (Block* s : b->succs)
          push(s);
      }
    }
    return c < full ? c : full;
  }

  Inst* make(IRFunc* f, Block* b, Op op, u8 ty, Loc loc) { return f->newInst(op, ty, b, loc); }
  Block* block(IRFunc* f) { return f->newBlock(true, false); }

  // replaces call in f by a copy of g's body; returns whether g can return
  RIVR_NOINLINE static void cloneInstMeta(Inst* c, Inst* i, const Vec<Block*>& bm) {
    irCopyMeta(c, i);
    if (hasTgt(i->op))
      for (u32 t = 0; t < countof(c->tgt); t++)
        c->tgt[t] = i->tgt[t] ? bm[i->tgt[t]->id] : nullptr;
    else
      c->imm = i->imm;
  }

  RIVR_NOINLINE static void copyAbiMeta(CallSig& dst, const Vec<ArgLoc>& locs, const Vec<ArgLoc>& rets,
                                        const Vec<u32>& locFirst, u32 argStack, u32 pop) {
    for (ArgLoc x : locs)
      dst.locs.push(x);
    for (ArgLoc x : rets)
      dst.rets.push(x);
    for (u32 x : locFirst)
      dst.locFirst.push(x);
    dst.argStack = argStack;
    dst.pop = pop;
  }

  RIVR_NOINLINE bool inlineCall(IRFunc* f, Inst* call, IRFunc* g) {
    if (g->blocks[0]->preds.n)
      fatal("internal: inlined entry block with predecessors");
    Block* b = call->bb;
    u32 at = 0;
    while (b->insts[at] != call)
      at++;

    // sites, slots and variables of the copy follow the caller's
    bool keepSites = M.debug || hasBuildError;
    u32 site = 0, siteBase = 0;
    if (keepSites) {
      site = f->sites.n + 1;
      f->sites.push(InlineSite{g->index, call->loc, call->loc.site});
      siteBase = f->sites.n;
    }
    auto mapSite = [&](u32 s) { return keepSites ? (s ? siteBase + s : site) : 0u; };
    if (keepSites)
      for (InlineSite s : g->sites) {
        s.parent = mapSite(s.parent);
        s.call.site = mapSite(s.call.site);
        f->sites.push(s);
      }
    u32 slotBase = f->slots.n, varBase = f->dbgVars.n;
    for (Slot& s : g->slots)
      f->slots.push(s);
    if (M.debug)
      for (DbgVar v : g->dbgVars) {
        v.site = mapSite(v.site);
        if (v.slot >= 0)
          v.slot += (i32)slotBase;
        f->dbgVars.push(v);
      }

    Vec<Inst*>& im = inlIm;
    if (im.n < g->nextId)
      im.resize(g->nextId);
    for (Inst* i : g->blocks[0]->insts)
      if (i->op == Op::Arg)
        im[i->id] = call->args[(u32)i->imm];

    auto finishCall = [&](auto&& result, bool hasRet) {
      Vec<Inst*>& pieces = inlPieces;
      pieces.clear();
      for (Inst* u : call->users)
        if (u->op == Op::CallRes)
          pieces.push(u);
      for (Inst* u : pieces) {
        if (hasRet)
          replaceAllUses(u, result((u32)u->imm, u->ty));
        removeUser(call, u);
        u->args.clear();
        u->dead = true;
        irEpoch++;
      }
      Inst* val = hasRealUser(call) && hasRet ? result(0, call->ty) : nullptr;
      for (Inst* a : call->args)
        removeUser(a, call);
      call->args.clear();
      if (val)
        replaceAllUses(call, val);
      else {
        for (Inst* u : call->users)
          if (u->op == Op::DbgValue) {
            for (Inst* a : u->args)
              if (a != call)
                removeUser(a, u);
            u->args.reset();
          }
        call->users.reset();
      }
      call->dead = true;
      irEpoch++;
    };

    // single-block fast path: splice directly into b at `at` (0 new blocks, 0 Br, no cfgEpoch++)
    Inst* singleRet = nullptr;
    if (g->blocks.n == 1) {
      Block* g0 = g->blocks[0];
      for (u32 k = g0->insts.n; k-- > 0;)
        if (!g0->insts[k]->dead) {
          if (g0->insts[k]->op == Op::Ret && g0->insts[k]->imm != RET_NEVER)
            singleRet = g0->insts[k];
          break;
        }
    }
    if (singleRet) {
      Block* g0 = g->blocks[0];
      Vec<Inst*>& spliced = inlSpliced;
      spliced.clear();
      spliced.reserve(g0->insts.n + (f->slots.n - slotBase));
      for (Inst* i : g0->insts) {
        if (i->dead || i->op == Op::Arg)
          continue;
        Loc loc = i->loc;
        loc.site = mapSite(loc.site);
        if (i == singleRet) {
          for (u32 s = slotBase; s < f->slots.n; s++) {
            Inst* e = make(f, b, Op::SlotEnd, IT_VOID, loc);
            e->imm = s;
            spliced.push(e);
          }
          continue;
        }
        Inst* c = make(f, b, i->op, i->ty, loc);
        irCopyMeta(c, i);
        c->imm = i->imm;
        if (i->op == Op::Slot || i->op == Op::SlotEnd)
          c->imm += slotBase;
        if (i->op == Op::DbgValue)
          c->imm += varBase;
        im[i->id] = c;
        spliced.push(c);
      }
      for (Inst* i : g0->insts) {
        if (i->dead || i->op == Op::Arg || i->op == Op::Ret)
          continue;
        for (Inst* a : i->args)
          addArg(im[i->id], im[a->id]);
      }
      u32 m = spliced.n, oldN = b->insts.n, tail = oldN - (at + 1);
      if (m == 0) {
        if (tail)
          memmove(b->insts.p + at, b->insts.p + at + 1, (size_t)tail * sizeof(Inst*));
        b->insts.n = oldN - 1;
      } else if (m == 1) {
        b->insts[at] = spliced[0];
      } else {
        b->insts.reserve(oldN - 1 + m);
        if (tail)
          memmove(b->insts.p + at + m, b->insts.p + at + 1, (size_t)tail * sizeof(Inst*));
        memcpy(b->insts.p + at, spliced.p, (size_t)m * sizeof(Inst*));
        b->insts.n = oldN - 1 + m;
      }
      finishCall([&](u32 k, u8) { return im[singleRet->args[k]->id]; }, true);
      return true;
    }

    // the instructions after the call continue in a new block; g->blocks[0] merges into b
    Block* cont = block(f);
    for (u32 k = at + 1; k < b->insts.n; k++) {
      b->insts[k]->bb = cont;
      cont->insts.push(b->insts[k]);
    }
    b->insts.resize(at);
    for (Block* s : b->succs) {
      cont->succs.push(s);
      for (Block*& p : s->preds)
        if (p == b)
          p = cont;
    }
    b->succs.clear();

    Vec<Block*>& bm = inlBm;
    bm.clear();
    g->blocks[0]->id = 0;
    bm.push(b);
    for (u32 k = 1; k < g->blocks.n; k++) {
      g->blocks[k]->id = k;
      bm.push(block(f));
    }
    Vec<Pair<Block*, Inst*>>& rets = inlRets;
    rets.clear();
    for (Block* gb : g->blocks) {
      Block* nb = bm[gb->id];
      if (gb->insts.n)
        nb->insts.reserve(gb->id ? gb->insts.n : nb->insts.n + gb->insts.n);
      if (gb->preds.n)
        nb->preds.reserve(gb->preds.n);
      if (gb->succs.n)
        nb->succs.reserve(gb->succs.n);
      for (Inst* i : gb->insts) {
        if (i->dead || i->op == Op::Arg)
          continue;
        Loc loc = i->loc;
        loc.site = mapSite(loc.site);
        if (i->op == Op::Ret && i->imm != RET_NEVER) {
          // the callee's variables end where it returns
          for (u32 s = slotBase; s < f->slots.n; s++) {
            Inst* e = make(f, nb, Op::SlotEnd, IT_VOID, loc);
            e->imm = s;
            nb->insts.push(e);
          }
          Inst* j = make(f, nb, Op::Br, IT_VOID, loc);
          j->tgt[0] = cont;
          nb->insts.push(j);
          rets.push(makePair(nb, i));
          continue;
        }
        Inst* c = make(f, nb, i->op, i->ty, loc);
        cloneInstMeta(c, i, bm);
        if (!hasTgt(i->op)) {
          if (i->op == Op::Slot || i->op == Op::SlotEnd)
            c->imm += slotBase;
          if (i->op == Op::DbgValue)
            c->imm += varBase;
        }
        im[i->id] = c;
        nb->insts.push(c);
      }
      for (Block* p : gb->preds)
        nb->preds.push(bm[p->id]);
      for (Block* s : gb->succs)
        nb->succs.push(bm[s->id]);
    }
    // operands once every value has its copy, phis refer to later ones
    for (Block* gb : g->blocks)
      for (Inst* i : gb->insts) {
        if (i->dead || i->op == Op::Arg || i->op == Op::Ret)
          continue;
        for (Inst* a : i->args)
          addArg(im[i->id], im[a->id]);
      }
    for (auto& r : rets) {
      r.first->succs.push(cont);
      cont->preds.push(r.first);
    }

    // the call's value and further result pieces (CallRes): the returned
    // ones, phis of several
    u32 nphi = 0;
    auto result = [&](u32 k, u8 ty) {
      if (rets.n == 1)
        return im[rets[0].second->args[k]->id];
      Inst* p = make(f, cont, Op::Phi, ty, call->loc);
      for (auto& r : rets)
        addArg(p, im[r.second->args[k]->id]);
      cont->insts.insert(nphi++, p);
      return p;
    };
    finishCall(result, rets.n != 0);

    // append the remaining cloned blocks and continuation directly to avoid O(K * nb) rebuilds
    for (u32 k = 1; k < bm.n; k++) {
      bm[k]->id = f->blocks.n;
      f->blocks.push(bm[k]);
    }
    cont->id = f->blocks.n;
    f->blocks.push(cont);
    f->cfgEpoch++;
    if (!rets.n) {
      markReachable(f);
      return false;
    }
    return true;
  }

  // iterative Tarjan SCC over a graph of n nodes with out-degree deg(v) and
  // target edge(v, e); calls onScc(members, selfLoop) in topological order
  template <class Deg, class Edge, class OnScc>
  static void tarjanSCC(u32 n, Deg deg, Edge edge, OnScc onScc) {
    Vec<u32> index, low, stack, members;
    Vec<u8> on, self;
    index.resize(n);
    low.resize(n);
    on.resize(n);
    self.resize(n);
    index.fill(UINT32_MAX);
    u32 next = 0;
    Vec<Pair<u32, u32>> work;
    for (u32 r = 0; r < n; r++) {
      if (index[r] != UINT32_MAX)
        continue;
      work.push(makePair(r, 0u));
      while (work.n) {
        u32 v = work.back().first;
        u32& e = work.back().second;
        if (e == 0 && index[v] == UINT32_MAX) {
          index[v] = low[v] = next++;
          stack.push(v);
          on[v] = 1;
        }
        if (e < deg(v)) {
          u32 w = edge(v, e++);
          if (w == v)
            self[v] = 1;
          if (index[w] == UINT32_MAX)
            work.push(makePair(w, 0u));
          else if (on[w] && index[w] < low[v])
            low[v] = index[w];
          continue;
        }
        work.pop();
        if (work.n) {
          u32 p = work.back().first;
          if (low[v] < low[p])
            low[p] = low[v];
        }
        if (low[v] != index[v])
          continue;
        members.clear();
        u32 w;
        do {
          w = stack.back();
          stack.pop();
          on[w] = 0;
          members.push(w);
        } while (w != v);
        onScc(members, members.n == 1 && self[v]);
      }
    }
  }

  // by block of f (ids renumbered): on a cycle of the CFG, a strongly
  // connected component (Tarjan) of several blocks or a self loop
  RIVR_NOINLINE void cyclic(IRFunc* f, Vec<u8>& in) {
    u32 n = f->blocks.n;
    for (u32 k = 0; k < n; k++)
      f->blocks[k]->id = k;
    in.assign(n, 0);
    tarjanSCC(
        n,
        [&](u32 v) { return f->blocks[v]->succs.n; },
        [&](u32 v, u32 e) { return f->blocks[v]->succs[e]->id; },
        [&](const Vec<u32>& ms, bool self) {
          if (ms.n > 1 || self)
            for (u32 w : ms)
              in[w] = 1;
        });
  }
  RIVR_NOINLINE bool hasLoop(IRFunc* g) {
    Vec<u8> in;
    cyclic(g, in);
    for (u8 v : in)
      if (v)
        return true;
    return false;
  }

  // strongly connected components of the call graph, callees first (Tarjan)
  RIVR_NOINLINE void components(Vec<u32>& comp, Vec<Vec<u32>>& sccs) {
    u32 n = M.funcs.n;
    Vec<Vec<u32>> calls;
    calls.resize(n);
    for (IRFunc* f : M.funcs)
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && i->op == Op::Call)
            calls[f->index].push((u32)i->imm);
    comp.resize(n);
    tarjanSCC(
        n,
        [&](u32 v) { return calls[v].n; },
        [&](u32 v, u32 e) { return calls[v][e]; },
        [&](const Vec<u32>& ms, bool) {
          Vec<u32>& c = sccs.add();
          for (u32 w : ms) {
            comp[w] = sccs.n - 1;
            c.push(w);
          }
        });
  }

  static bool leaf(IRFunc* g) {
    for (Block* b : g->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && (i->op == Op::Call || i->op == Op::CallInd))
          return false;
    return true;
  }

  // Keep the original ABI, replacing bound parameters only inside the clone.
  RIVR_NOINLINE IRFunc* cloneFunc(IRFunc* g, const Vec<Binding>& spec, u32 id) {
    IRFunc* nf = M.A.make<IRFunc>();
    nf->name = strtab.internf("%s$s%u", strtab.str(g->name), id);
    nf->loc = g->loc;
    nf->index = M.funcs.n;
    nf->nparams = g->nparams;
    nf->retVal = g->retVal;
    nf->retTy = g->retTy;
    for (u8 t : g->paramTy)
      nf->paramTy.push(t);
    copyAbiMeta(nf->abi, g->abi.locs, g->abi.rets, g->abi.locFirst, g->abi.argStack, g->abi.pop);
    for (u8 t : g->abi.retTy)
      nf->abi.retTy.push(t);
    for (DbgVar v : g->dbgVars)
      nf->dbgVars.push(v);
    nf->dbgRet = g->dbgRet;
    for (Slot& s : g->slots)
      nf->slots.push(s);
    for (InlineSite s : g->sites)
      nf->sites.push(s);
    nf->inlineHint = g->inlineHint;
    nf->exported = false;
    nf->sret = g->sret;
    nf->cConv = g->cConv;
    M.funcs.push(nf);

    auto binding = [&](Inst* arg) -> const Binding* {
      if (arg->op == Op::Arg)
        for (const Binding& b : spec)
          if (b.param == (u32)arg->imm)
            return &b;
      return nullptr;
    };

    Vec<Block*> bm;
    for (u32 k = 0; k < g->blocks.n; k++) {
      g->blocks[k]->id = k;
      Block* nb = block(nf);
      nb->id = k;
      bm.push(nb);
      nf->blocks.push(nb);
    }
    Vec<Inst*> im;
    im.resize(g->nextId);
    for (Block* gb : g->blocks) {
      Block* nb = bm[gb->id];
      if (gb->insts.n)
        nb->insts.reserve(gb->insts.n);
      if (gb->preds.n)
        nb->preds.reserve(gb->preds.n);
      if (gb->succs.n)
        nb->succs.reserve(gb->succs.n);
      for (Inst* i : gb->insts) {
        if (i->dead)
          continue;
        const Binding* bound = binding(i->op == Op::CallInd && i->args.n ? i->args[0] : i);
        Inst* c = nullptr;
        if (i->op == Op::Arg && bound) {
          c = make(nf, nb, bound->op, i->ty, i->loc);
          c->imm = bound->value;
        } else if (i->op == Op::CallInd && bound && bound->op == Op::Func) {
          c = make(nf, nb, Op::Call, i->ty, i->loc);
          c->size = i->size;
          c->sign = i->sign;
          c->aux = i->aux;
          c->imm = bound->value;
        } else {
          c = make(nf, nb, i->op, i->ty, i->loc);
          cloneInstMeta(c, i, bm);
          if (!hasTgt(i->op)) {
            // specialize recursive self-calls that forward the same arguments
            if (i->op == Op::Call && (u32)i->imm == g->index) {
              bool same = true;
              for (auto& kv : spec)
                same &= kv.param < i->args.n && i->args[kv.param]->op == Op::Arg && (u32)i->args[kv.param]->imm == kv.param;
              if (same)
                c->imm = nf->index;
            }
          }
        }
        im[i->id] = c;
        nb->insts.push(c);
      }
      for (Block* p : gb->preds)
        nb->preds.push(bm[p->id]);
      for (Block* s : gb->succs)
        nb->succs.push(bm[s->id]);
    }
    for (Block* gb : g->blocks)
      for (Inst* i : gb->insts) {
        if (i->dead)
          continue;
        Inst* c = im[i->id];
        u32 start = i->op == Op::CallInd && c->op == Op::Call ? 1u : 0u;
        for (u32 k = start; k < i->args.n; k++)
          addArg(c, im[i->args[k]->id]);
      }
    irCleanup(nf);
    return nf;
  }

  // Look through ABI normalization of integer and boolean branch arguments.
  static u64 paramBit(Inst* i) {
    while (i->op == Op::SExt || i->op == Op::ZExt || i->op == Op::Ext64 || i->op == Op::Trunc64)
      i = i->args[0];
    return i->op == Op::Arg && (u64)i->imm < 64 ? 1ull << i->imm : 0;
  }

  RIVR_NOINLINE void specializeCalls() {
    if (M.size || M.level < 2)
      return;
    u32 origN = M.funcs.n;
    struct Candidate {
      u64 calls, branches, forwarded, repeated;
      u32 cost, spent;
    };
    Vec<Candidate> candidates;
    candidates.resize(origN);
    for (u32 gi = 0; gi < origN; gi++) {
      IRFunc* g = M.funcs[gi];
      u32 gc = cost(M, g);
      if (gc <= SMALL || gc > SPEC_MAX)
        continue;
      u64 mask = 0, branches = 0, forwarded = 0, repeated = 0;
      bool bsp = false;
      for (Block* b : g->blocks)
        for (Inst* i : b->insts) {
          if (i->dead)
            continue;
          if (i->op == Op::Bsp)
            bsp = true;
          if (i->op == Op::CallInd && i->args.n && i->args[0]->op == Op::Arg && (u64)i->args[0]->imm < 64)
            mask |= 1ull << (u32)i->args[0]->imm;
          if (i->op == Op::CondBr || i->op == Op::Switch) {
            Inst* cond = i->args[0];
            if (isCmp(cond->op)) {
              if (cond->args[1]->op == Op::Const)
                cond = cond->args[0];
              else if (cond->args[0]->op == Op::Const)
                cond = cond->args[1];
            }
            u64 bit = paramBit(cond);
            repeated |= branches & bit;
            branches |= bit;
          }
          if (i->op == Op::Call && M.funcs[(u32)i->imm]->inlineHint)
            for (Inst* a : i->args)
              forwarded |= paramBit(a);
        }
      if (!bsp)
        candidates[gi] = {mask, branches, forwarded, repeated, gc, 0};
    }
    Vec<Vec<SpecEntry>> clones;
    clones.resize(origN);
    Vec<Binding> spec;
    Vec<u32> origins;
    Vec<Pair<Inst*, u32>> redirects;
    // Visit new clones with the same budgets. Keep the originals available
    // until all callers have supplied their own combinations of constants.
    for (u32 fi = 0; fi < M.funcs.n; fi++) {
      IRFunc* f = M.funcs[fi];
      if (fi >= origN) {
        bool nested = false;
        for (Block* b : f->blocks)
          for (Inst* i : b->insts)
            if (!i->dead && i->op == Op::Call && (u64)i->imm < origN && (u32)i->imm != origins[fi - origN])
              nested |= candidates[(u32)i->imm].branches || candidates[(u32)i->imm].calls;
        if (nested || leaf(f)) {
          Opt opt(M, f);
          opt.simplify();
          opt.foldBranches();
          irCleanup(f);
        }
        if (!nested)
          continue;
      }
      for (Block* b : f->blocks) {
        if (b->term() && b->term()->op == Op::Ret && b->term()->imm == RET_NEVER)
          continue;
        for (Inst* call : b->insts) {
          if (call->dead || call->op != Op::Call)
            continue;
          u32 gi = (u32)call->imm;
          if (gi >= origN || (fi >= origN && gi == origins[fi - origN]))
            continue;
          Candidate& candidate = candidates[gi];
          if (!candidate.calls && !candidate.branches)
            continue;
          spec.clear();
          u64 constants = 0;
          for (u32 k = 0; k < call->args.n && k < 64; k++) {
            Inst* a = call->args[k];
            if (candidate.calls) {
              if ((candidate.calls >> k & 1) && a->op == Op::Func && (u64)a->imm < origN)
                spec.push(Binding{k, a->op, a->imm});
            } else if ((candidate.branches >> k & 1) && a->op == Op::Const) {
              constants |= 1ull << k;
              spec.push(Binding{k, a->op, a->imm});
            }
          }
          if (!spec.n)
            continue;
          IRFunc* nf = nullptr;
          for (SpecEntry& e : clones[gi]) {
            if (e.spec.n != spec.n)
              continue;
            bool eq = true;
            for (u32 j = 0; j < spec.n; j++)
              eq &= e.spec[j] == spec[j];
            if (eq) {
              nf = e.fn;
              break;
            }
          }
          if (!nf) {
            if (clones[gi].n >= SPEC_CLONES)
              continue;
            if (constants) {
              // Charge only reachable blocks. Repeated mode tests can simplify several paths.
              u32 full = candidate.cost;
              u32 remaining = callCost(M.funcs[gi], call, full, constants);
              if (remaining <= SMALL || remaining + candidate.spent > SPEC_MAX)
                continue;
              u32 saving = constants & candidate.repeated ? SIZE_SMALL : full / 3;
              if (!(constants & candidate.forwarded) && full - remaining < saving)
                continue;
              candidate.spent += remaining;
            }
            nf = cloneFunc(M.funcs[gi], spec, clones[gi].n);
            origins.push(gi);
            SpecEntry& e = clones[gi].add();
            for (auto& kv : spec)
              e.spec.push(kv);
            e.fn = nf;
          }
          redirects.push(makePair(call, nf->index));
        }
      }
    }
    for (auto& r : redirects)
      r.first->imm = r.second;
  }

  // outlines the slow path of non-recursive functions with a small single-block
  // early return so the fast path can inline into callers
  RIVR_NOINLINE void splitEarlyReturn(Vec<u8>& coldFn) {
    if (M.size || M.level < 2)
      return;
    u32 origN = M.funcs.n;
    Vec<u32> comp;
    Vec<Vec<u32>> sccs;
    components(comp, sccs);
    Vec<u8> rec, isLeaf, inlineable, inLoop;
    rec.assign(origN, 0);
    isLeaf.resize(origN);
    inlineable.assign(origN, 0);
    Vec<u32> internalCalls, gCost;
    internalCalls.assign(origN, 0);
    gCost.resize(origN);
    for (u32 gi = 0; gi < origN; gi++) {
      IRFunc* g = M.funcs[gi];
      isLeaf[gi] = leaf(g);
      gCost[gi] = cost(M, g);
      if (sccs[comp[gi]].n > 1)
        rec[gi] = 1;
    }
    for (u32 gi = 0; gi < origN; gi++) {
      IRFunc* f = M.funcs[gi];
      bool cyclicValid = false;
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && i->op == Op::Call) {
            u32 t = (u32)i->imm;
            if (t == gi)
              rec[gi] = 1;
            else if (t < origN) {
              internalCalls[t]++;
              if (!inlineable[t] && gCost[t] > SMALL) {
                u32 lim = SMALL;
                if (isLeaf[t]) {
                  if (M.level >= 3) {
                    lim = 2 * SMALL;
                  } else if (gCost[t] <= 8 * SMALL) {
                    if (!cyclicValid) {
                      cyclic(f, inLoop);
                      cyclicValid = true;
                    }
                    if (inLoop[b->id])
                      lim = 2 * SMALL;
                  }
                }
                if (callCost(M.funcs[t], i, gCost[t]) <= lim)
                  inlineable[t] = 1;
              }
            }
          }
    }
    for (u32 gi = 0; gi < origN; gi++) {
      IRFunc* g = M.funcs[gi];
      if (rec[gi] || !internalCalls[gi] || inlineable[gi] || g->inlineHint || (M.hasMain && gi == M.mainIdx) ||
          g->sret || g->abi.pop || g->abi.retTy.n > 1 || g->blocks.n < 3 || gCost[gi] <= SMALL)
        continue;
      bool hasBsp = false;
      for (Block* b : g->blocks)
        for (Inst* i : b->insts)
          hasBsp |= !i->dead && i->op == Op::Bsp;
      if (hasBsp)
        continue;
      Block* b0 = g->blocks[0];
      if (b0->preds.n != 0)
        continue;
      Inst* term = b0->term();
      if (!term || term->op != Op::CondBr || term->tgt[0] == term->tgt[1] || term->tgt[0] == b0 || term->tgt[1] == b0)
        continue;
      u32 b0Cost = instCost(M, term);
      bool b0Ok = true;
      for (Inst* i : b0->insts) {
        if (i->dead || i == term)
          continue;
        if (i->op != Op::DbgValue && (!isPure(i) || i->op == Op::Slot || i->op == Op::Phi)) {
          b0Ok = false;
          break;
        }
        b0Cost += instCost(M, i);
      }
      if (!b0Ok || b0Cost > 12)
        continue;
      auto isFastArm = [&](Block* fb) {
        if (fb->preds.n != 1 || fb->preds[0] != b0 || fb->succs.n != 0)
          return false;
        Inst* ft = fb->term();
        if (!ft || ft->op != Op::Ret || ft->imm == RET_NEVER)
          return false;
        u32 fc = 0;
        for (Inst* i : fb->insts) {
          if (i->dead)
            continue;
          if (i != ft && (i->op == Op::Call || i->op == Op::CallInd || i->op == Op::Syscall || i->op == Op::Slot ||
                          i->op == Op::SlotEnd || i->op == Op::Phi || i->op == Op::Bsp || i->op == Op::Asm || isMemOp(i->op)))
            return false;
          fc += instCost(M, i);
        }
        return b0Cost + fc <= 12;
      };
      i32 fastArm = -1;
      for (u32 arm = 0; arm < 2; arm++)
        if (isFastArm(term->tgt[arm]) && term->tgt[1 - arm]->preds.n == 1 && term->tgt[1 - arm]->preds[0] == b0) {
          fastArm = (i32)arm;
          break;
        }
      if (fastArm < 0)
        continue;
      Block *fast = term->tgt[fastArm], *slow = term->tgt[1 - fastArm];
      bool slowPhi = false;
      for (Inst* i : slow->insts)
        slowPhi |= !i->dead && i->op == Op::Phi;
      if (slowPhi)
        continue;
      for (u32 k = 0; k < g->blocks.n; k++)
        g->blocks[k]->id = k;
      Vec<u8> inSlow;
      inSlow.resize(g->blocks.n);
      Vec<Block*> slowBlocks;
      inSlow[slow->id] = 1;
      slowBlocks.push(slow);
      bool badCfg = false;
      for (u32 wi = 0; wi < slowBlocks.n; wi++)
        for (Block* s : slowBlocks[wi]->succs) {
          if (s == b0 || s == fast) {
            badCfg = true;
            break;
          }
          if (!inSlow[s->id]) {
            inSlow[s->id] = 1;
            slowBlocks.push(s);
          }
        }
      if (badCfg)
        continue;
      Vec<Inst*> origArgs;
      origArgs.resize(g->nparams);
      Vec<Inst*> b0Consts, extraLive;
      bool badTy = false;
      for (Inst* i : b0->insts) {
        if (i->dead || i == term || i->op == Op::DbgValue)
          continue;
        if (i->op == Op::Arg && (u64)i->imm < g->nparams) {
          origArgs[(u32)i->imm] = i;
          continue;
        }
        bool liveInSlow = false;
        for (Inst* u : i->users)
          if (!u->dead && u->op != Op::DbgValue && inSlow[u->bb->id]) {
            liveInSlow = true;
            break;
          }
        if (!liveInSlow)
          continue;
        if (i->op == Op::Const || i->op == Op::Global || i->op == Op::Func)
          b0Consts.push(i);
        else {
          if (isVecTy(i->ty)) {
            badTy = true;
            break;
          }
          extraLive.push(i);
        }
      }
      if (badTy)
        continue;
      Vec<Inst*> coldParams;
      for (u32 k = 0; k < origArgs.n; k++)
        if (origArgs[k]) {
          if (isVecTy(origArgs[k]->ty)) {
            badTy = true;
            break;
          }
          coldParams.push(origArgs[k]);
        }
      if (badTy)
        continue;
      for (Inst* v : extraLive)
        coldParams.push(v);
      Vec<AbiArg> ps;
      for (Inst* p : coldParams)
        ps.add().ty = p->ty;
      AbiArg r;
      r.ty = g->retVal ? g->retTy : (u8)IT_VOID;
      AbiSig sig;
      abiSignature(M, ps, r, sig);
      if (sig.sret || sig.pop || sig.ret.pieces.n != (g->retVal ? 1u : 0u) ||
          (g->retVal && sig.ret.pieces[0].ty != g->retTy))
        continue;
      bool sigOk = sig.params.n == coldParams.n;
      for (u32 k = 0; k < coldParams.n && sigOk; k++)
        sigOk &= sig.params[k].pieces.n == 1 && sig.params[k].pieces[0].ty == coldParams[k]->ty;
      if (!sigOk)
        continue;

      IRFunc* cold = M.A.make<IRFunc>();
      cold->name = strtab.internf("%s.cold", strtab.str(g->name));
      cold->loc = g->loc;
      cold->index = M.funcs.n;
      cold->nparams = coldParams.n;
      cold->retVal = g->retVal;
      cold->retTy = g->retTy;
      cold->dbgRet = g->dbgRet;
      cold->exported = false;
      cold->inlineHint = false;
      for (Inst* p : coldParams)
        cold->paramTy.push(p->ty);
      copyAbiMeta(cold->abi, sig.locs, sig.rets, sig.locFirst, sig.argStack, sig.pop);
      if (g->retVal)
        cold->abi.retTy.push(g->retTy);
      for (Slot& s : g->slots)
        cold->slots.push(s);
      g->slots.clear();
      for (InlineSite s : g->sites)
        cold->sites.push(s);
      for (DbgVar& v : g->dbgVars) {
        cold->dbgVars.push(v);
        if (v.slot >= 0)
          v.slot = -1;
      }
      M.funcs.push(cold);
      if (coldFn.n <= cold->index)
        coldFn.resize(cold->index + 1);
      coldFn[cold->index] = 1;

      Vec<Block*> bm;
      bm.resize(g->blocks.n);
      for (u32 k = 0; k < slowBlocks.n; k++) {
        Block* nb = block(cold);
        nb->id = k;
        bm[slowBlocks[k]->id] = nb;
        cold->blocks.push(nb);
      }
      Vec<Inst*> im;
      im.resize(g->nextId);
      Block* coldEntry = cold->blocks[0];
      for (u32 k = 0; k < coldParams.n; k++) {
        Inst* a = make(cold, coldEntry, Op::Arg, coldParams[k]->ty, coldParams[k]->loc);
        a->imm = k;
        im[coldParams[k]->id] = a;
        coldEntry->insts.push(a);
      }
      for (Inst* i : b0Consts) {
        Inst* c = make(cold, coldEntry, i->op, i->ty, i->loc);
        c->imm = i->imm;
        c->aux = i->aux;
        im[i->id] = c;
        coldEntry->insts.push(c);
      }
      for (Block* sb : slowBlocks) {
        Block* nb = bm[sb->id];
        for (Inst* i : sb->insts) {
          if (i->dead)
            continue;
          Inst* c = make(cold, nb, i->op, i->ty, i->loc);
          cloneInstMeta(c, i, bm);
          im[i->id] = c;
          nb->insts.push(c);
        }
        for (Block* p : sb->preds)
          if (inSlow[p->id])
            nb->preds.push(bm[p->id]);
        for (Block* s : sb->succs)
          nb->succs.push(bm[s->id]);
      }
      for (Block* sb : slowBlocks)
        for (Inst* i : sb->insts) {
          if (i->dead)
            continue;
          Inst* c = im[i->id];
          if (i->op == Op::DbgValue) {
            bool allMapped = true;
            for (Inst* a : i->args)
              allMapped &= im[a->id] != nullptr;
            if (!allMapped)
              continue;
          }
          if (i->op == Op::Phi) {
            for (u32 k = 0; k < i->args.n && k < sb->preds.n; k++)
              if (inSlow[sb->preds[k]->id])
                addArg(c, im[i->args[k]->id]);
            continue;
          }
          for (Inst* a : i->args)
            addArg(c, im[a->id]);
        }
      irCleanup(cold);

      Block* callBlk = block(g);
      Loc cloc = slow->insts.n ? slow->insts[0]->loc : term->loc;
      Inst* call = make(g, callBlk, Op::Call, g->retVal ? g->retTy : (u8)IT_VOID, cloc);
      call->imm = cold->index;
      for (Inst* p : coldParams)
        addArg(call, p);
      callBlk->insts.push(call);
      Inst* ret = make(g, callBlk, Op::Ret, IT_VOID, cloc);
      if (g->retVal)
        addArg(ret, call);
      callBlk->insts.push(ret);
      callBlk->preds.push(b0);
      term->tgt[1 - fastArm] = callBlk;
      for (Block*& s : b0->succs)
        if (s == slow)
          s = callBlk;
      for (Block* b : g->blocks)
        if (b != b0 && b != fast)
          for (Inst* i : b->insts) {
            for (Inst* a : i->args)
              removeUser(a, i);
            i->args.clear();
            i->dead = true;
          }
      g->blocks.clear();
      b0->id = 0;
      fast->id = 1;
      callBlk->id = 2;
      g->blocks.push(b0);
      g->blocks.push(fast);
      g->blocks.push(callBlk);
      g->cfgEpoch++;
      irEpoch++;
      irCleanup(g);
    }
  }

  RIVR_NOINLINE void run(bool program, bool release) {
    specializeCalls();
    Vec<u8> coldFn;
    splitEarlyReturn(coldFn);
    coldFn.resize(M.funcs.n);
    Vec<u32> comp, sites, remSites;
    Vec<Vec<u32>> sccs;
    components(comp, sccs);
    sites.resize(M.funcs.n);
    Vec<u8> pinned;
    pinned.assign(M.funcs.n, 0);
    for (const Global& gl : M.globals)
      for (const GlobalRef& r : gl.refs)
        if (r.func)
          pinned[r.index] = 1;
    hasBuildError = false;
    for (IRFunc* f : M.funcs) {
      if ((!program && f->exported) || (M.hasMain && f->index == M.mainIdx) ||
          (M.argsFn && S(f->name) == std::string_view(M.argsFn)) ||
          (f->loc.file < srcFiles.n && std::string_view(srcFiles[f->loc.file].name) == "<builtin>"))
        pinned[f->index] = 1;
      for (Block* b : f->blocks)
        for (Inst* i : b->insts) {
          if (i->dead)
            continue;
          if (i->op == Op::Call)
            sites[(u32)i->imm]++;
          else if (i->op == Op::Func)
            pinned[(u32)i->imm] = 1;
          else if (i->op == Op::BuildError)
            hasBuildError = true;
        }
    }
    remSites.resize(M.funcs.n);
    for (u32 k = 0; k < M.funcs.n; k++)
      remSites[k] = sites[k];
    Vec<u32> costs;
    for (IRFunc* f : M.funcs) {
      // Count a byte pack or unpack in a straight-line inline helper as
      // the wide access it becomes, before its callers inherit the cost.
      if (M.level >= 2 && f->inlineHint && f->blocks.n == 1) {
        Opt opt(M, f);
        opt.combineLoads(f->blocks[0]);
        opt.combineStores(f->blocks[0]);
        if (opt.changed)
          irCleanup(f);
      }
      costs.push(cost(M, f));
    }
    // functions that read their register stack frame (Op::Bsp) keep it
    Vec<u8> own;
    for (IRFunc* f : M.funcs) {
      bool b = false;
      for (Block* x : f->blocks)
        for (Inst* i : x->insts)
          b |= !i->dead && i->op == Op::Bsp;
      own.push(b);
    }
    Vec<u8> isLeaf;
    Vec<u64> slotBytes;
    isLeaf.resize(M.funcs.n);
    slotBytes.resize(M.funcs.n);
    for (u32 fi = 0; fi < M.funcs.n; fi++) {
      IRFunc* f = M.funcs[fi];
      isLeaf[fi] = leaf(f);
      u64 sb = 0;
      for (const Slot& s : f->slots)
        sb += s.size;
      slotBytes[fi] = sb;
    }
    Vec<u8> preOpted;
    preOpted.assign(M.funcs.n, 0);
    Vec<Inst*> calls;
    Vec<u8> atEntry;
    Vec<u8> inLoop;
    for (Vec<u32>& c : sccs)
      for (u32 fi : c) {
        IRFunc* f = M.funcs[fi];
        calls.clear();
        atEntry.clear();
        // not on a path that throws: cold, and throw's runtime keeps its frame
        for (Block* b : f->blocks)
          for (Inst* i : b->insts)
            if (!i->dead && i->op == Op::Call && comp[(u32)i->imm] != comp[fi] &&
                !(b->term() && b->term()->op == Op::Ret && b->term()->imm == RET_NEVER)) {
              calls.push(i);
              atEntry.push(b == f->blocks[0]);
            }
        bool cyclicValid = false, inlined = false, cleanup = false;
        for (u32 ci = 0; ci < calls.n; ci++) {
          Inst* call = calls[ci];
          bool entry = atEntry[ci];
          if (call->dead || !call->bb->reachable)
            continue;
          IRFunc* g = M.funcs[(u32)call->imm];
          if (own[g->index] || coldFn[g->index])
            continue;
          // don't pull a multi-page frame from a conditional call into the caller
          if (!g->inlineHint && !entry && slotBytes[g->index] >= 4096)
            continue;
          u32 gc = callCost(g, call, costs[g->index]);
          // once: its body moves, unless into an inline function, whose copies would each take one;
          // at a conditional call site, keep large loopy callees out of line to avoid bloating the caller
          bool once = (program || !g->exported) && sites[g->index] == 1 && !f->inlineHint &&
                      !(M.hasMain && g->index == M.mainIdx) && !(!entry && gc > 2 * SMALL && hasLoop(g));
          // a leaf called in a loop: the -O3 budget (its call is all the overhead)
          bool hot = false;
          if (!M.size && M.level < 3 && !g->inlineHint && !once && gc > SMALL && gc <= 2 * SMALL && isLeaf[g->index]) {
            if (!cyclicValid) {
              cyclic(f, inLoop);
              cyclicValid = true;
            }
            hot = inLoop[call->bb->id];
          }
          bool tailLeaf = !M.size && M.level >= 2 && M.level < 3 && !g->inlineHint && !once && !hot &&
                          isLeaf[g->index] && gc <= 3 * SMALL / 2 && isTailCall(call);
          u32 lim = M.size >= 2 ? TINY_SMALL : M.size            ? SIZE_SMALL
                                           : M.level >= 3 || hot ? 2 * SMALL
                                           : tailLeaf            ? 3 * SMALL / 2
                                                                 : SMALL;
          // a single-block callee passed a stack slot (e.g. a small constructor)
          // lets SROA remove the slot, its zeroing, address and reload
          if (M.size && g->blocks.n == 1)
            for (Inst* a : call->args)
              if (a->op == Op::Slot) {
                lim += 2;
                break;
              }
          bool want = g->inlineHint ? costs[fi] + gc <= HINT_GROWTH : (gc <= lim || once) && costs[fi] + gc <= GROWTH;
          if (!want)
            continue;
          if (M.level >= 2 && sites[g->index] > 1 && !preOpted[g->index] && g->blocks.n) {
            preOpted[g->index] = 1;
            Opt opt(M, g);
            opt.sroa();
            opt.promote();
            opt.deadSlots();
            opt.simplify();
            u64 c0 = g->cfgEpoch;
            opt.foldBranches();
            if (g->cfgEpoch != c0) {
              irCleanup(g);
              opt.changed = false;
            }
            opt.mergeBlocks();
            if (opt.changed)
              irCleanup(g);
          }
          u32 oldN = f->blocks.n;
          u8 bIn = cyclicValid ? inLoop[call->bb->id] : 0;
          u32 cc = instCost(M, call);
          bool returned = inlineCall(f, call, g);
          // Even a root can retain dead CallRes pieces or an unreachable continuation.
          cleanup |= inlPieces.n != 0 || !returned;
          if (remSites[g->index])
            remSites[g->index]--;
          if (release && !remSites[g->index] && !pinned[g->index]) {
            g->blocks.reset();
            g->slots.reset();
            g->rpo.reset();
            g->domOrder.reset();
            g->domIdom.reset();
            g->A.reset();
          } else {
            for (Block* gb : g->blocks)
              for (Inst* gi : gb->insts)
                if (!gi->dead && gi->op == Op::Call)
                  remSites[(u32)gi->imm]++;
          }
          costs[fi] = costs[fi] + gc > cc ? costs[fi] + gc - cc : 0;
          if (!returned) {
            cyclicValid = false;
          } else if (cyclicValid) {
            inLoop.resize(f->blocks.n);
            for (u32 k = oldN; k < f->blocks.n; k++)
              inLoop[k] = bIn;
          }
          inlined = true;
        }
        if (inlined) {
          if (remSites[fi] || cleanup)
            irCleanup(f);
          isLeaf[fi] = leaf(f);
          u64 sb = 0;
          for (const Slot& s : f->slots)
            sb += s.size;
          slotBytes[fi] = sb;
        }
      }
  }
};

}  // namespace

void inlineCalls(IRModule& m, bool program, bool release) {
  Inliner in(m);
  in.run(program, release);
}
