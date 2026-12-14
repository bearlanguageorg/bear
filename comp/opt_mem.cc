// rivr - SSA optimizations: memory, SROA, promotion, loads, DSE and combining
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "opt.h"

// --- stack slots to SSA values ---

// A slot only loaded and stored at its address, in one size and one kind
// of value (its address does not escape), holds an SSA value: its
// stores define it, its loads use what reaches them, the SSA repair joins
// them with phis, slots start zeroed. A variable kept in it is described
// by markers at the stores instead.
// Scalar replacement of aggregates (LLVM's SROA): a slot only loaded and
// stored at its address plus constants, one size per offset and no two
// accesses overlapping in part, gets a slot of its own per accessed field,
// which promote() makes a value (a struct only inlined code took the
// address of). A store of an integer constant over whole fields (the
// zeroing of a declaration) becomes one per field, of its bytes there.
// Its debug variable becomes unavailable.
void Opt::sroa() {
  if (sroaEpoch == irEpoch)
    return;
  u64 e0 = irEpoch;
  struct Acc {
    Inst* u;
    i64 off;
  };
  static Vec<Vec<Acc>> acc;
  auto access = [&](Inst* u, Inst* a) {
    return (u->op == Op::Load || (u->op == Op::Store && u->args[1] != a)) && u->args[0] == a && u->size && !u->vol;
  };
  auto cstore = [&](Inst* u) { return u->op == Op::Store && isC(u->args[1]) && u->args[1]->ty == IT_W; };
  auto copyPair = [&](Inst* u, u32 s, Inst*& ld, Inst*& st) -> bool {
    if (u->dead || u->vol || u->size <= 1)
      return false;
    if (u->op == Op::Load) {
      if (u->ty != IT_W)
        return false;
      ld = u;
      st = nullptr;
      for (Inst* v : ld->users) {
        if (v->dead || v->op == Op::DbgValue)
          continue;
        if (st)
          return false;
        st = v;
      }
      if (!st || st->op != Op::Store || st->vol || st->args[1] != ld || st->args[0] == ld || st->size != ld->size)
        return false;
    } else if (u->op == Op::Store) {
      st = u;
      ld = st->args[1];
      if (!ld || ld->dead || ld->op != Op::Load || ld->vol || ld->ty != IT_W || ld->size != st->size || st->args[0] == ld)
        return false;
      for (Inst* v : ld->users)
        if (!v->dead && v->op != Op::DbgValue && v != st)
          return false;
    } else
      return false;
    if (ld->bb != st->bb)
      return false;
    u32 atLd = indexOf(ld->bb, ld), atSt = indexOf(st->bb, st);
    if (atLd >= atSt)
      return false;
    for (u32 k = atLd + 1; k < atSt; k++) {
      Inst* mid = ld->bb->insts[k];
      if (!mid->dead && !isPure(mid))
        return false;
    }
    Inst* other = u == ld ? st : ld;
    i64 ooff = 0;
    Inst* ob = addrBase(other->args[0], ooff);
    if (ob->op == Op::Slot && (u32)ob->imm == s)
      return false;
    return true;
  };
  for (u32 pass = 0; pass < 4; pass++) {
    u32 ns = f->slots.n;
    if (!ns)
      break;
    Vec<u8>& bad = scrByte;
    bad.assign(ns, 0);
    if (acc.n < ns)
      acc.resize(ns);
    for (u32 s = 0; s < ns; s++)
      acc[s].n = 0;
    Vec<u8>& offset = scrByte2;  // an access through slot + constant
    offset.assign(ns, 0);
    auto walk = [&](auto& self, u32 s, Inst* p, i64 off, u32 depth) -> void {
      for (Inst* u : p->users) {
        if (u->dead || u->op == Op::DbgValue)
          continue;
        if (access(u, p)) {
          acc[s].push(Acc{u, off});
          continue;
        }
        if (depth >= 8 || u->op != Op::Add || u->args[0] != p || !isC(u->args[1]) || u->args[1]->imm < 0 ||
            (u64)off + (u64)u->args[1]->imm > (u64)INT64_MAX) {
          bad[s] = 1;
          return;
        }
        offset[s] = 1;
        self(self, s, u, off + u->args[1]->imm, depth + 1);
        if (bad[s])
          return;
      }
    };
    for (Block* b : f->blocks)
      for (Inst* i : b->insts) {
        if (i->dead || i->op != Op::Slot)
          continue;
        u32 s = (u32)i->imm;
        if (!bad[s])
          walk(walk, s, i, 0, 0);
      }
    bool rerun = false;
    for (u32 s = 0; s < ns; s++) {
      if (bad[s] || !acc[s].n)
        continue;
      if (!offset[s]) {
        u32 sz0 = acc[s][0].u->size;
        bool uniform = true, hasNonCstore = false;
        for (const Acc& x : acc[s]) {
          if (x.u->size != sz0) {
            uniform = false;
            break;
          }
          hasNonCstore |= !cstore(x.u);
        }
        if (uniform && hasNonCstore)
          continue;
      }
      // constant stores and chunked copy pairs spanning fields split at them
      struct Wide {
        Acc x;
        Inst *ld, *st;
        bool isCs;
      };
      Vec<Acc> a;
      Vec<Wide> wide;
      for (Acc& x : acc[s]) {
        if (cstore(x.u))
          wide.push(Wide{x, nullptr, nullptr, true});
        else {
          Inst *ld, *st;
          if (copyPair(x.u, s, ld, st))
            wide.push(Wide{x, ld, st, false});
          else
            a.push(x);
        }
      }
      for (Wide& w : wide) {
        bool field = false, overlaps = false;
        i64 wl = w.x.off, wh = wl + w.x.u->size;
        for (Acc& x : a) {
          if (x.off == w.x.off && x.u->size == w.x.u->size)
            field = true;
          if (x.off < wh && x.off + x.u->size > wl)
            overlaps = true;
        }
        if (field || (!w.isCs && !overlaps))
          a.push(w.x);
      }
      auto byOff = [](const Acc& x, const Acc& y) { return x.off < y.off; };
      msort(a, byOff);
      // fields: one size per offset, inside the slot, apart from each other
      u32 groups = 0;
      bool ok = true;
      for (u32 k = 0; k < a.n && ok; k++) {
        if (a[k].off + a[k].u->size > (i64)f->slots[s].size)
          ok = false;
        if (!k || a[k].off != a[k - 1].off)
          groups++;
        else if (a[k].u->size != a[k - 1].u->size)
          ok = false;
        if (k && a[k].off != a[k - 1].off && a[k - 1].off + a[k - 1].u->size > a[k].off)
          ok = false;
      }
      // a wide store or copy covers fields whole (and aligned for copies)
      Vec<Wide> split;
      for (Wide& w : wide) {
        bool field = false;
        for (Acc& x : a)
          field |= x.u == w.x.u;
        if (field)
          continue;
        u32 covered = 0;
        for (u32 k = 0; k < a.n && ok; k++) {
          if (k && a[k].off == a[k - 1].off)
            continue;
          i64 lo = a[k].off, hi = lo + a[k].u->size, wl = w.x.off, wh = wl + w.x.u->size;
          if (hi <= wl || lo >= wh)
            continue;
          if (lo < wl || hi > wh)
            ok = false;
          if (!w.isCs && (u64)(lo - wl) % a[k].u->size != 0)
            ok = false;
          covered += a[k].u->size;
        }
        if (!w.isCs && (w.x.u->op == Op::Load ? covered != w.x.u->size : covered == 0))
          ok = false;
        split.push(w);
      }
      if (!ok || (groups == 1 && !offset[s] && !split.n))
        continue;
      auto fieldFloatTy = [&](u32 k, u32 fs) -> u8 {
        i64 lo = a[k].off;
        u8 ft = (a[k].u->op == Op::Store ? a[k].u->args[1] : a[k].u)->ty;
        if (!isFloatTy(ft) || floatBits(ft) != fs * 8)
          return IT_W;
        for (u32 j = k + 1; j < a.n && a[j].off == lo; j++)
          if ((a[j].u->op == Op::Store ? a[j].u->args[1] : a[j].u)->ty != ft)
            return IT_W;
        return ft;
      };
      // each field a wide store or copy covers gets its split access
      Vec<Acc> made;
      for (Wide& w : split) {
        if (w.isCs) {
          u64 v = (u64)w.x.u->args[1]->imm;
          u32 n = w.x.u->size;
          for (u32 k = 0; k < a.n; k++) {
            if (k && a[k].off == a[k - 1].off)
              continue;
            i64 lo = a[k].off;
            u32 fs = a[k].u->size;
            if (lo < w.x.off || lo + fs > w.x.off + n)
              continue;
            u64 fv = 0;
            for (u32 j = 0; j < fs; j++) {
              u32 m = (u32)(lo - w.x.off) + (M.bigEndian ? j : fs - 1 - j);
              u32 sh = 8 * (M.bigEndian ? n - 1 - m : m);
              fv = fv << 8 | (sh < 64 ? v >> sh & 0xff : 0);
            }
            // before the wide store; its address becomes the field's slot below
            u32 at = indexOf(w.x.u->bb, w.x.u);
            u8 ty = fieldFloatTy(k, fs);
            Inst* st = insertAt(w.x.u->bb, at, Op::Store, IT_VOID, w.x.u->loc);
            st->size = (u8)fs;
            addArg(st, w.x.u->args[0]);
            addArg(st, constBefore(st, ty != IT_W ? (i64)fv : canonW((i64)fv, M.wordBits), ty));
            made.push(Acc{st, lo});
          }
          kill(w.x.u);
          continue;
        }
        Inst *ld = w.ld, *st = w.st;
        if (ld->dead || st->dead)
          continue;
        bool isSrc = w.x.u == ld;
        Inst* other = isSrc ? st : ld;
        Inst* otherBase = other->args[0];
        u32 n = w.x.u->size;
        struct SplitCopy {
          Inst* nld;
          Inst* dst;
          u32 fs;
          u8 tc;
          i64 lo;
        };
        SmallVec<SplitCopy, 8> pend;
        for (u32 k = 0; k < a.n; k++) {
          if (k && a[k].off == a[k - 1].off)
            continue;
          i64 lo = a[k].off;
          u32 fs = a[k].u->size;
          if (lo < w.x.off || lo + fs > w.x.off + n)
            continue;
          u8 ty = fieldFloatTy(k, fs);
          u8 ftc = a[k].u->tc;
          for (u32 j = k + 1; j < a.n && a[j].off == lo; j++)
            if (a[j].u->tc != ftc) {
              ftc = TC_ANY;
              break;
            }
          i64 rel = lo - w.x.off;
          Inst* oaddr = otherBase;
          if (rel) {
            Inst* krel = constBefore(st, rel, IT_W);
            oaddr = insertAt(st->bb, indexOf(st->bb, st), Op::Add, IT_W, st->loc, otherBase);
            addArg(oaddr, krel);
          }
          Inst* nld = insertAt(st->bb, indexOf(st->bb, st), Op::Load, ty, ld->loc);
          nld->size = (u8)fs;
          nld->tc = isSrc ? ftc : (u8)TC_ANY;
          addArg(nld, isSrc ? w.x.u->args[0] : oaddr);
          pend.push(SplitCopy{nld, isSrc ? oaddr : w.x.u->args[0], fs, isSrc ? (u8)TC_ANY : ftc, lo});
        }
        for (const SplitCopy& p : pend) {
          Inst* nst = insertAt(st->bb, indexOf(st->bb, st), Op::Store, IT_VOID, st->loc);
          nst->size = (u8)p.fs;
          nst->tc = p.tc;
          addArg(nst, p.dst);
          addArg(nst, p.nld);
          made.push(Acc{isSrc ? p.nld : nst, p.lo});
        }
        kill(st);
        kill(ld);
        i64 ooff = 0;
        Inst* ob = addrBase(otherBase, ooff);
        if (ob->op == Op::Slot && (u32)ob->imm < ns) {
          bad[(u32)ob->imm] = 1;
          rerun = true;
        }
      }
      for (Acc& x : made)
        a.push(x);
      msort(a, byOff);
      Block* entry = f->blocks[0];
      Inst* ns2 = nullptr;
      for (u32 k = 0; k < a.n; k++) {
        if (!k || a[k].off != a[k - 1].off) {
          u32 sz = a[k].u->size;
          f->slots.push(Slot{sz, sz});
          ns2 = insertAt(entry, 0, Op::Slot, IT_W, f->loc);
          ns2->imm = f->slots.n - 1;
        }
        setArg(a[k].u, 0, ns2);
      }
      // markers of the old slot's address describe nothing now
      if (M.debug) {
        for (Block* b : f->blocks)
          for (Inst* i : b->insts)
            if (!i->dead && i->op == Op::DbgValue)
              for (Inst* x : i->args)
                if (x->op == Op::Slot && x->imm == (i64)s) {
                  kill(i);
                  break;
                }
        for (DbgVar& v : f->dbgVars)
          if (v.slot == (i32)s)
            v.slot = -1;
      }
      f->slots[s].size = 0;
      f->slots[s].align = 1;
      changed = true;
    }
    if (!rerun)
      break;
  }
  if (irEpoch == e0)
    sroaEpoch = e0;
  trimNestedVec(acc, 64, 1024);
}

