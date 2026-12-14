// rivr - SSA IR utilities: use lists, cleanup, printing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "fold.h"

IRFunc::~IRFunc() = default;

template <class T>
static inline void trimVec(Vec<T>& v, u32 maxBytes = 65536) {
  if ((size_t)v.cap * sizeof(T) > maxBytes)
    v.reset();
}

static constexpr char opNames[] =
    "const\0"
    "arg\0"
    "slot\0"
    "global\0"
    "func\0"
    "add\0"
    "sub\0"
    "mul\0"
    "divs\0"
    "divu\0"
    "rems\0"
    "remu\0"
    "and\0"
    "or\0"
    "xor\0"
    "shl\0"
    "shrl\0"
    "shra\0"
    "rotl\0"
    "rotr\0"
    "neg\0"
    "not\0"
    "bswap\0"
    "clz\0"
    "ctz\0"
    "popcnt\0"
    "bitrev\0"
    "crc32\0"
    "clmul\0"
    "clmulh\0"
    "uaddsat\0"
    "abs\0"
    "smin\0"
    "smax\0"
    "umin\0"
    "umax\0"
    "eq\0"
    "ne\0"
    "lts\0"
    "les\0"
    "ltu\0"
    "leu\0"
    "sext\0"
    "zext\0"
    "load\0"
    "store\0"
    "phi\0"
    "call\0"
    "syscall\0"
    "callind\0"
    "br\0"
    "condbr\0"
    "ret\0"
    "switch\0"
    "jumptable\0"
    "countset\0"
    "countbr\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "fdiv\0"
    "fneg\0"
    "feq\0"
    "fne\0"
    "flt\0"
    "fle\0"
    "itof\0"
    "ftoi\0"
    "fconv\0"
    "fsqrt\0"
    "fabs\0"
    "fmin\0"
    "fmax\0"
    "fma\0"
    "fround\0"
    "bitcast\0"
    "ext64\0"
    "trunc64\0"
    "mulhu\0"
    "mulhs\0"
    "select\0"
    "callres\0"
    "dbg\0"
    "vlen\0"
    "vload\0"
    "vstore\0"
    "vsplat\0"
    "vall\0"
    "vfirst\0"
    "vloaded\0"
    "vlanes\0"
    "vred\0"
    "vdot\0"
    "viota\0"
    "valignctl\0"
    "vrealign\0"
    "vunpack\0"
    "vperm\0"
    "vnarrow\0"
    "vdotb\0"
    "vreverse\0"
    "vextract\0"
    "vpack\0"
    "vswap\0"
    "prefetch\0"
    "vfield\0"
    "build_error\0"
    "sp\0"
    "pc\0"
    "bsp\0"
    "slotend\0"
    "addc\0"
    "subc\0"
    "memcopy\0"
    "memset\0"
    "asm\0";
static_assert(countStrs(opNames) == (u32)Op::COUNT, "opNames out of sync");

const char* opName(Op o) { return nthStr(opNames, (int)o); }

const char* featureName(u64 bit) {
  switch (bit) {
  case FT_MUL: return "mul";
  case FT_DIV: return "div";
  case FT_ROT32: return "rot32";
  case FT_ROT64: return "rot64";
  case FT_BSWAP: return "bswap";
  case FT_BSWAP_MEM: return "bswap-mem";
  case FT_MISALIGNED: return "misaligned";
  case FT_VEC: return "vec";
  case FT_SELECT: return "select";
  case FT_FSQRT: return "fsqrt";
  case FT_FMA: return "fma";
  case FT_FMINMAX: return "fminmax";
  case FT_FMOVE: return "fmove";
  case FT_CMP32: return "cmp32";
  case FT_INDEXED: return "indexed";
  case FT_CLOOP: return "cloop";
  case FT_PREFETCH: return "prefetch";
  case FT_CLZ: return "clz";
  case FT_DIV32: return "div32";
  case FT_FROUND: return "fround";
  case FT_F16: return "f16";
  case FT_F16CVT: return "f16cvt";
  case FT_MADD: return "madd";
  case FT_CARRY: return "carry";
  case FT_MULSTEP: return "mulstep";
  case FT_MULDIV64: return "muldiv64";
  case FT_FMAF: return "fmaf";
  case FT_FCVT64: return "fcvt64";
  case FT_UADDSAT: return "uaddsat";
  case FT_ABS: return "abs";
  case FT_MINMAX: return "minmax";
  case FT_FDIV: return "fdiv";
  case FT_REM: return "rem";
  case FT_CRC32C: return "crc32c";
  case FT_CRC32: return "crc32";
  case FT_CTZ: return "ctz";
  case FT_POPCNT: return "popcnt";
  case FT_BITREV: return "bitrev";
  case FT_CLMUL: return "clmul";
  case FT_MULHS: return "mulhs";
  case FT_FSELECT: return "fselect";
  case FT_REP_MEM: return "rep-mem";
  case FT_ERMS: return "erms";
  case FT_FSRM: return "fsrm";
  default: return "?";
  }
}

// whether x's arithmetic (no loads, they read stored addresses, which have
// escaped already) may contain the address of a slot or global: a walk over
// operands with a visited set (phis form cycles), within a budget
static bool hasAddress(Inst* x) {
  if (x->op == Op::Slot || x->op == Op::Global)
    return true;
  if (x->op == Op::Const || x->op == Op::Load || x->op == Op::Arg || isCall(x->op) || x->op == Op::Func)
    return false;
  const u32 BUDGET = 256;
  static Vec<Inst*> work, seen;
  work.clear();
  seen.clear();
  work.push(x);
  while (work.n) {
    Inst* v = work.back();
    work.pop();
    if (v->op == Op::Slot || v->op == Op::Global)
      return true;
    if (v->op == Op::Const || v->op == Op::Load || v->op == Op::Arg || isCall(v->op) || v->op == Op::Func)
      continue;
    bool dup = false;
    for (Inst* s2 : seen)
      dup |= s2 == v;
    if (dup)
      continue;
    if (seen.n >= BUDGET)
      return true;
    seen.push(v);
    for (Inst* a : v->args)
      work.push(a);
  }
  return false;
}

bool addressEscapes(Inst* x, Vec<Inst*>* uses) {
  static Vec<Inst*> work, seen;
  work.clear();
  seen.clear();
  auto push = [&](Inst* v) {
    for (Inst* s : seen)
      if (s == v)
        return;
    seen.push(v);
    work.push(v);
  };
  push(x);
  bool esc = false;
  auto escape = [&](Inst* u) {
    esc = true;
    if (uses)
      uses->push(u);
    return !uses;
  };
  while (work.n) {
    Inst* v = work.back();
    work.pop();
    for (Inst* u : v->users) {
      switch (u->op) {
      case Op::DbgValue:
      case Op::Eq:
      case Op::Ne:
      case Op::LtS:
      case Op::LeS:
      case Op::LtU:
      case Op::LeU:
        break;
      // volatile accesses: memory others (devices) may access as well
      case Op::Load:
      case Op::VLoad:
        if ((u->args[0] != v || u->vol) && escape(u))
          return true;
        break;
      case Op::Store:
      case Op::VStore:
        if ((u->args[0] != v || u->args[1] == v || u->vol) && escape(u))
          return true;
        break;
      // within the object: plus or minus an integer free of addresses
      // (where addrObject finds the object, else disambiguation could not)
      case Op::Add:
      case Op::Sub: {
        // For arguments, only retention matters, not the base of a derived address.
        if (x->op == Op::Arg) {
          push(u);
          break;
        }
        Inst* other = u->args[0] == v ? u->args[1] : u->args[0];
        if (u->args[0] == u->args[1] || (u->op == Op::Sub && u->args[1] == v) || hasAddress(other) || addrObject(u) != x) {
          if (escape(u))
            return true;
          break;
        }
        push(u);
        break;
      }
      case Op::Phi:
        if (x->op != Op::Arg && addrObject(u) != x) {
          if (escape(u))
            return true;
          break;
        }
        push(u);
        break;
      default:
        if (escape(u))
          return true;
      }
    }
  }
  return esc;
}

void escapeAnalysis(IRModule& m, bool program) {
  m.escapes.resize(m.globals.n);
  for (u32 g = 0; g < m.globals.n; g++)
    m.escapes[g] = !program && m.globals[g].exported;
  // an address in data escapes
  for (const Global& g : m.globals)
    for (const GlobalRef& r : g.refs)
      if (!r.func)
        m.escapes[r.index] = 1;
  for (IRFunc* f : m.funcs)
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && i->op == Op::Global && !m.escapes[(u32)i->imm] && addressEscapes(i))
          m.escapes[(u32)i->imm] = 1;
}

static Inst* const ADDR_SELF = (Inst*)(uintptr_t)1;

RIVR_NOINLINE static Inst* addrObjectRec(Inst* a, u32 d, u32& budget, Inst** seen, u32& nseen) {
  for (; d < 16 && budget; d++) {
    budget--;
    if (a->op == Op::Slot || a->op == Op::Global)
      return a;
    if (a->op == Op::Phi) {
      if (!a->args.n)
        return nullptr;
      for (u32 k = 0; k < nseen; k++)
        if (seen[k] == a)
          return ADDR_SELF;
      seen[nseen++] = a;
      Inst* obj = nullptr;
      bool ok = true;
      for (Inst* arg : a->args) {
        Inst* r = addrObjectRec(arg, d + 1, budget, seen, nseen);
        if (!r) {
          ok = false;
          break;
        }
        if (r == ADDR_SELF)
          continue;
        if (obj && (obj->op != r->op || obj->imm != r->imm)) {
          ok = false;
          break;
        }
        obj = r;
      }
      nseen--;
      if (!ok)
        return nullptr;
      return obj ? obj : nseen ? ADDR_SELF
                               : nullptr;
    }
    // pointer minus integer (not pointer minus pointer)
    if (a->op == Op::Sub) {
      if (hasAddress(a->args[1]))
        return nullptr;
      a = a->args[0];
      continue;
    }
    if (a->op != Op::Add || a->args[0] == a->args[1])
      return nullptr;
    if (a->args[1]->op == Op::Const) {
      a = a->args[0];
      continue;
    }
    if (a->args[0]->op == Op::Const) {
      a = a->args[1];
      continue;
    }
    // pointer plus integer: at most one operand carries an address
    Inst* l = addrObjectRec(a->args[0], d + 1, budget, seen, nseen);
    Inst* r = addrObjectRec(a->args[1], d + 1, budget, seen, nseen);
    if (l && r)
      return nullptr;
    return l ? l : r;
  }
  return nullptr;
}

