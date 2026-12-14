// rivr - struct overlay (methods, ctors, dtors, vtables) and generics
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sema.h"

// --- the struct overlay: member functions, constructors, destructors ---
Expr* Sema::mkExpr(EK k, const Loc& l) {
  Expr* e = m.A.make<Expr>();
  e->k = k;
  e->loc = l;
  return e;
}

Field* Sema::fieldOf(StructDecl* d, Sym s) {
  for (Field& f : d->fields)
    if (f.name == s)
      return &f;
  return nullptr;
}

// a member function of d or, unless d hides it, of its bases
Func* Sema::memberFn(StructDecl* d, Sym s) {
  for (; d; d = d->base)
    for (Func* f : d->funcs)
      if ((f->member == MK_METHOD || f->member == MK_STATIC) && f->mname == s)
        return f;
  return nullptr;
}

RIVR_NOINLINE void Sema::memberFns(StructDecl* d, Sym s, Vec<Func*>& out) {
  out.clear();
  for (; d; d = d->base) {
    for (Func* f : d->funcs)
      if ((f->member == MK_METHOD || f->member == MK_STATIC) && f->mname == s)
        out.push(f);
    if (out.n)
      return;
  }
}

Field* Sema::fieldIn(StructDecl* d, Sym s) {
  for (; d; d = d->base)
    if (Field* f = fieldOf(d, s))
      return f;
  return nullptr;
}

bool Sema::derives(StructDecl* d, StructDecl* b) {
  for (; d; d = d->base)
    if (d == b)
      return true;
  return false;
}

// virtual member functions, its own or of a base
RIVR_NOINLINE bool Sema::polymorphic(StructDecl* d) {
  if (d->poly >= 2)
    return d->poly == 2;
  if (d->poly == 1)
    return false;
  d->poly = 1;
  bool any = d->base && polymorphic(d->base);
  for (Func* f : d->funcs)
    any |= f->isVirtual;
  d->poly = any ? 2 : 3;
  return any;
}

TypeExpr* Sema::namedTe(Sym n, const Loc& l) {
  TypeExpr* t = m.A.make<TypeExpr>();
  t->loc = l;
  t->name = n;
  return t;
}

TypeExpr* Sema::ptrTe(TypeExpr* e, const Loc& l) {
  TypeExpr* t = m.A.make<TypeExpr>();
  t->k = TypeExpr::Ptr;
  t->loc = l;
  t->elem = e;
  return t;
}

// the base and the vtable pointer as hidden first fields
RIVR_NOINLINE void Sema::hierarchy(StructDecl* d) {
  FileScope fs(curFile, d->loc.file);
  if (d->baseName) {
    StructDecl* b = visible(structBySym, d->baseName);
    if (!b)
      errorAt(d->baseLoc, "unknown base struct '%s'", S(d->baseName));
    else if (b->isUnion || d->isUnion)
      errorAt(d->baseLoc, "unions have no bases and are none");
    else if (derives(b, d))
      errorAt(d->baseLoc, "'%s' derives from itself", S(d->name));
    else
      d->base = b;
  }
}

RIVR_NOINLINE void Sema::hiddenFields(StructDecl* d) {
  Vec<Field> fs;
  if (d->base) {
    Field f;
    f.name = symBase;
    f.loc = d->baseLoc;
    f.te = namedTe(d->base->name, d->baseLoc);
    fs.push(f);
  }
  if (polymorphic(d) && !(d->base && polymorphic(d->base))) {
    Field f;
    f.name = symVptr;
    f.loc = d->loc;
    f.te = ptrTe(ptrTe(namedTe(strtab.intern("u8"), d->loc), d->loc), d->loc);
    fs.push(f);
  }
  if (!fs.n)
    return;
  for (Field& f : d->fields) {
    for (StructDecl* b = d->base; b; b = b->base)
      if (fieldOf(b, f.name))
        errorAt(f.loc, "field '%s' hides a field of '%s'", S(f.name), S(b->name));
    fs.push(f);
  }
  d->fields = m.A.slice(fs);
}

// the vtable: the base's entries, overridden by member functions of the
// same name (and signature), then the new virtual ones; a read-only
// global of their addresses
RIVR_NOINLINE void Sema::vtable(StructDecl* d) {
  if (d->vtable && d->vtable->state == 2)
    return;
  if (d->base)
    vtable(d->base);
  if (!polymorphic(d))
    return;
  FileScope fs(curFile, d->loc.file);
  if (d->base && polymorphic(d->base))
    for (Func* f : d->base->slots)
      d->slots.push(f);
  for (Func* f : d->funcs) {
    if (f->member != MK_METHOD)
      continue;
    bool over = false;
    Func* badBase = nullptr;
    for (u32 k = 0; k < d->slots.n && !over; k++) {
      Func* b = d->slots[k];
      if (b->mname != f->mname || b->owner == d)
        continue;
      if (!sameParams(b, f)) {
        if (!badBase)
          badBase = b;
        continue;
      }
      over = true;
      if (b->ret != f->ret) {
        errorAt(f->loc, "'%s' overrides '%s' with another signature", S(f->name), S(b->name));
        noteAt(b->loc, "the virtual member function is here");
      }
      f->isVirtual = true;
      f->slot = k;
      d->slots[k] = f;
    }
    if (!over && badBase) {
      bool anyMatch = false;
      for (Func* g : d->funcs)
        if (g->member == MK_METHOD && g->mname == f->mname && sameParams(badBase, g))
          anyMatch = true;
      if (!anyMatch) {
        errorAt(f->loc, "'%s' overrides '%s' with another signature", S(f->name), S(badBase->name));
        noteAt(badBase->loc, "the virtual member function is here");
      }
    }
    if (!over && f->isVirtual) {
      f->slot = d->slots.n;
      d->slots.push(f);
    }
  }
  Var* v = d->vtable;
  Type* pu8 = types.ptr(types.tu8);
  v->ty = types.array(pu8, d->slots.n);
  Expr* lit = mkExpr(EK::ArrayLit, d->loc);
  Vec<Expr*> es;
  for (Func* f : d->slots) {
    Expr* a = mkExpr(EK::Addr, d->loc);
    a->fn = f;
    a->ty = pu8;
    f->used = true;
    es.push(a);
  }
  lit->args = m.A.slice(es);
  lit->ty = v->ty;
  Stmt* s = mkStmt(SK::Let, d->loc);
  s->name = v->name;
  s->var = v;
  s->e = lit;
  m.globals.push(s);
  v->state = 2;
}

