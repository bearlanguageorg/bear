// rivr - RISC-like SSA intermediate representation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "util.h"

// All integer values are machine words (64 bit). Narrow types exist only in
// memory accesses and through explicit SExt/ZExt normalization.
enum class Op : u8 {
  Const,
  Arg,
  Slot,
  Global,
  Func,  // address of function imm
  Add,
  Sub,
  Mul,
  DivS,
  DivU,
  RemS,
  RemU,  // imm 32: of the operands' low 32 bits, extended by sign or zero (FT_DIV32)
  And,
  Or,
  Xor,
  Shl,
  ShrL,
  ShrA,
  RotL,
  RotR,  // imm = width in bits, the result is zero extended from it
  Neg,
  Not,
  Bswap,    // reverses the low imm / 8 bytes, zero extended
  Clz,      // leading zeros of the low imm bits (imm for 0), higher bits ignored
  Ctz,      // trailing zeros of the low imm bits (imm for 0), higher bits ignored
  Popcnt,   // population count of the low imm bits, higher bits ignored
  BitRev,   // reverses the low imm bits, zero extended
  Crc32,    // CRC-32 step of low 32 bits of args[0] with size (1, 2, 4 or 8) low bytes of args[1]; aux 0 IEEE, 1 Castagnoli
  Clmul,    // low imm bits of carry-less product of low imm bits of args[0] and args[1], zero extended
  ClmulH,   // high imm bits of carry-less product of low imm bits of args[0] and args[1], zero extended
  UAddSat,  // unsigned saturating add of the low imm bits (8, 16, 32 or word), zero extended
  Abs,      // |args[0]|, wrapping at word/lane width
  SMin,
  SMax,
  UMin,
  UMax,  // signed and unsigned integer minimum and maximum
  Eq,
  Ne,
  LtS,
  LeS,
  LtU,
  LeU,  // imm 32: of the operands' low 32 bits (FT_CMP32), else words
  SExt,
  ZExt,  // imm = source bit width
  Load,
  Store,  // size in bytes, sign for loads
  Phi,
  Call,
  Syscall,
  CallInd,  // call of function address args[0], signature M.sigs[imm]
  Br,
  CondBr,
  Ret,  // CondBr aux: 1 + permille probability of tgt[0] (-O1), 0 unknown
  // multi-way branches, their targets are the block's successors in order:
  // Switch(v, c1, ..., cn) goes to succs[k] for v == ck, else succs[0]
  // (constants ck, until the generic expansion); JumpTable(i) to succs[i]
  // for 0 <= i < succs.n (bounds checked before)
  Switch,
  JumpTable,
  // counted loops (FT_CLOOP): CountSet(n) sets the loop count register,
  // CountBr goes to succs[0] while it is not zero (CL_SIGNED: above zero
  // as a signed word), decrementing it, else to succs[1]
  CountSet,
  CountBr,
  // floating point, width from the value type (ty, or the operand ty)
  FAdd,
  FSub,
  FMul,
  FDiv,
  FNeg,
  FEq,
  FNe,
  FLt,
  FLe,  // ordered compares, FNe is true for unordered
  // sign: signed integer side, FToI truncates; with FT_FCVT64 after
  // legalization IToF(lo, hi) converts the integer of two words, FToI imm 1
  // and 2 are the low and high word of the conversion to one
  IToF,
  FToI,
  FConv,  // float to float of another width (IRModule::excess: also the same, a rounding)
  // sqrt (correctly rounded), abs, min and max as a < b ? a : b and
  // a > b ? a : b, fused multiply-add a * b + c rounded once (aux 1: one
  // the contraction made, which may also round the product, FT_MADD)
  FSqrt,
  FAbs,
  FMin,
  FMax,
  FMA,
  // args[0] rounded to an integral value of its float type by the FRoundMode
  // imm (IEEE 754 roundToIntegral: NaN, infinities and signed zeros kept)
  FRound,
  // the bits of args[0] as ty: a float as the integer of its width (zero
  // extended in a word), or an integer's low bits as the float ty
  Bitcast,
  // targets below 64 bits
  Ext64,
  Trunc64,  // integer to a wider IR integer type ty (sign), and to a narrower one
  MulHU,    // high word of the unsigned word product
  MulHS,    // high word of the signed word product
  Select,   // args[0] nonzero ? args[1] : args[2], words
  CallRes,  // result piece imm (1 and up) of the preceding call
  // debug info: the variable imm now has the value of args (its words, low first),
  // no args means unavailable; not a use for dead code elimination
  DbgValue,
  // vectors: VLen(rem) is min(rem, lanes) lanes of imm bytes for the vector
  // operations up to the next VLen (RVV vl, SVE predicate), on units with
  // partial vectors; VLoad(addr, vl) and VStore(addr, v, vl) of vl lanes
  // (all of them on fixed width units), elements of size bytes (narrower
  // than the lanes: extended by sign, truncated; VC_WIDEN; VStore sign:
  // lane values fit unsigned [0, 2^(8*size) - 1]; f16 elements of
  // f32 lanes converted, VC_HALF); a VLoad with
  // aux 1 is first-faulting (units with ff): only its first lane faults, aux
  // 2 (VLoad, VStore) an address aligned to the vector size (narrower
  // elements on units without alignOpt: to their bytes);
  // VLoaded(vl) is the number of lanes the first-faulting loads since that
  // VLen all read (at least one, a prefix); VSplat(x) puts x into every
  // lane; compares of vectors give lane masks (all ones or zero) of the
  // operand type, VAll(m) is 1 when every lane of m is nonzero, VFirst(m)
  // the index of m's first
  // zero lane (only defined when there is one; on partial units, lanes are
  // the active ones, and without a zero lane VFirst is their number);
  // VLanes is the lanes of imm bytes of a whole vector (units with exact);
  // VRed(v, vl[, acc]) the reduction of v's vl lanes by the operation imm (Add,
  // Xor, Or, And, FAdd) into a word or float, modulo the lanes' width (units
  // with VC_RED; aux 1: exact wider sum; aux 2: ordered float sum onto acc,
  // units with VC_OREDF)
  // aux 1: an Add of the lanes zero-extended, exact); VLen of a constant of
  // at least 2^17 is all the lanes;
  // VDot(a, b) the sum of the products of a's and b's lanes in the float
  // lane type, in any order and, on units that say so, approximate (VC_DOT);
  // VIota(x, vl) has x + j in lane j, modulo the lanes' width (VC_IOTA);
  // VLoad aux 3 reads the aligned vector containing addr (units with
  // realign); VRealign(lo, hi, c) is the vector at address a from hi, the
  // aligned one of a + bytes - 1, and lo, that of a (unused if a is aligned),
  // by c = VAlignCtl(a) (or of an address congruent modulo the vector size);
  // VUnpack(v) imm j (units with unpack): the lanes of ty from part j of v's
  // narrower elements of size bytes in memory order, extended by sign;
  // VPerm(a, c[, o]) (units with perm): in each block of perm bytes, byte k
  // in memory order is a's byte c[k] of that block, 0 where c[k] >= 0x80
  // (written 0x80 + perm: a zero second operand gives it too), or'ed with
  // o's; VLoad aux 4 reads block j of perm bytes at addr + j * imm,
  // VStore aux 4 writes the first size bytes of block j there
  VLen,
  VLoad,
  VStore,
  VSplat,
  VAll,
  VFirst,
  VLoaded,
  VLanes,
  VRed,
  VDot,
  VIota,
  VAlignCtl,
  VRealign,
  VUnpack,
  VPerm,
  // VNarrow(a, b) (VC_NARROW): narrows two integer vectors of 2 * S byte
  // lanes into one of S byte lanes (a low half, b high half); aux 1: lanes
  // fit signed 8 * S bits
  VNarrow,
  // VDotB(v0[, v1], coeff) (VC_DOTB): weighted byte dot-product of interleaved
  // structures of imm (2 or 4) bytes into i16 lanes; aux 0: v unsigned, coeff
  // signed; aux 1: coeff unsigned, v signed (biased by 0x80)
  VDotB,
  VReverse,  // reverse all lanes of a full fixed-width vector
  VExtract,  // element imm of the vector viewed as size-byte lanes, zero extended
  // VPack(a, b) (units with slp): lane 0 = a, lane 1 = b (2-wide SLP);
  // VSwap(v): swaps lanes 0 and 1 of v
  VPack,
  VSwap,
  // Prefetch(addr): a hint to load the line at addr (imm 1: for a store);
  // it never faults
  Prefetch,
  // interleaved structures of imm fields of size bytes, one per lane (units
  // with seg): VLoad with imm >= 2 reads them, VField(s) imm k is field k
  // of that load extended into the lanes by sign; VStore(addr, f0 .. f(imm-1),
  // vl) writes them
  VField,
  // BuildError(x): an error (message string imm) where x is a constant
  // after the optimizations; removed before the generic expansion
  BuildError,
  // the stack pointer, and an address in the code of the function they are
  // in (in the same frame state): where an unwinder starts
  Sp,
  Pc,
  // IA-64: ar.bsp of the function's register stack frame after flushrs, its
  // callers' frames in memory (SPARC: flushw, 0); a function with it keeps
  // its frame (not inlined)
  Bsp,
  // the scope of slot imm's variable ends (-O1): its bytes are dead until
  // its address is used again; stack slot coloring removes the markers
  SlotEnd,
  // a + b plus the carry out of the Add s, a - b minus the borrow of the Sub
  // s (args a, b, s; FT_CARRY): formed after the optimizations, directly
  // after s, which sets the flags they read (comp/expand.cc)
  AddC,
  SubC,
  // bulk memory operations: MemCopy(dst, src, len) non-overlapping copy,
  // MemSet(dst, val, len) byte fill
  MemCopy,
  MemSet,
  // inline assembly (M.asms[imm]): raw machine bytes with explicit register
  // inputs (args), outputs (result + CallRes), and clobbers
  Asm,
  COUNT,
};

