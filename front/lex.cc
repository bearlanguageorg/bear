// rivr - lexer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "lex.h"

static const char* names[T_COUNT] = {
    "end of file",
    "identifier",
    "integer",
    "float",
    "string",
    "fn",
    "const",
    "auto",
    "if",
    "else",
    "while",
    "return",
    "break",
    "continue",
    "true",
    "false",
    "as",
    "(",
    ")",
    "{",
    "}",
    "[",
    "]",
    ",",
    ";",
    ":",
    "+",
    "-",
    "*",
    "/",
    "%",
    "&",
    "|",
    "^",
    "~",
    "!",
    "<<",
    ">>",
    "==",
    "!=",
    "<",
    "<=",
    ">",
    ">=",
    "&&",
    "||",
    "=",
    "+=",
    "-=",
    "*=",
    "/=",
    "%=",
    "&=",
    "|=",
    "^=",
    "<<=",
    ">>=",
    "<<<",
    ">>>",
    "<<<=",
    ">>>=",
    "struct",
    ".",
    "enum",
    "inline",
    "volatile",
    "sizeof",
    "alignof",
    "countof",
    "switch",
    "case",
    "default",
    "union",
    "null",
    "for",
    "pub",
    "defer",
    "static",
    "private",
    "virtual",
    "import",
    "throw",
    "move",
    "asm",
    "...",
    "..",
};

const char* tokName(Tok t) { return t < T_COUNT ? names[t] : "?"; }

