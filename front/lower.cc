// rivr - lowering of the core language AST to SSA IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// SSA is built directly (Braun et al., "Simple and Efficient Construction of
// Static Single Assignment Form"); address-taken variables and arrays live
// in stack slots.
#include "ast.h"
#include "ir.h"
#include "simplify.h"
#include "abi.h"

namespace {

struct Lower {
  IRModule& M;
  Module& mod;
  Func* fn = nullptr;
  IRFunc* f = nullptr;
  Block* cur = nullptr;
  Loc curLoc;  // statement being lowered, stamped on new instructions
  u32 nvars = 0;
  Vec<u8> varTy;  // IR type of each SSA variable
  Vec<u32> slotOf;
  // loop is the While (null for a switch, which continue passes), head where continue goes
  // defers, scoped: the deferred statements and scoped slots when the loop was entered
  struct LoopCtx {
    Block* head;
    Block* exit;
    Stmt* loop;
    u32 defers, scoped, tempDtors;
  };
  Vec<LoopCtx> loops;
  // deferred statements of the enclosing blocks, innermost last
  struct DeferEnt {
    Stmt* st = nullptr;
    Var* dropVar = nullptr;
    Func* dtor = nullptr;
  };
  Vec<DeferEnt> defers;
  Vec<u32> dropFlag;  // Var::id -> SSA var id + 1 for guarded dtor (0 = unguarded)
  // destructors of anonymous temporaries created in the current full expression
  struct TempDtor {
    Func* dtor;
    Inst* ptr;
    u32 flag = 0;  // SSA var id + 1 for guarded dtor (0 = unguarded)
  };
  Vec<TempDtor> tempDtors;
  Vec<Inst*> callBuf, phiWork;
  void emitDtor(const TempDtor& td) {
    if (cur->term())
      return;
    auto fire = [&]() {
      Inst* p = td.ptr;
      if (td.flag) {
        if (p->op == Op::Slot)
          p = slotAt((u32)p->imm);
        else if (p->op == Op::Global)
          p = vnEmit(Op::Global, nullptr, nullptr, IT_W, p->imm);
      }
      Inst* c = emit(Op::Call, p);
      c->imm = td.dtor->index;
      c->ty = IT_VOID;
      memSync();
      mem.clear();
    };
    if (!td.flag) {
      fire();
      return;
    }
    Inst* fl = readVar(td.flag - 1, cur);
    if (fl->op == Op::Const) {
      if (fl->imm)
        fire();
      return;
    }
    Block *run = newBlock(false), *skip = newBlock(false);
    condbr(fl, run, skip);
    seal(run);
    cur = run;
    fire();
    br(skip);
    seal(skip);
    cur = skip;
  }
  void emitTempDtors(u32 to) {
    for (u32 k = tempDtors.n; k-- > to;)
      emitDtor(tempDtors[k]);
  }
  void runTempDtors(u32 to) {
    while (tempDtors.n > to) {
      TempDtor td = tempDtors.back();
      tempDtors.pop();
      emitDtor(td);
    }
  }
  void runGuardedDtor(Var* v, Func* dtor, Stmt* st) {
    u32 df = v->id < dropFlag.n ? dropFlag[v->id] : 0;
    auto fire = [&]() {
      if (st)
        stmt(st);
      else
        emitDtor(TempDtor{dtor, slotAddr(v)});
    };
    if (!df) {
      fire();
      return;
    }
    Inst* fl = readVar(df - 1, cur);
    if (fl->op == Op::Const) {
      if (fl->imm)
        fire();
      return;
    }
    Block *run = newBlock(false), *skip = newBlock(false);
    condbr(fl, run, skip);
    seal(run);
    cur = run;
    fire();
    br(skip);
    seal(skip);
    cur = skip;
  }
  // the deferred statements above 'to', the last first (they stay pending
  // for the other ways out)
  void runDefers(u32 to) {
    for (u32 k = defers.n; k-- > to;) {
      DeferEnt de = defers[k];
      if (de.dropVar)
        runGuardedDtor(de.dropVar, de.dtor, de.st);
      else
        stmt(de.st);
    }
  }
  Vec<u32> strGlobal;  // Sym -> global index + 1

  Lower(IRModule& m, Module& a) : M(m), mod(a) {}

  Block* newBlock(bool sealed) {
    Block* b = f->A.make<Block>();
    b->id = f->blocks.n;
    b->sealed = sealed;
    f->blocks.push(b);
    return b;
  }
  void toEnd(Block* b) {
    u32 k = 0;
    while (f->blocks[k] != b)
      k++;
    f->blocks.erase(k);
    f->blocks.push(b);
  }
  // a new block placed right after block 'after', for a fall-through layout
  Block* newBlockAfter(Block* after) {
    Block* b = newBlock(false);
    f->blocks.pop();
    u32 k = 0;
    while (f->blocks[k] != after)
      k++;
    f->blocks.insert(k + 1, b);
    return b;
  }
  Inst* mk(Op op, Block* b) {
    Inst* i = f->A.make<Inst>();
    i->op = op;
    i->id = f->nextId++;
    i->bb = b;
    i->loc = curLoc;
    return i;
  }
  Inst* emit(Op op, Inst* a = nullptr, Inst* b = nullptr) {
    Inst* i = mk(op, cur);
    if (a)
      addArg(i, a);
    if (b)
      addArg(i, b);
    cur->insts.push(i);
    return i;
  }

  // --- value numbering while building: a pure instruction just emitted
  // is dropped again when the block already computes the same value ---
  struct VnEnt {
    u64 h;
    Inst* i;
    i32 next;
  };
  Vec<VnEnt> vnEnts;
  Vec<i32> vnHeads;
  void vnReset() {
    vnEnts.clear();
    vnHeads.resize(1024);
    vnHeads.fill(-1);
  }
  void vnGrow() {
    u32 n = vnHeads.n * 2;
    vnHeads.resize(n);
    vnHeads.fill(-1);
    for (u32 k = 0; k < vnEnts.n; k++) {
      u32 b = (u32)(vnEnts[k].h & (n - 1));
      vnEnts[k].next = vnHeads[b];
      vnHeads[b] = (i32)k;
    }
  }
  static bool vnSameArg(Inst* a, Inst* b) {
    return a == b || (isC(a) && isC(b) && a->ty == b->ty && a->imm == b->imm);
  }
  static u64 vnArgKey(Inst* a) {
    return isC(a) ? ((u64)a->imm * 0x9E3779B97F4A7C15ull) ^ a->ty : (u64)(uintptr_t)a * 0xC2B2AE3D27D4EB4Full;
  }
  Inst* vnEmit(Op op, Inst* a = nullptr, Inst* b = nullptr, u8 ty = IT_W, i64 imm = 0, u8 size = 0, bool sign = false, u32 aux = 0) {
    u32 nargs = (a ? 1u : 0u) + (b ? 1u : 0u);
    bool useAux = op == Op::Crc32 || op == Op::FMA;
    u64 h = (u64)op * 1000003u ^ (u64)ty * 7919u ^ (u64)imm * 31u ^ (u64)size << 8 ^ (u64)sign ^
            (useAux ? (u64)aux * 131u : 0);
    if (nargs) {
      u64 a0 = vnArgKey(a), a1 = b ? vnArgKey(b) : 0;
      if (commutative(op) && a1 < a0)
        std::swap(a0, a1);
      h = h ^ a0 ^ (a1 * 31);
    }
    h ^= (u64)(uintptr_t)cur * 0x9E3779B97F4A7C15ull;
    u32 mask = vnHeads.n - 1;
    for (i32 e = vnHeads[h & mask]; e >= 0; e = vnEnts[e].next) {
      Inst* x = vnEnts[e].i;
      if (vnEnts[e].h != h || x->bb != cur || x->op != op || x->ty != ty || x->imm != imm || x->size != size ||
          x->sign != sign || (useAux && x->aux != aux) || x->args.n != nargs)
        continue;
      bool eq = !nargs || (nargs == 1 ? vnSameArg(x->args[0], a)
                                      : ((vnSameArg(x->args[0], a) && vnSameArg(x->args[1], b)) ||
                                         (commutative(op) && vnSameArg(x->args[0], b) && vnSameArg(x->args[1], a))));
      if (eq)
        return x;
    }
    Inst* i = emit(op, a, b);
    i->ty = ty;
    i->imm = imm;
    i->size = size;
    i->sign = sign;
    i->aux = aux;
    vnEnts.push(VnEnt{h, i, vnHeads[h & mask]});
    vnHeads[h & mask] = (i32)vnEnts.n - 1;
    if (vnEnts.n > 2 * vnHeads.n)
      vnGrow();
    return i;
  }

  // --- stack slot memory within a block: store to load forwarding, loads
  // reused, stores overwritten before any read dropped. Calls and accesses
  // through other pointers forget or read everything. ---
  struct MemEnt {
    u32 slot;
    i64 off;
    u32 size;
    Inst* val;
    Inst* store;
  };
  Vec<MemEnt> mem;
  Block* memBlock = nullptr;
  void memSync() {
    if (memBlock != cur) {
      mem.clear();
      memBlock = cur;
    }
  }
  static bool slotLoc(Inst* a, u32& slot, i64& off) {
    off = 0;
    if (a->op == Op::Add && a->args[1]->op == Op::Const && a->args[0]->op == Op::Slot) {
      off = a->args[1]->imm;
      a = a->args[0];
    }
    if (a->op != Op::Slot)
      return false;
    slot = (u32)a->imm;
    return true;
  }
  void memReadAll() {
    for (MemEnt& e : mem)
      e.store = nullptr;
  }
  static bool overlap(const MemEnt& e, u32 slot, i64 off, u32 size) {
    return e.slot == slot && e.off < off + (i64)size && off < e.off + (i64)e.size;
  }
  // word constants are kept sign extended from the word size
  i64 canon(i64 v) { return canonW(v, M.wordBits); }
  Inst* cnst(i64 v) { return vnEmit(Op::Const, nullptr, nullptr, IT_W, canon(v)); }
  Inst* icnst(i64 v, u8 ty) {
    if (!isWideTy(ty))
      return cnst(v);
    return vnEmit(Op::Const, nullptr, nullptr, ty, canonTy(v, ty, M.wordBits));
  }
  static bool isC(Inst* i) { return i->op == Op::Const; }

  Inst* bin(Op op, Inst* a, Inst* b) {
    Simplified s;
    if (simplifyBinary(op, a, b, M.wordBits, s))
      return s.value ? s.value : isCmp(op) ? cnst(s.k)
                                           : icnst(s.k, a->ty);
    Inst* x;
    i64 k;
    if (reassociate(op, a, b, M.wordBits, x, k))
      return bin(op, x, cnst(k));
    if (!isWideTy(a->ty)) {
      if (op == Op::Mul && isC(b) && b->imm > 1 && isPow2((u64)b->imm))
        return bin(Op::Shl, a, cnst(log2u((u64)b->imm)));
      // x - c is x + -c, so equal sums are numbered alike
      if (op == Op::Sub && isC(b))
        return bin(Op::Add, a, cnst((i64)(0 - (u64)b->imm)));
    }
    return vnEmit(op, a, b, isCmp(op) ? (u8)IT_W : a->ty);
  }
  Inst* un(Op op, Inst* a) {
    i64 r;
    if (isC(a) && foldUnary(op, a->ty, a->ty, a->imm, 0, false, M.wordBits, r))
      return icnst(r, a->ty);
    if (a->op == op)
      return op == Op::Abs ? a : a->args[0];  // abs(abs(x)), -(-x), ~~x
    return vnEmit(op, a, nullptr, a->ty);
  }