// Ret imm: 1 a missing return (an error), RET_NEVER after a call that does
// not return (throw): without values, cold, kept by the inliner
const i64 RET_NEVER = 2;

// IT_W is the integer/pointer word of the target, IT_I64 a 64-bit integer on
// targets of narrower words and IT_I32 a 32-bit one on 16-bit targets, which
// legalization splits into words; floats keep their width
enum IType : u8 {
  IT_VOID,
  IT_W,
  IT_I64,
  IT_I32,
  IT_F16,
  IT_F32,
  IT_F64,
  IT_F128,
  // vectors of a target's vector unit, fixed width or scalable (RVV, SVE):
  // lanes of 8 to 64-bit integers, f32, f64, f16
  IT_V8,
  IT_V16,
  IT_V32,
  IT_V64,
  IT_VF32,
  IT_VF64,
  IT_VF16,
};
constexpr u32 VEC_TYPES = IT_VF16 - IT_V8 + 1;  // IT_V8 .. IT_VF16
inline bool isFloatTy(u8 t) { return t >= IT_F16 && t <= IT_F128; }
inline bool isWideTy(u8 t) { return t == IT_I64 || t == IT_I32; }
inline bool isVecTy(u8 t) { return t >= IT_V8; }
inline bool isVecFloat(u8 t) { return t >= IT_VF32; }
inline u32 laneBytes(u8 t) { return t == IT_V8 ? 1 : t == IT_V16 || t == IT_VF16 ? 2
                                                 : t == IT_V32 || t == IT_VF32   ? 4
                                                                                 : 8; }
// the scalar type of one lane
inline u8 laneTy(u8 t) { return t == IT_VF16 ? (u8)IT_F16 : t == IT_VF32 ? (u8)IT_F32
                                                        : t == IT_VF64   ? (u8)IT_F64
                                                                         : (u8)IT_W; }
inline u32 floatBits(u8 t) { return t == IT_F16 ? 16 : t == IT_F32 ? 32
                                                   : t == IT_F64   ? 64
                                                                   : 128; }
// type-based alias analysis (Diwan, McKinley and Moss, PLDI 1998): the
// class of a load's or store's source type; accesses of different classes
// never overlap, TC_ANY (bytes, unions, copies, unknown) overlaps all
enum TypeClass : u8 { TC_ANY = 0,
                      TC_INT = 1,     // + log2 of the width in bytes: integers, pointers
                      TC_FLOAT = 16,  // + log2 of the width in bytes
                      TC_RO = 32 };   // read-only memory (vtables, rodata): never aliases stores

struct Block;

inline bool hasTgt(Op op) { return op == Op::Br || op == Op::CondBr || op == Op::CountBr; }

struct Inst {
  Op op;
  u8 ty = IT_W;
  u8 size = 0;
  bool sign = false;
  bool dead = false;
  bool vol = false;  // Load, Store: volatile, kept as written and ordered with all memory accesses
  bool ptr = false;  // Eq, Ne: of pointers; Add: inbounds pointer offset; VLoad, VStore: alias-guarded loop (distinct bases disjoint across copies)
  u8 tc = TC_ANY;    // Load, Store: TypeClass of the source access
  u32 id = 0;
  u8 lowBits = 0;    // -O1: users read only this many low bits, 0 if unknown
  u8 zeroAbove = 0;  // -O1: the bits from this one up are zero, 0 if unknown
  Block* bb = nullptr;
  SmallVec<Inst*, 2> args;
  union {
    Block* tgt[2] = {nullptr, nullptr};
    i64 imm;
    Inst* fwd;  // replacement of a removed phi (never a terminator)
  };
  SmallVec<Inst*, 1> users;
  u32 aux = 0;  // after legalization: Arg word k + 1 (low first), Call 1 = result in words
  Loc loc;      // source statement, for debug line tables
};
static_assert(offsetof(Inst, args) + sizeof(Inst::args) <= 64, "Inst hot fields exceed 1 cache line");
static_assert(sizeof(Inst) <= 112, "Inst size");
inline bool hasRealUser(const Inst* i) {
  for (const Inst* u : i->users)
    if (!u->dead && u->op != Op::DbgValue)
      return true;
  return false;
}
Inst* irSoleUser(const Inst* i);
u32 irRealUsers(const Inst* i);
void irCopyMeta(Inst* dst, const Inst* src);
u32 irAccessBytes(const Inst* i);
// a block's phis come first; ids are below IRFunc::nextId

