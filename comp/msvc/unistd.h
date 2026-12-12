// rivr - the POSIX calls of <unistd.h> the sources use, on Windows
// (isatty, getpid, unlink, getcwd and access are the C runtime's)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <io.h>
#include <process.h>
#include <direct.h>
#include <cstdlib>

#define R_OK 4
#define _SC_PAGESIZE 0
constexpr long WIN_PAGE = 4096;  // of x86-64 and ARM64 Windows
inline long sysconf(int) { return WIN_PAGE; }

extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void*, char*, unsigned long);

// paths with '/' as the sources split them
inline void slashes(char* s) {
  for (; s && *s; s++)
    if (*s == '\\')
      *s = '/';
}
// only of /proc/self/exe: the path of this program, n when it does not fit
inline ssize_t readlink(const char*, char* buf, size_t n) {
  unsigned long k = GetModuleFileNameA(nullptr, buf, (unsigned long)n);
  if (!k)
    return -1;
  if (k < n)
    slashes(buf);
  return (ssize_t)k;
}
inline char* realpath(const char* path, char*) {
  char* r = _fullpath(nullptr, path, 0);
  if (r && _access(r, 0)) {
    free(r);
    return nullptr;
  }
  slashes(r);
  return r;
}