Inst* addrObject(Inst* a) {
  Op op = a->op;
  if (op == Op::Slot || op == Op::Global)
    return a;
  if (op == Op::Add && a->args[1]->op == Op::Const &&
      (a->args[0]->op == Op::Slot || a->args[0]->op == Op::Global))
    return a->args[0];
  if (op != Op::Add && op != Op::Sub && op != Op::Phi)
    return nullptr;
  u32 budget = 64, nseen = 0;
  Inst* seen[16];
  Inst* r = addrObjectRec(a, 0, budget, seen, nseen);
  return r == ADDR_SELF ? nullptr : r;
}

Inst* addrBase(Inst* a, i64& off) {
  off = 0;
  while (a->op == Op::Add && a->args[1]->op == Op::Const) {
    off += a->args[1]->imm;
    a = a->args[0];
  }
  return a;
}

bool readOnlyObject(const IRModule& m, Inst* obj) {
  if (!obj || obj->op != Op::Global)
    return false;
  u8 s = m.globals[(u32)obj->imm].sect;
  return s == Global::RODATA || s == Global::RELRO;
}

u64 irEpoch = 1;
u64 memEpoch = 1;

void addArg(Inst* i, Inst* a) {
  irEpoch++;
  if (isMemOrAddrOp(i->op) || isMemOrAddrOp(a->op))
    memEpoch++;
  i->args.push(a);
  a->users.push(i);
}

const Loc IRFunc::zeroLoc = {};

Inst* IRFunc::newInst(Op op, u8 ty, Block* bb, const Loc& loc) {
  Inst* i = A.make<Inst>();
  i->op = op;
  i->ty = ty;
  i->id = nextId++;
  i->bb = bb;
  i->loc = loc;
  return i;
}

Inst* IRFunc::newInst(Op op, u8 ty, Block* bb, const Loc& loc, Inst* a) {
  Inst* i = newInst(op, ty, bb, loc);
  if (a)
    addArg(i, a);
  return i;
}

Inst* IRFunc::newInst(Op op, u8 ty, Block* bb, const Loc& loc, Inst* a, Inst* b) {
  Inst* i = newInst(op, ty, bb, loc, a);
  if (b)
    addArg(i, b);
  return i;
}

Inst* IRFunc::newInst(Op op, u8 ty, Block* bb, const Loc& loc, Inst* a, Inst* b, Inst* c) {
  Inst* i = newInst(op, ty, bb, loc, a, b);
  if (c)
    addArg(i, c);
  return i;
}

Inst* IRFunc::newConst(i64 v, u8 ty, Block* bb, const Loc& loc) {
  Inst* k = newInst(Op::Const, ty, bb, loc);
  k->imm = v;
  return k;
}

Inst* IRFunc::emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc) {
  Inst* i = newInst(op, ty, bb, loc);
  bb->insts.insert(pos, i);
  return i;
}

Inst* IRFunc::emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc, Inst* a) {
  Inst* i = newInst(op, ty, bb, loc, a);
  bb->insts.insert(pos, i);
  return i;
}

Inst* IRFunc::emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b) {
  Inst* i = newInst(op, ty, bb, loc, a, b);
  bb->insts.insert(pos, i);
  return i;
}

Inst* IRFunc::emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b, Inst* c) {
  Inst* i = newInst(op, ty, bb, loc, a, b, c);
  bb->insts.insert(pos, i);
  return i;
}

Inst* IRFunc::emitEnd(Block* bb, Op op, u8 ty, const Loc& loc) {
  Inst* i = newInst(op, ty, bb, loc);
  bb->insts.push(i);
  return i;
}

Inst* IRFunc::emitEnd(Block* bb, Op op, u8 ty, const Loc& loc, Inst* a) {
  Inst* i = newInst(op, ty, bb, loc, a);
  bb->insts.push(i);
  return i;
}

Inst* IRFunc::emitEnd(Block* bb, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b) {
  Inst* i = newInst(op, ty, bb, loc, a, b);
  bb->insts.push(i);
  return i;
}

Inst* IRFunc::emitEnd(Block* bb, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b, Inst* c) {
  Inst* i = newInst(op, ty, bb, loc, a, b, c);
  bb->insts.push(i);
  return i;
}

Inst* IRFunc::emitConstAt(Block* bb, u32 pos, i64 v, u8 ty, const Loc& loc) {
  Inst* k = newConst(v, ty, bb, loc);
  bb->insts.insert(pos, k);
  return k;
}

Inst* IRFunc::emitConstEnd(Block* bb, i64 v, u8 ty, const Loc& loc) {
  Inst* k = newConst(v, ty, bb, loc);
  bb->insts.push(k);
  return k;
}

Block* IRFunc::newBlock(bool sealed, bool push) {
  Block* b = A.make<Block>();
  b->sealed = sealed;
  b->reachable = sealed;
  if (push) {
    b->id = blocks.n;
    blocks.push(b);
  }
  return b;
}

RIVR_NOINLINE void removeUser(Inst* v, Inst* user) {
  irEpoch++;
  if (isMemOrAddrOp(user->op) || isMemOrAddrOp(v->op))
    memEpoch++;
  for (u32 k = v->users.n; k-- > 0;)
    if (v->users[k] == user) {
      if (user->op == Op::DbgValue) {
        v->users.erase(k);
        return;
      }
      // swap with the last non-DbgValue user so -g never changes user order
      u32 last = v->users.n;
      while (last > k + 1 && v->users[last - 1]->op == Op::DbgValue)
        last--;
      v->users[k] = v->users[last - 1];
      if (last == v->users.n)
        v->users.pop();
      else
        v->users.erase(last - 1);
      return;
    }
}

void replaceAllUses(Inst* old, Inst* nw) {
  if (old == nw)
    return;
  irEpoch++;
  bool mem = isMemOrAddrOp(old->op) || isMemOrAddrOp(nw->op);
  for (Inst* u : old->users) {
    mem |= isMemOrAddrOp(u->op);
    for (Inst*& a : u->args)
      if (a == old) {
        a = nw;
        nw->users.push(u);
      }
  }
  if (mem)
    memEpoch++;
  old->users.clear();
}

void clearDbg(Inst* u) {
  for (Inst* a : u->args)
    removeUser(a, u);
  u->args.clear();
}

Inst* irSoleUser(const Inst* i) {
  Inst* x = nullptr;
  for (Inst* u : i->users) {
    if (u->dead || u->op == Op::DbgValue)
      continue;
    if (x)
      return nullptr;
    x = u;
  }
  return x;
}

u32 irRealUsers(const Inst* i) {
  u32 n = 0;
  for (const Inst* u : i->users)
    n += !u->dead && u->op != Op::DbgValue;
  return n;
}

void irCopyMeta(Inst* dst, const Inst* src) {
  dst->size = src->size;
  dst->sign = src->sign;
  dst->vol = src->vol;
  dst->ptr = src->ptr;
  dst->tc = src->tc;
  dst->aux = src->aux;
}

u32 irAccessBytes(const Inst* i) {
  if (i->op == Op::Load || i->op == Op::Store)
    return i->size;
  if (i->op == Op::VLoad && !i->imm && (i->aux == 0 || i->aux == 2) && i->args.n >= 2 &&
      i->args[1]->op == Op::Const && i->args[1]->imm > 0 && i->args[1]->imm <= 64)
    return (u32)i->args[1]->imm * (i->size ? i->size : laneBytes(i->ty));
  if (i->op == Op::VStore && !i->imm && (i->aux == 0 || i->aux == 2) && i->args.n >= 3 &&
      i->args[2]->op == Op::Const && i->args[2]->imm > 0 && i->args[2]->imm <= 64)
    return (u32)i->args[2]->imm * (i->size ? i->size : laneBytes(i->args[1]->ty));
  return 0;
}

static bool isPtrRoot(Inst* p) {
  return p->op == Op::Slot || p->op == Op::Global || p->op == Op::Arg;
}

static bool boundedIndexMax(Inst* idx, u64& maxBytes) {
  u32 sh = 0;
  if (idx->op == Op::Shl && idx->args[1]->op == Op::Const && idx->args[1]->imm >= 0 && idx->args[1]->imm <= 8) {
    sh = (u32)idx->args[1]->imm;
    idx = idx->args[0];
  }
  u64 limit = ~0ull;
  if (idx->op == Op::ZExt && idx->imm > 0 && idx->imm < 64) {
    limit = (1ull << (u32)idx->imm) - 1;
    idx = idx->args[0];
  }
  if (idx->op == Op::And && idx->args[1]->op == Op::Const && idx->args[1]->imm > 0) {
    u64 c = (u64)idx->args[1]->imm & limit;
    if (c > 0 && c < (1ull << (31 - sh))) {
      maxBytes = c << sh;
      return true;
    }
  }
  if (idx->op == Op::Load && !idx->sign && idx->size && idx->size <= 2) {
    u64 lmax = (1ull << (idx->size * 8u)) - 1;
    if (lmax < limit)
      limit = lmax;
  }
  if (limit <= 0xffffu) {
    maxBytes = limit << sh;
    return true;
  }
  return false;
}