  // --- floating point ---
  u8 ity(Type* t) {
    if (t->isFloat())
      return t->bits == 16 ? IT_F16 : t->bits == 32 ? IT_F32
                                  : t->bits == 64   ? IT_F64
                                                    : IT_F128;
    if (t->isInt() && t->bits > M.wordBits)
      return t->bits > 32 ? IT_I64 : IT_I32;
    return t->kind == Type::Void ? IT_VOID : IT_W;
  }
  u32 newTemp(u8 ty) {
    varTy.push(ty);
    return nvars++;
  }
  Inst* fcnst(u64 bits, u8 ty) { return vnEmit(Op::Const, nullptr, nullptr, ty, (i64)bits); }
  // constants are folded at their own precision
  static double fval(Inst* c) { return decodeFloat(c->ty, c->imm); }
  bool mainVoid = false;
  Inst* fconst(double v, u8 ty) { return fcnst((u64)encodeFloat(ty, v), ty); }
  static bool foldable(Inst* c) { return isC(c) && (c->ty == IT_F16 || c->ty == IT_F32 || c->ty == IT_F64); }
  Inst* fbin(Op op, Inst* a, Inst* b) {
    u8 ty = a->ty;
    i64 r;
    if (foldable(a) && foldable(b) && foldBinary(op, ty, a->imm, b->imm, M.wordBits, r))
      return isFCmp(op) ? cnst(r) : fcnst((u64)r, ty);
    return vnEmit(op, a, b, isFCmp(op) ? (u8)IT_W : ty);
  }
  Inst* fneg(Inst* a) {
    if (foldable(a))
      return fcnst((u64)a->imm ^ 1ull << (floatBits(a->ty) - 1), a->ty);
    if (a->op == Op::FNeg)
      return a->args[0];
    return vnEmit(Op::FNeg, a, nullptr, a->ty);
  }
  Inst* farith(Tok op, Inst* a, Inst* b) {
    switch (op) {
    case T_PLUS: return fbin(Op::FAdd, a, b);
    case T_MINUS: return fbin(Op::FSub, a, b);
    case T_STAR: return fbin(Op::FMul, a, b);
    case T_SLASH: return fbin(Op::FDiv, a, b);
    default: fatal("internal: bad float operator");
    }
  }
  // x where c holds, else y, by a branch and a temporary
  Inst* branchSelect(Inst* c, Inst* x, Inst* y, u8 ty) {
    u32 tv = newTemp(ty);
    Block *th = newBlock(false), *el = newBlock(false), *join = newBlock(false);
    condbr(c, th, el);
    seal(th);
    seal(el);
    cur = th;
    writeVar(tv, cur, x);
    br(join);
    cur = el;
    writeVar(tv, cur, y);
    br(join);
    seal(join);
    cur = join;
    return readVar(tv, join);
  }
  Inst* select(Inst* c, Inst* x, Inst* y, u8 ty) {
    if (isC(c))
      return c->imm ? x : y;
    Inst* i = emit(Op::Select, c, x);
    addArg(i, y);
    i->ty = ty;
    return i;
  }
  // integer and float of one size: the Bitcast op, folded for constants
  Inst* bitcast(Expr* e) {
    Type *from = e->args[0]->ty->plain(), *to = e->ty->plain();
    Inst* a = rval(e->args[0]);
    if (from->isFloat() == to->isFloat())
      return to->isInt() && to->sign != from->sign ? norm(a, to) : a;
    u8 ty = ity(to);
    i64 r;
    Inst* v;
    if (isC(a) && foldUnary(Op::Bitcast, ty, a->ty, a->imm, 0, false, M.wordBits, r))
      v = to->isFloat() ? fcnst((u64)r, ty) : icnst(r, ty);
    else
      v = conv(Op::Bitcast, a, ty, false);
    return to->isInt() && to->sign ? norm(v, to) : v;
  }

  // sqrt, abs, min, max and fma: float operations, integers by selects
  Inst* builtin(Expr* e) {
    if (e->builtin == BI_BITCAST)
      return bitcast(e);
    if (e->builtin == BI_BUILD_ERROR) {
      Inst* x = emit(Op::BuildError, toWord(rval(e->args[0])));
      x->ty = IT_VOID;
      x->imm = e->args[1]->sym;
      return nullptr;
    }
    // the frame table: a global the compiler fills once the code is placed
    if (e->builtin == BI_EH_FRAME) {
      if (M.ehFrame < 0) {
        Global& g = M.globals.add();
        g.name = strtab.intern("__rv_eh_frame");
        g.sect = Global::RELRO;
        g.align = M.wordBits / 8;
        M.ehFrame = (i32)M.globals.n - 1;
      }
      return vnEmit(Op::Global, nullptr, nullptr, IT_W, M.ehFrame);
    }
    if (e->builtin == BI_STACK_POINTER || e->builtin == BI_PROGRAM_COUNTER)
      return emit(e->builtin == BI_STACK_POINTER ? Op::Sp : Op::Pc);
    // flushes the register stack or windows; the backing store (IA-64) or 0
    if (e->builtin == BI_REGISTER_STACK)
      return M.regStack ? emit(Op::Bsp) : cnst(0);
    if (e->builtin == BI_PREFETCH) {
      Inst* addr = rval(e->args[0]);
      Inst* rw = e->args.n > 1 ? rval(e->args[1]) : nullptr;
      Inst* p = emit(Op::Prefetch, addr);
      p->ty = IT_VOID;
      p->imm = rw && isC(rw) ? rw->imm : 0;
      return nullptr;
    }
    if (e->builtin == BI_CRC32 || e->builtin == BI_CRC32C) {
      Inst* crc = rval(e->args[0]);
      Inst* val = rval(e->args[1]);
      u32 bytes = (u32)e->args[1]->ty->plain()->size();
      bool castagnoli = e->builtin == BI_CRC32C;
      u8 rty = ity(e->ty->plain());
      if (isC(crc) && isC(val))
        return icnst((i64)foldCrc32((u32)crc->imm, (u64)val->imm, bytes, castagnoli), rty);
      return vnEmit(Op::Crc32, crc, val, rty, 0, (u8)bytes, false, castagnoli ? 1 : 0);
    }
    Type* t = e->ty->plain();
    u8 ty = ity(t);
    Inst* a = rval(e->args[0]);
    if (e->builtin == BI_FROUND) {
      Inst* m = rval(e->args[1]);
      Inst* i = emit(Op::FRound, a);
      i->ty = ty;
      i->imm = isC(m) ? m->imm : (i64)FR_TRUNC;
      return i;
    }
    Inst* b = e->args.n > 1 ? rval(e->args[1]) : nullptr;
    Inst* c = e->args.n > 2 ? rval(e->args[2]) : nullptr;
    if (t->isFloat()) {
      Op op = Op::FSqrt;
      switch ((Builtin)e->builtin) {
      case BI_ABS: op = Op::FAbs; break;
      case BI_MIN:
      case BI_MAX:
        if (!(M.features & FT_FMINMAX))
          return branchSelect(e->builtin == BI_MIN ? fbin(Op::FLt, a, b) : fbin(Op::FLt, b, a), a, b, ty);
        op = e->builtin == BI_MIN ? Op::FMin : Op::FMax;
        break;
      case BI_FMA: op = Op::FMA; break;
      default: break;
      }
      Inst* i = emit(op, a, b);
      if (c)
        addArg(i, c);
      i->ty = ty;
      return i;
    }
    bool s = t->sign;
    switch ((Builtin)e->builtin) {
    case BI_CLZ:
    case BI_CTZ:
    case BI_POPCOUNT: {
      Op op = e->builtin == BI_CLZ ? Op::Clz : e->builtin == BI_CTZ ? Op::Ctz
                                                                    : Op::Popcnt;
      i64 r;
      if (isC(a) && foldUnary(op, ty, ty, a->imm, t->bits, false, M.wordBits, r))
        return icnst(r, ty);
      return vnEmit(op, a, nullptr, ty, t->bits);
    }
    case BI_BSWAP:
    case BI_BITREV: {
      Op op = e->builtin == BI_BSWAP ? Op::Bswap : Op::BitRev;
      i64 r;
      if (isC(a) && foldUnary(op, ty, ty, a->imm, t->bits, false, M.wordBits, r))
        return norm(icnst(r, ty), t);
      return norm(vnEmit(op, a, nullptr, ty, t->bits), t);
    }
    case BI_UMULH:
    case BI_SMULH: {
      if (t->bits < M.wordBits) {
        Inst* p = bin(Op::Mul, a, b);
        return norm(bin(s ? Op::ShrA : Op::ShrL, p, icnst(t->bits, ty)), t);
      }
      Inst* hi = bin(Op::MulHU, a, b);
      if (s) {
        Inst* sh = icnst(t->bits - 1, ty);
        Inst* am = bin(Op::And, bin(Op::ShrA, a, sh), b);
        Inst* bm = bin(Op::And, bin(Op::ShrA, b, sh), a);
        hi = bin(Op::Sub, bin(Op::Sub, hi, am), bm);
      }
      return hi;
    }
    case BI_CLMUL:
    case BI_CLMULH: {
      Op op = e->builtin == BI_CLMUL ? Op::Clmul : Op::ClmulH;
      i64 r;
      if (isC(a) && isC(b) && foldBinary(op, ty, a->imm, b->imm, M.wordBits, r, t->bits))
        return icnst(r, ty);
      return vnEmit(op, a, b, ty, t->bits);
    }
    case BI_ABS:
      if (!s)
        return a;
      return ty == IT_W ? norm(un(Op::Abs, a), t)
                        : norm(select(bin(Op::LtS, a, icnst(0, ty)), un(Op::Neg, a), a, ty), t);
    case BI_MIN:
      return ty == IT_W ? bin(s ? Op::SMin : Op::UMin, a, b)
                        : select(bin(s ? Op::LtS : Op::LtU, a, b), a, b, ty);
    default:
      return ty == IT_W ? bin(s ? Op::SMax : Op::UMax, a, b)
                        : select(bin(s ? Op::LtS : Op::LtU, b, a), a, b, ty);
    }
  }

  // value conversions between integer and float, and between float widths
  Inst* conv(Op op, Inst* a, u8 ty, bool sign) { return vnEmit(op, a, nullptr, ty, 0, 0, sign); }
  // the target's system call function (Target::syscallFn), null for system calls
  Func* sysFn(Loc l) {
    if (!M.syscallFn)
      return nullptr;
    for (Func* g : mod.funcs) {
      if (S(g->name) != std::string_view(M.syscallFn))
        continue;
      bool ok = ity(g->ret) == IT_W;
      for (Param& p : g->params)
        ok &= ity(p.var->ty) == IT_W && p.var->ty->kind != Type::Struct;
      if (!ok)
        errorAt(g->loc, "'%s' must take and return words", M.syscallFn);
      return g;
    }
    errorAt(l, "system calls need the runtime function '%s' on this target", M.syscallFn);
    return nullptr;
  }
  // the low word of a wider integer
  Inst* toWord(Inst* v) { return !isWideTy(v->ty) ? v : isC(v) ? cnst(v->imm)
                                                               : conv(Op::Trunc64, v, IT_W, false); }

  // canonical register form of a narrow integer: sign or zero extended
  Inst* normBits(Inst* v, u32 bits, bool sign) {
    if (bits >= M.wordBits)
      return v;
    Op op = sign ? Op::SExt : Op::ZExt;
    if (isC(v))
      return cnst(extConst(v->imm, bits, sign));
    if (v->op == op && v->imm <= bits)
      return v;
    if (!sign && (v->op == Op::RotL || v->op == Op::RotR) && v->imm <= bits)
      return v;
    if (v->op == Op::Load && v->size * 8u <= bits && v->sign == sign)
      return v;
    return vnEmit(op, v, nullptr, IT_W, bits);
  }
  Inst* norm(Inst* v, Type* t) { return t->isInt() ? normBits(v, t->bits, t->sign) : v; }

  Inst* ext(Op op, Inst* v, u32 bits) { return vnEmit(op, v, nullptr, IT_W, bits); }
  bool rvU32(Type* t) { return M.abiExt == ABI_EXT_SEXT32 && t->isInt() && !t->sign && t->bits == 32 && M.wordBits == 64; }
  static bool half(Type* t) { return t->isFloat() && t->bits == 16; }
  // a narrow argument or result in the calling convention's form to rivr's
  // (f16 passes as its bits in a word)
  Inst* fromAbi(Inst* v, Type* t) {
    if (half(t))
      return conv(Op::Bitcast, v, IT_F16, false);
    if (rvU32(t))
      return ext(Op::ZExt, v, 32);
    if (M.abiExt != ABI_EXT_NONE)
      return v;
    if (t->kind == Type::Bool)
      return ext(Op::ZExt, v, 8);
    return norm(v, t);
  }
  Inst* toAbi(Inst* v, Type* t) {
    if (half(t))
      return conv(Op::Bitcast, v, IT_W, false);
    return rvU32(t) ? ext(Op::SExt, v, 32) : v;
  }

  void edge(Block* from, Block* to) {
    from->succs.push(to);
    to->preds.push(from);
  }
  void br(Block* t) {
    Inst* i = emit(Op::Br);
    i->ty = IT_VOID;
    i->tgt[0] = t;
    edge(cur, t);
  }
  void condbr(Inst* c, Block* t, Block* e) {
    if (isC(c)) {
      br(c->imm ? t : e);
      return;
    }
    Inst* i = emit(Op::CondBr, c);
    i->ty = IT_VOID;
    i->tgt[0] = t;
    i->tgt[1] = e;
    edge(cur, t);
    edge(cur, e);
  }

