// rivr - target interface and codegen pass declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "mir.h"
#include "obj.h"

struct ExtEntry {
  const char* name;
  u32 ext;
  u64 features;
};

struct FrameSpec;
struct FrameResult;
struct StdFrameOps;

// Compact 16-bit scheduler classification entry:
// bits 0..4: OpClass, bit 5: load, bit 6: store, bits 7..9: size code (0=0, 1..7=2^(c-1)),
// bits 10..12: use RES0+0..2 mask, bits 13..15: def RES0+0..2 mask.
constexpr u16 scOp(u8 cls, u8 um = 0, u8 dm = 0) { return (u16)(cls | ((u16)um << 10) | ((u16)dm << 13)); }
constexpr u16 scLd(u8 cls, u8 szCode, u8 um = 0, u8 dm = 0) {
  return (u16)(cls | (1u << 5) | ((u16)szCode << 7) | ((u16)um << 10) | ((u16)dm << 13));
}
constexpr u16 scSt(u8 cls, u8 szCode, u8 um = 0, u8 dm = 0) {
  return (u16)(cls | (1u << 6) | ((u16)szCode << 7) | ((u16)um << 10) | ((u16)dm << 13));
}
struct SchedPair {
  u16 op, val;
};
template <u32 N>
struct SchedTable {
  u16 e[N] = {};
  constexpr SchedTable(std::initializer_list<SchedPair> init) {
    for (SchedPair p : init)
      e[p.op] = p.val;
  }
};

