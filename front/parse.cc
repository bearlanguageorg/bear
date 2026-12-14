// rivr - recursive descent parser
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "ast.h"

// generics: the names declared generic in the files parsed together (1 a
// function, 2 a variadic one, 3 a struct or union); '<' after a struct's
// starts type arguments, after other names as typeArgsAhead decides
struct PrivGen {
  Sym sym;
  u32 file;
  u8 kind;
};
static Vec<u8> pubGenerics;
static Vec<PrivGen> privGenerics;
static u8 genericKind(Sym s, u32 file) {
  for (const PrivGen& g : privGenerics)
    if (g.sym == s && g.file == file)
      return g.kind;
  return s < pubGenerics.n ? pubGenerics[s] : 0;
}

// the end of a balanced '(' group at k, past its ')'
static u32 parenEnd(const Vec<Token>& v, u32 k) {
  for (u32 d = 0; k < v.n && v[k].k != T_EOF; k++)
    if (v[k].k == T_LPAREN)
      d++;
    else if (v[k].k == T_RPAREN && !--d)
      return k + 1;
  return k;
}
// a type parameter list '<' T, U '>' at k: its names, end past the '>';
// '<>' (none) marks a variadic generic
RIVR_NOINLINE static bool paramList(const Vec<Token>& v, u32 k, Vec<Sym>& ps, u32& end) {
  if (k + 1 >= v.n || v[k].k != T_LT)
    return false;
  ps.clear();
  if (v[k + 1].k == T_GT) {
    end = k + 2;
    return true;
  }
  for (k++;; k += 2) {
    if (k + 1 >= v.n || v[k].k != T_IDENT)
      return false;
    ps.push(v[k].sym);
    end = k + 2;
    if (v[k + 1].k == T_GT)
      return true;
    if (v[k + 1].k != T_COMMA)
      return false;
  }
}
// a generic declaration at k ('struct', 'union', 'inline' or 'fn'): the
// name's token and the parameters; a function's are the list right before
// its parameters' '(' (past function types of the result)
RIVR_NOINLINE static bool genericHeader(const Vec<Token>& v, u32 k, u32& nameAt, Vec<Sym>& ps) {
  u32 e;
  if (v[k].k == T_STRUCT || v[k].k == T_UNION) {
    nameAt = k + 1;
    if (v[nameAt].k != T_IDENT || !paramList(v, k + 2, ps, e))
      return false;
    return e < v.n && (v[e].k == T_LBRACE || v[e].k == T_COLON);
  }
  if (v[k].k == T_INLINE)
    k++;
  if (v[k].k != T_FN)
    return false;
  u32 p = k + 1;
  for (; p < v.n; p++) {
    Tok t = v[p].k;
    if (t == T_LBRACE || t == T_SEMI || t == T_EOF)
      return false;
    if (t == T_FN) {
      while (p + 1 < v.n && v[p + 1].k != T_LPAREN && v[p + 1].k != T_LBRACE && v[p + 1].k != T_SEMI)
        p++;
      if (p + 1 < v.n && v[p + 1].k == T_LPAREN) {
        p = parenEnd(v, p + 1);
        if (p < v.n && v[p].k == T_LPAREN)
          p = parenEnd(v, p);
        p--;
      }
      continue;
    }
    if (t == T_LPAREN)
      break;
  }
  if (p >= v.n || v[p - 1].k != T_GT)
    return false;
  u32 lt = p - 2;
  while (lt > k && v[lt].k != T_LT)
    lt--;
  if (lt <= k + 1)
    return false;
  nameAt = lt - 1;
  return v[nameAt].k == T_IDENT && paramList(v, lt, ps, e) && e == p;
}

void clearGenerics() {
  pubGenerics.clear();
  privGenerics.clear();
}

void scanTopLevel(const Vec<Token>& v, Vec<Import>* ims) {
  Vec<Sym> ps;
  u32 depth = 0, nameAt;
  for (u32 k = 0; k < v.n; k++) {
    if (v[k].k == T_LBRACE)
      depth++;
    else if (v[k].k == T_RBRACE && depth)
      depth--;
    else if (!depth) {
      if (ims && v[k].k == T_IMPORT && (!k || v[k - 1].k == T_SEMI || v[k - 1].k == T_RBRACE)) {
        std::string p;
        for (u32 j = k + 1; j < v.n && v[j].k == T_IDENT; j += 2) {
          if (!p.empty())
            p += '/';
          p += S(v[j].sym);
          if (v[j + 1].k != T_DOT)
            break;
        }
        if (!p.empty())
          ims->push(Import{strtab.intern(p), v[k].loc});
      } else if (!(v[k].k == T_FN && k > 0 && v[k - 1].k == T_INLINE) && genericHeader(v, k, nameAt, ps)) {
        Sym n = v[nameAt].sym;
        u8 kind = v[k].k == T_STRUCT || v[k].k == T_UNION ? 3 : ps.n ? 1
                                                                     : 2;
        if (k > 0 && v[k - 1].k == T_PUB) {
          if (pubGenerics.n <= n) {
            u32 o = pubGenerics.n;
            pubGenerics.resize(n + 1);
            for (u32 j = o; j < pubGenerics.n; j++)
              pubGenerics[j] = 0;
          }
          pubGenerics[n] = kind;
        } else
          privGenerics.push(PrivGen{n, v[k].loc.file, kind});
      }
    }
  }
}

void markGenerics(const Vec<Token>& v) { scanTopLevel(v, nullptr); }

namespace {
struct Parser {
  Vec<Token>& t;
  Module& m;
  Arena& A;
  u32 i = 0;
  bool panic = false;  // after an error, until resynchronized
  u32 file() const { return t.n ? t[0].loc.file : 0; }
  u8 genKind(Sym s) const { return genericKind(s, file()); }
  bool isGen(Sym s) const { return genKind(s) != 0; }
  u32 stmtStart = 0;    // first token of the statement being parsed
  Tok tailEnd = T_EOF;  // the next statement may give a value without ';' before this
  // generics: the '>' of the '>>' or '>>>' at the cursor used by type
  // arguments; while parsing a generic, its name, and for an instance the
  // instance's name, the parameters and their types (as Bound types; the
  // generic's bare name is the instance)
  u32 gtTaken = 0;
  struct AngleMemo {
    u32 end = 0;  // 0: unvisited, ~0u: failed, else end index + 1
    u32 n = 0;
    u8 taken = 0;
  };
  Vec<AngleMemo> angleMemo;
  Vec<u32> matchEnd;
  Vec<Expr*> exprBuf;
  Vec<Stmt*> stmtBuf;
  template <class T>
  Slice<T> sliceFrom(Vec<T>& v, u32 base) {
    static_assert(std::is_trivially_copyable<T>::value && std::is_trivially_destructible<T>::value, "sliceFrom needs POD");
    Slice<T> s;
    s.n = v.n - base;
    if (s.n) {
      s.p = (T*)A.alloc(sizeof(T) * s.n, alignof(T));
      memcpy((void*)s.p, (void*)(v.p + base), sizeof(T) * s.n);
    }
    v.n = base;
    return s;
  }
  Sym genName = 0, instName = 0;
  Slice<Sym> tparams;
  Slice<TypeExpr*> selfArgs;
  // a variadic generic's pack: its name in the function being parsed, and
  // in an instance its elements' types (parameters pack.0 ...)
  Sym pack = 0;
  bool topFn = false;     // parsing the parameters of a top-level function
  bool variadic = false;  // an instance of a variadic generic
  Slice<TypeExpr*> packTys;
  Sym symFlags = strtab.intern("flags");
  Sym packSym(u32 k) { return strtab.internf("%s.%u", S(pack), k); }
  // the pack's elements: in an instance one per element, else (only the
  // syntax is checked) the pack itself
  u32 packCopies() { return instName ? packTys.n : 1; }

  Parser(Vec<Token>& toks, Module& mod) : t(toks), m(mod), A(mod.A) {}