  // --- SSA construction ---
  static Inst* res(Inst* v) {
    while (v->fwd)
      v = v->fwd;
    return v;
  }
  static u32 phiEnd(Block* b) {
    u32 k = 0;
    while (k < b->insts.n && b->insts[k]->op == Op::Phi)
      k++;
    return k;
  }
  // --- debug info, only with -g ---
  u32 dbgType(Type* t) {
    if (t->dbgIndex)
      return t->dbgIndex - 1;
    if (t->vol) {
      u32 e = dbgType(t->plain());
      DbgType d;
      d.kind = DbgType::Volatile;
      d.elem = e;
      M.dbgTypes.push(std::move(d));
      t->dbgIndex = M.dbgTypes.n;
      return t->dbgIndex - 1;
    }
    if (t->ed) {
      DbgType d;
      d.kind = DbgType::Enum;
      d.name = t->ed->name;
      d.size = (u32)t->size();
      for (EnumItem& it : t->ed->items)
        d.members.push(DbgMember{it.name, 0, (u64)it.v});
      M.dbgTypes.push(std::move(d));
      t->dbgIndex = M.dbgTypes.n;
      return t->dbgIndex - 1;
    }
    // a function value: a pointer to its subroutine type
    if (t->kind == Type::Fn) {
      DbgType fd;
      fd.kind = DbgType::Function;
      if (t->elem->kind != Type::Void) {
        fd.elem = dbgType(t->elem);
        fd.count = 1;
      }
      for (Type* p : t->params)
        fd.members.push(DbgMember{0, dbgType(p), 0});
      M.dbgTypes.push(std::move(fd));
      DbgType d;
      d.kind = DbgType::Pointer;
      d.elem = M.dbgTypes.n - 1;
      d.size = (u32)t->size();
      M.dbgTypes.push(std::move(d));
      t->dbgIndex = M.dbgTypes.n;
      return t->dbgIndex - 1;
    }
    if (t->kind == Type::Struct) {
      // the index first: members may point back to the struct
      M.dbgTypes.add();
      t->dbgIndex = M.dbgTypes.n;
      Vec<DbgMember> ms;
      for (Field& fl : t->sd->fields)
        ms.push(DbgMember{fl.name, dbgType(fl.ty), fl.off});
      DbgType& d = M.dbgTypes[t->dbgIndex - 1];
      d.kind = t->sd->isUnion ? DbgType::Union : DbgType::Struct;
      d.name = t->sd->name;
      d.size = (u32)t->size();
      d.members = std::move(ms);
      return t->dbgIndex - 1;
    }
    DbgType d;
    if (t->kind == Type::Ptr || t->kind == Type::Array) {
      d.kind = t->kind == Type::Ptr ? DbgType::Pointer : DbgType::Array;
      d.elem = dbgType(t->elem);
      d.count = t->len;
    } else {
      d.name = strtab.intern(typeName(t));
      d.encoding = t->kind == Type::Bool ? 0x02 : t->isFloat() ? 0x04
                                              : t->sign        ? 0x05
                                                               : 0x07;
    }
    d.size = (u32)t->size();
    M.dbgTypes.push(std::move(d));
    t->dbgIndex = M.dbgTypes.n;
    return t->dbgIndex - 1;
  }
  bool described(u32 v) { return M.debug && v < fn->vars.n && !fn->vars[v]->mem; }
  // the variable v has the value val from here on
  void dbgValue(u32 v, Inst* val) {
    if (!described(v))
      return;
    Inst* d = emit(Op::DbgValue, val);
    d->ty = IT_VOID;
    d->imm = v;
  }
  // the marker of a phi follows the phis of its block
  void dbgPhi(u32 v, Block* b, Inst* phi) {
    if (!described(v))
      return;
    Inst* d = mk(Op::DbgValue, b);
    d->ty = IT_VOID;
    d->imm = v;
    addArg(d, phi);
    b->insts.insert(phiEnd(b), d);
  }

  Inst* newPhi(Block* b, u8 ty) {
    Inst* p = mk(Op::Phi, b);
    p->ty = ty;
    b->insts.insert(phiEnd(b), p);
    return p;
  }
  Inst* undef(Block* b, u8 ty) {
    Inst* i = mk(Op::Const, b);
    i->ty = ty;
    b->insts.insert(phiEnd(b), i);
    return i;
  }
  // SSA construction state (reused across functions)
  struct DefEnt {
    u64 key;
    Inst* val;
  };
  Vec<DefEnt> defTab;
  u32 defCount = 0;
  Vec<Vec<std::pair<u32, Inst*>>> incomplete;
  void ssaReset() {
    defCount = 0;
    if (!defTab.n)
      defTab.resize(64);
    else if (defTab.n > 256)
      defTab.resize(256);
    defTab.fill(DefEnt{0, nullptr});
    for (u32 k = 0; k < incomplete.n; k++)
      incomplete[k].clear();
  }
  static u32 defHash(u64 k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33;
    return (u32)k;
  }
  void defGrow() {
    u32 n = defTab.n * 2, mask = n - 1;
    Vec<DefEnt> nxt;
    nxt.resize(n);
    nxt.fill(DefEnt{0, nullptr});
    for (const DefEnt& e : defTab) {
      if (!e.val)
        continue;
      u32 s = defHash(e.key) & mask;
      while (nxt[s].val)
        s = (s + 1) & mask;
      nxt[s] = e;
    }
    defTab = std::move(nxt);
  }
  void writeVar(u32 v, Block* b, Inst* val) {
    if (defCount * 2 >= defTab.n)
      defGrow();
    u64 key = ((u64)b->id << 32) | v;
    u32 mask = defTab.n - 1, s = defHash(key) & mask;
    while (defTab[s].val) {
      if (defTab[s].key == key) {
        defTab[s].val = val;
        return;
      }
      s = (s + 1) & mask;
    }
    defTab[s] = DefEnt{key, val};
    defCount++;
  }
  Inst* readVar(u32 v, Block* b) {
    u64 key = ((u64)b->id << 32) | v;
    u32 mask = defTab.n - 1, s = defHash(key) & mask;
    while (defTab[s].val) {
      if (defTab[s].key == key)
        return res(defTab[s].val);
      s = (s + 1) & mask;
    }
    return readVarRec(v, b);
  }
  Inst* readVarRec(u32 v, Block* b) {
    Inst* val;
    if (!b->sealed) {
      val = newPhi(b, varTy[v]);
      if (incomplete.n <= b->id)
        incomplete.resize(b->id + 1);
      incomplete[b->id].push(std::make_pair(v, val));
      dbgPhi(v, b, val);
    } else if (b->preds.n == 1) {
      val = readVar(v, b->preds[0]);
    } else if (b->preds.n == 0) {
      val = undef(b, varTy[v]);
    } else {
      val = newPhi(b, varTy[v]);
      dbgPhi(v, b, val);
      writeVar(v, b, val);
      val = addPhiOperands(v, val);
    }
    writeVar(v, b, val);
    return val;
  }
  Inst* addPhiOperands(u32 v, Inst* phi) {
    for (u32 k = 0; k < phi->bb->preds.n; k++)
      addArg(phi, readVar(v, phi->bb->preds[k]));
    return tryRemoveTrivialPhi(phi);
  }
  Inst* tryRemoveTrivialPhi(Inst* phi) {
    Inst* same = nullptr;
    for (Inst* op : phi->args) {
      op = res(op);
      if (op == same || op == phi)
        continue;
      if (same)
        return phi;
      same = op;
    }
    if (!same)
      same = undef(phi->bb, phi->ty);
    u32 base = phiWork.n;
    for (Inst* u : phi->users)
      if (u != phi && u->op == Op::Phi && !u->dead)
        phiWork.push(u);
    u32 end = phiWork.n;
    for (Inst* a : phi->args)
      removeUser(a, phi);
    phi->args.clear();
    replaceAllUses(phi, same);
    phi->fwd = same;
    phi->dead = true;
    irEpoch++;
    for (u32 k = base; k < end; k++)
      if (!phiWork[k]->dead)
        tryRemoveTrivialPhi(phiWork[k]);
    phiWork.resize(base);
    return same;
  }
  void seal(Block* b) {
    if (b->id < incomplete.n) {
      for (u32 k = 0; k < incomplete[b->id].n; k++) {
        auto p = incomplete[b->id][k];
        addPhiOperands(p.first, p.second);
      }
      incomplete[b->id].clear();
    }
    b->sealed = true;
  }

  // --- memory ---
  Inst* slotAddr(Var* v) {
    if (v->global)
      return vnEmit(Op::Global, nullptr, nullptr, IT_W, v->id);
    return slotAt(slotOf[v->id]);
  }
  Inst* slotAt(u32 slot) { return vnEmit(Op::Slot, nullptr, nullptr, IT_W, slot); }

  // --- calling convention (comp/abi.cc) ---
  Vec<AbiSig> sigs;
  Vec<u8> sigDone;
  Inst* sretPtr = nullptr;  // the hidden result pointer of this function

  // scalar fields of an aggregate at their offsets, overlapping in unions;
  // depth 1 are its own fields, in marks those within arrays (1) and unions (2)
  void abiLeaves(Type* t, u32 base, AbiArg& a, u32 depth = 0, u8 in = 0) {
    Vec<AbiLeaf>& out = a.leaves;
    bool own = depth == 1;
    switch (t->kind) {
    case Type::Struct:
      a.unions |= t->sd->isUnion;
      for (Field& fl : t->sd->fields)
        abiLeaves(fl.ty, base + (u32)fl.off, a, depth + 1, in | (t->sd->isUnion ? 2 : 0));
      break;
    case Type::Array:
      for (u64 k = 0; k < t->len; k++)
        abiLeaves(t->elem, base + (u32)(k * t->elem->size()), a, depth + 1, in | 1);
      break;
    // f16 passes as its bits (no C ABI for _Float16 yet)
    case Type::Float: out.push(AbiLeaf{base, (u8)(t->bits / 8), t->bits == 16 ? (u8)AK_UINT : (u8)AK_FLOAT, own, in}); break;
    case Type::Int: out.push(AbiLeaf{base, (u8)(t->bits / 8), t->sign ? (u8)AK_INT : (u8)AK_UINT, own, in}); break;
    case Type::Bool: out.push(AbiLeaf{base, 1, AK_UINT, own, in}); break;
    case Type::Ptr:
    case Type::Fn: out.push(AbiLeaf{base, (u8)types.ptrBytes, AK_UINT, own, in}); break;
    default: break;
    }
  }
  // the conventions classify aggregates of up to 64 bytes by their fields
  void abiArg(Type* t, AbiArg& a) {
    if (t->kind != Type::Struct) {
      a.ty = t->kind == Type::Void ? (u8)IT_VOID : t->isFloat() && t->bits == 16 ? (u8)IT_W
                                                                                 : ity(t);
      a.ptr = t->kind == Type::Ptr || t->kind == Type::Fn;
      a.size = t->kind == Type::Void ? 0 : (u32)t->size();
      return;
    }
    a.size = (u32)t->size();
    a.align = (u32)t->align();
    a.multi = t->sd->multi;
    if (a.size <= 64 || a.multi)
      abiLeaves(t, 0, a);
  }
  AbiSig& sigOf(Func* g) {
    if (sigs.n < mod.funcs.n) {
      sigs.resize(mod.funcs.n);
      sigDone.resize(mod.funcs.n);
    }
    AbiSig& s = sigs[g->index];
    if (sigDone[g->index])
      return s;
    sigDone[g->index] = 1;
    bool mainVoid = g->ret->kind == Type::Void && std::string_view(S(g->name)) == "main";
    signature(g->ty, mainVoid, s);
    // 'fn cdecl' where the functions pop their arguments: the caller does
    if (g->cConv && M.cc == CC_I386 && M.pe)
      s.pop = 0;
    return s;
  }
  void signature(Type* ft, bool retWord, AbiSig& s) {
    Vec<AbiArg> ps;
    for (Type* p : ft->params)
      abiArg(p, ps.add());
    AbiArg r;
    if (retWord)
      r.ty = IT_W;
    else
      abiArg(ft->elem, r);
    abiSignature(M, ps, r, s);
  }
  // the signature of calls through a function type, its locations in
  // M.sigs; arena allocated, nested calls add more while one is in use
  Vec<AbiSig*> typeSigs;
  u32 sigOfType(Type* ft) {
    if (!ft->sigIndex) {
      AbiSig& s = *M.A.make<AbiSig>();
      typeSigs.push(&s);
      signature(ft, false, s);
      CallSig& c = M.sigs.add();
      for (ArgLoc& l : s.locs)
        c.locs.push(l);
      for (ArgLoc& l : s.rets)
        c.rets.push(l);
      for (u32 x : s.locFirst)
        c.locFirst.push(x);
      if (s.retPtr)
        c.retTy.push(IT_W);
      for (const AbiPiece& p : s.ret.pieces)
        c.retTy.push(p.ty);
      c.argStack = s.argStack;
      c.pop = s.pop;
      ft->sigIndex = M.sigs.n;
    }
    return ft->sigIndex - 1;
  }
  // a piece of the aggregate at a, and back
  Inst* loadPiece(Inst* a, const AbiPiece& x) {
    memSync();
    memReadAll();
    Inst* i = emit(Op::Load, x.off ? bin(Op::Add, a, cnst(x.off)) : a);
    i->size = x.size;
    i->sign = x.sign;
    i->ty = x.ty;
    return x.shift ? bin(Op::ShrL, i, cnst(x.shift)) : i;
  }
  void storePiece(Inst* a, Inst* v, const AbiPiece& x) {
    if (x.shift)
      v = bin(Op::Shl, v, cnst(x.shift));
    store(x.off ? bin(Op::Add, a, cnst(x.off)) : a, v, x.size);
  }
  // a value as another type of the same bits (a float in an integer register)
  Inst* bits(Inst* v, u8 ty, u32 size) {
    Inst* a = slotAt(newSlot(types.tu64));
    store(a, v, size);
    AbiPiece x{ty, (u8)size, false, 0, 0};
    return loadPiece(a, x);
  }
  // the pieces of an argument of type t from expression e
  void argPieces(Expr* e, Type* t, const AbiPart& p, Vec<Inst*>& out) {
    if (t->kind != Type::Struct) {
      Inst* v = toAbi(rval(e), t);
      const AbiPiece& x = p.pieces[0];
      out.push(x.ty != v->ty ? bits(v, x.ty, x.size) : v);
      return;
    }
    // a copy: by reference, or loaded in pieces within its padded slot
    u32 sl = newSlot(t);
    Inst* tmp = slotAt(sl);
    storeStruct(tmp, e, t, f->slots[sl].align);
    if (p.indirect) {
      out.push(tmp);
      return;
    }
    for (const AbiPiece& x : p.pieces)
      out.push(loadPiece(tmp, x));
  }
  // result k of the results mt at src
  Inst* result(Inst* src, Type* mt, u32 k) {
    const Field& fl = mt->sd->fields[k];
    return load(fl.off ? bin(Op::Add, src, cnst((i64)fl.off)) : src, fl.ty, typeClass(fl.ty));
  }
  // a new scalar variable v with its first value
  void bind(Var* v, Inst* val) {
    if (v->mem) {
      varSlot(v);
      store(slotAddr(v), val, (u32)v->ty->size(), v->ty->vol, typeClass(v->ty));
    } else {
      writeVar(v->id, cur, val);
      dbgValue(v->id, val);
    }
  }
  // return g(); of the same several results in registers: its pieces
  // passed on, after the defers
  bool retCall(Expr* e) {
    if (!e || e->k != EK::Call || !e->ty->sd->multi || sigOf(fn).sret)
      return false;
    u32 tm = tempDtors.n;
    Vec<Inst*> vs;
    call(e, &vs);
    for (u32 k = 0; k < vs.n; k++)
      vs[k] = toAbi(vs[k], fn->ret->sd->fields[k].ty);
    runTempDtors(tm);
    emitTempDtors(0);
    runDefers(0);
    Inst* r = emit(Op::Ret);
    r->ty = IT_VOID;
    for (Inst* v : vs)
      addArg(r, v);
    return true;
  }
  // the pieces of a returned aggregate at address src
  void retPieces(Inst* src, Type* t, Type* from) {
    AbiSig& s = sigOf(fn);
    if (s.sret) {
      copyMem(sretPtr, src, t, from);
      Inst* r = s.retPtr ? emit(Op::Ret, sretPtr) : emit(Op::Ret);
      r->ty = IT_VOID;
      return;
    }
    Inst* tmp = slotAt(newSlot(t));
    copyMem(tmp, src, t, from);
    Vec<Inst*> vs;
    for (const AbiPiece& x : s.ret.pieces)
      vs.push(loadPiece(tmp, x));
    Inst* r = emit(Op::Ret);
    r->ty = IT_VOID;
    for (Inst* v : vs)
      addArg(r, v);
  }