void Opt::promote() {
  if (promoteEpoch == irEpoch)
    return;
  u64 e0 = irEpoch;
  u32 ns = f->slots.n;
  if (!ns) {
    promoteEpoch = e0;
    return;
  }
  Vec<u8>& bad = scrByte;
  Vec<u8>& kind = scrByte2;
  Vec<u8>& sizes = scrDem;
  bad.assign(ns, 0);
  kind.assign(ns, 0);
  sizes.assign(ns, 0);
  static Vec<Vec<Inst*>> acc;
  if (acc.n < ns)
    acc.resize(ns);
  for (u32 s = 0; s < ns; s++)
    acc[s].n = 0;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts) {
      if (i->dead || i->op != Op::Slot)
        continue;
      u32 s = (u32)i->imm;
      for (Inst* u : i->users) {
        if (u->op == Op::DbgValue)
          continue;
        Inst* v = u->op == Op::Store ? u->args[1] : u;
        u32 size = u->size;
        bool ok = (u->op == Op::Load || (u->op == Op::Store && v != i)) && u->args[0] == i && size && !u->vol &&
                  size <= f->slots[s].size &&
                  (isFloatTy(v->ty) ? floatBits(v->ty) == size * 8 : v->ty == IT_W && size * 8 <= M.wordBits);
        if (ok && kind[s] && (kind[s] != v->ty + 1 || sizes[s] != size))
          ok = false;
        if (!ok) {
          bad[s] = 1;
          continue;
        }
        kind[s] = (u8)(v->ty + 1);
        sizes[s] = (u8)size;
        acc[s].push(u);
      }
    }
  bool any = false;
  for (u32 s = 0; s < ns; s++)
    if (!bad[s] && acc[s].n) {
      any = true;
      break;
    }
  if (!any) {
    promoteEpoch = e0;
    trimNestedVec(acc, 64, 1024);
    return;
  }
  for (u32 k = 0; k < f->blocks.n; k++)
    f->blocks[k]->id = k;
  Vec<u32> mark, bseen;
  Vec<Block*> blks;
  u32 mgen = 0;
  Repair r(*this);
  bool promoted = false;
  for (u32 s = 0; s < ns; s++) {
    if (bad[s] || !acc[s].n)
      continue;
    u8 ty = (u8)(kind[s] - 1);
    r.reset(ty);
    Block* entry = f->blocks[0];
    Inst* zero = f->newConst(0, ty, entry, f->loc);
    entry->insts.insert(0, zero);
    r.none = zero;
    // in block order: the last store of each block defines its end
    if (++mgen == 0) {
      mark.fill(0);
      bseen.fill(0);
      mgen = 1;
    }
    if (mark.n < f->nextId)
      mark.resize(f->nextId);
    if (bseen.n < f->blocks.n)
      bseen.resize(f->blocks.n);
    blks.clear();
    for (Inst* a : acc[s]) {
      mark[a->id] = mgen;
      Block* b = a->bb;
      if (bseen[b->id] != mgen) {
        bseen[b->id] = mgen;
        blks.push(b);
      }
    }
    for (Block* b : blks)
      for (Inst* i : b->insts)
        if (i->id < mark.n && mark[i->id] == mgen && i->op == Op::Store)
          r.define(b, i->args[1]);
    Vec<i32> vars;
    if (M.debug)
      for (u32 v = 0; v < f->dbgVars.n; v++)
        if (f->dbgVars[v].slot == (i32)s) {
          vars.push((i32)v);
          f->dbgVars[v].slot = -1;
        }
    for (Block* b : blks) {
      Inst* cur = nullptr;
      for (u32 k = 0; k < b->insts.n; k++) {
        Inst* i = b->insts[k];
        // a phi the repair inserts here shifts the instructions
        if (i->dead || i->id >= mark.n || mark[i->id] != mgen || (i->op != Op::Load && i->op != Op::Store))
          continue;
        if (i->op == Op::Store) {
          cur = i->args[1];
          for (i32 v : vars) {
            Inst* d = f->emitAt(b, ++k, Op::DbgValue, IT_VOID, i->loc, cur);
            d->imm = v;
          }
          kill(i);
          continue;
        }
        Inst* v = cur ? cur : r.atEntry(b);
        if (i->size * 8u >= M.wordBits || isFloatTy(ty)) {
          r.subst(i, v);
          replace(i, v);
        } else
          toExt(i, v);
      }
    }
    f->slots[s].size = 0;
    f->slots[s].align = 1;
    changed = promoted = true;
  }
  if (!promoted && irEpoch == e0)
    promoteEpoch = e0;
  trimNestedVec(acc, 64, 1024);
}

// A slot that is only written, at its address plus constants (nothing
// reads it, its address does not escape), needs none of its stores.
void Opt::deadSlots() {
  if (deadSlotsEpoch == irEpoch)
    return;
  u64 e0 = irEpoch;
  u32 ns = f->slots.n;
  if (!ns) {
    deadSlotsEpoch = e0;
    return;
  }
  Vec<u8>& bad = scrByte;
  bad.assign(ns, 0);
  static Vec<Vec<Inst*>> stores;
  if (stores.n < ns)
    stores.resize(ns);
  for (u32 s = 0; s < ns; s++)
    stores[s].n = 0;
  Vec<Inst*>& work = scrInsts;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts) {
      if (i->dead || i->op != Op::Slot)
        continue;
      u32 s = (u32)i->imm;
      work.clear();
      work.push(i);
      while (work.n && !bad[s]) {
        Inst* a = work.back();
        work.pop();
        for (Inst* u : a->users) {
          if (u->op == Op::DbgValue)
            continue;
          if (u->op == Op::Add && u->args[0] == a && isC(u->args[1]))
            work.push(u);
          else if ((u->op == Op::Store || u->op == Op::VStore) && u->args[0] == a && u->args[1] != a && !u->vol)
            stores[s].push(u);
          else {
            bad[s] = 1;
            break;
          }
        }
      }
    }
  bool killed = false;
  for (u32 s = 0; s < ns; s++) {
    if (bad[s] || !stores[s].n)
      continue;
    for (Inst* st : stores[s])
      if (!st->dead) {
        kill(st);
        killed = true;
      }
    if (M.debug)
      for (DbgVar& v : f->dbgVars)
        if (v.slot == (i32)s)
          v.slot = -1;
    f->slots[s].size = 0;
    f->slots[s].align = 1;
  }
  if (!killed && irEpoch == e0)
    deadSlotsEpoch = e0;
  trimNestedVec(stores, 64, 1024);
}

// an extension of a load that extends from no more bits (zero extension
// from fewer bits is both)
bool Opt::loadExtends(Inst* e) {
  Inst* a = e->args[0];
  if ((e->op != Op::SExt && e->op != Op::ZExt) || a->op != Op::Load || a->ty != IT_W)
    return false;
  u32 w = a->size * 8u;
  return w <= (u32)e->imm && (a->sign == (e->op == Op::SExt) || (!a->sign && w < (u32)e->imm));
}

// a load whose users read no more than its bytes zero extends, the plain
// form on every target; extensions it already does are removed first. One
// whose users read fewer bytes reads only those (the low end of the word:
// at its start little endian, its end big endian; LLVM's ReduceLoadWidth)
void Opt::narrowLoads() {
  for (Block* b : f->blocks)
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (i->dead || i->op != Op::Load || i->ty != IT_W || !i->lowBits)
        continue;
      u32 n = 1;
      while (n * 8 < i->lowBits)
        n *= 2;
      // only where a mask or zero extension then goes (an x86 and of
      // memory with a narrower mask stays one instruction)
      bool gone = false;
      for (Inst* u : i->users) {
        if (u->dead)
          continue;
        gone |= u->op == Op::ZExt && (u32)u->imm >= 8 * n;
        for (u32 j = 0; j < 2 && u->op == Op::And; j++)
          gone |= u->args[j] == i && isC(u->args[1 - j]) && ((u64)u->args[1 - j]->imm & lowMask(8 * n)) == lowMask(8 * n);
      }
      if (!i->vol && n < i->size && gone) {
        if (M.bigEndian) {
          Inst* a = make(Op::Add, i->args[0], constBefore(i, i->size - n, IT_W), b, i->loc);
          k += 1;
          putAt(b, k++, a);
          setArg(i, 0, a);
        }
        i->size = (u8)n;
        i->sign = false;
        irEpoch++;
        memEpoch++;
        changed = true;
      }
      if (i->sign && i->lowBits <= i->size * 8u) {
        bool ext = false;
        for (Inst* u : i->users)
          ext |= !u->dead && loadExtends(u);
        if (!ext) {
          i->sign = false;
          irEpoch++;
          memEpoch++;
          changed = true;
        }
      } else if (!i->sign && !i->vol && i->size * 8u < M.wordBits && i->lowBits <= i->size * 8u) {
        bool sext = false, zext = false;
        for (Inst* u : i->users) {
          if (u->dead || u->op == Op::DbgValue)
            continue;
          sext |= u->op == Op::SExt && (u32)u->imm == i->size * 8u;
          zext |= u->op == Op::ZExt && (u32)u->imm == i->size * 8u;
        }
        if (sext && !zext) {
          i->sign = true;
          i->zeroAbove = 0;
          irEpoch++;
          memEpoch++;
          changed = true;
        }
      }
    }
}

RIVR_NOINLINE Inst* Opt::addrObjSlow(Inst* a) {
  if (aoEpoch != irEpoch) {
    if (aoSeen.n < f->nextId) {
      aoSeen.resize(f->nextId);
      aoVal.resize(f->nextId);
    }
    if (!++aoGen) {
      aoSeen.fill(0);
      aoGen = 1;
    }
    aoEpoch = irEpoch;
  }
  if (a->id >= aoSeen.n)
    return addrObject(a);
  if (aoSeen[a->id] != aoGen) {
    aoVal[a->id] = addrObject(a);
    aoSeen[a->id] = aoGen;
  }
  return aoVal[a->id];
}

void Opt::slotEscapeAnalysis() {
  if (escEpoch == memEpoch && escCfgEpoch == f->cfgEpoch)
    return;
  u32 ns = f->slots.n, nb = f->blocks.n;
  for (u32 k = 0; k < nb; k++)
    f->blocks[k]->id = k;
  slotEscapes.resize(ns);
  if (ns)
    slotEscapes.fill(0);
  if (globalEscapes.n < M.globals.n)
    globalEscapes.resize(M.globals.n);
  if (!++globalEscSeq) {
    globalEscapes.fill(0);
    globalEscSeq = 1;
  }
  globalEscGen = globalEscSeq;
  slotBit.resize(ns);
  if (ns)
    slotBit.fill(-1);
  slotReachW = 0;
  static Vec<Vec<Inst*>> esc;
  if (esc.n < ns)
    esc.resize(ns);
  for (u32 s = 0; s < ns; s++)
    esc[s].n = 0;
  bool anySlotEsc = false;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts) {
      if (i->dead)
        continue;
      if (ns && i->op == Op::Slot && addressEscapes(i, &esc[(u32)i->imm])) {
        slotEscapes[(u32)i->imm] = 1;
        anySlotEsc = true;
      } else if (i->op == Op::Global && globalPrivate((u32)i->imm) && addressEscapes(i)) {
        globalEscapes[(u32)i->imm] = globalEscGen;
      }
    }
  if (anySlotEsc) {
    static Vec<u32> cands;
    cands.clear();
    struct LocalUse {
      u32 slot, block;
    };
    static Vec<LocalUse> local;
    local.clear();
    auto transient = [&](Inst* u, u32 s) {
      if (u->op != Op::Call)
        return false;
      IRFunc* g = M.funcs[(u32)u->imm];
      // Legalization can expand an argument into several words.
      if (g->exported || (!g->blocks.n && !g->noCapture.n) || g->nparams != u->args.n)
        return false;
      auto& nc = g->noCapture;
      if (!nc.n)
        nc.resize(g->nparams);
      bool found = false;
      for (u32 j = 0; j < u->args.n; j++) {
        Inst* o = addrObj(u->args[j]);
        if (o && o->op == Op::Slot && (u32)o->imm == s) {
          if (!nc[j]) {
            if (g->blocks.n)
              for (Inst* a : g->blocks[0]->insts)
                if (!a->dead && a->op == Op::Arg && a->imm == j)
                  nc[j] = !nc[j] && !a->aux && a->ty == IT_W && !addressEscapes(a) ? 1 : 2;
            if (!nc[j])
              nc[j] = 2;
          }
          if (nc[j] != 1)
            return false;
          found = true;
        }
      }
      return found;
    };
    Block* entry = f->blocks[0];
    for (u32 s = 0; s < ns; s++) {
      if (!slotEscapes[s])
        continue;
      bool fromEntry = false;
      u32 n = 0;
      for (Inst* u : esc[s])
        if (transient(u, s))
          local.push(LocalUse{s, u->bb->id});
        else {
          fromEntry |= u->bb == entry;
          esc[s][n++] = u;
        }
      esc[s].n = n;
      if (!fromEntry)
        cands.push(s);
    }
    if (cands.n == 1) {
      static Vec<Block*> work;
      work.reserve(nb);
      u32 s = cands[0];
      slotReachW = 1;
      slotBit[s] = 0;
      slotReachBits.resize(nb);
      u64* rp = slotReachBits.p;
      if (nb)
        memset(rp, 0, (size_t)nb * sizeof(u64));
      Block** wp = work.p;
      u32 wn = 0;
      for (Inst* u : esc[s])
        if (!rp[u->bb->id]) {
          rp[u->bb->id] = 1;
          wp[wn++] = u->bb;
        }
      while (wn) {
        Block* b = wp[--wn];
        Block** sp = b->succs.p;
        u32 sn = b->succs.n;
        for (u32 k = 0; k < sn; k++) {
          Block* x = sp[k];
          if (!rp[x->id]) {
            rp[x->id] = 1;
            wp[wn++] = x;
          }
        }
      }
      trimScratchVec(work);
    } else if (cands.n > 1) {
      // bit-parallel forward reachability over all escaping slots at once
      u32 K = cands.n, W = (K + 63) / 64;
      slotReachW = W;
      slotReachBits.resize(nb * W);
      u64* rp = slotReachBits.p;
      if (nb)
        memset(rp, 0, (size_t)nb * W * sizeof(u64));
      for (u32 j = 0; j < K; j++) {
        slotBit[cands[j]] = (i32)j;
        u64 bit = 1ull << (j & 63);
        u32 w = j >> 6;
        for (Inst* u : esc[cands[j]])
          rp[u->bb->id * W + w] |= bit;
      }
      const Vec<Block*>& po = irRPO(f);
      for (bool again = true; again;) {
        again = false;
        for (Block* b : po) {
          u64* rb = rp + b->id * W;
          Block** sp = b->succs.p;
          u32 sn = b->succs.n;
          for (u32 k = 0; k < sn; k++) {
            u64* rs = rp + sp[k]->id * W;
            for (u32 w = 0; w < W; w++) {
              u64 nv = rs[w] | rb[w];
              if (nv != rs[w]) {
                rs[w] = nv;
                again = true;
              }
            }
          }
        }
      }
    }
    // A noncapturing call can still read and write its arguments in this block.
    for (LocalUse u : local) {
      i32 bit = slotBit[u.slot];
      if (bit >= 0)
        slotReachBits[u.block * slotReachW + ((u32)bit >> 6)] |= 1ull << (bit & 63);
    }
    trimScratchVec(cands);
    trimScratchVec(local);
  }
  trimNestedVec(esc, 64, 1024);
  escEpoch = memEpoch;
  escCfgEpoch = f->cfgEpoch;
}

// no escaping use of slot s leads to block b: its address is not out yet
RIVR_NOINLINE bool Opt::slotPrivateAt(u32 s, Block* b) {
  if (s >= slotEscapes.n)
    return false;
  if (!slotEscapes[s])
    return true;
  i32 bit = slotBit[s];
  if (bit < 0)
    return false;
  u32 idx = b->id * slotReachW + ((u32)bit >> 6);
  return idx < slotReachBits.n && !(slotReachBits[idx] >> (bit & 63) & 1);
}

// an object no pointer of other code or of unknown origin can reach
bool Opt::privateObject(Inst* obj) {
  if (!obj)
    return false;
  if (obj->op == Op::Slot)
    return obj->imm < slotEscapes.n && !slotEscapes[(u32)obj->imm];
  return globalPrivate((u32)obj->imm);
}