  Token& cur() { return t[i]; }
  Token& at(u32 k) { return t[k < t.n ? k : t.n - 1]; }
  bool is(Tok k) { return t[i].k == k; }
  RIVR_NOINLINE bool accept(Tok k) {
    if (is(k)) {
      i++;
      return true;
    }
    return false;
  }

  // in a statement the lexer already complained about, errors are follow-ons
  bool lexBad() {
    for (u32 k = stmtStart; k <= i && k < t.n; k++)
      if (t[k].bad)
        return true;
    return false;
  }
  RIVR_NOINLINE void err(const Loc& l, const char* fmt, ...) __attribute__((format(printf, 3, 4))) {
    if (!panic && !lexBad()) {
      va_list ap;
      va_start(ap, fmt);
      verrorAt(l, fmt, ap);
      va_end(ap);
    }
    panic = true;
  }
  RIVR_NOINLINE const char* desc(Token& tk) {
    static char buf[256];
    switch (tk.k) {
    case T_IDENT: snprintf(buf, sizeof(buf), "identifier '%s'", S(tk.sym)); return buf;
    case T_INT: return "integer literal";
    case T_FLOAT: return "floating-point literal";
    case T_STR: return "string literal";
    case T_EOF: return "end of file";
    default: snprintf(buf, sizeof(buf), "'%s'", tokName(tk.k)); return buf;
    }
  }
  // a missing token is reported but not consumed; closing tokens are
  // expected right after the previous token
  RIVR_NOINLINE Token& expect(Tok k) {
    if (is(k))
      return t[i++];
    Loc l = cur().loc;
    if (i && (k == T_SEMI || k == T_RPAREN || k == T_RBRACK)) {
      Token& p = at(i - 1);
      l = p.loc;
      l.col += p.len;
    }
    err(l, "expected '%s', found %s", tokName(k), desc(cur()));
    return cur();
  }

  // skip to the end of the current statement: past ';' or before '}'
  RIVR_NOINLINE void sync() {
    if (i && (at(i - 1).k == T_SEMI || at(i - 1).k == T_RBRACE))
      return;
    u32 depth = 0;
    while (!is(T_EOF)) {
      Tok k = cur().k;
      if (k == T_LBRACE)
        depth++;
      else if (k == T_RBRACE) {
        if (!depth)
          return;
        depth--;
      }
      i++;
      if ((k == T_SEMI && !depth) || (k == T_RBRACE && !depth))
        return;
    }
  }
  RIVR_NOINLINE Expr* mk(EK k, const Loc& l) {
    Expr* e = A.make<Expr>();
    e->k = k;
    e->loc = l;
    return e;
  }
  RIVR_NOINLINE Stmt* mks(SK k, const Loc& l) {
    Stmt* s = A.make<Stmt>();
    s->k = k;
    s->loc = l;
    return s;
  }

  // cast: the type of an 'as', after which '<' may compare
  RIVR_NOINLINE TypeExpr* type(bool cast = false) {
    TypeExpr* te = A.make<TypeExpr>();
    te->loc = cur().loc;
    if (is(T_STAR))
      cur().fmt |= FM_PREFIX;
    if (accept(T_STAR)) {
      te->k = TypeExpr::Ptr;
      te->elem = type(cast);
    } else if (accept(T_VOLATILE)) {
      te->k = TypeExpr::Volatile;
      te->elem = type(cast);
    } else if (accept(T_FN)) {
      // fn R(A, B): a function's address, R absent for none; fn (R, S)(A)
      // with several results
      te->k = TypeExpr::Fn;
      if (!is(T_LPAREN))
        te->elem = type();
      else if (resultList()) {
        Loc l = cur().loc;
        i++;
        Vec<TypeExpr*> rs;
        do
          rs.push(type());
        while (accept(T_COMMA));
        expect(T_RPAREN);
        te->elem = A.make<TypeExpr>();
        te->elem->k = TypeExpr::Multi;
        te->elem->loc = l;
        te->elem->params = A.slice(rs);
      }
      expect(T_LPAREN);
      Vec<TypeExpr*> ps;
      if (!is(T_RPAREN))
        do
          ps.push(type());
        while (accept(T_COMMA));
      expect(T_RPAREN);
      te->params = A.slice(ps);
    } else if (accept(T_LBRACK)) {
      // [N]T: the lengths of nested arrays in indexing order; []T infers N from its initializer
      te->k = TypeExpr::Array;
      if (!is(T_RBRACK))
        te->lenExpr = expr();
      expect(T_RBRACK);
      te->elem = type(cast);
    } else {
      Token& n = expect(T_IDENT);
      te->name = n.sym;
      if (n.k == T_IDENT) {
        for (u32 p = 0; p < tparams.n; p++)
          if (tparams[p] == te->name) {
            te->k = TypeExpr::Bound;
            te->bound = selfArgs[p]->bound;
            return te;
          }
        if (is(T_LT) && (isGen(te->name) || typeArgsAhead(te->name, cast)))
          te->params = typeArgs();
        else if (instName && te->name == genName && !variadic)
          te->params = selfArgs;
      }
    }
    return te;
  }
  // '<' types '>' of a generic; '>>' and '>>>' close two and three lists
  Slice<TypeExpr*> typeArgs() {
    t[i++].fmt |= FM_ANGLE;
    Vec<TypeExpr*> as;
    if (is(T_GT)) {
      cur().fmt |= FM_ANGLE;
      // a variadic generic's empty pack
      if (!(i >= 2 && t[i - 2].k == T_IDENT && genKind(t[i - 2].sym) == 2))
        err(cur().loc, "empty type argument list");
      i++;
      return A.slice(as);
    }
    do
      as.push(type());
    while (accept(T_COMMA));
    cur().fmt |= FM_ANGLE;
    if (!closeArgs())
      err(cur().loc, "expected '>' after the type arguments, found %s", desc(cur()));
    return A.slice(as);
  }
  RIVR_NOINLINE bool closeArgs() {
    u32 closes = is(T_GT) ? 1 : is(T_SHR) ? 2
                            : is(T_ROTR)  ? 3
                                          : 0;
    if (!closes)
      return false;
    if (++gtTaken == closes) {
      gtTaken = 0;
      i++;
    }
    return true;
  }
  // at '<': skip '< type, ... >' (or '<>'), memoized per token index
  RIVR_NOINLINE bool skipAngleArgs(u32& outN) {
    u32 pos = i;
    if (!angleMemo.n)
      angleMemo.resize(t.n);
    if (angleMemo[pos].end) {
      if (angleMemo[pos].end == ~0u)
        return false;
      i = angleMemo[pos].end - 1;
      gtTaken = angleMemo[pos].taken;
      outN = angleMemo[pos].n;
      return true;
    }
    u32 save = i, taken = gtTaken, n = 0;
    i++;
    bool ok = accept(T_GT);
    if (!ok) {
      do
        ok = skipType(), n++;
      while (ok && accept(T_COMMA));
      ok = ok && closeArgs();
    }
    if (ok) {
      angleMemo[pos] = {i + 1, n, (u8)gtTaken};
      outN = n;
      return true;
    }
    angleMemo[pos].end = ~0u;
    i = save;
    gtTaken = taken;
    return false;
  }
  // at '<' after the name s: type arguments if they close; in an expression
  // only before a token that continues no comparison (C#'s rule, ECMA-334
  // "Grammar ambiguities"). Comparisons do not chain, so only several before
  // an operand, f(a < b, c > (d)), may compare: a declared generic decides
  RIVR_NOINLINE bool typeArgsAhead(Sym s, bool expr) {
    u32 save = i, taken = gtTaken, n = 0;
    bool ok = skipAngleArgs(n);
    Tok f = cur().k;
    if (ok && expr) {
      ok = f == T_LPAREN || f == T_RPAREN || f == T_RBRACK || f == T_LBRACK || f == T_RBRACE || f == T_COLON ||
           f == T_SEMI || f == T_COMMA || f == T_DOT || f == T_EQ || f == T_NE || f == T_ANDAND || f == T_OROR ||
           f == T_AMP || f == T_PIPE || f == T_CARET || f == T_EOF;
      if (ok && n > 1 && (f == T_LPAREN || f == T_LBRACK || f == T_AMP))
        ok = isGen(s);
    }
    i = save;
    gtTaken = taken;
    return ok;
  }
  RIVR_NOINLINE void skipParams() {
    cur().fmt |= FM_ANGLE;
    while (!is(T_GT) && !is(T_EOF))
      i++;
    cur().fmt |= FM_ANGLE;
    accept(T_GT);
  }