  // the bytes of a constant initializer at g.data[at], in target byte
  // order; addresses are references, linked later
  void encode(Expr* e, Type* t, u32 gi, u64 at) {
    if (e->k == EK::ArrayLit) {
      for (u32 k = 0; k < e->args.n; k++)
        encode(e->args[k], t->elem, gi, at + k * t->elem->size());
      return;
    }
    if (e->k == EK::StructLit) {
      Slice<Field> fs = t->plain()->sd->fields;
      for (u32 k = 0; k < e->args.n; k++)
        if (e->args[k])
          encode(e->args[k], fs[k].ty, gi, at + fs[k].off);
      return;
    }
    if (e->k == EK::Addr) {
      bool fn = e->fn;
      u32 idx = fn ? e->fn->index : e->var ? e->var->id
                                           : strIndex(e->sym);
      M.globals[gi].refs.push(GlobalRef{(u32)at, fn, idx, (i64)e->ival});
      return;
    }
    Vec<u8>& out = M.globals[gi].data;
    u64 v = e->k == EK::Int && e->neg ? 0 - e->ival : e->ival;
    u32 n = (u32)t->size();
    for (u32 j = 0; j < n; j++)
      out[at + j] = (u8)(v >> (8 * (M.bigEndian ? n - 1 - j : j)));
  }
  static bool hasAddr(Expr* e) {
    if (e->k == EK::Addr)
      return true;
    if (e->k == EK::ArrayLit || e->k == EK::StructLit)
      for (Expr* x : e->args)
        if (x && hasAddr(x))
          return true;
    return false;
  }
  // module variables: const ones read-only (relocated with addresses),
  // initialized ones writable, the rest zeroed; numbered first, as data may
  // hold the address of a later one
  void globals(Module& m) {
    for (Stmt* s : m.globals)
      if (s->var) {
        s->var->id = M.globals.n;
        M.globals.add();
      }
    for (Stmt* s : m.globals) {
      Var* v = s->var;
      if (!v)
        continue;
      u32 id = v->id;
      u64 sz = v->ty->size();
      {
        Global& g = M.globals[id];
        g.name = v->name;
        g.align = v->ty->align();
        g.exported = v->pub;
        g.size = sz;
        g.sect = !v->mut ? (s->e && hasAddr(s->e) ? Global::RELRO : Global::RODATA) : s->e ? Global::DATA
                                                                                           : Global::BSS;
        if (g.sect != Global::BSS) {
          g.data.resize((u32)sz);
          g.data.fill(0);
        }
      }
      if (M.globals[id].sect != Global::BSS && s->e)
        encode(s->e, v->ty, id, 0);
      if (M.debug) {
        DbgGlobal d{v->name, dbgType(v->ty), v->loc, id};
        Expr* c = v->value;
        if (c && (c->k == EK::Int || c->k == EK::Float || c->k == EK::Bool)) {
          d.constSize = (u8)sz;
          d.value = c->neg ? 0 - c->ival : c->ival;
        }
        M.dbgGlobals.push(d);
      }
    }
  }
  // a value of t into memory at a (aligned to al); of a literal the values
  // given, the elements and fields left out zeroed
  void storeLit(Inst* a, Expr* e, Type* t, u32 al) {
    auto at = [&](u64 o) { return o ? bin(Op::Add, a, cnst((i64)o)) : a; };
    Type* p = t->plain();
    bool vol = t->anyVol();
    if (e->k == EK::ArrayLit) {
      u64 es = p->elem->size();
      for (u32 k = 0; k < e->args.n; k++)
        storeLit(at(k * es), e->args[k], p->elem, subAlign(al, k * es));
      zeroRange(a, e->args.n * es, p->size(), al, vol);
      return;
    }
    if (e->k == EK::StructLit) {
      // runs of fields left out, the padding within them too; a union's
      // bytes past the field given
      Slice<Field> fs = p->sd->fields;
      u64 lo = 0, hi = p->sd->isUnion ? p->size() : 0;
      for (u32 k = 0; k < fs.n; k++) {
        if (p->sd->isUnion) {
          if (e->args[k]) {
            storeLit(a, e->args[k], fs[k].ty, al);
            lo = fs[k].ty->size();
          }
          continue;
        }
        if (!e->args[k]) {
          if (lo == hi)
            lo = fs[k].off;
          hi = fs[k].off + fs[k].ty->size();
          continue;
        }
        zeroRange(a, lo, hi, al, vol);
        lo = hi = 0;
        storeLit(at(fs[k].off), e->args[k], fs[k].ty, subAlign(al, fs[k].off));
      }
      zeroRange(a, lo, hi, al, vol);
      return;
    }
    if (p->kind == Type::Struct) {
      storeStruct(a, e, t, al);
      return;
    }
    store(a, rval(e), (u32)t->size(), t->vol);
  }
  static u32 subAlign(u32 al, u64 off) {
    while (off % al)
      al /= 2;
    return al;
  }
  // zeros over [lo, hi) of a (aligned to al): the widest aligned stores, a
  // loop over a long run of words
  void zeroRange(Inst* a, u64 lo, u64 hi, u32 al, bool vol) {
    u32 wb = M.wordBits / 8;
    while (lo < hi) {
      u32 s = wb;
      while (s > 1 && (s > al || lo % s || lo + s > hi))
        s /= 2;
      Inst* p = lo ? bin(Op::Add, a, cnst((i64)lo)) : a;
      if (s == wb && hi - lo > 64) {
        u64 n = (hi - lo) / wb * wb;
        zeroMem(p, (u32)n, vol);
        lo += n;
        continue;
      }
      store(p, cnst(0), s, vol);
      lo += s;
    }
  }
  // the TypeClass of a scalar access of type t: integers (enums, pointers)
  // and floats by width; bytes and bools access anything
  static u8 typeClass(Type* t) {
    u32 n = (u32)t->size();
    if (n < 2 || !(t->isInt() || t->isFloat() || t->kind == Type::Ptr))
      return TC_ANY;
    return (u8)((t->isFloat() ? TC_FLOAT : TC_INT) + __builtin_ctz(n));
  }
  // of the lvalue e: a union's member (also within its fields and array
  // elements) accesses anything
  static u8 lvClass(Expr* e) {
    for (Expr* x = e;;) {
      if (x->k == EK::Field) {
        bool ptr = x->a->ty->kind == Type::Ptr;
        Type* c = ptr ? x->a->ty->elem : x->a->ty;
        if (c->sd && c->sd->isUnion)
          return TC_ANY;
        if (ptr)
          break;
        x = x->a;
      } else if (x->k == EK::Index && x->a->ty->kind == Type::Array) {
        x = x->a;
      } else {
        break;
      }
    }
    return typeClass(e->ty);
  }
  // a volatile access is never forwarded or removed, and nothing is
  // forwarded across it (like a call)
  Inst* load(Inst* a, Type* t, u8 tc) {
    memSync();
    u32 size = (u32)t->size(), sl;
    i64 off;
    if (t->vol)
      mem.clear();
    bool known = !t->vol && slotLoc(a, sl, off);
    if (known) {
      for (MemEnt& e : mem) {
        if (e.slot != sl || e.off != off || e.size != size || e.val->ty != ity(t))
          continue;
        // forwarded, so a pending store is not read by this load; a stored
        // narrow value reads back sign or zero extended
        return t->isInt() ? norm(e.val, t) : t->kind == Type::Bool ? normBits(e.val, 8, false)
                                                                   : e.val;
      }
      for (MemEnt& e : mem)
        if (overlap(e, sl, off, size))
          e.store = nullptr;
    } else {
      memReadAll();
    }
    Inst* i = emit(Op::Load, a);
    i->size = (u8)size;
    i->sign = t->isInt() && t->sign;
    i->ty = ity(t);
    i->vol = t->vol;
    i->tc = tc;
    if (known)
      mem.push(MemEnt{sl, off, size, i, nullptr});
    return i;
  }
  void store(Inst* a, Inst* v, u32 size, bool vol = false, u8 tc = TC_ANY) {
    memSync();
    u32 sl;
    i64 off;
    if (vol)
      mem.clear();
    bool known = !vol && slotLoc(a, sl, off);
    if (known) {
      for (u32 k = mem.n; k-- > 0;) {
        MemEnt& e = mem[k];
        if (!overlap(e, sl, off, size))
          continue;
        // overwritten before anything read it
        if (e.store && e.off == off && e.size == size) {
          for (Inst* x : e.store->args)
            removeUser(x, e.store);
          e.store->args.clear();
          e.store->dead = true;
          irEpoch++;
        }
        mem.erase(k);
      }
    } else {
      mem.clear();
    }
    Inst* i = emit(Op::Store, a, v);
    i->ty = IT_VOID;
    i->size = (u8)size;
    i->vol = vol;
    i->tc = tc;
    if (known)
      mem.push(MemEnt{sl, off, size, v, i});
  }
  u32 newSlot(Type* t) {
    u32 sz = (u32)alignUp(t->size(), 8), al = t->align() > 8 ? t->align() : 8;
    f->slots.push(Slot{sz, al});
    isVar.push((u8)0);
    if (M.level)
      scoped.push(f->slots.n - 1);
    return f->slots.n - 1;
  }
  void varSlot(Var* v) {
    slotOf[v->id] = newSlot(v->ty);
    isVar.back() = 1;
    if (M.debug)
      f->dbgVars[v->id].slot = (i32)slotOf[v->id];
  }
  // slots of the scopes being lowered end where these are left (-O1, for
  // stack slot coloring): variables with their block, temporaries with
  // their statement (C11 6.2.4)
  Vec<u32> scoped;
  Vec<u8> isVar;  // by slot
  void endSlots(u32 from, bool temps = false) {
    u32 k = from;
    for (u32 j = from; j < scoped.n; j++) {
      if (temps && isVar[scoped[j]]) {
        scoped[k++] = scoped[j];
        continue;
      }
      Inst* e = emit(Op::SlotEnd);
      e->ty = IT_VOID;
      e->imm = scoped[j];
    }
    if (temps)
      scoped.resize(k);
  }
  // word sized stores, slot sizes are multiples of 8
  void zeroMem(Inst* a, u32 size, bool vol) {
    u32 wb = M.wordBits / 8;
    if (size <= 64) {
      for (u32 o = 0; o < size; o += wb) {
        Inst* p = bin(Op::Add, a, cnst(o));
        Inst* z = cnst(0);
        store(p, z, wb, vol);
      }
      return;
    }
    // tested at the end: it runs at least once
    u32 pv = newTemp(IT_W);
    writeVar(pv, cur, a);
    Inst* end = bin(Op::Add, a, cnst(size));
    Block *body = newBlock(false), *exit = newBlock(false);
    br(body);
    cur = body;
    Inst* p = readVar(pv, body);
    Inst* z = cnst(0);
    store(p, z, wb, vol);
    Inst* q = bin(Op::Add, p, cnst(wb));
    writeVar(pv, cur, q);
    condbr(emit(Op::LtU, q, end), body, exit);
    seal(body);
    seal(exit);
    cur = exit;
  }
  u32 strIndex(Sym s) {
    if (strGlobal.n <= s)
      strGlobal.resize(s + 1);
    if (!strGlobal[s]) {
      Global& g = M.globals.add();
      g.name = strtab.intern(".Lstr" + std::to_string(M.globals.n - 1));
      const char* str = strtab.str(s);
      for (u32 k = 0; k < strtab.len(s); k++)
        g.data.push((u8)str[k]);
      g.data.push((u8)0);
      strGlobal[s] = M.globals.n;
    }
    return strGlobal[s] - 1;
  }

