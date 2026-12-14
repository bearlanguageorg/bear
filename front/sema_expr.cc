// rivr - expression and statement type checking
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sema.h"
#include "codegen/target.h"

// the result and parameter types of f, its parameters' variables
RIVR_NOINLINE void Sema::signature(Func* f) {
  if (f->sigState == 2)
    return;
  if (f->sigState == 1) {
    errorAt(f->loc, "signature of '%s' depends on itself", S(f->name));
    if (!f->ret)
      f->ret = types.terr;
    if (!f->ty)
      f->ty = types.terr;
    return;
  }
  f->sigState = 1;
  FileScope fs(curFile, f->loc.file);
  Func* outer = fn;
  u32 base = scopeBase, mark = scope.n;
  fn = f;
  scopeBase = mark;
  f->ret = f->retTe ? resolve(f->retTe)->plain() : types.tvoid;
  if (f->ret->kind == Type::Array) {
    errorAt(f->retTe->loc, "functions cannot return arrays, return a struct or pass a pointer");
    f->ret = types.terr;
  }
  if (f->ret->kind == Type::Struct)
    complete(f->ret);
  for (Param& p : f->params) {
    Type* t = resolve(p.te);
    if (t->kind == Type::Array) {
      errorAt(p.te->loc, "array parameters are not supported, pass a pointer or a struct");
      t = types.terr;
    }
    complete(t);
    p.var = newVar(p.name, p.loc, t, p.mut, true);
  }
  Vec<Type*> pts;
  for (Param& p : f->params)
    pts.push(p.var->ty->plain());
  f->ty = types.fn(f->ret->plain(), pts);
  popScope(mark);
  scopeBase = base;
  f->sigState = 2;
  bool seenDef = false;
  u32 self = f->member && f->member != MK_STATIC ? 1 : 0;
  fn = nullptr;
  for (u32 k = self; k < f->params.n; k++) {
    Param& p = f->params[k];
    if (p.def) {
      if (f->pack) {
        errorAt(p.def->loc, "variadic generic cannot have default arguments");
        continue;
      }
      seenDef = true;
      if (!bad(p.var->ty))
        same(p.def->loc, value(p.def, p.var->ty), p.var->ty);
    } else if (seenDef) {
      errorAt(p.loc, "default argument missing for parameter '%s'", S(p.name));
    }
  }
  fn = outer;
}

RIVR_NOINLINE void Sema::checkArity(const Loc& loc, const char* nm, const Func* f, u32 given, u32 self) {
  u32 req = reqParams(f) - self, mx = f->params.n - self;
  if (given >= req && given <= mx)
    return;
  if (req == mx)
    errorAt(loc, "'%s' takes %u argument%s, %u given", nm, mx, mx == 1 ? "" : "s", given);
  else
    errorAt(loc, "'%s' takes %u to %u arguments, %u given", nm, req, mx, given);
  noteAt(f->loc, "'%s' declared here", nm);
}

void Sema::checkArg(Expr* a, Type* pt) {
  Type* at = a->ty ? a->ty->plain() : value(a, pt);
  same(a->loc, at, pt);
  if (noCopy(pt) && !bad(at) && !isMoveVal(a))
    copied(a->loc, pt);
}

RIVR_NOINLINE void Sema::checkCallArgs(Func* f, Slice<Expr*>& args, u32 from, u32 paramOff) {
  for (u32 k = from; k < args.n; k++) {
    u32 pk = k + paramOff;
    if (pk >= f->params.n) {
      if (!args[k]->ty)
        expr(args[k], nullptr);
      continue;
    }
    checkArg(args[k], f->params[pk].var ? f->params[pk].var->ty : types.terr);
  }
  u32 have = args.n + paramOff;
  if (have >= reqParams(f) && have < f->params.n) {
    Vec<Expr*> v;
    for (Expr* a : args)
      v.push(a);
    for (u32 k = have; k < f->params.n; k++)
      v.push(f->params[k].def);
    args = m.A.slice(v);
  }
}

RIVR_NOINLINE void Sema::checkShift(Expr* amount, Type* t) {
  if (amount->k != EK::Int || !t->isInt())
    return;
  if (amount->neg && amount->ival)
    warnAt(W_SHIFT_COUNT, amount->loc, "shift count is negative");
  else if (amount->ival >= t->bits)
    warnAt(W_SHIFT_COUNT, amount->loc, "shift count %llu >= width of type '%s'",
           (unsigned long long)amount->ival, typeName(t));
}

void Sema::checkDivisor(Tok op, Expr* d) {
  if ((op == T_SLASH || op == T_PERCENT) && isZero(d))
    warnAt(W_DIVISION_BY_ZERO, d->loc, "%s by zero", op == T_SLASH ? "division" : "remainder");
}

// unsigned x < 0 and x >= 0 (also mirrored) do not depend on x
RIVR_NOINLINE void Sema::checkTautology(Expr* e, Type* t) {
  if (!t->isInt() || t->sign)
    return;
  const char* res = nullptr;
  if (isZero(e->b) && !isZero(e->a))
    res = e->op == T_LT ? "false" : e->op == T_GE ? "true"
                                                  : nullptr;
  else if (isZero(e->a) && !isZero(e->b))
    res = e->op == T_GT ? "false" : e->op == T_LE ? "true"
                                                  : nullptr;
  if (res)
    warnAt(W_TAUTOLOGICAL_COMPARE, e->loc, "comparison of unsigned expression %s 0 is always %s",
           tokName(isZero(e->b) ? e->op : e->op == T_GT ? T_LT
                                                        : T_GE),
           res);
}

Type* Sema::binary(Expr* e, Type* ex) {
  Tok op = e->op;
  if (op == T_ANDAND || op == T_OROR) {
    cond(e->a);
    Vec<u8> before = saveMoved();
    cond(e->b);
    joinMoved(before);
    return types.tbool;
  }
  // rotates take their count modulo the width, any count is valid
  bool rot = op == T_ROTL || op == T_ROTR;
  if (op == T_SHL || op == T_SHR || rot) {
    const char* what = rot ? "rotate" : "shift";
    Type* ta = value(e->a, ex);
    Type* tb = value(e->b, nullptr);
    if (!bad(tb) && !tb->isArith())
      errorAt(e->b->loc, "%s amount must be an integer", what);
    if (bad(ta))
      return ta;
    if (!ta->isArith()) {
      errorAt(e->a->loc, "%s of non-integer '%s'", what, typeName(ta));
      return types.terr;
    }
    if (!rot)
      checkShift(e->b, ta);
    return ta;
  }
  bool cmp = op == T_EQ || op == T_NE || op == T_LT || op == T_LE || op == T_GT || op == T_GE;
  Type* hint = cmp ? nullptr : ex;
  if ((!hint || !hint->isNum()) && isLit(e->a) && isLit(e->b) && hasFloatLit(e))
    hint = types.tf64;
  Type *ta, *tb;
  if (isLit(e->a) && !isLit(e->b)) {
    tb = value(e->b, hint);
    ta = value(e->a, tb);
  } else {
    ta = value(e->a, hint);
    tb = value(e->b, ta);
  }
  Type* fail = cmp ? types.tbool : types.terr;
  if (bad(ta) || bad(tb))
    return fail;
  if (!convertible(ta, tb) && !convertible(tb, ta)) {
    errorAt(e->loc, "mismatched operand types '%s' and '%s'", typeName(ta), typeName(tb));
    return fail;
  }
  if (cmp) {
    bool eq = op == T_EQ || op == T_NE;
    bool ok = (ta->isNum() && (eq || !isFlags(ta))) || ta->kind == Type::Ptr || ((ta->kind == Type::Bool || ta->kind == Type::Fn) && eq);
    if (!ok)
      errorAt(e->loc, isFlags(ta) ? "values of flags enum '%s' have no order" : "cannot compare values of type '%s'", typeName(ta));
    checkTautology(e, ta);
    return types.tbool;
  }
  if (ta->isFloat() && (op == T_PLUS || op == T_MINUS || op == T_STAR || op == T_SLASH))
    return ta;
  if (ta->isFloat()) {
    errorAt(e->loc, "operator '%s' is not defined for '%s'", tokName(op), typeName(ta));
    return types.terr;
  }
  if (isFlags(ta) && bitOp(op))
    return ta;
  if (!ta->isArith()) {
    errorAt(e->loc, "arithmetic on non-integer type '%s'", typeName(ta));
    return types.terr;
  }
  checkDivisor(op, e->b);
  return ta;
}