struct Target : TargetCost, ObjTarget {
  bool slowSextLoad = false;    // CpuModel::slowSextLoad
  bool slowRecord = false;      // CpuModel::slowRecord
  bool slowBitOps = false;      // CpuModel::slowBitOps
  bool incDec = false;          // CpuModel::incDec
  bool leaAgu = false;          // CpuModel::leaAgu
  u16 latFAdd = 0, latFMA = 0;  // default latencies without --cpu (for contraction)
  u8 spreadRegs = 0;            // by RegClass bit: the allocator picks the least recently used register (code scheduled after allocation: in order, dispatch groups)
  // the CPU model whose costs schedule code without --cpu (codegen/cpu.cc;
  // its extensions not implied), null: none
  const char* schedModel = nullptr;
  // extensions of the baseline, comma separated (--cpu -EXT removes one)
  const char* baseExts = "";
  // --- ISA features, ABI and tuning ---
  u8 abiExt = ABI_EXT_TYPE;
  u8 mulDigits = 0;                         // IRModule::mulDigits
  u8 mulImm = 0;                            // IRModule::mulImm
  u64 shAdd = 0;                            // IRModule::shAdd
  u64 shSub = 0;                            // IRModule::shSub
  u8 shAddCls = OC_ALU;                     // the OpClass of shAdd's instructions
  bool balance = false;                     // IRModule::balance
  u32 prefetchAhead = 0, prefetchLine = 0;  // IRModule's
  u8 cloop = 0;                             // IRModule::cloop
  u8 froundModes = 0x1f;                    // IRModule::froundModes
  bool halfFromDouble = true;               // IRModule::halfFromDouble
  bool excessFloat = false;                 // floats wider than their types (x87 without -mieee): IRModule::excess
  AddrModes addr;                           // IRModule's
  u8 cc = CC_SYSV_X64;                      // CallConv
  u64 features = 0;                         // Feature bits
  VecUnit vec;                              // vector unit for the loop vectorizer (FT_VEC)
  u32 ext = 0;                              // enabled optional ISA extensions, target specific bits
  bool fpu = true;                          // floating point (without: float operations are an error)
  bool softFloat = false;                   // lower f32/f64 to integer soft-float helpers before legalize
  // freestanding targets: system calls are calls of this runtime function
  const char* syscallFn = nullptr;
  // pe: the runtime function the start code calls for main's arguments, the
  // address of argc with argv's words after it
  const char* argsFn = nullptr;
  // --- register file and codegen hooks ---
  const u64* impOpBits = nullptr;  // opcodes 0..511 with implicit operands (non-set: explicit m.r[] only)
  RegInfo ri;
  const IRModule* poolMod = nullptr;
  Vec<Pair<u64, u32>> pool;
  u32 poolEntry(IRModule& M, u64 bits, u32 size);
  Target();
  virtual ~Target();
  // enables an optional ISA extension by name ("all" for every one), with
  // the features it brings; false if the target has no such extension
  virtual bool enableExt(std::string_view name) { return false; }
  bool enableExtTable(std::string_view name, const ExtEntry* tbl, u32 n, bool allowAll = true);
  void initRegs(u8 cls, const u8* order, u32 nOrder, u32 base, u32 s0, u32 s1, u8 sFree = 0);
  void addRange(u8 cls, u32 lo, u32 hi, bool rev = false, bool alloc = true, i8 saved = 0);
  void addRegs(u8 cls, const u8* regs, u32 n, u32 base = 0, bool alloc = true, i8 saved = 0);
  void setRange(RegSet& s, u32 lo, u32 hi);
  void setScratch(u8 cls, u32 s0, u32 s1, u8 sFree = 0);
  void layoutFrame(MFunc& f, const FrameSpec& spec, FrameResult& res);
  void emitStandardFrame(MFunc& f, const FrameResult& res, const StdFrameOps& ops);
  void computeFrameNeed(MFunc& f, u32 sp, const Vec<Pair<u32, i64>>& saved, Vec<u8>& need);
  void computeFrameNeedRegs(MFunc& f, u32 sp, const Vec<u32>& saved, const Vec<u32>* saved2, Vec<u8>& need);
  void markCalleeSavedDefs(MFunc& f, u32 watchReg = ~0u, bool* watchSeen = nullptr);
  // a target option -mNAME (as GCC's -m options); false if the target has none such
  virtual bool machineOption(std::string_view name) { return false; }
  // rivr source of the target's own runtime helpers for operations it
  // lacks (FDiv, FSqrt, word division), in place of the generic ones
  virtual const char* helpers() { return nullptr; }
  virtual void isel(IRModule& m, IRFunc& f, MFunc& mf) = 0;
  virtual void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) = 0;
  static bool stdOperands(const MInst& m, const CallOps& c, Vec<u32>& uses, Vec<u32>& defs, bool& clobber, bool pushExplicit = true);
  // the scheduler's view of m (SchedInfo, cleared); the default: a barrier
  virtual void schedInfo(const MInst& m, SchedInfo& s) {}
  static bool applySched(const MInst& m, SchedInfo& s, const u16* tbl, u32 n, bool checkData = false);
  // the implicit resource (RES0 + k in schedInfo) of the condition flags a
  // compare sets for several users (ISel::flagsHold), 0: none or not shared
  virtual u32 flagsRes() { return 0; }
  // the instructions needed between a and b that the hardware does not
  // interlock (MIPS), a or b null for any instruction
  virtual u32 hazard(const MInst* a, const MInst* b) { return 0; }
  // m adds the constant k to register r in place (r = r + k)
  virtual bool addImm(const MInst& m, u32& r, i64& k) { return false; }
  // memory access m (its displacement m.imm) also encodes displacement d
  virtual bool dispFits(const MInst& m, i64 d) { return false; }
  // m overwrites the return address register outside calls (the frame saves it)
  virtual bool writesRA(const MInst& m) { return false; }
  // m writes its defs as it reads its uses (an i860 pipelined operation
  // reads a source naming its destination as the value it writes): no def
  // shares a register with a use
  virtual bool earlyDef(const MInst& m) { return false; }
  // m branches and writes a register (i860's bla): a spill store after it
  // would run on the fall-through alone, so its defs keep their registers
  virtual bool branchDef(const MInst& m) { return false; }
  // reg holding a value of class cls (x86's xmm and AArch64's v registers
  // hold scalar floats and vectors)
  virtual MInst spillLoad(u32 reg, u32 slot, u8 cls) = 0;
  virtual MInst spillStore(u32 reg, u32 slot, u8 cls) = 0;
  // a register copy d = s cheaper than a reload, for a slot s still holds
  virtual bool reloadCopy(u32 d, u32 s, MInst& m) { return false; }
  // true when copy m transfers the whole register (safe to propagate its spill slot)
  virtual bool fullCopy(const MInst& m) { return false; }
  // m reads its use r[j] from spill slot s instead (a memory operand form,
  // MF_FRAME); a def tied to r[j] then goes to the slot too (read-modify-write)
  virtual bool foldSpill(const MFunc& f, MInst& m, u32 j, u32 slot) { return false; }
  virtual u32 spillSize(u8 cls) { return 8; }
  // below the size where the stack is aligned less (x86's 32 and 64-byte
  // vectors through unaligned moves)
  virtual u32 spillAlign(u8 cls) { return spillSize(cls); }
  // vector registers of a fixed size spill, scalable ones (SVE, RISC-V V) not yet
  virtual bool vecSpills() { return false; }
  virtual bool isCopy(const MInst& m, u32& d, u32& s) = 0;
  // m loads a constant into r[0] alone, so it may run again at each use
  virtual bool remat(const MInst& m) { return false; }
  // m builds a constant or an address from its operands alone (no memory
  // but read-only data, no other state), so it may run wherever they hold
  // the same values: loop-invariant code motion (codegen/licm.cc)
  virtual bool invariant(const MInst& m) { return remat(m); }
  // the instructions m emits (a pseudo address load may take several)
  virtual u32 rematCost(const MInst& m) { return 1; }
  // d = base + (index << shift), for indexed accesses with more spilled
  // operands than scratch registers; only targets with indexed modes
  virtual MInst addIndex(u32 d, u32 base, u32 index, u32 shift) { fatal("internal: no indexed addressing"); }
  // rewrites of the allocated code before scheduling
  virtual void afterAlloc(MFunc& f) {}
  virtual void finalize(MFunc& f) = 0;
  virtual void emit(MFunc& f, Obj& o) = 0;
  // _start: main called (args: with argc and argv from the initial process
  // stack or registers, in its first two argument registers), exit with its result
  virtual void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) = 0;
  // after all functions: code their calls need (i386's PC thunks), as
  // functions beyond the module's
  virtual void finishText(Obj& o) {}
  virtual const char* opName(u16 op) = 0;
  // r's name, written into buf of REG_NAME_SIZE bytes where it is not constant
  virtual const char* regName(u32 r, char* buf) = 0;
  // physical register matching name n (with or without leading %/$), ~0u if none
  u32 regByName(std::string_view n) const;
  virtual u8 symKind(u16 op) = 0;
};

