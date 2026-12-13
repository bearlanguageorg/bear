// rivr - core language AST and types
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "lex.h"

struct StructDecl;
struct EnumDecl;
struct Generic;

struct Type {
  enum Kind : u8 { Void,
                   Bool,
                   Int,
                   Float,
                   Ptr,
                   Array,
                   Struct,
                   Fn,
                   Error } kind = Void;
  u8 bits = 0;
  bool sign = false;
  Type* elem = nullptr;  // Fn: the result type
  u64 len = 0;
  Vec<Type*> params;         // Fn: parameter types
  u32 sigIndex = 0;          // Fn: IRModule::sigs index + 1 after lowering
  Type* ptrTo = nullptr;     // cached pointer type
  Vec<Type*> arrays;         // cached array types of this element
  u32 dbgIndex = 0;          // DbgType index + 1, with -g
  StructDecl* sd = nullptr;  // Struct: its declaration and layout
  EnumDecl* ed = nullptr;    // an enum: an Int of its base type, no arithmetic
  // volatile: every access of an object of this type happens as written;
  // base is the unqualified type of a qualified one (arrays: their elements)
  bool vol = false;
  bool word = false;  // isize, usize: of the pointer's width, distinct from the fixed ones
  Type* base = nullptr;
  Type* volTo = nullptr;
  Type* plain() { return base ? base : this; }
  bool anyVol() const;  // volatile, or holds volatile elements or fields
  u64 size() const;
  u32 align() const;
  bool isInt() const { return kind == Int; }
  bool isArith() const { return kind == Int && !ed; }  // an integer for arithmetic
  bool isErr() const { return kind == Error; }
  bool isFloat() const { return kind == Float; }
  bool isNum() const { return kind == Int || kind == Float; }
};

struct Types {
  Arena A;
  Type *terr, *tvoid, *tbool, *ti8, *ti16, *ti32, *ti64, *tu8, *tu16, *tu32, *tu64;
  Type *tf16, *tf32, *tf64;
  Type *tisize, *tusize;
  u32 ptrBytes = 8;  // target pointer size
  u32 maxAlign = 0;  // the largest scalar alignment, 0: their size
  void init(u32 ptrBytes, u32 maxAlign);
  Type* ptr(Type* e);
  Type* array(Type* e, u64 n);
  Type* volat(Type* t);
  Type* fn(Type* ret, const Vec<Type*>& params);  // interned, equal ones are one
  Vec<Type*> fns;
  // the results of a function with several: a hidden struct of them, interned
  Type* multi(const Vec<Type*>& results);
  Vec<Type*> multis;
};
extern Types types;
const char* typeName(Type* t);

struct Expr;
struct TypeExpr {
  // Multi: the result list of a function (params), Fn: elem one; Name with
  // params: an instance of a generic, its type arguments; Bound: a type
  // parameter of an instance, its argument's type
  enum K : u8 { Name,
                Ptr,
                Array,
                Volatile,
                Fn,
                Multi,
                Bound } k = Name;
  Loc loc;
  Sym name = 0;
  TypeExpr* elem = nullptr;  // Fn: the result type, null for none
  Expr* lenExpr = nullptr;   // Array: the length, a constant expression
  u64 len = 0;               // its value once evaluated, 0 when invalid
  bool sized = false;
  Slice<TypeExpr*> params;
  Type* bound = nullptr;
};

struct Var;
struct Func;
struct Stmt;

// Field: a.sym, through a pointer too; ival is the field offset after sema
// ArrayLit: [args], an array of the type its context gives
// StructLit: {args} of the struct type its context gives, names their
// designators (none positional); after sema a value per field, null zero
// SizeOf: sizeof(te) or alignof(te) (op), an Int literal after sema
// Addr: an address constant after sema, of global var, function fn or
// string sym, plus ival bytes
// builtin calls: syscall and the numeric functions a program may also define;
// stack_pointer(), program_counter(), eh_frame() and register_stack() start
// an unwinder
enum Builtin : u8 { BI_NONE,
                    BI_SYSCALL,
                    BI_SQRT,
                    BI_ABS,
                    BI_MIN,
                    BI_MAX,
                    BI_FMA,
                    BI_CLZ,
                    BI_CTZ,
                    BI_POPCOUNT,
                    BI_BSWAP,
                    BI_BITREV,
                    BI_UMULH,
                    BI_SMULH,
                    BI_CLMUL,
                    BI_CLMULH,
                    BI_CRC32,
                    BI_CRC32C,
                    BI_PREFETCH,
                    BI_FROUND,
                    BI_BITCAST,
                    BI_BUILD_ERROR,
                    BI_STACK_POINTER,
                    BI_PROGRAM_COUNTER,
                    BI_EH_FRAME,
                    BI_REGISTER_STACK,
                    BI_COUNT };
