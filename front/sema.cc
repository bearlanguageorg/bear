// rivr - name resolution, type layout, constant evaluation and sema driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sema.h"
#include "codegen/target.h"
#include <cfenv>
#include <charconv>
#include <cmath>

Types types;

RIVR_NOINLINE u64 Type::size() const {
  switch (kind) {
  case Void: return 0;
  case Bool: return 1;
  case Int:
  case Float: return bits / 8;
  case Ptr:
  case Fn: return types.ptrBytes;
  case Array: return elem->size() * len;
  case Struct: return sd->size;
  case Error: return 0;
  }
  return 0;
}

u32 Type::align() const {
  switch (kind) {
  case Array: return elem->align();
  case Struct: return sd->align;
  case Void:
  case Error: return 1;
  default: return types.maxAlign && size() > types.maxAlign ? types.maxAlign : (u32)size();
  }
}

RIVR_NOINLINE void Types::init(u32 pb, u32 ma) {
  fns.clear();
  multis.clear();
  A.reset();
  ptrBytes = pb;
  maxAlign = ma;
  auto mkInt = [&](u8 bits, bool sign) { Type* t = A.make<Type>(); t->kind = Type::Int; t->bits = bits; t->sign = sign; return t; };
  terr = A.make<Type>();
  terr->kind = Type::Error;
  tvoid = A.make<Type>();
  tbool = A.make<Type>();
  tbool->kind = Type::Bool;
  ti8 = mkInt(8, true);
  ti16 = mkInt(16, true);
  ti32 = mkInt(32, true);
  ti64 = mkInt(64, true);
  tu8 = mkInt(8, false);
  tu16 = mkInt(16, false);
  tu32 = mkInt(32, false);
  tu64 = mkInt(64, false);
  tisize = mkInt((u8)(pb * 8), true);
  tusize = mkInt((u8)(pb * 8), false);
  tisize->word = tusize->word = true;
  auto mkFloat = [&](u8 bits) { Type* t = A.make<Type>(); t->kind = Type::Float; t->bits = bits; t->sign = true; return t; };
  tf16 = mkFloat(16);
  tf32 = mkFloat(32);
  tf64 = mkFloat(64);
}

Type* Types::ptr(Type* e) {
  if (e->isErr())
    return e;
  if (!e->ptrTo) {
    Type* t = A.make<Type>();
    t->kind = Type::Ptr;
    t->elem = e;
    e->ptrTo = t;
  }
  return e->ptrTo;
}

// a volatile array is an array of volatile elements
RIVR_NOINLINE Type* Types::volat(Type* t) {
  if (t->vol || t->isErr() || t->kind == Type::Void)
    return t;
  if (t->kind == Type::Array)
    return array(volat(t->elem), t->len);
  if (!t->volTo) {
    Type* q = A.make<Type>();
    q->kind = t->kind;
    q->bits = t->bits;
    q->sign = t->sign;
    q->elem = t->elem;
    q->len = t->len;
    q->sd = t->sd;
    q->ed = t->ed;
    for (Type* p : t->params)
      q->params.push(p);
    q->vol = true;
    q->base = t;
    t->volTo = q;
  }
  return t->volTo;
}

bool Type::anyVol() const {
  if (vol)
    return true;
  if (kind == Array)
    return elem->anyVol();
  if (kind == Struct)
    for (Field& f : sd->fields)
      if (f.ty && f.ty->anyVol())
        return true;
  return false;
}

Type* Types::fn(Type* ret, const Vec<Type*>& ps) {
  for (Type* f : fns) {
    bool same = f->elem == ret && f->params.n == ps.n;
    for (u32 k = 0; same && k < ps.n; k++)
      same = f->params[k] == ps[k];
    if (same)
      return f;
  }
  Type* t = A.make<Type>();
  t->kind = Type::Fn;
  t->elem = ret;
  for (Type* p : ps)
    t->params.push(p);
  fns.push(t);
  return t;
}

// a struct of the results in C layout (fields 0, 1, ...), named after them
Type* Types::multi(const Vec<Type*>& rs) {
  for (Type* t : multis) {
    bool same = t->params.n == rs.n;
    for (u32 k = 0; same && k < rs.n; k++)
      same = t->params[k] == rs[k];
    if (same)
      return t;
  }
  StructDecl* d = A.make<StructDecl>();
  Vec<Field> fs;
  std::string name = "(";
  u64 off = 0;
  for (u32 k = 0; k < rs.n; k++) {
    Field f;
    f.name = strtab.internf("%u", k);
    f.ty = rs[k];
    f.off = alignUp(off, rs[k]->align());
    off = f.off + rs[k]->size();
    if (rs[k]->align() > d->align)
      d->align = rs[k]->align();
    fs.push(f);
    if (k)
      name += ", ";
    name += typeName(rs[k]);
  }
  d->fields = A.slice(fs);
  d->size = alignUp(off, d->align);
  d->state = 2;
  d->multi = true;
  d->name = strtab.internf("%s)", name.c_str());
  Type* t = A.make<Type>();
  t->kind = Type::Struct;
  t->sd = d;
  d->ty = t;
  for (Type* r : rs)
    t->params.push(r);
  multis.push(t);
  return t;
}

Type* Types::array(Type* e, u64 n) {
  if (e->isErr())
    return e;
  for (Type* a : e->arrays)
    if (a->len == n)
      return a;
  Type* t = A.make<Type>();
  t->kind = Type::Array;
  t->elem = e;
  t->len = n;
  e->arrays.push(t);
  return t;
}

static void appendU64(std::string& s, u64 v) {
  char buf[32];
  int n = snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v);
  if (n > 0)
    s.append(buf, (size_t)n);
}

RIVR_NOINLINE static void typeStr(Type* t, std::string& s) {
  if (t->vol)
    s += "volatile ";
  switch (t->kind) {
  case Type::Void: s += "void"; break;
  case Type::Error: s += "<error>"; break;
  case Type::Bool: s += "bool"; break;
  case Type::Int:
    if (t->ed)
      s += S(t->ed->name);
    else {
      s += t->sign ? 'i' : 'u';
      if (t->word)
        s += "size";
      else
        appendU64(s, t->bits);
    }
    break;
  case Type::Float:
    s += 'f';
    appendU64(s, t->bits);
    break;
  case Type::Struct: s += S(t->sd->name); break;
  case Type::Ptr:
    s += '*';
    typeStr(t->elem, s);
    break;
  case Type::Fn:
    s += "fn";
    if (t->elem->kind != Type::Void) {
      s += ' ';
      typeStr(t->elem, s);
    }
    for (u32 j = 0; j < t->params.n; j++) {
      s += j ? ", " : "(";
      typeStr(t->params[j], s);
    }
    s += t->params.n ? ")" : "()";
    break;
  case Type::Array:
    s += '[';
    appendU64(s, t->len);
    s += ']';
    typeStr(t->elem, s);
    break;
  }
}

// valid until as many later calls as one message may name types
const char* typeName(Type* t) {
  static std::string names[4];
  static u32 k = 0;
  std::string& s = names[k++ % countof(names)];
  s.clear();
  typeStr(t, s);
  return s.c_str();
}

// a function or generic function of the name (before builtins)
bool Sema::defined(Sym s) {
  if (findFn(s))
    return true;
  Generic* g = visible(genBySym, s);
  return g && !g->isStruct;
}

Var* Sema::lookupLocal(Sym s) {
  if (s < localHead.n) {
    i32 idx = localHead[s];
    if (idx >= (i32)scopeBase)
      return scope[(u32)idx].var;
  }
  return nullptr;
}

Var* Sema::lookup(Sym s) {
  if (Var* v = lookupLocal(s))
    return v;
  Var* g = visible(globalBySym, s);
  if (g)
    global(g);
  return g;
}