  RIVR_NOINLINE static int prec(Tok k) {
    switch (k) {
    case T_OROR: return 1;
    case T_ANDAND: return 2;
    case T_EQ:
    case T_NE:
    case T_LT:
    case T_LE:
    case T_GT:
    case T_GE: return 3;
    case T_PIPE: return 4;
    case T_CARET: return 5;
    case T_AMP: return 6;
    case T_SHL:
    case T_SHR:
    case T_ROTL:
    case T_ROTR: return 7;
    case T_PLUS:
    case T_MINUS: return 8;
    case T_STAR:
    case T_SLASH:
    case T_PERCENT: return 9;
    default: return 0;
    }
  }

  Expr* expr() { return binary(1); }

  RIVR_NOINLINE Expr* binary(int minp) {
    Expr* l = castExpr();
    for (;;) {
      Tok op = cur().k;
      int p = prec(op);
      if (!p || p < minp)
        return l;
      Loc lc = cur().loc;
      i++;
      Expr* r = binary(p + 1);
      if (p == 3 && prec(cur().k) == 3)
        err(cur().loc, "comparison operators cannot be chained");
      Expr* e = mk(EK::Binary, lc);
      e->op = op;
      e->a = l;
      e->b = r;
      l = e;
    }
  }

  RIVR_NOINLINE Expr* castExpr() {
    Expr* e = unary();
    while (is(T_AS)) {
      Expr* c = mk(EK::Cast, cur().loc);
      i++;
      c->a = e;
      c->te = type(true);
      e = c;
    }
    return e;
  }

  RIVR_NOINLINE Expr* unary() {
    Loc l = cur().loc;
    Tok k = cur().k;
    if (k == T_MINUS || k == T_BANG || k == T_TILDE || k == T_STAR || k == T_AMP)
      cur().fmt |= FM_PREFIX;
    if (k == T_MINUS || k == T_BANG || k == T_TILDE) {
      i++;
      Expr* a = unary();
      if (k == T_MINUS && (a->k == EK::Int || a->k == EK::Float) && !a->neg) {
        a->neg = true;
        a->loc = l;
        return a;
      }
      Expr* e = mk(EK::Unary, l);
      e->op = k;
      e->a = a;
      return e;
    }
    if (accept(T_STAR)) {
      Expr* e = mk(EK::Deref, l);
      e->a = unary();
      return e;
    }
    if (accept(T_AMP)) {
      Expr* e = mk(EK::AddrOf, l);
      e->a = unary();
      return e;
    }
    if (accept(T_MOVE)) {
      Expr* e = mk(EK::Move, l);
      e->a = unary();
      return e;
    }
    return postfix(primary());
  }

  RIVR_NOINLINE Expr* postfix(Expr* e) {
    for (;;) {
      if (is(T_LBRACK)) {
        Expr* x = mk(EK::Index, cur().loc);
        i++;
        x->a = e;
        x->b = expr();
        expect(T_RBRACK);
        e = x;
      } else if (is(T_DOT)) {
        Expr* x = mk(EK::Field, cur().loc);
        i++;
        x->a = e;
        x->sym = expect(T_IDENT).sym;
        e = x;
      } else if (is(T_LPAREN)) {
        // a name calls a function or a function value; other callees are a
        Expr* x = e;
        if (e->k != EK::Name) {
          x = mk(EK::Call, cur().loc);
          x->a = e;
        }
        i++;
        x->k = EK::Call;
        u32 base = exprBuf.n;
        if (!is(T_RPAREN)) {
          do {
            if (is(T_ELLIPSIS))
              spread(exprBuf);
            else {
              Expr* a = expr();
              exprBuf.push(a);
            }
          } while (accept(T_COMMA));
        }
        expect(T_RPAREN);
        x->args = sliceFrom(exprBuf, base);
        e = x;
      } else {
        return e;
      }
    }
  }
  // '...pack' among a call's arguments: the pack's elements
  RIVR_NOINLINE void spread(Vec<Expr*>& args) {
    i++;
    Token& p = expect(T_IDENT);
    if (p.k != T_IDENT)
      return;
    if (!pack || p.sym != pack) {
      err(p.loc, "'%s' is not the pack of a variadic generic, 'fn f<>(..., ...%s)'", S(p.sym), S(p.sym));
      return;
    }
    for (u32 k = 0; k < packCopies(); k++) {
      Expr* a = mk(EK::Name, p.loc);
      a->sym = instName ? packSym(k) : pack;
      args.push(a);
    }
  }

  RIVR_NOINLINE Expr* primary() {
    Token& tk = cur();
    Loc l = tk.loc;
    switch (tk.k) {
    case T_INT: {
      i++;
      Expr* e = mk(EK::Int, l);
      e->ival = tk.ival;
      return e;
    }
    case T_FLOAT: {
      i++;
      Expr* e = mk(EK::Float, l);
      e->sym = tk.sym;
      return e;
    }
    case T_STR: {
      i++;
      Expr* e = mk(EK::Str, l);
      e->sym = tk.sym;
      return e;
    }
    case T_TRUE:
    case T_FALSE: {
      i++;
      Expr* e = mk(EK::Bool, l);
      e->ival = tk.k == T_TRUE;
      return e;
    }
    case T_NULL: i++; return mk(EK::Null, l);
    case T_IDENT: {
      i++;
      Expr* e = mk(EK::Name, l);
      e->sym = tk.sym;
      if (is(T_LT) && (genKind(e->sym) == 3 || typeArgsAhead(e->sym, true)))
        e->targs = typeArgs();
      else if (instName && e->sym == genName && !variadic)
        e->targs = selfArgs;
      return e;
    }
    case T_LPAREN: {
      i++;
      Expr* e = expr();
      expect(T_RPAREN);
      return e;
    }
    case T_LBRACE: {
      if (at(i + 1).k == T_RBRACE || structLitAhead())
        return structLit();
      Expr* e = mk(EK::Block, l);
      tk.fmt |= FM_EXPR;
      e->st = block();
      return e;
    }
    case T_LBRACK: {
      tk.fmt |= FM_LIT;
      i++;
      Expr* e = mk(EK::ArrayLit, l);
      Vec<Expr*> el;
      while (!is(T_RBRACK) && !is(T_EOF)) {
        el.push(expr());
        if (!accept(T_COMMA))
          break;
      }
      expect(T_RBRACK);
      e->args = A.slice(el);
      return e;
    }
    case T_IF: {
      Expr* e = mk(EK::If, l);
      e->st = ifExpr();
      return e;
    }
    case T_SWITCH: {
      tk.fmt |= FM_EXPR;
      Expr* e = mk(EK::Switch, l);
      e->st = switchStmt(l, false);
      return e;
    }
    case T_SIZEOF:
    case T_ALIGNOF:
    case T_COUNTOF: {
      i++;
      Expr* e = mk(EK::SizeOf, l);
      e->op = tk.k;
      expect(T_LPAREN);
      // a name followed by '.', '[' or '(' starts an expression (no type
      // continues so), all else is a type or a lone name
      Tok n = at(i + 1).k;
      if (is(T_IDENT) && (n == T_DOT || n == T_LBRACK || n == T_LPAREN))
        e->a = expr();
      else
        e->te = type();
      expect(T_RPAREN);
      return e;
    }
    default:
      err(l, "expected expression, found %s", desc(tk));
      return mk(EK::Int, l);
    }
  }
  RIVR_NOINLINE void buildMatchEnd() {
    matchEnd.resize(t.n);
    Vec<u32> st;
    for (u32 j = 0; j < t.n; j++) {
      Tok k = t[j].k;
      if (k == T_LPAREN || k == T_LBRACK || k == T_LBRACE)
        st.push(j);
      else if ((k == T_RPAREN || k == T_RBRACK || k == T_RBRACE) && st.n) {
        matchEnd[st.back()] = j;
        st.pop();
      }
    }
  }
  // at '{': a struct literal, designated ('.') or positional: values
  // separated by ',' with no ';' or assignment among them (else a block)
  RIVR_NOINLINE bool structLitAhead() {
    if (at(i + 1).k == T_DOT)
      return true;
    if (!matchEnd.n)
      buildMatchEnd();
    u32 save = i, taken = gtTaken;
    bool comma = false;
    i++;
    while (!is(T_EOF)) {
      Tok k = cur().k;
      if (k == T_LPAREN || k == T_LBRACK || k == T_LBRACE) {
        u32 end = matchEnd[i];
        if (!end)
          break;
        i = end + 1;
        continue;
      }
      if (k == T_RPAREN || k == T_RBRACK || k == T_RBRACE)
        break;
      if (k == T_SEMI || k == T_ASSIGN || compoundOp(k) != T_EOF) {
        comma = false;
        break;
      }
      comma |= k == T_COMMA;
      // the ',' of a generic's type arguments separates no values
      if (k == T_IDENT && at(i + 1).k == T_LT) {
        Sym s = t[i++].sym;
        if (genKind(s) == 3 || typeArgsAhead(s, true)) {
          i--;
          skipType();
        }
        continue;
      }
      i++;
    }
    i = save;
    gtTaken = taken;
    return comma;
  }
  // { .name = value, ... } or { value, ... }, one kind throughout
  RIVR_NOINLINE Expr* structLit() {
    Expr* e = mk(EK::StructLit, cur().loc);
    t[i++].fmt |= FM_LIT;
    Vec<Expr*> vs;
    Vec<Sym> ns;
    bool des = is(T_DOT);
    while (!is(T_RBRACE) && !is(T_EOF)) {
      if (is(T_DOT) != des)
        err(cur().loc, "a struct literal's values are all designated, '.name = value', or all positional");
      if (accept(T_DOT)) {
        Sym n = expect(T_IDENT).sym;
        expect(T_ASSIGN);
        if (des)
          ns.push(n);
      } else if (des) {
        ns.push(0);
      }
      vs.push(expr());
      if (!accept(T_COMMA))
        break;
    }
    expect(T_RBRACE);
    e->args = A.slice(vs);
    e->names = A.slice(ns);
    return e;
  }