bool addrRange(Inst* a, u32 sz, Inst*& base, i64& lo, i64& hi) {
  if (!sz)
    return false;
  i64 off = 0, span = (i64)sz;
  for (u32 depth = 0; depth < 8; depth++) {
    i64 d = 0;
    a = addrBase(a, d);
    off += d;
    if (a->op == Op::Add && a->ptr && a->aux && a->args.n == 2) {
      if (off < 0 || off + span > (i64)a->aux)
        return false;
      Inst *x = a->args[0], *y = a->args[1];
      i64 dx = 0, dy = 0;
      Inst *bx = addrBase(x, dx), *by = addrBase(y, dy);
      bool rx = isPtrRoot(bx), ry = isPtrRoot(by);
      if (rx && !ry && !addrObject(y)) {
        base = bx;
        lo = dx + off;
        hi = dx + off + (i64)a->aux;
        return true;
      }
      if (ry && !rx && !addrObject(x)) {
        base = by;
        lo = dy + off;
        hi = dy + off + (i64)a->aux;
        return true;
      }
      if (bx->op == Op::Add && bx->ptr && bx->aux && !ry && !addrObject(y)) {
        off += dx;
        a = bx;
        continue;
      }
      if (by->op == Op::Add && by->ptr && by->aux && !rx && !addrObject(x)) {
        off += dy;
        a = by;
        continue;
      }
      return false;
    }
    if (a->op == Op::Add && a->args.n == 2 && span <= (1ll << 30)) {
      Inst *x = a->args[0], *y = a->args[1];
      u64 maxB = 0;
      auto tryMask = [&](Inst* ptr, Inst* idx) -> bool {
        if (addrObject(idx) || !boundedIndexMax(idx, maxB))
          return false;
        i64 dp = 0;
        Inst* bp = addrBase(ptr, dp);
        i64 nlo, total = span + (i64)maxB, nhi;
        if (total >= (1ll << 31) || __builtin_add_overflow(dp, off, &nlo) || __builtin_add_overflow(nlo, total, &nhi))
          return false;
        if (isPtrRoot(bp) || bp->op == Op::Load) {
          base = bp;
          lo = nlo;
          hi = nhi;
          return true;
        }
        if (bp->op == Op::Add) {
          off = nlo;
          span = total;
          a = bp;
          return false;
        }
        return false;
      };
      Inst* prev = a;
      if (tryMask(x, y))
        return true;
      if (a != prev)
        continue;
      if (tryMask(y, x))
        return true;
      if (a != prev)
        continue;
    }
    base = a;
    lo = off;
    hi = off + span;
    return true;
  }
  return false;
}
bool mayAliasImpl(const IRModule& M, Inst* s, u32 n, Inst* l, u32 m, bool (*priv)(Inst*, void*), void* ctx, u8 cs, u8 cl) {
  Inst *os = addrObject(s), *ol = addrObject(l);
  if (readOnlyObject(M, ol))
    return false;
  if (os && ol && (os->op != ol->op || os->imm != ol->imm))
    return false;
  if ((!os && ol && priv(ol, ctx)) || (!ol && os && priv(os, ctx)))
    return false;
  i64 ds, dl;
  Inst *bs = addrBase(s, ds), *bl = addrBase(l, dl);
  bool same = bs == bl || (bs->op == bl->op && (bs->op == Op::Slot || bs->op == Op::Global) && bs->imm == bl->imm);
  if (same)
    return !n || !m || (ds < dl + (i64)m && dl < ds + (i64)n);
  Inst *rs, *rl;
  i64 loS, hiS, loL, hiL;
  if (addrRange(s, n, rs, loS, hiS) && addrRange(l, m, rl, loL, hiL) &&
      (rs == rl || (rs->op == rl->op && (rs->op == Op::Slot || rs->op == Op::Global) && rs->imm == rl->imm)))
    return loS < hiL && loL < hiS;
  return classesAlias(M, cs, cl);
}

bool irDominates(const Vec<i32>& idom, Block* a, Block* b) {
  i32 aid = (i32)a->id;
  const i32* idomP = idom.p;
  for (i32 x = (i32)b->id; x >= 0; x = idomP[(u32)x]) {
    if (x == aid)
      return true;
    if (!x)
      break;
  }
  return false;
}

bool irMatchConstStep(Inst* inc, Inst* iv, i64& step) {
  if (!inc || inc->op != Op::Add || inc->ty != IT_W || inc->args[0] != iv || inc->args[1]->op != Op::Const)
    return false;
  step = inc->args[1]->imm;
  return true;
}

Block* splitEdges(IRModule& M, IRFunc* f, Block* b, const Vec<u32>& ks, Block* after, const Loc& loc) {
  f->cfgEpoch++;
  Block* d = f->newBlock(true, false);
  d->id = f->blocks.n;
  u32 at = f->blocks.n;
  while (after && f->blocks[at - 1] != after)
    at--;
  f->blocks.insert(at, d);
  auto make = [&](Op op, u8 ty, Loc l) { return f->emitEnd(d, op, ty, l); };
  for (Inst* x : b->insts) {
    if (x->dead || x->op != Op::Phi)
      continue;
    Inst* v = x->args[ks[0]];
    bool same = true;
    for (u32 k : ks)
      same &= x->args[k] == v;
    if (!same) {
      v = make(Op::Phi, x->ty, x->loc);
      for (u32 k : ks)
        addArg(v, x->args[k]);
    }
    for (u32 j = ks.n; j-- > 0;)
      removeUser(x->args[ks[j]], x);
    for (u32 j = ks.n; j-- > 1;)
      x->args.erase(ks[j]);
    x->args[ks[0]] = v;
    v->users.push(x);
  }
  make(Op::Br, IT_VOID, loc)->tgt[0] = b;
  for (u32 k : ks) {
    Block* p = b->preds[k];
    Inst* t = p->term();
    if (hasTgt(t->op))
      for (u32 q = 0; q < countof(t->tgt); q++)
        if (t->tgt[q] == b) {
          t->tgt[q] = d;
          break;
        }
    for (Block*& s : p->succs)
      if (s == b) {
        s = d;
        break;
      }
    d->preds.push(p);
  }
  for (u32 j = ks.n; j-- > 1;)
    b->preds.erase(ks[j]);
  b->preds[ks[0]] = d;
  d->succs.push(b);
  return d;
}

static void removePred(Block* s, Block* p) {
  for (u32 k = s->preds.n; k-- > 0;) {
    if (s->preds[k] != p)
      continue;
    s->preds.erase(k);
    for (Inst* i : s->insts) {
      if (i->op != Op::Phi || i->dead)
        continue;
      removeUser(i->args[k], i);
      i->args.erase(k);
    }
  }
}

void killInst(Inst* i) {
  irEpoch++;
  if (isMemOrAddrOp(i->op))
    memEpoch++;
  for (Inst* a : i->args)
    removeUser(a, i);
  i->args.clear();
  i->dead = true;
}

// Block::reachable from the entry; returns count of reachable blocks
u32 markReachable(IRFunc* f) {
  u32 nb = f->blocks.n;
  Block** bp = f->blocks.p;
  for (u32 k = 0; k < nb; k++)
    bp[k]->reachable = false;
  static Vec<Block*> work;
  work.reserve(nb);
  Block** wp = work.p;
  bp[0]->reachable = true;
  wp[0] = bp[0];
  u32 wn = 1, reached = 1;
  while (wn) {
    Block* b = wp[--wn];
    u32 ns = b->succs.n;
    Block** sp = b->succs.p;
    for (u32 k = 0; k < ns; k++) {
      Block* s = sp[k];
      if (!s->reachable) {
        s->reachable = true;
        reached++;
        wp[wn++] = s;
      }
    }
  }
  trimVec(work);
  return reached;
}

void cutUnreachable(IRFunc* f) {
  markReachable(f);
  for (Block* b : f->blocks)
    if (!b->reachable)
      while (b->succs.n)
        removeEdge(f, b, b->succs[0]);
}