// whether a store of n bytes at address s (n 0: unknown) may write the
// bytes a load of m bytes at address l reads
// at: the store's block, for slots private only before their escape
RIVR_NOINLINE bool Opt::mayAlias(Inst* s, u32 n, Inst* l, u32 m, Block* at, u8 cs, u8 cl) {
  Inst *os = addrObj(s), *ol = addrObj(l);
  if (readOnlyObject(M, ol))
    return false;
  if (distinctObjects(os, ol))
    return false;
  if (at && !os && ol && ol->op == Op::Slot && slotPrivateAt((u32)ol->imm, at))
    return false;
  if (at && !ol && os && os->op == Op::Slot && slotPrivateAt((u32)os->imm, at))
    return false;
  if ((!os && ol && privateObject(ol)) || (!ol && os && privateObject(os)))
    return false;
  i64 ds, dl;
  Inst *bs = addrBase(s, ds), *bl = addrBase(l, dl);
  if (sameObject(bs, bl))
    return constOffsetsOverlap(ds, n, dl, m);
  ScaledAddr sa = decomposeScaledAddr(s, true), la = decomposeScaledAddr(l, true);
  if (sa.idx && sa.idx == la.idx && sa.sh == la.sh && sameObject(sa.base, la.base))
    return constOffsetsOverlap(sa.off, n, la.off, m);
  Inst *rs, *rl;
  i64 loS, hiS, loL, hiL;
  if (addrRange(s, n, rs, loS, hiS) && addrRange(l, m, rl, loL, hiL) && sameObject(rs, rl))
    return loS < hiL && loL < hiS;
  // symbolic difference: same base/IV differing by a non-zero scaled stride
  // (e.g. data[i] vs data[i + 2*dual] with dual > 0)
  if (n && m && at && domEpoch == f->cfgEpoch) {
    Inst *ps = bs, *pl = bl;
    i64 os = ds, ol = dl;
    // peel matching same-step induction phis in the same header
    if (ps->op == Op::Phi && pl->op == Op::Phi && ps->bb == pl->bb && ps->args.n == 2 && pl->args.n == 2) {
      auto stepOf = [](Inst* phi, Inst* arg) -> Inst* {
        if (arg->op != Op::Add)
          return nullptr;
        return arg->args[0] == phi ? arg->args[1] : arg->args[1] == phi ? arg->args[0]
                                                                        : nullptr;
      };
      for (u32 k = 0; k < 2; k++) {
        Inst *st1 = stepOf(ps, ps->args[k]), *st2 = stepOf(pl, pl->args[k]);
        if (st1 && st1 == st2) {
          i64 d1, d2;
          ps = addrBase(ps->args[1 - k], d1);
          pl = addrBase(pl->args[1 - k], d2);
          os += d1;
          ol += d2;
          break;
        }
      }
    }
    // peel a shared addend (e.g. (a + idx) vs (b + idx))
    bool inb = false;
    for (u32 depth = 0; depth < 4 && ps->op == Op::Add && pl->op == Op::Add; depth++)
      if (ps->args[1] == pl->args[1]) {
        inb |= ps->ptr && pl->ptr;
        ps = ps->args[0];
        pl = pl->args[0];
      } else if (ps->args[0] == pl->args[0]) {
        inb |= ps->ptr && pl->ptr;
        ps = ps->args[1];
        pl = pl->args[1];
      } else if (ps->args[0] == pl->args[1]) {
        inb |= ps->ptr && pl->ptr;
        ps = ps->args[1];
        pl = pl->args[0];
      } else if (ps->args[1] == pl->args[0]) {
        inb |= ps->ptr && pl->ptr;
        ps = ps->args[0];
        pl = pl->args[1];
      } else
        break;
    Inst* diff = nullptr;
    i64 da = os, db = ol;
    u32 na = n, nb = m, sh = 0;
    {
      Inst *ts = ps, *tl = pl;
      i64 tas = da, tbl = db;
      u32 shs = 0, shl = 0;
      auto peelShl = [&](Inst*& p, i64& off, u32& s) {
        while (p->op == Op::Shl && isC(p->args[1]) && p->args[1]->imm > 0 && p->args[1]->imm <= 8 &&
               s + (u32)p->args[1]->imm <= 8 && s + (u32)p->args[1]->imm < M.wordBits) {
          u32 ns = s + (u32)p->args[1]->imm;
          Inst* q = p->args[0];
          if (q->op == Op::Add && isC(q->args[1])) {
            __int128 sc = (__int128)q->args[1]->imm << ns;
            __int128 lo = -((__int128)1 << (M.wordBits - 2)), hi = ((__int128)1 << (M.wordBits - 2)) - 1;
            if (sc < lo || sc > hi)
              break;
            off += (i64)sc;
            q = q->args[0];
          }
          s = ns;
          p = q;
        }
      };
      peelShl(ts, tas, shs);
      peelShl(tl, tbl, shl);
      if (shs && shs == shl) {
        sh = shs;
        ps = ts;
        pl = tl;
        da = tas;
        db = tbl;
      }
    }
    if (ps == pl) {
      u64 wm = M.wordBits == 64 ? ~0ull : (1ull << M.wordBits) - 1;
      return (((u64)(da - db)) & wm) < nb || (((u64)(db - da)) & wm) < na;
    }
    Inst* diffAdd = nullptr;
    if (ps->op == Op::Add && (ps->args[0] == pl || ps->args[1] == pl)) {
      diff = ps->args[0] == pl ? ps->args[1] : ps->args[0];
      diffAdd = ps;
    } else if (pl->op == Op::Add && (pl->args[0] == ps || pl->args[1] == ps)) {
      diff = pl->args[0] == ps ? pl->args[1] : pl->args[0];
      diffAdd = pl;
      std::swap(da, db);
      std::swap(na, nb);
    }
    if (diff) {
      Inst* k = nullptr;
      u64 stride = 0;
      if (sh) {
        k = diff;
        stride = 1ull << sh;
      } else if (diff->op == Op::Shl && isC(diff->args[1]) && diff->args[1]->imm > 0 && diff->args[1]->imm < 32) {
        k = diff->args[0];
        stride = 1ull << (u32)diff->args[1]->imm;
      } else if (diff->op == Op::Mul && isC(diff->args[1]) && diff->args[1]->imm > 0 && diff->args[1]->imm < (1ll << 32)) {
        k = diff->args[0];
        stride = (u64)diff->args[1]->imm;
      }
      if (k && stride && (__int128)db + nb - da <= (__int128)stride) {
        u32 W = M.wordBits;
        u64 wmask = W == 64 ? ~0ull : (1ull << W) - 1;
        auto clampMin = [](u64& a, u64 b) {
          if (b < a)
            a = b;
        };
        auto upperBound = [&](Inst* v, bool nonNeg) -> u64 {
          u64 hi = wmask;
          if (isC(v))
            return (u64)v->imm & wmask;
          if (v->zeroAbove && v->zeroAbove < W)
            clampMin(hi, (1ull << v->zeroAbove) - 1);
          if (v->op == Op::ZExt && v->imm > 0 && v->imm < W)
            clampMin(hi, (1ull << (u32)v->imm) - 1);
          if (nonNeg && v->op == Op::SExt && v->imm > 1 && v->imm < W)
            clampMin(hi, (1ull << ((u32)v->imm - 1)) - 1);
          if (v->op == Op::And && isC(v->args[1]))
            clampMin(hi, (u64)v->args[1]->imm & wmask);
          if (v->op == Op::ShrL && isC(v->args[1]) && v->args[1]->imm > 0 && v->args[1]->imm < W)
            clampMin(hi, (1ull << (W - (u32)v->args[1]->imm)) - 1);
          if (nonNeg && v->op == Op::ShrA && isC(v->args[1]) && v->args[1]->imm > 0 && v->args[1]->imm < W - 1)
            clampMin(hi, (1ull << (W - 1 - (u32)v->args[1]->imm)) - 1);
          return hi;
        };
        // prove k >= 1 and an upper bound maxK so k * stride cannot wrap mod 2^W
        bool pos = isC(k) && k->imm >= 1 && (u64)k->imm <= (1ull << (W - 1)) - 1;
        // a doubling recurrence phi(c0, shl(phi, s)) with positive constant c0, s
        // stays >= 1 if every shift is guarded below the overflow threshold
        u32 pow2Shift = 0;
        Inst* pow2Step = nullptr;
        if (k->op == Op::Phi && k->args.n == 2 && (stride & (stride - 1)) == 0 && stride <= 256) {
          for (u32 pi = 0; pi < 2; pi++) {
            Inst *init = k->args[pi], *step = k->args[1 - pi];
            if (isC(init) && init->imm >= 1 && (u64)init->imm <= 64 && step->op == Op::Shl && step->args[0] == k &&
                isC(step->args[1]) && step->args[1]->imm >= 1 && step->args[1]->imm < 8) {
              pow2Shift = (u32)step->args[1]->imm;
              pow2Step = step;
              break;
            }
          }
        }
        u64 maxK = wmask, maxStepS = wmask, maxStepU = wmask;
        for (Block* cur = at; cur;) {
          i32 pid = idom[cur->id];
          if (pid < 0 || (u32)pid == cur->id)
            break;
          Block* p = f->blocks[(u32)pid];
          Inst* t = p->term();
          if (t && t->op == Op::CondBr && t->tgt[0] != t->tgt[1]) {
            auto edgeDom = [&](Block* tgt) {
              if (tgt == p || !dominates(tgt, at) || !dominates(p, tgt))
                return false;
              for (Block* q : tgt->preds)
                if (q != p && !dominates(tgt, q))
                  return false;
              return true;
            };
            bool onTrue = edgeDom(t->tgt[0]);
            bool onFalse = !onTrue && edgeDom(t->tgt[1]);
            bool domStep = pow2Step && (onTrue || onFalse) && dominates(onTrue ? t->tgt[0] : t->tgt[1], pow2Step->bb);
            auto clampS = [&](u64 b) {
              clampMin(maxK, b);
              if (domStep)
                clampMin(maxStepS, b);
            };
            auto clampU = [&](u64 b) {
              clampMin(maxK, b);
              if (domStep)
                clampMin(maxStepU, b);
            };
            Inst* c = t->args[0];
            if (!c->imm) {
              if (onTrue) {
                if ((c->op == Op::LtS && c->args[1] == k && isC(c->args[0]) && c->args[0]->imm >= 0) ||
                    (c->op == Op::LeS && c->args[1] == k && isC(c->args[0]) && c->args[0]->imm >= 1))
                  pos = true;
                else if (c->op == Op::LtS && c->args[0] == k) {
                  if (isC(c->args[1]) && c->args[1]->imm >= 1)
                    clampS((u64)(c->args[1]->imm - 1));
                  else if (!isC(c->args[1])) {
                    u64 ub = upperBound(c->args[1], true);
                    if (ub >= 1)
                      clampS(ub - 1);
                  }
                } else if (c->op == Op::LeS && c->args[0] == k) {
                  if (isC(c->args[1]) && c->args[1]->imm >= 0)
                    clampS((u64)c->args[1]->imm);
                  else if (!isC(c->args[1]))
                    clampS(upperBound(c->args[1], true));
                } else if (c->op == Op::LtU && c->args[0] == k) {
                  u64 ub = upperBound(c->args[1], false);
                  if (ub >= 1)
                    clampU(ub - 1);
                } else if (c->op == Op::LeU && c->args[0] == k)
                  clampU(upperBound(c->args[1], false));
              } else if (onFalse) {
                if ((c->op == Op::LeS && c->args[0] == k && isC(c->args[1]) && c->args[1]->imm >= 0) ||
                    (c->op == Op::LtS && c->args[0] == k && isC(c->args[1]) && c->args[1]->imm >= 1))
                  pos = true;
                else if (c->op == Op::LeS && c->args[1] == k) {
                  if (isC(c->args[0]) && c->args[0]->imm >= 1)
                    clampS((u64)(c->args[0]->imm - 1));
                  else if (!isC(c->args[0])) {
                    u64 ub = upperBound(c->args[0], true);
                    if (ub >= 1)
                      clampS(ub - 1);
                  }
                } else if (c->op == Op::LtS && c->args[1] == k) {
                  if (isC(c->args[0]) && c->args[0]->imm >= 0)
                    clampS((u64)c->args[0]->imm);
                  else if (!isC(c->args[0]))
                    clampS(upperBound(c->args[0], true));
                } else if (c->op == Op::LeU && c->args[1] == k) {
                  u64 ub = upperBound(c->args[0], false);
                  if (ub >= 1)
                    clampU(ub - 1);
                } else if (c->op == Op::LtU && c->args[1] == k)
                  clampU(upperBound(c->args[0], false));
              }
            }
          }
          cur = p;
        }
        if (pow2Shift && (maxStepS < (1ull << (W - 1 - pow2Shift)) || maxStepU < (1ull << (W - pow2Shift))))
          pos = true;
        if (pos) {
          clampMin(maxK, (1ull << (W - 1)) - 1);
          clampMin(maxK, upperBound(k, true));
          if (pow2Shift && (inb || (diffAdd && diffAdd->ptr)))
            clampMin(maxK, ((1ull << (W - 1)) - 1) / stride);
          if ((__int128)maxK * stride + da + na - db <= ((__int128)1 << W))
            return false;
        }
      }
    }
  }
  return classesAlias(M, cs, cl);
}

static bool sameVl(Inst* a, Inst* b) {
  return a == b || (a->op == Op::Const && b->op == Op::Const && a->imm == b->imm);
}

// the value a load of l's size reads where store s wrote v: v itself for
// word, float and matching vector accesses, else extended like the load;
// null if the types differ. The load becomes the extension in place.
RIVR_NOINLINE bool Opt::forwards(Inst* l, Inst* s) {
  Inst* v = s->args[1];
  if (l->op == Op::VLoad) {
    if (s->size != l->size || !sameAddr(s->args[0], l->args[0]))
      return false;
    if (s->op != Op::VStore || s->args.n != 3 || l->args.n != 2 || s->imm || l->imm)
      return false;
    if ((s->aux != 0 && s->aux != 2) || (l->aux != 0 && l->aux != 2))
      return false;
    if (l->ty != v->ty || l->size != laneBytes(l->ty) || !sameVl(s->args[2], l->args[1]))
      return false;
    return s->bb == l->bb || (M.vec.bytes && isC(s->args[2]));
  }
  if (l->op != Op::Load || s->op != Op::Store)
    return false;
  if (s->size == l->size && sameAddr(s->args[0], l->args[0])) {
    if (isFloatTy(l->ty) || isFloatTy(v->ty)) {
      if (l->ty == v->ty)
        return true;
      u8 fty = isFloatTy(l->ty) ? l->ty : v->ty;
      u8 ity = isFloatTy(l->ty) ? v->ty : l->ty;
      return ity == IT_W && floatBits(fty) == s->size * 8u && s->size * 8u <= M.wordBits;
    }
    return l->ty == IT_W && v->ty == IT_W;
  }
  if (l->ty != IT_W || v->ty != IT_W || s->size <= l->size || !l->size)
    return false;
  i64 soff = 0, loff = 0;
  Inst *sb = addrBase(s->args[0], soff), *lb = addrBase(l->args[0], loff);
  return sameAddr(sb, lb) && soff <= loff && loff + (i64)l->size <= soff + (i64)s->size;
}