bool Sema::hasCtors(StructDecl* d) {
  for (Func* f : d->funcs)
    if (f->member == MK_CTOR)
      return true;
  return false;
}

Func* Sema::ctorFor(StructDecl* d, u32 nargs) {
  for (Func* f : d->funcs)
    if (f->member == MK_CTOR && nargs + 1 >= reqParams(f) && nargs + 1 <= f->params.n)
      return f;
  return nullptr;
}

void Sema::ctorsOf(StructDecl* d, Vec<Func*>& out) {
  out.clear();
  for (Func* f : d->funcs)
    if (f->member == MK_CTOR)
      out.push(f);
}

void Sema::denied(const Loc& l, StructDecl* d, const char* what, Sym name) {
  errorAt(l, "%s '%s' of '%s' is private", what, S(name), S(d->name));
}

// a struct with a destructor, its own or of a member, cannot be copied
RIVR_NOINLINE bool Sema::needsDtor(StructDecl* d) {
  if (d->life >= 2)
    return d->life == 2;
  if (d->life == 1)
    return false;
  d->life = 1;
  bool any = d->dtor;
  for (Field& f : d->fields) {
    Type* t = f.ty ? f.ty->plain() : nullptr;
    while (t && t->kind == Type::Array)
      t = t->elem->plain();
    if (t && t->kind == Type::Struct && needsDtor(t->sd))
      any = true;
  }
  d->life = any ? 2 : 3;
  return any;
}

bool Sema::noCopy(Type* t) {
  t = t->plain();
  return t->kind == Type::Struct && needsDtor(t->sd);
}

// a call whose function is known, its arguments from 'from' on unchecked
RIVR_NOINLINE Type* Sema::resolvedCall(Expr* e, u32 from) {
  Func* f = e->fn;
  signature(f);
  if (f != fn)
    f->used = true;
  u32 self = f->member && f->member != MK_STATIC ? 1 : 0;
  const char* nm = f->member ? S(f->mname) : S(f->name);
  checkArity(e->loc, nm, f, e->args.n - self, self);
  for (u32 k = from; k < e->args.n; k++) {
    if (k >= f->params.n) {
      expr(e->args[k], nullptr);
      continue;
    }
    Type* pt = f->params[k].var ? f->params[k].var->ty : types.terr;
    Type* at = e->args[k]->ty ? e->args[k]->ty->plain() : value(e->args[k], pt);
    same(e->args[k]->loc, at, pt);
    if (noCopy(pt) && !bad(at) && !isMoveVal(e->args[k]))
      copied(e->args[k]->loc, pt);
  }
  padDefaults(f, e->args);
  return f->ret;
}

// x.f(args) with f a member function of x's struct (x a value or a
// pointer): f(&x, args); Struct.f(args) of a static one
Type* Sema::memberCall(Expr* e) {
  Expr *fe = e->a, *b = fe->a;
  if (b->k == EK::Name && b->targs.n) {
    StructDecl* d = instStruct(b->sym, b->targs, b->loc);
    if (!d) {
      for (Expr* a : e->args)
        expr(a, nullptr);
      return types.terr;
    }
    b->targs = Slice<TypeExpr*>();
    b->sym = d->name;
  }
  if (b->k == EK::Name && b->sym != symThis && !lookup(b->sym))
    if (StructDecl* d = visible(structBySym, b->sym)) {
      Vec<Func*> all, cands;
      memberFns(d, fe->sym, all);
      bool canBase = fn && fn->owner && fn->member != MK_STATIC && derives(fn->owner, d);
      // Base.f(args) in a member function of a derived struct: Base's f
      // for this, not dispatched
      if (canBase) {
        for (Func* c : all)
          if (c->member == MK_METHOD)
            cands.push(c);
        if (cands.n) {
          Func* f = resolveOverload(cands, e->args, fe->loc, S(fe->sym));
          if (!f)
            return types.terr;
          if (!access(f->owner, f->mpub))
            denied(fe->loc, f->owner, "member function", fe->sym);
          Vec<Expr*> args;
          Expr* t = mkExpr(EK::Name, fe->loc);
          t->sym = symThis;
          args.push(t);
          for (Expr* a : e->args)
            args.push(a);
          e->args = m.A.slice(args);
          e->a = nullptr;
          e->fn = f;
          return resolvedCall(e, 0);
        }
      }
      for (Func* c : all)
        if (c->member == MK_STATIC)
          cands.push(c);
      if (!cands.n) {
        errorAt(fe->loc, "'%s' has no static member function '%s'", S(d->name), S(fe->sym));
        for (Expr* a : e->args)
          expr(a, nullptr);
        return types.terr;
      }
      Func* f = resolveOverload(cands, e->args, fe->loc, S(fe->sym));
      if (!f)
        return types.terr;
      if (!access(f->owner, f->mpub))
        denied(fe->loc, f->owner, "member function", fe->sym);
      e->a = nullptr;
      e->fn = f;
      return resolvedCall(e, 0);
    }
  Type* bt = expr(b, nullptr);
  Type* bp = bt->plain();
  Type* st = bp->kind == Type::Ptr ? bp->elem->plain() : bp;
  Vec<Func*> cands;
  if (st->kind == Type::Struct)
    memberFns(st->sd, fe->sym, cands);
  // a field of a function type is called through
  if (!cands.n) {
    fe->ty = field(fe, bt);
    return callThrough(e, bad(fe->ty) ? fe->ty : fe->ty->plain());
  }
  Func* f = resolveOverload(cands, e->args, fe->loc, S(fe->sym));
  if (!f)
    return types.terr;
  if (!access(f->owner, f->mpub))
    denied(fe->loc, f->owner, "member function", fe->sym);
  // through a pointer a virtual one is called through the vtable:
  // ((fn) p.vptr[slot])(p, args); on an object its own (its type known)
  if (f->isVirtual && bp->kind == Type::Ptr)
    return virtualCall(e, b, bp, f);
  Vec<Expr*> args;
  if (f->member != MK_STATIC) {
    Expr* self = b;
    if (bp->kind != Type::Ptr) {
      if (b->k == EK::Name && b->var)
        b->var->mem = true;
      self = mkExpr(EK::AddrOf, b->loc);
      self->a = b;
      self->ty = types.ptr(bt);
    }
    args.push(self);
  }
  for (Expr* a : e->args)
    args.push(a);
  e->args = m.A.slice(args);
  e->a = nullptr;
  e->fn = f;
  return resolvedCall(e, f->member != MK_STATIC ? 1 : 0);
}