// a module variable, checked on first use: constant initializers may use
// others; its own address only with a declared type
void Sema::global(Var* v) {
  if (v->state == 2)
    return;
  if (v->state == 1) {
    if (!v->ty) {
      errorAt(v->loc, "the type of '%s' depends on its own initializer", S(v->name));
      v->ty = types.terr;
    }
    return;
  }
  v->state = 1;
  Stmt* s = v->decl;
  FileScope fs(curFile, v->loc.file);
  Func* outer = fn;
  u32 base = scopeBase;
  fn = nullptr;
  scopeBase = scope.n;
  Type* t = s->te ? resolveDecl(s->te, s->e) : nullptr;
  if (t)
    v->ty = t;
  if (s->e) {
    u32 mark = errorCount();
    Type* it = init(s->e, t);
    if (t)
      same(s->e->loc, it, t);
    else
      t = it;
    constInit(s->e, mark);
  } else {
    if (!s->mut)
      errorAt(s->loc, "'const' needs an initializer");
    if (!t) {
      errorAt(s->loc, "'auto' needs an initializer");
      t = types.terr;
    }
  }
  fn = outer;
  scopeBase = base;
  v->ty = t;
  // no code runs before main yet
  for (Type* e = t->plain(); e; e = e->kind == Type::Array ? e->elem->plain() : nullptr)
    if (e->kind == Type::Struct && (hasCtors(e->sd) || needsDtor(e->sd) || s->ctor)) {
      errorAt(s->loc, "globals of '%s', which has a constructor or destructor, are not supported yet", S(e->sd->name));
      break;
    }
  // a const scalar is a named constant
  if (!s->mut && s->e && s->e->k != EK::ArrayLit && t->kind != Type::Array && t->kind != Type::Struct && !t->vol)
    v->value = s->e;
  v->state = 2;
}

bool Sema::cerror(const Loc& l, const char* msg) {
  errorAt(l, "%s in a constant expression", msg);
  cfail = true;
  return false;
}

RIVR_NOINLINE u64 Sema::wrap(u64 v, Type* t) {
  if (t->kind == Type::Bool)
    return v != 0;
  u32 w = t->kind == Type::Ptr || t->kind == Type::Fn ? types.ptrBytes * 8 : t->isInt() ? t->bits
                                                                                        : 64;
  if (w >= 64)
    return v;
  u32 sh = 64 - w;
  return t->sign && t->isInt() ? (u64)((i64)(v << sh) >> sh) : (v << sh) >> sh;
}

double Sema::fval(u64 v, Type* t) {
  if (t->bits == 16)
    return decodeFloat(IT_F16, (i64)v);
  if (t->bits == 32) {
    float f;
    u32 u = (u32)v;
    memcpy(&f, &u, 4);
    return f;
  }
  double d;
  memcpy(&d, &v, 8);
  return d;
}

// a double rounded to t, exact for f64
u64 Sema::fbits(double d, Type* t) {
  if (t->bits == 16)
    return (u64)encodeFloat(IT_F16, d);
  if (t->bits == 32) {
    float f = (float)d;
    u32 u;
    memcpy(&u, &f, 4);
    return u;
  }
  u64 u;
  memcpy(&u, &d, 8);
  return u;
}

RIVR_NOINLINE bool Sema::eval(Expr* e, CVal& c) {
  Type* t = e->ty;
  if (!t || bad(t))
    return false;
  t = t->plain();
  switch (e->k) {
  case EK::Int: c.v = wrap(e->neg ? 0 - e->ival : e->ival, t); return true;
  case EK::Float:
  case EK::Bool: c.v = e->ival; return true;
  case EK::Str:
    c.addr = true;
    c.str = e->sym;
    return true;
  case EK::Null: c.v = 0; return true;
  case EK::Addr:
    c.addr = true;
    c.g = e->var;
    c.f = e->fn;
    c.str = e->sym;
    c.v = e->ival;
    return true;
  case EK::Name:
    if (e->fn) {
      c.addr = true;
      c.f = e->fn;
      return true;
    }
    return e->var && e->var->value && eval(e->var->value, c);
  case EK::AddrOf: return place(e->a, c);
  case EK::Unary:
    if (!eval(e->a, c) || c.addr)
      return false;
    if (e->op == T_BANG)
      c.v = !c.v;
    else if (t->isFloat())
      c.v ^= 1ull << (t->bits - 1);
    else
      c.v = wrap(e->op == T_MINUS ? 0 - c.v : ~c.v, t);
    return true;
  case EK::Binary: return binaryConst(e, t, c);
  case EK::Cast: return castConst(e, t, c);
  case EK::Call:
    if (e->builtin != BI_BITCAST || !eval(e->args[0], c) || c.addr)
      return false;
    c.v = t->isInt() ? wrap(c.v, t) : t->bits < 64 ? c.v & ((1ull << t->bits) - 1)
                                                   : c.v;
    return true;
  default: return false;
  }
}

// the address of a place within a global or an address constant
RIVR_NOINLINE bool Sema::place(Expr* p, CVal& c) {
  switch (p->k) {
  case EK::Name:
    if (!p->var || !p->var->global)
      return false;
    c.addr = true;
    c.g = p->var;
    return true;
  case EK::Field:
    if (p->a->ty->kind == Type::Ptr ? !eval(p->a, c) || !c.addr : !place(p->a, c))
      return false;
    c.v += p->ival;
    return true;
  case EK::Index: {
    Type* at = p->a->ty->plain();
    if (at->kind == Type::Array ? !place(p->a, c) : !eval(p->a, c) || !c.addr)
      return false;
    CVal i;
    if (!eval(p->b, i) || i.addr)
      return false;
    // a literal index is checked already
    if (at->kind == Type::Array && i.v >= at->len && p->b->k != EK::Int) {
      errorAt(p->b->loc, "index out of bounds for '%s'", typeName(at));
      cfail = true;
      return false;
    }
    c.v += i.v * p->ty->size();
    return true;
  }
  case EK::Deref: return eval(p->a, c) && c.addr;
  default: return false;
  }
}