enum class EK : u8 { Int,
                     Float,
                     Bool,
                     Str,
                     Name,
                     Unary,
                     Binary,
                     Call,
                     Index,
                     Deref,
                     AddrOf,
                     Cast,
                     If,
                     Block,
                     Switch,
                     Field,
                     ArrayLit,
                     StructLit,
                     Ctor,
                     SizeOf,
                     Addr,
                     Move,
                     Null };

struct Expr {
  EK k = EK::Int;
  bool neg = false;  // negated numeric literal
  Tok op = T_EOF;
  u8 builtin = 0;        // a Builtin
  bool multiOk = false;  // Call: may give several results (taken apart)
  bool ro = false;       // read-only memory access (vtable lookup)
  Loc loc;
  Sym sym = 0;
  Type* ty = nullptr;
  u64 ival = 0;  // integer value, float bit pattern after sema
  Expr* a = nullptr;
  union {
    Expr* b = nullptr;     // Binary, Index
    TypeExpr* te;          // Cast, SizeOf
    Stmt* st;              // If, Block, Switch
    StructDecl* ctorBase;  // Call: deferred base-constructor overload call
    Var* var;              // Name, Addr
  };
  Func* fn = nullptr;
  Slice<Expr*> args;
  union {
    Slice<TypeExpr*> targs{};  // Name, Call: type arguments of a generic
    Slice<Sym> names;          // StructLit: field designators
  };
};
static_assert(sizeof(Expr) == 96, "Expr size");

enum class SK : u8 { Let,
                     Expr,
                     Assign,
                     If,
                     While,
                     Return,
                     Break,
                     Continue,
                     Block,
                     Switch,
                     Defer,
                     Inline,
                     TypeSwitch,
                     Throw,
                     Asm };

struct AsmCode {
  Expr* e = nullptr;
  u64 val = 0;
  u8 bytes = 1;
};

struct AsmOp {
  Sym reg = 0;
  Loc loc;
  Expr* e = nullptr;
  u32 phys = 0;
};

struct AsmClob {
  Sym name = 0;
  Loc loc;
  u32 phys = 0;
};

struct AsmStmt {
  bool vol = false;
  bool clobMem = false, clobCC = false;
  Slice<AsmCode> code;
  Slice<AsmOp> outs, ins;
  Slice<AsmClob> clobs;
};

// a switch case: its constant labels (none for default) and its body
struct Case {
  Loc loc;
  Slice<Expr*> labels;
  Slice<TypeExpr*> types;  // of a type switch
  Stmt* body = nullptr;
};

// While: name is its label (0 without), else_ the step of a for loop;
// Break and Continue: the label named, then_ the loop it names after sema;
// Defer: then_ runs when its block is left (end, return, break, continue),
// the last deferred first; Inline: inline for, body a block per element
// of the pack (continue goes to the next one, break past the last);
// TypeSwitch: inline switch, the case matching e's type becomes a Block;
// Throw: e, after sema the runtime's call that ends the program
struct Stmt {
  SK k = SK::Expr;
  bool mut = false;
  Tok op = T_EOF;           // compound assignment operator; T_ASSIGN with list for chained assignment
  bool pub = false;         // a top-level declaration: exported
  bool tail = false;        // Block: the last statement gives its value; Expr: no ';'
  bool exhaustive = false;  // Switch: has default or covers all enum/bool values
  bool ctor = false;
  Loc loc;
  Sym name = 0;
  Loc end;             // closing brace of a block
  Type* ty = nullptr;  // value type of a Block or If used as a value
  Expr *e = nullptr, *lhs = nullptr;
  Stmt *then_ = nullptr, *else_ = nullptr;
  union {
    TypeExpr* te = nullptr;  // Let
    AsmStmt* asm_;           // Asm
  };
  Var* var = nullptr;
  union {
    Slice<Stmt*> body{};  // Block, Inline, multi-result Let
    Slice<Case> cases;    // Switch, TypeSwitch: on e, without fallthrough
    // Let: T x(args) gives constructor arguments (ctor); after sema lhs is
    // the constructor call and else_ the destructor call deferred
    Slice<Expr*> cargs;
    // several results: Return the values, Assign the targets ('_' discards)
    Slice<Expr*> list;
  };
};
static_assert(sizeof(Stmt) == 112, "Stmt size");