struct Block {
  u32 id = 0;
  u32 visit = 0;
  Vec<Inst*> insts;
  SmallVec<Block*, 2> preds, succs;
  // SSA construction state
  bool sealed = false;
  bool reachable = false;
  bool rem = false;  // a remainder loop's block (vector, unrolled loops): not unrolled
  Inst* term() {
    if (!insts.n)
      return nullptr;
    Op o = insts.back()->op;
    return o == Op::Br || o == Op::CondBr || o == Op::Ret || o == Op::Switch || o == Op::JumpTable || o == Op::CountBr ? insts.back() : nullptr;
  }
};
static_assert(sizeof(Block) <= 96, "Block size");

struct BlockWeight {
  Block* b;
  u32 off, len;
};

// debug descriptions from the frontend, only with -g
struct DbgMember {
  Sym name;
  u32 type;
  u64 off;
};  // enumerators: off is the value
struct DbgType {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  // Function: a subroutine type, result elem (when count is 1), the
  // parameters' types in members
  enum Kind : u8 { Base,
                   Pointer,
                   Array,
                   Struct,
                   Union,
                   Enum,
                   Volatile,
                   Function } kind = Base;
  u8 encoding = 0;  // DW_ATE_*
  u32 size = 0;
  Sym name = 0;
  u32 elem = 0;  // element type index for pointers and arrays, the qualified type
  u64 count = 0;
  Vec<DbgMember> members;
};
struct DbgVar {
  Sym name = 0;
  u32 type = 0;  // DbgType index
  Loc loc;
  bool param = false;
  i32 slot = -1;  // stack slot of variables in memory
  u32 site = 0;   // the inline site the variable belongs to, 0 for the function's own
};

// a call that was inlined: the callee, the call's position, the enclosing site
struct InlineSite {
  u32 callee;
  Loc call;
  u32 parent;
};

struct Slot {
  u32 size, align;
};

// where an argument or result word goes in the C calling convention
// (comp/abi.cc): the reg-th argument or result register of its class
// (float with fp), or the stack argument area at off (single, 4 bytes:
// a float member of an aggregate's memory image; byte: one byte, an odd
// size's last on the AVR stack); ptr: a pointer result (m68k returns those
// in a0 as well)
struct ArgLoc {
  bool stack = false;
  bool fp = false, single = false, ptr = false, byte = false;
  u16 reg = 0;
  i32 off = 0;
};
// a signature's locations of the parameter words (locFirst[k] is the
// first of Arg k), the result words, the stack argument bytes, those the
// callee removes (i386: the hidden result pointer)
struct CallSig {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  Vec<ArgLoc> locs, rets;
  Vec<u32> locFirst;
  Vec<u8> retTy;  // return piece types before legalization
  u32 argStack = 0;
  u32 pop = 0;
};
inline bool operator==(const ArgLoc& a, const ArgLoc& b) {
  return a.stack == b.stack && a.fp == b.fp && a.single == b.single && a.ptr == b.ptr && a.byte == b.byte &&
         a.reg == b.reg && a.off == b.off;
}
inline bool operator!=(const ArgLoc& a, const ArgLoc& b) { return !(a == b); }
bool sameCallSig(const CallSig& a, const CallSig& b);
enum CallConv : u8 { CC_SYSV_X64,
                     CC_AAPCS64,
                     CC_LP64D,
                     CC_ELFV2,
                     CC_PPC32,
                     CC_IA64,
                     CC_AAPCS32,
                     CC_ALPHA,
                     CC_O32,
                     CC_N64,
                     CC_SPARC32,
                     CC_SPARC64,
                     CC_M68K,
                     CC_PA32,
                     CC_SH4,
                     CC_I860,
                     CC_PA64,
                     CC_AVR,
                     CC_I386,
                     CC_BFIN,
                     CC_MS_X64 };

struct FuncArena {
  Slab<Inst, 16, 64> insts;
  Slab<Block, 8, 64> blocks;
  void reset() {
    insts.reset();
    blocks.reset();
  }
  template <class T, class... A>
  T* make(A&&... a) {
    if constexpr (std::is_same<T, Inst>::value)
      return insts.make(std::forward<A>(a)...);
    else {
      static_assert(std::is_same<T, Block>::value, "FuncArena only allocates Inst and Block");
      return blocks.make(std::forward<A>(a)...);
    }
  }
};

struct IRFunc {
  Sym name = 0;
  Loc loc;
  u32 index = 0;
  u32 nparams = 0;
  bool retVal = false;
  u8 retTy = IT_VOID;
  Vec<u8> paramTy;
  Vec<u8> noCapture;    // by direct argument: unknown (0), local (1) or may escape (2)
  CallSig abi;          // calling convention
  Vec<DbgVar> dbgVars;  // by frontend variable id
  i32 dbgRet = -1;      // DbgType of the result
  Vec<Block*> blocks;
  Vec<Slot> slots;
  FuncArena A;  // owns this function's Inst and Block nodes
  u32 nextId = 0;
  // irCleanup's state at its end: the IR epoch, CFG epoch, blocks and ids
  u64 cfgEpoch = 1, cleanCfgEpoch = 0;
  u64 cleanEpoch = 0;
  u32 cleanBlocks = 0, cleanNext = 0;
  bool cleanCyclic = false;
  // cached reverse postorder, keyed by cfgEpoch and blocks.n
  Vec<Block*> rpo;
  u64 rpoEpoch = 0;
  u32 rpoBlocks = 0;
  // cached dominator tree, keyed by cfgEpoch and blocks.n
  Vec<i32> domOrder, domIdom;
  u64 domEpoch = 0;
  u32 domBlocks = 0;
  bool domTree = false;
  // -O1 layout: each block's successor edge frequencies (flat in edgeWeights)
  Vec<BlockWeight> blockWeights;
  Vec<double> edgeWeights;
  bool inlineHint = false;
  bool exported = false;  // pub (and main): a global symbol, a root of objects
  bool cConv = false;     // 'fn cdecl': the C convention where the default is another
  bool sret = false;      // the result through memory, the first argument its address
  Vec<InlineSite> sites;  // Loc::site - 1