  // statement with error recovery, always makes progress
  RIVR_NOINLINE Stmt* stmtRecover() {
    u32 before = i, outer = stmtStart;
    stmtStart = i;
    Stmt* s = stmt();
    stmtStart = outer;
    if (panic) {
      sync();
      if (i == before && !is(T_RBRACE) && !is(T_EOF))
        i++;
      panic = false;
    }
    return s;
  }

  RIVR_NOINLINE Stmt* block() {
    Stmt* s = mks(SK::Block, cur().loc);
    expect(T_LBRACE);
    u32 base = stmtBuf.n;
    while (!is(T_RBRACE)) {
      if (is(T_EOF)) {
        err(cur().loc, "unexpected end of file, expected '}'");
        break;
      }
      tailEnd = T_RBRACE;
      Stmt* st = stmtRecover();
      addStmt(stmtBuf, st);
    }
    s->end = cur().loc;
    accept(T_RBRACE);
    s->tail = stmtBuf.n > base && valued(stmtBuf.back());
    s->body = sliceFrom(stmtBuf, base);
    return s;
  }

  // the statement can give the value of its block
  RIVR_NOINLINE static bool valued(Stmt* s) {
    switch (s->k) {
    case SK::Expr:
    case SK::Block:
    case SK::Switch: return s->tail;
    case SK::If: return s->then_->tail;
    default: return false;
    }
  }

  // binary operators that cannot start a statement
  RIVR_NOINLINE static bool continuesExpr(Tok k) {
    switch (k) {
    case T_PLUS:
    case T_SLASH:
    case T_PERCENT:
    case T_PIPE:
    case T_CARET:
    case T_SHL:
    case T_SHR:
    case T_ROTL:
    case T_ROTR:
    case T_EQ:
    case T_NE:
    case T_LT:
    case T_LE:
    case T_GT:
    case T_GE:
    case T_ANDAND:
    case T_OROR:
    case T_AS:
      return true;
    default: return false;
    }
  }

  // a parenthesized condition may be followed by a single statement, an
  // unparenthesized one needs a block
  RIVR_NOINLINE Expr* cond() {
    if (is(T_LPAREN)) {
      u32 j = i, depth = 0;
      for (; j < t.n && t[j].k != T_EOF; j++)
        if (t[j].k == T_LPAREN)
          depth++;
        else if (t[j].k == T_RPAREN && !--depth)
          break;
      if (j + 1 < t.n && t[j].k == T_RPAREN && !continuesExpr(t[j + 1].k)) {
        i++;
        Expr* e = expr();
        expect(T_RPAREN);
        return e;
      }
    }
    Expr* e = expr();
    if (!is(T_LBRACE))
      err(cur().loc, "expected '{' after condition, or put the condition in parentheses");
    return e;
  }

  RIVR_NOINLINE Stmt* wrap(Stmt* one) {
    Stmt* b = mks(SK::Block, one->loc);
    u32 base = stmtBuf.n;
    addStmt(stmtBuf, one);
    b->body = sliceFrom(stmtBuf, base);
    b->tail = valued(one);
    return b;
  }

  // block or single statement, the latter gets its own scope; a single
  // expression followed by end gives the value without ';'
  RIVR_NOINLINE Stmt* body(Tok end = T_EOF) {
    if (is(T_LBRACE) && !(end != T_EOF && at(i + 1).k != T_RBRACE && structLitAhead()))
      return block();
    tailEnd = end;
    return wrap(stmt());
  }

  RIVR_NOINLINE Stmt* ifStmt(Tok end) {
    Stmt* s = mks(SK::If, cur().loc);
    expect(T_IF);
    s->e = cond();
    s->then_ = body(T_ELSE);
    if (accept(T_ELSE))
      s->else_ = body(end);
    return s;
  }

  // if as a value: each branch is a block or a single expression
  RIVR_NOINLINE Stmt* exprBody() {
    if (is(T_LBRACE) && at(i + 1).k != T_RBRACE && !structLitAhead()) {
      cur().fmt |= FM_EXPR;
      return block();
    }
    Stmt* s = mks(SK::Expr, cur().loc);
    s->e = expr();
    s->tail = true;
    return wrap(s);
  }
  RIVR_NOINLINE Stmt* ifExpr() {
    Stmt* s = mks(SK::If, cur().loc);
    expect(T_IF);
    s->e = cond();
    s->then_ = exprBody();
    if (is(T_ELSE))
      cur().fmt |= FM_EXPR;
    if (accept(T_ELSE))
      s->else_ = exprBody();
    return s;
  }

  RIVR_NOINLINE static Tok compoundOp(Tok k) {
    switch (k) {
    case T_PLUSEQ: return T_PLUS;
    case T_MINUSEQ: return T_MINUS;
    case T_STAREQ: return T_STAR;
    case T_SLASHEQ: return T_SLASH;
    case T_PERCENTEQ: return T_PERCENT;
    case T_AMPEQ: return T_AMP;
    case T_PIPEEQ: return T_PIPE;
    case T_CARETEQ: return T_CARET;
    case T_SHLEQ: return T_SHL;
    case T_SHREQ: return T_SHR;
    case T_ROTLEQ: return T_ROTL;
    case T_ROTREQ: return T_ROTR;
    default: return T_EOF;
    }
  }