  // --- expressions ---
  Inst* arith(Tok op, Inst* a, Inst* b, Type* t) {
    if (t->isFloat())
      return farith(op, a, b);
    bool s = t->sign;
    switch (op) {
    case T_PLUS: return norm(bin(Op::Add, a, b), t);
    case T_MINUS: return norm(bin(Op::Sub, a, b), t);
    case T_STAR: return norm(bin(Op::Mul, a, b), t);
    case T_SLASH: return s ? norm(bin(Op::DivS, a, b), t) : bin(Op::DivU, a, b);
    case T_PERCENT: return bin(s ? Op::RemS : Op::RemU, a, b);
    case T_AMP: return bin(Op::And, a, b);
    case T_PIPE: return bin(Op::Or, a, b);
    case T_CARET: return bin(Op::Xor, a, b);
    case T_SHL: return norm(bin(Op::Shl, a, b), t);
    case T_SHR: return bin(s ? Op::ShrA : Op::ShrL, a, b);
    case T_ROTL:
    case T_ROTR: return rot(op == T_ROTL ? Op::RotL : Op::RotR, a, b, t);
    default: fatal("internal: bad arithmetic operator");
    }
  }

  // rotate of the type's width, the count is taken modulo the width;
  // targets without it get shifts from the generic expansion
  Inst* rot(Op op, Inst* a, Inst* b, Type* t) {
    u32 w = t->bits;
    b = toWord(b);
    Simplified s;
    if (simplifyBinary(op, a, b, M.wordBits, s, w))
      return norm(s.value ? s.value : icnst(s.k, a->ty), t);
    return norm(vnEmit(op, a, b, a->ty, w), t);
  }

  // branches on condition e: && and || short-circuit into the targets
  // without a boolean value, ! swaps them
  void branch(Expr* e, Block* t, Block* el) {
    if (e->k == EK::Binary && (e->op == T_ANDAND || e->op == T_OROR)) {
      Block* mid = newBlockAfter(cur);
      if (e->op == T_ANDAND)
        branch(e->a, mid, el);
      else
        branch(e->a, t, mid);
      seal(mid);
      cur = mid;
      branch(e->b, t, el);
      return;
    }
    if (e->k == EK::Unary && e->op == T_BANG) {
      branch(e->a, el, t);
      return;
    }
    u32 tm = tempDtors.n;
    Inst* v = rval(e);
    runTempDtors(tm);
    condbr(v, t, el);
  }

  Inst* logic(Expr* e) {
    u32 tv = newTemp(IT_W);
    Inst* a = rval(e->a);
    writeVar(tv, cur, a);
    Block* pre = cur;
    Inst* zero = cnst(0);
    Block *rhs = newBlock(false), *join = newBlock(false);
    if (e->op == T_ANDAND)
      condbr(a, rhs, join);
    else
      condbr(a, join, rhs);
    seal(rhs);
    cur = rhs;
    u32 tm = tempDtors.n;
    Inst* b = rval(e->b);
    for (u32 k = tm; k < tempDtors.n; k++) {
      if (tempDtors[k].flag) {
        writeVar(tempDtors[k].flag - 1, pre, zero);
      } else {
        u32 df = newTemp(IT_W);
        writeVar(df, pre, zero);
        writeVar(df, cur, cnst(1));
        tempDtors[k].flag = df + 1;
      }
    }
    writeVar(tv, cur, b);
    br(join);
    seal(join);
    cur = join;
    return readVar(tv, join);
  }

  // only u64 needs the unsigned conversion, narrower ints are exact in i64
  Inst* fcast(Inst* v, Type* from, Type* to) {
    if (from->isFloat() && to->isFloat()) {
      // the same type: a rounding where values may hold more
      if (from->bits == to->bits)
        return M.excess && from->bits >= 32 && !foldable(v) ? conv(Op::FConv, v, ity(to), true) : v;
      if (foldable(v))
        return fconst(fval(v), ity(to));
      return conv(Op::FConv, v, ity(to), true);
    }
    // f16 through f32 is exact (integers from 65520 on are infinite), where
    // the target has no f16 conversion or the integer is wider than a word
    bool half = (to->isFloat() && to->bits == 16) || (from->isFloat() && from->bits == 16);
    if (half && !isC(v) && (!(M.features & FT_F16) || ity(to->isFloat() ? from : to) != IT_W))
      return fcast(fcast(v, from, types.tf32), types.tf32, to);
    if (to->isFloat()) {
      // unsigned conversion when the value fills its register
      bool uns = from->isInt() && !from->sign && from->bits >= M.wordBits;
      u64 uv = isC(v) ? (u64)extConst(v->imm, intBits(v->ty, M.wordBits), false) : 0;
      if (isC(v) && to->bits == 32) {
        float fl = uns ? (float)uv : (float)v->imm;
        u32 u;
        memcpy(&u, &fl, 4);
        return fcnst(u, IT_F32);
      }
      if (isC(v))
        return fconst(uns ? (double)uv : (double)v->imm, ity(to));
      return conv(Op::IToF, v, ity(to), !uns);
    }
    // out of range float to integer conversions are target specific
    bool uns = !to->sign && to->bits >= M.wordBits;
    return norm(conv(Op::FToI, v, ity(to), !uns), to);
  }

  Inst* binary(Expr* e) {
    if (e->op == T_ANDAND || e->op == T_OROR)
      return logic(e);
    Type* t = e->a->ty;
    Inst* a = rval(e->a);
    Inst* b = rval(e->b);
    if (t->isFloat()) {
      switch (e->op) {
      case T_EQ: return fbin(Op::FEq, a, b);
      case T_NE: return fbin(Op::FNe, a, b);
      case T_LT: return fbin(Op::FLt, a, b);
      case T_LE: return fbin(Op::FLe, a, b);
      case T_GT: return fbin(Op::FLt, b, a);
      case T_GE: return fbin(Op::FLe, b, a);
      default: return farith(e->op, a, b);
      }
    }
    bool u = !(t->isInt() && t->sign);
    if ((e->op == T_EQ || e->op == T_NE) && (t->plain()->kind == Type::Ptr || t->plain()->kind == Type::Fn)) {
      Inst* c = bin(e->op == T_EQ ? Op::Eq : Op::Ne, a, b);
      c->ptr = c->op == Op::Eq || c->op == Op::Ne;
      return c;
    }
    switch (e->op) {
    case T_EQ: return bin(Op::Eq, a, b);
    case T_NE: return bin(Op::Ne, a, b);
    case T_LT: return bin(u ? Op::LtU : Op::LtS, a, b);
    case T_LE: return bin(u ? Op::LeU : Op::LeS, a, b);
    case T_GT: return bin(u ? Op::LtU : Op::LtS, b, a);
    case T_GE: return bin(u ? Op::LeU : Op::LeS, b, a);
    default: return arith(e->op, a, b, t);
    }
  }

  // a call's value; for an aggregate result the address of a copy
  // pieces: several results in registers are given there, not in a slot
  Inst* call(Expr* e, Vec<Inst*>* pieces = nullptr) {
    if (e->builtin && e->builtin != BI_SYSCALL)
      return builtin(e);
    if (e->builtin) {
      // a system call named by a string calls that imported function
      // (IRModule::imports, its index in imm)
      bool imp = e->args[0]->k == EK::Str;
      if (imp && !M.pe)
        errorAt(e->loc, "system calls by name need a target that imports them");
      if (imp && !strchr(S(e->args[0]->sym), '!'))
        errorAt(e->loc, "an imported function is named \"dll!function\"");
      // system call arguments are words, an imported function's also floats
      u32 base = callBuf.n;
      for (u32 k = imp; k < e->args.n; k++) {
        Inst* a = rval(e->args[k]);
        callBuf.push(a->ty == IT_F32 || a->ty == IT_F64 ? a : toWord(a));
      }
      Inst* c = emit(Op::Syscall);
      if (imp) {
        u32 k = 0;
        while (k < M.imports.n && M.imports[k] != e->args[0]->sym)
          k++;
        if (k == M.imports.n)
          M.imports.push(e->args[0]->sym);
        c->imm = k;
      } else if (Func* g = sysFn(e->loc)) {
        // freestanding: a call of the runtime's function of word parameters,
        // missing arguments 0
        while (callBuf.n - base < g->params.n)
          callBuf.push(cnst(0));
        callBuf.resize(base + g->params.n);
        c->op = Op::Call;
        c->imm = g->index;
      }
      for (u32 k = base; k < callBuf.n; k++)
        addArg(c, callBuf[k]);
      callBuf.resize(base);
      memSync();
      mem.clear();
      return isWideTy(ity(e->ty)) ? conv(Op::Ext64, c, ity(e->ty), true) : c;
    }
    // direct, or through a function value (its target first)
    Type* ft = e->fn ? e->fn->ty : e->a->ty->plain();
    u32 si = e->fn ? 0 : sigOfType(ft);
    AbiSig& s = e->fn ? sigOf(e->fn) : *typeSigs[si];
    Type* ret = ft->elem;
    u32 base = callBuf.n;
    if (!e->fn)
      callBuf.push(rval(e->a));
    Inst* res = nullptr;
    if (s.sret) {
      res = slotAt(newSlot(ret));
      callBuf.push(res);
    }
    for (u32 k = 0; k < e->args.n; k++)
      argPieces(e->args[k], ft->params[k], s.params[k], callBuf);
    Inst* c = emit(e->fn ? Op::Call : Op::CallInd);
    for (u32 k = base; k < callBuf.n; k++)
      addArg(c, callBuf[k]);
    callBuf.resize(base);
    c->imm = e->fn ? e->fn->index : si;
    // the callee may read and write any slot whose address escaped
    memSync();
    mem.clear();
    if (ret->kind != Type::Struct) {
      c->ty = half(ret) ? (u8)IT_W : ity(ret);
      // rivr callees return narrow results normalized, except RV64 u32
      return rvU32(ret) || half(ret) ? fromAbi(c, ret) : c;
    }
    if (s.sret) {
      c->ty = s.retPtr ? (u8)IT_W : (u8)IT_VOID;
      return res;
    }
    // the result pieces, the first the call's value, into a copy
    const Vec<AbiPiece>& ps = s.ret.pieces;
    c->ty = ps.n ? ps[0].ty : (u8)IT_VOID;
    Vec<Inst*> rs;
    rs.push(c);
    for (u32 k = 1; k < ps.n; k++) {
      Inst* r = emit(Op::CallRes, c);
      r->imm = k;
      r->ty = ps[k].ty;
      rs.push(r);
    }
    // one piece per result, normalized like rivr's values
    if (pieces && ret->sd->multi) {
      for (u32 k = 0; k < rs.n; k++) {
        Type* ft = ret->sd->fields[k].ty;
        pieces->push(rvU32(ft) || half(ft) ? fromAbi(rs[k], ft) : rs[k]);
      }
      return nullptr;
    }
    res = slotAt(newSlot(ret));
    for (u32 k = 0; k < ps.n; k++)
      storePiece(res, rs[k], ps[k]);
    return res;
  }

  Inst* cast(Expr* e) {
    Type *from = e->a->ty, *to = e->ty;
    Inst* v = rval(e->a);
    if (from->isFloat() || to->isFloat())
      return fcast(v, from, to);
    // integers wider than the word: between the IR integer types
    u8 ft = v->ty, tt = ity(to);
    u32 fb = intBits(ft, M.wordBits), tb = intBits(tt, M.wordBits);
    if (fb > tb) {
      v = isC(v) ? icnst(v->imm, tt) : conv(Op::Trunc64, v, tt, false);
      return to->isInt() ? norm(v, to) : v;
    }
    if (tb > fb) {
      bool s = from->isInt() && from->sign;
      if (isC(v))
        return icnst(s ? v->imm : extConst(v->imm, fb, false), tt);
      return conv(Op::Ext64, v, tt, s);
    }
    if (to->isInt() && to->bits < 64 && (from->isInt() || from->kind == Type::Bool)) {
      u32 fb = from->kind == Type::Bool ? 1 : from->bits;
      bool fs = from->isInt() && from->sign;
      bool widen = to->bits > fb && (!fs || to->sign);
      bool same = to->bits == fb && to->sign == fs;
      if (!widen && !same)
        v = norm(v, to);
    }
    return v;
  }