int prec(Tok k) {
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

static bool isIdStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static int digitVal(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

namespace {
struct Lexer {
  u32 fid;
  const char* s;
  u32 n, i = 0, line = 1, lineStart = 0;
  Loc loc(u32 pos) { return Loc{line, pos - lineStart + 1, (u16)fid, 0}; }

  void skip() {
    while (i < n) {
      char c = s[i];
      if (c == '\n') {
        i++;
        line++;
        lineStart = i;
      } else if (c == ' ' || c == '\t' || c == '\r')
        i++;
      else if (c == '/' && i + 1 < n && s[i + 1] == '/') {
        while (i < n && s[i] != '\n')
          i++;
      } else if (c == '/' && i + 1 < n && s[i + 1] == '*') {
        Loc l = loc(i);
        i += 2;
        while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) {
          if (s[i] == '\n') {
            line++;
            lineStart = i + 1;
          }
          i++;
        }
        if (i + 1 >= n) {
          errorAt(l, "unterminated comment");
          if (i < n && s[i] == '\n') {
            line++;
            lineStart = i + 1;
          }
          i = n;
        } else
          i += 2;
      } else
        break;
    }
  }

  RIVR_NOINLINE u8 escape() {
    Loc l = loc(i);
    char c = s[i++];
    if (c != '\\')
      return (u8)c;
    if (i >= n) {
      errorAt(l, "incomplete escape sequence");
      return 0;
    }
    c = s[i++];
    if (c == '\n') {
      line++;
      lineStart = i;
    }
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '0': return 0;
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case 'x': {
      int h = i < n ? digitVal(s[i]) : -1, lo = i + 1 < n ? digitVal(s[i + 1]) : -1;
      if (h < 0 || lo < 0) {
        errorAt(l, "\\x escape needs two hex digits");
        return 0;
      }
      i += 2;
      return (u8)(h * 16 + lo);
    }
    }
    errorAt(l, "unknown escape sequence '\\%c'", c);
    return (u8)c;
  }

  // digits '.' digits [exponent] or digits exponent; the text (without '_')
  // is kept so each float type can be parsed at its own precision
  bool floatLit(Token& t) {
    u32 j = i;
    while (j < n && (isDigit(s[j]) || s[j] == '_'))
      j++;
    bool frac = j + 1 < n && s[j] == '.' && isDigit(s[j + 1]);
    auto expAt = [&](u32 k) {
      return k + 1 < n && (s[k] == 'e' || s[k] == 'E') &&
             (isDigit(s[k + 1]) || (k + 2 < n && (s[k + 1] == '+' || s[k + 1] == '-') && isDigit(s[k + 2])));
    };
    if (!frac && !expAt(j))
      return false;
    u32 start = i;
    StrBuf text;
    auto digits = [&]() { while (i < n && (isDigit(s[i]) || s[i] == '_')) { if (s[i] != '_') text.put(s[i]); i++; } };
    digits();
    if (frac) {
      text.put(s[i++]);
      digits();
    }
    if (expAt(i)) {
      text.put(s[i++]);
      if (s[i] == '+' || s[i] == '-')
        text.put(s[i++]);
      digits();
    }
    if (i < n && (isIdStart(s[i]) || isDigit(s[i]) || s[i] == '.')) {
      errorAt(loc(i), "invalid suffix in floating-point literal");
      while (i < n && (isIdStart(s[i]) || isDigit(s[i]) || s[i] == '.'))
        i++;
      t.bad = true;
    }
    t.k = T_FLOAT;
    t.sym = text.intern();
    t.len = i - start;
    return true;
  }

  static Tok lookupKw(std::string_view w) {
    switch (w.size()) {
    case 2:
      switch (w[0]) {
      case 'a': return w == "as" ? T_AS : T_IDENT;
      case 'f': return w == "fn" ? T_FN : T_IDENT;
      case 'i': return w == "if" ? T_IF : T_IDENT;
      default: return T_IDENT;
      }
    case 3:
      switch (w[0]) {
      case 'a': return w == "asm" ? T_ASM : T_IDENT;
      case 'f': return w == "for" ? T_FOR : T_IDENT;
      case 'p': return w == "pub" ? T_PUB : T_IDENT;
      default: return T_IDENT;
      }
    case 4:
      switch (w[0]) {
      case 'a': return w == "auto" ? T_AUTO : T_IDENT;
      case 'c': return w == "case" ? T_CASE : T_IDENT;
      case 'e': return w == "else" ? T_ELSE : w == "enum" ? T_ENUM
                                                          : T_IDENT;
      case 'm': return w == "move" ? T_MOVE : T_IDENT;
      case 'n': return w == "null" ? T_NULL : T_IDENT;
      case 't': return w == "true" ? T_TRUE : T_IDENT;
      default: return T_IDENT;
      }
    case 5:
      switch (w[0]) {
      case 'b': return w == "break" ? T_BREAK : T_IDENT;
      case 'c': return w == "const" ? T_CONST : T_IDENT;
      case 'd': return w == "defer" ? T_DEFER : T_IDENT;
      case 'f': return w == "false" ? T_FALSE : T_IDENT;
      case 't': return w == "throw" ? T_THROW : T_IDENT;
      case 'u': return w == "union" ? T_UNION : T_IDENT;
      case 'w': return w == "while" ? T_WHILE : T_IDENT;
      default: return T_IDENT;
      }
    case 6:
      switch (w[0]) {
      case 'i': return w == "inline" ? T_INLINE : w == "import" ? T_IMPORT
                                                                : T_IDENT;
      case 'r': return w == "return" ? T_RETURN : T_IDENT;
      case 's':
        if (w == "struct")
          return T_STRUCT;
        if (w == "sizeof")
          return T_SIZEOF;
        if (w == "switch")
          return T_SWITCH;
        if (w == "static")
          return T_STATIC;
        return T_IDENT;
      default: return T_IDENT;
      }
    case 7:
      switch (w[0]) {
      case 'a': return w == "alignof" ? T_ALIGNOF : T_IDENT;
      case 'c': return w == "countof" ? T_COUNTOF : T_IDENT;
      case 'd': return w == "default" ? T_DEFAULT : T_IDENT;
      case 'p': return w == "private" ? T_PRIVATE : T_IDENT;
      case 'v': return w == "virtual" ? T_VIRTUAL : T_IDENT;
      default: return T_IDENT;
      }
    case 8:
      switch (w[0]) {
      case 'c': return w == "continue" ? T_CONTINUE : T_IDENT;
      case 'v': return w == "volatile" ? T_VOLATILE : T_IDENT;
      default: return T_IDENT;
      }
    default: return T_IDENT;
    }
  }

  void run(Vec<Token>& out) {
    out.reserve(n / 4);
    Vec<char> buf;
    bool afterBad = false;
    for (;;) {
      skip();
      Token t;
      u32 tokStart = i;
      t.loc = loc(i);
      u32 errs = errorCount();
      if (i >= n) {
        out.push(t);
        return;
      }
      char c = s[i];
      if (isIdStart(c)) {
        u32 b = i;
        while (i < n && (isIdStart(s[i]) || isDigit(s[i])))
          i++;
        t.k = lookupKw(std::string_view(s + b, i - b));
        if (t.k == T_IDENT)
          t.sym = strtab.intern(s + b, i - b);
      } else if (isDigit(c)) {
        int base = 10;
        if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
          base = 16;
          i += 2;
        } else if (c == '0' && i + 1 < n && s[i + 1] == 'b') {
          base = 2;
          i += 2;
        } else if (c == '0' && i + 1 < n && s[i + 1] == 'o') {
          base = 8;
          i += 2;
        }
        if (base == 10 && floatLit(t)) {
          t.bad = t.bad || afterBad;
          afterBad = false;
          out.push(t);
          continue;
        }
        u64 v = 0;
        bool any = false, ovf = false;
        while (i < n) {
          if (s[i] == '_') {
            i++;
            continue;
          }
          int d = digitVal(s[i]);
          if (d < 0 || d >= base)
            break;
          if (!ovf && v > (UINT64_MAX - (u64)d) / (u64)base) {
            errorAt(t.loc, "integer literal too large");
            ovf = true;
          }
          v = v * base + d;
          any = true;
          i++;
        }
        if (!any)
          errorAt(t.loc, "malformed integer literal");
        if (i < n && (isIdStart(s[i]) || isDigit(s[i]))) {
          errorAt(loc(i), "invalid digit or suffix in literal");
          while (i < n && (isIdStart(s[i]) || isDigit(s[i])))
            i++;
        }
        t.k = T_INT;
        t.ival = v;
      } else if (c == '\'') {
        i++;
        t.k = T_INT;
        if (i >= n || s[i] == '\'' || s[i] == '\n')
          errorAt(t.loc, "empty character literal");
        else
          t.ival = escape();
        if (i < n && s[i] == '\'')
          i++;
        else {
          while (i < n && s[i] != '\'' && s[i] != '\n')
            escape();
          if (i < n && s[i] == '\'') {
            i++;
            errorAt(t.loc, "multi-character literal");
          } else
            errorAt(t.loc, "unterminated character literal");
        }
      } else if (c == '"') {
        i++;
        buf.clear();
        while (i < n && s[i] != '"' && s[i] != '\n')
          buf.push((char)escape());
        if (i < n && s[i] == '"')
          i++;
        else
          errorAt(t.loc, "unterminated string literal");
        t.k = T_STR;
        t.sym = strtab.intern(buf.p ? buf.p : "", buf.n);
      } else {
        char c1 = i + 1 < n ? s[i + 1] : 0;
        switch (c) {
        case '(':
          t.k = T_LPAREN;
          i++;
          break;
        case ')':
          t.k = T_RPAREN;
          i++;
          break;
        case '{':
          t.k = T_LBRACE;
          i++;
          break;
        case '}':
          t.k = T_RBRACE;
          i++;
          break;
        case '[':
          t.k = T_LBRACK;
          i++;
          break;
        case ']':
          t.k = T_RBRACK;
          i++;
          break;
        case ',':
          t.k = T_COMMA;
          i++;
          break;
        case ';':
          t.k = T_SEMI;
          i++;
          break;
        case ':':
          t.k = T_COLON;
          i++;
          break;
        case '~':
          t.k = T_TILDE;
          i++;
          break;
        case '+': t.k = c1 == '=' ? (i += 2, T_PLUSEQ) : (i++, T_PLUS); break;
        case '-': t.k = c1 == '=' ? (i += 2, T_MINUSEQ) : (i++, T_MINUS); break;
        case '*': t.k = c1 == '=' ? (i += 2, T_STAREQ) : (i++, T_STAR); break;
        case '/': t.k = c1 == '=' ? (i += 2, T_SLASHEQ) : (i++, T_SLASH); break;
        case '%': t.k = c1 == '=' ? (i += 2, T_PERCENTEQ) : (i++, T_PERCENT); break;
        case '^': t.k = c1 == '=' ? (i += 2, T_CARETEQ) : (i++, T_CARET); break;
        case '!': t.k = c1 == '=' ? (i += 2, T_NE) : (i++, T_BANG); break;
        case '=': t.k = c1 == '=' ? (i += 2, T_EQ) : (i++, T_ASSIGN); break;
        case '&':
          t.k = c1 == '&' ? (i += 2, T_ANDAND) : c1 == '=' ? (i += 2, T_AMPEQ)
                                                           : (i++, T_AMP);
          break;
        case '|':
          t.k = c1 == '|' ? (i += 2, T_OROR) : c1 == '=' ? (i += 2, T_PIPEEQ)
                                                         : (i++, T_PIPE);
          break;
        case '.':
          if (c1 == '.') {
            if (i + 2 < n && s[i + 2] == '.') {
              t.k = T_ELLIPSIS;
              i += 3;
            } else {
              t.k = T_DOTDOT;
              i += 2;
            }
          } else {
            t.k = T_DOT;
            i++;
          }
          break;
        case '<':
          if (c1 == '<') {
            if (i + 2 < n && s[i + 2] == '<') {
              if (i + 3 < n && s[i + 3] == '=') {
                t.k = T_ROTLEQ;
                i += 4;
              } else {
                t.k = T_ROTL;
                i += 3;
              }
            } else if (i + 2 < n && s[i + 2] == '=') {
              t.k = T_SHLEQ;
              i += 3;
            } else {
              t.k = T_SHL;
              i += 2;
            }
          } else if (c1 == '=') {
            t.k = T_LE;
            i += 2;
          } else {
            t.k = T_LT;
            i++;
          }
          break;
        case '>':
          if (c1 == '>') {
            if (i + 2 < n && s[i + 2] == '>') {
              if (i + 3 < n && s[i + 3] == '=') {
                t.k = T_ROTREQ;
                i += 4;
              } else {
                t.k = T_ROTR;
                i += 3;
              }
            } else if (i + 2 < n && s[i + 2] == '=') {
              t.k = T_SHREQ;
              i += 3;
            } else {
              t.k = T_SHR;
              i += 2;
            }
          } else if (c1 == '=') {
            t.k = T_GE;
            i += 2;
          } else {
            t.k = T_GT;
            i++;
          }
          break;
        default:
          if (c >= 32 && c < 127)
            errorAt(t.loc, "unexpected character '%c'", c);
          else
            errorAt(t.loc, "unexpected byte 0x%02x", (u8)c);
          i++;
          afterBad = true;
          continue;
        }
      }
      t.len = i - tokStart;
      t.bad = afterBad || errorCount() != errs;
      afterBad = false;
      out.push(t);
    }
  }
};
}  // namespace

void lexFile(u32 file, Vec<Token>& out) {
  Lexer L;
  L.fid = file;
  L.s = srcFiles[file].text;
  L.n = srcFiles[file].len;
  L.run(out);
}