RIVR_NOINLINE bool Opt::forwardStore(Inst* l, Inst* s) {
  Inst* v = s->args[1];
  if (!forwards(l, s))
    return false;
  if (l->op == Op::VLoad) {
    replace(l, v);
    return true;
  }
  if (isFloatTy(l->ty) || isFloatTy(v->ty)) {
    if (l->ty == v->ty) {
      replace(l, v);
      return true;
    }
    if (l->ty == IT_W && l->size * 8u < M.wordBits) {
      u32 at = 0;
      while (at < l->bb->insts.n && l->bb->insts[at] != l)
        at++;
      Inst* bc = insertAt(l->bb, at, Op::Bitcast, IT_W, l->loc, v);
      toExt(l, bc);
      return true;
    }
    for (Inst* a : l->args)
      removeUser(a, l);
    l->args.clear();
    l->op = Op::Bitcast;
    l->imm = 0;
    l->size = 0;
    l->sign = false;
    l->aux = 0;
    l->tc = TC_ANY;
    l->lowBits = 0;
    l->ptr = false;
    addArg(l, v);
    changed = true;
    return true;
  }
  if (l->ty != IT_W || v->ty != IT_W)
    return false;
  if (s->size > l->size) {
    i64 soff = 0, loff = 0;
    addrBase(s->args[0], soff);
    addrBase(l->args[0], loff);
    u32 sh = (u32)(M.bigEndian ? (soff + (i64)s->size) - (loff + (i64)l->size) : loff - soff) * 8u;
    if (sh) {
      u32 at = 0;
      while (at < l->bb->insts.n && l->bb->insts[at] != l)
        at++;
      Inst* r = insertAt(l->bb, at, Op::ShrL, IT_W, l->loc, v);
      addArg(r, constBefore(r, (i64)sh, IT_W));
      v = r;
    }
  }
  if (l->size * 8u >= M.wordBits) {
    replace(l, v);
    return true;
  }
  toExt(l, v);
  return true;
}

// a narrow load becomes the extension of v from the load's width
RIVR_NOINLINE void Opt::toExt(Inst* l, Inst* v) {
  for (Inst* a : l->args)
    removeUser(a, l);
  l->args.clear();
  l->op = l->sign ? Op::SExt : Op::ZExt;
  l->imm = l->size * 8;
  l->size = 0;
  l->sign = false;
  l->aux = 0;
  addArg(l, v);
  changed = true;
}

// A load of the same address, size and lanes as one available on every
// path to it (no store that may alias, no call in between) is that load,
// and a load of what an available store wrote is the stored value.
// Blocks in reverse postorder take what all predecessors provide; a
// predecessor not visited yet (a loop's back edge) provides nothing.
// the transfer of block b on the available accesses av; with apply,
// loads are replaced (the analysis only follows what would happen)
static inline void copyInstVec(Vec<Inst*>& dst, const Vec<Inst*>& src) {
  dst.reserve(src.n);
  dst.n = src.n;
  if (src.n)
    memcpy(dst.p, src.p, src.n * sizeof(Inst*));
}

RIVR_NOINLINE static bool usedInAddr(Inst* l) {
  if (l->ty != IT_W)
    return false;
  for (Inst* u : l->users) {
    if (u->dead)
      continue;
    Op op = u->op;
    if (op == Op::Add || op == Op::Sub || op == Op::Phi || op == Op::VLoad || op == Op::VStore)
      return true;
    if ((op == Op::Load || op == Op::Store) && u->args.n && u->args[0] == l)
      return true;
  }
  return false;
}

static inline u64 baseHash(Inst* base) {
  u64 k;
  if (fixedAddr(base)) {
    k = ((u64)base->op << 48) ^ ((u64)base->ty << 40) ^ ((u64)base->aux << 32) ^ (u64)base->imm;
    k ^= 0x9e3779b97f4a7c15ull;
  } else {
    k = (u64)(uintptr_t)base;
  }
  k ^= k >> 30;
  k *= 0xbf58476d1ce4e5b9ull;
  k ^= k >> 27;
  return k;
}

static inline u32 objBucket(Inst* o) {
  u32 k = (u32)o->imm * 2u + (o->op == Op::Global ? 1u : 0u);
  return (k ^ (k >> 6)) & 63u;
}

