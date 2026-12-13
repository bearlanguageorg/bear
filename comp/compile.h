// rivr - shared compilation pipeline of the static and the JIT mode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "comp/ir.h"

struct CpuModel;
struct Obj;
struct Target;

struct CompileOptions {
  // -O1 without the transformations that copy code, -O2 with them, -O3
  // larger budgets and prefetching
  u32 optLevel = 0;
  u8 optSize = 0;        // 1: -Os (small code), 2: -Oz (smallest code)
  bool contract = true;  // -ffp-contract=fast (off: false)
  i8 assoc = -1;         // -f[no-]associative-math; -1: from -O3 on, or -ffast-math
  bool fast = false;     // -ffast-math
  i8 strictAlias = -1;   // -f[no-]strict-aliasing; -1: from -O2 on
  bool debug = false;
  bool startStub = true;  // _start for executables, the JIT calls main itself
  bool object = false;    // relocatable object: all functions, main optional
  bool shared = false;    // shared object: as an object, exported data reached through words of its address
  bool dumpIr = false, dumpMir = false, dumpAsm = false;
  bool verifyIr = false;          // --verify-ir: check SSA IR invariants between passes
  u64 noFeatures = 0;             // target features to replace by generic code
  bool freeAtExit = false;        // destroy what compile() allocates (leak checkers)
  Vec<const char*> importDirs;    // -I: where imports are looked for after the importer's directory
  const CpuModel* cpu = nullptr;  // --cpu: the list scheduler's model
  bool schedStats = false;        // print the model's cycle estimates of each function
  i32 unroll = -1;                // --unroll: runtime unrolling factor, -1: 4
  u32 vecRegs = 0;                // --vec-regs: the vectorizer's register budget, 0: the unit's
};

// source files to machine code and read-only data in o, which refers to M
void compile(const Vec<const char*>& inputs, Target& T, const CompileOptions& opt, IRModule& M, Obj& o);
// the file's bytes, 0-terminated (exits when it cannot be read)
char* readFile(const char* path, u32& len);