// a call of e->a, a value of type ft
RIVR_NOINLINE Type* Sema::callThrough(Expr* e, Type* ft) {
  if (bad(ft)) {
    for (Expr* a : e->args)
      expr(a, nullptr);
    return ft;
  }
  if (ft->kind != Type::Fn) {
    errorAt(e->a->loc, "call of '%s', not a function", typeName(ft));
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  if (e->args.n != ft->params.n)
    errorAt(e->loc, "'%s' takes %u argument%s, %u given", typeName(ft), ft->params.n, ft->params.n == 1 ? "" : "s", e->args.n);
  for (u32 k = 0; k < e->args.n; k++) {
    if (k >= ft->params.n) {
      expr(e->args[k], nullptr);
      continue;
    }
    checkArg(e->args[k], ft->params[k]);
  }
  return ft->elem;
}

bool Sema::isContextual(Expr* e) {
  return isLit(e) || e->k == EK::StructLit || isBitcast(e);
}

RIVR_NOINLINE bool Sema::litFits(Expr* e, Type* t) {
  t = t->plain();
  if (e->k == EK::Null)
    return t->kind == Type::Ptr || t->kind == Type::Fn;
  if (e->k == EK::StructLit)
    return t->kind == Type::Struct && !t->sd->multi;
  if (e->k == EK::Call && !e->a && e->sym == symBuiltin[BI_BITCAST])
    return t->isNum();
  if (hasFloatLit(e))
    return t->isFloat();
  if (t->isFloat())
    return true;
  if (isFlags(t) && isZero(e))
    return true;
  if (!t->isArith())
    return false;
  if (e->k == EK::Int) {
    u64 v = e->ival;
    if (t->sign) {
      u64 lim = 1ull << (t->bits - 1);
      if (e->neg ? v > lim : v >= lim)
        return false;
    } else {
      if (e->neg && v)
        return false;
      if (t->bits < 64 && (v >> t->bits))
        return false;
    }
  }
  return true;
}

bool Sema::litDefaultMatches(Expr* e, Type* t) {
  t = t->plain();
  if (hasFloatLit(e))
    return t == types.tf64;
  if (e->k == EK::Int || e->k == EK::SizeOf || (isLit(e) && e->k != EK::Null))
    return t == types.ti64;
  return false;
}

Func* Sema::resolveOverload(Vec<Func*>& cands, Slice<Expr*> args, const Loc& loc, const char* name) {
  if (cands.n == 1)
    return cands[0];
  Vec<Func*> byArity;
  for (Func* c : cands) {
    signature(c);
    u32 self = c->member && c->member != MK_STATIC ? 1 : 0;
    u32 req = reqParams(c) - self, mx = c->params.n - self;
    if (args.n >= req && args.n <= mx)
      byArity.push(c);
  }
  if (byArity.n == 1)
    return byArity[0];
  if (!byArity.n) {
    for (Expr* a : args)
      expr(a, nullptr);
    errorAt(loc, "no overload of '%s' takes %u argument%s", name, args.n, args.n == 1 ? "" : "s");
    for (Func* c : cands)
      noteAt(c->loc, "candidate '%s' declared here", name);
    return nullptr;
  }
  Vec<Type*> argTys;
  argTys.resize(args.n);
  bool anyErr = false;
  for (u32 k = 0; k < args.n; k++) {
    if (isContextual(args[k]))
      argTys[k] = nullptr;
    else {
      argTys[k] = value(args[k], nullptr);
      anyErr |= bad(argTys[k]);
    }
  }
  if (anyErr)
    return nullptr;
  Vec<Func*> matches;
  for (Func* c : byArity) {
    u32 self = c->member && c->member != MK_STATIC ? 1 : 0;
    bool ok = true;
    for (u32 k = 0; k < args.n && ok; k++) {
      Type* pt = c->params[k + self].var ? c->params[k + self].var->ty->plain() : types.terr;
      if (argTys[k])
        ok = convertible(argTys[k], pt);
      else
        ok = litFits(args[k], pt);
    }
    if (ok)
      matches.push(c);
  }
  if (matches.n == 1)
    return matches[0];
  // prefer candidates that match arguments more closely (exact > derived-to-base > other)
  if (matches.n > 1) {
    auto rank = [&](Func* c, u32 k) -> int {
      u32 self = c->member && c->member != MK_STATIC ? 1 : 0;
      Type* pt = c->params[k + self].var ? c->params[k + self].var->ty->plain() : types.terr;
      if (argTys[k]) {
        Type* at = argTys[k]->plain();
        if (at == pt)
          return 0;
        if (at->kind == Type::Ptr && pt->kind == Type::Ptr && at->elem->plain()->kind == Type::Struct &&
            pt->elem->plain()->kind == Type::Struct) {
          int d = 1;
          for (StructDecl* b = at->elem->plain()->sd->base; b; b = b->base, d++)
            if (b == pt->elem->plain()->sd)
              return d * 2 + (pt->elem->vol != at->elem->vol ? 1 : 0);
        }
        return 1000;
      }
      return litDefaultMatches(args[k], pt) ? 0 : 1;
    };
    Vec<Func*> best;
    for (u32 i = 0; i < matches.n; i++) {
      bool dominated = false;
      for (u32 j = 0; j < matches.n && !dominated; j++) {
        if (i == j)
          continue;
        bool jNoWorse = true, jBetter = false;
        for (u32 k = 0; k < args.n; k++) {
          int ri = rank(matches[i], k), rj = rank(matches[j], k);
          if (rj > ri) {
            jNoWorse = false;
            break;
          }
          if (rj < ri)
            jBetter = true;
        }
        if (jNoWorse && jBetter)
          dominated = true;
      }
      if (!dominated)
        best.push(matches[i]);
    }
    if (best.n == 1)
      return best[0];
    errorAt(loc, "ambiguous call to '%s'", name);
    for (Func* c : matches)
      noteAt(c->loc, "candidate '%s' declared here", name);
    return nullptr;
  }
  for (u32 k = 0; k < args.n; k++)
    if (!argTys[k])
      expr(args[k], nullptr);
  errorAt(loc, "no matching overload for '%s'", name);
  for (Func* c : byArity)
    noteAt(c->loc, "candidate '%s' declared here", name);
  return nullptr;
}

RIVR_NOINLINE Func* Sema::resolveCtor(StructDecl* d, Slice<Expr*> args, const Loc& loc) {
  Vec<Func*> cs;
  for (Func* cf : d->funcs)
    if (cf->member == MK_CTOR) {
      signature(cf);
      if (args.n + 1 >= reqParams(cf) && args.n + 1 <= cf->params.n)
        cs.push(cf);
    }
  if (!cs.n) {
    errorAt(loc, "'%s' has no constructor with %u argument%s", S(d->name), args.n, args.n == 1 ? "" : "s");
    for (Expr* a : args)
      expr(a, nullptr);
    return nullptr;
  }
  Func* c = resolveOverload(cs, args, loc, S(d->name));
  if (c && !access(d, c->mpub))
    denied(loc, d, "constructor", d->name);
  return c;
}

RIVR_NOINLINE Type* Sema::ctorCall(Expr* e, StructDecl* d) {
  complete(d->ty);
  if (!hasCtors(d)) {
    errorAt(e->loc, "'%s' has no constructor", S(d->name));
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  Func* c = resolveCtor(d, e->args, e->loc);
  if (!c)
    return types.terr;
  if (needsDtor(d)) {
    if (!access(d, d->dtor->mpub))
      denied(e->loc, d, "destructor", d->name);
    d->dtor->used = true;
  }
  signature(c);
  if (c != fn)
    c->used = true;
  checkCallArgs(c, e->args, 0, 1);
  e->k = EK::Ctor;
  e->fn = c;
  return d->ty;
}

Type* Sema::call(Expr* e, Type* ex) {
  if (!e->a && e->fn)
    return resolvedCall(e, 0);
  if (!e->a && e->ctorBase) {
    Vec<Func*> cs;
    ctorsOf(e->ctorBase, cs);
    Slice<Expr*> uargs{e->args.p + 1, e->args.n - 1};
    Func* c = resolveOverload(cs, uargs, e->loc, S(e->ctorBase->name));
    if (!c)
      return types.tvoid;
    if (!c->mpub)
      errorAt(e->loc, "the constructor of '%s' is private", S(e->ctorBase->name));
    e->fn = c;
    return resolvedCall(e, 0);
  }
  if (!e->a && e->targs.n) {
    if (Generic* g = visible(genBySym, e->sym))
      if (g->isStruct) {
        StructDecl* d = instStruct(e->sym, e->targs, e->loc);
        if (!d) {
          for (Expr* a : e->args)
            expr(a, nullptr);
          return types.terr;
        }
        return ctorCall(e, d);
      }
    e->fn = instFn(e->sym, e->targs, e->loc);
    if (e->fn)
      return resolvedCall(e, 0);
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  if (e->a && e->a->k == EK::Field)
    return memberCall(e);
  if (e->a)
    return callValue(e);
  // in a member function its struct's member functions come first
  if (fn && fn->owner && !lookupLocal(e->sym))
    if (memberFn(fn->owner, e->sym)) {
      Expr* fe = mkExpr(EK::Field, e->loc);
      fe->sym = e->sym;
      if (fn->member == MK_STATIC) {
        fe->a = mkExpr(EK::Name, e->loc);
        fe->a->sym = fn->owner->name;
      } else {
        fe->a = mkExpr(EK::Name, e->loc);
        fe->a->sym = symThis;
      }
      e->a = fe;
      return memberCall(e);
    }
  // and a field of a function type is called through: this.f(args)
  if (fn && fn->owner && fn->member != MK_STATIC && !lookupLocal(e->sym) && fieldIn(fn->owner, e->sym)) {
    Expr* fe = mkExpr(EK::Field, e->loc);
    fe->sym = e->sym;
    fe->a = mkExpr(EK::Name, e->loc);
    fe->a->sym = symThis;
    e->a = fe;
    return memberCall(e);
  }
  // a variable of a function type is called through
  if (Var* v = lookup(e->sym))
    if (v->ty->plain()->kind == Type::Fn || !defined(e->sym)) {
      Expr* n = m.A.make<Expr>();
      n->k = EK::Name;
      n->loc = e->loc;
      n->sym = e->sym;
      e->a = n;
      return callValue(e);
    }
  u8 bi = e->sym < builtinBySym.n ? builtinBySym[e->sym] : 0;
  if (bi && !defined(e->sym)) {
    if (bi == BI_SYSCALL) {
      // an imported function named by a string takes any number
      if (e->args.n < 1 || (e->args.n > 7 && e->args[0]->k != EK::Str))
        errorAt(e->loc, "syscall takes 1 to 7 arguments");
      // an imported function's arguments may be floats too
      bool imp = e->args.n && e->args[0]->k == EK::Str;
      for (Expr* a : e->args) {
        Type* t = value(a, types.ti64);
        if (!bad(t) && !t->isInt() && t->kind != Type::Ptr && t->kind != Type::Bool && !(imp && t->isFloat() && t->bits >= 32))
          errorAt(a->loc, "invalid syscall argument type '%s'", typeName(t));
      }
      e->builtin = BI_SYSCALL;
      return types.ti64;
    }
    if (bi == BI_BITCAST)
      return bitcast(e, ex);
    if (bi == BI_BUILD_ERROR)
      return buildError(e);
    // the stack pointer, an address of this code, the register stack (usize), the frame table
    if (bi >= BI_STACK_POINTER && bi <= BI_REGISTER_STACK) {
      if (e->args.n)
        errorAt(e->loc, "'%s' takes no arguments", S(e->sym));
      e->builtin = bi;
      return bi == BI_EH_FRAME ? types.ptr(types.tu8) : types.tusize;
    }
    if (bi >= BI_SQRT && bi <= BI_FROUND)
      return builtin(e, (Builtin)bi, ex);
  }
  Func* f = nullptr;
  Func* first = e->sym < fnBySym.n ? fnBySym[e->sym] : nullptr;
  if (first && !first->nextSame && (first->loc.file == curFile || first->pub)) {
    f = first;
  } else {
    Vec<Func*> cands;
    visibleFns(e->sym, cands);
    if (!cands.n) {
      if (StructDecl* d = visible(structBySym, e->sym))
        return ctorCall(e, d);
      if (Generic* g = visible(genBySym, e->sym))
        if (!g->isStruct)
          return inferredCall(e, g);
    }
    if (!cands.n) {
      errorAt(e->loc, "undefined function '%s'", S(e->sym));
      for (Expr* a : e->args)
        expr(a, nullptr);
      return types.terr;
    }
    f = resolveOverload(cands, e->args, e->loc, S(e->sym));
    if (!f)
      return types.terr;
  }
  signature(f);
  if (f != fn)
    f->used = true;
  checkArity(e->loc, S(f->name), f, e->args.n, 0);
  checkCallArgs(f, e->args);
  e->fn = f;
  return f->ret;
}

// sqrt and fma of floats, abs, min and max of numbers, bit/multiply/crc
// builtins of integers: the operands of one type (literals take the
// others' or the context's), which is the result's
Type* Sema::builtin(Expr* e, Builtin k, Type* ex) {
  if (k == BI_PREFETCH)
    return prefetch(e);
  static const u32 arity[] = {0, 0, 1, 1, 2, 2, 3, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 1, 2};
  static const char* const names[] = {"", "", "sqrt", "abs", "min", "max", "fma", "clz", "ctz", "popcount",
                                      "bswap", "bitrev", "umulh", "smulh", "clmul", "clmulh", "crc32", "crc32c",
                                      "prefetch", "fround"};
  if (e->args.n != arity[k]) {
    errorAt(e->loc, "'%s' takes %u argument%s, %u given", names[k], arity[k], arity[k] == 1 ? "" : "s", e->args.n);
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  if (k == BI_FROUND)
    return fround(e);
  if (k == BI_CRC32 || k == BI_CRC32C)
    return crc32(e, k);
  // the first operand that is no literal gives the type
  Type* t = nullptr;
  for (Expr* a : e->args)
    if (!isLit(a)) {
      t = value(a, nullptr);
      break;
    }
  if (!t) {
    Type* def = (k == BI_SQRT || k == BI_FMA)                        ? types.tf64
                : (k == BI_UMULH || k == BI_CLMUL || k == BI_CLMULH) ? types.tu64
                : (k == BI_SMULH)                                    ? types.ti64
                                                                     : nullptr;
    if (ex && !bad(ex) && (ex->plain()->isInt() || ex->plain()->isFloat()))
      def = ex->plain();
    t = value(e->args[0], def);
  }
  for (Expr* a : e->args)
    if (!a->ty)
      same(a->loc, value(a, t), t);
    else if (a->ty != t)
      same(a->loc, a->ty, t);
  if (bad(t))
    return t;
  t = t->plain();
  // f16: sqrt through f32 is exact, fma is not (yet)
  bool fl = t->isFloat() && (t->bits == 32 || t->bits == 64), half = t->isFloat() && t->bits == 16;
  bool ok = false;
  switch (k) {
  case BI_CLZ:
  case BI_CTZ:
  case BI_POPCOUNT:
  case BI_BITREV: ok = t->isInt(); break;
  case BI_BSWAP: ok = t->isInt() && (t->bits == 16 || t->bits == 32 || t->bits == 64); break;
  case BI_UMULH:
  case BI_CLMUL:
  case BI_CLMULH: ok = t->isInt() && !t->sign && (t->bits == 32 || t->bits == 64); break;
  case BI_SMULH: ok = t->isInt() && t->sign && (t->bits == 32 || t->bits == 64); break;
  case BI_FMA: ok = fl; break;
  case BI_SQRT: ok = fl || half; break;
  default: ok = fl || half || t->isArith(); break;
  }
  if (!ok) {
    errorAt(e->loc, "'%s' of '%s'", names[k], typeName(t));
    return types.terr;
  }
  e->builtin = (u8)k;
  return t;
}

RIVR_NOINLINE Type* Sema::crc32(Expr* e, Builtin k) {
  Type* ct = value(e->args[0], types.tu32);
  if (!bad(ct))
    same(e->args[0]->loc, ct, types.tu32);
  Type* vt = value(e->args[1], isLit(e->args[1]) ? types.tu32 : nullptr);
  if (bad(ct) || bad(vt))
    return types.terr;
  vt = vt->plain();
  if (!vt->isInt() || vt->sign || (vt->bits != 8 && vt->bits != 16 && vt->bits != 32 && vt->bits != 64)) {
    errorAt(e->args[1]->loc, "'%s' of '%s'", S(e->sym), typeName(vt));
    return types.terr;
  }
  e->builtin = (u8)k;
  return types.tu32;
}

RIVR_NOINLINE Type* Sema::prefetch(Expr* e) {
  if (e->args.n < 1 || e->args.n > 2) {
    errorAt(e->loc, "'prefetch' takes 1 or 2 arguments, %u given", e->args.n);
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  Type* pt = value(e->args[0], nullptr);
  if (!bad(pt) && pt->plain()->kind != Type::Ptr)
    errorAt(e->args[0]->loc, "'prefetch' of '%s', not a pointer", typeName(pt));
  if (e->args.n == 2) {
    Type* m = value(e->args[1], types.ti32);
    CVal c;
    if (!bad(m) && (!m->plain()->isInt() || !eval(e->args[1], c) || c.addr || c.v > 1))
      errorAt(e->args[1]->loc, "'prefetch' needs a constant mode 0 (read) or 1 (write)");
  }
  e->builtin = BI_PREFETCH;
  return types.tvoid;
}

// fround(x, mode): x rounded to an integral value of its float type, the
// mode a constant FRoundMode (0 trunc, 1 floor, 2 ceil, 3 round, 4 rint)
RIVR_NOINLINE Type* Sema::fround(Expr* e) {
  Type* t = value(e->args[0], isLit(e->args[0]) ? types.tf64 : nullptr);
  Type* m = value(e->args[1], types.ti32);
  if (bad(t) || bad(m))
    return types.terr;
  t = t->plain();
  CVal c;
  if (!t->isFloat() || (t->bits != 32 && t->bits != 64)) {
    errorAt(e->loc, "'fround' of '%s'", typeName(t));
    return types.terr;
  }
  if (!m->plain()->isInt() || !eval(e->args[1], c) || c.addr || c.v > 4) {
    errorAt(e->args[1]->loc, "'fround' needs a constant mode from 0 to 4");
    return types.terr;
  }
  e->builtin = BI_FROUND;
  return t;
}

// the bits of a number as the number type of the same size its context
// expects; a literal operand is the unsigned integer or float of that size
RIVR_NOINLINE Type* Sema::bitcast(Expr* e, Type* ex) {
  if (e->args.n != 1) {
    errorAt(e->loc, "'bitcast' takes 1 argument, %u given", e->args.n);
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  Expr* a = e->args[0];
  Type* to = ex ? ex->plain() : nullptr;
  if (!to || !(to->isArith() || to->isFloat())) {
    expr(a, nullptr);
    if (!to || !bad(to))
      errorAt(e->loc, "'bitcast' needs a number type from its context");
    return types.terr;
  }
  u64 n = to->size();
  Type* lit = nullptr;
  if (isLit(a))
    lit = hasFloatLit(a) ? (n == 2 ? types.tf16 : n == 4 ? types.tf32
                                                         : types.tf64)
          : n == 4       ? types.tu32
          : n == 8       ? types.tu64
          : n == 2       ? types.tu16
                         : types.tu8;
  Type* from = value(a, lit);
  if (bad(from))
    return from;
  if (!(from->isArith() || from->isFloat())) {
    errorAt(a->loc, "'bitcast' of '%s', not a number", typeName(from));
    return types.terr;
  }
  if (from->size() != n) {
    errorAt(e->loc, "'bitcast' of '%s' (%u bytes) to '%s' (%u bytes)", typeName(from), (u32)from->size(), typeName(to), (u32)n);
    return types.terr;
  }
  e->builtin = BI_BITCAST;
  return to;
}

// build_error(x, "message"): an error where x is a constant after the
// optimizations and the call reachable (Linux's BUILD_BUG_ON and Rust
// build_error!, GCC's error attribute); nothing at run time
RIVR_NOINLINE Type* Sema::buildError(Expr* e) {
  if (e->args.n != 2 || e->args[1]->k != EK::Str) {
    errorAt(e->loc, "'build_error' takes an integer and a message string literal");
    for (Expr* a : e->args)
      expr(a, nullptr);
    return types.terr;
  }
  Type* t = value(e->args[0], nullptr);
  if (!bad(t) && !t->isInt() && t->kind != Type::Bool)
    errorAt(e->args[0]->loc, "'build_error' of '%s', not an integer", typeName(t));
  expr(e->args[1], nullptr);
  e->builtin = BI_BUILD_ERROR;
  return types.tvoid;
}

bool Sema::castable(Type* from, Type* to) {
  bool fi = from->isInt() || from->kind == Type::Bool;
  if (to->isInt() && fi)
    return true;
  if ((to->isFloat() && from->isNum()) || (from->isFloat() && to->isNum()))
    return true;
  if (to->kind == Type::Ptr && from->kind == Type::Ptr)
    return true;
  // function addresses: to and from pointers, words, other function types
  bool tf = to->kind == Type::Fn, ff = from->kind == Type::Fn;
  if ((tf || ff) && (to->kind == Type::Ptr || from->kind == Type::Ptr || tf == ff))
    return true;
  if ((tf && from->isInt() && from->bits == types.ptrBytes * 8) || (ff && to->isInt() && to->bits == types.ptrBytes * 8))
    return true;
  if (to->kind == Type::Ptr && from->isInt() && from->bits == types.ptrBytes * 8)
    return true;
  if (from->kind == Type::Ptr && to->isInt() && to->bits == types.ptrBytes * 8)
    return true;
  return from->plain() == to->plain();
}

Var* Sema::name(Expr* e) {
  Var* v = lookup(e->sym);
  if (!v) {
    if (findFn(e->sym))
      errorAt(e->loc, "function '%s' used as a value", S(e->sym));
    else if (fn && fn->pack == e->sym)
      errorAt(e->loc, "the pack '%s' is no value: 'inline for (auto a : %s)', or '...%s' in a call", S(e->sym), S(e->sym), S(e->sym));
    else
      errorAt(e->loc, "undefined name '%s'", S(e->sym));
  }
  e->var = v;
  return v;
}

Type* Sema::index(Expr* e, Type* bt) {
  Type* t = types.terr;
  if (bt->kind == Type::Array) {
    if (!isPlace(e->a))
      errorAt(e->a->loc, "indexed array is not a place");
    t = bt->elem;
  } else if (bt->kind == Type::Ptr) {
    t = bt->elem;
  } else if (!bad(bt)) {
    errorAt(e->loc, "cannot index type '%s'", typeName(bt));
  }
  Type* it = value(e->b, nullptr);
  if (!bad(it) && !it->isArith())
    errorAt(e->b->loc, "index must be an integer");
  if (bt->kind == Type::Array && e->b->k == EK::Int && (e->b->neg || e->b->ival >= bt->len))
    errorAt(e->b->loc, "index out of bounds for '%s'", typeName(bt));
  return t;
}

RIVR_NOINLINE Type* Sema::expr(Expr* e, Type* ex) {
  Type* t = types.terr;
  switch (e->k) {
  case EK::Int: t = litType(e, ex); break;
  case EK::Float: t = floatLitType(e, ex); break;
  case EK::Bool: t = types.tbool; break;
  case EK::Str: t = types.ptr(types.tu8); break;
  // the null pointer of the expected pointer or function type
  case EK::Null:
    if (ex && (ex->plain()->kind == Type::Ptr || ex->plain()->kind == Type::Fn))
      t = ex->plain();
    else
      errorAt(e->loc, "null needs a pointer or function type from its context");
    break;
  case EK::Name:
    if (e->targs.n) {
      if ((e->fn = instFn(e->sym, e->targs, e->loc))) {
        if (e->fn != fn)
          e->fn->used = true;
        t = e->fn->ty;
      }
      break;
    }
    if (int r = implicitField(e)) {
      if (r == 1)
        t = field(e, expr(e->a, nullptr));
      break;
    }
    // a function as a value is its address
    if (!lookup(e->sym) && findFn(e->sym)) {
      Vec<Func*> cands;
      visibleFns(e->sym, cands);
      Func* f = cands.n == 1 ? cands[0] : nullptr;
      if (!f && ex && ex->plain()->kind == Type::Fn) {
        Type* want = ex->plain();
        for (Func* c : cands) {
          signature(c);
          if (c->ty == want) {
            f = c;
            break;
          }
        }
      }
      if (!f) {
        errorAt(e->loc, "ambiguous reference to overloaded function '%s'", S(e->sym));
        for (Func* c : cands)
          noteAt(c->loc, "candidate '%s' declared here", S(e->sym));
        break;
      }
      e->fn = f;
      signature(e->fn);
      if (e->fn != fn)
        e->fn->used = true;
      t = e->fn->ty;
      break;
    }
    if (Var* v = name(e)) {
      if (moveState(v) != 0)
        errorAt(e->loc, "use of moved variable '%s'", S(v->name));
      v->read = true;
      t = v->ty;
    }
    break;
  case EK::Unary:
    if (e->op == T_BANG) {
      cond(e->a);
      t = types.tbool;
    } else {
      t = value(e->a, ex);
      if (bad(t))
        break;
      if (t->isFloat() && e->op == T_MINUS)
        break;
      if (!t->isArith() && !(isFlags(t) && e->op == T_TILDE)) {
        errorAt(e->loc, "'%s' needs an integer operand", tokName(e->op));
        t = types.terr;
      } else if (e->op == T_MINUS && !t->sign)
        errorAt(e->loc, "cannot negate unsigned type '%s'", typeName(t));
    }
    break;
  case EK::Binary: t = binary(e, ex); break;
  case EK::Call:
    t = call(e, ex);
    if (isMulti(t) && !e->multiOk) {
      if (e->fn)
        errorAt(e->loc, "'%s' returns several values '%s': take them in a declaration or assignment, 'a, b = f()'", S(e->fn->name), typeName(t));
      else
        errorAt(e->loc, "the call returns several values '%s': take them in a declaration or assignment, 'a, b = f()'", typeName(t));
      t = types.terr;
    }
    break;
  case EK::Index: t = index(e, expr(e->a, nullptr)); break;
  case EK::Deref: {
    Type* pt = value(e->a, nullptr);
    if (pt->kind == Type::Ptr)
      t = pt->elem;
    else if (!bad(pt))
      errorAt(e->loc, "dereference of non-pointer '%s'", typeName(pt));
    break;
  }
  case EK::AddrOf: {
    Type* at = expr(e->a, nullptr);
    if (!isPlace(e->a))
      errorAt(e->loc, "cannot take the address of this expression");
    else if (e->a->k == EK::Name && e->a->var)
      e->a->var->mem = true;
    t = types.ptr(at);
    break;
  }
  case EK::Move: {
    if (e->a->k != EK::Name || e->a->targs.n) {
      errorAt(e->loc, "'move' requires a local variable");
      expr(e->a, nullptr);
      break;
    }
    Var* v = name(e->a);
    if (!v)
      break;
    if (v->global) {
      errorAt(e->loc, "cannot move global variable '%s'", S(v->name));
    } else if (!v->mut) {
      errorAt(e->loc, "cannot move const '%s'", S(v->name));
      noteAt(v->loc, "'%s' declared here", S(v->name));
    } else if (moveState(v) != 0) {
      errorAt(e->loc, "use of moved variable '%s'", S(v->name));
    } else {
      v->read = true;
      v->everMoved = true;
      setMoveState(v, 1);
    }
    e->a->ty = v->ty;
    t = v->ty;
    break;
  }
  case EK::Cast: {
    t = resolve(e->te);
    Type* from = value(e->a, nullptr);
    if (!bad(t) && !bad(from) && !castable(from, t))
      errorAt(e->loc, "cannot cast '%s' to '%s'", typeName(from), typeName(t));
    break;
  }
  case EK::If:
  case EK::Block:
  case EK::Switch:
    // { x } for a struct: a literal of one value
    if (e->k == EK::Block && ex && ex->plain()->kind == Type::Struct && e->st->body.n == 1 && e->st->tail &&
        e->st->body[0]->k == SK::Expr) {
      Stmt* st = e->st;
      e->st = nullptr;
      e->k = EK::StructLit;
      e->args = Slice<Expr*>{&st->body[0]->e, 1};
      t = structLit(e, ex);
      break;
    }
    if (!fn) {
      errorAt(e->loc, "a global's initializer must be a constant expression");
      break;
    }
    t = valueOf(e->st, ex);
    if (!t) {
      errorAt(e->loc, "expression never produces a value");
      t = types.terr;
    }
    if (noCopy(t) && !isMoveVal(e)) {
      copied(e->loc, t);
      t = types.terr;
    }
    break;
  case EK::Field:
    // Enum.Item, unless a variable has the enum's name
    if (e->a->k == EK::Name && !lookup(e->a->sym) && visible(enumBySym, e->a->sym)) {
      t = enumItem(e, visible(enumBySym, e->a->sym));
      break;
    }
    t = field(e, expr(e->a, nullptr));
    break;
  // a size, alignment or array length, of a type or of a variable
  // expression's type (never evaluated), is an untyped integer literal
  case EK::SizeOf: {
    // a lone name is a type if it names one, else a variable or field
    Sym n = e->te ? e->te->name : 0;
    if (!e->a && e->te->k == TypeExpr::Name && !e->te->params.n && !named(n) &&
        (lookup(n) || (fn && fn->owner && fieldIn(fn->owner, n)))) {
      e->a = mkExpr(EK::Name, e->te->loc);
      e->a->sym = n;
    }
    if (e->a && !varPath(e->a)) {
      errorAt(e->a->loc, "the operand of '%s' is a type or a variable, its fields and elements", tokName(e->op));
      break;
    }
    Type* st = e->a ? expr(e->a, nullptr) : resolve(e->te);
    if (bad(st))
      break;
    complete(st);
    if (e->op == T_COUNTOF && st->plain()->kind != Type::Array) {
      errorAt(e->loc, "countof needs an array, not '%s'", typeName(st));
      break;
    }
    e->k = EK::Int;
    e->neg = false;
    e->ival = e->op == T_SIZEOF ? st->size() : e->op == T_ALIGNOF ? st->align()
                                                                  : st->plain()->len;
    e->a = nullptr;
    t = litType(e, ex);
    break;
  }
  case EK::Addr: t = e->ty; break;
  case EK::ArrayLit:
    if (!ex || ex->kind != Type::Array) {
      if (!ex || !bad(ex))
        errorAt(e->loc, "an array literal needs an array type from its declaration");
      for (Expr* x : e->args)
        expr(x, nullptr);
      break;
    }
    if (e->args.n > ex->len)
      errorAt(e->loc, "%u elements for '%s'", e->args.n, typeName(ex));
    for (Expr* x : e->args)
      same(x->loc, init(x, ex->elem), ex->elem);
    t = ex;
    break;
  case EK::StructLit: t = structLit(e, ex); break;
  case EK::Ctor: t = e->ty; break;
  }
  e->ty = t;
  return t;
}

// the results of a call taken apart by n targets, null if it has not
// that many
Type* Sema::results(Expr* e, u32 n, Type* t) {
  if (e->k == EK::Call)
    e->multiOk = true;
  if (!t)
    t = value(e, nullptr);
  if (bad(t))
    return nullptr;
  if (!isMulti(t)) {
    errorAt(e->loc, "%u targets for one value of '%s'", n, typeName(t));
    return nullptr;
  }
  if (t->params.n != n) {
    errorAt(e->loc, "%u targets for the %u results '%s'", n, t->params.n, typeName(t));
    return nullptr;
  }
  return t;
}

// assignment target: the variable or array written to is not read
RIVR_NOINLINE Type* Sema::lvalue(Expr* l) {
  if (l->k == EK::Name)
    if (int r = implicitField(l))
      return l->ty = r == 1 ? field(l, expr(l->a, nullptr)) : types.terr;
  if (l->k == EK::Name) {
    Var* v = name(l);
    if (v)
      v->written = true;
    return l->ty = v ? v->ty : types.terr;
  }
  if (l->k == EK::Index) {
    Expr* b = l->a;
    bool arr = b->k == EK::Index || b->k == EK::Field ||
               (b->k == EK::Name && lookup(b->sym) && lookup(b->sym)->ty->plain()->kind == Type::Array);
    Type* bt = arr ? lvalue(b) : expr(b, nullptr);
    if (arr && bt->plain()->kind == Type::Ptr)
      if (Var* v = rootVar(b))
        v->read = true;
    return l->ty = index(l, bt);
  }
  // a field of a struct variable writes the variable, through a pointer not
  if (l->k == EK::Field) {
    Expr* b = l->a;
    bool val = b->k == EK::Field || b->k == EK::Index ||
               (b->k == EK::Name && lookup(b->sym) && lookup(b->sym)->ty->plain()->kind == Type::Struct);
    Type* bt = val ? lvalue(b) : expr(b, nullptr);
    if (val && bt->plain()->kind == Type::Ptr)
      if (Var* v = rootVar(b))
        v->read = true;
    return l->ty = field(l, bt);
  }
  return expr(l, nullptr);
}

Var* Sema::rootVar(Expr* l) {
  while ((l->k == EK::Index || l->k == EK::Field) && l->a->ty &&
         (l->a->ty->plain()->kind == Type::Array || l->a->ty->plain()->kind == Type::Struct))
    l = l->a;
  return l->k == EK::Name ? l->var : nullptr;
}

bool Sema::isMoveValStmt(Stmt* s) {
  if (!s)
    return false;
  switch (s->k) {
  case SK::Expr: return isMoveVal(s->e);
  case SK::Block: return s->tail && isMoveValStmt(s->body[s->body.n - 1]);
  case SK::If:
    return s->else_ && (terminates(s->then_) || isMoveValStmt(s->then_)) &&
           (terminates(s->else_) || isMoveValStmt(s->else_));
  case SK::Switch:
    for (Case& c : s->cases)
      if (!terminates(c.body) && !isMoveValStmt(c.body))
        return false;
    return true;
  default: return false;
  }
}

RIVR_NOINLINE bool Sema::isMoveVal(Expr* e) {
  if (!e)
    return false;
  switch (e->k) {
  case EK::Move:
  case EK::Ctor:
  case EK::Call: return true;
  case EK::Block:
  case EK::If:
  case EK::Switch: return isMoveValStmt(e->st);
  default: return false;
  }
}

Var* Sema::localAddrStmt(Stmt* s) {
  if (!s)
    return nullptr;
  switch (s->k) {
  case SK::Expr: return localAddr(s->e);
  case SK::Block: return s->tail ? localAddrStmt(s->body[s->body.n - 1]) : nullptr;
  case SK::If:
    if (Var* v = localAddrStmt(s->then_))
      return v;
    return localAddrStmt(s->else_);
  case SK::Switch:
    for (Case& c : s->cases)
      if (Var* v = localAddrStmt(c.body))
        return v;
    return nullptr;
  default: return nullptr;
  }
}

Var* Sema::localAddr(Expr* e) {
  if (!e)
    return nullptr;
  switch (e->k) {
  case EK::AddrOf: {
    Expr* a = e->a;
    while (a) {
      if ((a->k == EK::Index || a->k == EK::Field) && a->a->ty) {
        Type* bt = a->a->ty->plain();
        if (bt->kind == Type::Array || bt->kind == Type::Struct) {
          a = a->a;
          continue;
        }
        if (bt->kind == Type::Ptr)
          return localAddr(a->a);
      } else if (a->k == EK::Deref) {
        return localAddr(a->a);
      }
      break;
    }
    return a && a->k == EK::Name && a->var && !a->var->global ? a->var : nullptr;
  }
  case EK::Name: return e->var && !e->var->global ? e->var->localTarget : nullptr;
  case EK::Move: return localAddr(e->a);
  case EK::Cast:
    if (e->ty && (e->ty->plain()->kind == Type::Ptr || e->ty->plain()->isInt()))
      return localAddr(e->a);
    return nullptr;
  case EK::Binary:
    if (e->ty && e->ty->plain()->kind == Type::Ptr) {
      if (Var* v = localAddr(e->a))
        return v;
      return localAddr(e->b);
    }
    return nullptr;
  case EK::StructLit:
    for (Expr* a : e->args)
      if (Var* v = localAddr(a))
        return v;
    return nullptr;
  case EK::Ctor:
    for (Expr* a : e->args)
      if (Var* v = localAddr(a))
        return v;
    return nullptr;
  case EK::Block:
  case EK::If:
  case EK::Switch: return localAddrStmt(e->st);
  default: return nullptr;
  }
}

int Sema::escapesThrough(Expr* l) {
  if (!l)
    return 0;
  if (Var* rv = rootVar(l))
    return rv->global ? 1 : 0;
  Expr* p = l;
  while (p)
    if (p->k == EK::Deref)
      p = p->a;
    else if ((p->k == EK::Field || p->k == EK::Index) && p->a->ty)
      p = p->a;
    else
      break;
  if (p && p->k == EK::Name && p->var) {
    if (p->var->param)
      return 2;
    if (p->var->global)
      return 1;
  }
  return 0;
}

RIVR_NOINLINE void Sema::assignable(Expr* l) {
  switch (l->k) {
  case EK::Name:
    if (l->var && !l->var->mut) {
      l->var->written = false;
      errorAt(l->loc, "cannot assign to const '%s'", S(l->var->name));
      noteAt(l->var->loc, "'%s' declared here", S(l->var->name));
    }
    break;
  case EK::Index:
    if (l->a->ty && l->a->ty->plain()->kind == Type::Array)
      assignable(l->a);
    else if (l->a->k == EK::AddrOf)
      assignable(l->a->a);
    break;
  case EK::Field:
    if (l->a->ty && l->a->ty->plain()->kind == Type::Struct)
      assignable(l->a);
    else if (l->a->k == EK::AddrOf)
      assignable(l->a->a);
    break;
  case EK::Deref:
    if (l->a->k == EK::AddrOf)
      assignable(l->a->a);
    break;
  default: errorAt(l->loc, "invalid assignment target");
  }
}

Var* Sema::newVar(Sym nm, const Loc& l, Type* t, bool mut, bool param) {
  if (warnEnabled(W_SHADOW))
    if (Var* prev = lookupLocal(nm)) {
      warnAt(W_SHADOW, l, "declaration of '%s' shadows a previous local", S(nm));
      noteAt(prev->loc, "previous declaration is here");
    }
  Var* v = m.A.make<Var>();
  v->name = nm;
  v->loc = l;
  v->ty = t;
  v->mut = mut;
  v->param = param;
  v->mem = t->kind == Type::Array || t->kind == Type::Struct || t->vol;
  v->id = fn->vars.n;
  fn->vars.push(v);
  pushScope(nm, v);
  return v;
}

// control never reaches the statement following s (not taken so for an
// inline switch's case, the others may continue)
RIVR_NOINLINE bool Sema::terminates(Stmt* s) {
  switch (s->k) {
  case SK::Return:
  case SK::Throw:
  case SK::Break:
  case SK::Continue: return true;
  case SK::Block:
    if (s->op == T_INLINE)
      return false;
    for (Stmt* b : s->body)
      if (terminates(b))
        return true;
    return false;
  case SK::If: return s->else_ && terminates(s->then_) && terminates(s->else_);
  // every way through, the default included, ends without a break out
  case SK::Switch: {
    bool def = false;
    for (Case& c : s->cases) {
      def |= !c.labels.n;
      if (!terminates(c.body) || breaksOut(c.body))
        return false;
    }
    return def;
  }
  default: return false;
  }
}

static bool breaksOutExpr(Expr* e) {
  if (!e)
    return false;
  switch (e->k) {
  case EK::Block:
  case EK::If: return Sema::breaksOut(e->st);
  case EK::Switch: return breaksOutExpr(e->st->e);
  case EK::Unary:
  case EK::Deref:
  case EK::AddrOf:
  case EK::Cast:
  case EK::Field:
  case EK::Move: return breaksOutExpr(e->a);
  case EK::Binary:
  case EK::Index: return breaksOutExpr(e->a) || breaksOutExpr(e->b);
  case EK::Call:
    if (breaksOutExpr(e->a))
      return true;
    for (Expr* a : e->args)
      if (breaksOutExpr(a))
        return true;
    return false;
  case EK::ArrayLit:
  case EK::StructLit:
  case EK::Ctor:
    for (Expr* a : e->args)
      if (breaksOutExpr(a))
        return true;
    return false;
  default: return false;
  }
}

// a break in s leaves the switch s is in (not one of a nested loop or switch)
bool Sema::breaksOut(Stmt* s) {
  switch (s->k) {
  case SK::Break: return !s->name;
  case SK::Block:
    for (Stmt* b : s->body)
      if (breaksOut(b))
        return true;
    return false;
  case SK::If: return breaksOutExpr(s->e) || breaksOut(s->then_) || (s->else_ && breaksOut(s->else_));
  case SK::Switch:
  case SK::While: return breaksOutExpr(s->e);
  case SK::Let:
    if (breaksOutExpr(s->e))
      return true;
    for (Stmt* b : s->body)
      if (breaksOut(b))
        return true;
    return false;
  case SK::Assign:
    if (breaksOutExpr(s->lhs) || breaksOutExpr(s->e))
      return true;
    for (Expr* l : s->list)
      if (breaksOutExpr(l))
        return true;
    return false;
  case SK::Return:
    if (breaksOutExpr(s->e))
      return true;
    for (Expr* x : s->list)
      if (breaksOutExpr(x))
        return true;
    return false;
  case SK::Expr:
  case SK::Throw: return breaksOutExpr(s->e);
  default: return false;
  }
}

// the value expression ending a block, if it is a plain expression
Expr* Sema::tailExpr(Stmt* s) {
  if (s->k == SK::Expr)
    return s->e;
  if (s->k == SK::Block && s->tail)
    return tailExpr(s->body[s->body.n - 1]);
  return nullptr;
}

Loc Sema::tailLoc(Stmt* s) {
  Expr* e = tailExpr(s);
  return e ? e->loc : s->loc;
}

// statements of a block; with val, the type of its value, or null when
// control never reaches its end
Type* Sema::block(Stmt* s, bool val, Type* ex) {
  u32 mark = scope.n, dmark = defers.n;
  bool dead = false, warned = false;
  Type* t = nullptr;
  for (u32 k = 0; k < s->body.n; k++) {
    Stmt* b = s->body[k];
    if (dead && !warned) {
      warnAt(W_UNREACHABLE_CODE, b->loc, "code will never be executed");
      warned = true;
    }
    if (val && s->tail && k + 1 == s->body.n)
      t = valueOf(b, ex);
    else
      stmt(b);
    dead |= terminates(b);
  }
  if (!dead && !deferDepth)
    runDeferMoves(dmark);
  defers.resize(dmark);
  popScope(mark);
  if (val && !s->tail && !dead) {
    errorAt(s->end.line ? s->end : s->loc, "block has no value, its last statement ends with ';' or is not an expression");
    t = types.terr;
  }
  return t;
}

// type of a valued Block, If or tail expression, null if it diverges
RIVR_NOINLINE Type* Sema::valueOf(Stmt* s, Type* ex) {
  Type* t = types.terr;
  switch (s->k) {
  case SK::Expr:
    // a function's results from a call ending its body
    if (isMulti(ex) && s->e->k == EK::Call)
      s->e->multiOk = true;
    t = value(s->e, ex);
    break;
  case SK::Block: t = block(s, true, ex); break;
  case SK::Switch: t = switchStmt(s, true, ex); break;
  case SK::If: {
    cond(s->e);
    if (!s->else_) {
      valueOf(s->then_, ex);
      errorAt(s->loc, "'if' used as a value needs an 'else'");
      break;
    }
    // an untyped literal branch takes the type of the other one
    Expr *te = tailExpr(s->then_), *ee = tailExpr(s->else_);
    Vec<u8> before = saveMoved();
    Type *tt, *et;
    if (te && isContextual(te) && !(ee && isContextual(ee))) {
      et = valueOf(s->else_, ex);
      Vec<u8> afterElse = saveMoved();
      restoreMoved(before);
      tt = valueOf(s->then_, et ? et : ex);
      bool td = terminates(s->then_), ed = terminates(s->else_);
      joinIfMoved(afterElse, ed, td);
    } else {
      tt = valueOf(s->then_, ex);
      Vec<u8> afterThen = saveMoved();
      restoreMoved(before);
      et = valueOf(s->else_, tt ? tt : ex);
      bool td = terminates(s->then_), ed = terminates(s->else_);
      joinIfMoved(afterThen, td, ed);
    }
    t = tt ? tt : et;
    if (tt && et) {
      if (!convertible(et, tt) && convertible(tt, et))
        t = et;
      else
        same(tailLoc(s->else_), et, tt);
    }
    break;
  }
  default: fatal("internal: statement has no value");
  }
  s->ty = t;
  return t;
}

// a declaration of one name; typed: its initializer's type, checked already
void Sema::let(Stmt* s, Type* typed) {
  Type* t = s->te ? resolveDecl(s->te, s->e) : nullptr;
  u32 mark = errorCount();
  if (s->e) {
    Type* it = typed ? typed : init(s->e, t);
    if (t)
      same(s->e->loc, it, t);
    else
      t = it;
    if (noCopy(t) && !bad(it) && !isMoveVal(s->e))
      copied(s->e->loc, t);
  } else {
    if (!s->ctor && !s->mut)
      errorAt(s->loc, "'const' needs an initializer");
    if (!t) {
      errorAt(s->loc, "'auto' needs an initializer");
      t = types.terr;
    }
  }
  s->var = newVar(s->name, s->loc, t, s->mut, false);
  if (s->e)
    s->var->localTarget = localAddr(s->e);
  // a const scalar of a constant initializer is a named constant, folded
  CVal c;
  cfail = false;
  if (!s->mut && s->e && !typed && errorCount() == mark && (t->isNum() || t->kind == Type::Bool) && !t->vol &&
      eval(s->e, c) && !c.addr) {
    fold(s->e, c);
    s->var->value = s->e;
  }
  lifetime(s, t);
}

RIVR_NOINLINE void Sema::setMoveState(Var* v, u8 st) {
  if (deferDepth || !v || v->global)
    return;
  if (!st && v->id >= moved.n)
    return;
  if (v->id >= moved.n)
    moved.resize(v->id + 1);
  moved[v->id] = st;
}

RIVR_NOINLINE Vec<u8> Sema::saveMoved() const {
  Vec<u8> r;
  r.resize(moved.n);
  for (u32 k = 0; k < moved.n; k++)
    r[k] = moved[k];
  return r;
}

RIVR_NOINLINE void Sema::restoreMoved(const Vec<u8>& s) {
  moved.resize(s.n);
  for (u32 k = 0; k < s.n; k++)
    moved[k] = s[k];
}

void Sema::joinMoved(const Vec<u8>& other) {
  bool init = true;
  joinMovedInto(moved, other, init);
}

RIVR_NOINLINE void Sema::joinMovedInto(Vec<u8>& dst, const Vec<u8>& src, bool& init) {
  if (!init) {
    dst.resize(src.n);
    for (u32 k = 0; k < src.n; k++)
      dst[k] = src[k];
    init = true;
    return;
  }
  u32 n = dst.n > src.n ? dst.n : src.n;
  dst.resize(n);
  for (u32 k = 0; k < n; k++) {
    u8 a = dst[k], b = k < src.n ? src[k] : 0;
    dst[k] = a == b ? a : (u8)2;
  }
}

void Sema::joinIfMoved(const Vec<u8>& first, bool firstDead, bool secondDead) {
  if (!firstDead && secondDead)
    restoreMoved(first);
  else if (!firstDead && !secondDead)
    joinMoved(first);
}

void Sema::finishSwitchMoved(const Vec<u8>& before, const Vec<u8>& joined, bool anyLive, bool exhaustive) {
  if (!anyLive)
    restoreMoved(before);
  else {
    restoreMoved(joined);
    if (!exhaustive)
      joinMoved(before);
  }
}

// move-state pass for deferred statements, run at scope exit in LIFO order
RIVR_NOINLINE void Sema::checkMovesExpr(Expr* e) {
  if (!e)
    return;
  switch (e->k) {
  case EK::Name:
    if (e->var && moveState(e->var) != 0)
      errorAt(e->loc, "use of moved variable '%s'", S(e->var->name));
    break;
  case EK::Move:
    if (e->a && e->a->k == EK::Name && e->a->var && !e->a->var->global && e->a->var->mut) {
      if (moveState(e->a->var) != 0)
        errorAt(e->loc, "use of moved variable '%s'", S(e->a->var->name));
      else
        setMoveState(e->a->var, 1);
    }
    break;
  case EK::Unary:
  case EK::Deref:
  case EK::AddrOf:
  case EK::Cast:
  case EK::Field: checkMovesExpr(e->a); break;
  case EK::Binary:
    checkMovesExpr(e->a);
    if (e->op == T_ANDAND || e->op == T_OROR) {
      Vec<u8> before = saveMoved();
      checkMovesExpr(e->b);
      joinMoved(before);
    } else
      checkMovesExpr(e->b);
    break;
  case EK::Index:
    checkMovesExpr(e->a);
    checkMovesExpr(e->b);
    break;
  case EK::Call:
    checkMovesExpr(e->a);
    for (Expr* a : e->args)
      checkMovesExpr(a);
    break;
  case EK::ArrayLit:
  case EK::StructLit:
  case EK::Ctor:
    for (Expr* a : e->args)
      checkMovesExpr(a);
    break;
  case EK::If:
  case EK::Block:
  case EK::Switch: checkMovesStmt(e->st); break;
  default: break;
  }
}

void Sema::checkMovesLval(Expr* l) {
  if (!l)
    return;
  switch (l->k) {
  case EK::Deref: checkMovesExpr(l->a); break;
  case EK::Index:
    checkMovesLval(l->a);
    checkMovesExpr(l->b);
    break;
  case EK::Field: checkMovesLval(l->a); break;
  default: break;
  }
}

static bool hasWhile(const Vec<Sema::LoopState*>& bs) {
  for (const Sema::LoopState* l : bs)
    if (l->stmt && l->stmt->k == SK::While)
      return true;
  return false;
}

RIVR_NOINLINE void Sema::checkMovesStmt(Stmt* s) {
  if (!s)
    return;
  switch (s->k) {
  case SK::Let:
    if (!s->ctor && s->body.n) {
      checkMovesExpr(s->e);
      for (Stmt* v : s->body)
        checkMovesStmt(v);
    } else {
      checkMovesExpr(s->e);
      checkMovesExpr(s->lhs);
      if (s->var && !s->var->global) {
        setMoveState(s->var, 0);
        if (hasWhile(breakStack))
          moveLocals.push(s->var->id);
      }
    }
    break;
  case SK::Assign:
    if (s->list.n && s->op == T_ASSIGN) {
      for (Expr* l : s->list) {
        checkMovesLval(l);
        if (l->k != EK::Name)
          if (Var* v = rootVar(l))
            if (moveState(v) != 0)
              errorAt(l->loc, "use of moved variable '%s'", S(v->name));
      }
      checkMovesExpr(s->e);
      for (Expr* l : s->list)
        if (l->k == EK::Name && l->var && !l->var->global)
          setMoveState(l->var, 0);
    } else if (s->list.n) {
      checkMovesExpr(s->e);
      for (Expr* l : s->list) {
        checkMovesLval(l);
        if (l->k != EK::Name)
          if (Var* v = rootVar(l))
            if (moveState(v) != 0)
              errorAt(l->loc, "use of moved variable '%s'", S(v->name));
        if (l->k == EK::Name && l->var && !l->var->global)
          setMoveState(l->var, 0);
      }
    } else {
      checkMovesLval(s->lhs);
      if (s->op != T_EOF || s->lhs->k != EK::Name)
        if (Var* v = rootVar(s->lhs))
          if (moveState(v) != 0)
            errorAt(s->lhs->loc, "use of moved variable '%s'", S(v->name));
      checkMovesExpr(s->e);
      if (s->lhs->k == EK::Name && s->op == T_EOF && s->lhs->var && !s->lhs->var->global)
        setMoveState(s->lhs->var, 0);
    }
    break;
  case SK::Expr:
  case SK::Throw: checkMovesExpr(s->e); break;
  case SK::If: {
    checkMovesExpr(s->e);
    Vec<u8> before = saveMoved();
    checkMovesStmt(s->then_);
    bool td = terminates(s->then_);
    if (s->else_) {
      Vec<u8> afterThen = saveMoved();
      restoreMoved(before);
      checkMovesStmt(s->else_);
      joinIfMoved(afterThen, td, terminates(s->else_));
    } else
      joinIfMoved(before, false, td);
    break;
  }
  case SK::While: {
    Vec<u8> before = saveMoved();
    checkMovesExpr(s->e);
    Vec<u8> afterCond = saveMoved();
    u32 lmark = moveLocals.n;
    LoopState ls;
    ls.stmt = s;
    ls.defers = defers.n;
    breakStack.push(&ls);
    checkMovesStmt(s->then_);
    breakStack.pop();
    bool bodyFalls = !terminates(s->then_);
    bool hasNext = false;
    Vec<u8> nextIter;
    if (bodyFalls)
      joinMovedInto(nextIter, moved, hasNext);
    if (ls.hasCont)
      joinMovedInto(nextIter, ls.contMoved, hasNext);
    for (u32 k = lmark; k < moveLocals.n; k++) {
      u32 id = moveLocals[k];
      if (id < nextIter.n)
        nextIter[id] = 0;
      if (id < ls.breakMoved.n)
        ls.breakMoved[id] = 0;
    }
    if (s->else_) {
      if (hasNext) {
        restoreMoved(nextIter);
        checkMovesStmt(s->else_);
        nextIter = saveMoved();
      } else {
        checkMovesStmt(s->else_);
      }
    }
    if (hasNext) {
      u32 lim = fn->vars.n < nextIter.n ? fn->vars.n : nextIter.n;
      for (u32 k = 0; k < lim; k++) {
        Var* v = fn->vars[k];
        if ((k < before.n ? before[k] : 0) == 0 && nextIter[k] != 0)
          errorAt(s->loc, "variable '%s' moved in loop", S(v->name));
      }
    }
    restoreMoved(afterCond);
    if (hasNext)
      joinMoved(nextIter);
    if (ls.hasBreak)
      joinMoved(ls.breakMoved);
    if (!hasWhile(breakStack))
      moveLocals.resize(lmark);
    break;
  }
  case SK::Inline: {
    LoopState ls;
    ls.stmt = s;
    ls.defers = defers.n;
    breakStack.push(&ls);
    for (Stmt* c : s->body)
      checkMovesStmt(c);
    breakStack.pop();
    if (ls.hasBreak)
      joinMoved(ls.breakMoved);
    break;
  }
  case SK::Switch: {
    checkMovesExpr(s->e);
    Vec<u8> before = saveMoved(), joined;
    bool anyLive = false;
    LoopState sw;
    sw.defers = defers.n;
    breakStack.push(&sw);
    for (Case& c : s->cases) {
      restoreMoved(before);
      checkMovesStmt(c.body);
      if (!terminates(c.body))
        joinMovedInto(joined, moved, anyLive);
    }
    breakStack.pop();
    if (sw.hasBreak)
      joinMovedInto(joined, sw.breakMoved, anyLive);
    finishSwitchMoved(before, joined, anyLive, s->exhaustive);
    break;
  }
  case SK::Break:
  case SK::Continue: {
    LoopState* target = nullptr;
    if (s->name) {
      for (u32 k = breakStack.n; k-- > 0;)
        if (breakStack[k]->stmt && breakStack[k]->stmt->name == s->name) {
          target = breakStack[k];
          break;
        }
    } else if (s->k == SK::Break) {
      if (breakStack.n)
        target = breakStack.back();
    } else {
      for (u32 k = breakStack.n; k-- > 0;)
        if (breakStack[k]->stmt) {
          target = breakStack[k];
          break;
        }
    }
    if (target) {
      Vec<u8> saved = saveMoved();
      runDeferMoves(target->defers);
      if (s->k == SK::Break)
        joinMovedInto(target->breakMoved, moved, target->hasBreak);
      else
        joinMovedInto(target->contMoved, moved, target->hasCont);
      restoreMoved(saved);
    }
    break;
  }
  case SK::Block: {
    u32 dmark = defers.n;
    bool dead = false;
    for (Stmt* b : s->body) {
      checkMovesStmt(b);
      dead |= terminates(b);
    }
    if (!dead)
      runDeferMoves(dmark);
    defers.resize(dmark);
    for (Stmt* b : s->body)
      if (b->k == SK::Let) {
        if (!b->ctor && b->body.n)
          for (Stmt* v : b->body)
            setMoveState(v->var, 0);
        else
          setMoveState(b->var, 0);
      }
    break;
  }
  case SK::Defer: defers.push(s->then_); break;
  case SK::Asm:
    for (const AsmOp& o : s->asm_->ins)
      checkMovesExpr(o.e);
    for (const AsmOp& o : s->asm_->outs) {
      checkMovesLval(o.e);
      if (o.e->k != EK::Name)
        if (Var* v = rootVar(o.e))
          if (moveState(v) != 0)
            errorAt(o.e->loc, "use of moved variable '%s'", S(v->name));
      if (o.e->k == EK::Name && o.e->var && !o.e->var->global)
        setMoveState(o.e->var, 0);
    }
    break;
  default: break;
  }
}

void Sema::runDeferMoves(u32 to) {
  for (u32 k = defers.n; k-- > to;) {
    Vec<LoopState*> outer;
    for (LoopState* l : breakStack)
      outer.push(l);
    breakStack.clear();
    u32 dmark = defers.n;
    checkMovesStmt(defers[k]);
    if (defers.n > dmark) {
      if (!terminates(defers[k]))
        runDeferMoves(dmark);
      defers.resize(dmark);
    }
    for (LoopState* l : outer)
      breakStack.push(l);
  }
}

RIVR_NOINLINE void Sema::stmt(Stmt* s) {
  switch (s->k) {
  // several from a call: each its result's type, or the one declared
  case SK::Let:
    if (!s->ctor && s->body.n) {
      Type *rt, *shared = nullptr;
      if (s->te) {
        // T a, b = f(): its results, or one for the last of a declarator list
        shared = resolve(s->te);
        s->e->multiOk = true;
        Type* it = value(s->e, shared);
        if (!isMulti(it)) {
          s->e->multiOk = false;
          Stmt* last = s->body[s->body.n - 1];
          last->e = s->e;
          s->e = nullptr;
          bool mut = s->body[0]->mut;
          for (Stmt* v : s->body) {
            v->te = s->te;
            v->mut = mut;
            let(v, v == last ? it : nullptr);
          }
          break;
        }
        rt = results(s->e, s->body.n, it);
      } else
        rt = results(s->e, s->body.n);
      bool bareMut = shared != nullptr;
      if (!bareMut && !s->body[0]->te && !s->body[0]->mut) {
        bareMut = true;
        for (u32 k = 1; k < s->body.n; k++)
          if (s->body[k]->te || !s->body[k]->mut)
            bareMut = false;
      }
      for (u32 k = 0; k < s->body.n; k++) {
        Stmt* v = s->body[k];
        if (v->name == symDiscard && !v->te)
          continue;
        Type* t = rt ? rt->params[k] : types.terr;
        if (shared) {
          if (rt)
            same(v->loc, t, shared);
          t = shared;
        } else if (v->te) {
          Type* dt = resolve(v->te);
          if (rt)
            same(v->loc, t, dt);
          t = dt;
        }
        if (bareMut)
          v->mut = s->body[0]->mut;
        v->var = newVar(v->name, v->loc, t, v->mut, false);
        v->var->written = true;
      }
      break;
    }
    let(s, nullptr);
    break;
  case SK::Assign:
    if (s->list.n && s->op == T_ASSIGN) {
      Type* last = nullptr;
      for (u32 k = 0; k < s->list.n; k++) {
        Expr* l = s->list[k];
        Type* lt = lvalue(l);
        assignable(l);
        if (l->k != EK::Name) {
          if (Var* v = rootVar(l))
            if (moveState(v) != 0)
              errorAt(l->loc, "use of moved variable '%s'", S(v->name));
        }
        if (lt->kind == Type::Array) {
          errorAt(l->loc, "cannot assign whole arrays");
          lt = types.terr;
        }
        if (noCopy(lt))
          copied(l->loc, lt);
        last = lt;
      }
      Type* rt = value(s->e, last && !bad(last) ? last : nullptr);
      Var* esc = localAddr(s->e);
      for (u32 k = 0; k < s->list.n; k++) {
        if (s->list[k]->ty->kind != Type::Array)
          same(s->list[k]->loc, rt, s->list[k]->ty);
        if (esc) {
          int ek = escapesThrough(s->list[k]);
          if (ek == 2)
            errorAt(s->e->loc, "address of local variable '%s' escapes through assignment", S(esc->name));
          else if (ek == 1 && fn->name != symMain)
            warnAt(W_DANGLING, s->e->loc, "address of local variable '%s' stored in global", S(esc->name));
        }
        if (s->list[k]->k == EK::Name && s->list[k]->var && !s->list[k]->var->global) {
          setMoveState(s->list[k]->var, 0);
          s->list[k]->var->localTarget = esc;
        }
      }
      break;
    } else if (s->list.n) {
      Type* rt = results(s->e, s->list.n);
      for (u32 k = 0; k < s->list.n; k++) {
        Expr* l = s->list[k];
        if (discard(l) && !lookup(symDiscard))
          continue;
        Type* lt = lvalue(l);
        assignable(l);
        if (l->k != EK::Name) {
          if (Var* v = rootVar(l))
            if (moveState(v) != 0)
              errorAt(l->loc, "use of moved variable '%s'", S(v->name));
        }
        if (rt)
          same(l->loc, rt->params[k], lt);
        if (l->k == EK::Name && l->var && !l->var->global) {
          setMoveState(l->var, 0);
          l->var->localTarget = nullptr;
        }
      }
      break;
    } else {
      Type* lt = lvalue(s->lhs);
      assignable(s->lhs);
      if (s->op != T_EOF || s->lhs->k != EK::Name) {
        if (Var* v = rootVar(s->lhs)) {
          if (moveState(v) != 0)
            errorAt(s->lhs->loc, "use of moved variable '%s'", S(v->name));
          if (s->op != T_EOF)
            v->read = true;
        }
      }
      if (lt->kind == Type::Array) {
        errorAt(s->lhs->loc, "cannot assign whole arrays");
        lt = types.terr;
      }
      bool rot = s->op == T_ROTL || s->op == T_ROTR;
      if (s->op == T_SHL || s->op == T_SHR || rot) {
        Type* rt = value(s->e, nullptr);
        if ((!bad(lt) && !lt->isArith()) || (!bad(rt) && !rt->isArith()))
          errorAt(s->loc, "%s needs integer operands", rot ? "rotate" : "shift");
        if (!rot)
          checkShift(s->e, lt);
      } else {
        Type* rt = value(s->e, bad(lt) ? nullptr : lt);
        same(s->e->loc, rt, lt);
        if (noCopy(lt) && !bad(rt) && !isMoveVal(s->e))
          copied(s->e->loc, lt);
        bool fop = s->op == T_PLUS || s->op == T_MINUS || s->op == T_STAR || s->op == T_SLASH;
        if (s->op != T_EOF && !bad(lt) && !lt->isArith() && !(lt->isFloat() && fop) && !(isFlags(lt) && bitOp(s->op)))
          errorAt(s->loc, "compound assignment '%s=' on '%s'", tokName(s->op), typeName(lt));
        if (lt->isInt())
          checkDivisor(s->op, s->e);
      }
      Var* esc = localAddr(s->e);
      if (esc) {
        int ek = escapesThrough(s->lhs);
        if (ek == 2)
          errorAt(s->e->loc, "address of local variable '%s' escapes through assignment", S(esc->name));
        else if (ek == 1 && fn->name != symMain)
          warnAt(W_DANGLING, s->e->loc, "address of local variable '%s' stored in global", S(esc->name));
      }
      if (s->lhs->k == EK::Name && s->op == T_EOF && s->lhs->var && !s->lhs->var->global) {
        setMoveState(s->lhs->var, 0);
        s->lhs->var->localTarget = esc;
      }
      break;
    }
  case SK::Expr:
    if (s->e->k == EK::Call) {
      s->e->multiOk = true;
      expr(s->e, nullptr);
    } else {
      value(s->e, nullptr);
      warnAt(W_UNUSED_VALUE, s->e->loc, "expression result unused");
    }
    break;
  case SK::If: {
    cond(s->e);
    Vec<u8> before = saveMoved();
    stmt(s->then_);
    bool td = terminates(s->then_);
    if (s->else_) {
      Vec<u8> afterThen = saveMoved();
      restoreMoved(before);
      stmt(s->else_);
      joinIfMoved(afterThen, td, terminates(s->else_));
    } else
      joinIfMoved(before, false, td);
    break;
  }
  case SK::While: {
    u32 outerVars = fn->vars.n;
    Vec<u8> before = saveMoved();
    cond(s->e);
    Vec<u8> afterCond = saveMoved();
    LoopState ls;
    ls.stmt = s;
    ls.defers = defers.n;
    loopBody(s, s->then_, &ls);
    bool bodyFalls = !terminates(s->then_);
    bool hasNext = false;
    Vec<u8> nextIter;
    if (bodyFalls)
      joinMovedInto(nextIter, moved, hasNext);
    if (ls.hasCont)
      joinMovedInto(nextIter, ls.contMoved, hasNext);
    if (s->else_) {
      if (hasNext) {
        restoreMoved(nextIter);
        stmt(s->else_);
        nextIter = saveMoved();
      } else {
        stmt(s->else_);
      }
    }
    if (hasNext) {
      u32 lim = outerVars < nextIter.n ? outerVars : nextIter.n;
      for (u32 k = 0; k < lim; k++) {
        Var* v = fn->vars[k];
        if ((k < before.n ? before[k] : 0) == 0 && nextIter[k] != 0)
          errorAt(s->loc, "variable '%s' moved in loop", S(v->name));
      }
    }
    restoreMoved(afterCond);
    if (hasNext)
      joinMoved(nextIter);
    if (ls.hasBreak)
      joinMoved(ls.breakMoved);
    break;
  }
  case SK::Inline: {
    LoopState ls;
    ls.stmt = s;
    ls.defers = defers.n;
    loopBody(s, nullptr, &ls);
    if (ls.hasBreak)
      joinMoved(ls.breakMoved);
    break;
  }
  case SK::Switch: switchStmt(s); break;
  case SK::TypeSwitch: typeSwitch(s); break;
  case SK::Return:
    if (deferDepth)
      errorAt(s->loc, "cannot return from a deferred statement");
    if (s->list.n) {
      // return a, b; of the results
      if (!isMulti(fn->ret) || fn->ret->params.n != s->list.n) {
        if (!bad(fn->ret))
          errorAt(s->loc, "'%s' returns '%s', not %u values", S(fn->name), typeName(fn->ret), s->list.n);
        for (Expr* x : s->list)
          expr(x, nullptr);
        break;
      }
      for (u32 k = 0; k < s->list.n; k++) {
        same(s->list[k]->loc, value(s->list[k], fn->ret->params[k]), fn->ret->params[k]);
        if (Var* lv = localAddr(s->list[k]))
          errorAt(s->list[k]->loc, "address of local variable '%s' escapes function", S(lv->name));
      }
    } else if (fn->ret->kind == Type::Void) {
      if (s->e) {
        errorAt(s->e->loc, "'%s' does not return a value", S(fn->name));
        expr(s->e, nullptr);
      }
    } else if (!s->e) {
      errorAt(s->loc, "'%s' must return a '%s'", S(fn->name), typeName(fn->ret));
    } else {
      // the results of a call of the same ones pass on
      if (isMulti(fn->ret) && s->e->k == EK::Call)
        s->e->multiOk = true;
      Type* rt = value(s->e, fn->ret);
      same(s->e->loc, rt, fn->ret);
      if (noCopy(fn->ret) && !bad(rt) && !isMoveVal(s->e))
        copied(s->e->loc, fn->ret);
      if (Var* lv = localAddr(s->e))
        errorAt(s->e->loc, "address of local variable '%s' escapes function", S(lv->name));
    }
    if (!deferDepth) {
      Vec<u8> saved = saveMoved();
      runDeferMoves(0);
      restoreMoved(saved);
    }
    break;
  case SK::Break:
  case SK::Continue: {
    LoopState* target = nullptr;
    if (s->name) {
      for (u32 k = breakStack.n; k-- > 0;)
        if (breakStack[k]->stmt && breakStack[k]->stmt->name == s->name) {
          target = breakStack[k];
          s->then_ = target->stmt;
          break;
        }
      if (!target)
        errorAt(s->loc, "no enclosing loop is labelled '%s'", S(s->name));
    } else if (s->k == SK::Break) {
      if (!breaks)
        errorAt(s->loc, "'break' outside of a loop or switch");
      else if (breakStack.n)
        target = breakStack.back();
    } else {
      if (!loops)
        errorAt(s->loc, "'continue' outside of a loop");
      else
        for (u32 k = breakStack.n; k-- > 0;)
          if (breakStack[k]->stmt) {
            target = breakStack[k];
            break;
          }
    }
    if (target) {
      Vec<u8> saved = saveMoved();
      if (!deferDepth)
        runDeferMoves(target->defers);
      if (s->k == SK::Break)
        joinMovedInto(target->breakMoved, moved, target->hasBreak);
      else
        joinMovedInto(target->contMoved, moved, target->hasCont);
      restoreMoved(saved);
    }
    break;
  }
  case SK::Block: block(s, false, nullptr); break;
  // the deferred statement runs on leaving: no return, and no break or
  // continue past its own loops
  case SK::Defer: {
    Vec<LoopState*> outer;
    for (LoopState* l : breakStack)
      outer.push(l);
    breakStack.clear();
    int lo = loops, br = breaks;
    loops = breaks = 0;
    deferDepth++;
    stmt(s->then_);
    deferDepth--;
    loops = lo;
    breaks = br;
    for (LoopState* l : outer)
      breakStack.push(l);
    if (!deferDepth)
      defers.push(s->then_);
    break;
  }
  // the overlay: a call of the runtime's __rv_throw(msg), which does not return
  case SK::Throw: {
    Sym rt = strtab.intern("__rv_throw");
    if (!findFn(rt)) {
      errorAt(s->loc, "throw needs the runtime function '__rv_throw' (lib/std.rv)");
      expr(s->e, nullptr);
      break;
    }
    Expr* c = m.A.make<Expr>();
    c->k = EK::Call;
    c->loc = s->loc;
    c->sym = rt;
    Vec<Expr*> args;
    args.push(s->e);
    c->args = m.A.slice(args);
    s->e = c;
    expr(c, nullptr);
    break;
  }
  case SK::Asm: {
    AsmStmt* a = s->asm_;
    for (AsmCode& c : a->code) {
      bool cast = c.e->k == EK::Cast;
      Type* t = value(c.e, nullptr);
      if (bad(t))
        continue;
      Type* p = t->plain();
      if (cast) {
        if (p == types.tu8 || p == types.ti8)
          c.bytes = 1;
        else if (p == types.tu16 || p == types.ti16)
          c.bytes = 2;
        else if (p == types.tu32 || p == types.ti32)
          c.bytes = 4;
        else if (p == types.tu64 || p == types.ti64)
          c.bytes = 8;
        else {
          errorAt(c.e->loc, "asm code cast must be to i8/u8, i16/u16, i32/u32 or i64/u64");
          continue;
        }
      } else {
        c.bytes = 1;
        if (!p->isInt()) {
          errorAt(c.e->loc, "asm code must be a constant integer");
          continue;
        }
      }
      CVal cv;
      cfail = false;
      if (!eval(c.e, cv) || cv.addr) {
        if (!cfail)
          errorAt(c.e->loc, "asm code must be a constant integer");
        continue;
      }
      if (!cast && cv.v > 255)
        errorAt(c.e->loc, "asm byte out of range 0..255");
      c.val = cv.v;
    }
    auto checkReg = [&](Sym reg, const Loc& loc, Type* t, u32& phys) -> bool {
      phys = tgt ? tgt->regByName(S(reg)) : ~0u;
      if (phys == ~0u) {
        errorAt(loc, "unknown register '%s'", S(reg));
        return false;
      }
      if (t && !bad(t)) {
        Type* p = t->plain();
        bool scalar = p->isInt() || p->isFloat() || p->kind == Type::Ptr || p->kind == Type::Bool;
        if (!scalar) {
          errorAt(loc, "asm operand must have scalar type, found '%s'", typeName(t));
          return false;
        }
        if (tgt && p->isInt() && p->bits > tgt->wordBits()) {
          errorAt(loc, "asm register operand '%s' is wider than target word", typeName(t));
          return false;
        }
        if (tgt) {
          u8 rc = tgt->ri.cls[phys];
          if (p->isFloat() ? (rc != RC_FP && rc != RC_X87) : (rc != RC_INT && rc != RC_ADDR)) {
            errorAt(loc, "register '%s' does not match operand type '%s'", S(reg), typeName(t));
            return false;
          }
        }
      }
      return true;
    };
    for (u32 k = 0; k < a->ins.n; k++) {
      AsmOp& o = a->ins[k];
      Type* t = value(o.e, nullptr);
      if (o.reg && checkReg(o.reg, o.loc, t, o.phys))
        for (u32 j = 0; j < k; j++)
          if (a->ins[j].reg && a->ins[j].phys == o.phys) {
            errorAt(o.loc, "duplicate asm input register '%s'", S(o.reg));
            break;
          }
    }
    for (u32 k = 0; k < a->outs.n; k++) {
      AsmOp& o = a->outs[k];
      Type* lt = lvalue(o.e);
      assignable(o.e);
      if (o.e->k != EK::Name) {
        if (Var* v = rootVar(o.e))
          if (moveState(v) != 0)
            errorAt(o.e->loc, "use of moved variable '%s'", S(v->name));
      }
      if (o.reg && checkReg(o.reg, o.loc, lt, o.phys))
        for (u32 j = 0; j < k; j++)
          if (a->outs[j].reg && a->outs[j].phys == o.phys) {
            errorAt(o.loc, "duplicate asm output register '%s'", S(o.reg));
            break;
          }
      if (o.e->k == EK::Name && o.e->var && !o.e->var->global) {
        setMoveState(o.e->var, 0);
        o.e->var->localTarget = nullptr;
      }
    }
    for (AsmClob& c : a->clobs) {
      if (!c.name)
        continue;
      std::string_view n = S(c.name);
      if (n == "memory")
        a->clobMem = true;
      else if (n == "cc")
        a->clobCC = true;
      else {
        u32 r = tgt ? tgt->regByName(n) : ~0u;
        if (r == ~0u) {
          errorAt(c.loc, "unknown asm clobber '%s'", S(c.name));
        } else {
          c.phys = r;
          for (AsmOp& o : a->outs)
            if (o.reg && o.phys == r) {
              errorAt(c.loc, "asm clobber '%s' overlaps output register", S(c.name));
              break;
            }
        }
      }
    }
    break;
  }
  }
}

// a local of a struct with constructors is constructed: T x(args), or by
// the one without arguments; one with a destructor is destroyed when
// its block is left (a deferred call)
void Sema::lifetime(Stmt* s, Type* t) {
  Type* p = t->plain();
  Type* e = p;
  while (e->kind == Type::Array)
    e = e->elem->plain();
  if (e->kind != Type::Struct) {
    if (s->ctor && !e->isErr())
      errorAt(s->loc, "'%s' has no constructor", typeName(t));
    return;
  }
  StructDecl* d = e->sd;
  // a local constructed or destroyed does its work by living
  if (s->var && (hasCtors(d) || needsDtor(d)))
    s->var->read = true;
  if (e != p) {
    if (hasCtors(d) || needsDtor(d))
      errorAt(s->loc, "arrays of '%s', which has a constructor or destructor, are not supported yet", S(d->name));
    return;
  }
  if (s->ctor && !hasCtors(d)) {
    errorAt(s->loc, "'%s' has no constructor", S(d->name));
    return;
  }
  Expr* self = mkExpr(EK::AddrOf, s->loc);
  self->a = mkExpr(EK::Name, s->loc);
  self->a->sym = s->name;
  self->a->var = s->var;
  self->a->ty = t;
  self->ty = types.ptr(t);
  if (hasCtors(d) && !s->e) {
    if (Func* c = resolveCtor(d, s->cargs, s->loc)) {
      Expr* call = mkExpr(EK::Call, s->loc);
      call->fn = c;
      Vec<Expr*> args;
      args.push(self);
      for (Expr* a : s->cargs)
        args.push(a);
      call->args = m.A.slice(args);
      call->ty = resolvedCall(call, 1);
      s->lhs = call;
    }
  }
  if (needsDtor(d)) {
    if (!access(d, d->dtor->mpub))
      denied(s->loc, d, "destructor", d->name);
    d->dtor->used = true;
    Stmt* x = mkStmt(SK::Expr, s->loc);
    x->e = mkCall(d->dtor, self, s->loc);
    x->e->ty = types.tvoid;
    s->else_ = x;
  }
}

// a loop's body, its label distinct from those of the enclosing loops
void Sema::loopBody(Stmt* loop, Stmt* body, LoopState* ls) {
  if (loop->name)
    for (LoopState* o : breakStack)
      if (o->stmt && o->stmt->name == loop->name) {
        errorAt(loop->loc, "label '%s' is already used by an enclosing loop", S(loop->name));
        noteAt(o->stmt->loc, "enclosing loop is here");
      }
  loops++;
  breaks++;
  breakStack.push(ls);
  if (body)
    stmt(body);
  for (Stmt* c : loop->k == SK::Inline ? loop->body : Slice<Stmt*>())
    stmt(c);
  breakStack.pop();
  loops--;
  breaks--;
}

// the value of a case label: an integer, enum or bool constant, folded
bool Sema::labelValue(Expr* e, i64& v) {
  CVal c;
  cfail = false;
  if (!eval(e, c) || c.addr)
    return false;
  fold(e, c);
  v = (i64)c.v;
  return true;
}

Type* Sema::switchStmt(Stmt* s, bool val, Type* ex) {
  Type* t = value(s->e, nullptr);
  if (!bad(t) && t->kind == Type::Struct)
    complete(t);
  bool strSw = !bad(t) && (isStrPtr(t) || isStrStruct(t));
  if (!bad(t) && !t->isInt() && t->kind != Type::Bool && !strSw) {
    errorAt(s->e->loc, "switch on '%s', not an integer, enum, bool or string", typeName(t));
    t = types.terr;
  }
  bool isSigned = !bad(t) && t->isInt() && t->sign;
  auto ltVal = [&](i64 a, i64 b) { return isSigned ? a < b : (u64)a < (u64)b; };
  auto leVal = [&](i64 a, i64 b) { return isSigned ? a <= b : (u64)a <= (u64)b; };
  struct Lab {
    i64 lo, hi;
    Expr* e;
  };
  Vec<Lab> labs;
  Vec<Expr*> strLabs;
  Case* def = nullptr;
  for (Case& c : s->cases) {
    if (!c.labels.n) {
      if (def) {
        errorAt(c.loc, "more than one 'default'");
        noteAt(def->loc, "previous 'default' is here");
      }
      def = &c;
    }
    for (Expr* l : c.labels) {
      if (strSw) {
        if (l->k == EK::Binary && l->op == T_DOTDOT) {
          errorAt(l->loc, "string switch does not support range cases");
          continue;
        }
        u32 mark = errorCount();
        Type* lt = value(l, types.ptr(types.tu8));
        if (l->k != EK::Str) {
          if (!bad(lt) && errorCount() == mark)
            errorAt(l->loc, "a case label must be a string literal");
          continue;
        }
        strLabs.push(l);
        continue;
      }
      if (l->k == EK::Binary && l->op == T_DOTDOT) {
        u32 mark = errorCount();
        Type* at = value(l->a, bad(t) ? nullptr : t);
        Type* bt = value(l->b, bad(t) ? nullptr : t);
        if (bad(t) || !same(l->a->loc, at, t) || !same(l->b->loc, bt, t))
          continue;
        i64 lo, hi;
        if (!labelValue(l->a, lo)) {
          if (!cfail && errorCount() == mark)
            errorAt(l->a->loc, "a case label must be a constant");
          continue;
        }
        if (!labelValue(l->b, hi)) {
          if (!cfail && errorCount() == mark)
            errorAt(l->b->loc, "a case label must be a constant");
          continue;
        }
        if (ltVal(hi, lo)) {
          errorAt(l->loc, "empty case range: lower bound exceeds upper bound");
          continue;
        }
        labs.push(Lab{lo, hi, l});
        continue;
      }
      u32 mark = errorCount();
      Type* lt = value(l, bad(t) ? nullptr : t);
      if (bad(t) || !same(l->loc, lt, t))
        continue;
      i64 v;
      if (!labelValue(l, v)) {
        if (!cfail && errorCount() == mark)
          errorAt(l->loc, "a case label must be a constant");
        continue;
      }
      labs.push(Lab{v, v, l});
    }
  }
  // stable: of equal labels the first in the source comes first
  if (strSw) {
    msort(strLabs, [](Expr* a, Expr* b) { return a->sym < b->sym; });
    for (u32 k = 1; k < strLabs.n; k++)
      if (strLabs[k]->sym == strLabs[k - 1]->sym) {
        errorAt(strLabs[k]->loc, "duplicate case label");
        noteAt(strLabs[k - 1]->loc, "previous label is here");
      }
  } else {
    msort(labs, [&](const Lab& a, const Lab& b) { return ltVal(a.lo, b.lo); });
    u32 prev = 0;
    for (u32 k = 1; k < labs.n; k++) {
      if (leVal(labs[k].lo, labs[prev].hi)) {
        bool single = labs[k].lo == labs[k].hi && labs[prev].lo == labs[prev].hi;
        errorAt(labs[k].e->loc, single ? "duplicate case label" : "overlapping case range");
        noteAt(labs[prev].e->loc, "previous label is here");
      }
      if (ltVal(labs[prev].hi, labs[k].hi))
        prev = k;
    }
  }
  s->exhaustive = def != nullptr;
  StrBuf missing;
  u32 nmiss = 0;
  if (!def && !bad(t) && !strSw) {
    auto covered = [&](i64 v) {
      for (const Lab& lb : labs)
        if (leVal(lb.lo, v) && leVal(v, lb.hi))
          return true;
      return false;
    };
    if (t->ed && !t->ed->flags) {
      if (!t->ed->valued)
        enumValues(t->ed);
      for (const EnumItem& it : t->ed->items)
        if (!covered(it.v)) {
          if (nmiss < 4) {
            if (nmiss)
              missing += ", ";
            missing += '\'';
            missing += S(t->ed->name);
            missing += '.';
            missing += S(it.name);
            missing += '\'';
          }
          nmiss++;
        }
      s->exhaustive = nmiss == 0;
    } else if (t->kind == Type::Bool) {
      s->exhaustive = covered(0) && covered(1);
    }
  }
  if (!val) {
    Vec<u8> before = saveMoved(), joined;
    bool anyLive = false;
    LoopState sw;
    sw.defers = defers.n;
    breaks++;
    breakStack.push(&sw);
    for (Case& c : s->cases) {
      restoreMoved(before);
      stmt(c.body);
      if (!terminates(c.body))
        joinMovedInto(joined, moved, anyLive);
    }
    breakStack.pop();
    breaks--;
    if (sw.hasBreak)
      joinMovedInto(joined, sw.breakMoved, anyLive);
    finishSwitchMoved(before, joined, anyLive, s->exhaustive);
    return nullptr;
  }
  if (!s->exhaustive && !bad(t)) {
    if (nmiss) {
      if (nmiss > 4)
        missing += ", ...";
      errorAt(s->loc, "non-exhaustive 'switch' on '%s', missing %s", S(t->ed->name), missing.c_str());
    } else
      errorAt(s->loc, "'switch' used as a value needs a 'default' case");
  }
  Vec<u8> before = saveMoved(), joined;
  bool anyLive = false;
  Vec<u8> done;
  done.resize(s->cases.n);
  Type *hint = ex, *got = nullptr;
  auto checkArm = [&](u32 k) {
    Case& c = s->cases[k];
    done[k] = 1;
    restoreMoved(before);
    Type* at = valueOf(c.body, hint);
    if (breaksOut(c.body))
      errorAt(c.loc, "cannot 'break' out of a 'switch' expression");
    if (!terminates(c.body) || breaksOut(c.body))
      joinMovedInto(joined, moved, anyLive);
    if (!at)
      return;
    if (!got) {
      got = at;
      if (!hint && !bad(at))
        hint = at;
    } else if (!convertible(at, got) && convertible(got, at)) {
      got = at;
    } else
      same(tailLoc(c.body), at, got);
  };
  LoopState sw;
  sw.defers = defers.n;
  breaks++;
  breakStack.push(&sw);
  if (!hint)
    for (u32 k = 0; k < s->cases.n; k++) {
      Expr* te = tailExpr(s->cases[k].body);
      if (!te || !isContextual(te))
        checkArm(k);
    }
  for (u32 k = 0; k < s->cases.n; k++)
    if (!done[k])
      checkArm(k);
  breakStack.pop();
  breaks--;
  finishSwitchMoved(before, joined, anyLive, s->exhaustive);
  return got;
}

// inline switch e { case T, U: ... }: the first case with a type (or
// pattern, '_' any type: *_ any pointer) of e's (e is not evaluated)
// replaces the statement, the others are only parsed
bool Sema::matches(TypeExpr* te, Type* t, Sema& s) {
  if (te->k == TypeExpr::Name && te->name == s.symDiscard && !te->params.n)
    return true;
  if (te->k == TypeExpr::Ptr) {
    bool ok = t && t->kind == Type::Ptr;
    return matches(te->elem, ok ? t->elem : nullptr, s) && ok;
  }
  Type* r = s.resolve(te);
  return t && r == t;
}

void Sema::typeSwitch(Stmt* s) {
  Type* t = expr(s->e, nullptr);
  Type* pt = bad(t) ? nullptr : t->plain();
  Case* pick = nullptr;
  Case* def = nullptr;
  for (Case& c : s->cases) {
    if (!c.types.n) {
      if (def)
        errorAt(c.loc, "duplicate 'default' in 'inline switch'");
      else
        def = &c;
    }
    for (TypeExpr* te : c.types)
      if (matches(te, pt, *this) && !pick && pt)
        pick = &c;
  }
  if (!pick)
    pick = def;
  if (!pick) {
    if (!bad(t))
      errorAt(s->e->loc, "no case of the 'inline switch' takes '%s', and it has no 'default'", typeName(t));
    s->k = SK::Block;
    s->body = Slice<Stmt*>();
    return;
  }
  *s = *pick->body;
  s->op = T_INLINE;
  block(s, false, nullptr);
}
