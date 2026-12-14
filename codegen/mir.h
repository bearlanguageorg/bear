// rivr - machine IR, register info and scheduling types
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "obj.h"

// registers < VREG0 are physical, above are virtual
const u32 NPHYS = 256;
const u32 VREG0 = NPHYS;
inline bool isVreg(u32 r) { return r >= VREG0; }

struct RegSet {
  static constexpr bool zeroInit = true;
  u64 w[NPHYS / 64] = {};
  void set(u32 r) {
    if (r < NPHYS)
      w[r >> 6] |= 1ull << (r & 63);
  }
  void clr(u32 r) {
    if (r < NPHYS)
      w[r >> 6] &= ~(1ull << (r & 63));
  }
  bool has(u32 r) const { return r < NPHYS && (w[r >> 6] >> (r & 63) & 1); }
};

// register files; a new class (f128 pairs) only needs RegInfo entries;
// RC_ADDR: address registers beside the data registers in RC_INT (m68k);
// RC_X87: the x87 stack registers beside the SSE ones in RC_FP (i386)
enum RegClass : u8 { RC_INT,
                     RC_FP,
                     RC_VEC,
                     RC_ADDR,
                     RC_X87,
                     RC_COUNT };

enum MFlag : u16 {
  MF_FRAME = 1u << 0,  // imm is relative to stack slot 'sym'
  MF_INARG = 1u << 1,  // imm is relative to the incoming stack argument area
  MF_DBG = 1u << 2,    // OP_DBG variable location marker, not an instruction
  MF_DATA = 1u << 3,   // the memory operand is global 'sym' plus imm, without a base register
  MF_VOL = 1u << 4,    // a volatile access: kept even when its result is unused
  MF_TGT = 1u << 5,    // target specific (i386: an MMX instruction, which clobbers the x87 registers)
  MF_PCREL = 1u << 6,  // global 'sym' plus imm, from the PC base in the base register (i386 position-independent code)
  MF_HERE = 1u << 7,   // the address of this instruction (Op::Pc): its relocations add its offset in the function
  MF_SIDE = 1u << 8,   // side effect (update store, counted loop branch): kept even when its defs are unused
};

// Op::Pc before selection: an Op::Func of this function index (codegen
// gives it the function's own index and MF_HERE), a code address
const u32 FUNC_HERE = ~0u;

// a transfer's filled delay slot (codegen/delay.cc): the next instruction
// runs in it; DS_ANNUL only when taken (a conditional branch's annulling
// form); DS_SKIP the transfer goes past its target's first instruction
enum DsFill : u8 { DS_SLOT = 1,
                   DS_ANNUL = 2,
                   DS_SKIP = 4 };

// Variable location marker, sym = variable, aux = kind0 | kind1 << 4 |
// pieces << 8 (2 pieces for a 64-bit value in words), pieces 0 = unavailable.
// DK_REG pieces are in r[k], constants in imm (piece 1: coff), slot and
// global addresses in imm. Register allocation turns vregs into DK_REG or
// DK_SPILL (slot index in r[k]).
const u16 OP_DBG = 0xffff;
// a jump table entry, 4 bytes in the code: the offset of block sym from
// block aux (the table's own block, placed after the function's code)
const u16 OP_TABLE = 0xfffe;
// raw inline assembly bytes: sym is the IRModule::asms index
const u16 OP_ASM = 0xfffd;

// r[0..nd) are defs, r[nd..nd+nu) uses; implicit operands come from Target::operands
// a target's read-modify-write form of an IR operation (ISel::memUpdate):
// its [m] op= register and [m] op= immediate instructions and their
// encodings (the target's fields); commut false: memory is the left operand
struct RmwForm {
  Op op;
  bool commut;
  u16 mr, mi;
  u32 enc, encImm;
};
// the row of machine op o in table t of n rows
inline const RmwForm& rmwRow(const RmwForm* t, u32 n, u16 o) {
  for (u32 k = 0; k < n; k++)
    if (t[k].mr == o || t[k].mi == o)
      return t[k];
  fatal("internal: no read-modify-write form");
}