bool Sema::binaryConst(Expr* e, Type* t, CVal& c) {
  CVal a, b;
  if (!eval(e->a, a) || !eval(e->b, b) || a.addr || b.addr)
    return false;
  Type* ot = e->a->ty->plain();
  Tok op = e->op;
  if (op == T_ANDAND || op == T_OROR) {
    c.v = op == T_ANDAND ? a.v && b.v : a.v || b.v;
    return true;
  }
  if (op == T_EQ || op == T_NE || op == T_LT || op == T_LE || op == T_GT || op == T_GE) {
    int r;  // -1, 0, 1, 2 unordered
    if (ot->isFloat()) {
      double x = fval(a.v, ot), y = fval(b.v, ot);
      r = x < y ? -1 : x > y ? 1
                   : x == y  ? 0
                             : 2;
    } else if (ot->isInt() || ot->kind == Type::Bool) {
      r = a.v == b.v ? 0 : (ot->sign ? (i64)a.v < (i64)b.v : a.v < b.v) ? -1
                                                                        : 1;
    } else {
      return false;
    }
    c.v = op == T_EQ ? r == 0 : op == T_NE ? r != 0
                            : op == T_LT   ? r == -1
                            : op == T_LE   ? r == -1 || r == 0
                            : op == T_GT   ? r == 1
                                           : r == 1 || r == 0;
    return true;
  }
  // f32 operations in float precision, f16 rounded once more (exact)
  if (t->isFloat()) {
    if (t->bits <= 32) {
      float x = (float)fval(a.v, t), y = (float)fval(b.v, t);
      c.v = fbits(op == T_PLUS ? x + y : op == T_MINUS ? x - y
                                     : op == T_STAR    ? x * y
                                                       : x / y,
                  t);
    } else {
      double x = fval(a.v, t), y = fval(b.v, t);
      c.v = fbits(op == T_PLUS ? x + y : op == T_MINUS ? x - y
                                     : op == T_STAR    ? x * y
                                                       : x / y,
                  t);
    }
    return true;
  }
  if (!t->isInt())
    return false;
  u32 w = t->bits;
  switch (op) {
  case T_PLUS: c.v = wrap(a.v + b.v, t); return true;
  case T_MINUS: c.v = wrap(a.v - b.v, t); return true;
  case T_STAR: c.v = wrap(a.v * b.v, t); return true;
  case T_AMP: c.v = a.v & b.v; return true;
  case T_PIPE: c.v = a.v | b.v; return true;
  case T_CARET: c.v = a.v ^ b.v; return true;
  // division by zero and the overflowing division trap or differ by target
  case T_SLASH:
  case T_PERCENT: {
    if (!b.v)
      return cerror(e->b->loc, "division by zero");
    if (!t->sign) {
      c.v = op == T_SLASH ? a.v / b.v : a.v % b.v;
      return true;
    }
    i64 x = (i64)a.v, y = (i64)b.v;
    if (y == -1 && x == (i64)wrap(1ull << (w - 1), t))
      return cerror(e->loc, "overflow of a division");
    c.v = wrap(op == T_SLASH ? (u64)(x / y) : (u64)(x % y), t);
    return true;
  }
  // shift counts beyond the width differ by target
  case T_SHL:
  case T_SHR:
    if ((e->b->ty->sign && (i64)b.v < 0) || b.v >= w)
      return cerror(e->b->loc, "shift count out of range");
    c.v = op == T_SHL ? wrap(a.v << b.v, t) : t->sign ? (u64)((i64)a.v >> b.v)
                                                      : a.v >> b.v;
    return true;
  // the count modulo the width, negative ones rotate the other way
  case T_ROTL:
  case T_ROTR: {
    u64 m = w == 64 ? ~0ull : (1ull << w) - 1, x = a.v & m;
    u32 s = (u32)b.v & (w - 1);
    if (op == T_ROTR)
      s = (w - s) & (w - 1);
    c.v = wrap(s ? ((x << s) | (x >> (w - s))) & m : x, t);
    return true;
  }
  default: return false;
  }
}

RIVR_NOINLINE bool Sema::castConst(Expr* e, Type* to, CVal& c) {
  if (!eval(e->a, c))
    return false;
  Type* from = e->a->ty->plain();
  if (c.addr)
    return to->kind == Type::Ptr || to->kind == Type::Fn || to->isInt();
  if (from->isFloat() && to->isFloat()) {
    c.v = fbits(fval(c.v, from), to);
    return true;
  }
  if (to->isFloat()) {
    // f16 through float: exact below 65520, rounded to infinity above
    if (to->bits <= 32) {
      float f = from->sign ? (float)(i64)c.v : (float)c.v;
      u32 u;
      memcpy(&u, &f, 4);
      c.v = to->bits == 16 ? fbits(f, to) : u;
    } else {
      c.v = fbits(from->sign ? (double)(i64)c.v : (double)c.v, to);
    }
    return true;
  }
  // toward zero; out of range values and NaN convert by target
  if (from->isFloat()) {
    double d = fval(c.v, from), lim = ldexp(1.0, to->bits - (to->sign ? 1 : 0));
    if (!(to->sign ? (to->bits < 64 ? d > -lim - 1.0 : d >= -lim) && d < lim : d > -1.0 && d < lim)) {
      errorAt(e->loc, "'%s' value out of range of '%s' in a constant expression", typeName(from), typeName(to));
      cfail = true;
      return false;
    }
    c.v = to->sign ? wrap((u64)(i64)d, to) : (u64)d;
    return true;
  }
  c.v = wrap(c.v, to);
  return true;
}

// e becomes the literal or address constant c
RIVR_NOINLINE void Sema::fold(Expr* e, const CVal& c) {
  Type* t = e->ty->plain();
  if (c.addr) {
    e->k = EK::Addr;
    e->var = c.g;
    e->fn = c.f;
    e->sym = c.str;
    e->ival = c.v;
    return;
  }
  if (t->isFloat()) {
    e->k = EK::Float;
    e->ival = c.v;
    return;
  }
  if (t->kind == Type::Bool) {
    e->k = EK::Bool;
    e->ival = c.v;
    return;
  }
  e->k = EK::Int;
  e->neg = t->sign && t->isInt() && (i64)c.v < 0;
  e->ival = e->neg ? 0 - c.v : c.v;
}

// a global's initializer: constant expressions, folded; not reported
// again after errors since mark
RIVR_NOINLINE void Sema::constInit(Expr* e, u32 mark) {
  if (e->k == EK::ArrayLit || e->k == EK::StructLit) {
    for (Expr* x : e->args)
      if (x)
        constInit(x, mark);
    return;
  }
  if (!e->ty || bad(e->ty))
    return;
  CVal c;
  cfail = false;
  if (eval(e, c))
    fold(e, c);
  else if (!cfail && errorCount() == mark)
    errorAt(e->loc, "a global's initializer must be a constant expression");
}

// the type of an initializer for t (null for auto)
RIVR_NOINLINE Type* Sema::init(Expr* e, Type* t) {
  if (e->k == EK::ArrayLit)
    return expr(e, t);
  if (t && t->kind == Type::Array) {
    errorAt(e->loc, "an array is initialized by an array literal");
    return types.terr;
  }
  return value(e, t);
}

// the type named s, null if s names none
Type* Sema::named(Sym s) {
  if (s < primBySym.n && primBySym[s])
    return primBySym[s];
  if (StructDecl* d = visible(structBySym, s))
    return d->ty;
  if (EnumDecl* d = visible(enumBySym, s))
    return d->ty;
  return nullptr;
}

RIVR_NOINLINE Type* Sema::resolve(TypeExpr* te) {
  switch (te->k) {
  case TypeExpr::Bound: return te->bound;
  case TypeExpr::Name: {
    if (te->params.n) {
      StructDecl* d = instStruct(te->name, te->params, te->loc);
      return d ? d->ty : types.terr;
    }
    if (Type* t = named(te->name))
      return t;
    if (visible(genBySym, te->name)) {
      errorAt(te->loc, "generic '%s' needs type arguments, '%s<...>'", S(te->name), S(te->name));
      return types.terr;
    }
    if (te->name == symF128) {
      errorAt(te->loc, "type '%s' is not supported yet", S(te->name));
      return types.terr;
    }
    errorAt(te->loc, "unknown type '%s'", S(te->name));
    return types.terr;
  }
  case TypeExpr::Ptr: return types.ptr(resolve(te->elem));
  case TypeExpr::Volatile: return types.volat(resolve(te->elem));
  case TypeExpr::Fn: {
    Type* r = te->elem ? resolve(te->elem)->plain() : types.tvoid;
    Vec<Type*> ps;
    for (TypeExpr* p : te->params) {
      Type* t = resolve(p)->plain();
      if (t->kind == Type::Array) {
        errorAt(p->loc, "array parameters are not supported, pass a pointer or a struct");
        return types.terr;
      }
      if (bad(t))
        return t;
      complete(t);
      ps.push(t);
    }
    if (bad(r))
      return r;
    if (r->kind == Type::Array) {
      errorAt(te->elem->loc, "functions cannot return arrays, return a struct or pass a pointer");
      return types.terr;
    }
    complete(r);
    return types.fn(r, ps);
  }
  // a function's results: scalars, two or more
  case TypeExpr::Multi: {
    Vec<Type*> rs;
    for (TypeExpr* p : te->params) {
      Type* t = resolve(p)->plain();
      if (bad(t))
        return t;
      if (t->kind == Type::Struct || t->kind == Type::Array || t->kind == Type::Void) {
        errorAt(p->loc, "a function with several results returns scalars, not '%s'", typeName(t));
        return types.terr;
      }
      rs.push(t);
    }
    return types.multi(rs);
  }
  case TypeExpr::Array: {
    if (!te->lenExpr) {
      errorAt(te->loc, "an array type needs its length, '[N]T'");
      return types.terr;
    }
    Type* e = resolve(te->elem);
    if (bad(e))
      return e;
    if (!arrayLen(te))
      return types.terr;
    return arrayType(e, te->len, te->loc);
  }
  }
  return types.terr;
}