void irCleanup(IRFunc* f, bool cyclicDce) {
  bool cfgSame = f->cleanCfgEpoch == f->cfgEpoch && f->cleanBlocks == f->blocks.n;
  if (cfgSame && f->cleanEpoch == irEpoch && f->cleanNext == f->nextId && (!cyclicDce || f->cleanCyclic))
    return;
  bool hasPhi = false;
  if (!cfgSame) {
    if (f->blocks.n <= 1) {
      if (f->blocks.n) {
        f->blocks[0]->reachable = true;
        f->blocks[0]->id = 0;
      }
      if (f->cleanEpoch == irEpoch && f->cleanBlocks == f->blocks.n && f->cleanNext == f->nextId && (!cyclicDce || f->cleanCyclic)) {
        f->cleanCfgEpoch = f->cfgEpoch;
        return;
      }
    } else {
      // reachability from entry (also of edges passes change directly)
      const Vec<Block*>& rpo = irRPO(f);
      bool all = rpo.n == f->blocks.n;
      if (all) {
        for (Block* b : f->blocks)
          b->reachable = true;
        if (f->cleanEpoch == irEpoch && f->cleanBlocks == f->blocks.n && f->cleanNext == f->nextId &&
            (!cyclicDce || f->cleanCyclic)) {
          f->cleanCfgEpoch = f->cfgEpoch;
          return;
        }
      } else {
        for (Block* b : f->blocks)
          b->reachable = false;
        for (Block* b : rpo)
          b->reachable = true;
        for (Block* b : f->blocks) {
          if (b->reachable)
            continue;
          for (Block* s : b->succs)
            if (s->reachable)
              removePred(s, b);
          for (Inst* i : b->insts) {
            irEpoch++;
            for (Inst* a : i->args)
              if (a->bb->reachable)
                removeUser(a, i);
            i->args.reset();
            i->users.reset();
            i->dead = true;
          }
        }
        u32 nb = 0;
        for (Block* b : f->blocks)
          if (b->reachable)
            f->blocks[nb++] = b;
        f->blocks.resize(nb);
        f->cfgEpoch++;
        f->rpoEpoch = f->cfgEpoch;
        f->rpoBlocks = nb;
      }
    }
  }

  // phis made trivial by removed predecessors
  if (!cfgSame && f->blocks.n > 1) {
    static Vec<Block*> phiBlocks;
    phiBlocks.clear();
    bool phiChanged = false;
    auto simplifyBlockPhis = [&](Block* b) {
      bool bHasPhi = false;
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        if (i->op != Op::Phi)
          break;
        Inst* same = nullptr;
        bool trivial = true;
        for (Inst* a : i->args) {
          if (a == i || a == same)
            continue;
          if (same) {
            trivial = false;
            break;
          }
          same = a;
        }
        if (!trivial || !same) {
          bHasPhi = true;
          continue;
        }
        killInst(i);
        replaceAllUses(i, same);
        phiChanged = true;
      }
      return bHasPhi;
    };
    for (Block* b : f->blocks) {
      if (!b->insts.n || (!b->insts[0]->dead && b->insts[0]->op != Op::Phi))
        continue;
      if (simplifyBlockPhis(b))
        phiBlocks.push(b);
    }
    while (phiChanged) {
      phiChanged = false;
      u32 k = 0;
      for (u32 j = 0; j < phiBlocks.n; j++) {
        Block* b = phiBlocks[j];
        if (simplifyBlockPhis(b))
          phiBlocks[k++] = b;
      }
      phiBlocks.n = k;
    }
    hasPhi = phiBlocks.n != 0;
    trimVec(phiBlocks);
  } else if (cyclicDce) {
    for (Block* b : f->blocks) {
      Inst** ip = b->insts.p;
      u32 ni = b->insts.n;
      for (u32 idx = 0; idx < ni; idx++) {
        Inst* i = ip[idx];
        if (i->dead)
          continue;
        if (i->op == Op::Phi)
          hasPhi = true;
        break;
      }
      if (hasPhi)
        break;
    }
  }

  if (!hasPhi || !cyclicDce) {
    auto hasRealUser = [](Inst* i) {
      Inst** up = i->users.p;
      u32 nu = i->users.n;
      for (u32 k = 0; k < nu; k++) {
        Inst* u = up[k];
        if (!u->dead && u->op != Op::DbgValue)
          return true;
      }
      return false;
    };
    static Vec<Inst*> deadWl;
    deadWl.clear();
    static Vec<u32> dirtyStamp;
    static u32 dirtyGen = 0;
    u32 nb = f->blocks.n;
    if (!cfgSame)
      for (u32 bi = 0; bi < nb; bi++)
        f->blocks[bi]->id = bi;
    if (dirtyStamp.n < nb)
      dirtyStamp.resize(nb);
    if (++dirtyGen == 0) {
      dirtyStamp.fill(0);
      dirtyGen = 1;
    }
    u32* dSp = dirtyStamp.p;
    bool hasDbg = f->dbgVars.n != 0;
    bool deadAny = false, slotDead = false, hasSlotEnd = false, sawPhi = false;
    u32 alive = 0;
    auto killDead = [&](Inst* i) {
      if (i->op == Op::Slot)
        slotDead = true;
      if (hasDbg)
        for (Inst* u : i->users)
          if (u->op == Op::DbgValue) {
            for (Inst* a : u->args)
              if (a != i && !a->dead)
                removeUser(a, u);
            u->args.reset();
          }
      i->users.reset();
      for (Inst* a : i->args)
        if (!a->dead) {
          removeUser(a, i);
          if ((!hasDbg ? !a->users.n : !hasRealUser(a)) && isPure(a->op) && !a->vol)
            deadWl.push(a);
        }
      i->args.reset();
      i->dead = true;
      dSp[i->bb->id] = dirtyGen;
      deadAny = true;
    };
    for (u32 bi = nb; bi-- > 0;) {
      Block* b = f->blocks[bi];
      Inst** ip = b->insts.p;
      for (u32 idx = b->insts.n; idx-- > 0;) {
        Inst* i = ip[idx];
        if (i->dead) {
          if (i->op == Op::Slot)
            slotDead = true;
          dSp[bi] = dirtyGen;
          deadAny = true;
          continue;
        }
        Op op = i->op;
        if (op == Op::Phi)
          sawPhi = true;
        if (!hasDbg && i->users.n) {
          alive++;
          continue;
        }
        if (op == Op::SlotEnd) {
          hasSlotEnd = true;
          alive++;
          continue;
        }
        if (op != Op::DbgValue && isPure(op) && !i->vol && (!hasDbg || !hasRealUser(i)))
          killDead(i);
        else
          alive++;
      }
    }
    while (deadWl.n) {
      Inst* i = deadWl.back();
      deadWl.pop();
      if (!i->dead && (!hasDbg ? !i->users.n : !hasRealUser(i)) && isPure(i->op) && !i->vol) {
        killDead(i);
        alive--;
      }
    }
    trimVec(deadWl, 65536);
    if (hasSlotEnd && slotDead && f->slots.n) {
      static Vec<u8> used;
      if (used.n < f->slots.n)
        used.resize(f->slots.n);
      memset(used.p, 0, f->slots.n);
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && i->op == Op::Slot)
            used.p[(u32)i->imm] = 1;
      for (Block* b : f->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && i->op == Op::SlotEnd && !used.p[(u32)i->imm]) {
            i->args.reset();
            i->users.reset();
            i->dead = true;
            dSp[b->id] = dirtyGen;
            deadAny = true;
            alive--;
          }
      trimVec(used);
    }
    bool renumber = f->nextId > alive + (alive >> 2) + 64;
    bool renumbered = false;
    if (deadAny || renumber) {
      u32 nid = 0;
      for (u32 bi = 0; bi < nb; bi++) {
        if (!renumber && dSp[bi] != dirtyGen)
          continue;
        Block* b = f->blocks[bi];
        Inst** ip = b->insts.p;
        u32 ni = b->insts.n, k = 0;
        for (u32 idx = 0; idx < ni; idx++) {
          Inst* i = ip[idx];
          if (i->dead) {
            i->args.reset();
            if (!i->users.n)
              i->users.reset();
            continue;
          }
          if (renumber) {
            if (i->id != nid) {
              i->id = nid;
              renumbered = true;
            }
            nid++;
          }
          ip[k++] = i;
        }
        b->insts.n = k;
      }
      if (renumber && f->nextId != nid) {
        f->nextId = nid;
        renumbered = true;
      }
    }
    trimVec(dirtyStamp, 65536);
    if (renumbered)
      irEpoch++;
    f->cleanEpoch = irEpoch;
    f->cleanCfgEpoch = f->cfgEpoch;
    f->cleanBlocks = f->blocks.n;
    f->cleanNext = f->nextId;
    f->cleanCyclic = cyclicDce || !sawPhi;
    return;
  }

  // dead code elimination: live is what effects and terminators read,
  // transitively (mark and sweep), which also removes cycles of phis and
  // their steps (an induction variable a counted loop no longer tests)
  static Vec<Inst*> wl;
  wl.reserve(f->nextId);
  Inst** wlP = wl.p;
  u32 wlN = 0;
  static Vec<u8> live;
  static u8 liveMark = 0;
  liveMark += 2;
  if (liveMark == 0) {
    liveMark = 2;
    if (live.n)
      memset(live.p, 0, live.n);
  }
  if (live.n < f->nextId) {
    u32 old = live.n;
    live.resize(f->nextId);
    memset(live.p + old, 0, f->nextId - old);
  }
  u8 mark = liveMark;
  u8* liveP = live.p;
  static Vec<Inst*> slotInsts, slotEnds;
  slotInsts.clear();
  slotEnds.clear();
  bool hasSlots = f->slots.n != 0;
  u32 totalAlive = 0, deadSeen = 0, dbgSeen = 0, liveCount = 0;
  for (Block* b : f->blocks) {
    Inst** ip = b->insts.p;
    u32 ni = b->insts.n;
    for (u32 idx = 0; idx < ni; idx++) {
      Inst* i = ip[idx];
      if (i->dead) {
        deadSeen++;
        continue;
      }
      totalAlive++;
      Op op = i->op;
      if (op == Op::DbgValue) {
        dbgSeen++;
        continue;
      }
      if (op == Op::SlotEnd) {
        if (hasSlots)
          slotEnds.push(i);
        continue;
      }
      if (hasSlots && op == Op::Slot)
        slotInsts.push(i);
      if (!isPure(op) || i->vol) {
        liveP[i->id] = mark;
        liveCount++;
        if (i->args.n)
          wlP[wlN++] = i;
      }
    }
  }
  while (wlN) {
    Inst* i = wlP[--wlN];
    Inst** ap = i->args.p;
    u32 na = i->args.n;
    for (u32 k = 0; k < na; k++) {
      Inst* a = ap[k];
      if (!a->dead && liveP[a->id] != mark) {
        liveP[a->id] = mark;
        liveCount++;
        if (a->op > Op::Func && a->args.n)
          wlP[wlN++] = a;
      }
    }
  }
  // the end of a slot stays while its address is used
  if (slotEnds.n) {
    static Vec<u8> used;
    if (used.n < f->slots.n)
      used.resize(f->slots.n);
    memset(used.p, 0, f->slots.n);
    for (Inst* s : slotInsts)
      if (liveP[s->id] == mark)
        used.p[(u32)s->imm] = 1;
    for (Inst* e : slotEnds)
      if (used.p[(u32)e->imm]) {
        liveP[e->id] = mark;
        liveCount++;
      }
    trimVec(used);
  }

  // fast path: nothing dead and ids within slack
  if (!deadSeen && liveCount + dbgSeen == totalAlive && f->nextId <= totalAlive + (totalAlive >> 2) + 64) {
    if (!cfgSame) {
      u32 bid = 0;
      for (Block* b : f->blocks)
        b->id = bid++;
    }
    f->cleanEpoch = irEpoch;
    f->cleanCfgEpoch = f->cfgEpoch;
    f->cleanBlocks = f->blocks.n;
    f->cleanNext = f->nextId;
    f->cleanCyclic = true;
    trimVec(wl, 65536);
    if (live.cap > 65536) {
      live.reset();
      liveMark = 0;
    }
    trimVec(slotInsts, 65536);
    trimVec(slotEnds, 65536);
    return;
  }

  // fast path 2: no newly dead values (only already-dead insts to compact and renumber in one pass)
  if (liveCount + dbgSeen == totalAlive) {
    bool renumber = f->nextId > totalAlive + (totalAlive >> 2) + 64;
    bool renumbered = false;
    u32 bid = 0, id = 0;
    for (Block* b : f->blocks) {
      if (!cfgSame)
        b->id = bid++;
      Inst** ip = b->insts.p;
      u32 ni = b->insts.n, k = 0;
      for (u32 idx = 0; idx < ni; idx++) {
        Inst* i = ip[idx];
        if (i->dead) {
          i->args.reset();
          if (!i->users.n)
            i->users.reset();
          continue;
        }
        if (renumber) {
          if (i->id != id) {
            i->id = id;
            renumbered = true;
          }
          id++;
        }
        ip[k++] = i;
      }
      b->insts.n = k;
    }
    if (renumber && f->nextId != id) {
      f->nextId = id;
      renumbered = true;
    }
    if (renumbered)
      irEpoch++;
    f->cleanEpoch = irEpoch;
    f->cleanCfgEpoch = f->cfgEpoch;
    f->cleanBlocks = f->blocks.n;
    f->cleanNext = f->nextId;
    f->cleanCyclic = true;
    trimVec(wl, 65536);
    if (live.cap > 65536) {
      live.reset();
      liveMark = 0;
    }
    trimVec(slotInsts, 65536);
    trimVec(slotEnds, 65536);
    return;
  }

  // kill dead values (marking their debug markers unavailable), compact and renumber
  static Vec<Inst*> dirtyUsers;
  dirtyUsers.clear();
  auto detachUser = [&](Inst* a, Inst* u) {
    if (a->users.n > 16) {
      if (isMemOrAddrOp(u->op) || isMemOrAddrOp(a->op))
        memEpoch++;
      if (liveP[a->id] == mark) {
        liveP[a->id] = mark | 1;
        dirtyUsers.push(a);
      }
    } else
      removeUser(a, u);
  };
  bool needRenumber = false;
  u32 bid = 0, id = 0;
  for (Block* b : f->blocks) {
    if (!cfgSame)
      b->id = bid++;
    Inst** ip = b->insts.p;
    u32 ni = b->insts.n, k = 0;
    for (u32 idx = 0; idx < ni; idx++) {
      Inst* i = ip[idx];
      if (i->dead) {
        i->args.reset();
        if (!i->users.n)
          i->users.reset();
        continue;
      }
      if ((liveP[i->id] & ~1u) != mark && i->op != Op::DbgValue) {
        for (Inst* u : i->users)
          if (u->op == Op::DbgValue) {
            for (Inst* a : u->args)
              if (a != i && !a->dead && (liveP[a->id] & ~1u) == mark)
                detachUser(a, u);
            u->args.reset();
          }
        i->users.reset();
        for (Inst* a : i->args)
          if (!a->dead && (liveP[a->id] & ~1u) == mark)
            detachUser(a, i);
        i->args.reset();
        i->dead = true;
        continue;
      }
      if (i->id != id)
        needRenumber = true;
      id++;
      ip[k++] = i;
    }
    b->insts.n = k;
  }
  for (Inst* a : dirtyUsers) {
    u32 w = 0;
    for (u32 k = 0; k < a->users.n; k++) {
      Inst* u = a->users[k];
      if (!u->dead && !(u->op == Op::DbgValue && !u->args.n))
        a->users[w++] = u;
    }
    a->users.n = w;
  }
  trimVec(dirtyUsers, 65536);
  bool renumbered = false;
  if (f->nextId > id + (id >> 2) + 64) {
    if (needRenumber) {
      u32 nid = 0;
      for (Block* b : f->blocks) {
        Inst** ip = b->insts.p;
        u32 ni = b->insts.n;
        for (u32 idx = 0; idx < ni; idx++) {
          Inst* i = ip[idx];
          if (i->id != nid) {
            i->id = nid;
            renumbered = true;
          }
          nid++;
        }
      }
    }
    if (f->nextId != id) {
      f->nextId = id;
      renumbered = true;
    }
  }
  if (renumbered)
    irEpoch++;
  f->cleanEpoch = irEpoch;
  f->cleanCfgEpoch = f->cfgEpoch;
  f->cleanBlocks = f->blocks.n;
  f->cleanNext = f->nextId;
  f->cleanCyclic = true;
  trimVec(wl, 65536);
  if (live.cap > 65536) {
    live.reset();
    liveMark = 0;
  }
  trimVec(slotInsts, 65536);
  trimVec(slotEnds, 65536);
}