RIVR_NOINLINE void Opt::transferLoads(Block* b, const MemOp* ops, u32 nops, Vec<Inst*>& av, bool apply) {
  const u32 CAP = 128;
  const u32 BKT = 64;
  const MemOp* all = scrMemOps.p;
  const u32* idxMap = memOpIdx.p;

  auto applyLoadMatch = [this, apply](Inst* i, Inst* st, Inst* same, Inst* wid) RIVR_NOINLINE -> bool {
    if (st) {
      if (apply) {
        if (usedInAddr(i) || st->args[1]->op == Op::Slot || st->args[1]->op == Op::Global)
          memOpsEpoch = 0;
        forwardStore(i, st);
      }
      return true;
    }
    if (same) {
      if (apply) {
        if (usedInAddr(i))
          memOpsEpoch = 0;
        replace(i, same);
      }
      return true;
    }
    if (wid) {
      if (apply) {
        Inst* v = wid;
        if (wid->size > i->size) {
          i64 aoff = 0, ioff = 0;
          addrBase(wid->args[0], aoff);
          addrBase(i->args[0], ioff);
          u32 sh = (u32)(M.bigEndian ? (aoff + (i64)wid->size) - (ioff + (i64)i->size) : ioff - aoff) * 8u;
          if (sh) {
            u32 at = 0;
            while (at < i->bb->insts.n && i->bb->insts[at] != i)
              at++;
            Inst* r = insertAt(i->bb, at, Op::ShrL, IT_W, i->loc, v);
            addArg(r, constBefore(r, (i64)sh, IT_W));
            v = r;
          }
        }
        if (i->size * 8u >= M.wordBits) {
          if (usedInAddr(i))
            memOpsEpoch = 0;
          replace(i, v);
        } else {
          toExt(i, v);
        }
      }
      return true;
    }
    return false;
  };

  auto runFlat = [&](u32 startIdx) {
    for (u32 idx = startIdx; idx < nops; idx++) {
      const MemOp& im = ops[idx];
      Inst* i = im.i;
      if (i->dead)
        continue;
      bool fresh = !apply || memOpsEpoch != 0;
      // calls write globals by name, but no slot whose address stays here;
      // volatile accesses order those of memory other hands may reach
      if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->vol) {
        if (!av.n)
          continue;
        bool dropScalableVec = !M.vec.bytes && (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm);
        bool vstore = i->vol && (i->op == Op::Store || i->op == Op::VStore);
        u32 isz = vstore ? (fresh ? im.size : irAccessBytes(i)) : 0;
        u32 w = 0;
        for (u32 k = 0; k < av.n; k++) {
          Inst* x = av[k];
          if (dropScalableVec && (x->op == Op::VLoad || x->op == Op::VStore))
            continue;
          Inst* o;
          u32 xsz;
          bool ro, oPriv;
          if (fresh) {
            const MemOp& xm = all[idxMap[x->id]];
            o = xm.obj;
            xsz = xm.size;
            ro = xm.ro;
            oPriv = xm.priv;
          } else {
            o = addrObj(x->args[0]);
            xsz = irAccessBytes(x);
            ro = readOnly(o);
            oPriv = o && privateObject(o);
          }
          bool priv = ro || (o && o->op == Op::Slot && slotPrivateAt((u32)o->imm, b)) ||
                      (i->vol && o && o->op == Op::Global && oPriv);
          if (priv && (!vstore || !mayAlias(i->args[0], isz, x->args[0], xsz, b, i->tc, x->tc)))
            av[w++] = x;
        }
        av.n = w;
        continue;
      }
      if (i->op == Op::Store || i->op == Op::VStore) {
        // a store of the exact value already held at the address is a no-op
        if (i->op == Op::Store) {
          bool red = false;
          bool imFixed = fresh && fixedAddr(im.base);
          for (Inst* x : av) {
            if (x->size != i->size)
              continue;
            if (fresh) {
              const MemOp& xm = all[idxMap[x->id]];
              if (xm.off != im.off ||
                  (xm.base != im.base && !(imFixed && xm.base->op == im.base->op && xm.base->imm == im.base->imm)))
                continue;
            }
            if (covers(x, i) && sameAddr(x->args[0], i->args[0]) &&
                ((x->op == Op::Store &&
                  (x->args[1] == i->args[1] ||
                   (isC(x->args[1]) && isC(i->args[1]) && x->args[1]->ty == i->args[1]->ty &&
                    x->args[1]->imm == i->args[1]->imm))) ||
                 (x->op == Op::Load && x == i->args[1]))) {
              red = true;
              break;
            }
          }
          if (red) {
            if (apply)
              kill(i);
            continue;
          }
        }
        if (av.n) {
          Inst* sa = i->args[0];
          u32 isz;
          Inst *os, *bs;
          bool osPriv;
          i64 ds = 0;
          if (fresh) {
            isz = im.size;
            os = im.obj;
            osPriv = im.priv;
            bs = im.base;
            ds = im.off;
          } else {
            isz = irAccessBytes(i);
            os = addrObj(sa);
            osPriv = os && privateObject(os);
            bs = addrBase(sa, ds);
          }
          bool osSlotPriv = os && os->op == Op::Slot && slotPrivateAt((u32)os->imm, b);
          bool bsFixed = fixedAddr(bs);
          u32 w = 0;
          for (u32 k = 0; k < av.n; k++) {
            Inst* x = av[k];
            u32 xsz;
            Inst *ol, *bl;
            bool ro, olPriv;
            i64 dl = 0;
            u8 xtc;
            if (fresh) {
              const MemOp& xm = all[idxMap[x->id]];
              xsz = xm.size;
              ol = xm.obj;
              ro = xm.ro;
              olPriv = xm.priv;
              bl = xm.base;
              dl = xm.off;
              xtc = xm.tc;
            } else {
              Inst* xa = x->args[0];
              xsz = irAccessBytes(x);
              ol = addrObj(xa);
              ro = readOnlyObject(M, ol);
              olPriv = ol && privateObject(ol);
              bl = addrBase(xa, dl);
              xtc = x->tc;
            }
            if (ro) {
              av[w++] = x;
              continue;
            }
            if (distinctObjects(os, ol)) {
              av[w++] = x;
              continue;
            }
            if (!os && ol && ol->op == Op::Slot && slotPrivateAt((u32)ol->imm, b)) {
              av[w++] = x;
              continue;
            }
            if (!ol && osSlotPriv) {
              av[w++] = x;
              continue;
            }
            if ((!os && olPriv) || (!ol && osPriv)) {
              av[w++] = x;
              continue;
            }
            if (bs == bl || (bsFixed && bs->op == bl->op && bs->imm == bl->imm)) {
              if (!constOffsetsOverlap(ds, isz, dl, xsz))
                av[w++] = x;
              continue;
            }
            Inst* xa = x->args[0];
            if (!classesAlias(M, i->tc, xtc)) {
              ScaledAddr d1 = decomposeScaledAddr(sa, true), d2 = decomposeScaledAddr(xa, true);
              bool idxSame = d1.idx && d1.idx == d2.idx && d1.sh == d2.sh && sameObject(d1.base, d2.base);
              if (!idxSame || !constOffsetsOverlap(d1.off, isz, d2.off, xsz))
                av[w++] = x;
              continue;
            }
            if (!mayAlias(sa, isz, xa, xsz, b, i->tc, xtc))
              av[w++] = x;
          }
          av.n = w;
        }
        if ((i->op == Op::Store ||
             (i->op == Op::VStore && i->args.n == 3 && !i->imm && (i->aux == 0 || i->aux == 2))) &&
            av.n < CAP)
          av.push(i);
        continue;
      }
      if (i->op != Op::Load && i->op != Op::VLoad)
        continue;
      if (!apply && av.n >= CAP)
        continue;
      Inst *same = nullptr, *st = nullptr, *wid = nullptr;
      bool imFixed = fresh && fixedAddr(im.base);
      for (Inst* a : av) {
        if (a->dead)
          continue;
        if (fresh) {
          const MemOp& am = all[idxMap[a->id]];
          if (am.base != im.base && !(imFixed && am.base->op == im.base->op && am.base->imm == im.base->imm))
            continue;
          if (am.off != im.off && (a->size <= i->size || !i->size || am.off > im.off || im.off + (i64)i->size > am.off + (i64)a->size))
            continue;
        }
        if (!covers(a, i))
          continue;
        if (a->op == Op::Store || a->op == Op::VStore) {
          if (forwards(i, a)) {
            st = a;
            break;
          }
          continue;
        }
        if (a->op == i->op && a->ty == i->ty && a->size == i->size && a->sign == i->sign && a->aux == i->aux && a->imm == i->imm &&
            sameAddr(a->args[0], i->args[0]) &&
            (i->op == Op::Load || (sameVl(a->args[1], i->args[1]) && (a->bb == i->bb || (M.vec.bytes && isC(a->args[1])))))) {
          same = a;
          break;
        }
        if (!wid && i->op == Op::Load && a->op == Op::Load && i->ty == IT_W && a->ty == IT_W &&
            !a->aux && !i->aux && !a->imm && !i->imm && a->size >= i->size && i->size) {
          i64 aoff = 0, ioff = 0;
          Inst *ab, *ib;
          if (fresh) {
            const MemOp& am = all[idxMap[a->id]];
            ab = am.base;
            aoff = am.off;
            ib = im.base;
            ioff = im.off;
          } else {
            ab = addrBase(a->args[0], aoff);
            ib = addrBase(i->args[0], ioff);
          }
          if (sameAddr(ab, ib) && aoff <= ioff && ioff + (i64)i->size <= aoff + (i64)a->size)
            wid = a;
        }
      }
      if (applyLoadMatch(i, st, same, wid))
        continue;
      if (av.n < CAP)
        av.push(i);
    }
  };

  if ((apply && !memOpsEpoch) || nops < 3 || av.n + nops < 12) {
    runFlat(0);
    return;
  }

  // Bucketed transfer: base-hash buckets for O(1) load/store lookups and
  // object-hash buckets + 128-bit class masks for O(1) store/call invalidations.
  Inst* slotInst[CAP];
  u32 slotOpIdx[CAP];
  u64 live[2] = {0, 0}, unkMask[2] = {0, 0}, escMask[2] = {0, 0}, globMask[2] = {0, 0};
  i16 baseHead[BKT], objHead[BKT];
  memset(baseHead, -1, sizeof(baseHead));
  memset(objHead, -1, sizeof(objHead));
  i16 basePrev[CAP], baseNext[CAP], objPrev[CAP], objNext[CAP], allPrev[CAP], allNext[CAP];
  u8 slotBh[CAP], slotOh[CAP];
  i16 allHead = -1, allTail = -1;
  u32 liveCount = 0;

  auto unlinkSlot = [&](u32 s) {
    u32 w = s >> 6;
    u64 bit = 1ull << (s & 63u);
    live[w] &= ~bit;
    unkMask[w] &= ~bit;
    escMask[w] &= ~bit;
    globMask[w] &= ~bit;
    liveCount--;
    i16 ap = allPrev[s], an = allNext[s];
    if (ap >= 0)
      allNext[ap] = an;
    else
      allHead = an;
    if (an >= 0)
      allPrev[an] = ap;
    else
      allTail = ap;
    u8 bh = slotBh[s];
    i16 bp = basePrev[s], bn = baseNext[s];
    if (bp >= 0)
      baseNext[bp] = bn;
    else
      baseHead[bh] = bn;
    if (bn >= 0)
      basePrev[bn] = bp;
    u8 oh = slotOh[s];
    if (oh != 0xff) {
      i16 op = objPrev[s], on = objNext[s];
      if (op >= 0)
        objNext[op] = on;
      else
        objHead[oh] = on;
      if (on >= 0)
        objPrev[on] = op;
    }
  };

  auto insertSlot = [&](Inst* x) {
    if (liveCount >= CAP)
      return;
    u32 s = ~live[0] ? (u32)__builtin_ctzll(~live[0]) : 64u + (u32)__builtin_ctzll(~live[1]);
    u32 w = s >> 6;
    u64 bit = 1ull << (s & 63u);
    live[w] |= bit;
    liveCount++;
    slotInst[s] = x;
    u32 oi = idxMap[x->id];
    slotOpIdx[s] = oi;
    const MemOp& xm = all[oi];
    allPrev[s] = allTail;
    allNext[s] = -1;
    if (allTail >= 0)
      allNext[allTail] = (i16)s;
    else
      allHead = (i16)s;
    allTail = (i16)s;
    u8 bh = (u8)(baseHash(xm.base) & (BKT - 1));
    slotBh[s] = bh;
    i16 bh0 = baseHead[bh];
    basePrev[s] = -1;
    baseNext[s] = bh0;
    if (bh0 >= 0)
      basePrev[bh0] = (i16)s;
    baseHead[bh] = (i16)s;
    if (xm.ro) {
      slotOh[s] = 0xff;
    } else if (xm.obj) {
      u8 oh = (u8)objBucket(xm.obj);
      slotOh[s] = oh;
      i16 oh0 = objHead[oh];
      objPrev[s] = -1;
      objNext[s] = oh0;
      if (oh0 >= 0)
        objPrev[oh0] = (i16)s;
      objHead[oh] = (i16)s;
      bool isPriv = (xm.obj->op == Op::Slot && slotPrivateAt((u32)xm.obj->imm, b)) || xm.priv;
      if (!isPriv)
        escMask[w] |= bit;
      if (xm.obj->op == Op::Global)
        globMask[w] |= bit;
    } else {
      slotOh[s] = 0xff;
      unkMask[w] |= bit;
    }
  };

  auto killMask = [&](u64 m0, u64 m1) {
    while (m0) {
      u32 s = (u32)__builtin_ctzll(m0);
      m0 &= m0 - 1;
      unlinkSlot(s);
    }
    while (m1) {
      u32 s = (u32)__builtin_ctzll(m1);
      m1 &= m1 - 1;
      unlinkSlot(64u + s);
    }
  };

  auto flushAv = [&]() {
    av.reserve(liveCount);
    u32 n = 0;
    for (i16 s = allHead; s >= 0; s = allNext[s])
      av.p[n++] = slotInst[s];
    av.n = n;
  };

  for (u32 k = 0; k < av.n; k++)
    insertSlot(av[k]);

  for (u32 idx = 0; idx < nops; idx++) {
    if (apply && !memOpsEpoch) {
      flushAv();
      runFlat(idx);
      return;
    }
    const MemOp& im = ops[idx];
    Inst* i = im.i;
    if (i->dead)
      continue;
    if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->vol) {
      if (!liveCount)
        continue;
      if (!M.vec.bytes && (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm)) {
        for (i16 s = allHead; s >= 0;) {
          i16 nxt = allNext[s];
          if (slotInst[s]->op == Op::VLoad || slotInst[s]->op == Op::VStore)
            unlinkSlot((u32)s);
          s = nxt;
        }
        if (!liveCount)
          continue;
      }
      if (!i->vol) {
        killMask(unkMask[0] | escMask[0] | globMask[0], unkMask[1] | escMask[1] | globMask[1]);
        continue;
      }
      killMask(unkMask[0] | escMask[0], unkMask[1] | escMask[1]);
      if (i->op == Op::Store || i->op == Op::VStore) {
        u32 isz = im.size;
        if (im.obj) {
          u8 oh = (u8)objBucket(im.obj);
          for (i16 s = objHead[oh]; s >= 0;) {
            i16 nxt = objNext[s];
            const MemOp& xm = all[slotOpIdx[s]];
            if (mayAlias(i->args[0], isz, slotInst[s]->args[0], xm.size, b, i->tc, xm.tc))
              unlinkSlot((u32)s);
            s = nxt;
          }
        } else {
          for (i16 s = allHead; s >= 0;) {
            i16 nxt = allNext[s];
            const MemOp& xm = all[slotOpIdx[s]];
            if (!xm.ro && mayAlias(i->args[0], isz, slotInst[s]->args[0], xm.size, b, i->tc, xm.tc))
              unlinkSlot((u32)s);
            s = nxt;
          }
        }
      }
      continue;
    }
    if (i->op == Op::Store || i->op == Op::VStore) {
      if (i->op == Op::Store) {
        bool red = false;
        u8 bh = (u8)(baseHash(im.base) & (BKT - 1));
        for (i16 s = baseHead[bh]; s >= 0; s = baseNext[s]) {
          Inst* x = slotInst[s];
          if (covers(x, i) && sameAddr(x->args[0], i->args[0]) && x->size == i->size &&
              ((x->op == Op::Store &&
                (x->args[1] == i->args[1] ||
                 (isC(x->args[1]) && isC(i->args[1]) && x->args[1]->ty == i->args[1]->ty &&
                  x->args[1]->imm == i->args[1]->imm))) ||
               (x->op == Op::Load && x == i->args[1]))) {
            red = true;
            break;
          }
        }
        if (red) {
          if (apply)
            kill(i);
          continue;
        }
      }
      if (liveCount) {
        Inst *sa = i->args[0], *os = im.obj, *bs = im.base;
        u32 isz = im.size;
        i64 ds = im.off;
        auto mayAliasSlot = [&](u32 s) -> bool {
          Inst* x = slotInst[s];
          Inst* xa = x->args[0];
          const MemOp& xm = all[slotOpIdx[s]];
          u32 xsz = xm.size;
          Inst* bl = xm.base;
          i64 dl = xm.off;
          u8 xtc = xm.tc;
          if (sameObject(bs, bl))
            return constOffsetsOverlap(ds, isz, dl, xsz);
          if (!classesAlias(M, i->tc, xtc)) {
            ScaledAddr d1 = decomposeScaledAddr(sa, true), d2 = decomposeScaledAddr(xa, true);
            bool idxSame = d1.idx && d1.idx == d2.idx && d1.sh == d2.sh && sameObject(d1.base, d2.base);
            return idxSame && constOffsetsOverlap(d1.off, isz, d2.off, xsz);
          }
          return mayAlias(sa, isz, xa, xsz, b, i->tc, xtc);
        };
        if (os) {
          u8 oh = (u8)objBucket(os);
          for (i16 s = objHead[oh]; s >= 0;) {
            i16 nxt = objNext[s];
            const MemOp& xm = all[slotOpIdx[s]];
            if (xm.obj->op == os->op && xm.obj->imm == os->imm && mayAliasSlot((u32)s))
              unlinkSlot((u32)s);
            s = nxt;
          }
          bool osPrivAt = (os->op == Op::Slot && slotPrivateAt((u32)os->imm, b)) || im.priv;
          if (!osPrivAt) {
            u64 m0 = unkMask[0], m1 = unkMask[1];
            while (m0) {
              u32 s = (u32)__builtin_ctzll(m0);
              m0 &= m0 - 1;
              if (mayAliasSlot(s))
                unlinkSlot(s);
            }
            while (m1) {
              u32 s = (u32)__builtin_ctzll(m1);
              m1 &= m1 - 1;
              if (mayAliasSlot(64u + s))
                unlinkSlot(64u + s);
            }
          }
        } else {
          u64 m0 = unkMask[0] | escMask[0], m1 = unkMask[1] | escMask[1];
          while (m0) {
            u32 s = (u32)__builtin_ctzll(m0);
            m0 &= m0 - 1;
            if (mayAliasSlot(s))
              unlinkSlot(s);
          }
          while (m1) {
            u32 s = (u32)__builtin_ctzll(m1);
            m1 &= m1 - 1;
            if (mayAliasSlot(64u + s))
              unlinkSlot(64u + s);
          }
        }
      }
      if (i->op == Op::Store ||
          (i->op == Op::VStore && i->args.n == 3 && !i->imm && (i->aux == 0 || i->aux == 2)))
        insertSlot(i);
      continue;
    }
    if (i->op != Op::Load && i->op != Op::VLoad)
      continue;
    Inst *same = nullptr, *st = nullptr, *wid = nullptr;
    u8 bh = (u8)(baseHash(im.base) & (BKT - 1));
    for (i16 s = baseHead[bh]; s >= 0; s = baseNext[s]) {
      Inst* a = slotInst[s];
      if (a->dead || !covers(a, i))
        continue;
      if (a->op == Op::Store || a->op == Op::VStore) {
        if (forwards(i, a)) {
          st = a;
          break;
        }
        continue;
      }
      if (a->op == i->op && a->ty == i->ty && a->size == i->size && a->sign == i->sign && a->aux == i->aux && a->imm == i->imm &&
          sameAddr(a->args[0], i->args[0]) &&
          (i->op == Op::Load || (sameVl(a->args[1], i->args[1]) && (a->bb == i->bb || (M.vec.bytes && isC(a->args[1])))))) {
        same = a;
        break;
      }
      if (!wid && i->op == Op::Load && a->op == Op::Load && i->ty == IT_W && a->ty == IT_W &&
          !a->aux && !i->aux && !a->imm && !i->imm && a->size >= i->size && i->size) {
        const MemOp& am = all[slotOpIdx[s]];
        if (sameAddr(am.base, im.base) && am.off <= im.off && im.off + (i64)i->size <= am.off + (i64)a->size)
          wid = a;
      }
    }
    if (applyLoadMatch(i, st, same, wid))
      continue;
    insertSlot(i);
  }
  flushAv();
}

// A load of the same address, size and lanes as one available on every
// path to it (no store that may alias, no call in between) is that load,
// and a load of what an available store wrote is the stored value. The
// available accesses are a forward dataflow to its fixpoint (Kildall):
// a block takes what all its visited predecessors provide, so a value
// loaded before a loop that does not overwrite it stays available in it;
// the replacements follow from the converged sets.
static bool hasMemOp(IRFunc* f) {
  for (Block* b : f->blocks)
    for (Inst* i : b->insts)
      if (!i->dead && (i->op == Op::Load || i->op == Op::VLoad || i->op == Op::Store || i->op == Op::VStore))
        return true;
  return false;
}

void Opt::ensureBlkMem() {
  if (blkMemEpoch == memEpoch && blkMemCfgEpoch == f->cfgEpoch)
    return;
  u32 nb = f->blocks.n;
  blkMem.resize(nb);
  u8 fnFlags = 0;
  for (u32 k = 0; k < nb; k++) {
    Block* b = f->blocks[k];
    b->id = k;
    u8 fl = 0;
    u32 sObj = ~0u;
    u64 lMask = 0;
    for (Inst* i : b->insts) {
      if (i->dead)
        continue;
      Op op = i->op;
      if (i->vol)
        fl |= BM_VOL;
      if (op == Op::Load || op == Op::VLoad) {
        fl |= BM_LOAD;
        if (lMask != ~0ull) {
          Inst* o = addrObj(i->args[0]);
          u32 key = o ? (u32)o->imm * 2 + (o->op == Op::Global) : ~0u;
          lMask = key < 64 ? (lMask | (1ull << key)) : ~0ull;
        }
      } else if (op == Op::Store || op == Op::VStore) {
        fl |= BM_STORE;
        if (!i->vol)
          fl |= BM_NONVOL_STORE;
        if (sObj != ~1u) {
          Inst* o = addrObj(i->args[0]);
          if (!o) {
            sObj = ~1u;
          } else {
            u32 key = (u32)o->imm * 2 + (o->op == Op::Global);
            if (sObj == ~0u)
              sObj = key;
            else if (sObj != key)
              sObj = ~1u;
          }
        }
      } else if (isCall(op) || op == Op::Syscall || op == Op::Asm || isMemOp(op)) {
        fl |= BM_CALL;
      } else if (op == Op::Ret) {
        fl |= BM_RET;
      }
    }
    blkMem[k] = BlkMemSum{fl, sObj, lMask};
    fnFlags |= fl;
  }
  fnMemFlags = fnFlags;
  blkMemEpoch = memEpoch;
  blkMemCfgEpoch = f->cfgEpoch;
}

bool Opt::loads(bool keepOut) {
  if (loadsEpoch == memEpoch && loadsCfgEpoch == f->cfgEpoch && (!keepOut || !loadsStable || loadOutValid))
    return loadsStable;
  u64 m0 = memEpoch, c0 = f->cfgEpoch;
  bool haveSum = blkMemEpoch == m0 && blkMemCfgEpoch == c0;
  if (haveSum ? !(fnMemFlags & (BM_LOAD | BM_STORE)) : !hasMemOp(f)) {
    loadsEpoch = m0;
    loadsCfgEpoch = c0;
    loadsStable = false;
    loadOutValid = false;
    return false;
  }
  bool stable = availLoads(loadIn, loadOut);
  for (Block* b : rpo) {
    u32 cnt = scrU32b[b->id];
    if (!cnt || !(blkMem[b->id].flags & (BM_LOAD | BM_STORE)))
      continue;
    Vec<Inst*>& av = loadIn[b->id];
    // without the accesses that earlier blocks' replacements removed or made extensions
    u32 w = 0;
    for (Inst* x : av)
      if (!x->dead && (x->op == Op::Load || x->op == Op::VLoad || x->op == Op::Store || x->op == Op::VStore))
        av[w++] = x;
    av.n = w;
    transferLoads(b, scrMemOps.p + scrU32[b->id], cnt, av, true);
  }
  if (!keepOut)
    loadOutValid = false;
  else
    loadOutValid = stable && memEpoch == m0 && f->cfgEpoch == c0;
  if (memEpoch == m0 && f->cfgEpoch == c0) {
    loadsEpoch = m0;
    loadsCfgEpoch = c0;
    loadsStable = stable;
  }
  return stable;
}