  // struct copy in chunks of its alignment, at most a word; struct sizes
  // are multiples of their alignment; volatile parts make all accesses so
  void copyMem(Inst* dst, Inst* src, Type* t, Type* from) {
    u32 chunk = t->align() < M.wordBits / 8 ? t->align() : M.wordBits / 8;
    Type* ct = chunk == 1 ? types.tu8 : chunk == 2 ? types.tu16
                                    : chunk == 4   ? types.tu32
                                                   : types.tu64;
    bool dv = t->anyVol();
    if (from->anyVol())
      ct = types.volat(ct);
    for (u64 off = 0; off < t->size(); off += chunk) {
      Inst* s = off ? bin(Op::Add, src, cnst((i64)off)) : src;
      Inst* d = off ? bin(Op::Add, dst, cnst((i64)off)) : dst;
      u8 tc = classAt(t, off, chunk);
      store(d, load(s, ct, tc), chunk, dv, tc);
    }
  }
  // the TypeClass of the scalar field of t at exactly bytes [off, off + n),
  // TC_ANY for parts of several fields, padding and unions
  static u8 classAt(Type* t, u64 off, u32 n) {
    if (t->kind == Type::Array) {
      u64 es = t->elem->size();
      return es ? classAt(t->elem, off % es, n) : (u8)TC_ANY;
    }
    if (t->kind == Type::Struct) {
      if (t->sd->isUnion)
        return TC_ANY;
      for (const Field& fl : t->sd->fields)
        if (fl.off <= off && off + n <= fl.off + fl.ty->size())
          return classAt(fl.ty, off - fl.off, n);
      return TC_ANY;
    }
    return off == 0 && t->size() == n ? typeClass(t) : (u8)TC_ANY;
  }

  // zero dst (aligned to al) and invoke constructor e->fn on it
  void constructAt(Inst* dst, Expr* e, u32 al) {
    Func* cf = e->fn;
    Type* ft = cf->ty;
    AbiSig& s = sigOf(cf);
    u32 base = callBuf.n;
    callBuf.push(dst);
    for (u32 k = 0; k < e->args.n; k++)
      argPieces(e->args[k], ft->params[k + 1], s.params[k + 1], callBuf);
    zeroRange(dst, 0, e->ty->size(), al, e->ty->anyVol());
    Inst* c = emit(Op::Call);
    for (u32 k = base; k < callBuf.n; k++)
      addArg(c, callBuf[k]);
    callBuf.resize(base);
    c->imm = cf->index;
    c->ty = IT_VOID;
    memSync();
    mem.clear();
  }

  Inst* addr(Expr* e) {
    switch (e->k) {
    case EK::Name: return slotAddr(e->var);
    case EK::Move: {
      Var* v = e->a->var;
      if (v->id < dropFlag.n && dropFlag[v->id])
        writeVar(dropFlag[v->id] - 1, cur, cnst(0));
      Inst* a = slotAddr(v);
      if (e->ty && e->ty->plain()->kind == Type::Struct && e->ty->plain()->sd->dtor)
        tempDtors.push(TempDtor{e->ty->plain()->sd->dtor, a});
      return a;
    }
    case EK::Call: {
      Inst* a = call(e);
      if (e->ty && e->ty->plain()->kind == Type::Struct && e->ty->plain()->sd->dtor)
        tempDtors.push(TempDtor{e->ty->plain()->sd->dtor, a});
      return a;
    }
    case EK::Deref: return rval(e->a);
    // through a pointer, or within a struct in memory
    case EK::Field: {
      Inst* base = e->a->ty->kind == Type::Ptr ? rval(e->a) : addr(e->a);
      return e->ival ? bin(Op::Add, base, cnst((i64)e->ival)) : base;
    }
    case EK::Index: {
      Inst* base = e->a->ty->kind == Type::Array ? addr(e->a) : rval(e->a);
      Inst* idx = rval(e->b);
      idx = toWord(idx);
      Inst* sz = cnst((i64)e->ty->size());
      Inst* off = bin(Op::Mul, idx, sz);
      Inst* p = bin(Op::Add, base, off);
      if (p->op == Op::Add)
        p->ptr = true;
      return p;
    }
    // a struct literal in a temporary
    case EK::StructLit: {
      u32 sl = newSlot(e->ty);
      Inst* a = slotAt(sl);
      storeLit(a, e, e->ty, f->slots[sl].align);
      return a;
    }
    case EK::Ctor: {
      u32 sl = newSlot(e->ty);
      Inst* a = slotAt(sl);
      constructAt(a, e, f->slots[sl].align);
      if (e->ty->sd->dtor)
        tempDtors.push(TempDtor{e->ty->sd->dtor, a});
      return a;
    }
    case EK::If:
    case EK::Block:
    case EK::Switch: {
      u32 sl = newSlot(e->ty);
      Inst* a = slotAt(sl);
      storeStmt(a, e->st, e->ty, f->slots[sl].align);
      if (e->ty && e->ty->plain()->kind == Type::Struct && e->ty->plain()->sd->dtor)
        tempDtors.push(TempDtor{e->ty->plain()->sd->dtor, a});
      return a;
    }
    default: fatal("internal: expression is not addressable");
    }
  }

  Inst* rval(Expr* e) {
    switch (e->k) {
    case EK::Int: return icnst(e->neg ? (i64)(0 - e->ival) : (i64)e->ival, ity(e->ty));
    case EK::Float: return fcnst(e->ival, ity(e->ty));
    case EK::Bool: return cnst((i64)e->ival);
    case EK::Null: return cnst(0);
    case EK::Str: return vnEmit(Op::Global, nullptr, nullptr, IT_W, strIndex(e->sym));
    case EK::Move: {
      Var* v = e->a->var;
      if (v->id < dropFlag.n && dropFlag[v->id])
        writeVar(dropFlag[v->id] - 1, cur, cnst(0));
      return rval(e->a);
    }
    case EK::Addr: {
      Inst* g = vnEmit(e->fn ? Op::Func : Op::Global, nullptr, nullptr, IT_W,
                       e->fn ? e->fn->index : e->var ? e->var->id
                                                     : strIndex(e->sym));
      return e->ival ? bin(Op::Add, g, cnst((i64)e->ival)) : g;
    }
    case EK::Name:
      if (e->fn)
        return vnEmit(Op::Func, nullptr, nullptr, IT_W, e->fn->index);
      if (e->var->value)
        return rval(e->var->value);
      if (e->var->mem)
        return load(slotAddr(e->var), e->ty, typeClass(e->ty));
      return readVar(e->var->id, cur);
    case EK::Unary: {
      Inst* a = rval(e->a);
      if (e->op == T_BANG)
        return bin(Op::Xor, a, cnst(1));
      if (e->ty->isFloat())
        return fneg(a);
      return norm(un(e->op == T_MINUS ? Op::Neg : Op::Not, a), e->ty);
    }
    case EK::Binary: return binary(e);
    case EK::Call: {
      Inst* a = call(e);
      if (e->ty && e->ty->plain()->kind == Type::Struct && e->ty->plain()->sd->dtor)
        tempDtors.push(TempDtor{e->ty->plain()->sd->dtor, a});
      return a;
    }
    case EK::Index:
    case EK::Deref:
    case EK::Field: return load(addr(e), e->ty, lvClass(e));
    case EK::AddrOf: return addr(e->a);
    case EK::Cast: return cast(e);
    case EK::If:
    case EK::Block:
    case EK::Switch: return e->ty->kind == Type::Struct ? addr(e) : valueOf(e->st);
    case EK::Ctor: return addr(e);
    // literals are stored into memory, storeLit
    case EK::ArrayLit:
    case EK::StructLit:
    case EK::SizeOf: fatal("internal: literal or sizeof as a value");
    }
    return nullptr;
  }

  // value of a valued Block, If or tail expression; null if it diverges
  Inst* valueOf(Stmt* s) {
    switch (s->k) {
    case SK::Expr: {
      curLoc = s->loc;
      u32 tm = tempDtors.n;
      Inst* v = rval(s->e);
      runTempDtors(tm);
      return v;
    }
    case SK::Block: {
      Inst* v = nullptr;
      u32 smark = scoped.n, mark = defers.n;
      for (u32 k = 0; k < s->body.n; k++)
        if (k + 1 == s->body.n && s->tail)
          v = valueOf(s->body[k]);
        else
          stmt(s->body[k]);
      runDefers(mark);
      defers.resize(mark);
      endSlots(smark, false);
      scoped.resize(smark);
      return v;
    }
    case SK::If: {
      // the branch values meet in a temporary, like those of && and ||
      curLoc = s->loc;
      u32 tv = newTemp(ity(s->ty));
      Block *th = newBlock(false), *el = newBlock(false), *join = newBlock(false);
      branch(s->e, th, el);
      seal(th);
      seal(el);
      for (int k = 0; k < 2; k++) {
        cur = k ? el : th;
        if (Inst* v = valueOf(k ? s->else_ : s->then_))
          writeVar(tv, cur, v);
        br(join);
      }
      seal(join);
      cur = join;
      return readVar(tv, join);
    }
    case SK::Switch: return switchStmt(s, true);
    default: fatal("internal: statement has no value");
    }
  }

  // store a struct expression into an unaliased destination at dst (aligned to al)
  void storeStruct(Inst* dst, Expr* e, Type* t, u32 al) {
    if (e->k == EK::StructLit)
      storeLit(dst, e, t, al);
    else if (e->k == EK::Ctor)
      constructAt(dst, e, al);
    else if (e->k == EK::Call)
      copyMem(dst, call(e), t, e->ty);
    else if (e->k == EK::Move) {
      Var* v = e->a->var;
      if (v->id < dropFlag.n && dropFlag[v->id])
        writeVar(dropFlag[v->id] - 1, cur, cnst(0));
      copyMem(dst, slotAddr(v), t, e->ty);
    } else if (e->k == EK::If || e->k == EK::Block || e->k == EK::Switch)
      storeStmt(dst, e->st, t, al);
    else
      copyMem(dst, addr(e), t, e->ty);
  }
  // store the struct result of a valued Block, If, Switch or tail Expr into dst
  void storeStmt(Inst* dst, Stmt* s, Type* t, u32 al) {
    switch (s->k) {
    case SK::Expr: {
      curLoc = s->loc;
      u32 tm = tempDtors.n;
      storeStruct(dst, s->e, t, al);
      runTempDtors(tm);
      break;
    }
    case SK::Block: {
      u32 smark = scoped.n, mark = defers.n;
      for (u32 k = 0; k < s->body.n; k++)
        if (k + 1 == s->body.n && s->tail && s->body[k]->ty)
          storeStmt(dst, s->body[k], t, al);
        else
          stmt(s->body[k]);
      runDefers(mark);
      defers.resize(mark);
      endSlots(smark, false);
      scoped.resize(smark);
      break;
    }
    case SK::If: {
      curLoc = s->loc;
      Block *th = newBlock(false), *el = newBlock(false), *join = newBlock(false);
      branch(s->e, th, el);
      seal(th);
      seal(el);
      for (int k = 0; k < 2; k++) {
        cur = k ? el : th;
        Stmt* arm = k ? s->else_ : s->then_;
        if (arm->ty) {
          storeStmt(dst, arm, t, al);
          br(join);
        } else {
          stmt(arm);
        }
      }
      seal(join);
      cur = join;
      break;
    }
    case SK::Switch: switchStmt(s, true, dst, t, al); break;
    default: fatal("internal: statement has no value");
    }
  }

  // --- statements ---
  void deadBlock() { cur = newBlock(true); }

