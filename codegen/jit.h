// rivr - in-process execution of compiled code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/link.h"

// the target name of this host, nullptr when rivr cannot run code here
const char* hostTarget();

// code and read-only data mapped into this process, linked at their
// addresses; with debug info also registered with the GDB JIT interface
struct JitImage {
  u8* base = nullptr;
  u64 size = 0;
  u8* dataBase = nullptr;
  u64 dataSize = 0;
  Layout L;
  Vec<u8> symfile;            // as an ELF file: for gdb, the symbols of the frame table
  void* entry = nullptr;      // gdb's jit_code_entry
  void* funcTable = nullptr;  // Windows: the registered function table

  JitImage() = default;
  JitImage(const JitImage&) = delete;
  JitImage& operator=(const JitImage&) = delete;
  ~JitImage();
  void load(Obj& o, ObjTarget& T, bool debug);
  void* func(const Obj& o, u32 idx) const { return (void*)(uintptr_t)funcAddr(o, L, idx); }
};

// calls rivr main, function idx of o, with args its (isize argc, **u8
// argv), the result widened per its type
i64 jitCallMain(const JitImage& img, const Obj& o, u32 idx, u8 retTy, bool is64, bool args, intptr_t argc, char** argv);