// the accesses available at each block's entry and end
RIVR_NOINLINE bool Opt::availLoads(Vec<Vec<Inst*>>& in, Vec<Vec<Inst*>>& out) {
  bool haveSum = blkMemEpoch == memEpoch && blkMemCfgEpoch == f->cfgEpoch;
  if (haveSum ? !(fnMemFlags & (BM_LOAD | BM_STORE)) : !hasMemOp(f))
    return false;
  dominators();
  slotEscapeAnalysis();
  u32 nb = f->blocks.n;
  for (Vec<Inst*>& v : in)
    v.clear();
  for (Vec<Inst*>& v : out)
    v.clear();
  in.resize(nb);
  out.resize(nb);
  Vec<u8>&done = scrByte, &dirty = scrByte2;
  done.assign(nb, 0);
  dirty.assign(nb, 1);
  Vec<MemOp>& memOps = scrMemOps;
  Vec<u32>&memOff = scrU32, &memCnt = scrU32b;
  memOps.clear();
  memOff.resize(nb);
  memCnt.assign(nb, 0);
  if (memOpIdx.n < f->nextId)
    memOpIdx.resize(f->nextId);
  memOpsEpoch = irEpoch;
  if (!haveSum) {
    blkMem.resize(nb);
    for (u32 k = 0; k < nb; k++)
      blkMem[k] = BlkMemSum{0, ~0u, 0};
    fnMemFlags = 0;
  }
  for (Block* b : rpo) {
    u32 off = memOps.n;
    if (haveSum && !(blkMem[b->id].flags & (BM_LOAD | BM_STORE | BM_CALL | BM_VOL))) {
      memOff[b->id] = off;
      continue;
    }
    u8 fl = 0;
    u32 sObj = ~0u;
    u64 lMask = 0;
    for (Inst* i : b->insts) {
      if (i->dead)
        continue;
      Op op = i->op;
      if (!haveSum && op == Op::Ret) {
        fl |= BM_RET;
        continue;
      }
      bool isLoad = op == Op::Load || op == Op::VLoad;
      bool isStore = op == Op::Store || op == Op::VStore;
      bool isMem = isLoad || isStore;
      bool isCallOp = isCall(op) || op == Op::Syscall || op == Op::Asm || isMemOp(op);
      if (!isMem && !isCallOp && !i->vol)
        continue;
      MemOp mo{};
      mo.i = i;
      if (isMem) {
        Inst* a = i->args[0];
        mo.obj = addrObj(a);
        mo.base = addrBase(a, mo.off);
        mo.size = irAccessBytes(i);
        mo.tc = i->tc;
        mo.ro = readOnlyObject(M, mo.obj);
        mo.priv = mo.obj && privateObject(mo.obj);
        memOpIdx[i->id] = memOps.n;
      }
      memOps.push(mo);
      if (!haveSum) {
        if (i->vol)
          fl |= BM_VOL;
        if (isLoad) {
          fl |= BM_LOAD;
          if (lMask != ~0ull) {
            u32 key = mo.obj ? (u32)mo.obj->imm * 2 + (mo.obj->op == Op::Global) : ~0u;
            lMask = key < 64 ? (lMask | (1ull << key)) : ~0ull;
          }
        } else if (isStore) {
          fl |= BM_STORE;
          if (!i->vol)
            fl |= BM_NONVOL_STORE;
          if (sObj != ~1u) {
            if (!mo.obj) {
              sObj = ~1u;
            } else {
              u32 key = (u32)mo.obj->imm * 2 + (mo.obj->op == Op::Global);
              if (sObj == ~0u)
                sObj = key;
              else if (sObj != key)
                sObj = ~1u;
            }
          }
        } else if (isCallOp) {
          fl |= BM_CALL;
        }
      }
    }
    if (!haveSum) {
      blkMem[b->id] = BlkMemSum{fl, sObj, lMask};
      fnMemFlags |= fl;
    }
    memOff[b->id] = off;
    memCnt[b->id] = memOps.n - off;
  }
  if (!haveSum) {
    blkMemEpoch = memEpoch;
    blkMemCfgEpoch = f->cfgEpoch;
  }
  if (availSeen.n < f->nextId)
    availSeen.resize(f->nextId);
  Vec<Inst*>& av = scrAv;
  auto meet = [&](Block* b, bool pessimistic) {
    av.clear();
    bool first = true;
    for (Block* p : b->preds) {
      if (!done[p->id]) {
        if (pessimistic) {
          av.clear();
          return;
        }
        continue;
      }
      const Vec<Inst*>& op = out[p->id];
      if (!op.n) {
        av.clear();
        return;
      }
      if (first) {
        copyInstVec(av, op);
        first = false;
        continue;
      }
      u32 g = ++availGen;
      if (!g) {
        availSeen.fill(0);
        g = ++availGen;
      }
      for (Inst* y : op)
        availSeen[y->id] = g;
      u32 w = 0;
      for (u32 k = 0; k < av.n; k++)
        if (availSeen[av[k]->id] == g)
          av[w++] = av[k];
      av.n = w;
      if (!av.n)
        return;
    }
  };
  bool stable = false;
  for (u32 pass = 0; pass < 16 && !stable; pass++) {
    stable = true;
    for (Block* b : rpo) {
      if (!dirty[b->id])
        continue;
      dirty[b->id] = 0;
      meet(b, false);
      if (u32 cnt = memCnt[b->id]) {
        bool hasLS = (blkMem[b->id].flags & (BM_LOAD | BM_STORE)) != 0;
        if (hasLS) {
          bool sameIn = done[b->id] && av.n == in[b->id].n;
          for (u32 k = 0; sameIn && k < av.n; k++)
            sameIn = av[k] == in[b->id][k];
          if (sameIn)
            continue;
          copyInstVec(in[b->id], av);
        }
        if (av.n || hasLS)
          transferLoads(b, memOps.p + memOff[b->id], cnt, av, false);
      }
      bool same = done[b->id] && av.n == out[b->id].n;
      for (u32 k = 0; same && k < av.n; k++)
        same = av[k] == out[b->id][k];
      if (!same) {
        stable = false;
        copyInstVec(out[b->id], av);
        done[b->id] = 1;
        for (Block* s : b->succs)
          dirty[s->id] = 1;
      }
    }
  }
  // without convergence, compute the pessimistic entry and exit sets
  if (!stable) {
    for (Block* b : rpo) {
      done[b->id] = 0;
      meet(b, true);
      if (blkMem[b->id].flags & (BM_LOAD | BM_STORE))
        copyInstVec(in[b->id], av);
      if (u32 cnt = memCnt[b->id])
        transferLoads(b, memOps.p + memOff[b->id], cnt, av, false);
      copyInstVec(out[b->id], av);
      done[b->id] = 1;
    }
  }
  return stable;
}

// Load PRE (Kennedy et al., "Partial redundancy elimination in SSA form",
// TOPLAS 21(3), 1999; LLVM GVN's PerformLoadPRE): a load at a join that
// nothing before it in its block may overwrite takes a phi of what each
// predecessor provides at its end, a store's value or an equal load;
// one predecessor that provides none and leads only here loads it there.
bool Opt::loadPRE(bool haveAvail) {
  ensureBlkMem();
  if (!(fnMemFlags & BM_LOAD))
    return false;
  if (!haveAvail && !availLoads(loadIn, loadOut))
    return false;
  Vec<Vec<Inst*>>& out = loadOut;
  bool any = false, split = false;
  auto dom = [&](Block* a, Block* c) {
    if (c->id >= domIn.n)
      c = c->preds[0];
    return a->id < domIn.n && dominates(a, c);
  };
  Vec<Inst*>& vals = scrInsts;
  Vec<Inst*> stores;
  u32 lim[2] = {M.addr.intRegs >= 24 ? 12u : M.addr.intRegs >= 12 ? 8u
                                                                  : 3u,
                M.addr.fpRegs >= 24 ? 12u : M.addr.fpRegs >= 12 ? 6u
                                                                : 2u};
  for (Block* b : rpo) {
    if (b->preds.n < 2 || !(blkMem[b->id].flags & BM_LOAD))
      continue;
    bool header = false;
    for (Block* p : b->preds)
      if (p->id < domIn.n && dominates(b, p)) {
        header = true;
        break;
      }
    stores.clear();
    u32 hoisted[2] = {0, 0};
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (i->dead)
        continue;
      if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->vol ||
          i->op == Op::DivS || i->op == Op::DivU || i->op == Op::RemS || i->op == Op::RemU)
        break;
      if (i->op == Op::Store || i->op == Op::VStore) {
        stores.push(i);
        continue;
      }
      if (i->op != Op::Load || (!isFloatTy(i->ty) && i->ty != IT_W))
        continue;
      // one address on every edge: from a block strictly dominating b (or a constant/global),
      // or base + constant with base strictly dominating b
      Inst *ad = i->args[0], *base = ad, *offC = nullptr;
      bool pureAd = isC(ad) || ad->op == Op::Global;
      if (!pureAd && (ad->bb == b || !dominates(ad->bb, b))) {
        if (ad->op == Op::Add && ad->ty == IT_W) {
          Inst *x = ad->args[0], *y = ad->args[1];
          if (isC(x) && !isC(y))
            std::swap(x, y);
          if (isC(y) && (isC(x) || x->op == Op::Global || (x->bb != b && dominates(x->bb, b)))) {
            base = x;
            offC = y;
            pureAd = isC(base) || base->op == Op::Global;
          } else {
            continue;
          }
        } else {
          continue;
        }
      }
      bool aliased = false;
      for (Inst* s : stores)
        if (mayAlias(s->args[0], irAccessBytes(s), ad, i->size, b, s->tc, i->tc)) {
          aliased = true;
          break;
        }
      if (aliased)
        continue;
      bool narrow = i->ty == IT_W && i->size * 8u < M.wordBits;
      u32 cls = isFloatTy(i->ty) ? 1u : 0u;
      vals.clear();
      u32 miss = ~0u;
      for (Block* p : b->preds) {
        Inst* v = nullptr;
        for (Inst* a : out[p->id]) {
          if (a->dead || !covers(a, i))
            continue;
          if (a->op == Op::Store ? a->size == i->size && forwards(i, a) && a->args[1]->ty == i->ty
                                 : a->op == Op::Load && a->ty == i->ty && a->size == i->size && a->sign == i->sign && a->aux == i->aux &&
                                       a->imm == i->imm && sameAddr(a->args[0], ad)) {
            v = a;
            break;
          }
        }
        if (!v) {
          bool canSplit = p->succs.n > 1 && header && p->id < domIn.n && !dominates(b, p) &&
                          p->term()->op == Op::CondBr && p->term()->tgt[0] != p->term()->tgt[1];
          if (miss != ~0u || (p->succs.n != 1 && !canSplit) || !(pureAd || dom(base->bb, p)) || hoisted[cls] >= lim[cls])
            break;
          miss = vals.n;
        }
        vals.push(v);
      }
      if (vals.n != b->preds.n)
        continue;
      if (miss != ~0u) {
        Block* p = b->preds[miss];
        if (p->succs.n > 1) {
          Block* oldP = p;
          p = splitEdge(b, miss);
          out.resize(f->blocks.n);
          copyInstVec(out[p->id], out[oldP->id]);
          split = true;
        }
        Inst* pad = base;
        if (base->op == Op::Global && !dom(base->bb, p)) {
          pad = insertAt(p, p->insts.n - 1, Op::Global, base->ty, i->loc);
          pad->imm = base->imm;
        } else if (isC(base) && !dom(base->bb, p)) {
          pad = insertAt(p, p->insts.n - 1, Op::Const, base->ty, i->loc);
          pad->imm = base->imm;
        }
        if (offC) {
          Inst* add = insertAt(p, p->insts.n - 1, Op::Add, IT_W, i->loc, pad);
          addArg(add, constBefore(add, offC->imm, offC->ty));
          pad = add;
        }
        Inst* l = insertAt(p, p->insts.n - 1, Op::Load, i->ty, i->loc);
        l->size = i->size;
        l->sign = i->sign;
        l->tc = i->tc;
        l->aux = i->aux;
        l->imm = i->imm;
        addArg(l, pad);
        vals[miss] = l;
        hoisted[cls]++;
      }
      for (u32 m = 0; m < vals.n; m++) {
        Inst* a = vals[m];
        if (a->op != Op::Store)
          continue;
        Inst* sv = a->args[1];
        if (narrow) {
          Block* p = b->preds[m];
          Inst* ext = insertAt(p, p->insts.n - 1, i->sign ? Op::SExt : Op::ZExt, IT_W, i->loc);
          ext->imm = i->size * 8;
          addArg(ext, sv);
          vals[m] = ext;
        } else {
          vals[m] = sv;
        }
      }
      Inst* q = insertAt(b, 0, Op::Phi, i->ty, i->loc);
      k++;
      for (Inst* v : vals)
        addArg(q, v);
      replace(i, q);
      any = true;
    }
  }
  if (split)
    dominators();
  return any;
}

RIVR_NOINLINE void Opt::bytesAdd(Vec<Bytes>& v, Bytes r, Vec<Bytes>& t) {
  t.clear();
  u32 j = 0;
  while (j < v.n && (v[j].key < r.key || (v[j].key == r.key && v[j].hi < r.lo)))
    t.push(v[j++]);
  for (; j < v.n && v[j].key == r.key && v[j].lo <= r.hi; j++) {
    r.lo = std::min(r.lo, v[j].lo);
    r.hi = std::max(r.hi, v[j].hi);
  }
  t.push(r);
  while (j < v.n)
    t.push(v[j++]);
  std::swap(v, t);
}

RIVR_NOINLINE void Opt::bytesMeet(Vec<Bytes>& v, const Vec<Bytes>& w, Vec<Bytes>& t) {
  t.clear();
  for (u32 i = 0, j = 0; i < v.n && j < w.n;) {
    if (v[i].key != w[j].key) {
      v[i].key < w[j].key ? i++ : j++;
      continue;
    }
    i64 lo = std::max(v[i].lo, w[j].lo), hi = std::min(v[i].hi, w[j].hi);
    if (lo < hi)
      t.push(Bytes{v[i].key, lo, hi});
    v[i].hi < w[j].hi ? i++ : j++;
  }
  std::swap(v, t);
}

bool Opt::sameBytes(const Vec<Bytes>& v, const Vec<Bytes>& w) {
  if (v.n != w.n)
    return false;
  for (u32 k = 0; k < v.n; k++)
    if (v[k].key != w[k].key || v[k].lo != w[k].lo || v[k].hi != w[k].hi)
      return false;
  return true;
}