// a target's vector instruction mop for IR operation op on the lane types
// of lanes (bit k: IT_V8 + k), by its operands (ISel::vecForm): d = a op b,
// d = op a, d = a op a, d = a op #imm, d = zero op a (ISel::vecZero),
// d = a op #count with a shift's count, a rotate's to the left or right, or
// d = b op a (a compare a < b as b > a);
// imm: the instruction's immediate field (lane sizes), the count or'ed in
enum VecShape : u8 { VS_BIN,
                     VS_UN,
                     VS_SELF,
                     VS_IMM,
                     VS_NEG,
                     VS_SHIFT,
                     VS_ROTL,
                     VS_ROTR,
                     VS_REV };
enum VecLanes : u8 { VL_8 = 1,
                     VL_16 = 2,
                     VL_32 = 4,
                     VL_64 = 8,
                     VL_F32 = 16,
                     VL_F64 = 32,
                     VL_F16 = 64,
                     VL_INT = 15,
                     VL_FLOAT = 48 };
struct VecForm {
  Op op;
  u8 lanes;
  u8 shape;
  u16 mop;
  i32 imm = 0;
};

// the register operands of a machine instruction (defs, then uses)
constexpr u32 MI_OPS = 5;

struct MInst {
  static constexpr bool zeroInit = true;
  i64 imm = 0;
  u32 r[MI_OPS] = {};
  u32 sym = 0;   // block, function, global or slot index
  u32 aux = 0;   // target specific, e.g. implicit argument register mask
  u32 line = 0;  // source position for the line table
  i32 coff = 0;  // CFA offset from SP after this, or save offset from the CFA
  u16 op = 0;
  u16 flags = 0;
  u16 file = 0;
  u16 site = 0;  // inline site, Loc::site
  u16 creg = 0;  // DWARF register of a save or restore
  u8 nd = 0, nu = 0;
  // indexed memory operand: r[index] << shift adds to the base r[base];
  // index 0 means none, the index is the last use
  u8 base = 0, index = 0, shift = 0;
  u8 cfi = 0;    // CfiFlag events at this instruction
  u8 pred = 0;   // qualifying predicate (IA-64 if-conversion), 0 none
  u8 ds = 0;     // DsFill of a transfer
  u8 msize = 0;  // bytes of the memory operand of an arithmetic instruction where its form leaves them open
};
static_assert(sizeof(MInst) == 64, "MInst size");

// machine instructions by their operands (out of line: one copy for all
// backends): none; d = a op imm; d = a op b; val to base + imm, no result
MInst mP(u16 op);
MInst mI(u16 op, u32 d, u32 a, i64 imm);
MInst mR(u16 op, u32 d, u32 a, u32 b);
MInst mS(u16 op, u32 base, u32 val, i64 imm);
MInst& setP(MInst& m, u16 op);
MInst& setI(MInst& m, u16 op, u32 d, u32 a, i64 imm = 0);
MInst& setR(MInst& m, u16 op, u32 d, u32 a, u32 b);
MInst& setS(MInst& m, u16 op, u32 base, u32 val, i64 imm = 0);
MInst& pushP(Vec<MInst>& out, u16 op);
MInst& pushI(Vec<MInst>& out, u16 op, u32 d, u32 a, i64 imm = 0);
MInst& pushR(Vec<MInst>& out, u16 op, u32 d, u32 a, u32 b);
MInst& pushS(Vec<MInst>& out, u16 op, u32 base, u32 val, i64 imm = 0);
MInst& pushR3(Vec<MInst>& out, u16 op, u32 d, u32 a, u32 b, u32 c);
MInst& pushU(Vec<MInst>& out, u16 op, u32 d, i64 imm = 0);
inline MInst& push2(Vec<MInst>& out, u16 op, u32 d, u32 b) { return pushR(out, op, d, d, b); }
inline MInst& push2i(Vec<MInst>& out, u16 op, u32 d, i64 imm) { return pushI(out, op, d, d, imm); }
inline MInst& pushLd(Vec<MInst>& out, u16 op, u32 d, u32 base, i64 disp = 0) { return pushI(out, op, d, base, disp); }
inline MInst& pushSt(Vec<MInst>& out, u16 op, u32 base, u32 val, i64 disp = 0) { return pushS(out, op, base, val, disp); }
inline MInst& pushRR(Vec<MInst>& out, u16 op, u32 d, u32 s) { return pushI(out, op, d, s, 0); }