  // a Switch terminator of cur on word v; an integer wider than the word
  // switches on its high half, then on the low half
  typedef std::pair<i64, Block*> CaseTo;
  void switchTo(Inst* v, Vec<CaseTo>& cs, Block* def) {
    if (!cs.n) {
      br(def);
      return;
    }
    if (isWideTy(v->ty)) {
      u32 n = intBits(v->ty, M.wordBits), hb = n / 2;
      u8 ht = hb > M.wordBits ? (u8)IT_I32 : (u8)IT_W;
      Inst* lo = conv(Op::Trunc64, v, ht, false);
      Inst* hi = conv(Op::Trunc64, bin(Op::ShrL, v, cnst(hb)), ht, false);
      auto high = [&](i64 c) { return (u64)extConst(c, n, false) >> hb; };
      msort(cs, [&](const CaseTo& a, const CaseTo& b) { return high(a.first) < high(b.first); });
      Block* from = cur;
      Vec<CaseTo> outer, inner;
      for (u32 k = 0; k < cs.n;) {
        u64 h = high(cs[k].first);
        inner.clear();
        for (; k < cs.n && high(cs[k].first) == h; k++)
          inner.push(CaseTo{canonTy(cs[k].first, ht, M.wordBits), cs[k].second});
        Block* b = newBlock(true);
        outer.push(CaseTo{canonTy((i64)h, ht, M.wordBits), b});
        cur = b;
        switchTo(lo, inner, def);
      }
      cur = from;
      switchTo(hi, outer, def);
      return;
    }
    Vec<Inst*> ks;
    for (CaseTo& c : cs)
      ks.push(cnst(c.first));
    Inst* sw = emit(Op::Switch, v);
    sw->ty = IT_VOID;
    edge(cur, def);
    for (u32 k = 0; k < cs.n; k++) {
      addArg(sw, ks[k]);
      edge(cur, cs[k].second);
    }
  }
  void cmpStrBytes(Inst* ptr, const char* lit, u32 off, u32 len, bool nul, Block* hit, Block* miss) {
    u32 end = len + (nul ? 1 : 0);
    if (off >= end) {
      br(hit);
      return;
    }
    for (u32 j = off; j < end; j++) {
      u8 want = j < len ? (u8)lit[j] : 0;
      Inst* p = j ? bin(Op::Add, ptr, cnst((i64)j)) : ptr;
      Inst* b = load(p, types.tu8, 0);
      Inst* ok = bin(Op::Eq, b, cnst((i64)want));
      if (j + 1 == end)
        condbr(ok, hit, miss);
      else {
        Block* nxt = newBlock(false);
        condbr(ok, nxt, miss);
        seal(nxt);
        cur = nxt;
      }
    }
  }
  Inst* switchStmt(Stmt* s, bool val = false, Inst* dst = nullptr, Type* dstTy = nullptr, u32 dstAl = 0) {
    Type* st = s->e->ty->plain();
    Block *join = newBlock(false), *def = join;
    Vec<Block*> bodies;
    bool hasDef = false;
    for (Case& c : s->cases) {
      Block* b = newBlock(false);
      bodies.push(b);
      if (!c.labels.n) {
        def = b;
        hasDef = true;
      }
    }
    u32 skipIdx = UINT32_MAX;
    if ((val || s->exhaustive) && !hasDef && bodies.n) {
      def = bodies.back();
      skipIdx = bodies.n - 1;
    }
    Vec<TempDtor> swTemps;
    Block* swDef = nullptr;
    if (isStrPtr(st) || isStrStruct(st)) {
      bool isSlice = isStrStruct(st);
      Inst *ptr = nullptr, *len = nullptr;
      u32 tm = tempDtors.n;
      if (isSlice) {
        Inst* sa = addr(s->e);
        Field &fp = st->sd->fields[0], &fn = st->sd->fields[1];
        ptr = load(fp.off ? bin(Op::Add, sa, cnst((i64)fp.off)) : sa, fp.ty, typeClass(fp.ty));
        len = load(fn.off ? bin(Op::Add, sa, cnst((i64)fn.off)) : sa, fn.ty, typeClass(fn.ty));
      } else
        ptr = rval(s->e);
      while (tempDtors.n > tm) {
        swTemps.push(tempDtors.back());
        tempDtors.pop();
      }
      if (swTemps.n && def == join) {
        swDef = newBlock(false);
        def = swDef;
      }
      struct StrEnt {
        Sym sym;
        Block* tgt;
        u32 key;
      };
      Vec<StrEnt> ents;
      for (u32 k = 0; k < s->cases.n; k++) {
        if (k == skipIdx)
          continue;
        for (Expr* l : s->cases[k].labels) {
          u32 slen = strtab.len(l->sym);
          u32 key = isSlice ? slen : (slen ? (u8)S(l->sym)[0] : 0u);
          ents.push(StrEnt{l->sym, bodies[k], key});
        }
      }
      if (!ents.n) {
        br(def);
      } else {
        msort(ents, [](const StrEnt& a, const StrEnt& b) { return a.key < b.key; });
        Inst* disc = isSlice ? len : load(ptr, types.tu8, 0);
        Vec<CaseTo> outer;
        Block* from = cur;
        for (u32 k = 0; k < ents.n;) {
          u32 key = ents[k].key, start = k;
          while (k < ents.n && ents[k].key == key)
            k++;
          Block* b = newBlock(false);
          outer.push(CaseTo{(i64)key, b});
          cur = b;
          for (u32 m = start; m < k; m++) {
            Block* miss = m + 1 < k ? newBlock(false) : def;
            u32 slen = strtab.len(ents[m].sym);
            cmpStrBytes(ptr, S(ents[m].sym), isSlice ? 0 : 1, slen, !isSlice, ents[m].tgt, miss);
            if (m + 1 < k) {
              seal(miss);
              cur = miss;
            }
          }
        }
        cur = from;
        switchTo(disc, outer, def);
        for (CaseTo& c : outer)
          seal(c.second);
      }
    } else {
      u32 tm = tempDtors.n;
      Inst* v = rval(s->e);
      runTempDtors(tm);
      Vec<CaseTo> cs;
      struct RangeTo {
        i64 lo, hi;
        Block* tgt;
      };
      Vec<RangeTo> ranges;
      for (u32 k = 0; k < s->cases.n; k++) {
        if (k == skipIdx)
          continue;
        for (Expr* l : s->cases[k].labels) {
          if (l->k == EK::Binary && l->op == T_DOTDOT) {
            i64 lo = rval(l->a)->imm, hi = rval(l->b)->imm;
            u64 span = (u64)hi - (u64)lo;
            if (span <= 8)
              for (u64 d = 0; d <= span; d++)
                cs.push(CaseTo{(i64)((u64)lo + d), bodies[k]});
            else
              ranges.push(RangeTo{lo, hi, bodies[k]});
          } else
            cs.push(CaseTo{rval(l)->imm, bodies[k]});
        }
      }
      if (!ranges.n) {
        switchTo(v, cs, def);
      } else {
        if (cs.n) {
          Block* rb = newBlock(false);
          switchTo(v, cs, rb);
          seal(rb);
          cur = rb;
        }
        for (u32 k = 0; k < ranges.n; k++) {
          RangeTo& r = ranges[k];
          Inst* d = bin(Op::Sub, v, icnst(r.lo, v->ty));
          Inst* ok = bin(Op::LeU, d, icnst((i64)((u64)r.hi - (u64)r.lo), v->ty));
          Block* nxt = k + 1 < ranges.n ? newBlock(false) : def;
          condbr(ok, r.tgt, nxt);
          if (k + 1 < ranges.n) {
            seal(nxt);
            cur = nxt;
          }
        }
      }
    }
    u32 tv = val && !dst && s->ty ? newTemp(ity(s->ty)) : 0;
    for (u32 k = 0; k < bodies.n; k++) {
      seal(bodies[k]);
      cur = bodies[k];
      for (const TempDtor& td : swTemps)
        emitDtor(td);
      if (dst) {
        if (s->cases[k].body->ty) {
          storeStmt(dst, s->cases[k].body, dstTy, dstAl);
          br(join);
        } else {
          stmt(s->cases[k].body);
        }
      } else if (val) {
        if (Inst* r = valueOf(s->cases[k].body)) {
          if (s->ty)
            writeVar(tv, cur, r);
          br(join);
        }
      } else {
        loops.push(LoopCtx{nullptr, join, nullptr, defers.n, scoped.n, tempDtors.n});
        stmt(s->cases[k].body);
        br(join);
        loops.pop();
      }
    }
    if (swDef) {
      seal(swDef);
      cur = swDef;
      for (const TempDtor& td : swTemps)
        emitDtor(td);
      br(join);
    }
    seal(join);
    cur = join;
    return val && !dst && s->ty ? readVar(tv, join) : nullptr;
  }

  void stmt(Stmt* s) {
    u32 mark = scoped.n;
    if (s->k != SK::Block)
      curLoc = s->loc;
    stmtOf(s);
    endSlots(mark, s->k != SK::Block);
    if (s->k == SK::Block)
      scoped.resize(mark);
  }
  void stmtOf(Stmt* s) {
    switch (s->k) {
    case SK::Let: {
      // a declarator list sema made of T a, b = f() (f one result)
      if (s->body.n && !s->e) {
        for (Stmt* v : s->body)
          stmt(v);
        break;
      }
      if (s->body.n) {
        // several from a call: its results in registers or its slot's
        // fields, '_' left out
        u32 tm = tempDtors.n;
        Vec<Inst*> vs;
        Inst* src = call(s->e, &vs);
        for (u32 k = 0; k < s->body.n; k++)
          if (Var* v = s->body[k]->var)
            bind(v, vs.n ? vs[k] : result(src, s->e->ty, k));
        runTempDtors(tm);
        break;
      }
      u32 tm = tempDtors.n;
      Var* v = s->var;
      if (v->mem) {
        varSlot(v);
        if (s->e && (s->e->k == EK::ArrayLit || s->e->k == EK::StructLit)) {
          storeLit(slotAddr(v), s->e, v->ty, f->slots[slotOf[v->id]].align);
        } else if (s->e && v->ty->kind == Type::Struct) {
          storeStruct(slotAddr(v), s->e, v->ty, f->slots[slotOf[v->id]].align);
        } else if (s->e) {
          Inst* val = rval(s->e);
          Inst* a = slotAddr(v);
          store(a, val, (u32)v->ty->size(), v->ty->vol, typeClass(v->ty));
        } else if (v->ty->kind == Type::Array || v->ty->kind == Type::Struct) {
          zeroMem(slotAddr(v), f->slots[slotOf[v->id]].size, v->ty->anyVol());
        } else {
          // a scalar: one zero of its type, like its other stores
          Inst* z = v->ty->isFloat() ? fcnst(0, ity(v->ty)) : icnst(0, ity(v->ty));
          store(slotAddr(v), z, (u32)v->ty->size(), v->ty->vol, typeClass(v->ty));
        }
      } else {
        Inst* val = s->e ? rval(s->e) : v->ty->isFloat() ? fcnst(0, ity(v->ty))
                                                         : icnst(0, ity(v->ty));
        writeVar(v->id, cur, val);
        dbgValue(v->id, val);
      }
      // the struct overlay: constructed, and destroyed when the block is left
      if (s->lhs)
        rval(s->lhs);
      if (s->else_) {
        if (v->id < dropFlag.n && dropFlag[v->id]) {
          writeVar(dropFlag[v->id] - 1, cur, cnst(1));
          defers.push(DeferEnt{s->else_, v, nullptr});
        } else {
          defers.push(DeferEnt{s->else_, nullptr, nullptr});
        }
      }
      runTempDtors(tm);
      break;
    }
    case SK::Assign: {
      u32 tm = tempDtors.n;
      if (s->list.n && s->op == T_ASSIGN) {
        if (s->e->ty->kind == Type::Struct) {
          Inst* src = addr(s->e);
          for (u32 k = s->list.n; k--;)
            copyMem(addr(s->list[k]), src, s->list[k]->ty, s->e->ty);
        } else {
          Inst* val = rval(s->e);
          for (u32 k = s->list.n; k--;) {
            Expr* l = s->list[k];
            if (l->k == EK::Name && !l->var->mem) {
              writeVar(l->var->id, cur, val);
              dbgValue(l->var->id, val);
            } else {
              store(addr(l), val, (u32)l->ty->size(), l->ty->vol, lvClass(l));
            }
          }
        }
        runTempDtors(tm);
        break;
      }
      if (s->list.n) {
        // the call first, then the targets in order; '_' (unchecked) discards
        Vec<Inst*> vs;
        Inst* src = call(s->e, &vs);
        for (u32 k = 0; k < s->list.n; k++) {
          Expr* t = s->list[k];
          if (!t->ty)
            continue;
          Inst* val = vs.n ? vs[k] : result(src, s->e->ty, k);
          if (t->k == EK::Name && !t->var->mem) {
            writeVar(t->var->id, cur, val);
            dbgValue(t->var->id, val);
          } else
            store(addr(t), val, (u32)t->ty->size(), t->ty->vol, lvClass(t));
        }
        runTempDtors(tm);
        break;
      }
      Expr* l = s->lhs;
      if (l->k == EK::Name && !l->var->mem) {
        Inst* val;
        if (s->op != T_EOF) {
          Inst* old = readVar(l->var->id, cur);
          Inst* r = rval(s->e);
          val = arith(s->op, old, r, l->ty);
        } else {
          val = rval(s->e);
        }
        writeVar(l->var->id, cur, val);
        dbgValue(l->var->id, val);
      } else if (l->ty->kind == Type::Struct) {
        if (l->k == EK::Name && s->e->k == EK::Move && l->var == s->e->a->var) {
          runTempDtors(tm);
          break;
        }
        Func* dtor = l->ty->sd->dtor;
        if (dtor) {
          u32 sl = newSlot(l->ty);
          Inst* tmp = slotAt(sl);
          storeStruct(tmp, s->e, l->ty, f->slots[sl].align);
          Inst* dst = addr(l);
          if (l->k == EK::Name && l->var->id < dropFlag.n && dropFlag[l->var->id]) {
            runGuardedDtor(l->var, dtor, nullptr);
            writeVar(dropFlag[l->var->id] - 1, cur, cnst(1));
          } else {
            emitDtor(TempDtor{dtor, dst});
          }
          copyMem(dst, tmp, l->ty, l->ty);
        } else {
          Inst* src = addr(s->e);
          copyMem(addr(l), src, l->ty, s->e->ty);
        }
      } else {
        Inst* a = addr(l);
        Inst* val;
        if (s->op != T_EOF) {
          Inst* old = load(a, l->ty, lvClass(l));
          Inst* r = rval(s->e);
          val = arith(s->op, old, r, l->ty);
        } else {
          val = rval(s->e);
        }
        store(a, val, (u32)l->ty->size(), l->ty->vol, lvClass(l));
      }
      runTempDtors(tm);
      break;
    }
    case SK::Expr: {
      u32 tm = tempDtors.n;
      if (s->e->ty && s->e->ty->plain()->kind == Type::Struct)
        addr(s->e);
      else
        rval(s->e);
      runTempDtors(tm);
      break;
    }
    case SK::If: {
      Block *th = newBlock(false), *el = s->else_ ? newBlock(false) : nullptr, *join = newBlock(false);
      branch(s->e, th, el ? el : join);
      seal(th);
      if (el)
        seal(el);
      cur = th;
      stmt(s->then_);
      br(join);
      if (el) {
        cur = el;
        stmt(s->else_);
        br(join);
      }
      seal(join);
      cur = join;
      break;
    }
    case SK::While: {
      Block *head = newBlock(false), *body = newBlock(false), *exit = newBlock(false);
      Block* step = s->else_ ? newBlock(false) : head;
      br(head);
      cur = head;
      branch(s->e, body, exit);
      seal(body);
      loops.push(LoopCtx{step, exit, s, defers.n, scoped.n, tempDtors.n});
      cur = body;
      stmt(s->then_);
      br(step);
      if (s->else_) {
        seal(step);
        cur = step;
        stmt(s->else_);
        br(head);
      }
      loops.pop();
      seal(head);
      seal(exit);
      cur = exit;
      break;
    }
    // inline for: the copies in order, continue goes to the next one
    case SK::Inline: {
      Block* exit = newBlock(false);
      for (u32 k = 0; k < s->body.n; k++) {
        Block* next = k + 1 < s->body.n ? newBlock(false) : exit;
        loops.push(LoopCtx{next, exit, s, defers.n, scoped.n, tempDtors.n});
        stmt(s->body[k]);
        br(next);
        loops.pop();
        // after the copy's blocks, which define what it uses
        toEnd(next);
        if (next != exit) {
          seal(next);
          cur = next;
        }
      }
      if (!s->body.n)
        br(exit);
      seal(exit);
      cur = exit;
      break;
    }
    // the result first, then the deferred statements
    case SK::Return: {
      u32 tm = tempDtors.n;
      // return a, b;: in their registers (a piece each), else into their
      // struct, returned like one
      if (s->list.n && !sigOf(fn).sret) {
        Vec<Inst*> vs;
        for (u32 k = 0; k < s->list.n; k++)
          vs.push(toAbi(rval(s->list[k]), fn->ret->sd->fields[k].ty));
        runTempDtors(tm);
        emitTempDtors(0);
        runDefers(0);
        Inst* r = emit(Op::Ret);
        r->ty = IT_VOID;
        for (Inst* v : vs)
          addArg(r, v);
        deadBlock();
        break;
      }
      if (s->list.n) {
        Inst* tmp = slotAt(newSlot(fn->ret));
        for (u32 k = 0; k < s->list.n; k++) {
          const Field& fl = fn->ret->sd->fields[k];
          Inst* v = rval(s->list[k]);
          store(fl.off ? bin(Op::Add, tmp, cnst((i64)fl.off)) : tmp, v, (u32)fl.ty->size(), false, typeClass(fl.ty));
        }
        runTempDtors(tm);
        emitTempDtors(0);
        runDefers(0);
        retPieces(tmp, fn->ret, fn->ret);
        deadBlock();
        break;
      }
      if (s->e && fn->ret->kind == Type::Struct && retCall(s->e)) {
        deadBlock();
        break;
      }
      if (s->e && fn->ret->kind == Type::Struct) {
        u32 sl = newSlot(fn->ret);
        Inst* tmp = slotAt(sl);
        storeStruct(tmp, s->e, fn->ret, f->slots[sl].align);
        runTempDtors(tm);
        emitTempDtors(0);
        runDefers(0);
        retPieces(tmp, fn->ret, fn->ret);
        deadBlock();
        break;
      }
      Inst* v = s->e ? toAbi(rval(s->e), fn->ret) : mainVoid ? cnst(0)
                                                             : nullptr;
      runTempDtors(tm);
      emitTempDtors(0);
      runDefers(0);
      Inst* r = emit(Op::Ret, v);
      r->ty = IT_VOID;
      deadBlock();
      break;
    }
    case SK::Switch: switchStmt(s); break;
    case SK::Break:
    case SK::Continue: {
      LoopCtx* c = &loops.back();
      if (s->then_)
        while (c->loop != s->then_)
          c--;
      else if (s->k == SK::Continue)
        while (!c->loop)
          c--;
      LoopCtx lc = *c;
      emitTempDtors(lc.tempDtors);
      runDefers(lc.defers);
      endSlots(lc.scoped);
      br(s->k == SK::Break ? lc.exit : lc.head);
      deadBlock();
      break;
    }
    case SK::Block: {
      u32 mark = defers.n;
      for (Stmt* b : s->body)
        stmt(b);
      runDefers(mark);
      defers.resize(mark);
      break;
    }
    case SK::Defer: defers.push(DeferEnt{s->then_, nullptr, nullptr}); break;
    // the runtime's call, which does not return
    case SK::Throw: {
      u32 tm = tempDtors.n;
      rval(s->e);
      tempDtors.resize(tm);
      Inst* r = emit(Op::Ret);
      r->ty = IT_VOID;
      r->imm = RET_NEVER;
      deadBlock();
      break;
    }
    case SK::Asm: {
      u32 tm = tempDtors.n;
      AsmStmt* a = s->asm_;
      u32 bi = M.asms.n;
      {
        AsmBlob& blob = M.asms.add();
        blob.vol = a->vol;
        blob.clobMem = a->clobMem;
        blob.clobCC = a->clobCC;
        for (const AsmCode& c : a->code) {
          u8 tmp[8];
          setN(tmp, c.val, c.bytes, M.bigEndian);
          for (u32 j = 0; j < c.bytes; j++)
            blob.bytes.push(tmp[j]);
        }
        for (const AsmOp& o : a->outs) {
          blob.outRegs.push(o.phys);
          blob.outTys.push(ity(o.e->ty));
        }
        for (const AsmOp& o : a->ins)
          blob.inRegs.push(o.phys);
        for (const AsmClob& c : a->clobs)
          if (c.name && std::string_view(S(c.name)) != "memory" && std::string_view(S(c.name)) != "cc")
            blob.clobRegs.push(c.phys);
      }
      Vec<Inst*> ins;
      for (const AsmOp& o : a->ins)
        ins.push(rval(o.e));
      Inst* ai = emit(Op::Asm);
      ai->imm = bi;
      ai->vol = a->vol;
      ai->ty = a->outs.n ? M.asms[bi].outTys[0] : (u8)IT_VOID;
      for (Inst* v : ins)
        addArg(ai, v);
      if (a->clobMem || a->vol) {
        memSync();
        mem.clear();
      }
      for (u32 k = 0; k < a->outs.n; k++) {
        Inst* val = ai;
        if (k) {
          val = emit(Op::CallRes, ai);
          val->imm = k;
          val->ty = M.asms[bi].outTys[k];
        }
        Expr* l = a->outs[k].e;
        val = norm(val, l->ty);
        if (l->k == EK::Name && !l->var->mem) {
          writeVar(l->var->id, cur, val);
          dbgValue(l->var->id, val);
        } else {
          store(addr(l), val, (u32)l->ty->size(), l->ty->vol, lvClass(l));
        }
      }
      runTempDtors(tm);
      break;
    }
    case SK::TypeSwitch: break;  // a Block after sema
    }
  }