Type* Sema::arrayType(Type* e, u64 len, const Loc& l) {
  if (bad(e))
    return e;
  if (!len) {
    errorAt(l, "array length must be positive");
    return types.terr;
  }
  complete(e);
  constexpr u64 MAX_SIZE = 1ull << 30;
  u64 es = e->size();
  if (len > MAX_SIZE || (es && len > MAX_SIZE / es)) {
    errorAt(l, "array too large");
    return types.terr;
  }
  return types.array(e, len);
}

Type* Sema::resolveDecl(TypeExpr* te, Expr* e) {
  if (te->k == TypeExpr::Volatile) {
    Type* t = resolveDecl(te->elem, e);
    return bad(t) ? t : types.volat(t);
  }
  if (te->k == TypeExpr::Array && !te->lenExpr) {
    if (!e || e->k != EK::ArrayLit) {
      errorAt(te->loc, "an array type needs its length, '[N]T'");
      return types.terr;
    }
    return arrayType(resolve(te->elem), e->args.n, te->loc);
  }
  return resolve(te);
}

// a name in e of a variable without a constant value
Expr* Sema::varIn(Expr* e) {
  if (!e)
    return nullptr;
  if (e->k == EK::Name)
    return e->var && !e->var->value ? e : nullptr;
  if (e->k != EK::Unary && e->k != EK::Binary && e->k != EK::Cast)
    return nullptr;
  Expr* v = varIn(e->a);
  return v || e->k != EK::Binary ? v : varIn(e->b);
}

// the length of an array type: a positive integer constant, evaluated once
bool Sema::arrayLen(TypeExpr* te) {
  if (te->sized)
    return te->len;
  te->sized = true;
  Expr* x = te->lenExpr;
  u32 mark = errorCount();
  Type* t = value(x, types.ti64);
  if (bad(t))
    return false;
  CVal c;
  cfail = false;
  if (!t->isArith() || !eval(x, c) || c.addr) {
    if (!cfail && errorCount() == mark) {
      Expr* v = varIn(x);
      if (!v)
        errorAt(x->loc, "an array length must be an integer constant");
      else
        errorAt(v->loc, "an array length must be an integer constant, '%s' %s", S(v->sym),
                v->var->mut ? "is a variable" : "has no constant initializer");
    }
    return false;
  }
  fold(x, c);
  if (c.v == 0 || (t->sign && (i64)c.v < 0)) {
    errorAt(x->loc, "array length must be positive");
    return false;
  }
  te->len = c.v;
  return true;
}

// false and an error when the types differ, unless one is already an error
// values are unqualified; a pointer converts to one to the volatile type
bool Sema::convertible(Type* got, Type* want) {
  got = got->plain();
  want = want->plain();
  if (got == want)
    return true;
  // a pointer to a derived struct is one to its bases (at offset 0)
  if (got->kind == Type::Ptr && want->kind == Type::Ptr && got->elem->plain()->kind == Type::Struct &&
      want->elem->plain()->kind == Type::Struct && (want->elem->vol || !got->elem->vol))
    for (StructDecl* b = got->elem->plain()->sd->base; b; b = b->base)
      if (b == want->elem->plain()->sd)
        return true;
  return got->kind == Type::Ptr && want->kind == Type::Ptr && want->elem->vol && want->elem->plain() == got->elem->plain();
}

bool Sema::same(const Loc& l, Type* got, Type* want) {
  if (bad(got) || bad(want) || convertible(got, want))
    return true;
  errorAt(l, "mismatched types: expected '%s', found '%s'", typeName(want), typeName(got));
  return false;
}

// a condition: a bool, or a flags enum value as 'e != 0'
void Sema::cond(Expr* e) {
  Type* t = value(e, types.tbool);
  if (bad(t) || !isFlags(t)) {
    same(e->loc, t, types.tbool);
    return;
  }
  Expr *a = mkExpr(EK::Int, e->loc), *z = mkExpr(EK::Int, e->loc);
  *a = *e;
  z->ty = t;
  *e = Expr();
  e->k = EK::Binary;
  e->op = T_NE;
  e->loc = a->loc;
  e->a = a;
  e->b = z;
  e->ty = types.tbool;
}

// float literal of type t: the bit pattern of the correctly rounded value
bool Sema::floatBits(std::string_view text, bool neg, Type* t, u64& out) {
  const char *b = text.data(), *end = b + text.size();
  if (t->bits == 32) {
    float f = 0;
    auto r = std::from_chars(b, end, f);
    if (r.ec == std::errc::result_out_of_range)
      return false;
    if (neg)
      f = -f;
    u32 u;
    memcpy(&u, &f, 4);
    out = u;
  } else {
    double d = 0;
    auto r = std::from_chars(b, end, d);
    if (r.ec == std::errc::result_out_of_range)
      return false;
    if (t->bits == 16) {
      d = halfMidpoint(text, d);
      if (neg)
        d = -d;
      u16 h = (u16)encodeFloat(IT_F16, d);
      if ((h & 0x7c00u) == 0x7c00u)
        return false;
      out = h;
    } else {
      if (neg)
        d = -d;
      memcpy(&out, &d, 8);
    }
  }
  return true;
}

// f16 through double rounds twice: a d on a midpoint of f16 values
// becomes the decimal's rounding down or up, the side it lies on
double Sema::halfMidpoint(std::string_view text, double d) {
  int e;
  frexp(d, &e);
  double ulp = ldexp(1.0, e - 11 < -24 ? -24 : e - 11);
  if (!(d < 65536.0) || fmod(d, ulp) != ulp / 2)
    return d;
  std::string z(text);
  std::fesetround(FE_DOWNWARD);
  double lo = strtod(z.c_str(), nullptr);
  std::fesetround(FE_UPWARD);
  double hi = strtod(z.c_str(), nullptr);
  std::fesetround(FE_TONEAREST);
  return lo < d ? lo : hi > d ? hi
                              : d;
}

Type* Sema::floatLitType(Expr* e, Type* ex) {
  Type* t = ex && ex->isFloat() ? ex : types.tf64;
  if (!floatBits(S(e->sym), e->neg, t, e->ival))
    errorAt(e->loc, "floating-point literal out of range for '%s'", typeName(t));
  return t;
}

// an integer literal in float context becomes a float literal, if exact
Type* Sema::intToFloatLit(Expr* e, Type* t) {
  u64 v = e->ival;
  bool exact;
  if (t->bits == 16) {
    e->ival = (u64)encodeFloat(IT_F16, (double)v);
    exact = v <= 65504 && decodeFloat(IT_F16, (i64)e->ival) == (double)v;
    e->ival |= e->neg ? 0x8000 : 0;
  } else if (t->bits == 32) {
    float f = (float)v;
    exact = f < 18446744073709551616.0f && (u64)f == v;
    if (e->neg)
      f = -f;
    u32 u;
    memcpy(&u, &f, 4);
    e->ival = u;
  } else {
    double d = (double)v;
    exact = d < 18446744073709551616.0 && (u64)d == v;
    if (e->neg)
      d = -d;
    memcpy(&e->ival, &d, 8);
  }
  if (!exact)
    errorAt(e->loc, "integer literal is not exactly representable as '%s'", typeName(t));
  e->k = EK::Float;
  return t;
}

