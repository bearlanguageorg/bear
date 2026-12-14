// rivr - lexer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "diag.h"

enum Tok : u16 {
  T_EOF,
  T_IDENT,
  T_INT,
  T_FLOAT,
  T_STR,
  T_FN,
  T_CONST,
  T_AUTO,
  T_IF,
  T_ELSE,
  T_WHILE,
  T_RETURN,
  T_BREAK,
  T_CONTINUE,
  T_TRUE,
  T_FALSE,
  T_AS,
  T_LPAREN,
  T_RPAREN,
  T_LBRACE,
  T_RBRACE,
  T_LBRACK,
  T_RBRACK,
  T_COMMA,
  T_SEMI,
  T_COLON,
  T_PLUS,
  T_MINUS,
  T_STAR,
  T_SLASH,
  T_PERCENT,
  T_AMP,
  T_PIPE,
  T_CARET,
  T_TILDE,
  T_BANG,
  T_SHL,
  T_SHR,
  T_EQ,
  T_NE,
  T_LT,
  T_LE,
  T_GT,
  T_GE,
  T_ANDAND,
  T_OROR,
  T_ASSIGN,
  T_PLUSEQ,
  T_MINUSEQ,
  T_STAREQ,
  T_SLASHEQ,
  T_PERCENTEQ,
  T_AMPEQ,
  T_PIPEEQ,
  T_CARETEQ,
  T_SHLEQ,
  T_SHREQ,
  T_ROTL,
  T_ROTR,
  T_ROTLEQ,
  T_ROTREQ,
  T_STRUCT,
  T_DOT,
  T_ENUM,
  T_INLINE,
  T_VOLATILE,
  T_SIZEOF,
  T_ALIGNOF,
  T_COUNTOF,
  T_SWITCH,
  T_CASE,
  T_DEFAULT,
  T_UNION,
  T_NULL,
  T_FOR,
  T_PUB,
  T_DEFER,
  T_STATIC,
  T_PRIVATE,
  T_VIRTUAL,
  T_IMPORT,
  T_THROW,
  T_MOVE,
  T_ASM,
  T_ELLIPSIS,
  T_DOTDOT,
  T_COUNT
};

struct Token {
  u64 ival = 0;
  Loc loc;
  Sym sym = 0;
  u32 len = 0;  // source length, for locations after the token
  Tok k = T_EOF;
  bool bad = false;  // a lexer error was reported in or right before it
  u8 fmt = 0;        // FM_* roles the parser found, for the formatter
};
static_assert(sizeof(Token) == 32, "Token size");

// FM_PREFIX: a unary or pointer type operator; FM_ANGLE: '<' or a closing
// '>' ('>>', '>>>') of type parameters or arguments; FM_LIT: '{' or '[' of
// a literal; FM_EXPR: '{' of a block or 'else' in an expression; FM_BODY:
// the first token of a function's body
enum : u8 { FM_PREFIX = 1,
            FM_ANGLE = 2,
            FM_LIT = 4,
            FM_EXPR = 8,
            FM_BODY = 16 };

const char* tokName(Tok t);
int prec(Tok k);
inline bool continuesExpr(Tok k) { return k == T_AS || (prec(k) && k != T_MINUS && k != T_STAR && k != T_AMP); }
void lexFile(u32 file, Vec<Token>& out);