  ~IRFunc();
  static const Loc zeroLoc;
  Inst* newInst(Op op, u8 ty = IT_W, Block* bb = nullptr, const Loc& loc = zeroLoc);
  Inst* newInst(Op op, u8 ty, Block* bb, const Loc& loc, Inst* a);
  Inst* newInst(Op op, u8 ty, Block* bb, const Loc& loc, Inst* a, Inst* b);
  Inst* newInst(Op op, u8 ty, Block* bb, const Loc& loc, Inst* a, Inst* b, Inst* c);
  Inst* newConst(i64 v, u8 ty = IT_W, Block* bb = nullptr, const Loc& loc = zeroLoc);
  Inst* emitAt(Block* bb, u32 pos, Op op, u8 ty = IT_W, const Loc& loc = zeroLoc);
  Inst* emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc, Inst* a);
  Inst* emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b);
  Inst* emitAt(Block* bb, u32 pos, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b, Inst* c);
  Inst* emitEnd(Block* bb, Op op, u8 ty = IT_W, const Loc& loc = zeroLoc);
  Inst* emitEnd(Block* bb, Op op, u8 ty, const Loc& loc, Inst* a);
  Inst* emitEnd(Block* bb, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b);
  Inst* emitEnd(Block* bb, Op op, u8 ty, const Loc& loc, Inst* a, Inst* b, Inst* c);
  Inst* emitConstAt(Block* bb, u32 pos, i64 v, u8 ty = IT_W, const Loc& loc = zeroLoc);
  Inst* emitConstEnd(Block* bb, i64 v, u8 ty = IT_W, const Loc& loc = zeroLoc);
  Block* newBlock(bool sealed = true, bool push = true);
};

// read-only (string literals, const), initialized writable, or zeroed (bss:
// size bytes, no data); user globals are exported from objects
// an address in a global's data: of function or global index, plus addend
struct GlobalRef {
  u32 off;
  bool func;
  u32 index;
  i64 addend;
};
// RELRO: read-only data holding addresses (relocated, .data.rel.ro in objects);
// NONE: left out of a program, nothing refers to it
struct Global {
  static constexpr bool relocatable = true;
  enum Sect : u8 { RODATA,
                   DATA,
                   BSS,
                   RELRO,
                   NONE };
  Sym name = 0;
  Vec<u8> data;
  Vec<GlobalRef> refs;
  u32 align = 1;
  u8 sect = RODATA;
  u64 size = 0;
  bool exported = false;
};
struct DbgGlobal {
  Sym name;
  u32 type;
  Loc loc;
  u32 global;
  u8 constSize = 0;  // a named constant: its value's bytes, for data left out
  u64 value = 0;
};

// how the calling convention passes integers narrower than a word: upper
// bits unspecified (x86-64, AArch64), extended by type like rivr keeps them
// (PowerPC), or by type but 32-bit values sign-extended (RV64)
// target features; the generic expansion (comp/expand.cc) replaces what a
// target lacks
enum Feature : u64 {
  FT_MUL = 1ull << 0,         // word multiplication
  FT_DIV = 1ull << 1,         // word division and remainder
  FT_ROT32 = 1ull << 2,       // 32-bit rotates
  FT_ROT64 = 1ull << 3,       // 64-bit rotates of 64-bit words
  FT_BSWAP = 1ull << 4,       // byte reversal of 16 and 32 bits and words in registers
  FT_BSWAP_MEM = 1ull << 5,   // byte-reversed loads and stores (Bswap of a load, stored Bswap)
  FT_MISALIGNED = 1ull << 6,  // wide loads and stores at any address
  FT_VEC = 1ull << 7,         // scalable vectors, the loop vectorizer targets them
  FT_SELECT = 1ull << 8,      // word selects (cmov, csel, isel)
  FT_FSQRT = 1ull << 9,       // float square root
  FT_FMA = 1ull << 10,        // fused multiply-add
  FT_FMINMAX = 1ull << 11,    // FMin and FMax (else the front end branches)
  FT_FMOVE = 1ull << 12,      // Bitcast between integer and float registers (else through memory)
  FT_CMP32 = 1ull << 13,      // compares of the low 32 bits of 64-bit words (imm 32)
  FT_INDEXED = 1ull << 14,    // loads and stores at base + (index << scale)
  FT_CLOOP = 1ull << 15,      // a loop count register (CountSet, CountBr)
  FT_PREFETCH = 1ull << 16,   // Prefetch of address streams in loops
  FT_CLZ = 1ull << 17,        // leading zero counts (Clz)
  FT_DIV32 = 1ull << 18,      // division of the low 32 bits of 64-bit words (imm 32), with FT_DIV
  FT_FROUND = 1ull << 19,     // FRound in all modes, f32 and f64
  FT_F16 = 1ull << 20,        // IEEE binary16 arithmetic (RISC-V Zfh, ARMv8.2 FP16), with FT_F16CVT
  FT_F16CVT = 1ull << 21,     // binary16 in float registers: loads, stores, moves, conversions
  FT_MADD = 1ull << 22,       // multiply-adds that may round the product, for contraction (MIPS IV)
  FT_CARRY = 1ull << 23,      // add with carry, subtract with borrow (AddC, SubC)
  // products by multiply steps, one per multiplier bit (SPARC V7 mulscc):
  // without FT_MUL, high products and those by constants stay inline
  FT_MULSTEP = 1ull << 24,
  // 64-bit products, quotients and remainders of word pairs: legalization's
  // calls of __muldi3, __udivdi3, __divdi3, __umoddi3, __moddi3 the backend
  // selects inline (SPARC V8+ mulx, udivx, sdivx)
  FT_MULDIV64 = 1ull << 25,
  FT_FMAF = 1ull << 26,  // fused multiply-add of f32 only (SH-4 fmac)
  // conversions between floats and integers of two words (IToF of a pair,
  // FToI halves) and unsigned words, kept by legalization (i386's x87)
  FT_FCVT64 = 1ull << 27,
  FT_UADDSAT = 1ull << 28,  // scalar unsigned saturating add (UAddSat)
  FT_ABS = 1ull << 29,      // scalar integer absolute value (Abs)
  FT_MINMAX = 1ull << 30,   // scalar integer min and max (SMin, SMax, UMin, UMax)
  FT_ALL = (1ull << 31) - 1,
  // float division instructions, not optional: without them (IA-64) the
  // target's helpers divide
  FT_FDIV = 1ull << 31,
  // with FT_DIV: the divide gives the remainder itself (x86 edx, MIPS hi,
  // RISC-V rem), not by a product and difference after it
  FT_REM = 1ull << 32,
  FT_CRC32C = 1ull << 33,   // hardware CRC-32C (x86 SSE4.2 crc32, ARMv8 crc32c*)
  FT_CRC32 = 1ull << 34,    // hardware IEEE CRC-32 (ARMv8 crc32*)
  FT_CTZ = 1ull << 35,      // trailing zero counts (Ctz)
  FT_POPCNT = 1ull << 36,   // population counts (Popcnt)
  FT_BITREV = 1ull << 37,   // bit reversal (BitRev)
  FT_CLMUL = 1ull << 38,    // carry-less multiplication (Clmul, ClmulH)
  FT_MULHS = 1ull << 39,    // signed high-word multiply (MulHS)
  FT_FSELECT = 1ull << 40,  // hardware scalar float select (Select of f32/f64)
  FT_REP_MEM = 1ull << 41,  // x86 rep movs* / rep stos* / repne scasb
  FT_ERMS = 1ull << 42,     // x86 Enhanced REP MOVSB/STOSB
  FT_FSRM = 1ull << 43,     // x86 Fast Short REP MOVSB/STOSB
};
// a fused multiply-add instruction for float type ty
inline bool hasFMA(u64 features, u8 ty) { return (features & FT_FMA) || (ty == IT_F32 && (features & FT_FMAF)); }
// FRound modes: toward zero, down, up, to nearest with halves away from
// zero (C round), to nearest even (rint, nearbyint)
enum FRoundMode : u8 { FR_TRUNC,
                       FR_FLOOR,
                       FR_CEIL,
                       FR_ROUND,
                       FR_EVEN,
                       FR_COUNT };