inline u32 dbgKind(u32 aux, u32 k) { return (aux >> (4 * k)) & 15; }
inline u32 dbgPieces(u32 aux) { return (aux >> 8) & 3; }
inline u32 dbgKind(const MInst& m, u32 k) { return dbgKind(m.aux, k); }
inline u32 dbgPieces(const MInst& m) { return dbgPieces(m.aux); }
inline void setDbgKind(MInst& m, u32 k, u32 kind) { m.aux = (m.aux & ~(15u << (4 * k))) | kind << (4 * k); }

// a block's place to a shrink-wrapped frame: outside it, its save point,
// inside (the body's CFI state), unreachable
enum FrameAt : u8 { FA_OUT,
                    FA_SAVE,
                    FA_IN,
                    FA_NONE };

struct MBlock {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  Vec<MInst> insts;
  Vec<u32> succs;
  Vec<double> weight;  // each successor edge's estimated frequency (Block::weight), empty: unknown
  bool rem = false;    // a remainder loop's block (Block::rem): its head is not aligned
};

// taken: its address is a value (else only frame accesses reach it)
struct MSlot {
  static constexpr bool zeroInit = true;
  u32 size, align;
  i64 offset;
  bool taken = false;
  bool temp = false;  // a value through memory within one block (shareTempSlots)
};

struct MFunc {
  Sym name = 0;
  u32 line = 0;  // function start, for the prologue
  u32 file = 0;
  u32 index = 0;
  u32 nparams = 0;
  Vec<MBlock> blocks;
  const Vec<AsmBlob>* asms = nullptr;
  u32 nvregs = VREG0;
  Vec<u8> vclass;  // register class of each vreg
  Vec<u8> vsub;    // by vreg: its RegInfo::sub restriction, 0 none (absent: none)
  Vec<MSlot> slots;
  u32 outArgs = 0;
  bool hasCalls = false;
  RegSet window;                  // registers whose first use saves a register window for all (SPARC leaf functions)
  u8 size = 0;                    // 1: -Os, 2: -Oz: no alignment padding
  u8 level = 0;                   // -O level
  u8 loopAlign = 0, loopPad = 0;  // the CPU model's loop head alignment, 0: the target's
  u8 fetch = 0, fetchBlock = 0;   // the CPU model's instruction fetch (CpuModel::fetch)
  RegSet usedRegs;
  Vec<u32> order[RC_COUNT];  // allocation order for this function, empty: the target's
  i64 frameSize = 0;
  i64 cfaFromSP = 0;  // CFA - SP in the body, frame base of debug info
  // a shrink-wrapped frame (empty: from the entry): FrameAt of each block,
  // the CFI events from the entry state to the body's and back
  Vec<u8> frameAt;
  Vec<CfiEvent> cfiBody, cfiEntry;
  u32 newVreg(u8 cls);
  void restrict(u32 r, u8 k) {
    while (vsub.n <= r - VREG0)
      vsub.push((u8)0);
    vsub[r - VREG0] = k;
  }
  u8 vregClass(u32 r) const { return vclass[r - VREG0]; }
};

