// rivr - prologue and epilogue insertion with call frame information
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/cfg.h"

// CFI annotations of frame instructions, see CfiFlag
MInst cfiDef(const MInst& m, i64 cfaOffset);
MInst cfiSave(const MInst& m, u32 dwarfReg, i64 cfaOffset);
MInst cfiReg(const MInst& m, u32 dwarfReg, u32 reg);
MInst cfiRestore(const MInst& m, u32 dwarfReg);
void markCfiDef(MInst& m, i64 cfaOffset);
void markCfiSave(MInst& m, u32 dwarfReg, i64 cfaOffset);
void markCfiReg(MInst& m, u32 dwarfReg, u32 reg);
void markCfiRestore(MInst& m, u32 dwarfReg);

// Shrink-wrapping (Chow, "Minimizing register usage penalty at procedure
// calls", PLDI 1988; LLVM's ShrinkWrap): a part of the frame the blocks
// marked in need use is saved in their nearest common dominator and
// restored before the returns it dominates, when no path leaves its
// region and enters it again (every block it reaches is one it dominates)
// and it lies in no loop, else in the first of its dominators that holds
// this, at worst the entry.
u32 savePoint(const MFunc& f, const Vec<i32>& idom, const Vec<u8>& need, const Vec<u32>* domIn = nullptr,
              const Vec<u32>* domOut = nullptr);

// The blocks that need the frame: accesses to its slots and the stack
// arguments, calls, writes of the return address register, and every use
// of the stack pointer or of a register it saves (regs), implicit operands
// included; debug markers do not count
void frameNeed(MFunc& f, Target& T, const RegSet& regs, Vec<u8>& need, bool stopOnEntry = false);

// Resolve MF_FRAME and MF_INARG immediate offsets and mask instruction flags
void patchFrame(MFunc& f, i64 inargOff, u32 keepFlags);

// The prologue goes into the save point of the blocks in need (after
// P_ENTRY at the function's line in the entry), epi before every return it
// dominates, at the return's line, and before every sibling call's jump
// (tailOp). Each epilogue remembers the body state and the return restores
// it, so code after an early return unwinds like the body; blocks laid out
// across the frame's region switch the CFI state (MFunc::frameAt).
void insertFrame(MFunc& f, const Vec<MInst>& pro, const Vec<MInst>& epi, u16 retOp, u16 tailOp, const Vec<u8>& need);

enum FrameOrder : u8 {
  FO_SLOTS_SAVED_RA,
  FO_SAVED_RA_SLOTS,
  FO_RA_SAVED_SLOTS,
};

struct FrameSpec {
  u32 sp = 0;
  u32 nPhys = NPHYS;
  u32 outAlign = 8;
  i64 baseOff = 0;
  u32 intSize = 8;
  u32 fpSize = 8;
  u32 vecSize = 16;
  u32 raSize = 8;
  u32 frameAlign = 16;
  i64 maxFrame = INT32_MAX - 0x10000;
  u32 keepFlags = MF_HERE | MF_DBG | MF_DATA;
  u8 order = FO_SLOTS_SAVED_RA;
  bool leafZero = false;
  bool patch = true;
};

struct FrameResult {
  i64 F = 0;
  i64 raOff = -1;
  Vec<std::pair<u32, i64>> saved;
  Vec<u8> need;
};

struct StdFrameOps {
  u16 addi = 0;
  u16 stInt = 0, ldInt = 0;
  u16 stFp = 0, ldFp = 0;
  u16 stRa = 0, ldRa = 0;
  u16 retOp = 0, tailOp = 0;
  u32 sp = 0, ra = 0;
  bool useDwarfReg = true;
};