// evaluated twice without a difference: no calls
RIVR_NOINLINE bool Sema::pure(Expr* x) {
  switch (x->k) {
  case EK::Name:
  case EK::Int:
  case EK::Null:
  case EK::Addr: return true;
  case EK::Field:
  case EK::Deref:
  case EK::AddrOf:
  case EK::Cast: return pure(x->a);
  case EK::Index:
  case EK::Binary: return pure(x->a) && pure(x->b);
  default: return false;
  }
}

// the object is read for its vtable and passed as this
RIVR_NOINLINE Type* Sema::virtualCall(Expr* e, Expr* b, Type* bt, Func* f) {
  signature(f);
  if (!pure(b)) {
    errorAt(e->loc, "a virtual call needs its object in a variable, a field or an element");
    for (Expr* a : e->args)
      expr(a, nullptr);
    return f->ret;
  }
  Expr* vp = mkExpr(EK::Field, e->loc);
  vp->a = b;
  vp->sym = symVptr;
  vp->ty = field(vp, bt);
  Expr* k = mkExpr(EK::Int, e->loc);
  k->ival = f->slot;
  k->ty = types.ti64;
  Expr* ix = mkExpr(EK::Index, e->loc);
  ix->a = vp;
  ix->b = k;
  ix->ty = types.ptr(types.tu8);
  ix->ro = true;
  Expr* c = mkExpr(EK::Cast, e->loc);
  c->a = ix;
  c->ty = f->ty;
  Vec<Expr*> args;
  args.push(b);
  for (Expr* a : e->args)
    args.push(a);
  checkArity(e->loc, S(f->mname), f, args.n - 1, 1);
  for (u32 j = 1; j < args.n; j++) {
    if (j >= f->params.n) {
      expr(args[j], nullptr);
      continue;
    }
    Type* pt = f->params[j].var ? f->params[j].var->ty : types.terr;
    Type* at = args[j]->ty ? args[j]->ty->plain() : value(args[j], pt);
    same(args[j]->loc, at, pt);
    if (noCopy(pt) && !bad(at) && !isMoveVal(args[j]))
      copied(args[j]->loc, pt);
  }
  if (args.n >= reqParams(f) && args.n < f->params.n)
    for (u32 j = args.n; j < f->params.n; j++)
      args.push(f->params[j].def);
  e->args = m.A.slice(args);
  e->a = c;
  e->fn = nullptr;
  return f->ret;
}

// in a member function, a name not declared locally may be a field:
// this.name; 1 when rewritten, 2 when reported
RIVR_NOINLINE int Sema::implicitField(Expr* e) {
  if (!fn || !fn->owner || lookupLocal(e->sym) || !fieldIn(fn->owner, e->sym))
    return 0;
  if (fn->member == MK_STATIC) {
    errorAt(e->loc, "field '%s' used in the static member function '%s'", S(e->sym), S(fn->mname));
    return 2;
  }
  Expr* t = mkExpr(EK::Name, e->loc);
  t->sym = symThis;
  e->k = EK::Field;
  e->a = t;
  return 1;
}

RIVR_NOINLINE Expr* Sema::mkCall(Func* f, Expr* self, const Loc& l) {
  Expr* c = mkExpr(EK::Call, l);
  c->fn = f;
  Vec<Expr*> args;
  args.push(self);
  c->args = m.A.slice(args);
  return c;
}

RIVR_NOINLINE Expr* Sema::addrOfField(Sym field, const Loc& l) {
  Expr* t = mkExpr(EK::Name, l);
  t->sym = symThis;
  Expr* fe = mkExpr(EK::Field, l);
  fe->a = t;
  fe->sym = field;
  Expr* a = mkExpr(EK::AddrOf, l);
  a->a = fe;
  return a;
}

Stmt* Sema::mkStmt(SK k, const Loc& l) {
  Stmt* s = m.A.make<Stmt>();
  s->k = k;
  s->loc = l;
  return s;
}

Stmt* Sema::mkBlock(Vec<Stmt*>& v, const Loc& l) {
  Stmt* b = mkStmt(SK::Block, l);
  b->body = m.A.slice(v);
  return b;
}