  // at '(' of fn (R, S)(A): the parentheses are followed by another '('
  RIVR_NOINLINE bool resultList() {
    u32 j = i, depth = 0;
    for (;; j++) {
      Tok k = at(j).k;
      if (k == T_EOF || k == T_SEMI || k == T_LBRACE)
        return false;
      if (k == T_LPAREN)
        depth++;
      else if (k == T_RPAREN && !--depth)
        break;
    }
    return at(j + 1).k == T_LPAREN;
  }
  // the result type of a function, a list of several separated by ','
  RIVR_NOINLINE TypeExpr* resultType() {
    TypeExpr* r = type();
    if (!is(T_COMMA))
      return r;
    TypeExpr* te = A.make<TypeExpr>();
    te->k = TypeExpr::Multi;
    te->loc = r->loc;
    Vec<TypeExpr*> rs;
    rs.push(r);
    while (accept(T_COMMA))
      rs.push(type());
    te->params = A.slice(rs);
    return te;
  }

  // skip over a type without diagnostics, false if it is not one
  RIVR_NOINLINE bool skipType() {
    if (accept(T_STAR) || accept(T_VOLATILE))
      return skipType();
    if (accept(T_FN)) {
      if (is(T_LPAREN) && resultList()) {
        i++;
        do
          if (!skipType())
            return false;
        while (accept(T_COMMA));
        if (!accept(T_RPAREN))
          return false;
      } else if (!is(T_LPAREN) && !skipType())
        return false;
      if (!accept(T_LPAREN))
        return false;
      if (accept(T_RPAREN))
        return true;
      do
        if (!skipType())
          return false;
      while (accept(T_COMMA));
      return accept(T_RPAREN);
    }
    if (accept(T_LBRACK)) {
      // the length: tokens up to the matching ']', then the element type
      for (u32 depth = 0;; i++) {
        Tok k = cur().k;
        if (k == T_EOF || k == T_SEMI || k == T_LBRACE || k == T_RBRACE)
          return false;
        if (k == T_LBRACK || k == T_LPAREN)
          depth++;
        else if (k == T_RPAREN && !depth--)
          return false;
        else if (k == T_RBRACK && !depth--) {
          i++;
          return skipType();
        }
      }
    }
    if (!is(T_IDENT))
      return false;
    Sym s = t[i++].sym;
    if (!is(T_LT))
      return true;
    u32 n = 0;
    if (isGen(s))
      return skipAngleArgs(n) && n > 0;
    if (skipAngleArgs(n) && !n)
      return false;
    return true;
  }

  // C-like declaration: a type followed by a name and '=' or ';'
  RIVR_NOINLINE bool startsDecl() {
    Tok k = cur().k;
    if (k != T_IDENT && k != T_STAR && k != T_LBRACK && k != T_VOLATILE && k != T_FN)
      return false;
    u32 save = i, taken = gtTaken;
    bool ok = skipType() && is(T_IDENT) && (at(i + 1).k == T_ASSIGN || at(i + 1).k == T_SEMI || at(i + 1).k == T_LPAREN || at(i + 1).k == T_COMMA);
    i = save;
    gtTaken = taken;
    return ok;
  }

  // a declarator list T a, b; parses as a Let of the Lets without e,
  // which its block or the module takes as separate declarations
  static bool declList(Stmt* s) { return s->k == SK::Let && !s->ctor && s->body.n && !s->e; }
  RIVR_NOINLINE void addStmt(Vec<Stmt*>& v, Stmt* s) {
    if (!declList(s))
      v.push(s);
    else
      for (Stmt* d : s->body)
        v.push(d);
  }

  // [const] (type | auto) name [= expr]; or name(args);, a declarator list
  // of the type, name [= expr], ... (each name with its own initializer or
  // zeroed), or several from a call: [const] [type | auto] name, ... = call;
  // (a name alone takes its result's type, '_' discards it). T a, b = x; of
  // a local call x is decided by sema (its results), else it is a list
  RIVR_NOINLINE Stmt* decl(bool top = false) {
    Stmt* s = mks(SK::Let, cur().loc);
    s->mut = !accept(T_CONST);
    if (!accept(T_AUTO))
      s->te = type();
    s->loc = cur().loc;
    s->name = expect(T_IDENT).sym;
    if (accept(T_LPAREN)) {
      // T x(args): constructed
      s->ctor = true;
      Vec<Expr*> args;
      if (!is(T_RPAREN))
        do
          args.push(expr());
        while (accept(T_COMMA));
      expect(T_RPAREN);
      s->cargs = A.slice(args);
      expect(T_SEMI);
      return s;
    }
    if (accept(T_ASSIGN))
      s->e = expr();
    if (!is(T_COMMA)) {
      expect(T_SEMI);
      return s;
    }
    // inits: a name before the last has an initializer; bare: the names
    // after the first have no type, 'const' or 'auto'
    Stmt* all = mks(SK::Let, s->loc);
    Vec<Stmt*> vs;
    vs.push(s);
    bool inits = false, bare = true;
    while (accept(T_COMMA)) {
      inits |= vs.back()->e != nullptr;
      Stmt* v = mks(SK::Let, cur().loc);
      v->mut = !accept(T_CONST);
      bool au = accept(T_AUTO);
      Tok n = at(i + 1).k;
      bool typed = !au && !(is(T_IDENT) && (n == T_COMMA || n == T_ASSIGN || n == T_SEMI));
      if (typed)
        v->te = type();
      bare &= v->mut && !au && !typed;
      v->loc = cur().loc;
      v->name = expect(T_IDENT).sym;
      if (accept(T_ASSIGN))
        v->e = expr();
      vs.push(v);
    }
    all->body = A.slice(vs);
    Stmt* last = vs.back();
    if (!inits && last->e && (!bare || !s->te || (!top && last->e->k == EK::Call))) {
      all->e = last->e;
      last->e = nullptr;
      // T a, b = f(): a list if f gives one result
      if (bare && s->te)
        all->te = s->te;
      expect(T_SEMI);
      return all;
    }
    if (!bare)
      err(cur().loc, "a declarator list 'T a, b;' names one type, names of several types take a call's results, 'T a, U b = f();'");
    else if (!inits && !last->e && (!s->mut || !s->te))
      err(s->loc, "'%s' needs an initializer, a declarator list 'T a, b;' has none", s->mut ? "auto" : "const");
    for (Stmt* v : vs) {
      v->te = s->te;
      v->mut = s->mut;
    }
    expect(T_SEMI);
    return all;
  }

  RIVR_NOINLINE Stmt* stmt() {
    Loc l = cur().loc;
    Tok end = tailEnd;
    tailEnd = T_EOF;
    switch (cur().k) {
    case T_LBRACE:
      // a struct literal (the value ending a block)
      if (at(i + 1).k != T_RBRACE && structLitAhead())
        return simple(l, end, true);
      return block();
    case T_IF: return ifStmt(end);
    case T_WHILE: {
      Stmt* s = mks(SK::While, l);
      i++;
      s->e = cond();
      s->then_ = body();
      return s;
    }
    case T_RETURN: {
      Stmt* s = mks(SK::Return, l);
      i++;
      if (!is(T_SEMI))
        s->e = expr();
      // return a, b; of a function with several results
      if (is(T_COMMA)) {
        Vec<Expr*> vs;
        vs.push(s->e);
        while (accept(T_COMMA))
          vs.push(expr());
        s->list = A.slice(vs);
        s->e = nullptr;
      }
      expect(T_SEMI);
      return s;
    }
    case T_SWITCH: return switchStmt(l, false);
    case T_INLINE:
      if (at(i + 1).k == T_FOR)
        return inlineFor(l);
      if (at(i + 1).k == T_SWITCH) {
        i++;
        return switchStmt(l, true);
      }
      err(cur().loc, "'inline' in a function starts 'inline for' or 'inline switch'");
      return mks(SK::Block, l);
    case T_BREAK:
    case T_CONTINUE: {
      Stmt* s = mks(cur().k == T_BREAK ? SK::Break : SK::Continue, l);
      i++;
      if (is(T_IDENT))
        s->name = t[i++].sym;
      expect(T_SEMI);
      return s;
    }
    case T_CONST:
    case T_AUTO: return decl();
    case T_FOR: return forStmt(l);
    case T_THROW: {
      Stmt* s = mks(SK::Throw, l);
      i++;
      s->e = expr();
      expect(T_SEMI);
      return s;
    }
    case T_ASM: return asmStmt(l);
    case T_DEFER: {
      Stmt* s = mks(SK::Defer, l);
      i++;
      s->then_ = body();
      return s;
    }
    // name: a label of the loop that follows
    case T_IDENT:
      if (at(i + 1).k == T_COLON) {
        Sym name = cur().sym;
        i += 2;
        if (!is(T_WHILE) && !is(T_FOR) && !(is(T_INLINE) && at(i + 1).k == T_FOR)) {
          err(cur().loc, "a label must be followed by a loop, found %s", desc(cur()));
          return mks(SK::Block, l);
        }
        Stmt* s = stmt();
        (s->k == SK::Block ? s->body[s->body.n - 1] : s)->name = name;
        return s;
      }
      [[fallthrough]];
    default:
      if (startsDecl())
        return decl();
      return simple(l, end, true);
    }
  }