// a variable, its fields and elements: sizeof's and countof's operands
bool Sema::varPath(Expr* e) {
  while (e->k == EK::Field || e->k == EK::Index)
    e = e->a;
  return e->k == EK::Name;
}

Type* Sema::litType(Expr* e, Type* ex) {
  if (ex && ex->isFloat())
    return intToFloatLit(e, ex);
  // untyped literals do not become enums, but 0 is the empty set of a flags enum
  Type* t = ex && (ex->isArith() || (isFlags(ex) && e->ival == 0)) ? ex : types.ti64;
  u64 v = e->ival;
  if (t->sign) {
    u64 lim = 1ull << (t->bits - 1);
    if (e->neg ? v > lim : v >= lim)
      errorAt(e->loc, "literal out of range for '%s'", typeName(t));
  } else {
    if (e->neg && v)
      errorAt(e->loc, "negative literal for unsigned type '%s'", typeName(t));
    else if (t->bits < 64 && (v >> t->bits))
      errorAt(e->loc, "literal out of range for '%s'", typeName(t));
  }
  return t;
}

// untyped literal expression, adopts the type of its context
bool Sema::isLit(Expr* e) {
  switch (e->k) {
  case EK::Int:
  case EK::Float:
  case EK::SizeOf:
  case EK::Null: return true;
  case EK::Unary: return e->op != T_BANG && isLit(e->a);
  case EK::Binary:
    switch (e->op) {
    case T_PLUS:
    case T_MINUS:
    case T_STAR:
    case T_SLASH:
    case T_PERCENT:
    case T_AMP:
    case T_PIPE:
    case T_CARET:
    case T_SHL:
    case T_SHR:
    case T_ROTL:
    case T_ROTR:
      return isLit(e->a) && isLit(e->b);
    default: return false;
    }
  default: return false;
  }
}

// a literal expression containing a float literal defaults to f64
bool Sema::hasFloatLit(Expr* e) {
  if (e->k == EK::Float)
    return true;
  return (e->k == EK::Unary || e->k == EK::Binary) && (hasFloatLit(e->a) || (e->k == EK::Binary && e->b && hasFloatLit(e->b)));
}

// the value read from a volatile place is not volatile
Type* Sema::value(Expr* e, Type* ex) {
  Type* t = expr(e, ex ? ex->plain() : nullptr);
  if (t->kind == Type::Array) {
    errorAt(e->loc, "array cannot be used as a value");
    return e->ty = types.terr;
  }
  if (t->kind == Type::Void) {
    errorAt(e->loc, "void value used");
    return e->ty = types.terr;
  }
  return t->plain();
}

// C layout of a struct, its by-value field types laid out first
void Sema::complete(Type* t) {
  while (t->kind == Type::Array)
    t = t->elem;
  if (t->kind == Type::Struct)
    layout(t->sd);
}

RIVR_NOINLINE void Sema::layout(StructDecl* d) {
  if (d->state == 2)
    return;
  FileScope fs(curFile, d->loc.file);
  if (d->state == 1) {
    errorAt(d->loc, "%s '%s' contains itself", d->what(), S(d->name));
    return;
  }
  d->state = 1;
  constexpr u64 MAX_SIZE = 1ull << 30;
  u64 off = 0;
  bool tooBig = false;
  for (u32 k = 0; k < d->fields.n; k++) {
    Field& f = d->fields[k];
    for (u32 j = 0; j < k; j++)
      if (d->fields[j].name == f.name)
        errorAt(f.loc, "duplicate field '%s'", S(f.name));
    f.ty = resolve(f.te);
    complete(f.ty);
    u32 al = f.ty->align();
    if (al > d->align)
      d->align = al;
    u64 fsz = f.ty->size();
    if (d->isUnion) {
      f.off = 0;
      if (fsz > off)
        off = fsz;
    } else {
      u64 ao = alignUp(off, al);
      f.off = ao;
      if (ao > MAX_SIZE || fsz > MAX_SIZE - ao) {
        tooBig = true;
        off = MAX_SIZE;
      } else
        off = ao + fsz;
    }
  }
  u64 total = alignUp(off, d->align);
  if (tooBig || total > MAX_SIZE) {
    errorAt(d->loc, "%s '%s' too large", d->what(), S(d->name));
    total = 0;
  }
  d->size = total;
  d->state = 2;
}

// Enum.Item becomes an integer literal of the enum type
Type* Sema::enumItem(Expr* e, EnumDecl* d) {
  if (!d->valued)
    enumValues(d);
  for (EnumItem& it : d->items)
    if (it.name == e->sym) {
      if (!it.done) {
        errorAt(e->loc, "'%s.%s' is used before its value is known", S(d->name), S(it.name));
        return types.terr;
      }
      e->k = EK::Int;
      e->neg = it.v < 0 && d->ty->sign;
      e->ival = e->neg ? 0 - (u64)it.v : (u64)it.v;
      return d->ty;
    }
  errorAt(e->loc, "enum '%s' has no item '%s'", S(d->name), S(e->sym));
  return types.terr;
}

// an enum's type: an integer of its base type
void Sema::enumType(EnumDecl* d) {
  FileScope fs(curFile, d->loc.file);
  Type* b = d->base ? resolve(d->base) : types.ti32;
  if (!bad(b) && !b->isArith()) {
    errorAt(d->base->loc, "an enum's base is an integer type, not '%s'", typeName(b));
    b = types.ti32;
  }
  if (bad(b))
    b = types.ti32;
  Type* t = types.A.make<Type>();
  t->kind = Type::Int;
  t->bits = b->bits;
  t->sign = b->sign;
  t->ed = d;
  d->ty = t;
}

// item values: constants, else the next one past the previous, within the
// base type; evaluated on first use
void Sema::enumValues(EnumDecl* d) {
  FileScope fs(curFile, d->loc.file);
  d->valued = true;
  Func* outer = fn;
  u32 base = scopeBase;
  fn = nullptr;
  scopeBase = scope.n;
  Type* b = d->ty;
  i64 next = 0;
  // a u64 base takes its values as u64, up to the top bit
  bool wide = !b->sign && b->bits >= 64, uv = false, past = false;
  for (u32 k = 0; k < d->items.n; k++) {
    EnumItem& it = d->items[k];
    for (u32 j = 0; j < k; j++)
      if (d->items[j].name == it.name)
        errorAt(it.loc, "duplicate item '%s'", S(it.name));
    if (it.value) {
      past = false;
      u32 mark = errorCount();
      Type* vt = value(it.value, wide ? types.tu64 : types.ti64);
      CVal c;
      cfail = false;
      if (!bad(vt) && (!vt->isInt() || !eval(it.value, c) || c.addr)) {
        if (!cfail && errorCount() == mark)
          errorAt(it.value->loc, "an enum item's value must be an integer constant");
      } else if (!bad(vt)) {
        fold(it.value, c);
        next = (i64)c.v;
        uv = !vt->sign;
      }
    } else if (!wide)
      uv = false;
    it.v = next;
    it.done = true;
    bool fits = b->sign ? (uv ? next >= 0 && (b->bits >= 64 || next < (1ll << (b->bits - 1)))
                              : (b->bits >= 64 || (next >= -(1ll << (b->bits - 1)) && next < (1ll << (b->bits - 1)))))
                        : (next >= 0 || (wide && uv)) && (b->bits >= 64 || (u64)next >> b->bits == 0);
    if (past)
      errorAt(it.loc, "item '%s' after the largest '%c%u' does not fit", S(it.name), b->sign ? 'i' : 'u', b->bits);
    else if (!fits) {
      if (uv)
        errorAt(it.loc, "item '%s' = %llu does not fit '%c%u'", S(it.name), (unsigned long long)(u64)next, b->sign ? 'i' : 'u', b->bits);
      else
        errorAt(it.loc, "item '%s' = %lld does not fit '%c%u'", S(it.name), (long long)next, b->sign ? 'i' : 'u', b->bits);
    }
    // the next value in 64 bits, a wide base's past the top bit as u64
    past = wide ? (u64)next == ~0ull : next == INT64_MAX;
    uv |= wide && next == INT64_MAX;
    next = (i64)((u64)next + 1);
  }
  fn = outer;
  scopeBase = base;
}