RIVR_NOINLINE Func* Sema::implicitMember(StructDecl* d, u8 kind) {
  Func* f = m.A.make<Func>();
  f->owner = d;
  f->member = kind;
  f->mname = d->name;
  f->mpub = true;  // implicit members are public
  f->loc = d->loc;
  f->used = true;
  std::string n = std::string(S(d->name)) + (kind == MK_DTOR ? ".~" + std::string(S(d->name)) : "." + std::string(S(d->name)) + ".0");
  f->name = strtab.intern(n.c_str());
  Vec<Param> ps;
  Param p{};
  p.mut = false;
  p.loc = d->loc;
  p.name = symThis;
  p.te = m.A.make<TypeExpr>();
  p.te->k = TypeExpr::Ptr;
  p.te->loc = d->loc;
  p.te->elem = m.A.make<TypeExpr>();
  p.te->elem->loc = d->loc;
  p.te->elem->name = d->name;
  ps.push(p);
  f->params = m.A.slice(ps);
  Vec<Stmt*> none;
  f->body = mkBlock(none, d->loc);
  f->index = m.funcs.n;
  m.funcs.push(f);
  d->funcs.push(f);
  return f;
}

// the member functions of d checked, and the implicit work: members of
// types with constructors constructed before each constructor's body
// (by their default constructor), members with destructors destroyed
// after the destructor's body, last first
RIVR_NOINLINE void Sema::members(StructDecl* d) {
  if (d->membered)
    return;
  d->membered = true;
  // the base's and the members' implicit constructors and destructors first
  if (d->base)
    members(d->base);
  for (Field& fl : d->fields) {
    Type* t = fl.ty ? fl.ty->plain() : nullptr;
    while (t && t->kind == Type::Array)
      t = t->elem->plain();
    if (t && t->kind == Type::Struct)
      members(t->sd);
  }
  FileScope fs(curFile, d->loc.file);
  for (u32 k = 0; k < d->funcs.n; k++) {
    Func* f = d->funcs[k];
    f->pub = d->pub && (f->mpub || f->member == MK_DTOR);
    if (f->member == MK_CTOR || f->member == MK_DTOR)
      f->used = true;
    if (d->isUnion && (f->member == MK_CTOR || f->member == MK_DTOR))
      errorAt(f->loc, "a union has no constructors or destructor");
    if (f->member == MK_METHOD || f->member == MK_STATIC) {
      if (fieldOf(d, f->mname))
        errorAt(f->loc, "'%s' is a field and a member function of '%s'", S(f->mname), S(d->name));
    }
  }
  struct Init {
    Func* c;
    Sym field;
    Loc loc;
  };
  Vec<Init> inits;
  Vec<Stmt*> dtors;
  for (Field& fl : d->fields) {
    Type* t = fl.ty ? fl.ty->plain() : nullptr;
    if (!t)
      continue;
    // the base part has its own constructor call, with arguments
    if (fl.name == symBase) {
      if (needsDtor(d->base)) {
        Stmt* s = mkStmt(SK::Expr, fl.loc);
        s->e = mkCall(d->base->dtor, addrOfField(fl.name, fl.loc), fl.loc);
        dtors.push(s);
      }
      continue;
    }
    Type* e = t;
    while (e->kind == Type::Array)
      e = e->elem->plain();
    if (e->kind != Type::Struct)
      continue;
    StructDecl* fd = e->sd;
    if (e != t && (hasCtors(fd) || needsDtor(fd))) {
      errorAt(fl.loc, "arrays of '%s', which has a constructor or destructor, are not supported yet", S(fd->name));
      continue;
    }
    if (d->isUnion && (hasCtors(fd) || needsDtor(fd))) {
      errorAt(fl.loc, "a union member of '%s' has a constructor or destructor", S(fd->name));
      continue;
    }
    if (hasCtors(fd)) {
      Func* c = ctorFor(fd, 0);
      if (!c) {
        errorAt(fl.loc, "field '%s': '%s' has no constructor without arguments", S(fl.name), S(fd->name));
        continue;
      }
      inits.push(Init{c, fl.name, fl.loc});
    }
    if (needsDtor(fd)) {
      Stmt* s = mkStmt(SK::Expr, fl.loc);
      s->e = mkCall(fd->dtor, addrOfField(fl.name, fl.loc), fl.loc);
      dtors.push(s);
    }
  }
  if (needsDtor(d) && !d->dtor)
    d->dtor = implicitMember(d, MK_DTOR);
  if (dtors.n) {
    // defer { members' destructors, the last first }, then the body
    Vec<Stmt*> rev;
    for (u32 k = dtors.n; k-- > 0;)
      rev.push(dtors[k]);
    Stmt* df = mkStmt(SK::Defer, d->dtor->loc);
    df->then_ = mkBlock(rev, d->dtor->loc);
    Vec<Stmt*> v;
    v.push(df);
    v.push(d->dtor->body);
    d->dtor->body = mkBlock(v, d->dtor->loc);
  }
  bool poly = polymorphic(d), baseCtor = d->base && hasCtors(d->base);
  if (poly) {
    Var* v = m.A.make<Var>();
    v->name = strtab.intern((std::string(S(d->name)) + ".vtable").c_str());
    v->loc = d->loc;
    v->global = v->read = v->mem = true;
    v->state = 1;
    d->vtable = v;
  }
  for (Func* f : d->funcs)
    if (f->member == MK_CTOR && f->baseCall && !baseCtor)
      errorAt(f->loc, d->base ? "'%s' has no constructor" : "'%s' has no base", S(d->base ? d->base->name : d->name));
  if (inits.n || poly || baseCtor) {
    if (!hasCtors(d))
      implicitMember(d, MK_CTOR);
    for (Func* f : d->funcs) {
      if (f->member != MK_CTOR)
        continue;
      // each constructor its own statements: they name its 'this'; the
      // base first, then this struct's vtable, the members, the body
      Vec<Stmt*> v;
      if (baseCtor) {
        u32 n = f->baseCall ? f->baseArgs.n : 0;
        u32 matches = 0;
        Func* c = nullptr;
        for (Func* bc : d->base->funcs)
          if (bc->member == MK_CTOR && n + 1 >= reqParams(bc) && n + 1 <= bc->params.n) {
            c = bc;
            matches++;
          }
        if (!matches)
          errorAt(f->loc, "'%s' has no constructor with %u argument%s", S(d->base->name), n, n == 1 ? "" : "s");
        else {
          if (matches == 1 && !c->mpub)
            errorAt(f->loc, "the constructor of '%s' is private", S(d->base->name));
          Stmt* s = mkStmt(SK::Expr, f->loc);
          Expr* call = mkExpr(EK::Call, f->loc);
          if (matches == 1)
            call->fn = c;
          else
            call->ctorBase = d->base;
          Vec<Expr*> args;
          Expr* t = mkExpr(EK::Name, f->loc);
          t->sym = symThis;
          args.push(t);
          for (u32 k = 0; k < n; k++)
            args.push(f->baseArgs[k]);
          call->args = m.A.slice(args);
          s->e = call;
          v.push(s);
        }
      }
      if (poly) {
        Stmt* s = mkStmt(SK::Assign, f->loc);
        s->lhs = mkExpr(EK::Field, f->loc);
        s->lhs->a = mkExpr(EK::Name, f->loc);
        s->lhs->a->sym = symThis;
        s->lhs->sym = symVptr;
        s->e = mkExpr(EK::Addr, f->loc);
        s->e->var = d->vtable;
        s->e->ty = types.ptr(types.ptr(types.tu8));
        v.push(s);
      }
      for (Init& in : inits) {
        Stmt* s = mkStmt(SK::Expr, in.loc);
        s->e = mkCall(in.c, addrOfField(in.field, in.loc), in.loc);
        v.push(s);
      }
      v.push(f->body);
      f->body = mkBlock(v, f->loc);
    }
  }
}