void irPrint(IRModule& m, FILE* out, const Vec<u8>* only) {
  for (IRFunc* f : m.funcs) {
    if (only && !(*only)[f->index])
      continue;
    static const char* tyNames[] = {"void", "w", "i64", "i32", "f16", "f32", "f64", "f128"};
    fprintf(out, "fn %s(%u)%s%s {\n", S(f->name), f->nparams, f->retVal ? " -> " : "", f->retVal ? tyNames[f->retTy] : "");
    for (u32 s = 0; s < f->slots.n; s++)
      fprintf(out, "  slot%u: %u bytes, align %u\n", s, f->slots[s].size, f->slots[s].align);
    for (Block* b : f->blocks) {
      fprintf(out, "b%u:", b->id);
      if (b->preds.n) {
        fprintf(out, "  ; preds");
        for (Block* p : b->preds)
          fprintf(out, " b%u", p->id);
      }
      fputc('\n', out);
      for (Inst* i : b->insts) {
        fprintf(out, "  ");
        static const char* vecNames[] = {"v8", "v16", "v32", "v64", "vf32", "vf64", "vf16"};
        if (isVecTy(i->ty))
          fprintf(out, "%%%u:%s = ", i->id, vecNames[i->ty - IT_V8]);
        else if (isFloatTy(i->ty))
          fprintf(out, "%%%u:f%u = ", i->id, floatBits(i->ty));
        else if (isWideTy(i->ty))
          fprintf(out, "%%%u:i%u = ", i->id, i->ty == IT_I64 ? 64 : 32);
        else if (i->ty != IT_VOID)
          fprintf(out, "%%%u = ", i->id);
        fprintf(out, "%s", opName(i->op));
        switch (i->op) {
        case Op::Const:
          if (i->ty == IT_F64) {
            double d;
            memcpy(&d, &i->imm, 8);
            fprintf(out, " %.17g", d);
          } else if (i->ty == IT_F32) {
            float fl;
            u32 u = (u32)i->imm;
            memcpy(&fl, &u, 4);
            fprintf(out, " %.9g", fl);
          } else if (i->ty == IT_F16)
            fprintf(out, " %.5g", decodeFloat(IT_F16, i->imm));
          else
            fprintf(out, " %lld", (long long)i->imm);
          break;
        case Op::FToI:
          if (i->imm)
            fprintf(out, i->imm == 1 ? ".lo" : ".hi");
          fprintf(out, ".%c", i->sign ? 's' : 'u');
          break;
        case Op::IToF:
        case Op::Ext64: fprintf(out, ".%c", i->sign ? 's' : 'u'); break;
        case Op::VLoad:
          if (i->aux == 1 || i->aux == 3)
            fprintf(out, i->aux == 1 ? ".ff" : ".block");
          if (i->imm)
            fprintf(out, i->aux == 4 ? ".blocks%lld" : ".seg%lld", (long long)i->imm);
          break;
        case Op::VStore:
          if (i->sign)
            fprintf(out, ".u");
          if (i->imm)
            fprintf(out, i->aux == 4 ? ".blocks%lld.%u" : ".seg%lld", (long long)i->imm, i->size);
          break;
        case Op::VExtract: fprintf(out, "%u.%lld", i->size * 8, (long long)i->imm); break;
        case Op::VUnpack:
        case Op::VField: fprintf(out, "%lld.%c", (long long)i->imm, i->sign ? 's' : 'u'); break;
        case Op::VNarrow:
          if (i->aux)
            fprintf(out, ".s");
          break;
        case Op::VDotB:
          fprintf(out, ".%lld%s", (long long)i->imm, i->aux ? ".b" : "");
          break;
        case Op::FMA:
          if (i->aux)
            fprintf(out, ".madd");
          break;
        case Op::Arg:
          fprintf(out, " %lld", (long long)i->imm);
          if (i->aux)
            fprintf(out, ".w%u", i->aux - 1);
          break;
        case Op::Slot:
        case Op::SlotEnd: fprintf(out, " slot%lld", (long long)i->imm); break;
        case Op::Global: fprintf(out, " %s", S(m.globals[i->imm].name)); break;
        case Op::SExt:
        case Op::ZExt:
        case Op::RotL:
        case Op::RotR:
        case Op::Bswap:
        case Op::Clz:
        case Op::Ctz:
        case Op::Popcnt:
        case Op::BitRev:
        case Op::Clmul:
        case Op::ClmulH:
        case Op::UAddSat:
        case Op::VLen:
        case Op::VLoaded:
        case Op::VLanes:
        case Op::VRed:
        case Op::FRound:
        case Op::Prefetch: fprintf(out, "%lld", (long long)i->imm); break;
        case Op::Eq:
        case Op::Ne:
        case Op::LtS:
        case Op::LeS:
        case Op::LtU:
        case Op::LeU:
          if (i->imm)
            fprintf(out, "%lld", (long long)i->imm);
          break;
        case Op::Load: fprintf(out, "%c%u%s", i->sign ? 's' : 'u', i->size * 8, i->vol ? " volatile" : ""); break;
        case Op::Store: fprintf(out, "%u%s", i->size * 8, i->vol ? " volatile" : ""); break;
        case Op::Crc32: fprintf(out, "%s%u", i->aux ? "c" : "", i->size * 8); break;
        case Op::Call:
        case Op::Func: fprintf(out, " %s", S(m.funcs[i->imm]->name)); break;
        case Op::Asm:
          fprintf(out, " #%lld%s", (long long)i->imm, i->vol ? " volatile" : "");
          for (Inst* a : i->args)
            fprintf(out, " %%%u", a->id);
          break;
        default: break;
        }
        for (u32 k = 0; k < i->args.n; k++)
          fprintf(out, "%s%%%u", k ? ", " : " ", i->args[k]->id);
        if (i->op == Op::Br)
          fprintf(out, " b%u", i->tgt[0]->id);
        if (i->op == Op::CondBr)
          fprintf(out, ", b%u, b%u", i->tgt[0]->id, i->tgt[1]->id);
        // the estimated probability of tgt[0] in permille
        if ((i->op == Op::CondBr || i->op == Op::CountBr) && i->aux)
          fprintf(out, " p%u", i->aux - 1);
        if (i->op == Op::CountBr)
          fprintf(out, " b%u, b%u", i->tgt[0]->id, i->tgt[1]->id);
        if (i->op == Op::Switch || i->op == Op::JumpTable)
          for (u32 k = 0; k < i->bb->succs.n; k++)
            fprintf(out, "%sb%u", k ? ", " : " -> ", i->bb->succs[k]->id);
        fputc('\n', out);
      }
    }
    fprintf(out, "}\n\n");
  }
}

