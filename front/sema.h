// rivr - name resolution and type checking shared state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "ast.h"
#include "fold.h"
#include <string>

// Errors do not stop checking: a failed expression gets the error type,
// which is compatible with everything and suppresses follow-on errors.
struct Sema {
  Module& m;
  Vec<Func*> fnBySym;
  Vec<StructDecl*> structBySym;
  Vec<EnumDecl*> enumBySym;
  Vec<Generic*> genBySym;
  Vec<StructDecl*> instStructs;  // instances of generic structs
  u8 phase = 0;                  // 1: signatures resolved, 2: vtables built
  u32 depth = 0;                 // instances within instances being made
  Func* fn = nullptr;
  struct ScopeEnt {
    Sym name;
    Var* var;
    i32 prev;
  };
  Vec<ScopeEnt> scope;
  Vec<i32> localHead;  // by Sym: index in scope of innermost binding, -1 none
  void pushScope(Sym nm, Var* v) {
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
  void popScope(u32 mark) {
    while (scope.n > mark) {
      const ScopeEnt& e = scope.back();
      localHead[e.name] = e.prev;
      scope.pop();
    }
  }
  int loops = 0, breaks = 0;  // enclosing loops, and loops and switches
  int deferDepth = 0;         // within deferred statements
  struct LoopState {
    Stmt* stmt = nullptr;  // null for switch
    u32 defers = 0;
    Vec<u8> breakMoved, contMoved;
    bool hasBreak = false, hasCont = false;
  };
  Vec<LoopState*> breakStack;  // enclosing loops and switches, innermost last
  Vec<u8> moved;               // per-local move state in fn: 0 live, 1 moved, 2 maybe-moved
  Vec<u32> moveLocals;         // locals declared within active loops during deferred move checks
  Vec<Stmt*> defers;           // active deferred statements in fn, checked at scope exit
  Sym symMain, symThis, symBase, symVptr, symDiscard, symF128;
  Vec<Type*> primBySym;
  bool program = true;
  bool freestanding = false;
  bool checkAll = false;
  const Target* tgt = nullptr;

  Sym symBuiltin[BI_COUNT];
  Vec<u8> builtinBySym;
  Sema(Module& mod) : m(mod) {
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
    builtinBySym.resize(strtab.size());
    builtinBySym.fill(0);
    for (u32 k = 1; k < BI_COUNT; k++)
      builtinBySym[symBuiltin[k]] = (u8)k;
  }

  static bool bad(Type* t) { return t->isErr(); }
  // names are file-local unless pub: the declaration of s in curFile, else
  // the pub one
  u32 curFile = 0;
  template <class T>
  T* visible(Vec<T*>& by, Sym s) {
    T* p = nullptr;
    for (T* x = s < by.n ? by[s] : nullptr; x; x = x->nextSame) {
      if (x->loc.file == curFile)
        return x;
      if (x->pub)
        p = x;
    }
    return p;
  }
  // adds x to the declarations of its name, null or the one it clashes
  // with: of the same file, or both pub
  template <class T>
  T* declare(Vec<T*>& by, Sym s, T* x) {
    for (T* p = by[s]; p; p = p->nextSame)
      if (p->loc.file == x->loc.file || (p->pub && x->pub))
        return p;
    x->nextSame = by[s];
    by[s] = x;
    return nullptr;
  }
  template <class T>
  void redefined(T* x, T* prev, const char* what) {
    if (what)
      errorAt(x->loc, "redefinition of %s '%s'", what, S(x->name));
    else
      errorAt(x->loc, "redefinition of '%s'", S(x->name));
    noteAt(prev->loc, prev->loc.file == x->loc.file ? "previous definition is here" : "the other pub definition is here");
  }
  struct FileScope {
    u32& f;
    u32 saved;
    FileScope(u32& cf, u32 file) : f(cf), saved(cf) { cf = file; }
    ~FileScope() { f = saved; }
  };
  Func* findFn(Sym s) { return visible(fnBySym, s); }
  void visibleFns(Sym s, Vec<Func*>& out);
  static bool sameParams(Func* a, Func* b);
  static void mangleType(Type* t, std::string& out);
  void mangleOverloads(Vec<Func*>& group);
  void checkStructOverloads(StructDecl* d);
  void checkOverloads();
  bool isContextual(Expr* e);
  bool litFits(Expr* e, Type* t);
  bool litDefaultMatches(Expr* e, Type* t);
  Func* resolveOverload(Vec<Func*>& cands, Slice<Expr*> args, Loc loc, const char* name);
  bool defined(Sym s);
  Vec<Var*> globalBySym;
  // module-level checks (lazy globals, enum values) see no locals below it
  u32 scopeBase = 0;
  Var* lookupLocal(Sym s);
  Var* lookup(Sym s);
  void global(Var* v);

  // --- constant expressions ---
  // a value of its expression's type: integers wrapped to their width (signed
  // ones sign extended), floats as their bits, bools 0 or 1; or an address
  // constant of global g, function f or string str (neither), plus v bytes
  struct CVal {
    u64 v = 0;
    bool addr = false;
    Var* g = nullptr;
    Func* f = nullptr;
    Sym str = 0;
  };
  bool cfail = false;  // an error was reported while evaluating
  bool cerror(Loc l, const char* msg);
  static u64 wrap(u64 v, Type* t);
  static double fval(u64 v, Type* t);
  static u64 fbits(double d, Type* t);
  bool eval(Expr* e, CVal& c);
  bool place(Expr* p, CVal& c);
  bool binaryConst(Expr* e, Type* t, CVal& c);
  bool castConst(Expr* e, Type* to, CVal& c);
  static void fold(Expr* e, const CVal& c);
  void constInit(Expr* e, u32 mark);
  Type* init(Expr* e, Type* t);
  Type* named(Sym s);
  Type* resolve(TypeExpr* te);
  Type* arrayType(Type* e, u64 len, Loc l);
  Type* resolveDecl(TypeExpr* te, Expr* e);
  static Expr* varIn(Expr* e);
  bool arrayLen(TypeExpr* te);
  static bool convertible(Type* got, Type* want);
  bool same(Loc l, Type* got, Type* want);
  static bool isFlags(Type* t) { return t && t->plain()->ed && t->plain()->ed->flags; }
  static bool bitOp(Tok op) { return op == T_PIPE || op == T_AMP || op == T_CARET; }
  void cond(Expr* e);
  bool floatBits(std::string_view text, bool neg, Type* t, u64& out);
  static double halfMidpoint(std::string_view text, double d);
  Type* floatLitType(Expr* e, Type* ex);
  Type* intToFloatLit(Expr* e, Type* t);
  static bool varPath(Expr* e);
  Type* litType(Expr* e, Type* ex);
  static bool isLit(Expr* e);
  static bool isZero(Expr* e) { return e->k == EK::Int && e->ival == 0; }
  static bool hasFloatLit(Expr* e);
  Type* value(Expr* e, Type* ex);

  bool isPlace(Expr* e) { return e->k == EK::Name || e->k == EK::Index || e->k == EK::Deref || e->k == EK::Field; }
  void complete(Type* t);
  void layout(StructDecl* d);
  Type* enumItem(Expr* e, EnumDecl* d);
  void enumType(EnumDecl* d);
  void enumValues(EnumDecl* d);
  Type* field(Expr* e, Type* bt);
  Type* structLit(Expr* e, Type* ex);
  Expr* mkExpr(EK k, Loc l);
  static Field* fieldOf(StructDecl* d, Sym s);
  static Func* memberFn(StructDecl* d, Sym s);
  static void memberFns(StructDecl* d, Sym s, Vec<Func*>& out);
  static Field* fieldIn(StructDecl* d, Sym s);
  static bool derives(StructDecl* d, StructDecl* b);
  bool polymorphic(StructDecl* d);
  TypeExpr* namedTe(Sym n, Loc l);
  TypeExpr* ptrTe(TypeExpr* e, Loc l);
  void hierarchy(StructDecl* d);
  void hiddenFields(StructDecl* d);
  void vtable(StructDecl* d);
  static bool hasCtors(StructDecl* d);
  static Func* ctorFor(StructDecl* d, u32 nargs);
  static void ctorsOf(StructDecl* d, Vec<Func*>& out);
  // private members are for the struct's own member functions
  bool access(StructDecl* d, bool pub) { return pub || (fn && fn->owner == d); }
  void denied(Loc l, StructDecl* d, const char* what, Sym name);
  bool needsDtor(StructDecl* d);
  bool noCopy(Type* t);
  void copied(Loc l, Type* t) { errorAt(l, "'%s' has a destructor and cannot be copied, use 'move' or pass a pointer", typeName(t)); }
  u8 moveState(Var* v) const { return deferDepth || !v || v->global || v->id >= moved.n ? 0 : moved[v->id]; }
  void setMoveState(Var* v, u8 st) {
    if (deferDepth || !v || v->global)
      return;
    if (!st && v->id >= moved.n)
      return;
    if (v->id >= moved.n)
      moved.resize(v->id + 1);
    moved[v->id] = st;
  }
  Vec<u8> saveMoved() const {
    Vec<u8> r;
    r.resize(moved.n);
    for (u32 k = 0; k < moved.n; k++)
      r[k] = moved[k];
    return r;
  }
  void restoreMoved(const Vec<u8>& s) {
    moved.resize(s.n);
    for (u32 k = 0; k < s.n; k++)
      moved[k] = s[k];
  }
  void joinMoved(const Vec<u8>& other) {
    u32 n = moved.n > other.n ? moved.n : other.n;
    moved.resize(n);
    for (u32 k = 0; k < n; k++) {
      u8 a = moved[k], b = k < other.n ? other[k] : 0;
      moved[k] = a == b ? a : (u8)2;
    }
  }
  static void joinMovedInto(Vec<u8>& dst, const Vec<u8>& src, bool& init) {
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
  static bool isMoveVal(Expr* e);
  static bool isMoveValStmt(Stmt* s);
  static Var* localAddr(Expr* e);
  static Var* localAddrStmt(Stmt* s);
  static int escapesThrough(Expr* l);
  Type* resolvedCall(Expr* e, u32 from);
  Func* resolveCtor(StructDecl* d, Slice<Expr*> args, Loc loc);
  Type* ctorCall(Expr* e, StructDecl* d);
  Type* memberCall(Expr* e);
  static bool pure(Expr* x);
  Type* virtualCall(Expr* e, Expr* b, Type* bt, Func* f);
  int implicitField(Expr* e);
  Expr* mkCall(Func* f, Expr* self, Loc l);
  Expr* addrOfField(Sym field, Loc l);
  Stmt* mkStmt(SK k, Loc l);
  Stmt* mkBlock(Vec<Stmt*>& v, Loc l);
  Func* implicitMember(StructDecl* d, u8 kind);
  void members(StructDecl* d);
  void desugarRaii(Func* f);

  // --- generics: instances made by the checker ---
  // A use names a generic with type arguments; the arguments resolve where
  // the use is, so equal types are one instance (monomorphization, as C++
  // templates and Rust generics). An instance is the generic's declaration
  // parsed again with the parameters bound to the argument types, checked
  // in the generic's file and named by them (Pair<i64>); it is no
  // module-level name, so it is local to objects.
  static const u32 MAX_DEPTH = 1u << 6;
  bool instance(Sym s, Slice<TypeExpr*> targs, Loc l, bool isStruct, Generic*& g, Vec<Type*>& args, Generic::Inst*& out);
  Sym instName(Generic* g, const Vec<Type*>& args);
  // the checker's state around making an instance in the middle of others
  struct Outside {
    Sema& s;
    Func* fn;
    u32 file, base, depth;
    int deferDepth;
    Vec<ScopeEnt> scope;
    Vec<u8> moved;
    Vec<Stmt*> defers;
    explicit Outside(Sema& x) : s(x), fn(x.fn), file(x.curFile), base(x.scopeBase), depth(x.depth), deferDepth(x.deferDepth) {
      for (u32 i = x.scope.n; i-- > 0;)
        x.localHead[x.scope[i].name] = x.scope[i].prev;
      scope = static_cast<Vec<ScopeEnt>&&>(x.scope);
      moved = static_cast<Vec<u8>&&>(x.moved);
      defers = static_cast<Vec<Stmt*>&&>(x.defers);
      x.scopeBase = 0;
      x.deferDepth = 0;
      x.depth++;
    }
    ~Outside() {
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
  };
  bool tooDeep(Generic* g, Loc l);
  void instFunc(Func* f, Generic* g, Loc l);
  StructDecl* instStruct(Sym s, Slice<TypeExpr*> targs, Loc l);
  Func* instFn(Sym s, Slice<TypeExpr*> targs, Loc l);

  // A generic function called without type arguments: its parameters'
  // types are matched against the arguments' (template argument deduction,
  // C++ [temp.deduct.call]), through pointers, arrays, function types and
  // instances of generic structs; the arguments that take their type from
  // the context (untyped literals, null, array and struct literals) after
  // the others, literals by their default type. Each argument is checked once.
  bool isBitcast(Expr* a) { return a->k == EK::Call && !a->a && a->sym == symBuiltin[BI_BITCAST]; }
  bool contextual(Expr* a) { return isLit(a) || aggLit(a) || isBitcast(a); }
  static bool aggLit(Expr* a) { return a->k == EK::ArrayLit || a->k == EK::StructLit; }
  bool deduce(Generic* g, TypeExpr* te, Type* t, Vec<Type*>& bind, Loc l, bool soft = false);
  Type* inferredCall(Expr* e, Generic* g);
  void signature(Func* f);
  static u32 reqParams(const Func* f) {
    u32 n = f->params.n;
    while (n > 0 && f->params[n - 1].def)
      n--;
    return n;
  }
  void checkArity(Loc loc, const char* nm, const Func* f, u32 given, u32 self);
  void padDefaults(Func* f, Slice<Expr*>& args);
  void checkShift(Expr* amount, Type* t);
  void checkDivisor(Tok op, Expr* d);
  void checkTautology(Expr* e, Type* t);
  Type* binary(Expr* e, Type* ex);

  // a call of a function value: its type gives parameters and result
  Type* callValue(Expr* e) { return callThrough(e, value(e->a, nullptr)); }
  Type* callThrough(Expr* e, Type* ft);
  Type* call(Expr* e, Type* ex);
  Type* builtin(Expr* e, Builtin k, Type* ex);
  Type* fround(Expr* e);
  Type* crc32(Expr* e, Builtin k);
  Type* prefetch(Expr* e);
  Type* bitcast(Expr* e, Type* ex);
  Type* buildError(Expr* e);
  static bool castable(Type* from, Type* to);
  Var* name(Expr* e);
  Type* index(Expr* e, Type* bt);
  Type* expr(Expr* e, Type* ex);

  static bool isMulti(Type* t) { return t && t->kind == Type::Struct && t->sd->multi; }
  bool discard(Expr* x) { return x->k == EK::Name && x->sym == symDiscard; }
  Type* results(Expr* e, u32 n, Type* t = nullptr);
  Type* lvalue(Expr* l);
  static Var* rootVar(Expr* l);
  void assignable(Expr* l);
  Var* newVar(Sym nm, Loc l, Type* t, bool mut, bool param);
  static bool terminates(Stmt* s);
  static bool breaksOut(Stmt* s);
  static Expr* tailExpr(Stmt* s);
  static Loc tailLoc(Stmt* s);
  Type* block(Stmt* s, bool val, Type* ex);
  Type* valueOf(Stmt* s, Type* ex);
  void let(Stmt* s, Type* typed);
  void checkMovesExpr(Expr* e);
  void checkMovesLval(Expr* l);
  void checkMovesStmt(Stmt* s);
  void runDeferMoves(u32 to);
  void stmt(Stmt* s);
  void lifetime(Stmt* s, Type* t);
  void loopBody(Stmt* loop, Stmt* body, LoopState* ls);
  bool labelValue(Expr* e, i64& v);
  Type* switchStmt(Stmt* s, bool val = false, Type* ex = nullptr);
  static bool matches(TypeExpr* te, Type* t, Sema& s);
  void typeSwitch(Stmt* s);
  void unused(Var* v);
  // a declaration of a generic is unused when its variables are in every
  // instance (and every copy of an inline for)
  Vec<Var*> instVars;
  void unusedInstVars();
  void run();
};
