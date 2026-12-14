// rivr - diagnostics: errors, warnings and notes with source locations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "diag.h"
#include <unistd.h>

namespace {

struct WarnInfo {
  const char* name;
  bool on;
};
const WarnInfo warnInfo[W_COUNT] = {
    {"unused-variable", true},
    {"unused-parameter", false},
    {"unused-function", false},
    {"unused-value", true},
    {"unreachable-code", true},
    {"tautological-compare", true},
    {"shift-count-overflow", true},
    {"division-by-zero", true},
    {"shadow", false},
    {"dangling", true},
};

struct State {
  bool init = false;
  bool on[W_COUNT];
  bool none = false, werror = false, color = false;
  u32 errors = 0, warnings = 0, limit = 20;

  void setup() {
    if (init)
      return;
    init = true;
    for (u32 i = 0; i < W_COUNT; i++)
      on[i] = warnInfo[i].on;
    const char* term = getenv("TERM");
    color = isatty(2) && !getenv("NO_COLOR") && !(term && std::string_view(term) == "dumb");
  }
} st;

const char* esc(const char* c) { return st.color ? c : ""; }

void report(const char* kind, const char* color, const Loc& l, const char* flag, const char* fmt, va_list ap) {
  st.setup();
  bool src = l.line > 0 && l.file < srcFiles.n;
  if (src)
    fprintf(stderr, "%s%s:%u:%u: ", esc("\033[1m"), srcFiles[l.file].name, l.line, l.col);
  else
    fprintf(stderr, "%srivr: ", esc("\033[1m"));
  fprintf(stderr, "%s%s:%s%s ", esc(color), kind, esc("\033[0m"), esc("\033[1m"));
  vfprintf(stderr, fmt, ap);
  if (flag)
    fprintf(stderr, " [%s]", flag);
  fprintf(stderr, "%s\n", esc("\033[0m"));
  if (!src)
    return;
  SrcFile& f = srcFiles[l.file];
  const char *p = f.text, *end = f.text + f.len;
  for (u32 line = 1; line < l.line && p < end; p++)
    if (*p == '\n')
      line++;
  const char* e = p;
  while (e < end && *e != '\n')
    e++;
  fprintf(stderr, "  %.*s\n  ", (int)(e - p), p);
  // keep tabs so the caret lines up with the source line
  for (u32 c = 1; c < l.col && p + c - 1 < e; c++)
    fputc(p[c - 1] == '\t' ? '\t' : ' ', stderr);
  fprintf(stderr, "%s^%s\n", esc("\033[1;32m"), esc("\033[0m"));
}

void countError() {
  if (++st.errors >= st.limit && st.limit) {
    fprintf(stderr, "rivr: too many errors emitted, stopping now\n");
    exitOnErrors();
  }
}

}  // namespace

void verrorAt(const Loc& l, const char* fmt, va_list ap) {
  report("error", "\033[1;31m", l, nullptr, fmt, ap);
  countError();
}

void errorAt(const Loc& l, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  verrorAt(l, fmt, ap);
  va_end(ap);
}

bool warnEnabled(Warn w) {
  st.setup();
  return !st.none && st.on[w];
}

void warnAt(Warn w, const Loc& l, const char* fmt, ...) {
  if (!warnEnabled(w))
    return;
  StrBuf flag;
  flag.put(st.werror ? "-Werror,-W" : "-W").put(warnInfo[w].name);
  va_list ap;
  va_start(ap, fmt);
  if (st.werror) {
    report("error", "\033[1;31m", l, flag.c_str(), fmt, ap);
    countError();
  } else {
    report("warning", "\033[1;35m", l, flag.c_str(), fmt, ap);
    st.warnings++;
  }
  va_end(ap);
}

void noteAt(const Loc& l, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  report("note", "\033[1;36m", l, nullptr, fmt, ap);
  va_end(ap);
}

bool diagOption(std::string_view opt) {
  st.setup();
  if (opt == "-w") {
    st.none = true;
    return true;
  }
  if (opt == "-Werror") {
    st.werror = true;
    return true;
  }
  if (opt == "-Wno-error") {
    st.werror = false;
    return true;
  }
  if (opt == "-Wall") {
    for (u32 i = 0; i < W_COUNT; i++)
      st.on[i] = true;
    return true;
  }
  if (opt.size() < 3 || opt[0] != '-' || opt[1] != 'W')
    return false;
  bool on = true;
  std::string_view name = svSub(opt, 2);
  if (name.size() > 3 && svSub(name, 0, 3) == "no-") {
    on = false;
    name = svSub(name, 3);
  }
  for (u32 i = 0; i < W_COUNT; i++)
    if (name == warnInfo[i].name) {
      st.on[i] = on;
      return true;
    }
  return false;
}

void setErrorLimit(u32 n) { st.limit = n; }
u32 errorCount() { return st.errors; }

void exitOnErrors() {
  if (!st.errors)
    return;
  fprintf(stderr, "%u error%s generated.\n", st.errors, st.errors == 1 ? "" : "s");
  exit(1);
}