// the field of e (struct or pointer to struct of type bt), e->ival its offset
Type* Sema::field(Expr* e, Type* bt) {
  if (bad(bt))
    return bt;
  Type* st = bt->kind == Type::Ptr ? bt->elem : bt;
  if (st->kind != Type::Struct) {
    errorAt(e->loc, "field access on '%s', not a struct or union", typeName(bt));
    return types.terr;
  }
  // the base parts are at offset 0, so are their fields
  for (StructDecl* d = st->sd; d; d = d->base)
    for (Field& f : d->fields)
      if (f.name == e->sym) {
        if (!access(d, f.pub))
          denied(e->loc, d, "field", f.name);
        e->ival = f.off;
        return st->vol ? types.volat(f.ty) : f.ty;
      }
  if (memberFn(st->sd, e->sym)) {
    errorAt(e->loc, "member function '%s' of '%s' is called, not used as a value", S(e->sym), S(st->sd->name));
    return types.terr;
  }
  errorAt(e->loc, "%s '%s' has no field '%s'", st->sd->what(), S(st->sd->name), S(e->sym));
  return types.terr;
}

// a struct literal of its context's type (plain data), its values then
// one per field, null for zero
Type* Sema::structLit(Expr* e, Type* ex) {
  Type* st = ex ? ex->plain() : nullptr;
  if (st && e->ty == st)
    return st;
  if (!st || st->kind != Type::Struct || st->sd->multi) {
    if (!ex || !bad(ex))
      errorAt(e->loc, "a struct literal needs a struct type from its context");
    return types.terr;
  }
  StructDecl* d = st->sd;
  complete(st);
  const char* has = hasCtors(d) ? "a constructor" : needsDtor(d) ? "a destructor"
                                                : d->base        ? "a base"
                                                : polymorphic(d) ? "virtual member functions"
                                                                 : nullptr;
  if (has) {
    errorAt(e->loc, "no struct literal of '%s', which has %s", S(d->name), has);
    return types.terr;
  }
  Slice<Field> fs = d->fields;
  Vec<Expr*> vals;
  vals.assign(fs.n, nullptr);
  u32 given = 0;
  for (u32 k = 0; k < e->args.n; k++) {
    u32 j = k;
    if (e->names.n) {
      if (!e->names[k])
        continue;
      for (j = 0; j < fs.n && fs[j].name != e->names[k]; j++) {
      }
      if (j == fs.n) {
        errorAt(e->args[k]->loc, "%s '%s' has no field '%s'", d->what(), S(d->name), S(e->names[k]));
        continue;
      }
      if (vals[j]) {
        errorAt(e->args[k]->loc, "field '%s' is given twice", S(fs[j].name));
        continue;
      }
    } else if (j >= fs.n) {
      errorAt(e->args[k]->loc, "%u values for the %u fields of '%s'", e->args.n, fs.n, S(d->name));
      break;
    }
    if (!e->args[k])
      continue;
    if (d->isUnion && given++) {
      errorAt(e->args[k]->loc, "a literal of union '%s' gives one field", S(d->name));
      break;
    }
    vals[j] = e->args[k];
  }
  for (u32 k = 0; k < fs.n; k++) {
    Expr* x = vals[k];
    if (!x)
      continue;
    if (!access(d, fs[k].pub))
      denied(x->loc, d, "field", fs[k].name);
    same(x->loc, init(x, fs[k].ty), fs[k].ty);
  }
  e->args = m.A.slice(vals);
  e->names = Slice<Sym>{};
  return st;
}

void Sema::visibleFns(Sym s, Vec<Func*>& out) {
  out.clear();
  for (Func* x = s < fnBySym.n ? fnBySym[s] : nullptr; x; x = x->nextSame)
    if (x->loc.file == curFile)
      out.push(x);
  u32 nlocal = out.n;
  for (Func* x = s < fnBySym.n ? fnBySym[s] : nullptr; x; x = x->nextSame) {
    if (x->loc.file == curFile || !x->pub)
      continue;
    bool shadowed = false;
    for (u32 k = 0; k < nlocal; k++) {
      signature(out[k]);
      signature(x);
      if (sameParams(out[k], x)) {
        shadowed = true;
        break;
      }
    }
    if (!shadowed)
      out.push(x);
  }
}

bool Sema::sameParams(Func* a, Func* b) {
  u32 sa = a->member && a->member != MK_STATIC ? 1 : 0;
  u32 sb = b->member && b->member != MK_STATIC ? 1 : 0;
  if (a->params.n - sa != b->params.n - sb)
    return false;
  for (u32 k = 0; k < a->params.n - sa; k++) {
    Type* ta = a->params[k + sa].var ? a->params[k + sa].var->ty->plain() : types.terr;
    Type* tb = b->params[k + sb].var ? b->params[k + sb].var->ty->plain() : types.terr;
    if (ta != tb)
      return false;
  }
  return true;
}

RIVR_NOINLINE void Sema::mangleType(Type* t, std::string& out) {
  t = t->plain();
  switch (t->kind) {
  case Type::Void: out += "void"; break;
  case Type::Bool: out += "bool"; break;
  case Type::Int:
    if (t->ed) {
      std::string_view nm(S(t->ed->name));
      appendU64(out, nm.size());
      out += nm;
    } else if (t == types.tisize || t == types.tusize)
      out += t->sign ? "isize" : "usize";
    else {
      out += t->sign ? 'i' : 'u';
      appendU64(out, t->bits);
    }
    break;
  case Type::Float:
    out += 'f';
    appendU64(out, t->bits);
    break;
  case Type::Ptr:
    out += 'p';
    mangleType(t->elem, out);
    break;
  case Type::Array:
    out += 'a';
    appendU64(out, t->len);
    out += '_';
    mangleType(t->elem, out);
    break;
  case Type::Struct: {
    std::string_view nm(S(t->sd->name));
    appendU64(out, nm.size());
    out += nm;
    break;
  }
  case Type::Fn:
    out += "fn";
    for (Type* p : t->params) {
      out += '_';
      mangleType(p, out);
    }
    out += '_';
    mangleType(t->elem, out);
    break;
  default: out += "err"; break;
  }
}

void Sema::mangleOverloads(Vec<Func*>& group) {
  if (group.n <= 1)
    return;
  for (Func* f : group) {
    u32 self = f->member && f->member != MK_STATIC ? 1 : 0;
    std::string nm(S(f->name));
    nm += '$';
    if (f->params.n == self)
      nm += "void";
    for (u32 k = self; k < f->params.n; k++) {
      if (k > self)
        nm += '_';
      mangleType(f->params[k].var ? f->params[k].var->ty : types.terr, nm);
    }
    f->name = strtab.intern(nm.c_str());
  }
}