// the object of access i (null if unknown), exact when at a constant offset
RIVR_NOINLINE Inst* Opt::accessAt(Inst* i, u32& key, i64& off, bool& exact, u32* bytes) {
  Inst* o = addrObj(i->args[0]);
  if (!o)
    return nullptr;
  key = (u32)o->imm * 2 + (o->op == Op::Global);
  u32 sz = irAccessBytes(i);
  exact = sz > 0 && addrBase(i->args[0], off) == o && off > INT64_MIN / 2 && off < INT64_MAX / 2;
  if (bytes)
    *bytes = sz;
  return o;
}

// backward through block b from its exit set v; with apply, stores whose
// bytes v holds go
RIVR_NOINLINE void Opt::dseBlock(Block* b, const DseOp* ops, u32 nops, Vec<Bytes>& v, Vec<Bytes>& t, bool apply) {
  auto reach = [&](u32 k) { return k & 1 ? !globalPrivate(k / 2) : !slotPrivateAt(k / 2, b); };
  auto called = [&](u32 k) { return (k & 1) || !slotPrivateAt(k / 2, b); };
  for (u32 j = 0; j < nops; j++) {
    const DseOp& op = ops[j];
    switch (op.kind) {
    case DseOp::Call: bytesCut(v, called, INT64_MIN, INT64_MAX, t); break;
    case DseOp::VolObj:
      bytesCut(v, reach, INT64_MIN, INT64_MAX, t);
      bytesCut(v, [&](u32 k) { return k == op.key; }, INT64_MIN, INT64_MAX, t);
      break;
    case DseOp::Store:
      if (apply && bytesCover(v, op.key, op.lo, op.hi)) {
        kill(op.i);
        break;
      }
      bytesAdd(v, Bytes{op.key, op.lo, op.hi}, t);
      break;
    case DseOp::ReadReach: bytesCut(v, reach, INT64_MIN, INT64_MAX, t); break;
    case DseOp::LoadObj: bytesCut(v, [&](u32 k) { return k == op.key; }, op.lo, op.hi, t); break;
    }
  }
}

bool Opt::bytesCover(const Vec<Bytes>& v, u32 key, i64 lo, i64 hi) {
  for (const Bytes& x : v)
    if (x.key == key && x.lo <= lo && hi <= x.hi)
      return true;
  return false;
}

// A store whose bytes every path from it writes again by a store to the
// same address value, of at least its size, before anything may read
// them (a load that may alias by address and type class, a call, a
// volatile access, the return) is dead. A path into the address's block
// ends the search (the value changes there), as does a budget of steps.
RIVR_NOINLINE bool Opt::overwritten(Inst* s, u32 pos, Vec<u32>& mark, u32 stamp, Vec<Block*>& work) {
  Inst* X = s->args[0];
  Inst* sObj = addrObj(X);
  u32 sKey = sObj ? (u32)sObj->imm * 2 + (sObj->op == Op::Global) : ~0u;
  u32 steps = 0;
  const u32 BUDGET = 512;
  // 1: overwritten in b from j on, 0: b ends first, -1: may be read
  auto scan = [&](Block* b, u32 j) -> i32 {
    if (!j) {
      const BlkMemSum& sm = blkMem[b->id];
      bool mayStoreX = (sm.flags & BM_NONVOL_STORE) &&
                       (sKey == ~0u || sm.storeObj == ~1u || sm.storeObj == sKey);
      if (!mayStoreX) {
        if (sm.flags & (BM_CALL | BM_VOL | BM_RET))
          return -1;
        if (!(sm.flags & BM_LOAD) || (sKey < 64 && !(sm.loadMask & (1ull << sKey)))) {
          if (++steps > BUDGET)
            return -1;
          return b->succs.n ? 0 : -1;
        }
      }
    }
    for (; j < b->insts.n; j++) {
      Inst* i = b->insts[j];
      if (i->dead || i->op == Op::DbgValue)
        continue;
      if (++steps > BUDGET || isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op) || i->vol || i->op == Op::Ret)
        return -1;
      if (i != s && i->op == Op::Store && i->args[0] == X && i->size >= s->size)
        return 1;
      if ((i->op == Op::Load || i->op == Op::VLoad) && mayAlias(X, s->size, i->args[0], irAccessBytes(i), nullptr, s->tc, i->tc))
        return -1;
    }
    return b->succs.n ? 0 : -1;
  };
  work.clear();
  i32 r = scan(s->bb, pos + 1);
  if (r)
    return r > 0;
  // forward search: stamp = reachable non-overwriting, stamp+1 = overwriting
  Vec<Block*>& over = scrBlocks2;
  over.clear();
  u32 nVis = 0;
  work.push(s->bb);
  while (work.n) {
    Block* b = work.back();
    work.pop();
    for (Block* t : b->succs) {
      if (mark[t->id] >= stamp)
        continue;
      if (t == X->bb)
        return false;
      r = scan(t, 0);
      if (r < 0)
        return false;
      if (r > 0) {
        mark[t->id] = stamp + 1;
        over.push(t);
      } else {
        mark[t->id] = stamp;
        nVis++;
        work.push(t);
      }
    }
  }
  if (!over.n)
    return false;
  // every reachable non-overwriting block must be able to reach an overwrite
  // (rules out pure infinite loops that never overwrite s)
  while (over.n && nVis) {
    Block* b = over.back();
    over.pop();
    for (Block* p : b->preds)
      if (mark[p->id] == stamp) {
        mark[p->id] = stamp + 1;
        nVis--;
        over.push(p);
      }
  }
  return nVis == 0;
}

RIVR_NOINLINE void Opt::deadStoresTo() {
  Vec<u32>& mark = scrU32;
  mark.assign(f->blocks.n, 0);
  Vec<Block*>& work = scrBlocks;
  work.clear();
  u32 stamp = 1;
  for (Block* b : rpo) {
    if (!(blkMem[b->id].flags & BM_NONVOL_STORE))
      continue;
    for (u32 j = 0; j < b->insts.n; j++) {
      Inst* i = b->insts[j];
      if (!i->dead && i->op == Op::Store && !i->vol && !isC(i->args[0])) {
        Inst* X = i->args[0];
        bool other = false;
        for (Inst* u : X->users)
          if (!u->dead && u != i && u->op == Op::Store && u->args[0] == X && u->size >= i->size) {
            other = true;
            break;
          }
        if (!other)
          continue;
        if (overwritten(i, j, mark, stamp, work))
          kill(i);
        stamp += 2;
      }
    }
  }
}

void Opt::deadStores() {
  ensureBlkMem();
  if (!(fnMemFlags & BM_NONVOL_STORE))
    return;
  dominators();
  slotEscapeAnalysis();
  deadStoresTo();
  u32 nb = f->blocks.n;
  // pre-build flat per-block memory ops (in backward order) and collect stored keys
  Vec<u32>& keys = scrU32b;
  keys.clear();
  Vec<u32>& span = scrU32;
  span.resize(nb * 2);
  dseOps.clear();
  for (Block* b : rpo) {
    u32 start = dseOps.n;
    if (!(blkMem[b->id].flags & (BM_LOAD | BM_STORE | BM_CALL | BM_VOL))) {
      span[b->id * 2] = start;
      span[b->id * 2 + 1] = 0;
      continue;
    }
    for (u32 j = b->insts.n; j-- > 0;) {
      Inst* i = b->insts[j];
      if (i->dead)
        continue;
      if (isCall(i->op) || i->op == Op::Syscall || i->op == Op::Asm || isMemOp(i->op)) {
        dseOps.push(DseOp{i, 0, DseOp::Call, 0, 0});
        continue;
      }
      bool st = i->op == Op::Store || i->op == Op::VStore;
      if (!st && i->op != Op::Load && i->op != Op::VLoad)
        continue;
      u32 key = 0, sz = 0;
      i64 off = 0;
      bool exact = false;
      Inst* o = accessAt(i, key, off, exact, &sz);
      if (i->vol) {
        dseOps.push(DseOp{i, key, o ? DseOp::VolObj : DseOp::ReadReach, 0, 0});
      } else if (st) {
        if (!exact)
          continue;
        if (i->op == Op::Store)
          keys.push(key);
        dseOps.push(DseOp{i, key, DseOp::Store, off, off + (i64)sz});
      } else if (!o) {
        dseOps.push(DseOp{i, 0, DseOp::ReadReach, 0, 0});
      } else {
        dseOps.push(DseOp{i, key, DseOp::LoadObj, exact ? off : INT64_MIN, exact ? off + (i64)sz : INT64_MAX});
      }
    }
    span[b->id * 2] = start;
    span[b->id * 2 + 1] = dseOps.n - start;
  }
  if (!keys.n)
    return;
  msort(keys, [](u32 a, u32 b) { return a < b; });
  u32 nk = 0;
  for (u32 k : keys)
    if (!nk || keys[nk - 1] != k)
      keys[nk++] = k;
  keys.resize(nk);
  if (dseIn.n < nb)
    dseIn.resize(nb);
  Vec<u8>&done = scrByte, &dirty = scrByte2;
  done.assign(nb, 0);
  dirty.assign(nb, 1);
  Vec<Bytes>&v = scrBytes, &t = scrBytes2;
  // the meet of the successors' sets, those not visited yet all bytes; at
  // a return the slots' bytes
  auto exitSet = [&](Block* b) {
    v.clear();
    bool any = false;
    for (Block* s : b->succs) {
      if (!done[s->id])
        continue;
      if (any) {
        bytesMeet(v, dseIn[s->id], t);
        continue;
      }
      for (const Bytes& x : dseIn[s->id])
        v.push(x);
      any = true;
    }
    Inst* r = b->term();
    if (!any && (b->succs.n || (r && r->op == Op::Ret)))
      for (u32 k : keys)
        if (!(k & 1))
          v.push(Bytes{k, INT64_MIN, INT64_MAX});
  };
  bool stable = false;
  for (u32 pass = 0; pass < 32 && !stable; pass++) {
    stable = true;
    for (u32 k = rpo.n; k-- > 0;) {
      Block* b = rpo[k];
      if (!dirty[b->id])
        continue;
      dirty[b->id] = 0;
      exitSet(b);
      u32 nops = span[b->id * 2 + 1];
      if (nops) {
        const BlkMemSum& sm = blkMem[b->id];
        bool skip = !v.n && !(sm.flags & BM_NONVOL_STORE);
        if (!skip && v.n && !(sm.flags & (BM_NONVOL_STORE | BM_CALL | BM_VOL)) && sm.loadMask != ~0ull) {
          skip = true;
          for (const Bytes& x : v)
            if (x.key >= 64 || (sm.loadMask & (1ull << x.key))) {
              skip = false;
              break;
            }
        }
        if (!skip)
          dseBlock(b, dseOps.p + span[b->id * 2], nops, v, t, false);
      }
      if (done[b->id] && sameBytes(v, dseIn[b->id]))
        continue;
      stable = false;
      std::swap(dseIn[b->id], v);
      done[b->id] = 1;
      for (Block* p : b->preds)
        dirty[p->id] = 1;
    }
  }
  if (!stable)
    return;
  for (Block* b : rpo) {
    if (!(blkMem[b->id].flags & BM_NONVOL_STORE))
      continue;
    exitSet(b);
    dseBlock(b, dseOps.p + span[b->id * 2], span[b->id * 2 + 1], v, t, true);
  }
}

// --- combining byte accesses ---

RIVR_NOINLINE u32 Opt::elemOrder(const i64* d, const u32* sh, u32 n, u32 es) {
  u32 seen = 0, le = 1, be = 2;
  for (u32 k = 0; k < n; k++) {
    if (d[k] < 0 || d[k] % (i64)es != 0)
      return 0;
    i64 idx = d[k] / (i64)es;
    if (idx >= (i64)n || (seen >> idx & 1))
      return 0;
    seen |= 1u << idx;
    if (sh[k] != 8 * es * (u32)idx)
      le = 0;
    if (sh[k] != 8 * es * (n - 1 - (u32)idx))
      be = 0;
  }
  return le | be;
}

RIVR_NOINLINE Inst* Opt::insertAt(Block* b, u32 at, Op op, u8 ty, const Loc& loc, Inst* a, Inst* c, Inst* d) {
  changed = true;
  return f->emitAt(b, at, op, ty, loc, a, c, d);
}

// an or-tree of shifted 1/2/4-byte loads from consecutive addresses is one wide
// load, byte swapped when byte order is not the target's (multi-byte elements
// require native order); it may be misaligned (aux 1), which expansion handles
RIVR_NOINLINE void Opt::combineLoads(Block* b) {
  Vec<Inst*>&leaves = scrInsts, &stack = scrInsts2;
  for (u32 j = 0; j < b->insts.n; j++) {
    Inst* r = b->insts[j];
    if (r->dead || r->op != Op::Or || r->ty != IT_W)
      continue;
    Inst* top = irSoleUser(r);
    if (top && top->op == Op::Or && top->bb == b)
      continue;
    leaves.clear();
    stack.clear();
    stack.push(r);
    while (stack.n && leaves.n <= WIDE_BYTES) {
      Inst* x = stack.back();
      stack.pop();
      if (x->op == Op::Or && (x == r || (irSoleUser(x) && x->bb == b))) {
        stack.push(x->args[0]);
        stack.push(x->args[1]);
      } else
        leaves.push(x);
    }
    u32 n = leaves.n;
    if (stack.n || (n != 2 && n != 4 && n != 8) || n * 8 > M.wordBits)
      continue;
    Inst *ld[WIDE_BYTES], *base = nullptr;
    i64 off[WIDE_BYTES], o0 = INT64_MAX;
    u32 sh[WIDE_BYTES], es = 0;
    bool ok = true;
    for (u32 k = 0; k < n && ok; k++) {
      // zero extensions keep a shifted element that fits their width
      Inst* x = leaves[k];
      u32 zw = 64;
      sh[k] = 0;
      for (; x->op == Op::ZExt; x = x->args[0])
        if (x->imm < zw)
          zw = (u32)x->imm;
      if (x->op == Op::Shl && isC(x->args[1]) && x->args[1]->imm >= 0 && x->args[1]->imm < 64) {
        sh[k] = (u32)x->args[1]->imm;
        x = x->args[0];
      }
      for (; x->op == Op::ZExt; x = x->args[0])
        if (x->imm < zw)
          zw = (u32)x->imm;
      ok = x->op == Op::Load && !x->vol && (x->size == 1 || x->size == 2 || x->size == 4) &&
           (!es || x->size == es) && !x->sign && x->ty == IT_W && x->bb == b && sh[k] + 8u * x->size <= zw;
      if (!ok)
        break;
      es = x->size;
      Inst* bs = addrBase(x->args[0], off[k]);
      ok = !base || bs == base;
      base = bs;
      ld[k] = x;
      if (off[k] < o0)
        o0 = off[k];
    }
    if (!ok || n * es > WIDE_BYTES || n * es * 8 > M.wordBits)
      continue;
    u32 first = 0;
    for (u32 k = 0; k < n; k++)
      off[k] -= o0, first = off[k] ? first : k;
    u32 order = elemOrder(off, sh, n, es);
    if (!order || (es > 1 && ((order == 2) != M.bigEndian)))
      continue;
    // no store or call from the first load on
    bool started = false, clob = false;
    for (u32 q = 0; q < j && !clob; q++) {
      Inst* y = b->insts[q];
      for (u32 k = 0; k < n && !started; k++)
        started = y == ld[k];
      if (started && clobbers(y))
        clob = true;
    }
    if (clob)
      continue;
    Inst* l = insertAt(b, j++, Op::Load, IT_W, r->loc);
    l->size = (u8)(n * es);
    l->aux = 1;
    addArg(l, ld[first]->args[0]);
    Inst* v = l;
    if (es == 1 && (order == 2) != M.bigEndian) {
      v = insertAt(b, j++, Op::Bswap, IT_W, r->loc);
      v->imm = 8 * n;
      addArg(v, l);
    }
    replace(r, v);
  }
}

