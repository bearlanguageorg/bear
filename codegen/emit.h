// rivr - target independent machine code emission driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/mir.h"

struct Target;

// ways a transfer's delay slot may be filled (codegen/delay.cc): from
// before it, by a copy of its target's first instruction (a conditional
// branch needs its annulling form), from the fall-through (conditional);
// FILL_TAKEN: the target's copy only where the branch is predicted taken
// (loop heuristics, else backward), its annulling form costing where it is
// not; FILL_ALWAYS: a conditional branch whose slot always runs, the
// target's copy harmless on the fall-through
enum FillWay : u8 { FILL_BEFORE = 1,
                    FILL_TARGET = 2,
                    FILL_FALL = 4,
                    FILL_TAKEN = 8,
                    FILL_ALWAYS = 16 };

// an instruction as the delay slot filler sees it
struct DsInfo {
  Vec<u32> uses, defs;   // registers and implicit resources (condition codes)
  bool barrier = false;  // transfers, calls, system calls: nothing moves across it
  bool load = false, store = false;
  bool slot = false;  // may sit in a slot (no transfer, not PC-relative); one word is checked by encoding
  bool spec = false;  // may run on a path that did not run it: no store, cannot trap
};

// Branch relaxation by encoding: every instruction is sized by encoding it
// into a scratch buffer, branches start short and only ever grow.
struct Emitter {
  MFunc& f;
  Obj& o;
  Vec<MInst*> list;
  Vec<u32> off, size, boff, pad;
  Vec<u8> state;
  Vec<u8>* buf = nullptr;
  Vec<Reloc>* rel = nullptr;
  u32 base = 0;
  bool be;

  Emitter(MFunc& fn, Obj& ob, bool bigEndian = false);
  virtual ~Emitter();

  virtual bool isJump(const MInst& m) = 0;
  virtual bool isCondBr(const MInst& m) = 0;
  virtual void invert(MInst& m) = 0;
  virtual bool invertible(const MInst& m) { return true; }
  virtual u8 relax(const MInst& m, i64 dist) = 0;  // encoding state needed for a branch distance
  virtual void encode(const MInst& m, u8 state, i64 here) = 0;
  virtual u32 funcAlign() { return 4; }
  virtual u32 codeAlign() { return 4; }  // what instructions need
  virtual u8 padByte() { return 0; }
  // loop heads (a natural loop's first block in the layout) start at a
  // multiple of loopAlign() when that takes at most loopPad() bytes of
  // nops(), which run once where the loop is entered by falling into it
  virtual u32 loopAlign() { return 0; }
  // an innermost loop of at most loopLine() bytes that would cross a
  // multiple of it starts at the next one (fetch lines; 0: none)
  virtual u32 loopLine() { return 0; }
  virtual u32 loopPad() { return 0; }
  // a block that must start at a multiple of this (0: none), whatever the padding costs
  virtual u32 blockAlign(u32 b) { return 0; }
  virtual void nops(u32 bytes) { (void)bytes; }
  // a jump table entry (OP_TABLE imm 1) of the absolute address of the
  // function's code at off
  virtual void tableAbs(u32 off) { fatal("internal: no absolute jump tables"); }
  // delay slots: the FillWay set of transfer m (0: none to fill), m as the
  // filler sees it, the registers transfer m reads and writes before its
  // slot runs (condition, link register), and the instructions needed
  // between a and b that the hardware does not interlock (a or b null: any
  // instruction), at most hazardWindow()
  virtual u8 delaySlot(const MInst& m) { return 0; }
  virtual void dsInfo(const MInst& m, DsInfo& d) {}
  virtual void dsEarly(const MInst& m, Vec<u32>& uses, Vec<u32>& defs) {}
  // base register increment r += d, and adjusting a load/store's displacement by d
  virtual bool dsBaseAdd(const MInst& m, u32& r, i64& d) { return false; }
  virtual bool dsAdjMem(MInst& m, u32 r, i64 d) { return false; }
  virtual u32 hazard(const MInst* a, const MInst* b) { return 0; }
  virtual u32 hazardWindow() { return 0; }
  virtual u32 slotBytes() { return 4; }
  virtual const RegInfo* regInfo() { return nullptr; }
  // after fallthrough(), before delaySlots() (target hazard padding)
  virtual void beforeDelaySlots() {}
  // after delaySlots(), before the layout: code the target inserts
  // (SuperH literal pools)
  virtual void prepare() {}
  // at the start of every sizing pass and the final emission pass
  virtual void startPass() {}

  void b8(u32 v);
  void b16(u32 v);
  void b32(u32 v);
  void b64(u64 v);
  void reloc(u16 kind, u8 skind, u32 sym, i64 addend = 0);
  i64 dest(const MInst& m) { return boff[m.sym] + (m.ds & DS_SKIP ? slotBytes() : 0); }

  void fallthrough();
  void delaySlots();
  void run();
};

void printMFunc(Target& T, IRModule& M, MFunc& f, FILE* out);

inline bool hasSchedRes(const Vec<u32>& v, u32 r) {
  for (u32 x : v)
    if (x == r)
      return true;
  return false;
}

// Post-RA backward intra-block compare-to-zero folding driver (ARM, PPC).
struct CmpFold {
  virtual bool isCmp(const MBlock& mb, u32 k, u32& r0, u32& r1) = 0;
  virtual bool isBarrier(u16 op) = 0;
  // returns 1 if folded (kills k), -1 to stop scanning, 0 to continue
  virtual int tryFold(MBlock& mb, const Vec<u8>& kill, u32 j, u32 k, bool defsFlags) = 0;
};

struct EncPair {
  u16 op;
  u32 base;
  u8 fmt;
};
template <u32 N>
struct EncTable {
  u32 base[N] = {};
  u8 fmt[N] = {};
  constexpr EncTable(std::initializer_list<EncPair> init) {
    for (EncPair p : init) {
      base[p.op] = p.base;
      fmt[p.op] = p.fmt;
    }
  }
};
struct EncPair16 {
  u16 op;
  u16 base;
  u8 fmt;
};
template <u32 N>
struct EncTable16 {
  u16 base[N] = {};
  u8 fmt[N] = {};
  constexpr EncTable16(std::initializer_list<EncPair16> init) {
    for (EncPair16 p : init) {
      base[p.op] = p.base;
      fmt[p.op] = p.fmt;
    }
  }
};
void foldCmpZero(Target& t, MFunc& f, u32 flagsRes, CmpFold& cf);