RIVR_NOINLINE bool Sema::instance(Sym s, Slice<TypeExpr*> targs, const Loc& l, bool isStruct, Generic*& g, Vec<Type*>& args, Generic::Inst*& out) {
  out = nullptr;
  g = visible(genBySym, s);
  if (!g) {
    errorAt(l, named(s) ? "'%s' is not generic" : "unknown generic '%s'", S(s));
    return false;
  }
  if (g->isStruct != isStruct) {
    errorAt(l, isStruct ? "generic function '%s' is not a type" : "generic struct '%s' is not a function", S(s));
    return false;
  }
  bool ok = true;
  for (TypeExpr* te : targs) {
    Type* t = resolve(te);
    ok &= !bad(t);
    args.push(t);
  }
  if (!ok)
    return false;
  if (g->variadic ? args.n < g->params.n : args.n != g->params.n) {
    errorAt(l, "'%s' takes %s%u type argument%s, given %u", S(s), g->variadic ? "at least " : "", g->params.n, g->params.n == 1 ? "" : "s", args.n);
    return false;
  }
  for (Generic::Inst& in : g->insts) {
    bool same = in.args.n == args.n;
    for (u32 k = 0; k < args.n && same; k++)
      same = in.args[k] == args[k];
    if (same) {
      out = &in;
      return true;
    }
  }
  return true;
}

RIVR_NOINLINE Sym Sema::instName(Generic* g, const Vec<Type*>& args) {
  std::string n = S(g->name);
  n += '<';
  for (u32 k = 0; k < args.n; k++) {
    if (k)
      n += ", ";
    n += typeName(args[k]);
  }
  n += '>';
  return strtab.intern(n);
}

bool Sema::tooDeep(Generic* g, const Loc& l) {
  if (depth < MAX_DEPTH)
    return false;
  errorAt(l, "instances of '%s' nested more than %u deep", S(g->name), MAX_DEPTH);
  return true;
}

void Sema::instFunc(Func* f, Generic* g, const Loc& l) {
  f->inst = g->insts.n == 1 ? 1 : 2;
  f->instAt = l;
  f->depth = depth;
  f->pub = false;
  signature(f);
}

RIVR_NOINLINE StructDecl* Sema::instStruct(Sym s, Slice<TypeExpr*> targs, const Loc& l) {
  Generic* g;
  Vec<Type*> args;
  Generic::Inst* in;
  if (!instance(s, targs, l, true, g, args, in))
    return nullptr;
  if (in)
    return in->sd;
  if (tooDeep(g, l))
    return nullptr;
  Sym name = instName(g, args);
  Outside out(*this);
  u32 mark = errorCount();
  StructDecl* d = parseStructInstance(m, g, m.A.slice(args), name);
  g->insts.push(Generic::Inst{m.A.slice(args), d, nullptr});
  d->pub = g->pub;
  d->gen = g;
  d->genArgs = g->insts.back().args;
  d->ty = types.A.make<Type>();
  d->ty->kind = Type::Struct;
  d->ty->sd = d;
  structBySym.resize(strtab.size());
  fnBySym.resize(strtab.size());
  declare(structBySym, d->name, d);
  instStructs.push(d);
  hierarchy(d);
  hiddenFields(d);
  layout(d);
  members(d);
  for (Func* f : d->funcs)
    instFunc(f, g, l);
  checkStructOverloads(d);
  if (phase >= 2)
    vtable(d);
  if (errorCount() > mark)
    noteAt(l, "in '%s', made here", S(name));
  return d;
}