// consecutive 1/2/4-byte stores of one value shifted by multiples of element
// width are one wide store (byte swapped when es == 1 and order differs)
RIVR_NOINLINE void Opt::combineStores(Block* b) {
  Vec<Inst*>& g = scrInsts;
  for (u32 j = 0; j < b->insts.n; j++) {
    Inst* s = b->insts[j];
    if (s->dead || s->op != Op::Store || s->vol || (s->size != 1 && s->size != 2 && s->size != 4) || s->args[1]->ty != IT_W)
      continue;
    u32 es = s->size;
    auto source = [es](Inst* st, u32& t) {
      Inst* v = st->args[1];
      // Before narrowing, a narrow store may still have an explicit cast.
      if ((v->op == Op::ZExt || v->op == Op::SExt) && v->imm >= 8 * es && v->args[0]->ty == IT_W)
        v = v->args[0];
      t = 0;
      if ((v->op == Op::ShrL || v->op == Op::ShrA) && isC(v->args[1]) && v->args[1]->imm >= 0 && v->args[1]->imm < 64) {
        t = (u32)v->args[1]->imm;
        v = v->args[0];
      }
      return v;
    };
    u32 t0;
    Inst* v = source(s, t0);
    i64 o;
    Inst* base = addrBase(s->args[0], o);
    g.clear();
    g.push(s);
    u32 maxN = WIDE_BYTES / es;
    u32 last[WIDE_BYTES] = {j};
    for (u32 q = j + 1; q < b->insts.n && g.n < maxN; q++) {
      Inst* y = b->insts[q];
      if (y->dead)
        continue;
      if (y->op == Op::Load || y->op == Op::VLoad || clobbers(y)) {
        u32 t;
        i64 oy;
        if (y->op != Op::Store || y->vol || y->size != es || y->args[1]->ty != IT_W || source(y, t) != v ||
            addrBase(y->args[0], oy) != base)
          break;
        last[g.n] = q;
        g.push(y);
      }
    }
    for (u32 n = maxN; n >= 2; n /= 2) {
      if (n > g.n || n * es * 8 > M.wordBits)
        continue;
      i64 off[WIDE_BYTES], o0 = INT64_MAX;
      u32 sh[WIDE_BYTES];
      for (u32 k = 0; k < n; k++) {
        source(g[k], sh[k]);
        addrBase(g[k]->args[0], off[k]);
        if (off[k] < o0)
          o0 = off[k];
      }
      u32 first = 0;
      for (u32 k = 0; k < n; k++)
        off[k] -= o0, first = off[k] ? first : k;
      u32 order = elemOrder(off, sh, n, es);
      if (!order || (es > 1 && ((order == 2) != M.bigEndian)))
        continue;
      // the wide store takes the place of the last narrow store
      u32 at = last[n - 1] + 1;
      Inst* val = v;
      if (es == 1 && (order == 2) != M.bigEndian) {
        val = insertAt(b, at++, Op::Bswap, IT_W, s->loc);
        val->imm = 8 * n;
        addArg(val, v);
      }
      Inst* w = insertAt(b, at, Op::Store, IT_VOID, s->loc);
      w->size = (u8)(n * es);
      w->aux = 1;
      addArg(w, g[first]->args[0]);
      addArg(w, val);
      for (u32 k = 0; k < n; k++)
        kill(g[k]);
      break;
    }
  }
}

// A run of stores of integer constants at one base plus constants, with
// no other memory access between, writes known bytes: they are stored
// again with the fewest wide stores (later stores override earlier ones),
// at the run's last store. Without misaligned accesses only aligned ones.
RIVR_NOINLINE void Opt::combineConstStores(Block* b) {
  u32 wb = M.wordBits / 8;
  Vec<Inst*>& run = scrInsts2;
  run.clear();
  Vec<i16>& bytes = scrI16;
  bytes.clear();
  for (u32 j = 0; j <= b->insts.n; j++) {
    Inst* s = j < b->insts.n ? b->insts[j] : nullptr;
    if (s && s->dead)
      continue;
    i64 o;
    bool cst = s && s->op == Op::Store && !s->vol && isC(s->args[1]) &&
               ((s->args[1]->ty == IT_W && s->size <= wb) ||
                (isFloatTy(s->args[1]->ty) && s->size == floatBits(s->args[1]->ty) / 8));
    Inst* base = cst ? addrBase(s->args[0], o) : nullptr;
    i64 o0;
    if (cst && run.n && base == addrBase(run[0]->args[0], o0)) {
      run.push(s);
      continue;
    }
    bool mem = s && (s->op == Op::Load || s->op == Op::VLoad || clobbers(s) || s->op == Op::VStore);
    if (!s || mem) {
      if (run.n > 1)
        j = flushConst(b, run, bytes, j);
      run.clear();
      if (cst)
        run.push(s);
    }
  }
}

// the stores of run as wide ones; returns the scan position after them
RIVR_NOINLINE u32 Opt::flushConst(Block* b, Vec<Inst*>& run, Vec<i16>& bytes, u32 j) {
  u32 wb = M.wordBits / 8;
  i64 lo = INT64_MAX, hi = INT64_MIN, o;
  Inst* base = addrBase(run[0]->args[0], o);
  for (Inst* s : run) {
    addrBase(s->args[0], o);
    if (o < lo)
      lo = o;
    if (o + s->size > hi)
      hi = o + s->size;
  }
  if ((u64)hi - (u64)lo > 4096)
    return j;
  bytes.assign((u32)((u64)hi - (u64)lo), -1);
  for (Inst* s : run) {
    addrBase(s->args[0], o);
    for (u32 k = 0; k < s->size; k++) {
      u32 sh = M.bigEndian ? 8 * (s->size - 1 - k) : 8 * k;
      bytes[(u32)(o - lo) + k] = (i16)((u64)s->args[1]->imm >> sh & 255);
    }
  }
  // alignment of the base, for targets without misaligned accesses
  u32 balign = base->op == Op::Slot ? f->slots[(u32)base->imm].align : base->op == Op::Global ? M.globals[(u32)base->imm].align
                                                                                              : 1;
  bool mis = M.features & FT_MISALIGNED;
  bool vec16 = (M.features & FT_VEC) && M.vec.bytes >= 16 && M.vec.regs >= 16 && !M.vec.realign && M.vec.caps[0];
  Vec<Pair<i64, u32>> plan;
  for (u32 k = 0; k < bytes.n;) {
    if (bytes[k] < 0) {
      k++;
      continue;
    }
    if (vec16 && k + 16 <= bytes.n && ((!M.vec.align && mis) || (balign >= 16 && (lo + k) % 16 == 0))) {
      bool unif = true;
      for (u32 q = 1; unif && q < 16; q++)
        unif = bytes[k + q] == bytes[k];
      if (unif) {
        plan.push(makePair((i64)k, 16u));
        k += 16;
        continue;
      }
    }
    u32 n = wb;
    for (; n > 1; n /= 2) {
      bool ok = k + n <= bytes.n;
      for (u32 q = 0; ok && q < n; q++)
        ok = bytes[k + q] >= 0;
      if (ok && !mis)
        ok = balign >= n && (lo + k) % n == 0;
      if (ok)
        break;
    }
    plan.push(makePair((i64)k, n));
    k += n;
  }
  if (plan.n >= run.n)
    return j;
  u32 at = 0;
  while (b->insts[at] != run.back())
    at++;
  at++;
  u32 at0 = at;
  i16 lastB = -1;
  Inst *lastSp = nullptr, *lastVl = nullptr;
  for (auto& p : plan) {
    i64 off = lo + p.first;
    Inst* a = base;
    if (off) {
      Inst* c = insertAt(b, at++, Op::Const, IT_W, run.back()->loc);
      c->imm = canonW(off, M.wordBits);
      a = insertAt(b, at++, Op::Add, IT_W, run.back()->loc, base, c);
    }
    if (p.second == 16) {
      i16 bv = bytes[(u32)p.first];
      if (!lastSp || bv != lastB) {
        Inst* c = insertAt(b, at++, Op::Const, IT_W, run.back()->loc);
        c->imm = bv;
        lastSp = insertAt(b, at++, Op::VSplat, IT_V8, run.back()->loc, c);
        lastB = bv;
      }
      if (!lastVl) {
        lastVl = insertAt(b, at++, Op::Const, IT_W, run.back()->loc);
        lastVl->imm = 16;
      }
      Inst* w = insertAt(b, at++, Op::VStore, IT_VOID, run.back()->loc);
      w->size = 1;
      w->aux = balign >= 16 && off % 16 == 0 ? 2 : 0;
      addArg(w, a);
      addArg(w, lastSp);
      addArg(w, lastVl);
      continue;
    }
    u64 v = 0;
    for (u32 q = 0; q < p.second; q++) {
      u32 k = M.bigEndian ? q : p.second - 1 - q;
      v = v << 8 | (u64)bytes[(u32)p.first + k];
    }
    Inst* c = insertAt(b, at++, Op::Const, IT_W, run.back()->loc);
    c->imm = canonW(extConst((i64)v, p.second * 8, false), M.wordBits);
    Inst* w = insertAt(b, at++, Op::Store, IT_VOID, run.back()->loc);
    w->size = (u8)p.second;
    w->aux = mis && (balign < p.second || off % p.second) ? 1 : 0;
    addArg(w, a);
    addArg(w, c);
  }
  for (Inst* s : run)
    kill(s);
  return j + (at - at0);
}

// Floating-point contraction as GCC's -ffp-contract=fast (convert_mult_to_fma):
// a product whose only use is an add or subtract of its block (also through
// a negation) becomes one fused multiply-add, negated operands FNegs the
// backends fold into fmsub, fnmadd and fnmsub; without FT_FMA, FT_MADD
// (aux 1) also permits the product rounded, as on the R5000 and R10000
bool Opt::fusable(u8 ty) {
  if (ty == IT_F32 || ty == IT_F64)
    return hasFMA(M.features, ty) || (M.features & FT_MADD);
  return isVecFloat(ty) && (M.vec.caps[ty - IT_V8] & VC_FMA);
}

bool Opt::single(Inst* x, Block* b) {
  return irRealUsers(x) == 1 && x->bb == b;
}

// x as a product of i's block used only by i, neg when negated
Inst* Opt::product(Inst* x, Block* b, bool& neg) {
  neg = x->op == Op::FNeg;
  if (neg && single(x, b))
    x = x->args[0];
  return x->op == Op::FMul && single(x, b) ? x : nullptr;
}

// -x before instruction k of b
RIVR_NOINLINE Inst* Opt::negate(Inst* x, Block* b, u32& k) {
  if (x->op == Op::FNeg)
    return x->args[0];
  if (isC(x))
    return constBefore(b->insts[k++], x->imm ^ (i64)(1ull << (floatBits(x->ty) - 1)), x->ty);
  Inst* n = insertAt(b, k, Op::FNeg, x->ty, b->insts[k]->loc, x);
  k++;
  return n;
}

// a scalar accumulator s = s + x * y (including unrolled chains back to a
// loop phi) stays unfused where the CPU model's multiply-add is slower than
// its add: the loop waits on the add, the product runs ahead (GCC's
// avoid-fma-max-bits)
RIVR_NOINLINE bool Opt::carried(Inst* i, Inst* c) {
  if (M.latFMA <= M.latFAdd || isVecTy(i->ty))
    return false;
  auto chainOp = [](Op op) { return op == Op::FAdd || op == Op::FSub || op == Op::FMA; };
  Inst* p = c;
  for (u32 step = 0; step < 32 && p->op != Op::Phi; step++) {
    if (p->bb != i->bb || !chainOp(p->op))
      return false;
    if (p->op == Op::FMA) {
      p = p->args[2];
    } else {
      Inst *a = p->args[0], *b = p->args[1];
      bool aok = a->op == Op::Phi || (a->bb == i->bb && chainOp(a->op));
      bool bok = b->op == Op::Phi || (b->bb == i->bb && chainOp(b->op));
      if (!aok && !bok)
        return false;
      p = aok ? a : b;
    }
  }
  if (p->op != Op::Phi)
    return false;
  // only suppress FMA in tight innermost loops (direct or empty-latch backedge)
  bool tight = false;
  for (Block* s : i->bb->succs) {
    if (s == p->bb) {
      tight = true;
      break;
    }
    Inst* st = s->term();
    if (s->preds.n == 1 && st && st->op == Op::Br && st->tgt[0] == p->bb) {
      bool empty = true;
      for (Inst* x : s->insts)
        if (!x->dead && x != st && x->op != Op::DbgValue) {
          empty = false;
          break;
        }
      if (empty) {
        tight = true;
        break;
      }
    }
  }
  if (!tight)
    return false;
  Inst* cur = i;
  for (u32 step = 0; step < 32; step++) {
    for (Inst* a : p->args)
      if (a == cur)
        return true;
    Inst* next = nullptr;
    for (Inst* u : cur->users)
      if (!u->dead && u->bb == i->bb && chainOp(u->op)) {
        next = u;
        break;
      }
    if (!next)
      return false;
    cur = next;
  }
  return false;
}

void Opt::contract() {
  for (Block* b : f->blocks)
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (i->dead || (i->op != Op::FAdd && i->op != Op::FSub) || !fusable(i->ty))
        continue;
      bool sub = i->op == Op::FSub, neg;
      for (u32 j = 0; j < 2; j++) {
        Inst* m = product(i->args[j], b, neg);
        if (!m)
          continue;
        Inst *x = m->args[0], *y = m->args[1], *c = i->args[1 - j];
        if (carried(i, c))
          break;
        if (neg != (sub && j == 1)) {
          if (isC(y) || y->op == Op::FNeg)
            std::swap(x, y);
          x = negate(x, b, k);
        }
        if (sub && j == 0)
          c = negate(c, b, k);
        for (Inst* a : i->args)
          removeUser(a, i);
        i->args.clear();
        i->op = Op::FMA;
        i->aux = !isVecTy(i->ty) && !hasFMA(M.features, i->ty);
        addArg(i, x);
        addArg(i, y);
        addArg(i, c);
        changed = true;
        break;
      }
    }
}
