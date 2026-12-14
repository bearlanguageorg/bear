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
  void pushScope(Sym nm, Var* v);
  void popScope(u32 mark);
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
  Sema(Module& mod);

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
  static void mangleType(Type* t, StrBuf& out);
  void mangleOverloads(Vec<Func*>& group);
  void checkStructOverloads(StructDecl* d);
  void checkOverloads();
  bool isContextual(Expr* e);
  bool litFits(Expr* e, Type* t);
  bool litDefaultMatches(Expr* e, Type* t);
  Func* resolveOverload(Vec<Func*>& cands, Slice<Expr*> args, const Loc& loc, const char* name);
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
  bool cerror(const Loc& l, const char* msg);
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
  Type* arrayType(Type* e, u64 len, const Loc& l);
  Type* resolveDecl(TypeExpr* te, Expr* e);
  static Expr* varIn(Expr* e);
  bool arrayLen(TypeExpr* te);
  static bool convertible(Type* got, Type* want);
  bool same(const Loc& l, Type* got, Type* want);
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
  Expr* mkExpr(EK k, const Loc& l);
  static Field* fieldOf(StructDecl* d, Sym s);
  static Func* memberFn(StructDecl* d, Sym s);
  static void memberFns(StructDecl* d, Sym s, Vec<Func*>& out);
  static Field* fieldIn(StructDecl* d, Sym s);
  static bool derives(StructDecl* d, StructDecl* b);
  bool polymorphic(StructDecl* d);
  TypeExpr* namedTe(Sym n, const Loc& l);
  TypeExpr* ptrTe(TypeExpr* e, const Loc& l);
  void hierarchy(StructDecl* d);
  void hiddenFields(StructDecl* d);
  void vtable(StructDecl* d);
  static bool hasCtors(StructDecl* d);
  static Func* ctorFor(StructDecl* d, u32 nargs);
  static void ctorsOf(StructDecl* d, Vec<Func*>& out);
  // private members are for the struct's own member functions
  bool access(StructDecl* d, bool pub) { return pub || (fn && fn->owner == d); }
  void denied(const Loc& l, StructDecl* d, const char* what, Sym name);
  bool needsDtor(StructDecl* d);
  bool noCopy(Type* t);
  void copied(const Loc& l, Type* t) { errorAt(l, "'%s' has a destructor and cannot be copied, use 'move' or pass a pointer", typeName(t)); }
  u8 moveState(Var* v) const { return deferDepth || !v || v->global || v->id >= moved.n ? 0 : moved[v->id]; }
  void setMoveState(Var* v, u8 st);
  Vec<u8> saveMoved() const;
  void restoreMoved(const Vec<u8>& s);
  void joinMoved(const Vec<u8>& other);
  static void joinMovedInto(Vec<u8>& dst, const Vec<u8>& src, bool& init);
  void joinIfMoved(const Vec<u8>& first, bool firstDead, bool secondDead);
  void finishSwitchMoved(const Vec<u8>& before, const Vec<u8>& joined, bool anyLive, bool exhaustive);
  Var* checkMovedTarget(Expr* l, bool compound = false);
  LoopState* findBreakTarget(Stmt* s, bool check);
  void recordJumpMoves(Stmt* s, LoopState* target);
  void finishWhileMoves(Stmt* s, LoopState& ls, const Vec<u8>& before, const Vec<u8>& afterCond, u32 outerVars,
                        bool movesOnly, u32 lmark = 0);
  static bool isMoveVal(Expr* e);
  static bool isMoveValStmt(Stmt* s);
  static Var* localAddr(Expr* e);
  static Var* localAddrStmt(Stmt* s);
  static int escapesThrough(Expr* l);
  Type* resolvedCall(Expr* e, u32 from);
  Func* resolveCtor(StructDecl* d, Slice<Expr*> args, const Loc& loc);
  Type* ctorCall(Expr* e, StructDecl* d);
  Type* memberCall(Expr* e);
  static bool pure(Expr* x);
  Type* virtualCall(Expr* e, Expr* b, Type* bt, Func* f);
  int implicitField(Expr* e);
  Expr* mkCall(Func* f, Expr* self, const Loc& l);
  Expr* addrOfField(Sym field, const Loc& l);
  Stmt* mkStmt(SK k, const Loc& l);
  Stmt* mkBlock(Vec<Stmt*>& v, const Loc& l);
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
  bool instance(Sym s, Slice<TypeExpr*> targs, const Loc& l, bool isStruct, Generic*& g, Vec<Type*>& args, Generic::Inst*& out);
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
    explicit Outside(Sema& x);
    ~Outside();
  };
  bool tooDeep(Generic* g, const Loc& l);
  void instFunc(Func* f, Generic* g, const Loc& l);
  StructDecl* instStruct(Sym s, Slice<TypeExpr*> targs, const Loc& l);
  Func* instFn(Sym s, Slice<TypeExpr*> targs, const Loc& l);

  // A generic function called without type arguments: its parameters'
  // types are matched against the arguments' (template argument deduction,
  // C++ [temp.deduct.call]), through pointers, arrays, function types and
  // instances of generic structs; the arguments that take their type from
  // the context (untyped literals, null, array and struct literals) after
  // the others, literals by their default type. Each argument is checked once.
  bool isBitcast(Expr* a) { return a->k == EK::Call && !a->a && a->sym == symBuiltin[BI_BITCAST]; }
  bool contextual(Expr* a) { return isLit(a) || aggLit(a) || isBitcast(a); }
  static bool aggLit(Expr* a) { return a->k == EK::ArrayLit || a->k == EK::StructLit; }
  bool deduce(Generic* g, TypeExpr* te, Type* t, Vec<Type*>& bind, const Loc& l, bool soft = false);
  Type* inferredCall(Expr* e, Generic* g);
  void signature(Func* f);
  static u32 reqParams(const Func* f) {
    u32 n = f->params.n;
    while (n > 0 && f->params[n - 1].def)
      n--;
    return n;
  }
  void checkArity(const Loc& loc, const char* nm, const Func* f, u32 given, u32 self);
  void checkArg(Expr* a, Type* pt);
  void checkCallArgs(Func* f, Slice<Expr*>& args, u32 from = 0, u32 paramOff = 0);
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
  Var* newVar(Sym nm, const Loc& l, Type* t, bool mut, bool param);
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