const char* featureName(u64 bit);

// limits of a count register (FT_CLOOP): counts tested as signed words
// (below 2^(w-1)), a count that does not survive calls (system calls and
// the runtime helpers of the generic expansion too), one decremented
// before its test (PowerPC's bdnz: CountSet takes the count plus one,
// which may wrap to 0 for 2^w), one indirect jumps use (PowerPC's ctr: no
// loops with a Switch), one that only counts at the loop's latch (a
// hardware loop's end: Blackfin's LSETUP)
enum CloopLimit : u8 { CL_SIGNED = 1,
                       CL_NOCALL = 2,
                       CL_DEC = 4,
                       CL_NOJUMP = 8,
                       CL_LATCH = 16 };

// lane operations of a vector unit, per lane type; of float lanes VC_CMP
// and VC_LT are FEq and FLt, FLe masks, VC_LOGIC the bit operations on
// them (masks, selects), VC_RED a fixed width unit's VRed of FAdd
enum VecCap : u32 {
  VC_ADD = 1u << 0,  // add, sub, neg
  VC_MUL = 1u << 1,
  VC_LOGIC = 1u << 2,  // and, or, xor, not
  VC_SHL = 1u << 3,
  VC_SHRL = 1u << 4,
  VC_SHRA = 1u << 5,  // by constants
  VC_ROT = 1u << 6,   // rotates by constants; without, shifts and or
  VC_FADD = 1u << 7,  // fadd, fsub, fneg
  VC_FMUL = 1u << 8,
  VC_FDIV = 1u << 9,
  VC_CMP = 1u << 10,  // eq lane masks and VAll, for early exit loops
  // loads of narrower integers extended into the lanes (VLoad size and
  // sign), stores of the lanes truncated to them (VStore size)
  VC_WIDEN = 1u << 11,
  VC_LT = 1u << 12,    // signed less-than lane masks
  VC_RED = 1u << 13,   // VRed: reductions of the active lanes
  VC_IOTA = 1u << 14,  // VIota (scalable units)
  VC_FMA = 1u << 15,   // FMA, fused multiply-add of float lanes
  // f32 lanes: f16 elements converted by VLoad and VStore of size 2
  VC_HALF = 1u << 16,
  VC_DOT = 1u << 17,   // VDot of float lanes
  VC_FMIN = 1u << 18,  // FMin, FMax of float lanes
  // float lanes: IToF from and FToI (signed) to integer lanes of their width
  VC_CVT = 1u << 19,
  // f32 lanes: FDiv and FSqrt by refined estimates, not correctly rounded
  // (IRModule::fast)
  VC_FAPPROX = 1u << 20,
  VC_USAT = 1u << 21,    // UAddSat of integer lanes
  VC_ABS = 1u << 22,     // Abs of integer lanes
  VC_SMIN = 1u << 23,    // SMin, SMax of integer lanes
  VC_UMIN = 1u << 24,    // UMin, UMax of integer lanes
  VC_NARROW = 1u << 25,  // VNarrow into these integer lanes from double-width lanes
  VC_LTU = 1u << 26,     // unsigned less-than lane masks
  VC_DOTB = 1u << 27,    // VDotB: packed byte dot-product into i16 lanes
  VC_FSQRT = 1u << 28,   // exact IEEE-754 FSqrt of float lanes
  VC_OREDF = 1u << 29,   // ordered IEEE-754 float sum reduction (VRed aux 2 with scalar acc)

  VC_FTOI = 1u << 30,     // signed truncation to integer lanes of the same width
  VC_EXTRACT = 1u << 31,  // VExtract to a word
};
const u32 VC_INT = VC_ADD | VC_LOGIC | VC_SHL | VC_SHRL | VC_SHRA;
const u32 VC_FLOAT = VC_FADD | VC_FMUL | VC_FDIV;

// a target's address modes, for the address induction variables and the
// instruction selection: by log2 of the access size (1 to 64 bytes) the
// index shifts (bit s: base + (index << s); with FT_INDEXED), whether a
// displacement goes with an index, the displacements without an extra
// instruction; update forms by log2 of the size (bits 0-3 loads, 4-7
// stores): post (the access at p, then p += c), pre (p += c, the access at
// p) for c in [updLo, updHi], where both are 0 post-increments and
// pre-decrements by the access size only (m68k, SH-4); postReg and preReg
// the same forms stepping by a register; fpIndex: only accesses of floats
// take an index (MIPS IV lwxc1, ldxc1, swxc1, sdxc1); fpStep: those of
// floats step by their size only, by no register (ARM's vldmia, vldmdb)
struct AddrModes {
  u8 shifts[7] = {};
  bool indexDisp = false, fpIndex = false, fpStep = false, noIntStoreIndex = false, memOps = false;
  i32 dispLo = -32768, dispHi = 32767;
  i32 fpDispLo = 0, fpDispHi = 0;  // float displacement range when narrower (0, 0: same)
  u8 post = 0, pre = 0, postReg = 0, preReg = 0;
  i16 updLo = 0, updHi = 0;
  u8 intRegs = 16;  // allocatable integer registers (pointers beside them)
  u8 fpRegs = 16;   // allocatable float registers (the x87 stack without others)
  u32 log2(u32 size) const {
    u32 k = 0;
    while (k + 1 < countof(shifts) && (1u << k) < size)
      k++;
    return k;
  }
  // every size takes the shifts s, with bySize also its own log2
  void index(u8 s, bool bySize = false) {
    for (u32 k = 0; k < countof(shifts); k++)
      shifts[k] = (u8)(s | (bySize ? 1u << k : 0));
  }
  u32 shiftsOf(u32 size) const { return shifts[log2(size)]; }
  // of a load or store of a value of type ty
  u32 shiftsOf(u32 size, u8 ty, bool store = false) const {
    return (fpIndex || (store && noIntStoreIndex)) && !isFloatTy(ty) ? 0 : shifts[log2(size)];
  }
  bool dispFits(i64 d, bool fp = false) const {
    bool narrow = fp && (fpDispLo || fpDispHi);
    return d >= (narrow ? fpDispLo : dispLo) && d <= (narrow ? fpDispHi : dispHi);
  }
  // an update form of an access of size bytes stepping by c
  bool update(u32 size, bool store, i64 c, bool pre_, bool fp = false) const {
    u32 k = log2(size);
    if (k > 3 || !((pre_ ? pre : post) >> (k + (store ? 4 : 0)) & 1))
      return false;
    if ((!updLo && !updHi) || (fp && fpStep))
      return c == (pre_ ? -(i64)size : (i64)size);
    return c && c >= updLo && c <= updHi;
  }
  bool updateReg(u32 size, bool store, bool pre_, bool fp = false) const {
    u32 k = log2(size);
    return k <= 3 && !(fp && fpStep) && ((pre_ ? preReg : postReg) >> (k + (store ? 4 : 0)) & 1);
  }
};