// C layout: fields at their natural alignment (a union's all at 0), size a
// multiple of the largest
struct Field {
  Sym name = 0;
  bool pub = true;  // not private: usable outside the member functions
  Loc loc;
  TypeExpr* te = nullptr;
  Type* ty = nullptr;
  u64 off = 0;
};

// member functions (the struct overlay): methods, static ones,
// constructors and the destructor, plain functions named Struct.member
// with a first parameter 'this' (*Struct) but for static ones
enum Member : u8 { MK_NONE,
                   MK_METHOD,
                   MK_STATIC,
                   MK_CTOR,
                   MK_DTOR };

struct StructDecl {
  Sym name = 0;
  Loc loc;
  Slice<Field> fields;
  Vec<Func*> funcs;      // member functions, implicit ones included
  Func* dtor = nullptr;  // explicit, or for members with destructors
  // single inheritance: the base is a hidden first field (.base), so its
  // members keep their offsets; a polymorphic struct (virtual member
  // functions, its own or inherited) points to its vtable (.vptr, in the
  // first polymorphic struct of the chain)
  Sym baseName = 0;
  Loc baseLoc;
  StructDecl* base = nullptr;
  u8 poly = 0;            // 0 unknown, 1 checking, 2 yes, 3 no
  bool membered = false;  // member functions checked, implicit ones made
  Vec<Func*> slots;       // vtable entries
  Var* vtable = nullptr;
  u8 life = 0;  // needs a destructor: 0 unknown, 1 checking, 2 yes, 3 no
  Type* ty = nullptr;
  u64 size = 0;
  u32 align = 1;
  u8 state = 0;  // layout: 0 not yet, 1 in progress, 2 done
  bool isUnion = false;
  bool multi = false;  // the hidden struct of a function's results
  bool pub = false;
  StructDecl* nextSame = nullptr;  // other declarations of the name
  Generic* gen = nullptr;          // an instance: its generic and arguments
  Slice<Type*> genArgs;
  const char* what() const { return isUnion ? "union" : "struct"; }
};

inline bool isStrPtr(Type* t) {
  t = t->plain();
  return t->kind == Type::Ptr && t->elem->plain() == types.tu8;
}
inline bool isStrStruct(Type* t) {
  t = t->plain();
  if (t->kind != Type::Struct || t->sd->isUnion || t->sd->fields.n != 2)
    return false;
  if (std::string_view(S(t->sd->name)) != "Str")
    return false;
  Field &p = t->sd->fields[0], &n = t->sd->fields[1];
  return p.ty && n.ty && std::string_view(S(p.name)) == "p" && isStrPtr(p.ty) &&
         std::string_view(S(n.name)) == "n" &&
         (n.ty->plain() == types.tisize || n.ty->plain() == types.tusize);
}

struct EnumItem {
  Sym name = 0;
  Loc loc;
  Expr* value = nullptr;  // explicit value, else the previous one plus 1
  i64 v = 0;
  bool done = false;  // v is known
};

struct EnumDecl {
  Sym name = 0;
  Loc loc;
  TypeExpr* base = nullptr;  // i32 without
  Slice<EnumItem> items;
  Type* ty = nullptr;
  bool valued = false;  // items evaluated or in progress
  bool pub = false;
  bool flags = false;  // flags enum: bit operations, a value as a condition
  EnumDecl* nextSame = nullptr;
};