  IRFunc* lowerFn(Func* fnc) {
    fn = fnc;
    f = M.A.make<IRFunc>();
    f->name = fn->name;
    f->loc = curLoc = fn->loc;
    f->index = fn->index;
    f->cConv = fn->cConv;
    f->nparams = fn->params.n;
    f->inlineHint = fn->inlineHint;
    f->exported = fn->pub;
    // main without a result exits with 0, also when a C runtime calls it
    mainVoid = fn->ret->kind == Type::Void && std::string_view(S(fn->name)) == "main";
    f->retVal = fn->ret->kind != Type::Void || mainVoid;
    f->retTy = mainVoid ? (u8)IT_W : ity(fn->ret);
    nvars = fn->vars.n;
    varTy.clear();
    for (Var* v : fn->vars)
      varTy.push(ity(v->ty));
    if (M.debug && fn->ret->kind != Type::Void)
      f->dbgRet = (i32)dbgType(fn->ret);
    if (M.debug)
      for (Var* v : fn->vars) {
        DbgVar& d = f->dbgVars.add();
        d.name = v->name;
        d.type = dbgType(v->ty);
        d.loc = v->loc;
        d.param = v->param;
      }
    slotOf.clear();
    scoped.clear();
    isVar.clear();
    slotOf.resize(nvars);
    loops.clear();
    defers.clear();
    tempDtors.clear();
    dropFlag.clear();
    dropFlag.resize(fn->vars.n);
    for (Var* v : fn->vars) {
      if (v->everMoved && v->ty->plain()->kind == Type::Struct && v->ty->plain()->sd->dtor) {
        u32 df = nvars++;
        varTy.push(IT_W);
        dropFlag[v->id] = df + 1;
      }
    }
    vnReset();
    ssaReset();
    mem.clear();
    memBlock = nullptr;
    cur = newBlock(true);
    // the parameters as the calling convention passes them
    AbiSig& sig = sigOf(fn);
    for (ArgLoc& l : sig.locs)
      f->abi.locs.push(l);
    for (ArgLoc& l : sig.rets)
      f->abi.rets.push(l);
    for (u32 x : sig.locFirst)
      f->abi.locFirst.push(x);
    if (sig.retPtr)
      f->abi.retTy.push(IT_W);
    for (const AbiPiece& p : sig.ret.pieces)
      f->abi.retTy.push(p.ty);
    f->abi.argStack = sig.argStack;
    f->abi.pop = sig.pop;
    Vec<Inst*> pargs;
    auto arg = [&](u8 ty) {
      Inst* a = emit(Op::Arg);
      a->imm = f->paramTy.n;
      a->ty = ty;
      f->paramTy.push(ty);
      return a;
    };
    sretPtr = sig.sret ? arg(IT_W) : nullptr;
    f->sret = sig.sret;
    for (AbiPart& p : sig.params)
      for (AbiPiece& x : p.pieces)
        pargs.push(arg(x.ty));
    f->nparams = f->paramTy.n;
    u32 q = 0;
    for (u32 k = 0; k < fn->params.n; k++) {
      Var* v = fn->params[k].var;
      const AbiPart& p = sig.params[k];
      if (v->ty->kind == Type::Struct) {
        varSlot(v);
        Inst* sa = slotAddr(v);
        if (p.indirect)
          copyMem(sa, pargs[q++], v->ty, v->ty);
        else
          for (const AbiPiece& x : p.pieces)
            storePiece(sa, pargs[q++], x);
        if (v->ty->sd->dtor) {
          if (v->id < dropFlag.n && dropFlag[v->id])
            writeVar(dropFlag[v->id] - 1, cur, cnst(1));
          defers.push(DeferEnt{nullptr, v, v->ty->sd->dtor});
        }
        continue;
      }
      Inst* a = pargs[q++];
      // conventions that extend narrow arguments deliver signed ones sign
      // extended from their width, unsigned ones zero extended (RV64: but
      // 32-bit ones sign extended)
      bool ext = v->ty->sign || M.abiExt == ABI_EXT_TYPE || v->ty->bits < 32;
      if (M.abiExt != ABI_EXT_NONE && v->ty->isInt() && ext && v->ty->bits <= 32 && a->ty == IT_W) {
        a->sign = v->ty->sign;
        a->size = (u8)(v->ty->bits / 8);
      }
      if (a->ty != ity(v->ty) && !half(v->ty))
        a = bits(a, ity(v->ty), p.pieces[0].size);
      a = fromAbi(a, v->ty);
      if (v->mem) {
        varSlot(v);
        Inst* sa = slotAddr(v);
        store(sa, a, (u32)v->ty->size(), v->ty->vol, typeClass(v->ty));
      } else {
        writeVar(v->id, cur, a);
        dbgValue(v->id, a);
      }
    }
    // the value ending the body of a function with a result is returned
    Inst* tail = nullptr;
    if (fn->ret->kind == Type::Struct && fn->body->tail) {
      // an aggregate ending the body is returned like with return
      Stmt* b = fn->body;
      Stmt* last = b->k == SK::Block ? b->body[b->body.n - 1] : b;
      if (last->k == SK::Expr && last->e->k == EK::Call && last->e->ty->sd->multi && !sigOf(fn).sret) {
        if (b->k == SK::Block)
          for (u32 k = 0; k + 1 < b->body.n; k++)
            stmt(b->body[k]);
        if (!cur->term())
          retCall(last->e);
      } else {
        u32 sl = newSlot(fn->ret);
        Inst* tmp = slotAt(sl);
        storeStmt(tmp, b, fn->ret, f->slots[sl].align);
        if (!cur->term()) {
          runDefers(0);
          retPieces(tmp, fn->ret, fn->ret);
        }
      }
      defers.clear();
      tempDtors.clear();
    } else if (fn->ret->kind != Type::Void && fn->body->tail) {
      tail = valueOf(fn->body);
    } else {
      stmt(fn->body);
    }
    if (fn->body->k == SK::Block && fn->body->end.line)
      curLoc = fn->body->end;
    if (tail && !cur->term()) {
      runDefers(0);
      Inst* r = emit(Op::Ret, toAbi(tail, fn->ret));
      r->ty = IT_VOID;
    }
    if (!cur->term()) {
      runDefers(0);
      Inst* r = mainVoid ? emit(Op::Ret, cnst(0)) : emit(Op::Ret);
      r->ty = IT_VOID;
      if (f->retVal && !mainVoid)
        r->imm = 1;  // missing return marker
    }
    irCleanup(f);
    for (Block* b : f->blocks) {
      Inst* t = b->term();
      if (t && t->op == Op::Ret && t->imm == 1)
        errorAt(fn->loc, "missing return at end of '%s'", S(fn->name));
    }
    return f;
  }
};

}  // namespace

void lowerModule(Module& m, IRModule& M) {
  Lower L(M, m);
  L.globals(m);
  Sym mainSym = strtab.intern("main");
  for (Func* fn : m.funcs) {
    M.funcs.push(L.lowerFn(fn));
    if (fn->name == mainSym) {
      M.mainIdx = fn->index;
      M.hasMain = true;
    }
  }
}