  // asm [volatile] ( code_expr, ... [: out_list [: in_list [: clobber_list]]] );
  RIVR_NOINLINE Stmt* asmStmt(const Loc& l) {
    Stmt* s = mks(SK::Asm, l);
    AsmStmt* a = A.make<AsmStmt>();
    s->asm_ = a;
    i++;
    a->vol = accept(T_VOLATILE);
    expect(T_LPAREN);
    Vec<AsmCode> code;
    do {
      AsmCode c;
      c.e = expr();
      code.push(c);
    } while (accept(T_COMMA));
    a->code = A.slice(code);
    auto ops = [&](Slice<AsmOp>& dst) {
      Vec<AsmOp> v;
      if (!is(T_COLON) && !is(T_RPAREN) && !is(T_EOF))
        do {
          AsmOp o;
          o.loc = cur().loc;
          if (is(T_STR))
            o.reg = t[i++].sym;
          else
            err(cur().loc, "expected register constraint string, found %s", desc(cur()));
          expect(T_LPAREN);
          o.e = expr();
          expect(T_RPAREN);
          v.push(o);
        } while (accept(T_COMMA));
      dst = A.slice(v);
    };
    if (accept(T_COLON)) {
      ops(a->outs);
      if (accept(T_COLON)) {
        ops(a->ins);
        if (accept(T_COLON)) {
          Vec<AsmClob> clobs;
          if (!is(T_RPAREN) && !is(T_EOF))
            do {
              AsmClob c;
              c.loc = cur().loc;
              if (is(T_STR))
                c.name = t[i++].sym;
              else
                err(cur().loc, "expected clobber string, found %s", desc(cur()));
              clobs.push(c);
            } while (accept(T_COMMA));
          a->clobs = A.slice(clobs);
        }
      }
    }
    expect(T_RPAREN);
    expect(T_SEMI);
    return s;
  }

  // switch e { case 1, 2: stmts  default: stmts }, no fallthrough; typed:
  // inline switch e { case i32, *_: stmts ... } on e's type
  RIVR_NOINLINE Stmt* switchStmt(const Loc& l, bool typed) {
    Stmt* s = mks(typed ? SK::TypeSwitch : SK::Switch, l);
    i++;
    s->e = cond();
    expect(T_LBRACE);
    Vec<Case> cs;
    while (!is(T_RBRACE) && !is(T_EOF) && !panic) {
      Case c;
      c.loc = cur().loc;
      if (!accept(T_DEFAULT)) {
        expect(T_CASE);
        if (typed) {
          Vec<TypeExpr*> ts;
          do
            ts.push(type());
          while (accept(T_COMMA));
          c.types = A.slice(ts);
        } else {
          Vec<Expr*> ls;
          do {
            Expr* e = expr();
            if (is(T_DOTDOT)) {
              Expr* r = mk(EK::Binary, cur().loc);
              r->op = T_DOTDOT;
              i++;
              r->a = e;
              r->b = expr();
              e = r;
            }
            ls.push(e);
          } while (accept(T_COMMA));
          c.labels = A.slice(ls);
        }
      }
      expect(T_COLON);
      Stmt* b = mks(SK::Block, cur().loc);
      Vec<Stmt*> body;
      while (!is(T_CASE) && !is(T_DEFAULT) && !is(T_RBRACE) && !is(T_EOF) && !panic) {
        tailEnd = T_CASE;
        addStmt(body, stmtRecover());
      }
      b->body = A.slice(body);
      b->tail = body.n && valued(body.back());
      s->tail |= b->tail;
      b->end = cur().loc;
      c.body = b;
      cs.push(c);
    }
    s->end = cur().loc;
    expect(T_RBRACE);
    s->cases = A.slice(cs);
    return s;
  }

  // inline for ([const] auto a : pack) body: the body parsed once per
  // element, a block that declares a = pack.k first
  RIVR_NOINLINE Stmt* inlineFor(const Loc& l) {
    i += 2;
    Stmt* s = mks(SK::Inline, l);
    expect(T_LPAREN);
    bool mut = !accept(T_CONST);
    expect(T_AUTO);
    Token& v = expect(T_IDENT);
    expect(T_COLON);
    Token& p = expect(T_IDENT);
    expect(T_RPAREN);
    if (panic)
      return s;
    if (!pack || p.sym != pack) {
      err(p.loc, "'inline for' takes the pack of a variadic generic, 'fn f<>(..., ...%s)'", S(p.sym));
      return s;
    }
    u32 start = i, n = packCopies();
    if (!n)
      body();
    Vec<Stmt*> copies;
    for (u32 k = 0; k < n; k++) {
      i = start;
      Stmt* let = mks(SK::Let, v.loc);
      let->mut = mut;
      let->name = v.sym;
      let->e = mk(EK::Name, p.loc);
      let->e->sym = instName ? packSym(k) : pack;
      Vec<Stmt*> st;
      st.push(let);
      Stmt* b = body();
      st.push(b);
      Stmt* c = mks(SK::Block, l);
      c->body = A.slice(st);
      c->end = b->end;
      copies.push(c);
    }
    s->body = A.slice(copies);
    return s;
  }

  // an expression or assignment statement, ending with ';' when semi
  RIVR_NOINLINE Stmt* simple(const Loc& l, Tok end, bool semi) {
    Expr* e = expr();
    Stmt* s;
    Tok op = compoundOp(cur().k);
    // a, b = call;: several targets of a call's results
    if (is(T_COMMA)) {
      s = mks(SK::Assign, cur().loc);
      Vec<Expr*> ts;
      ts.push(e);
      while (accept(T_COMMA))
        ts.push(expr());
      s->list = A.slice(ts);
      s->loc = cur().loc;
      expect(T_ASSIGN);
      s->e = expr();
      if (semi)
        expect(T_SEMI);
      return s;
    }
    if (is(T_ASSIGN) || op != T_EOF) {
      Loc al = cur().loc;
      i++;
      Expr* r = expr();
      if (op == T_EOF && is(T_ASSIGN)) {
        Vec<Expr*> ts;
        ts.push(e);
        ts.push(r);
        while (accept(T_ASSIGN))
          ts.push(expr());
        r = ts[ts.n - 1];
        ts.n--;
        s = mks(SK::Assign, al);
        s->op = T_ASSIGN;
        s->list = A.slice(ts);
        s->e = r;
      } else {
        s = mks(SK::Assign, al);
        s->op = op;
        s->lhs = e;
        s->e = r;
      }
    } else {
      s = mks(SK::Expr, l);
      s->e = e;
      // an expression ending its block without ';' is the block's value
      if (end != T_EOF && (is(end) || (end == T_CASE && (is(T_DEFAULT) || is(T_RBRACE))))) {
        s->tail = true;
        return s;
      }
    }
    if (semi)
      expect(T_SEMI);
    return s;
  }