void Sema::checkStructOverloads(StructDecl* d) {
  for (u32 k = 0; k < d->funcs.n; k++) {
    Func* f = d->funcs[k];
    if (f->member == MK_DTOR)
      continue;
    for (u32 j = 0; j < k; j++) {
      Func* prev = d->funcs[j];
      if (f->member == MK_CTOR) {
        if (prev->member == MK_CTOR && sameParams(f, prev)) {
          errorAt(f->loc, "duplicate constructor of '%s'", S(d->name));
          noteAt(prev->loc, "the other constructor is here");
          break;
        }
      } else if ((prev->member == MK_METHOD || prev->member == MK_STATIC) && prev->mname == f->mname && sameParams(f, prev)) {
        errorAt(f->loc, "duplicate member function '%s'", S(f->mname));
        noteAt(prev->loc, "previous definition is here");
        break;
      }
    }
  }
  // mangle overloaded member functions and same-arity constructors
  Vec<bool> done;
  done.assign(d->funcs.n, false);
  for (u32 k = 0; k < d->funcs.n; k++) {
    if (done[k] || d->funcs[k]->member == MK_DTOR)
      continue;
    Vec<Func*> group;
    Sym nm = d->funcs[k]->name;
    for (u32 j = k; j < d->funcs.n; j++)
      if (!done[j] && d->funcs[j]->name == nm) {
        done[j] = true;
        group.push(d->funcs[j]);
      }
    mangleOverloads(group);
  }
}

void Sema::checkOverloads() {
  for (StructDecl* d : m.structs)
    if (d->ty)
      checkStructOverloads(d);
  // free functions: reject identical signatures in the same file or both pub
  for (u32 k = 0; k < m.funcs.n; k++) {
    Func* f = m.funcs[k];
    if (f->owner)
      continue;
    Func* prev = nullptr;
    for (Func* p = fnBySym[f->name]; p; p = p->nextSame)
      if (p->index < f->index && (p->loc.file == f->loc.file || (p->pub && f->pub)) && sameParams(f, p))
        if (!prev || p->index < prev->index)
          prev = p;
    if (prev)
      redefined(f, prev, nullptr);
  }
  // mangle overloaded free functions (those sharing a name in the same file or pub)
  Vec<bool> seen;
  seen.assign(fnBySym.n, false);
  for (u32 k = 0; k < m.funcs.n; k++) {
    Func* f = m.funcs[k];
    if (f->owner || f->name >= seen.n || seen[f->name])
      continue;
    seen[f->name] = true;
    Vec<Func*> group;
    for (Func* p = fnBySym[f->name]; p; p = p->nextSame)
      group.push(p);
    bool over = false;
    for (u32 i = 0; i < group.n && !over; i++)
      for (u32 j = i + 1; j < group.n && !over; j++)
        if (group[i]->loc.file == group[j]->loc.file || (group[i]->pub && group[j]->pub))
          over = true;
    if (over)
      mangleOverloads(group);
  }
}

void Sema::unused(Var* v) {
  if (S(v->name)[0] == '_' || v->read)
    return;
  if (v->param) {
    if (!v->written)
      warnAt(W_UNUSED_PARAMETER, v->loc, "unused parameter '%s'", S(v->name));
  } else if (v->written) {
    warnAt(W_UNUSED_VARIABLE, v->loc, "variable '%s' set but not used", S(v->name));
  } else {
    warnAt(W_UNUSED_VARIABLE, v->loc, "unused variable '%s'", S(v->name));
  }
}

void Sema::unusedInstVars() {
  auto before = [](Var* a, Var* b) {
    return a->loc.file != b->loc.file ? a->loc.file < b->loc.file : a->loc.line != b->loc.line ? a->loc.line < b->loc.line
                                                                                               : a->loc.col < b->loc.col;
  };
  msort(instVars, before);
  for (u32 k = 0, j; k < instVars.n; k = j) {
    bool read = false;
    for (j = k; j < instVars.n && !before(instVars[k], instVars[j]); j++)
      read |= instVars[j]->read;
    if (!read)
      unused(instVars[k]);
  }
}

void Sema::run() {
  fnBySym.resize(strtab.size());
  structBySym.resize(strtab.size());
  for (StructDecl* d : m.structs) {
    if (StructDecl* prev = declare(structBySym, d->name, d)) {
      redefined(d, prev, d->what());
      continue;
    }
    d->ty = types.A.make<Type>();
    d->ty->kind = Type::Struct;
    d->ty->sd = d;
  }
  genBySym.resize(strtab.size());
  for (Generic* g : m.generics) {
    if (Generic* prev = declare(genBySym, g->name, g)) {
      redefined(g, prev, "generic");
      continue;
    }
    for (StructDecl* d = structBySym[g->name]; d; d = d->nextSame)
      if (d->loc.file == g->loc.file || (d->pub && g->pub)) {
        errorAt(g->loc, "redefinition of '%s'", S(g->name));
        noteAt(d->loc, "the %s is here", d->what());
        break;
      }
  }
  // module variables, checked after the types and function signatures
  globalBySym.resize(strtab.size());
  for (Stmt* s : m.globals) {
    Var* v = m.A.make<Var>();
    v->name = s->name;
    v->loc = s->loc;
    v->mut = s->mut;
    v->decl = s;
    v->pub = s->pub;
    v->mem = v->global = v->read = true;
    if (Var* prev = declare(globalBySym, s->name, v)) {
      redefined(v, prev, nullptr);
      continue;
    }
    s->var = v;
  }
  enumBySym.resize(strtab.size());
  for (EnumDecl* d : m.enums) {
    bool clash = false;
    for (StructDecl* p = structBySym[d->name]; p; p = p->nextSame)
      if (p->loc.file == d->loc.file || (p->pub && d->pub)) {
        errorAt(d->loc, "redefinition of type '%s'", S(d->name));
        noteAt(p->loc, "the %s is here", p->what());
        clash = true;
        break;
      }
    if (clash)
      continue;
    if (EnumDecl* prev = declare(enumBySym, d->name, d)) {
      redefined(d, prev, "type");
      continue;
    }
    enumType(d);
  }
  for (StructDecl* d : m.structs)
    if (d->ty)
      hierarchy(d);
  for (StructDecl* d : m.structs)
    if (d->ty)
      hiddenFields(d);
  for (StructDecl* d : m.structs)
    layout(d);
  for (StructDecl* d : m.structs)
    if (d->ty)
      members(d);
  // implicit members named new symbols
  fnBySym.resize(strtab.size());
  // main is the program's entry, exported like pub functions
  // member functions are found through their struct
  for (Func* f : m.funcs) {
    if (f->owner)
      continue;
    if (f->name == symMain)
      f->pub = true;
    f->nextSame = fnBySym[f->name];
    fnBySym[f->name] = f;
  }
  for (Generic* g : m.generics)
    for (Func* f = g->name < fnBySym.n ? fnBySym[g->name] : nullptr; f; f = f->nextSame)
      if (f->loc.file == g->loc.file || (f->pub && g->pub)) {
        errorAt(g->loc, "redefinition of '%s'", S(g->name));
        noteAt(f->loc, "the function is here");
        break;
      }
  // instances append functions and globals (vtables) while these run
  for (u32 k = 0; k < m.funcs.n; k++)
    signature(m.funcs[k]);
  checkOverloads();
  phase = 1;
  for (StructDecl* d : m.structs)
    if (d->ty)
      vtable(d);
  for (u32 k = 0; k < instStructs.n; k++)
    vtable(instStructs[k]);
  phase = 2;
  for (EnumDecl* d : m.enums)
    if (d->ty && !d->valued)
      enumValues(d);
  fn = nullptr;
  for (u32 k = 0; k < m.globals.n; k++)
    if (m.globals[k]->var)
      global(m.globals[k]->var);
  bool more = true;
  while (more) {
    more = false;
    for (u32 k = 0; k < m.funcs.n; k++) {
      Func* f = m.funcs[k];
      if (f->checked)
        continue;
      bool imp = f->loc.file < srcFiles.n && srcFiles[f->loc.file].imported;
      bool need = checkAll || !imp || f->used || (!program && f->pub) || f->name == symMain ||
                  (tgt && tgt->argsFn && S(f->name) == std::string_view(tgt->argsFn)) ||
                  (tgt && tgt->syscallFn && S(f->name) == std::string_view(tgt->syscallFn));
      if (!need)
        continue;
      f->checked = true;
      more = true;
      curFile = f->loc.file;
      fn = f;
      depth = f->depth;
      u32 mark = errorCount();
      popScope(0);
      moved.clear();
      moveLocals.clear();
      defers.clear();
      for (Param& p : f->params) {
        pushScope(p.name, p.var);
        if (p.var && noCopy(p.var->ty)) {
          p.var->read = true;
          StructDecl* d = p.var->ty->plain()->sd;
          if (d && d->dtor) {
            if (!access(d, d->dtor->mpub))
              denied(p.loc, d, "destructor", d->name);
            d->dtor->used = true;
          }
        }
      }
      // the value ending the body of a function with a result is returned
      if (f->ret->kind != Type::Void && f->body->tail) {
        if (Type* t = valueOf(f->body, f->ret)) {
          Loc loc = tailLoc(f->body);
          same(loc, t, f->ret);
          if (noCopy(f->ret) && !bad(t) && !isMoveValStmt(f->body))
            copied(loc, f->ret);
          if (Var* lv = localAddrStmt(f->body))
            errorAt(loc, "address of local variable '%s' escapes function", S(lv->name));
        }
      } else {
        stmt(f->body);
      }
      for (Var* v : f->vars)
        if (f->inst)
          instVars.push(v);
        else
          unused(v);
      if (errorCount() == mark)
        desugarRaii(f);
      if (f->inst && errorCount() > mark)
        noteAt(f->instAt, "in '%s', made here", S(f->owner ? f->owner->name : f->name));
    }
  }
  depth = 0;
  unusedInstVars();
  // pub functions are an interface; an object needs no main
  for (Func* f : m.funcs)
    if (!f->used && !f->pub && !f->inst && S(f->name)[0] != '_' &&
        !(f->loc.file < srcFiles.n && srcFiles[f->loc.file].imported))
      warnAt(W_UNUSED_FUNCTION, f->loc, "unused function '%s'", S(f->name));
  Func* mainFn = nullptr;
  for (Func* f = fnBySym[symMain]; f; f = f->nextSame)
    mainFn = f;
  if (!mainFn) {
    if (program)
      errorAt(noLoc, "no 'main' function");
    return;
  }
  // the process's argument count and vector, as C's main
  if (mainFn->params.n) {
    Type* argv = types.ptr(types.ptr(types.tu8));
    bool known = true, ok = mainFn->params.n == 2;
    for (Param& p : mainFn->params)
      known &= p.var && !bad(p.var->ty);
    ok = ok && known && mainFn->params[0].var->ty == types.tisize && mainFn->params[1].var->ty == argv;
    if (known && !ok)
      errorAt(mainFn->loc, "'main' takes no parameters or (isize argc, **u8 argv)");
    else if (ok && freestanding)
      errorAt(mainFn->loc, "'main' takes no parameters on a freestanding target, it has no command line");
  }
  if (mainFn->ret->kind != Type::Void && mainFn->ret != types.tisize && !bad(mainFn->ret))
    errorAt(mainFn->loc, "'main' returns nothing or isize, the exit status");
}