// a target's vector unit, for the loop vectorizer
struct VecUnit {
  u32 bytes = 0;             // vector size, 0 for scalable (lanes known at run time)
  u8 fpBytes = 0;            // float vector size when wider than bytes (AVX without AVX2), 0 = bytes
  bool partial = false;      // VLen: a last vector of fewer lanes, no scalar remainder
  bool ff = false;           // first-faulting loads (VLoad aux 1, VLoaded)
  bool exact = false;        // VLen is min(rem, lanes) exactly (a step of whole vectors is VLanes)
  u32 regs = 0;              // vector registers for one loop's values
  u32 align = 0;             // vector accesses need this alignment, 0 for any
  bool alignOpt = false;     // align only for speed (CPU model): unaligned accesses work
  u32 caps[VEC_TYPES] = {};  // VecCap bits by type - IT_V8
  u8 seg = 0;                // structure loads and stores of 2 .. seg fields (VLoad imm, VField)
  bool segUsed = false;      // they read only the fields VField takes
  bool splatLocal = false;   // VSplat may stand in a vector loop (vl and predicates unchanged)
  bool realign = false;      // misaligned loads from aligned ones (VLoad aux 3, VAlignCtl, VRealign)
  bool unpack = false;       // realigned whole vectors of narrower elements, unpacked (VUnpack)
  u8 xfer = 0;               // instructions' worth of a word from vector lanes (VAll, VFirst, VLoaded)
  u8 widenCost = 1;          // extra vector cost per halving of a widening load / narrowing store
  u8 cmpCost = 2;            // vector cost of a lane compare
  u8 cvtBits = 0;            // VC_CVT: IToF rounds correctly only integers of these signed bits (0 all)
  u8 perm = 0;               // byte permutes within blocks of perm bytes (VPerm, VLoad and VStore aux 4)
  bool reverse = false;      // VReverse of full fixed-width vectors
  bool permPart = false;     // VStore aux 4 of fewer bytes than a block
  bool slp = false;          // 2-wide f64 SLP (VPack, VSwap, 2-lane VLoad/VStore)
  bool permMem = false;      // VPerm reads a constant control from memory (no register)
  bool earlyUnroll = false;  // unroll fixed-width EarlyExit loops 4x
  u32 width(u8 ty) const { return isVecFloat(ty) && fpBytes ? (u32)fpBytes : bytes; }
  u32 maxBytes() const { return fpBytes > bytes ? (u32)fpBytes : bytes; }
};

// costs of a target's instructions that the generic passes weigh (codegen's
// Target implements them): the instructions that put constant v into a
// register, those for v as the second operand of op (Add, And, Or, Xor; 0
// for an immediate), and those of a word MulHU
struct TargetCost {
  virtual u32 constCost(i64 v) const { return 1; }
  virtual u32 immCost(Op op, i64 v) const { return constCost(v); }
  virtual u32 mulHighCost() const { return 1; }
};

enum AbiExt : u8 { ABI_EXT_TYPE,
                   ABI_EXT_NONE,
                   ABI_EXT_SEXT32 };

struct AsmBlob {
  static constexpr bool relocatable = true;
  static constexpr bool zeroInit = true;
  Vec<u8> bytes;
  Vec<u32> outRegs, inRegs, clobRegs;
  Vec<u8> outTys;
  bool vol = false, clobMem = false, clobCC = false;
};

struct IRModule {
  Arena A;
  Vec<IRFunc*> funcs;
  Vec<Global> globals;
  Vec<AsmBlob> asms;
  u32 mainIdx = 0;
  bool hasMain = false;
  u8 size = 0;               // 1: -Os, 2: -Oz
  u8 level = 0;              // -O level
  bool contract = true;      // -ffp-contract=fast: a * b + c into fused multiply-adds (-O2)
  bool assoc = true;         // -fassociative-math: float sums reassociated (-O2)
  bool fast = false;         // -ffast-math: approximate division and square root (VC_FAPPROX)
  bool strictAlias = false;  // -fstrict-aliasing: TypeClass disambiguates (-O2)
  u32 wordBits = 64;         // IT_W width; wider integers are IT_I64 (and IT_I32 when 16)
  bool bigEndian = false;
  u8 abiExt = 0;  // AbiExt of the target
  // constant products of at most this many signed digits become shifts and
  // adds where multiplication is slow (IA-64: through the float unit)
  u8 mulDigits = 0;
  // likewise for constants that fit a signed immediate of mulImm bits
  // (PowerPC mulli, faster than its register form on some CPUs)
  u8 mulImmDigits = 0, mulImm = 0;
  // the CPU model's word latencies: divisions by constants stay where the
  // divide is faster; 0: no model
  u16 latAlu = 0, latShift = 0, latMul = 0, latDiv = 0, latFAdd = 0, latFMA = 0;
  // counts k where y + (x << k) is one instruction: products by 2^a + 2^b
  u64 shAdd = 0;
  // counts k where (x << k) - y is one instruction
  u64 shSub = 0;
  // the target's costs, null: TargetCost's defaults
  const TargetCost* cost = nullptr;
  bool ownHelpers = false;  // the target's runtime helpers (Target::helpers) replace the generic ones
  Vec<u8> reach;            // by function: reachable from the roots before the generic expansion
  // FT_PREFETCH: bytes ahead of an address stream, and the cache line
  u32 prefetchAhead = 0, prefetchLine = 0;
  u8 cloop = 0;                // CloopLimit bits of the target's count register
  u8 froundModes = 0x1f;       // FT_FROUND: the FRoundMode bits the target has
  bool halfFromDouble = true;  // FT_F16CVT: f64 to f16 in one rounding (else __truncdfhf2)
  bool excess = false;         // Target::excessFloat: a cast to the same float type is an FConv
  AddrModes addr;              // the target's address modes
  u8 cc = 0;                   // CallConv of the target
  u64 features = 0;            // Feature bits of the target
  VecUnit vec;                 // the target's vector unit (FT_VEC)
  bool debug = false;
  Vec<DbgType> dbgTypes;
  Vec<DbgGlobal> dbgGlobals;
  Vec<u8> escapes;                  // by global: its address may be in other hands (escapeAnalysis)
  Vec<CallSig> sigs;                // signatures of indirect calls
  const char* syscallFn = nullptr;  // Target::syscallFn
  const char* argsFn = nullptr;     // Target::argsFn
  bool pe = false;                  // Target::pe
  Vec<Sym> imports;                 // pe: the functions system calls name, "dll!function"
  i32 ehFrame = -1;                 // the global of the frame table (eh_frame()), -1 none
  bool regStack = false;            // IA-64 register stack or SPARC windows: Op::Bsp flushes them
  bool balance = false;             // sums as balanced trees (wide in-order issue)
  u8 unroll = 0;                    // runtime unrolling of small loops by up to this factor (--unroll)
  i8 mainCalled = -1;               // -1 unknown, 0 main never called/addressed, 1 called/addressed
};

