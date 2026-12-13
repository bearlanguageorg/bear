// rivr - DWARF line table, types, variables and call frame information
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/obj.h"

// the debug sections in order, then the sections they may refer to
// fixes also refer to the code and the data sections, in Global::Sect order
enum DwarfSec : u8 { DS_ABBREV,
                     DS_INFO,
                     DS_LOC,
                     DS_LINE,
                     DS_FRAME,
                     DS_RANGES,
                     DS_COUNT,
                     DS_TEXT = DS_COUNT,
                     DS_RODATA,
                     DS_DATA,
                     DS_BSS,
                     DS_RELRO };

// an address or section offset at off: the target section plus addend,
// a relocation in an object file
struct DwarfFix {
  u32 off;
  u8 size, target;
  i64 addend;
};

struct DebugSection {
  static constexpr bool relocatable = true;
  const char* name = "";
  Vec<u8> data;
  Vec<DwarfFix> fixes;
};

// sections for code at textVA and read-only data at roVA, DS_COUNT entries
struct Layout;
void buildDwarf(Obj& o, ObjTarget& T, const Layout& L, Vec<DebugSection>& out);
// the frame table a program's unwinder reads (eh_frame()): .eh_frame's
// layout, terminated by a zero word, then a word for the address of an ELF
// image with the symbols (the JIT's, 0: /proc/self/exe); starts: (offset,
// function) of the words that take the functions' addresses
void buildEhFrame(Obj& o, ObjTarget& T, Vec<u8>& out, Vec<std::pair<u32, u32>>& starts);