void Sema::pushScope(Sym nm, Var* v) {
  if (nm >= localHead.n) {
    u32 old = localHead.n;
    localHead.resize(nm + 1);
    for (u32 i = old; i < localHead.n; i++)
      localHead[i] = -1;
  }
  i32 idx = (i32)scope.n;
  scope.push(ScopeEnt{nm, v, localHead[nm]});
  localHead[nm] = idx;
}

void Sema::popScope(u32 mark) {
  while (scope.n > mark) {
    const ScopeEnt& e = scope.back();
    localHead[e.name] = e.prev;
    scope.pop();
  }
}

Sema::Sema(Module& mod) : m(mod) {
  symMain = strtab.intern("main");
  symThis = strtab.intern("this");
  symDiscard = strtab.intern("_");
  symBase = strtab.intern(".base");
  symVptr = strtab.intern(".vptr");
  symF128 = strtab.intern("f128");
  static const struct {
    std::string_view n;
    Type* Types::* t;
  } prims[] = {
      {"bool", &Types::tbool},
      {"i8", &Types::ti8},
      {"i16", &Types::ti16},
      {"i32", &Types::ti32},
      {"i64", &Types::ti64},
      {"u8", &Types::tu8},
      {"u16", &Types::tu16},
      {"u32", &Types::tu32},
      {"u64", &Types::tu64},
      {"isize", &Types::tisize},
      {"usize", &Types::tusize},
      {"f16", &Types::tf16},
      {"f32", &Types::tf32},
      {"f64", &Types::tf64},
  };
  Sym ps[countof(prims)];
  for (u32 k = 0; k < countof(prims); k++)
    ps[k] = strtab.intern(prims[k].n);
  primBySym.resize(strtab.size());
  for (u32 k = 0; k < countof(prims); k++)
    primBySym[ps[k]] = types.*(prims[k].t);
  static const char* const names[BI_COUNT] = {"", "syscall", "sqrt", "abs", "min", "max", "fma", "clz", "ctz", "popcount", "bswap", "bitrev", "umulh", "smulh", "clmul", "clmulh", "crc32", "crc32c", "prefetch", "fround", "bitcast", "build_error", "stack_pointer", "program_counter", "eh_frame", "register_stack"};
  for (u32 k = 0; k < BI_COUNT; k++)
    symBuiltin[k] = strtab.intern(names[k]);
  builtinBySym.assign(strtab.size(), 0);
  for (u32 k = 1; k < BI_COUNT; k++)
    builtinBySym[symBuiltin[k]] = (u8)k;
}

Sema::Outside::Outside(Sema& x) : s(x), fn(x.fn), file(x.curFile), base(x.scopeBase), depth(x.depth), deferDepth(x.deferDepth) {
  for (u32 i = x.scope.n; i-- > 0;)
    x.localHead[x.scope[i].name] = x.scope[i].prev;
  scope = static_cast<Vec<ScopeEnt>&&>(x.scope);
  moved = static_cast<Vec<u8>&&>(x.moved);
  defers = static_cast<Vec<Stmt*>&&>(x.defers);
  x.scopeBase = 0;
  x.deferDepth = 0;
  x.depth++;
}

Sema::Outside::~Outside() {
  s.popScope(0);
  s.fn = fn;
  s.curFile = file;
  s.scopeBase = base;
  s.depth = depth;
  s.deferDepth = deferDepth;
  s.scope = static_cast<Vec<ScopeEnt>&&>(scope);
  for (u32 i = 0; i < s.scope.n; i++)
    s.localHead[s.scope[i].name] = (i32)i;
  s.moved = static_cast<Vec<u8>&&>(moved);
  s.defers = static_cast<Vec<Stmt*>&&>(defers);
}

void sema(Module& m, u32 ptrBytes, u32 maxAlign, bool program, bool freestanding, const Target* tgt, bool checkAll) {
  types.init(ptrBytes, maxAlign);
  Sema s(m);
  s.program = program;
  s.freestanding = freestanding;
  s.checkAll = checkAll;
  s.tgt = tgt;
  s.run();
}