struct RegInfo {
  Vec<u32> order[RC_COUNT];  // allocation preference per class
  RegSet allocatable, callerSaved, calleeSaved;
  u32 scratch[RC_COUNT][2] = {};  // reserved for spill code
  u8 scratchFree[RC_COUNT] = {};  // bit k: scratch[c][k] allocated in a class that needs no spill code
  RegSet sub[2];                  // subsets a vreg may be restricted to (MFunc::vsub; i386: byte registers)
  RegSet spread;                  // what the least recently used choice (Target::spreadRegs) takes first
  RegSet vecClobbered;            // callee saved only in part (AArch64 v8-v15: d8-d15), no vector lives across calls in them
  u8 cls[NPHYS] = {};             // class of each physical register
  Vec<u32> alias[NPHYS];          // registers of other classes sharing storage (SH-4 quads and their pairs)
  u8 classOf(const MFunc& f, u32 r) const { return isVreg(r) ? f.vregClass(r) : cls[r]; }
  bool overlaps(u32 a, u32 b) const;
  bool hasAny(const RegSet& s, u32 r) const;
};

// operation classes of the list scheduler (codegen/sched.cc), each CPU
// model's cost per class in codegen/cpu.cc; OC_NONE: nothing moves across it
enum OpClass : u8 {
  OC_NONE,
  OC_ALU,
  OC_SHIFT,
  OC_MUL,
  OC_MUL64,
  OC_DIV,
  OC_DIV64,
  OC_LOAD,
  OC_FLOAD,
  OC_STORE,
  OC_BRANCH,
  OC_FADD,
  OC_FMUL,
  OC_FDIV,
  OC_VALU,
  OC_VMUL,
  OC_VFP,
  OC_MULI,     // a product by an immediate (PowerPC mulli); without a cost OC_MUL's
  OC_LOADEXT,  // a load that extends its narrow value (UltraSPARC III); without a cost OC_LOAD's
  OC_FSTORE,   // an x87 store (the Pentium FPU's FST); without a cost OC_STORE's
  OC_FMA,      // scalar multiply-accumulate, defaults to OC_FMUL
  OC_COUNT
};
// implicit resources of Target::schedInfo (condition codes) are RES0 + k
const u32 RES0 = 1u << 30;
// a machine op as the scheduler sees it: its class, its memory access
// (bytes 0: unknown; base: the r[] index of its address register, -1 none),
// the r[] indices it reads as addresses (bit mask), resources beyond
// operands(); for dispatch groups (CpuModel::group) the slots it takes (its
// instructions, cracked ones two) and GroupFlag bits; by def of operands()
// the class of its latency, OC_NONE (or none) cls (an update form's base: OC_ALU)
struct SchedInfo {
  u8 cls = OC_NONE;
  bool load = false, store = false;
  u8 bytes = 0;
  i8 base = -1;
  u8 addr = 0;
  u8 slots = 1, group = 0;
  Vec<u32> uses, defs;
  Vec<u8> defCls;
  void reset();
};
// GF_CRACK: its last two slots in one group; GF_FIRST: first in a group;
// GF_ALONE: a group of its own (microcoded); GF_END: ends its group (a branch)
enum GroupFlag : u8 { GF_CRACK = 1,
                      GF_FIRST = 2,
                      GF_ALONE = 4,
                      GF_END = 8 };

// the size of the buffer Target::regName may write a name into
constexpr u32 REG_NAME_SIZE = 16;

// standard explicit + entry/call/tail/ret bitmask operand decoding (Target::stdOperands)
struct CallOps {
  u16 entry = 0xffff, call = 0xffff, callr = 0xffff, tail = 0xffff, ret = 0xffff;
  u8 nbits = 0;                 // bits in m.aux for entry/call/tail (and ret if retRegs is null)
  const u8* regs = nullptr;     // bit k -> physical register
  u32 callDefs = 0;             // bitmask of call/callr defined regs (indexed in retRegs if set, else regs)
  u8 nret = 0;                  // bits in m.aux for ret when retRegs is set
  const u8* retRegs = nullptr;  // optional separate table for ret and call defs
};