static u32 postorder(Block* entry, u32 mark, u32 maxBlocks, Vec<Block*>& out) {
  // explicit stack, deep CFGs must not overflow the native stack
  struct Frame {
    Block* b;
    u32 next;
  };
  static Vec<Frame> st;
  st.reserve(maxBlocks);
  out.reserve(maxBlocks);
  Frame* stP = st.p;
  u32 stN = 0;
  Block** outP = out.p;
  u32 outN = 0;
  entry->visit = mark;
  Block* cur = entry;
  u32 idx = 0;
  for (;;) {
    u32 ns = cur->succs.n;
    Block** ss = cur->succs.p;
    bool pushed = false;
    while (idx < ns) {
      Block* s = ss[idx++];
      if (s->visit != mark) {
        s->visit = mark;
        if (s->succs.n) {
          stP[stN++] = Frame{cur, idx};
          cur = s;
          idx = 0;
          pushed = true;
          break;
        }
        outP[outN++] = s;
      }
    }
    if (pushed)
      continue;
    outP[outN++] = cur;
    if (!stN)
      break;
    Frame top = stP[--stN];
    cur = top.b;
    idx = top.next;
  }
  trimVec(st);
  return outN;
}

const Vec<Block*>& irRPO(IRFunc* f) {
  if (f->rpoEpoch == f->cfgEpoch && f->rpoBlocks == f->blocks.n && f->rpo.n)
    return f->rpo;
  static u32 rpoMark = 0;
  if (++rpoMark == 0) {
    rpoMark = 1;
    for (Block* b : f->blocks)
      b->visit = 0;
  }
  static Vec<Block*> po;
  u32 n = postorder(f->blocks[0], rpoMark, f->blocks.n, po);
  f->rpo.resize(n);
  Block** dst = f->rpo.p;
  Block** src = po.p;
  for (u32 k = 0; k < n; k++)
    dst[k] = src[n - 1 - k];
  trimVec(po);
  f->rpoEpoch = f->cfgEpoch;
  f->rpoBlocks = f->blocks.n;
  return f->rpo;
}

void reversePostorder(IRFunc* f, Vec<Block*>& rpo) {
  const Vec<Block*>& cached = irRPO(f);
  rpo.resize(cached.n);
  if (cached.n)
    memcpy(rpo.p, cached.p, (size_t)cached.n * sizeof(Block*));
}