void asmOperands(const MFunc& f, const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) __attribute__((cold, noinline));

inline RIVR_NOINLINE void instOperands(Target& T, const MFunc& f, const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  u16 op = m.op;
  u32 nd = m.nd, nu = m.nu;
  if (T.impOpBits && op < 512 && !(T.impOpBits[op >> 6] & (1ull << (op & 63)))) {
    clobber = false;
    u32 dn = defs.n, un = uses.n;
    if (__builtin_expect(dn + nd > defs.cap, 0))
      defs.grow(dn + nd);
    if (__builtin_expect(un + nu > uses.cap, 0))
      uses.grow(un + nu);
    u32 *dp = defs.p, *up = uses.p;
    for (u32 j = 0; j < nd; j++)
      dp[dn++] = m.r[j];
    for (u32 j = nd; j < nd + nu; j++)
      up[un++] = m.r[j];
    defs.n = dn;
    uses.n = un;
    return;
  }
  if (__builtin_expect(op == OP_ASM, 0)) {
    asmOperands(f, m, uses, defs, clobber);
    return;
  }
  T.operands(m, uses, defs, clobber);
}

Target* targetRV64();
Target* targetRV64Krnl();
Target* targetARM64();
Target* targetARM64MacOS();
Target* targetARM64Krnl();
Target* targetX86_64();
Target* targetX86_64MacOS();
Target* targetX86_64Krnl();
Target* targetX86_64Windows();
Target* targetI386Windows();
Target* targetI386();
Target* targetI386Krnl();
Target* targetPPC64();
Target* targetPPC64BE();
Target* targetPPC64Krnl();
Target* targetPPC32();
Target* targetPPC32Krnl();
Target* targetIA64();
Target* targetARM32();
Target* targetAlpha();
Target* targetMIPS(bool bigEndian, bool n64);
Target* targetMIPS64Krnl();
Target* targetSPARC();
Target* targetSPARC64();
Target* targetSPARC64Krnl();
Target* targetM68K();
Target* targetHPPA();
Target* targetSH4();
Target* targetI860();
Target* targetHPPA64();
Target* targetAVR();
Target* targetBFIN();
Target* targetByName(std::string_view name);
void regalloc(MFunc& f, Target& T);
// moves invariant constants and addresses out of loops (codegen/licm.cc)
void hoistInvariants(MFunc& f, Target& T);
// loop nesting depth of each block (codegen/regalloc.cc)
void loopDepth(const MFunc& f, Vec<u32>& depth);
struct CpuModel;
// list scheduling of each block for in-order CPU model C (codegen/sched.cc),
// false if C is none such; the model's cycle estimates before and after add to est
bool schedule(MFunc& f, Target& T, const CpuModel& C, u64* est = nullptr);
// temporary slots whose accesses do not overlap in their block shared, after
// scheduling (codegen/sched.cc)
void shareTempSlots(MFunc& f);
// variable locations for debug info, after finalize
void markSpillWrites(MFunc& f, Target& T);
void debugLocations(MFunc& f, Target& T);
// loop rotation of the final block order (codegen/emit.cc)
void placeBlocks(MFunc& f, Target& T);
// tail duplication after it, where it saves jumps (codegen/emit.cc)
void duplicateTails(MFunc& f, Target& T);