inline bool isCmp(Op o) { return o >= Op::Eq && o <= Op::LeU; }
inline bool isCall(Op o) { return o == Op::Call || o == Op::CallInd; }
inline bool isFCmp(Op o) { return o >= Op::FEq && o <= Op::FLe; }
inline bool isMemWrite(Op o) { return o == Op::MemCopy || o == Op::MemSet; }
inline bool isMemOp(Op o) { return o == Op::MemCopy || o == Op::MemSet; }
inline bool wantMemOp(const IRModule& m, Op o, i64 constLen) {
  (void)o;
  if (!(m.features & FT_REP_MEM))
    return false;
  if (m.size)
    return true;
  if (m.level >= 2 && (m.features & (FT_ERMS | FT_FSRM)))
    return constLen >= 2048;
  return false;
}
static_assert((u32)Op::COUNT <= 128, "Op::COUNT exceeds 128-bit mask");
inline bool isPure(Op o) {
  constexpr auto m = [](u32 hi) constexpr -> u64 {
    auto b = [&](Op x) -> u64 {
      u32 v = (u32)x;
      return (v >> 6) == hi ? (1ull << (v & 63)) : 0ull;
    };
    return b(Op::Store) | b(Op::Call) | b(Op::CallInd) | b(Op::Syscall) |
           b(Op::Br) | b(Op::CondBr) | b(Op::Ret) | b(Op::DbgValue) |
           b(Op::Switch) | b(Op::JumpTable) | b(Op::CountSet) | b(Op::CountBr) |
           b(Op::VLen) | b(Op::VStore) | b(Op::VLoaded) | b(Op::Prefetch) |
           b(Op::BuildError) | b(Op::SlotEnd) | b(Op::Bsp) | b(Op::MemCopy) |
           b(Op::MemSet) | b(Op::Asm);
  };
  static constexpr u64 IMPURE[2] = {m(0), m(1)};
  u32 v = (u32)o;
  return !(IMPURE[v >> 6] & (1ull << (v & 63)));
}
inline bool isPure(Inst* i) { return isPure(i->op) && !i->vol && !((i->op == Op::Clz || i->op == Op::Ctz) && i->sign); }
const char* opName(Op o);
void addArg(Inst* i, Inst* a);
void removeUser(Inst* v, Inst* user);
void replaceAllUses(Inst* old, Inst* nw);
void clearDbg(Inst* u);
// a block of its own, after `after` in f's blocks (null: last), for the edges into b
// from its predecessors ks (ascending), in the place of the first: b's phis take their
// values from it, merged by phis there where they differ (LLVM's SplitBlockPredecessors)
Block* splitEdges(IRModule& M, IRFunc* f, Block* b, const Vec<u32>& ks, Block* after, const Loc& loc);
// counts changes of operands and uses (the helpers below), for irCleanup
extern u64 irEpoch;
// counts changes to memory ops, calls, or address expressions, for Opt::loads()
extern u64 memEpoch;
inline bool isMemOrAddrOp(Op o) {
  auto bit = [](Op x) constexpr -> u64 { return (u32)x < 64 ? 1ull << (u32)x : 0; };
  auto bitHi = [](Op x) constexpr -> u64 { return (u32)x >= 64 && (u32)x < 128 ? 1ull << ((u32)x - 64) : 0; };
  constexpr u64 lo = bit(Op::Load) | bit(Op::Store) | bit(Op::VLoad) | bit(Op::VStore) |
                     bit(Op::Call) | bit(Op::CallInd) | bit(Op::Syscall) | bit(Op::MemCopy) |
                     bit(Op::MemSet) | bit(Op::Asm) | bit(Op::Ret) | bit(Op::Slot) | bit(Op::Global) |
                     bit(Op::Add) | bit(Op::Sub) | bit(Op::Phi) | bit(Op::Select);
  constexpr u64 hi = bitHi(Op::Load) | bitHi(Op::Store) | bitHi(Op::VLoad) | bitHi(Op::VStore) |
                     bitHi(Op::Call) | bitHi(Op::CallInd) | bitHi(Op::Syscall) | bitHi(Op::MemCopy) |
                     bitHi(Op::MemSet) | bitHi(Op::Asm) | bitHi(Op::Ret) | bitHi(Op::Slot) | bitHi(Op::Global) |
                     bitHi(Op::Add) | bitHi(Op::Sub) | bitHi(Op::Phi) | bitHi(Op::Select);
  u32 k = (u32)o;
  return k < 64 ? ((lo >> k) & 1) != 0 : k < 128 ? ((hi >> (k - 64)) & 1) != 0
                                                 : false;
}
u32 markReachable(IRFunc* f);
void irCleanup(IRFunc* f, bool cyclicDce = true);
// unreachable blocks lose their edges out (also cycles of them), so walks
// over predecessors see only reachable blocks
void cutUnreachable(IRFunc* f);
// whether the address of x (a Slot, Global or Arg) may reach other code: all
// values derived from it by adding integers must be addresses of loads and
// stores into it, or compared; with uses, the escaping uses are collected instead
bool addressEscapes(Inst* x, Vec<Inst*>* uses = nullptr);
// IRModule::escapes for every global: exported ones of an object (other
// code can take their address) and those whose address escapes anywhere
void escapeAnalysis(IRModule& m, bool program);
// memory disambiguation (the optimizer, memory operands of instruction
// selection): the stack slot or global an address points into (null if
// unknown); the address without its constant terms, which go to off
Inst* addrObject(Inst* a);
Inst* addrBase(Inst* a, i64& off);
bool addrRange(Inst* a, u32 sz, Inst*& base, i64& lo, i64& hi);
bool readOnlyObject(const IRModule& m, Inst* obj);
// whether accesses of type classes a and b may overlap: always without
// strict aliasing, else when one is TC_ANY or both are the same
inline bool classesAlias(const IRModule& M, u8 a, u8 b) {
  if (a == TC_RO || b == TC_RO)
    return false;
  return !M.strictAlias || !a || !b || a == b;
}
// whether a store of n bytes at s (0: unknown) may write the bytes a load
// of m bytes at l reads; priv(obj): no address of unknown origin reaches obj;
// accesses of classes cs and cl overlap where their addresses do not tell
bool mayAliasImpl(const IRModule& M, Inst* s, u32 n, Inst* l, u32 m, bool (*priv)(Inst*, void*), void* ctx, u8 cs, u8 cl);
template <class P>
bool mayAlias(const IRModule& M, Inst* s, u32 n, Inst* l, u32 m, P priv, u8 cs = TC_ANY, u8 cl = TC_ANY) {
  return mayAliasImpl(M, s, n, l, m, [](Inst* o, void* c) { return (*static_cast<P*>(c))(o); }, &priv, cs, cl);
}
// block ids become positions; ensures f->rpo, f->domOrder, f->domIdom are fresh
void ensureDominators(IRFunc* f);
// block ids become positions; rpo in reverse postorder, order[id] its
// position there (-1 unreachable), idom[id] the immediate dominator
void dominatorTree(IRFunc* f, Vec<Block*>& rpo, Vec<i32>& order, Vec<i32>& idom);
// whether block a dominates block b (after dominatorTree)
bool irDominates(const Vec<i32>& idom, Block* a, Block* b);
// natural loop of back edge latch -> header: marks members in `in`, and if
// body is given fills it in rpo order (if rpo is provided) or reverse walk order
void irLoopBody(IRFunc* f, Block* header, Block* latch, Vec<u8>& in, Vec<Block*>* body = nullptr, const Vec<Block*>* rpo = nullptr);
// common structure of a counted loop's header, preheader, latch, exit and counter
struct CountedLoop {
  Block *H = nullptr, *P = nullptr, *L = nullptr, *X = nullptr;
  u32 pk = 0, lk = 0;
  Inst *iv = nullptr, *inc = nullptr, *bound = nullptr, *cmp = nullptr;
  Inst* init = nullptr;
  Inst* down = nullptr;
  i64 step = 0;
  Op lt = Op::LtS;
  bool cont = true;
};
// splits H's predecessors into latches (dominated by H) and a single preheader P
bool irMatchLoopHeader(Block* H, const Vec<i32>& domOrder, const Vec<i32>& domIdom, Block*& P, u32& pk, Vec<Block*>& latches);
// matches a single-latch loop header (and single preheader when required)
bool irMatchSingleLatch(Block* H, const Vec<i32>& domOrder, const Vec<i32>& domIdom, CountedLoop& cl, bool singlePreheader = true);
// matches a latch-tested counter: i += s < n, !(n <= i += s), or countdown 0 < i -= 1
bool irMatchLatchCounter(CountedLoop& cl, bool allowDown = true);
// matches a header-tested loop: CondBr(iv < n, body, X) with word Phi iv in H
bool irMatchHeaderTest(Block* H, CountedLoop& cl, bool allowNarrowCmp = false);
// locates the unique latch edge cl.L -> cl.H, setting lk, P/pk/init (if 2 preds) and inc
bool irFindLatchEdge(CountedLoop& cl);
// matches inc = Add(iv, Const step) at word width
bool irMatchConstStep(Inst* inc, Inst* iv, i64& step);
// marks i dead and detaches it from its operands' user lists
void killInst(Inst* i);
// the reachable blocks in reverse postorder, block ids unchanged
const Vec<Block*>& irRPO(IRFunc* f);
void reversePostorder(IRFunc* f, Vec<Block*>& rpo);
// the integer registers a loop (its blocks marked in by id) takes
i32 loopValues(IRFunc* f, const Vec<u8>& in, bool indexed = false, bool liveThrough = true);
// removes one CFG edge and the matching phi operands
void removeEdge(IRFunc* f, Block* from, Block* to);
// moves one edge p -> from to p -> to at the same successor position (a
// Switch keeps its order); from loses the edge's phi operands, to's phis
// are the caller's
void moveEdge(IRFunc* f, Block* p, Block* from, Block* to);
// the target of terminator t when its condition (Switch: value) is v
Block* decided(Inst* t, i64 v);
// Switch terminators become compare trees and jump tables (comp/switch.cc)
void lowerSwitches(IRModule& m, IRFunc* f);
void optimize(IRModule& m, IRFunc* f, u32 level);
// inlines calls bottom-up over the call graph (-O1); program: no exported
// functions besides main, a function called once is inlined at any size
void inlineCalls(IRModule& m, bool program, bool release = true);
// in-out pointer parameters of private functions as values and results
void promoteArgs(IRModule& m, u32 firstNew);
// the functions only marks (all without it)
void irPrint(IRModule& m, FILE* out, const Vec<u8>* only = nullptr);
// verifies SSA invariants on f (fatals on violation)
void irVerify(const IRModule& m, IRFunc* f, const char* stage);
void legalize(IRModule& m, IRFunc* f);
// element-wise loops to scalable vector loops (-O1, FT_VEC)
bool vectorize(IRModule& m, IRFunc* f);
bool slpVectorize(IRModule& m, IRFunc* f);
// small counted loops of unknown trip counts unrolled with a remainder loop (comp/unroll.cc)
bool unrollRuntime(IRModule& m, IRFunc* f);
// a loop unrolled by hand at header loop (comp/reroll.cc): its rolled copy at
// head, entered from guard where it runs the same steps; unreroll removes it
struct Rerolled {
  Block *head, *guard, *loop;
  u32 copies;
};
bool reroll(IRModule& m, IRFunc* f, Block* h, Rerolled& out);
void unreroll(IRFunc* f, Rerolled& r);
// replaces operations the target lacks with generic sequences or helper calls
void expand(IRModule& m, IRFunc* f);
// binary16 operations the target lacks: in f32, rounded back (comp/half.cc)
void expandHalf(IRModule& m, IRFunc* f);
// IEEE 754 soft-float lowering for targets without an FPU (comp/softfp.cc)
void lowerSoftFloat(IRModule& m, IRFunc* f);
// whether the generic expansion may turn i into a call of a runtime helper
bool expandCalls(const IRModule& m, const Inst* i);
void tidyExpanded(IRModule& m, IRFunc* f, u32 level);
void splitCriticalEdges(IRModule& m, IRFunc* f);
// constants of masks and sums replaced by cheaper ones with the bits that
// matter (-O1: the users' demanded bits, a mask's operand's known zeros)
void shrinkConstants(IRModule& m, IRFunc* f);
// add with carry and subtract with borrow from the carries of wide sums (FT_CARRY)
void formCarries(IRModule& m, IRFunc* f);
// slots of disjoint lifetimes share memory, SlotEnd markers go (end of -O1);
// emptied marks the blocks that lost some (by id), true if any
bool colorSlots(IRFunc* f, Vec<u8>& emptied);
// a Bswap the target performs within a load or within its stores
bool swapLoad(Inst* bswap);
bool swapStores(Inst* bswap);

struct Module;
void lowerModule(Module& m, IRModule& M);
