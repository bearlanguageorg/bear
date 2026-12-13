// rivr - prologue and epilogue insertion with call frame information
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/cfg.h"

// CFI annotations of frame instructions, see CfiFlag
inline MInst cfiDef(MInst m, i64 cfaOffset) {
  m.cfi |= CFI_DEF;
  m.coff = (i32)cfaOffset;
  return m;
}
inline MInst cfiSave(MInst m, u32 dwarfReg, i64 cfaOffset) {
  m.cfi |= CFI_SAVE;
  m.creg = (u16)dwarfReg;
  m.coff = (i32)cfaOffset;
  return m;
}
inline MInst cfiReg(MInst m, u32 dwarfReg, u32 reg) {
  m.cfi |= CFI_REG;
  m.creg = (u16)dwarfReg;
  m.coff = (i32)reg;
  return m;
}
inline MInst cfiRestore(MInst m, u32 dwarfReg) {
  m.cfi |= CFI_RESTORE;
  m.creg = (u16)dwarfReg;
  return m;
}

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