// Georgiadis, Tarjan, Werneck: "Finding Dominators in Practice" (ACM JEA, 2006)
// Semi-NCA with a packed 16-byte node table and fused RPO DFS when stale.
void ensureDominators(IRFunc* f) {
  u32 nb = f->blocks.n;
  bool rpoFresh = f->rpoEpoch == f->cfgEpoch && f->rpoBlocks == nb && f->rpo.n;
  bool domFresh = f->domEpoch == f->cfgEpoch && f->domBlocks == nb && f->domOrder.n == nb && f->domIdom.n == nb;
  if (domFresh && rpoFresh)
    return;
  if (nb <= 1) {
    f->rpo.resize(nb);
    f->domOrder.resize(nb);
    f->domIdom.resize(nb);
    if (nb) {
      Block* b0 = f->blocks[0];
      b0->id = 0;
      f->rpo[0] = b0;
      f->domOrder[0] = 0;
      f->domIdom[0] = 0;
      f->domTree = b0->succs.n == 0;
    } else {
      f->domTree = true;
    }
    f->rpoEpoch = f->cfgEpoch;
    f->rpoBlocks = nb;
    f->domEpoch = f->cfgEpoch;
    f->domBlocks = nb;
    return;
  }
  Block** bp = f->blocks.p;
  for (u32 k = 0; k < nb; k++)
    bp[k]->id = k;
  if (!domFresh) {
    f->domOrder.resize(nb);
    f->domIdom.resize(nb);
    memset(f->domOrder.p, -1, (size_t)nb * sizeof(i32));
    memset(f->domIdom.p, -1, (size_t)nb * sizeof(i32));
    i32* orderP = f->domOrder.p;
    i32* idomP = f->domIdom.p;
    struct SemiNode {
      u32 semi, anc, label, parent;
    };
    struct DfsFrame {
      Block* b;
      u32 next, dfn;
    };
    static Vec<u32> dfnum, vertex, path;
    static Vec<SemiNode> sn;
    static Vec<DfsFrame> stack;
    static Vec<Block*> po;
    dfnum.resize(nb);
    memset(dfnum.p, 0, (size_t)nb * sizeof(u32));
    u32 cap = nb + 1;
    vertex.resize(cap);
    sn.resize(cap);
    stack.reserve(nb);
    u32 *dfnumP = dfnum.p, *vertexP = vertex.p;
    SemiNode* snP = sn.p;
    DfsFrame* stP = stack.p;
    u32 stN = 0;
    snP[0] = SemiNode{0, 0, 0, 0};
    u32 N = 1;
    dfnumP[0] = 1;
    vertexP[1] = 0;
    snP[1] = SemiNode{1, 0, 1, 0};
    Block** poP = nullptr;
    u32 poN = 0;
    if (!rpoFresh) {
      po.reserve(nb);
      poP = po.p;
    }
    bool hasJoin = false;
    Block* cur = bp[0];
    u32 idx = 0, curD = 1;
    for (;;) {
      u32 ns = cur->succs.n;
      Block** ss = cur->succs.p;
      bool pushed = false;
      while (idx < ns) {
        Block* s = ss[idx++];
        u32 sid = s->id;
        if (!dfnumP[sid]) {
          u32 d = ++N;
          dfnumP[sid] = d;
          vertexP[d] = sid;
          snP[d] = SemiNode{d, 0, d, curD};
          if (s->succs.n) {
            stP[stN++] = DfsFrame{cur, idx, curD};
            cur = s;
            idx = 0;
            curD = d;
            pushed = true;
            break;
          }
          if (poP)
            poP[poN++] = s;
        } else {
          hasJoin = true;
        }
      }
      if (pushed)
        continue;
      if (poP)
        poP[poN++] = cur;
      if (!stN)
        break;
      DfsFrame top = stP[--stN];
      cur = top.b;
      idx = top.next;
      curD = top.dfn;
    }
    if (!rpoFresh) {
      f->rpo.resize(poN);
      Block** dst = f->rpo.p;
      for (u32 k = 0; k < poN; k++)
        dst[k] = poP[poN - 1 - k];
      f->rpoEpoch = f->cfgEpoch;
      f->rpoBlocks = nb;
      rpoFresh = true;
    }
    Block** rpoP = f->rpo.p;
    u32 rpoN = f->rpo.n;
    for (u32 k = 0; k < rpoN; k++)
      orderP[rpoP[k]->id] = (i32)k;
    idomP[0] = 0;
    f->domTree = !hasJoin;
    if (N > 1) {
      if (!hasJoin) {
        for (u32 w = 2; w <= N; w++)
          idomP[vertexP[w]] = (i32)vertexP[snP[w].parent];
      } else {
        path.reserve(N);
        u32* pathP = path.p;
        auto compress = [&](u32 v) {
          if (!snP[snP[v].anc].anc)
            return;
          u32 pn = 0;
          for (u32 u = v; snP[snP[u].anc].anc; u = snP[u].anc)
            pathP[pn++] = u;
          while (pn) {
            u32 u = pathP[--pn], p = snP[u].anc;
            if (snP[p].label < snP[u].label)
              snP[u].label = snP[p].label;
            snP[u].anc = snP[p].anc;
          }
        };
        for (u32 w = N; w >= 2; w--) {
          Block* bw = bp[vertexP[w]];
          u32 np = bw->preds.n;
          Block** pp = bw->preds.p;
          u32 sw = w;
          for (u32 pi = 0; pi < np; pi++) {
            u32 v = dfnumP[pp[pi]->id];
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
          snP[w].semi = sw;
          snP[w].label = sw;
          snP[w].anc = snP[w].parent;
        }
        for (u32 w = 2; w <= N; w++) {
          u32 d = snP[w].parent, sw = snP[w].semi;
          while (d > sw)
            d = snP[d].parent;
          snP[w].parent = d;
          idomP[vertexP[w]] = (i32)vertexP[d];
        }
      }
    }
    trimVec(dfnum);
    trimVec(vertex);
    trimVec(path);
    trimVec(sn);
    trimVec(stack);
    trimVec(po);
    f->domEpoch = f->cfgEpoch;
    f->domBlocks = nb;
  }
  if (!rpoFresh)
    irRPO(f);
}

void dominatorTree(IRFunc* f, Vec<Block*>& rpo, Vec<i32>& order, Vec<i32>& idom) {
  ensureDominators(f);
  u32 nb = f->blocks.n;
  u32 rpoN = f->rpo.n;
  rpo.resize(rpoN);
  if (rpoN)
    memcpy(rpo.p, f->rpo.p, (size_t)rpoN * sizeof(Block*));
  order.resize(nb);
  idom.resize(nb);
  if (nb) {
    memcpy(order.p, f->domOrder.p, (size_t)nb * sizeof(i32));
    memcpy(idom.p, f->domIdom.p, (size_t)nb * sizeof(i32));
  }
}

void irLoopBody(IRFunc* f, Block* header, Block* latch, Vec<u8>& in, Vec<Block*>* body, const Vec<Block*>* rpo) {
  in.assign(f->blocks.n, 0);
  in[header->id] = in[latch->id] = 1;
  Vec<Block*> work;
  if (latch != header)
    work.push(latch);
  while (work.n) {
    Block* b = work.back();
    work.pop();
    for (Block* p : b->preds)
      if (!in[p->id]) {
        in[p->id] = 1;
        work.push(p);
      }
  }
  if (body) {
    body->clear();
    if (rpo) {
      for (Block* b : *rpo)
        if (in[b->id])
          body->push(b);
    } else {
      for (Block* b : f->blocks)
        if (in[b->id])
          body->push(b);
    }
  }
}

bool irMatchLoopHeader(Block* H, const Vec<i32>& domOrder, const Vec<i32>& domIdom, Block*& P, u32& pk, Vec<Block*>& latches) {
  if (H->preds.n < 2)
    return false;
  P = nullptr;
  latches.clear();
  for (u32 k = 0; k < H->preds.n; k++) {
    Block* p = H->preds[k];
    if (p->id < domOrder.n && domOrder[p->id] >= 0 && irDominates(domIdom, H, p)) {
      latches.push(p);
    } else {
      if (P)
        return false;
      P = p;
      pk = k;
    }
  }
  return P && latches.n;
}

bool irMatchSingleLatch(Block* H, const Vec<i32>& domOrder, const Vec<i32>& domIdom, CountedLoop& cl, bool singlePreheader) {
  cl = CountedLoop{};
  cl.H = H;
  if (H->preds.n < 2)
    return false;
  u32 entries = 0;
  for (u32 k = 0; k < H->preds.n; k++) {
    Block* p = H->preds[k];
    if (p->id < domOrder.n && domOrder[p->id] >= 0 && irDominates(domIdom, H, p)) {
      if (cl.L)
        return false;
      cl.L = p;
      cl.lk = k;
    } else {
      if (singlePreheader && cl.P)
        return false;
      cl.P = p;
      cl.pk = k;
      entries++;
    }
  }
  if (!cl.L || !entries)
    return false;
  if (entries > 1)
    cl.P = nullptr;
  return true;
}

bool irMatchLatchCounter(CountedLoop& cl, bool allowDown) {
  Inst* t = cl.L ? cl.L->term() : nullptr;
  if (!t || t->op != Op::CondBr || t->tgt[0] == t->tgt[1] || (t->tgt[0] != cl.H && t->tgt[1] != cl.H))
    return false;
  cl.cont = t->tgt[0] == cl.H;
  cl.X = t->tgt[cl.cont ? 1 : 0];
  cl.cmp = t->args[0];
  if (cl.cmp->imm || cl.cmp->args.n != 2)
    return false;
  if (cl.cont && (cl.cmp->op == Op::LtS || cl.cmp->op == Op::LtU)) {
    cl.inc = cl.cmp->args[0];
    cl.bound = cl.cmp->args[1];
    cl.lt = cl.cmp->op;
  } else if (!cl.cont && (cl.cmp->op == Op::LeS || cl.cmp->op == Op::LeU)) {
    cl.inc = cl.cmp->args[1];
    cl.bound = cl.cmp->args[0];
    cl.lt = cl.cmp->op == Op::LeS ? Op::LtS : Op::LtU;
  } else
    return false;
  cl.down = nullptr;
  if (allowDown && cl.inc->op == Op::Const && !cl.inc->imm) {
    cl.down = cl.bound;
    cl.bound = cl.inc;
    cl.inc = cl.down->op == (cl.lt == Op::LtS ? Op::SExt : Op::ZExt) ? cl.down->args[0] : cl.down;
  }
  if (cl.bound->ty != IT_W || cl.inc->op != Op::Add || cl.inc->ty != IT_W || cl.inc->args[1]->op != Op::Const)
    return false;
  cl.iv = cl.inc->args[0];
  cl.step = cl.inc->args[1]->imm;
  if (cl.iv->op != Op::Phi || cl.iv->bb != cl.H || cl.iv->args[cl.lk] != cl.inc)
    return false;
  cl.init = cl.P ? cl.iv->args[cl.pk] : nullptr;
  return true;
}

bool irMatchHeaderTest(Block* H, CountedLoop& cl, bool allowNarrowCmp) {
  cl = CountedLoop{};
  cl.H = H;
  Inst* t = H->term();
  if (!t || t->op != Op::CondBr || H->preds.n < 2)
    return false;
  cl.cmp = t->args[0];
  if (cl.cmp->bb != H || (!allowNarrowCmp && cl.cmp->imm != 0) || (cl.cmp->op != Op::LtS && cl.cmp->op != Op::LtU))
    return false;
  cl.X = t->tgt[1];
  cl.lt = cl.cmp->op;
  cl.iv = cl.cmp->args[0];
  cl.bound = cl.cmp->args[1];
  return !cl.iv->dead && cl.iv->bb == H && cl.iv->op == Op::Phi && cl.iv->ty == IT_W;
}

bool irFindLatchEdge(CountedLoop& cl) {
  if (!cl.H || !cl.L)
    return false;
  u32 latches = 0;
  for (u32 k = 0; k < cl.H->preds.n; k++)
    if (cl.H->preds[k] == cl.L) {
      cl.lk = k;
      latches++;
    }
  if (latches != 1)
    return false;
  if (cl.H->preds.n == 2) {
    cl.pk = 1 - cl.lk;
    cl.P = cl.H->preds[cl.pk];
    cl.init = cl.iv ? cl.iv->args[cl.pk] : nullptr;
  } else {
    cl.P = nullptr;
    cl.init = nullptr;
  }
  cl.inc = cl.iv ? cl.iv->args[cl.lk] : nullptr;
  return true;
}

void moveEdge(IRFunc* f, Block* p, Block* from, Block* to) {
  irEpoch++;
  f->cfgEpoch++;
  for (u32 k = 0; k < from->preds.n; k++) {
    if (from->preds[k] != p)
      continue;
    from->preds.erase(k);
    for (Inst* i : from->insts) {
      if (i->op != Op::Phi || i->dead)
        continue;
      removeUser(i->args[k], i);
      i->args.erase(k);
    }
    break;
  }
  for (Block*& s : p->succs)
    if (s == from) {
      s = to;
      break;
    }
  if (Inst* t = p->term())
    if (hasTgt(t->op))
      for (u32 q = 0; q < countof(t->tgt); q++)
        if (t->tgt[q] == from) {
          t->tgt[q] = to;
          break;
        }
  to->preds.push(p);
}

Block* decided(Inst* t, i64 v) {
  if (t->op == Op::CondBr)
    return t->tgt[v ? 0 : 1];
  if (t->op == Op::Switch) {
    for (u32 k = 1; k < t->args.n; k++)
      if (t->args[k]->imm == v)
        return t->bb->succs[k];
    return t->bb->succs[0];
  }
  if (t->op == Op::JumpTable)
    return v >= 0 && (u64)v < t->bb->succs.n ? t->bb->succs[(u32)v] : nullptr;
  return t->tgt[0];
}

void removeEdge(IRFunc* f, Block* from, Block* to) {
  irEpoch++;
  f->cfgEpoch++;
  for (u32 k = 0; k < to->preds.n; k++) {
    if (to->preds[k] != from)
      continue;
    to->preds.erase(k);
    for (Inst* i : to->insts) {
      if (i->op != Op::Phi || i->dead)
        continue;
      removeUser(i->args[k], i);
      i->args.erase(k);
    }
    break;
  }
  for (u32 k = 0; k < from->succs.n; k++)
    if (from->succs[k] == to) {
      from->succs.erase(k);
      break;
    }
}

// the integer registers a loop takes (MaxLive, as GCC's ivopts weighs
// register pressure): the invariants it reads, and the most values of the
// loop live at once in one block (a value of another block from the
// block's start, one used in another block to its end)
static bool intVal(Inst* i) { return i->ty != IT_VOID && !isFloatTy(i->ty) && !isVecTy(i->ty) && i->op != Op::Const; }
i32 loopValues(IRFunc* f, const Vec<u8>& in, bool indexed, bool liveThrough) {
  static Vec<u8> seen;
  static Vec<i32> from, to, delta;
  static Vec<Inst*> vals;
  seen.assign(f->nextId, 0);
  from.resize(f->nextId);
  to.resize(f->nextId);
  auto foldedAddr = [&](Inst* x, Block* b) {
    if (!indexed || x->op != Op::Add || x->bb != b || x->ty != IT_W)
      return false;
    bool any = false;
    for (Inst* u : x->users) {
      if (u->dead || u->op == Op::DbgValue)
        continue;
      if (u->bb != b || u->args[0] != x || (u->op != Op::Load && (u->op != Op::Store || u->args[1] == x)))
        return false;
      any = true;
    }
    return any;
  };
  i32 inv = 0, most = 0;
  for (Block* b : f->blocks) {
    if (!in[b->id])
      continue;
    vals.clear();
    i32 n = (i32)b->insts.n;
    auto touch = [&](Inst* v, i32 s, i32 e) {
      if (seen[v->id] != 2) {
        seen[v->id] = 2;
        from[v->id] = s;
        to[v->id] = e;
        vals.push(v);
      }
      from[v->id] = s < from[v->id] ? s : from[v->id];
      to[v->id] = e > to[v->id] ? e : to[v->id];
    };
    auto use = [&](Inst* a, i32 k) {
      if (!intVal(a))
        return;
      if (!in[a->bb->id])
        inv += !seen[a->id] ? (seen[a->id] = 1) : 0;
      else
        touch(a, a->bb == b ? k : 0, k);
    };
    for (i32 k = 0; k < n; k++) {
      Inst* i = b->insts[(u32)k];
      if (i->dead || i->op == Op::DbgValue || foldedAddr(i, b))
        continue;
      if (i->op != Op::Phi)
        for (Inst* a : i->args) {
          if (foldedAddr(a, b))
            for (Inst* s : a->args)
              use(s, k);
          else
            use(a, k);
        }
      if (!intVal(i))
        continue;
      bool out = false;
      for (Inst* u : i->users)
        out |= !u->dead && u->op != Op::DbgValue && (u->bb != b || u->op == Op::Phi);
      touch(i, k, out ? n : k);
    }
    delta.assign((u32)n + 2, 0);
    for (Inst* v : vals) {
      seen[v->id] = 0;
      delta[(u32)from[v->id]]++;
      delta[(u32)(to[v->id] > from[v->id] ? to[v->id] : to[v->id] + 1)]--;
    }
    i32 live = 0;
    for (i32 k = 0; k <= n; k++) {
      live += delta[(u32)k];
      most = live > most ? live : most;
    }
  }
  // values defined outside in that are live through in (used after its exits
  // or in an enclosing outer loop)
  if (!liveThrough) {
    trimVec(seen);
    trimVec(from);
    trimVec(to);
    trimVec(delta);
    trimVec(vals);
    return inv + most;
  }
  Block* hdr = nullptr;
  for (Block* b : f->blocks)
    if (in[b->id])
      for (Block* p : b->preds)
        if (!in[p->id]) {
          hdr = b;
          break;
        }
  if (hdr) {
    static Vec<Block*> doms, q;
    doms.clear();
    q.clear();
    ensureDominators(f);
    const Vec<i32>& idom = f->domIdom;
    static Vec<u32> dom;
    dom.assign(f->blocks.n, 0);
    for (i32 x = (i32)hdr->id; idom[(u32)x] >= 0 && idom[(u32)x] != x; x = idom[(u32)x])
      doms.push(f->blocks[(u32)idom[(u32)x]]);
    for (u32 k = 0; k < doms.n; k++)
      dom[doms[doms.n - 1 - k]->id] = k + 1;
    static Vec<u8> reach, hdrHit;
    reach.assign(f->blocks.n, 0);
    hdrHit.assign(doms.n + 2, 0);
    auto visit = [&](Block* s) {
      if (in[s->id])
        return;
      if (dom[s->id])
        hdrHit[dom[s->id]] = 1;
      else if (!reach[s->id]) {
        reach[s->id] = 1;
        q.push(s);
      }
    };
    for (Block* b : f->blocks)
      if (in[b->id])
        for (Block* s : b->succs)
          visit(s);
    for (u32 qi = 0; qi < q.n; qi++)
      for (Block* s : q[qi]->succs)
        visit(s);
    auto liveAt = [&](u32 dd, Block* b) {
      if (reach[b->id])
        return true;
      for (u32 k = dd + 1; k <= dom[b->id]; k++)
        if (hdrHit[k])
          return true;
      return false;
    };
    for (Block* d : doms) {
      u32 dd = dom[d->id];
      for (Inst* a : d->insts) {
        if (a->dead || !intVal(a) || a->op == Op::Slot || a->op == Op::Global || a->op == Op::Func || seen[a->id])
          continue;
        bool lt = false;
        for (Inst* u : a->users) {
          if (u->dead || u->op == Op::DbgValue || in[u->bb->id])
            continue;
          if (u->op == Op::Phi) {
            for (u32 k = 0; k < u->args.n && !lt; k++)
              if (u->args[k] == a) {
                Block* p = u->bb->preds[k];
                lt = in[p->id] || liveAt(dd, p);
              }
          } else {
            lt = liveAt(dd, u->bb);
          }
          if (lt)
            break;
        }
        if (lt) {
          seen[a->id] = 1;
          inv++;
        }
      }
    }
    trimVec(doms);
    trimVec(q);
    trimVec(dom);
    trimVec(reach);
    trimVec(hdrHit);
  }
  trimVec(seen);
  trimVec(from);
  trimVec(to);
  trimVec(delta);
  trimVec(vals);
  return inv + most;
}

void irVerify(const IRModule& m, IRFunc* f, const char* stage) {
  auto isTerm = [](Op o) {
    return o == Op::Br || o == Op::CondBr || o == Op::Ret || o == Op::Switch || o == Op::JumpTable || o == Op::CountBr;
  };
  auto fail = [&](const char* msg, const Block* b = nullptr, const Inst* i = nullptr) {
    if (i)
      fatal("verify-ir (%s) in '%s' B%u v%u (%s): %s", stage, S(f->name), b ? b->id : 0, i->id, opName(i->op), msg);
    if (b)
      fatal("verify-ir (%s) in '%s' B%u: %s", stage, S(f->name), b->id, msg);
    fatal("verify-ir (%s) in '%s': %s", stage, S(f->name), msg);
  };
  if (!f->blocks.n)
    fail("function has no blocks");
  ensureDominators(f);
  const Vec<Block*>& rpo = f->rpo;
  const Vec<i32>&order = f->domOrder, &idom = f->domIdom;
  Vec<u32> pos;
  Vec<u8> inFunc;
  pos.assign(f->nextId, ~0u);
  inFunc.assign(f->nextId, 0);
  for (Block* b : rpo) {
    if (!b->insts.n || !isTerm(b->insts.back()->op))
      fail("block missing terminator", b);
    for (Block* s : b->succs) {
      u32 cs = 0, cp = 0;
      for (Block* x : b->succs)
        cs += x == s;
      for (Block* x : s->preds)
        cp += x == b;
      if (cs != cp)
        fail("CFG succ/pred mismatch", b);
    }
    bool sawNonPhi = false;
    for (u32 k = 0; k < b->insts.n; k++) {
      Inst* i = b->insts[k];
      if (i->dead)
        fail("dead instruction in block", b, i);
      if (i->bb != b)
        fail("Inst::bb mismatch", b, i);
      if (i->id >= f->nextId)
        fail("Inst::id out of range", b, i);
      if (inFunc[i->id])
        fail("duplicate Inst::id", b, i);
      inFunc[i->id] = 1;
      pos[i->id] = k;
      if (k + 1 < b->insts.n && isTerm(i->op))
        fail("terminator not at end of block", b, i);
      if (i->op == Op::Phi) {
        if (sawNonPhi)
          fail("phi after non-phi instruction", b, i);
        if (i->args.n != b->preds.n)
          fail("phi arg count does not match preds", b, i);
      } else
        sawNonPhi = true;
      if (i->ty > IT_VF16)
        fail("invalid IR type", b, i);
      if (i->op == Op::Const && isVecTy(i->ty))
        fail("vector-typed Const", b, i);
      if (i->op == Op::Switch) {
        if (!i->args.n || b->succs.n != i->args.n)
          fail("switch succ/arg count mismatch", b, i);
        for (u32 a = 1; a < i->args.n; a++)
          if (!i->args[a] || i->args[a]->op != Op::Const)
            fail("switch case operand is not Const", b, i);
      }
    }
  }
  for (Block* b : rpo)
    for (Inst* i : b->insts) {
      for (u32 k = 0; k < i->args.n; k++) {
        Inst* a = i->args[k];
        if (!a)
          fail("null operand", b, i);
        if (a->dead)
          fail("operand is dead", b, i);
        if (!a->bb)
          fail("operand has null bb", b, i);
        bool predReach = i->op != Op::Phi || (b->preds[k]->id < order.n && order[b->preds[k]->id] >= 0);
        if (predReach) {
          if (a->id >= f->nextId || !inFunc[a->id])
            fail("operand not defined in reachable block", b, i);
          if (a->ty == IT_VOID)
            fail("operand has IT_VOID type", b, i);
          if (i->op == Op::Phi) {
            if (!irDominates(idom, a->bb, b->preds[k]))
              fail("phi operand does not dominate predecessor", b, i);
          } else {
            if (!irDominates(idom, a->bb, b))
              fail("operand does not dominate use", b, i);
            if (a->bb == b && pos[a->id] >= pos[i->id])
              fail("operand defined at or after use in same block", b, i);
          }
        }
        u32 na = 0, nu = 0;
        for (Inst* x : i->args)
          na += x == a;
        for (Inst* u : a->users)
          nu += u == i;
        if (na != nu)
          fail("use-def mismatch between args and users", b, i);
      }
      for (Inst* u : i->users) {
        if (u->dead)
          fatal("verify-ir (%s) in '%s' B%u v%u (%s): dead user v%u (%s) still in users list", stage, S(f->name), b->id,
                i->id, opName(i->op), u->id, opName(u->op));
        if (u->bb && u->bb->id < order.n && order[u->bb->id] >= 0) {
          bool found = false;
          for (Inst* x : u->args)
            found |= x == i;
          if (!found)
            fail("user does not reference definition in args", b, i);
        }
      }
    }
  (void)m;
}

bool sameCallSig(const CallSig& a, const CallSig& b) {
  if (a.argStack != b.argStack || a.pop != b.pop || a.locs.n != b.locs.n || a.rets.n != b.rets.n ||
      a.retTy.n != b.retTy.n || a.locFirst.n != b.locFirst.n)
    return false;
  for (u32 k = 0; k < a.locs.n; k++)
    if (a.locs[k] != b.locs[k])
      return false;
  for (u32 k = 0; k < a.rets.n; k++)
    if (a.rets[k] != b.rets[k])
      return false;
  for (u32 k = 0; k < a.retTy.n; k++)
    if (a.retTy[k] != b.retTy[k])
      return false;
  for (u32 k = 0; k < a.locFirst.n; k++)
    if (a.locFirst[k] != b.locFirst[k])
      return false;
  return true;
}