RIVR_NOINLINE Func* Sema::instFn(Sym s, Slice<TypeExpr*> targs, const Loc& l) {
  Generic* g;
  Vec<Type*> args;
  Generic::Inst* in;
  if (!instance(s, targs, l, false, g, args, in))
    return nullptr;
  if (in)
    return in->fn;
  if (tooDeep(g, l))
    return nullptr;
  Sym name = instName(g, args);
  Outside out(*this);
  u32 mark = errorCount();
  Func* f = parseFuncInstance(m, g, m.A.slice(args), name);
  g->insts.push(Generic::Inst{m.A.slice(args), nullptr, f});
  instFunc(f, g, l);
  if (errorCount() > mark)
    noteAt(l, "in '%s', made here", S(name));
  return f;
}

// soft: only parameters not bound yet (by a literal's default type)
RIVR_NOINLINE bool Sema::deduce(Generic* g, TypeExpr* te, Type* t, Vec<Type*>& bind, const Loc& l, bool soft) {
  if (bad(t))
    return true;
  switch (te->k) {
  case TypeExpr::Name:
    if (!te->params.n) {
      for (u32 p = 0; p < g->params.n; p++) {
        if (g->params[p] != te->name)
          continue;
        if (!bind[p])
          bind[p] = t;
        else if (bind[p] != t && !soft) {
          errorAt(l, "type parameter '%s' of '%s' is '%s' by an earlier argument, here '%s'", S(te->name), S(g->name),
                  typeName(bind[p]), typeName(t));
          return false;
        }
      }
      return true;
    }
    t = t->plain();
    if (t->kind == Type::Struct && t->sd->gen && t->sd->gen->name == te->name && te->params.n == t->sd->genArgs.n)
      for (u32 k = 0; k < te->params.n; k++)
        if (!deduce(g, te->params[k], t->sd->genArgs[k], bind, l))
          return false;
    return true;
  case TypeExpr::Ptr:
  case TypeExpr::Array:
    t = t->plain();
    return t->kind != (te->k == TypeExpr::Ptr ? Type::Ptr : Type::Array) || deduce(g, te->elem, t->elem, bind, l);
  case TypeExpr::Volatile: return !t->vol || deduce(g, te->elem, t->plain(), bind, l);
  case TypeExpr::Fn:
    t = t->plain();
    if (t->kind != Type::Fn)
      return true;
    if (te->elem && !deduce(g, te->elem, t->elem, bind, l))
      return false;
    for (u32 k = 0; k < te->params.n && k < t->params.n; k++)
      if (!deduce(g, te->params[k], t->params[k], bind, l))
        return false;
    return true;
  default: return true;
  }
}

Type* Sema::inferredCall(Expr* e, Generic* g) {
  Func* d = g->decl;
  Vec<Type*> bind, typed;
  bind.assign(g->params.n, nullptr);
  typed.assign(e->args.n, nullptr);
  bool ok = true;
  for (u32 k = 0; k < e->args.n; k++)
    if (!contextual(e->args[k])) {
      typed[k] = value(e->args[k], nullptr);
      if (ok && k < d->params.n)
        ok = deduce(g, d->params[k].te, typed[k], bind, e->args[k]->loc);
    }
  for (u32 k = 0; ok && k < e->args.n && k < d->params.n; k++) {
    Expr* a = e->args[k];
    if (typed[k] || aggLit(a) || a->k == EK::Null || isBitcast(a))
      continue;
    ok = deduce(g, d->params[k].te, hasFloatLit(a) ? types.tf64 : types.ti64, bind, a->loc, true);
  }
  // a pack: the remaining arguments' types, literals by their default
  for (u32 k = d->params.n; ok && g->variadic && k < e->args.n; k++) {
    Expr* a = e->args[k];
    Type* t = typed[k];
    if (!t && (aggLit(a) || a->k == EK::Null || isBitcast(a))) {
      errorAt(a->loc, "the pack of '%s' cannot take the type of '%s' from the context", S(g->name),
              a->k == EK::Null ? "null" : isBitcast(a)       ? "bitcast"
                                      : a->k == EK::ArrayLit ? "[...]"
                                                             : "{...}");
      typed[k] = types.terr;
      ok = false;
    } else if (!t)
      t = hasFloatLit(a) ? types.tf64 : types.ti64;
    else if (bad(t))
      ok = false;
    else if (t->kind == Type::Void) {
      errorAt(a->loc, "a value without a type is no pack argument");
      ok = false;
    }
    bind.push(t ? t->plain() : t);
  }
  Vec<TypeExpr*> targs;
  for (u32 p = 0; ok && p < bind.n; p++) {
    if (!bind[p]) {
      errorAt(e->loc, "cannot infer type parameter '%s' of '%s' from the arguments, give it: '%s<...>(...)'", S(g->params[p]), S(g->name), S(g->name));
      ok = false;
      break;
    }
    TypeExpr* te = m.A.make<TypeExpr>();
    te->k = TypeExpr::Bound;
    te->loc = e->loc;
    te->bound = bind[p];
    targs.push(te);
  }
  Func* f = ok ? instFn(e->sym, m.A.slice(targs), e->loc) : nullptr;
  if (!f) {
    for (u32 k = 0; k < e->args.n; k++)
      if (!typed[k])
        expr(e->args[k], nullptr);
    return types.terr;
  }
  e->fn = f;
  if (f != fn)
    f->used = true;
  checkArity(e->loc, S(g->name), f, e->args.n, 0);
  for (u32 k = 0; k < e->args.n; k++) {
    Type* pt = k < f->params.n ? f->params[k].var->ty : nullptr;
    Type* at = nullptr;
    if (typed[k]) {
      at = typed[k];
      if (pt)
        same(e->args[k]->loc, at, pt);
    } else if (pt) {
      at = value(e->args[k], pt);
      same(e->args[k]->loc, at, pt);
    } else {
      expr(e->args[k], nullptr);
    }
    if (pt && at && noCopy(pt) && !bad(at) && !isMoveVal(e->args[k]))
      copied(e->args[k]->loc, pt);
  }
  padDefaults(f, e->args);
  return f->ret;
}