  // for (init; cond; step) body: a block of init and a while with the step,
  // which continue runs too; a missing condition is true
  RIVR_NOINLINE Stmt* forStmt(Loc l) {
    i++;
    expect(T_LPAREN);
    Stmt* b = mks(SK::Block, l);
    Vec<Stmt*> v;
    if (!accept(T_SEMI)) {
      Loc il = cur().loc;
      if (is(T_CONST) || is(T_AUTO) || startsDecl())
        addStmt(v, decl());
      else
        v.push(simple(il, T_EOF, true));
    }
    Stmt* w = mks(SK::While, l);
    if (is(T_SEMI)) {
      w->e = mk(EK::Bool, cur().loc);
      w->e->ival = 1;
    } else
      w->e = expr();
    expect(T_SEMI);
    if (!is(T_RPAREN))
      w->else_ = simple(cur().loc, T_EOF, false);
    expect(T_RPAREN);
    w->then_ = body();
    v.push(w);
    b->body = A.slice(v);
    if (w->then_->k == SK::Block)
      b->end = w->then_->end;
    return b;
  }

  RIVR_NOINLINE Func* func() {
    Func* f = A.make<Func>();
    f->inlineHint = accept(T_INLINE);
    f->loc = cur().loc;
    expect(T_FN);
    if (is(T_IDENT) && std::string_view(S(cur().sym)) == "cdecl" && at(i + 1).k != T_LPAREN) {
      f->cConv = true;
      i++;
    }
    // no return type when the name is directly followed by '(', or a
    // generic's by its parameters
    bool bare = is(T_IDENT) && (at(i + 1).k == T_LPAREN || (genName && cur().sym == genName && at(i + 1).k == T_LT));
    if (!bare)
      f->retTe = resultType();
    f->name = expect(T_IDENT).sym;
    if (genName) {
      skipParams();
      if (instName)
        f->name = instName;
    }
    topFn = true;
    params(f, nullptr);
    topFn = false;
    pack = f->pack;
    cur().fmt |= FM_BODY;
    f->body = body();
    pack = 0;
    return f;
  }
  // (params) of f, after 'this' of a member function of d; a variadic
  // generic's last is its pack, '...name'
  RIVR_NOINLINE void params(Func* f, StructDecl* d) {
    expect(T_LPAREN);
    Vec<Param> ps;
    if (d) {
      Param p{};
      p.mut = false;
      p.loc = f->loc;
      p.name = strtab.intern("this");
      p.te = A.make<TypeExpr>();
      p.te->k = TypeExpr::Ptr;
      p.te->loc = f->loc;
      p.te->elem = A.make<TypeExpr>();
      p.te->elem->loc = f->loc;
      p.te->elem->name = d->name;
      ps.push(p);
    }
    if (!is(T_RPAREN)) {
      do {
        if (is(T_ELLIPSIS)) {
          packParams(f, d, ps);
          break;
        }
        Param p{};
        p.mut = !accept(T_CONST);
        p.te = type();
        p.loc = cur().loc;
        p.name = expect(T_IDENT).sym;
        if (accept(T_ASSIGN))
          p.def = expr();
        ps.push(p);
      } while (accept(T_COMMA));
    }
    expect(T_RPAREN);
    f->params = A.slice(ps);
  }
  RIVR_NOINLINE void packParams(Func* f, StructDecl* d, Vec<Param>& ps) {
    Loc l = cur().loc;
    i++;
    Token& n = expect(T_IDENT);
    if (n.k != T_IDENT)
      return;
    if (!genName || d || !topFn) {
      err(l, "a pack '...%s' needs a variadic generic function, 'fn f<>(..., ...%s)'", S(n.sym), S(n.sym));
      return;
    }
    if (!is(T_RPAREN)) {
      err(cur().loc, "the pack '...%s' must be the last parameter", S(n.sym));
      return;
    }
    f->pack = pack = n.sym;
    for (u32 k = 0; instName && k < packTys.n; k++) {
      Param p{};
      p.mut = true;
      p.te = packTys[k];
      p.loc = n.loc;
      p.name = packSym(k);
      ps.push(p);
    }
  }
  Sym memberSym(Sym s, const char* m, u32 n = ~0u) {
    return n != ~0u ? strtab.internf("%s.%s.%u", S(s), m, n) : strtab.internf("%s.%s", S(s), m);
  }

  // struct Name { [private] type field; [private] [static] fn ...;
  // [private] Name(...) {...}; [private] ~Name() {...} }, union likewise:
  // members are public unless private; the member functions are functions
  // of the module, named Name.member
  RIVR_NOINLINE StructDecl* structDecl() {
    StructDecl* d = A.make<StructDecl>();
    d->isUnion = accept(T_UNION);
    if (!d->isUnion)
      expect(T_STRUCT);
    d->loc = cur().loc;
    d->name = expect(T_IDENT).sym;
    if (genName) {
      skipParams();
      if (instName)
        d->name = instName;
    }
    // struct Derived : Base
    if (accept(T_COLON)) {
      d->baseLoc = cur().loc;
      d->baseName = expect(T_IDENT).sym;
    }
    expect(T_LBRACE);
    Vec<Field> fs;
    while (!is(T_RBRACE) && !is(T_EOF) && !panic) {
      if (is(T_PUB)) {
        err(cur().loc, "struct members are public, 'private' makes one private");
        i++;
      }
      bool pub = !accept(T_PRIVATE);
      // a field of a function type is a type, a name and ';' or ','
      u32 save = i, taken = gtTaken;
      bool fnField = is(T_FN) && skipType() && is(T_IDENT) && (at(i + 1).k == T_SEMI || at(i + 1).k == T_COMMA);
      i = save;
      gtTaken = taken;
      if (!fnField && (is(T_STATIC) || is(T_VIRTUAL) || is(T_FN) || is(T_INLINE))) {
        bool virt = accept(T_VIRTUAL);
        bool st = !virt && accept(T_STATIC);
        Func* f = A.make<Func>();
        f->inlineHint = accept(T_INLINE);
        f->loc = cur().loc;
        expect(T_FN);
        if (!(is(T_IDENT) && at(i + 1).k == T_LPAREN))
          f->retTe = resultType();
        f->mname = expect(T_IDENT).sym;
        f->name = memberSym(d->name, S(f->mname));
        params(f, st ? nullptr : d);
        f->isVirtual = virt;
        cur().fmt |= FM_BODY;
        f->body = body();
        member(d, f, st ? MK_STATIC : MK_METHOD, pub);
        continue;
      }
      // in a generic its own name (an instance's is another)
      Sym own = genName ? genName : d->name;
      if (is(T_TILDE) || (is(T_IDENT) && cur().sym == own && at(i + 1).k == T_LPAREN)) {
        bool dtor = accept(T_TILDE);
        Func* f = A.make<Func>();
        f->loc = cur().loc;
        Token& n = expect(T_IDENT);
        if (n.k == T_IDENT && n.sym != own)
          err(n.loc, "a destructor is named after its struct, '~%s'", S(own));
        params(f, d);
        if (dtor && f->params.n > 1)
          err(f->loc, "a destructor takes no parameters");
        // Name(params) : Base(args) { ... }
        if (!dtor && accept(T_COLON)) {
          Token& b = expect(T_IDENT);
          if (b.k == T_IDENT && b.sym != d->baseName)
            err(b.loc, "'%s' is not the base of '%s'", S(b.sym), S(d->name));
          expect(T_LPAREN);
          Vec<Expr*> args;
          if (!is(T_RPAREN))
            do
              args.push(expr());
            while (accept(T_COMMA));
          expect(T_RPAREN);
          f->baseCall = true;
          f->baseArgs = A.slice(args);
        }
        f->mname = d->name;
        f->name = dtor ? strtab.internf("%s.~%s", S(d->name), S(d->name)) : memberSym(d->name, S(d->name), f->params.n - 1);
        cur().fmt |= FM_BODY;
        f->body = body();
        member(d, f, dtor ? MK_DTOR : MK_CTOR, pub);
        continue;
      }
      // type a, b, c; declares each name of the type
      Field f;
      f.pub = pub;
      f.te = type();
      do {
        f.loc = cur().loc;
        f.name = expect(T_IDENT).sym;
        fs.push(f);
      } while (accept(T_COMMA));
      if (is(T_ASSIGN))
        err(cur().loc, "struct fields have no initializers, they start zeroed");
      expect(T_SEMI);
    }
    expect(T_RBRACE);
    d->fields = A.slice(fs);
    return d;
  }