struct Var {
  Sym name = 0;
  Loc loc;
  Type* ty = nullptr;
  bool mut = false;
  bool mem = false;  // lives in a stack slot (array or address taken)
  bool param = false;
  bool read = false;           // value used
  bool written = false;        // assigned after its declaration
  bool everMoved = false;      // moved out at least once (needs SSA drop flag if it has a dtor)
  Var* localTarget = nullptr;  // local variable whose stack address this variable currently holds
  bool global = false;         // a module variable, id is its IR global after lowering
  u32 id = 0;
  Expr* value = nullptr;  // a const scalar global: its literal, used in place of loads
  Stmt* decl = nullptr;   // a global's declaration, checked on first use
  u8 state = 0;           // global: 0 unchecked, 1 in progress, 2 done
  bool pub = false;       // global: exported, visible in every file
  Var* nextSame = nullptr;
};

struct Param {
  Sym name = 0;
  Loc loc;
  bool mut = false;
  TypeExpr* te = nullptr;
  Expr* def = nullptr;
  Var* var = nullptr;
};

struct Func {
  Sym name = 0;
  Loc loc;
  StructDecl* owner = nullptr;  // a member function
  u8 member = MK_NONE;
  Sym mname = 0;           // its member name
  bool mpub = true;        // not private: usable outside the struct's functions
  bool isVirtual = false;  // dispatched through the vtable, at slot
  u32 slot = 0;
  bool baseCall = false;  // a constructor: : Base(baseArgs)
  Slice<Expr*> baseArgs;
  Slice<Param> params;
  TypeExpr* retTe = nullptr;
  Type* ret = nullptr;
  Stmt* body = nullptr;
  u32 index = 0;
  bool used = false;
  bool checked = false;
  bool inlineHint = false;   // 'inline fn'
  bool cConv = false;        // 'fn cdecl'
  bool pub = false;          // exported, visible in every file
  Func* nextSame = nullptr;  // other functions of the name, in other files
  Vec<Var*> vars;
  Type* ty = nullptr;  // its function type
  u8 sigState = 0;     // signature: 0 unchecked, 1 in progress, 2 done
  // of an instance of a generic (or its struct): 1 the generic's first, 2
  // a later one; where it was first used, how deep in other instances
  u8 inst = 0;
  Loc instAt;
  u32 depth = 0;
  // a variadic generic's pack '...name': in an instance, parameters name.0 ...
  Sym pack = 0;
};

// a generic struct, union or function: its tokens, parsed again for each
// instance with the parameters bound to the type arguments
struct Generic {
  Sym name = 0;
  Loc loc;
  bool pub = false;
  bool isStruct = false;
  bool variadic = false;  // a pack's types follow the parameters' in an instance's arguments
  Slice<Sym> params;
  Vec<Token> toks;       // from 'struct', 'union', 'inline' or 'fn' on, then the end
  Func* decl = nullptr;  // a function: as written (its parameters' types for inference)
  struct Inst {
    Slice<Type*> args;
    StructDecl* sd = nullptr;
    Func* fn = nullptr;
  };
  Vec<Inst> insts;
  Generic* nextSame = nullptr;
};

struct Module {
  Arena A;
  Vec<Func*> funcs;
  Vec<StructDecl*> structs;
  Vec<EnumDecl*> enums;
  Vec<Stmt*> globals;  // top-level declarations (SK::Let)
  Vec<Generic*> generics;
};

// generics: the names declared generic in toks, before any file is parsed
// (a generic's name followed by '<' starts type arguments); an instance
// of g for the types args, named name, parsed into m
void markGenerics(const Vec<Token>& toks);
// forgets the generics marked so far
void clearGenerics();
// the modules toks imports at the top level, 'import a.b;' as "a/b" with
// the import's location
struct Import {
  Sym path = 0;
  Loc loc;
};
// single-pass top-level scan: marks generics and, if ims is non-null, collects imports
void scanTopLevel(const Vec<Token>& toks, Vec<Import>* ims);
StructDecl* parseStructInstance(Module& m, Generic* g, Slice<Type*> args, Sym name);
Func* parseFuncInstance(Module& m, Generic* g, Slice<Type*> args, Sym name);
void parseTokens(Vec<Token>& toks, Module& m);
// a program needs main; names are file-local unless pub, an object exports
// the pub functions and globals; a freestanding target has no command line
// for main's parameters
struct Target;
void sema(Module& m, u32 ptrBytes, u32 maxAlign, bool program, bool freestanding, const Target* tgt = nullptr, bool checkAll = false);