// --- RAII overlay desugaring: local ctors/dtors, param dtors, drop flags, moves ---
// Lowers high-level RAII constructs to core SK::Defer, plain bool drop-flag
// locals, guarded SK::If dtor calls, and EK::Block moves before IR lowering.
void Sema::desugarRaii(Func* f) {
  if (!f->body)
    return;
  struct RaiiDesugar {
    Sema& S;
    Func* f;
    Vec<Var*> dropFlags;

    Var* mkSynVar(Type* ty, bool mem, const Loc& l) {
      Var* v = S.m.A.make<Var>();
      v->loc = l;
      v->ty = ty;
      v->mut = true;
      v->mem = mem;
      v->read = true;
      v->id = f->vars.n;
      f->vars.push(v);
      return v;
    }
    Var* dropFlagOf(Var* v) const { return v && v->id < dropFlags.n ? dropFlags[v->id] : nullptr; }
    Expr* mkVarRef(Var* v, const Loc& l) {
      Expr* e = S.mkExpr(EK::Name, l);
      e->var = v;
      e->ty = v->ty;
      return e;
    }
    Stmt* mkSetFlag(Var* df, bool val, const Loc& l) {
      Expr* b = S.mkExpr(EK::Bool, l);
      b->ival = val ? 1 : 0;
      b->ty = types.tbool;
      Stmt* a = S.mkStmt(SK::Assign, l);
      a->lhs = mkVarRef(df, l);
      a->e = b;
      return a;
    }
    Stmt* mkDtorStmt(Var* v, Func* dtor, const Loc& l) {
      Expr* self = S.mkExpr(EK::AddrOf, l);
      self->a = mkVarRef(v, l);
      self->ty = types.ptr(v->ty);
      Stmt* s = S.mkStmt(SK::Expr, l);
      s->e = S.mkCall(dtor, self, l);
      s->e->ty = types.tvoid;
      return s;
    }
    Stmt* mkGuardedDefer(Var* v, Stmt* dtorStmt, const Loc& l) {
      Stmt* body = dtorStmt;
      if (Var* df = dropFlagOf(v)) {
        Stmt* ifs = S.mkStmt(SK::If, l);
        ifs->e = mkVarRef(df, l);
        ifs->then_ = dtorStmt;
        body = ifs;
      }
      Stmt* def = S.mkStmt(SK::Defer, l);
      def->then_ = body;
      return def;
    }

    RIVR_NOINLINE void expr(Expr* e) {
      if (!e)
        return;
      switch (e->k) {
      case EK::Move: {
        Var* v = e->a && e->a->k == EK::Name ? e->a->var : nullptr;
        if (Var* df = dropFlagOf(v)) {
          Vec<Stmt*> seq;
          seq.push(mkSetFlag(df, false, e->loc));
          Stmt* tail = S.mkStmt(SK::Expr, e->loc);
          tail->e = e->a;
          tail->tail = true;
          tail->ty = e->ty;
          seq.push(tail);
          Stmt* blk = S.mkBlock(seq, e->loc);
          blk->tail = true;
          blk->ty = e->ty;
          e->k = EK::Block;
          e->st = blk;
          e->a = nullptr;
        } else if (e->a) {
          Expr* inner = e->a;
          *e = *inner;
          expr(e);
        }
        return;
      }
      case EK::Unary:
      case EK::Deref:
      case EK::AddrOf:
      case EK::Cast:
      case EK::Field:
        expr(e->a);
        return;
      case EK::Binary:
      case EK::Index:
        expr(e->a);
        expr(e->b);
        return;
      case EK::Call:
        expr(e->a);
        for (Expr* a : e->args)
          expr(a);
        return;
      case EK::ArrayLit:
      case EK::StructLit:
      case EK::Ctor:
        for (Expr* a : e->args)
          expr(a);
        return;
      case EK::If:
      case EK::Block:
      case EK::Switch:
        stmt(e->st, nullptr);
        return;
      default:
        return;
      }
    }

    RIVR_NOINLINE void stmt(Stmt* s, Vec<Stmt*>* out) {
      if (!s)
        return;
      switch (s->k) {
      case SK::Block: {
        Vec<Stmt*> nb;
        for (Stmt* c : s->body)
          stmt(c, &nb);
        s->body = S.m.A.slice(nb);
        if (out)
          out->push(s);
        return;
      }
      case SK::Let: {
        expr(s->e);
        Expr* ctor = s->lhs;
        Stmt* dtor = s->else_;
        s->lhs = nullptr;
        s->else_ = nullptr;
        if (ctor || dtor) {
          if (ctor)
            expr(ctor);
          Vec<Stmt*> seq;
          Stmt* letSt = out ? s : S.m.A.make<Stmt>();
          if (!out)
            *letSt = *s;
          seq.push(letSt);
          if (ctor) {
            Stmt* cs = S.mkStmt(SK::Expr, ctor->loc);
            cs->e = ctor;
            seq.push(cs);
          }
          if (dtor) {
            if (Var* df = dropFlagOf(letSt->var))
              seq.push(mkSetFlag(df, true, letSt->loc));
            seq.push(mkGuardedDefer(letSt->var, dtor, letSt->loc));
          }
          if (out) {
            for (Stmt* x : seq)
              out->push(x);
          } else {
            Loc l = s->loc;
            *s = Stmt{};
            s->k = SK::Block;
            s->loc = l;
            s->body = S.m.A.slice(seq);
          }
        } else if (out) {
          out->push(s);
        }
        return;
      }
      case SK::Assign: {
        if (!s->list.n && s->lhs && s->lhs->ty && s->lhs->ty->plain()->kind == Type::Struct) {
          if (s->lhs->k == EK::Name && s->e && s->e->k == EK::Move && s->lhs->var == s->e->a->var) {
            if (!out) {
              Loc l = s->loc;
              *s = Stmt{};
              s->k = SK::Block;
              s->loc = l;
            }
            return;
          }
          if (Func* dtor = s->lhs->ty->plain()->sd->dtor) {
            expr(s->e);
            expr(s->lhs);
            Loc l = s->loc;
            Type* lt = s->lhs->ty;
            Var* tmp = mkSynVar(lt, true, l);
            Vec<Stmt*> seq;
            Stmt* letTmp = S.mkStmt(SK::Let, l);
            letTmp->var = tmp;
            letTmp->e = s->e;
            seq.push(letTmp);
            if (s->lhs->k == EK::Name) {
              Var* lv = s->lhs->var;
              Stmt* ds = mkDtorStmt(lv, dtor, l);
              if (Var* df = dropFlagOf(lv)) {
                Stmt* ifs = S.mkStmt(SK::If, l);
                ifs->e = mkVarRef(df, l);
                ifs->then_ = ds;
                seq.push(ifs);
                seq.push(mkSetFlag(df, true, l));
              } else {
                seq.push(ds);
              }
              Stmt* as = S.mkStmt(SK::Assign, l);
              as->lhs = s->lhs;
              as->e = mkVarRef(tmp, l);
              seq.push(as);
            } else {
              Type* pt = types.ptr(lt);
              Var* dst = mkSynVar(pt, false, l);
              Expr* ao = S.mkExpr(EK::AddrOf, l);
              ao->a = s->lhs;
              ao->ty = pt;
              Stmt* letDst = S.mkStmt(SK::Let, l);
              letDst->var = dst;
              letDst->e = ao;
              seq.push(letDst);
              Stmt* ds = S.mkStmt(SK::Expr, l);
              ds->e = S.mkCall(dtor, mkVarRef(dst, l), l);
              ds->e->ty = types.tvoid;
              seq.push(ds);
              Expr* dr = S.mkExpr(EK::Deref, l);
              dr->a = mkVarRef(dst, l);
              dr->ty = lt;
              Stmt* as = S.mkStmt(SK::Assign, l);
              as->lhs = dr;
              as->e = mkVarRef(tmp, l);
              seq.push(as);
            }
            *s = Stmt{};
            s->k = SK::Block;
            s->loc = l;
            s->body = S.m.A.slice(seq);
            if (out)
              out->push(s);
            return;
          }
        }
        expr(s->lhs);
        expr(s->e);
        for (Expr* x : s->list)
          expr(x);
        if (out)
          out->push(s);
        return;
      }
      case SK::Expr:
      case SK::Throw:
        expr(s->e);
        break;
      case SK::If:
        expr(s->e);
        stmt(s->then_, nullptr);
        stmt(s->else_, nullptr);
        break;
      case SK::While:
        expr(s->e);
        stmt(s->then_, nullptr);
        stmt(s->else_, nullptr);
        break;
      case SK::Return:
        expr(s->e);
        for (Expr* x : s->list)
          expr(x);
        break;
      case SK::Switch:
        expr(s->e);
        for (Case& c : s->cases)
          stmt(c.body, nullptr);
        break;
      case SK::Defer:
        stmt(s->then_, nullptr);
        break;
      case SK::Inline:
        for (Stmt* c : s->body)
          stmt(c, nullptr);
        break;
      case SK::Asm:
        if (s->asm_) {
          for (AsmOp& o : s->asm_->outs)
            expr(o.e);
          for (AsmOp& o : s->asm_->ins)
            expr(o.e);
        }
        break;
      default:
        break;
      }
      if (out)
        out->push(s);
    }
  };

  RaiiDesugar d{*this, f, {}};
  u32 origVars = f->vars.n;
  for (u32 k = 0; k < origVars; k++) {
    Var* v = f->vars[k];
    if (v->everMoved && v->ty && v->ty->plain()->kind == Type::Struct && v->ty->plain()->sd->dtor) {
      if (d.dropFlags.n <= v->id)
        d.dropFlags.resize(v->id + 1);
      d.dropFlags[v->id] = d.mkSynVar(types.tbool, false, v->loc);
    }
  }
  d.stmt(f->body, nullptr);

  // parameter destructors: guarded defers at function entry (run LIFO on exit)
  Vec<Stmt*> pre;
  for (Param& p : f->params) {
    Var* v = p.var;
    if (v && v->ty && v->ty->plain()->kind == Type::Struct && v->ty->plain()->sd->dtor) {
      if (Var* df = d.dropFlagOf(v))
        pre.push(d.mkSetFlag(df, true, p.loc));
      pre.push(d.mkGuardedDefer(v, d.mkDtorStmt(v, v->ty->plain()->sd->dtor, p.loc), p.loc));
    }
  }
  if (pre.n) {
    if (f->body->k == SK::Block) {
      for (Stmt* c : f->body->body)
        pre.push(c);
      f->body->body = m.A.slice(pre);
    } else {
      bool tail = f->body->tail;
      Type* ty = f->body->ty;
      Loc l = f->body->loc;
      pre.push(f->body);
      Stmt* blk = mkBlock(pre, l);
      blk->tail = tail;
      blk->ty = ty;
      f->body = blk;
    }
  }
}
