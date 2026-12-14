// rivr - diagnostics: errors, warnings and notes with source locations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "util.h"
#include <cstdarg>

enum Warn : u8 {
  W_UNUSED_VARIABLE,
  W_UNUSED_PARAMETER,
  W_UNUSED_FUNCTION,
  W_UNUSED_VALUE,
  W_UNREACHABLE_CODE,
  W_TAUTOLOGICAL_COMPARE,
  W_SHIFT_COUNT,
  W_DIVISION_BY_ZERO,
  W_SHADOW,
  W_DANGLING,
  W_COUNT
};

const Loc noLoc = {0, 0, (u16)~0u, 0};

void verrorAt(const Loc& l, const char* fmt, va_list ap);
void errorAt(const Loc& l, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void warnAt(Warn w, const Loc& l, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void noteAt(const Loc& l, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
bool warnEnabled(Warn w);

// handles -w, -Werror, -Wall, -W<name>, -Wno-<name>; false if not recognized
bool diagOption(std::string_view opt);
void setErrorLimit(u32 n);
u32 errorCount();
// prints the error summary and exits when errors were reported
void exitOnErrors();
