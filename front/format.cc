// rivr - source formatter (rivr --format): the layout of STYLE.md from the
// tokens of a file the parser accepted, the roles it marked on them
// (Token::fmt) and the comments between them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "front/ast.h"
#include "comp/compile.h"
#include <unistd.h>

static const u32 COLS = 100;

RIVR_NOINLINE static int binop(Tok k) {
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
// a binary operator that cannot start a statement (the parser's cond())
static bool continues(Tok k) { return k == T_AS || (binop(k) && k != T_MINUS && k != T_STAR && k != T_AMP); }

static u32 width(std::string_view s) {
  u32 w = 0;
  for (char c : s)
    w += ((u8)c & 0xc0) != 0x80;
  return w;
}

namespace {
// the statement structure: Run tokens [a, b) (b past ';' unless tail),
// Block '{' a, '}' b, If/Loop/Switch the header [a, b) (Loop: a label,
// 'while', 'for (...)', 'inline for (...)' or 'defer') and the condition
// [ca, cb) without its parentheses; Switch: kids the cases (Blocks from
// 'case' a to its ':' b), end its '}'; end: past the statement
struct Node {
  enum K : u8 { Run,
                Block,
                If,
                Loop,
                Switch } k = Run;
  bool paren = false, tail = false;
  u32 a = 0, b = 0, ca = 0, cb = 0, end = 0;
  Node *body = nullptr, *els = nullptr;
  Slice<Node*> kids;
};

struct Fmt {
  Vec<Token>& t;
  const char* s;
  u32 n;
  Arena A;
  // comments: offset, length, newlines before; per token its first comment
  // and the newlines between it and what precedes
  struct Cmt {
    u32 off, len, nl;
  };
  Vec<Cmt> cm;
  Vec<u32> off, cfirst, nlb;
  u32 ci = 0;  // the next comment to print

  // output lines: indentation, code [c0, c1) of cb, trailing comment [t0, t1)
  // of tb (blank: both empty)
  struct Line {
    u32 ind, c0, c1, t0, t1;
  };
  Vec<Line> lines;
  std::string cb, tb;
  // the line being built, its breaks (after an operator or ',') with their
  // bracket depth
  struct Brk {
    u32 pos, level;
  };
  std::string cur;
  Vec<Brk> brk;
  u32 curInd = 0, depth = 0, ind = 0;
  // list: in a literal over lines (continued at its level), lineList: the
  // line started there
  // head: in the head of a statement that opens a body (if, while, for,
  // switch, fn, struct), whose continuations go two levels deeper
  bool pend = false, blank = false, atStart = true, glue = false, list = false, lineList = false, head = false, lineHead = false;
  u32 cont = 0;
  Tok lastK = T_EOF;
  u8 lastF = 0;

  Fmt(Vec<Token>& toks, const char* src, u32 len) : t(toks), s(src), n(len) {}

  std::string_view text(u32 k) { return std::string_view(s + off[k], t[k].k == T_EOF ? 0 : t[k].len); }
  bool isLineCmt(const Cmt& c) { return s[c.off + 1] == '/'; }

  // token offsets from their lines and columns, the comments between them
  RIVR_NOINLINE void scan() {
    Vec<u32> ls;
    ls.push(0);
    for (u32 p = 0; p < n; p++)
      if (s[p] == '\n')
        ls.push(p + 1);
    u32 prev = 0;
    for (u32 k = 0; k < t.n; k++) {
      u32 o = t[k].k == T_EOF ? n : ls[t[k].loc.line - 1] + t[k].loc.col - 1;
      off.push(o);
      cfirst.push(cm.n);
      u32 nl = 0;
      for (u32 p = prev; p < o;) {
        if (s[p] == '\n') {
          nl++;
          p++;
        } else if (s[p] == '/' && p + 1 < o && (s[p + 1] == '/' || s[p + 1] == '*')) {
          u32 e = p + 2;
          if (s[p + 1] == '/')
            while (e < o && s[e] != '\n')
              e++;
          else {
            while (e + 1 < o && !(s[e] == '*' && s[e + 1] == '/'))
              e++;
            e += 2;
          }
          u32 l = e;
          while (l > p && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r'))
            l--;
          cm.push(Cmt{p, l - p, nl});
          nl = 0;
          p = e;
        } else
          p++;
      }
      nlb.push(nl);
      prev = o + t[k].len;
    }
    cfirst.push(cm.n);
  }

  // comments leading the tokens after a up to b
  bool hasCmt(u32 a, u32 b) { return cfirst[b + 1] > cfirst[a + 1]; }
  RIVR_NOINLINE u32 match(u32 k) {
    for (u32 d = 0; k < t.n; k++) {
      Tok x = t[k].k;
      if (x == T_LPAREN || x == T_LBRACK || x == T_LBRACE)
        d++;
      else if ((x == T_RPAREN || x == T_RBRACK || x == T_RBRACE) && !--d)
        return k;
      else if (x == T_EOF)
        break;
    }
    return t.n - 1;
  }

  // --- the statement structure ---
  Node* mk(Node::K k, u32 a) {
    Node* x = A.make<Node>();
    x->k = k;
    x->a = a;
    return x;
  }
  Node* block(u32& k) {
    Node* x = mk(Node::Block, k);
    x->b = match(k);
    Vec<Node*> v;
    for (k++; k < x->b;)
      v.push(stmt(k));
    x->kids = A.slice(v);
    k = x->end = x->b + 1;
    return x;
  }
  Node* body(u32& k) { return t[k].k == T_LBRACE && !(t[k].fmt & (FM_LIT | FM_EXPR)) ? block(k) : stmt(k); }
  RIVR_NOINLINE void cond(Node* x, u32& k) {
    if (t[k].k == T_LPAREN) {
      u32 m = match(k);
      if (!continues(t[m + 1].k)) {
        x->paren = true;
        x->ca = k + 1;
        x->cb = m;
        k = m + 1;
        return;
      }
    }
    x->ca = k;
    for (u32 d = 0; k < t.n && t[k].k != T_EOF; k++) {
      Tok y = t[k].k;
      if (y == T_LBRACE && !d && !(t[k].fmt & (FM_LIT | FM_EXPR)))
        break;
      if (y == T_LPAREN || y == T_LBRACK || y == T_LBRACE)
        d++;
      else if (y == T_RPAREN || y == T_RBRACK || y == T_RBRACE)
        d--;
    }
    x->cb = k;
  }
  RIVR_NOINLINE Node* stmt(u32& k) {
    u32 a = k, h = t[k].k == T_IDENT && t[k + 1].k == T_COLON ? k + 2 : k;
    Tok x = t[h].k, y = t[h + 1].k;
    Node* r;
    if (x == T_LBRACE && h == k && !(t[k].fmt & FM_LIT))
      return block(k);
    if (x == T_IF) {
      r = mk(Node::If, a);
      k = r->b = h + 1;
      cond(r, k);
      r->body = body(k);
      if (t[k].k == T_ELSE) {
        k++;
        r->els = body(k);
      }
    } else if (x == T_WHILE || x == T_FOR || x == T_DEFER || (x == T_INLINE && y == T_FOR)) {
      r = mk(Node::Loop, a);
      k = h + (x == T_INLINE) + 1;
      if (x != T_WHILE && x != T_DEFER)
        k = match(k) + 1;
      r->b = k;
      if (x == T_WHILE)
        cond(r, k);
      r->body = body(k);
    } else if (x == T_SWITCH || (x == T_INLINE && y == T_SWITCH)) {
      r = mk(Node::Switch, a);
      k = r->b = h + (x == T_INLINE) + 1;
      cond(r, k);
      u32 e = match(k);
      Vec<Node*> cs;
      for (k++; k < e;) {
        Node* c = mk(Node::Block, k);
        while (t[k].k != T_COLON)
          k++;
        c->b = k++;
        Vec<Node*> v;
        while (k < e && t[k].k != T_CASE && t[k].k != T_DEFAULT)
          v.push(stmt(k));
        c->kids = A.slice(v);
        cs.push(c);
      }
      r->kids = A.slice(cs);
      k = e + 1;
    } else {
      r = mk(Node::Run, a);
      for (u32 d = 0; t[k].k != T_EOF; k++) {
        Tok z = t[k].k;
        if (!d && (z == T_RBRACE || z == T_CASE || z == T_DEFAULT || (z == T_ELSE && !(t[k].fmt & FM_EXPR))))
          break;
        if (!d && z == T_SEMI) {
          k++;
          break;
        }
        if (z == T_LPAREN || z == T_LBRACK || z == T_LBRACE)
          d++;
        else if (z == T_RPAREN || z == T_RBRACK || z == T_RBRACE)
          d--;
      }
      r->b = k;
      r->tail = t[k - 1].k != T_SEMI;
    }
    r->end = k;
    return r;
  }

  // --- output ---
  RIVR_NOINLINE void pushLine(u32 lind, std::string_view code, std::string_view cmt) {
    Line l{lind, (u32)cb.size(), 0, (u32)tb.size(), 0};
    cb += code;
    tb += cmt;
    l.c1 = (u32)cb.size();
    l.t1 = (u32)tb.size();
    lines.push(l);
  }
  // the line built, broken where it is too long, continued one level
  // deeper (a head two): of the breaks that fill at least half of the line
  // the last at the lowest level (bracket depth, then operator precedence),
  // else the last that fits (or the first)
  RIVR_NOINLINE void flush(std::string_view cmt = {}) {
    std::string_view c = cur;
    u32 start = 0, lind = curInd;
    while (lind + width(c.substr(start)) > COLS) {
      int best = -1, last = -1;
      for (u32 j = 0; j < brk.n; j++) {
        Brk& b = brk[j];
        if (b.pos <= start || b.pos >= c.size())
          continue;
        u32 w = width(c.substr(start, b.pos - start));
        if (lind + w > COLS) {
          last = last < 0 ? j : last;
          break;
        }
        last = j;
        if (2 * w >= COLS - lind && (best < 0 || b.level <= brk[best].level))
          best = j;
      }
      best = best < 0 ? last : best;
      if (best < 0)
        break;
      pushLine(lind, c.substr(start, brk[best].pos - start), {});
      start = brk[best].pos + (c[brk[best].pos] == ' ' ? 1 : 0);
      lind = curInd + (lineList ? 0 : 4u << lineHead);
    }
    pushLine(lind, c.substr(start), cmt);
    cur.clear();
    brk.clear();
    pend = false;
    atStart = false;
  }
  RIVR_NOINLINE void nl() {
    if (!cur.empty())
      pend = true;
  }
  RIVR_NOINLINE void put(std::string_view x, bool sp) {
    if (pend)
      flush();
    if (cur.empty()) {
      if (blank && !atStart)
        pushLine(0, {}, {});
      blank = false;
      curInd = (ind + cont) * 4;
      lineList = list;
      lineHead = false;
    } else if (sp && !glue)
      cur += ' ';
    glue = false;
    cur += x;
    lineHead |= head;
  }
  RIVR_NOINLINE static bool space(Tok p, u8 pf, Tok c, u8 cf) {
    if (c == T_DOTDOT || p == T_DOTDOT)
      return false;
    if (c == T_DOT)
      return p == T_COMMA || p == T_LBRACE;
    if (c == T_RPAREN || c == T_RBRACK || c == T_COMMA || c == T_SEMI || (p == T_LBRACE && c == T_RBRACE))
      return false;
    if (p == T_LPAREN || p == T_LBRACK || p == T_DOT || p == T_ELLIPSIS || p == T_BANG || p == T_TILDE || (pf & FM_PREFIX))
      return false;
    if ((cf & FM_ANGLE) || (p == T_LT && (pf & FM_ANGLE)))
      return false;
    bool after = p == T_IDENT || p == T_RPAREN || p == T_RBRACK;
    if (c == T_LPAREN)
      return !(after || (pf & FM_ANGLE) || p == T_SIZEOF || p == T_ALIGNOF || p == T_COUNTOF || p == T_ASM || p == T_VOLATILE || p == T_STR);
    if (c == T_LBRACK && !(cf & FM_LIT))
      return !after;
    return !(p == T_RBRACK && (c == T_IDENT || c == T_FN || c == T_VOLATILE || (cf & FM_PREFIX)));
  }
  // the text of token kind k (fmt f), spaced after what precedes
  RIVR_NOINLINE void emit(std::string_view x, Tok k, u8 f) {
    put(x, space(lastK, lastF, k, f));
    if (k == T_LPAREN || k == T_LBRACK || k == T_LBRACE)
      depth++;
    else if ((k == T_RPAREN || k == T_RBRACK || k == T_RBRACE) && depth)
      depth--;
    else if (k == T_COMMA || (binop(k) && !(f & (FM_PREFIX | FM_ANGLE))))
      brk.push(Brk{(u32)cur.size(), depth * 16 + binop(k)});
    lastK = k;
    lastF = f;
  }
  void sym(Tok k) { emit(tokName(k), k, 0); }
  void contd(bool start) {
    if (!start)
      cont = std::max(cont, head ? 2u : 1u);
  }

  // the comments up to token k's; at a statement's start blank lines
  // before them and between them and k stay (one), else lines they end
  // continue one level deeper (a head: two)
  RIVR_NOINLINE void comments(u32 k, bool start) {
    for (; ci < cfirst[k + 1]; ci++) {
      Cmt& c = cm[ci];
      std::string_view x(s + c.off, c.len);
      if (!c.nl && !cur.empty()) {
        // a line comment, or after a statement any: trailing its line
        if (isLineCmt(c) || pend) {
          flush(x);
          contd(start);
        } else {
          put(x, true);
          lastK = T_COMMA;
        }
        continue;
      }
      if (!cur.empty())
        flush();
      contd(start);
      blank |= c.nl > 1 && start;
      put(x, false);
      flush();
    }
    blank |= start && nlb[k] > 1;
  }
  RIVR_NOINLINE void tok(u32 k) {
    comments(k, false);
    emit(text(k), t[k].k, t[k].fmt);
  }

  // tokens [a, b) on the line; of a literal over lines (items) an item
  // the source put on a new line starts one
  RIVR_NOINLINE void run(u32 a, u32 b, bool items = false) {
    for (u32 k = a, d = 0; k < b; k++) {
      Tok x = t[k].k;
      if (items && !d && (k == a || t[k - 1].k == T_COMMA)) {
        comments(k, true);
        if (nlb[k])
          nl();
      }
      if (x == T_IF) {
        k = ifExpr(k, b);
        continue;
      }
      if (x == T_SWITCH && k + 1 < b) {
        u32 j = k;
        Node* sw = stmt(j);
        bool h = head;
        u32 c = cont;
        head = false;
        cont = 0;
        stmt(sw);
        cont = c;
        head = h;
        k = sw->end - 1;
        continue;
      }
      if (x == T_LBRACE || (x == T_LBRACK && (t[k].fmt & FM_LIT))) {
        k = brace(k);
        continue;
      }
      if (x == T_LPAREN || x == T_LBRACK)
        d++;
      else if (x == T_RPAREN || x == T_RBRACK)
        d--;
      tok(k);
    }
  }
  // a branch {e} of one expression on one line, printable without braces
  bool bare(u32 k) {
    if (t[k].k != T_LBRACE || (t[k].fmt & FM_LIT))
      return false;
    u32 m = match(k);
    return m > k + 1 && t[k + 1].k != T_IF && !hasSemi(k + 1, m) && !hasCmt(k, m);
  }
  // an if expression at k (before b): if (c) a else b where its branches are
  // single expressions, else as written; the last token's index
  RIVR_NOINLINE u32 ifExpr(u32 k, u32 b) {
    if (t[k + 1].k == T_LPAREN) {
      u32 m = match(k + 1);
      if (m + 1 < b && !continues(t[m + 1].k) && t[m + 1].k != T_LBRACE) {
        tok(k);
        run(k + 1, m + 1);
        lastK = T_ELSE;
        return m;
      }
    }
    u32 lb = k + 1;
    for (u32 d = 0; lb < b; lb++) {
      Tok y = t[lb].k;
      if (y == T_LBRACE && !d && !(t[lb].fmt & FM_LIT))
        break;
      if (y == T_LPAREN || y == T_LBRACK || y == T_LBRACE)
        d++;
      else if (y == T_RPAREN || y == T_RBRACK || y == T_RBRACE)
        d--;
    }
    tok(k);
    u32 rb = lb < b ? match(lb) : b, e = rb + 2, m = 0;
    bool ok = lb < b && bare(lb) && rb + 1 < b && t[rb + 1].k == T_ELSE;
    // an else block unbraced only where nothing follows it to extend it
    if (ok && t[e].k == T_LBRACE) {
      m = match(e);
      Tok n = m + 1 < b ? t[m + 1].k : T_SEMI;
      ok = bare(e) && (n == T_SEMI || n == T_RPAREN || n == T_COMMA || n == T_RBRACK || n == T_RBRACE);
    }
    if (!ok)
      return k;
    bool par = t[k + 1].k == T_LPAREN && match(k + 1) == lb - 1;
    if (!par)
      sym(T_LPAREN);
    run(k + 1, lb);
    if (!par)
      sym(T_RPAREN);
    // the branch apart from the condition as after a keyword (not a call)
    lastK = T_ELSE;
    run(lb + 1, rb);
    tok(rb + 1);
    if (!m)
      return rb + 1;
    run(e + 1, m);
    return m;
  }
  RIVR_NOINLINE bool hasSemi(u32 a, u32 b) {
    for (u32 k = a; k < b; k++)
      if (t[k].k == T_SEMI)
        return true;
    return false;
  }
  // a literal, enum body or block in an expression at k: on the line, or
  // over lines when the source has them (a block: when it has statements)
  RIVR_NOINLINE u32 brace(u32 k) {
    u32 m = match(k);
    bool lit = t[k].fmt & FM_LIT;
    if (lit ? !nlb[k + 1] && cfirst[k + 2] == cfirst[k + 1] : !hasSemi(k + 1, m) && !hasCmt(k, m)) {
      tok(k);
      run(k + 1, m);
      tok(m);
      return m;
    }
    bool h = head;
    head = false;
    if (!lit) {
      u32 j = k;
      blockBody(block(j));
      head = h;
      return m;
    }
    tok(k);
    u32 c = cont;
    bool l = list;
    cont = 0;
    list = true;
    ind++;
    nl();
    run(k + 1, m, true);
    comments(m, true);
    ind--;
    blank = false;
    list = l;
    nl();
    tok(m);
    cont = c;
    head = h;
    return m;
  }

  // --- statements ---
  RIVR_NOINLINE void line(Node* x) {
    nl();
    cont = 0;
    lastK = T_EOF;
    comments(x->a, true);
    stmt(x);
  }
  RIVR_NOINLINE void open() {
    sym(T_LBRACE);
    ind++;
    nl();
    atStart = true;
  }
  RIVR_NOINLINE void close(u32 k) {
    comments(k, true);
    ind--;
    blank = false;
    nl();
    cont = 0;
    if (k)
      tok(k);
    else
      sym(T_RBRACE);
  }
  // b's statements in braces (a Block's own or one)
  RIVR_NOINLINE void blockBody(Node* b) {
    if (b->k != Node::Block) {
      open();
      line(b);
      close(0);
      return;
    }
    if (!b->kids.n && !hasCmt(b->a, b->b)) {
      tok(b->a);
      tok(b->b);
      return;
    }
    comments(b->a, false);
    open();
    for (Node* x : b->kids)
      line(x);
    close(b->b);
  }
  // the one statement of a body without braces, null if it needs them
  Node* single(Node* b) {
    if (b->k != Node::Block)
      return b;
    return b->kids.n == 1 && !hasCmt(b->a, b->b) ? b->kids[0] : nullptr;
  }
  RIVR_NOINLINE static bool valued(Node* x) {
    if (x->k == Node::Block)
      return x->kids.n && valued(x->kids[x->kids.n - 1]);
    if (x->k == Node::Switch)
      for (Node* c : x->kids)
        if (valued(c))
          return true;
    return x->k == Node::Run ? x->tail : x->k == Node::If && valued(x->body);
  }
  Node* elseIf(Node* e) {
    Node* x = e ? single(e) : nullptr;
    return x && x->k == Node::If ? x : nullptr;
  }
  // a statement, or a loop or an if without else of such a body
  bool plain(Node* x) {
    if (x->k == Node::Run)
      return !x->tail;
    return (x->k == Node::Loop || (x->k == Node::If && !x->els)) && !needsBlock(x->body, false);
  }
  RIVR_NOINLINE bool needsBlock(Node* b, bool beforeElse) {
    Node* x = single(b);
    return !x || !plain(x) || (beforeElse && endsOpen(x));
  }
  // any branch of the if chain at x needs braces
  RIVR_NOINLINE bool chainBraced(Node* x) {
    for (; x; x = elseIf(x->els)) {
      if (needsBlock(x->body, x->els))
        return true;
      if (x->els && !elseIf(x->els) && needsBlock(x->els, false))
        return true;
    }
    return false;
  }
  // printed without braces, x ends in an if without else (dangling)
  RIVR_NOINLINE bool endsOpen(Node* x) {
    if (x->k == Node::Loop)
      return !needsBlock(x->body, false) && endsOpen(single(x->body));
    if (x->k != Node::If || chainBraced(x))
      return false;
    while (elseIf(x->els))
      x = elseIf(x->els);
    return !x->els || endsOpen(single(x->els));
  }
  // the condition: in parentheses for a body without braces, else without
  // them unless a leading parenthesized part would become the condition
  RIVR_NOINLINE void condition(Node* x, bool braced) {
    bool par = !braced;
    if (braced && x->paren && t[x->ca].k == T_LPAREN) {
      u32 m = match(x->ca);
      par = m + 1 < x->cb && !continues(t[m + 1].k);
    }
    if (par)
      sym(T_LPAREN);
    run(x->ca, x->cb);
    if (par)
      sym(T_RPAREN);
  }
  RIVR_NOINLINE void branch(Node* b, bool braced) {
    if (braced) {
      blockBody(b);
      return;
    }
    ind++;
    line(single(b));
    ind--;
    cont = 0;
  }
  RIVR_NOINLINE void stmt(Node* x) {
    switch (x->k) {
    case Node::Run: run(x->a, x->b); break;
    case Node::Block: blockBody(x); break;
    case Node::If: {
      if (valued(x) && !hasSemi(x->a, x->end) && !hasCmt(x->a, x->end - 1)) {
        run(x->a, x->end);
        break;
      }
      bool braced = valued(x) || chainBraced(x);
      head = true;
      tok(x->a);
      for (;;) {
        condition(x, braced);
        head = false;
        branch(x->body, braced);
        if (!x->els)
          break;
        if (!braced)
          nl();
        sym(T_ELSE);
        Node* e = elseIf(x->els);
        if (e) {
          head = true;
          tok(e->a);
          x = e;
          continue;
        }
        branch(x->els, braced);
        break;
      }
      break;
    }
    case Node::Loop: {
      u32 h = x->a;
      if (t[h + 1].k == T_COLON) {
        tok(h);
        glue = true;
        tok(h + 1);
        h += 2;
      }
      head = t[h].k != T_DEFER;
      run(h, x->b);
      bool braced = needsBlock(x->body, false);
      if (x->ca < x->cb)
        condition(x, braced);
      head = false;
      if (t[h].k == T_DEFER && !braced)
        stmt(single(x->body));
      else
        branch(x->body, braced);
      break;
    }
    case Node::Switch: {
      head = true;
      run(x->a, x->b);
      condition(x, true);
      u32 o = x->cb + x->paren;
      tok(o);
      head = false;
      ind++;
      atStart = true;
      for (Node* c : x->kids) {
        ind--;
        nl();
        cont = 0;
        lastK = T_EOF;
        comments(c->a, true);
        run(c->a, c->b);
        glue = true;
        tok(c->b);
        ind++;
        atStart = true;
        for (Node* y : c->kids)
          line(y);
      }
      close(x->end - 1);
      break;
    }
    }
  }

  // --- top level ---
  // a function's body: a block, a statement on the line or below
  RIVR_NOINLINE void fnBody(Node* b) {
    if (b->k == Node::Block)
      blockBody(b);
    else if (b->k == Node::Run)
      stmt(b);
    else {
      ind++;
      line(b);
      ind--;
    }
  }
  // the end of a header at k: a function's body, ';' (or a '{' when brace)
  RIVR_NOINLINE u32 headerEnd(u32 k, bool brace) {
    for (; t[k].k != T_EOF && !(t[k].fmt & FM_BODY) && t[k].k != T_SEMI; k++)
      if (brace && t[k].k == T_LBRACE)
        break;
      else if (t[k].k == T_LPAREN || t[k].k == T_LBRACK || t[k].k == T_LBRACE)
        k = match(k);
    return k;
  }
  // struct or union members from '{' at k
  RIVR_NOINLINE u32 members(u32 k) {
    u32 e = match(k);
    tok(k);
    if (e == k + 1 && !hasCmt(k, e)) {
      tok(e);
      return e + 1;
    }
    ind++;
    nl();
    atStart = true;
    for (k++; k < e;) {
      nl();
      cont = 0;
      lastK = T_EOF;
      comments(k, true);
      u32 h = headerEnd(k, false);
      if (t[h].fmt & FM_BODY) {
        u32 j = h;
        Node* b = body(j);
        head = b->k != Node::Run;
        run(k, h);
        head = false;
        k = j;
        fnBody(b);
      } else {
        run(k, h + 1);
        k = h + 1;
      }
    }
    close(e);
    return e + 1;
  }
  RIVR_NOINLINE void file() {
    bool prevMulti = false;
    for (u32 k = 0; t[k].k != T_EOF;) {
      u32 h = k + (t[k].k == T_PUB);
      h += t[h].k == T_IDENT && t[h + 1].k == T_ENUM;  // flags enum
      Tok x = t[h].k;
      u32 e = headerEnd(k, x == T_STRUCT || x == T_UNION || x == T_ENUM), j = e;
      Node* b = t[e].fmt & FM_BODY ? body(j) : nullptr;
      // over several lines: a block or compound statement, a struct, a
      // literal or enum the source has over lines
      bool multi = b ? b->k != Node::Run : x == T_STRUCT || x == T_UNION;
      for (u32 i = k; !b && i <= j; i++)
        multi |= (t[i].fmt & FM_LIT) && nlb[i + 1];
      nl();
      cont = 0;
      blank = k && (multi || prevMulti);
      lastK = T_EOF;
      comments(k, true);
      if (b) {
        head = b->k != Node::Run;
        run(k, e);
        head = false;
        fnBody(b);
        k = j;
      } else if (t[e].k == T_LBRACE) {
        head = true;
        run(k, e);
        head = false;
        k = x == T_ENUM ? brace(e) + 1 : members(e);
      } else {
        run(k, e + 1);
        k = e + 1;
      }
      prevMulti = multi;
    }
    nl();
    lastK = T_EOF;
    comments(t.n - 1, true);
    if (!cur.empty())
      flush();
  }

  // the lines, trailing comments of consecutive lines aligned
  std::string output() {
    std::string o;
    for (u32 i = 0; i < lines.n;) {
      u32 j = i, w = 0;
      for (; j < lines.n && lines[j].t1 > lines[j].t0; j++)
        w = std::max(w, lines[j].ind + width(std::string_view(cb).substr(lines[j].c0, lines[j].c1 - lines[j].c0)));
      for (u32 k = i; k < std::max(j, i + 1); k++) {
        Line& l = lines[k];
        std::string_view c = std::string_view(cb).substr(l.c0, l.c1 - l.c0);
        if (!c.empty() || l.t1 > l.t0)
          o.append(l.ind, ' ');
        o += c;
        if (l.t1 > l.t0) {
          o.append(w + 2 - l.ind - width(c), ' ');
          o += std::string_view(tb).substr(l.t0, l.t1 - l.t0);
        }
        o += '\n';
      }
      i = std::max(j, i + 1);
    }
    return o;
  }
};
}  // namespace

// rivr --format [-i | -w | --check] FILE...: each file formatted to
// stdout, rewritten, or named when its formatting differs (exit 1)
int formatMain(int argc, char** argv) {
  bool write = false, check = false;
  Vec<const char*> files;
  for (int i = 0; i < argc; i++) {
    std::string_view a = argv[i];
    if (a == "-i" || a == "-w")
      write = true;
    else if (a == "--check")
      check = true;
    else if (a.size() > 1 && a[0] == '-') {
      fprintf(stderr, "rivr --format: unknown option '%s'\n", argv[i]);
      return 1;
    } else
      files.push(argv[i]);
  }
  if (!files.n || (write && check)) {
    fprintf(stderr, "usage: rivr --format [-i | -w | --check] file.rv...\n");
    return 1;
  }
  setErrorLimit(0);
  Vec<Vec<Token>> toks;
  Vec<u32> errs;
  for (const char* f : files) {
    SrcFile sf;
    sf.name = f;
    sf.text = readFile(f, sf.len);
    sf.owned = true;
    srcFiles.push(sf);
    errs.push(errorCount());
    lexFile(srcFiles.n - 1, toks.add());
    errs.back() = errorCount() - errs.back();
  }
  int rc = 0;
  for (u32 i = 0; i < files.n; i++) {
    // each file alone: its result does not depend on the others given
    clearGenerics();
    markGenerics(toks[i]);
    u32 e = errorCount();
    {
      Module m;
      parseTokens(toks[i], m);
    }
    if (errs[i] || errorCount() != e) {
      rc = 1;
      continue;
    }
    SrcFile& sf = srcFiles[srcFiles.n - files.n + i];
    Fmt F(toks[i], sf.text, sf.len);
    F.scan();
    F.file();
    std::string o = F.output();
    if (check) {
      if (o != std::string_view(sf.text, sf.len)) {
        printf("%s\n", files[i]);
        rc = 1;
      }
    } else if (write) {
      if (o == std::string_view(sf.text, sf.len))
        continue;
      std::string tmp = std::string(files[i]) + ".tmp." + std::to_string(getpid());
      FILE* f = fopen(tmp.c_str(), "wb");
      bool ok = f && fwrite(o.data(), 1, o.size(), f) == o.size();
      if (f && fclose(f))
        ok = false;
      if (!ok || rename(tmp.c_str(), files[i])) {
        unlink(tmp.c_str());
        fprintf(stderr, "rivr: cannot write '%s'\n", files[i]);
        rc = 1;
      }
    } else
      fwrite(o.data(), 1, o.size(), stdout);
  }
  return rc;
}