  RIVR_NOINLINE void member(StructDecl* d, Func* f, u8 kind, bool pub) {
    f->owner = d;
    f->member = kind;
    f->mpub = pub;
    f->index = m.funcs.n;
    m.funcs.push(f);
    d->funcs.push(f);
    if (kind == MK_DTOR) {
      if (d->dtor)
        err(f->loc, "'%s' has more than one destructor", S(d->name));
      d->dtor = f;
    }
  }

  // [flags] enum [base] Name { Item [= value], ... }; flags is no keyword
  bool flagsEnum() { return is(T_IDENT) && cur().sym == symFlags && at(i + 1).k == T_ENUM; }
  RIVR_NOINLINE EnumDecl* enumDecl() {
    EnumDecl* d = A.make<EnumDecl>();
    if (flagsEnum()) {
      d->flags = true;
      i++;
    }
    expect(T_ENUM);
    if (at(i + 1).k != T_LBRACE)
      d->base = type();
    d->loc = cur().loc;
    d->name = expect(T_IDENT).sym;
    cur().fmt |= FM_LIT;
    expect(T_LBRACE);
    Vec<EnumItem> items;
    while (!is(T_RBRACE) && !is(T_EOF) && !panic) {
      EnumItem it;
      it.loc = cur().loc;
      it.name = expect(T_IDENT).sym;
      if (accept(T_ASSIGN))
        it.value = expr();
      items.push(it);
      if (!accept(T_COMMA))
        break;
    }
    expect(T_RBRACE);
    d->items = A.slice(items);
    return d;
  }

  // 'pub', 'fn', 'struct', 'union' and 'enum' only appear at the top level, so they are resync points
  RIVR_NOINLINE void skipToFn() {
    while (!is(T_EOF) && !is(T_FN) && !(is(T_INLINE) && at(i + 1).k == T_FN) && !is(T_STRUCT) && !is(T_UNION) && !is(T_ENUM) && !is(T_PUB) && !is(T_IMPORT) && !flagsEnum())
      i++;
    panic = false;
  }

  // a generic declaration: checked for its syntax (into a scratch module),
  // its tokens kept for the instances
  RIVR_NOINLINE bool generic(bool pub) {
    u32 nameAt;
    Vec<Sym> ps;
    if (!(is(T_STRUCT) || is(T_UNION) || is(T_FN) || is(T_INLINE)) || !genericHeader(t, i, nameAt, ps))
      return false;
    Generic* g = A.make<Generic>();
    g->name = t[nameAt].sym;
    g->loc = t[nameAt].loc;
    g->pub = pub;
    g->isStruct = is(T_STRUCT) || is(T_UNION);
    for (u32 a = 0; a < ps.n; a++)
      for (u32 b = 0; b < a; b++)
        if (ps[a] == ps[b])
          errorAt(g->loc, "type parameter '%s' of '%s' appears twice", S(ps[a]), S(g->name));
    g->params = A.slice(ps);
    // a struct's member functions would join the module: into a scratch one
    Module scratch;
    Parser q(t, g->isStruct ? scratch : m);
    q.i = i;
    q.stmtStart = i;
    q.genName = g->name;
    if (g->isStruct)
      q.structDecl();
    else
      g->decl = q.func();
    g->variadic = g->decl && g->decl->pack;
    if (!ps.n && g->isStruct)
      errorAt(g->loc, "generic %s '%s' without type parameters", is(T_UNION) ? "union" : "struct", S(g->name));
    else if (!ps.n && !g->variadic && !q.panic)
      errorAt(g->loc, "'<>' makes '%s' a variadic generic, its last parameter the pack '...name'", S(g->name));
    for (u32 k = i; k < q.i; k++)
      g->toks.push(t[k]);
    Token eof;
    eof.k = T_EOF;
    eof.loc = q.cur().loc;
    g->toks.push(eof);
    i = q.i;
    if (q.panic)
      skipToFn();
    m.generics.push(g);
    return true;
  }

  RIVR_NOINLINE void run() {
    while (!is(T_EOF)) {
      stmtStart = i;
      // import a.b;: the driver loaded a/b.rv (importedFiles)
      if (accept(T_IMPORT)) {
        do
          expect(T_IDENT);
        while (accept(T_DOT));
        expect(T_SEMI);
        if (panic)
          skipToFn();
        continue;
      }
      // pub: exported and visible in all files
      bool pub = accept(T_PUB);
      if (pub && !is(T_STRUCT) && !is(T_UNION) && !is(T_ENUM) && !flagsEnum() && !is(T_FN) && !(is(T_INLINE) && at(i + 1).k == T_FN) && !is(T_CONST) && !is(T_AUTO) && !startsDecl()) {
        err(cur().loc, "'pub' must be followed by a function, type or global, found %s", desc(cur()));
        skipToFn();
        continue;
      }
      if (generic(pub))
        continue;
      if (is(T_STRUCT) || is(T_UNION)) {
        m.structs.push(structDecl());
        m.structs.back()->pub = pub;
        if (panic)
          skipToFn();
        continue;
      }
      if (is(T_ENUM) || flagsEnum()) {
        m.enums.push(enumDecl());
        m.enums.back()->pub = pub;
        if (panic)
          skipToFn();
        continue;
      }
      if (is(T_CONST) || is(T_AUTO) || startsDecl()) {
        u32 from = m.globals.n;
        addStmt(m.globals, decl(true));
        for (u32 k = from; k < m.globals.n; k++)
          m.globals[k]->pub = pub;
        if (panic)
          skipToFn();
        continue;
      }
      if (!is(T_FN) && !(is(T_INLINE) && at(i + 1).k == T_FN)) {
        err(cur().loc, "expected 'fn', 'struct', 'union', 'enum' or a declaration, found %s", desc(cur()));
        skipToFn();
        continue;
      }
      Func* f = func();
      f->pub = pub;
      f->index = m.funcs.n;
      m.funcs.push(f);
      if (panic)
        skipToFn();
    }
  }
};
}  // namespace

void parseTokens(Vec<Token>& toks, Module& m) {
  Parser p(toks, m);
  p.run();
}

// a parser of g's tokens for an instance: the parameters bound to args
RIVR_NOINLINE static void instance(Parser& p, Generic* g, Slice<Type*> args, Sym name) {
  p.genName = g->name;
  p.instName = name;
  p.tparams = g->params;
  Vec<TypeExpr*> self;
  for (Type* a : args) {
    TypeExpr* te = p.A.make<TypeExpr>();
    te->k = TypeExpr::Bound;
    te->loc = g->loc;
    te->bound = a;
    self.push(te);
  }
  // a variadic one's pack takes the arguments past the parameters; its bare
  // name is deduced again (recursion with other types)
  p.selfArgs = p.A.slice(self);
  if (g->variadic) {
    p.packTys = p.selfArgs;
    p.packTys.p += g->params.n;
    p.packTys.n -= g->params.n;
    p.selfArgs.n = g->params.n;
    p.variadic = true;
  }
}
StructDecl* parseStructInstance(Module& m, Generic* g, Slice<Type*> args, Sym name) {
  Parser p(g->toks, m);
  instance(p, g, args, name);
  return p.structDecl();
}
Func* parseFuncInstance(Module& m, Generic* g, Slice<Type*> args, Sym name) {
  Parser p(g->toks, m);
  instance(p, g, args, name);
  Func* f = p.func();
  f->index = m.funcs.n;
  m.funcs.push(f);
  return f;
}
