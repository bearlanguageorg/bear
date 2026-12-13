// rivr - machine IR, object model and target interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "ir.h"

// registers < VREG0 are physical, above are virtual
const u32 NPHYS = 256;
const u32 VREG0 = NPHYS;
inline bool isVreg(u32 r) { return r >= VREG0; }

struct RegSet {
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
enum DbgKind : u8 { DK_NONE,
                    DK_REG,
                    DK_SPILL,
                    DK_CONST,
                    DK_FCONST,
                    DK_SLOTADDR,
                    DK_GLOBAL,
                    DK_FUNC };

// call frame information recorded by finalize for .debug_frame
enum CfiFlag : u8 {
  CFI_DEF = 1u << 0,       // after: CFA = SP + coff
  CFI_SAVE = 1u << 1,      // after: creg saved at CFA + coff
  CFI_RESTORE = 1u << 2,   // after: creg holds its value again
  CFI_REMEMBER = 1u << 3,  // before: the state of the function body, an epilogue starts
  CFI_RESTATE = 1u << 4,   // after: back to the remembered body state
  CFI_WINDOW = 1u << 5,    // after: SPARC save, CFA = creg + its offset, the window saved, RA in coff
  CFI_REG = 1u << 6,       // after: creg in register coff (IA-64: b0 and ar.pfs in stacked registers)
};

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

static constexpr u32 DBG_PIECES = 2;
inline u32 dbgKind(u32 aux, u32 k) { return (aux >> (4 * k)) & 15; }
inline u32 dbgPieces(u32 aux) { return (aux >> 8) & 3; }
inline u32 dbgKind(const MInst& m, u32 k) { return dbgKind(m.aux, k); }
inline u32 dbgPieces(const MInst& m) { return dbgPieces(m.aux); }
inline void setDbgKind(MInst& m, u32 k, u32 kind) { m.aux = (m.aux & ~(15u << (4 * k))) | kind << (4 * k); }

struct CfiEvent {
  u32 off;
  u8 kind;
  u16 reg;
  i32 val;
};
// a block's place to a shrink-wrapped frame: outside it, its save point,
// inside (the body's CFI state), unreachable
enum FrameAt : u8 { FA_OUT,
                    FA_SAVE,
                    FA_IN,
                    FA_NONE };

struct MBlock {
  static constexpr bool relocatable = true;
  Vec<MInst> insts;
  Vec<u32> succs;
  Vec<double> weight;  // each successor edge's estimated frequency (Block::weight), empty: unknown
  bool rem = false;    // a remainder loop's block (Block::rem): its head is not aligned
};

// taken: its address is a value (else only frame accesses reach it)
struct MSlot {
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
  u32 newVreg(u8 cls) {
    vclass.push(cls);
    return nvregs++;
  }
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
};

// relocation kinds are target specific, interpreted by Target::applyReloc
enum SymKind : u8 { SYM_NONE,
                    SYM_BLOCK,
                    SYM_FUNC,
                    SYM_DATA };
// RS_FDESC: the function descriptor of a function (IA-64 function values);
// RS_LAYOUT: an address of the image's layout, LayoutSym (startup code);
// RS_IMPORT: the address word of an imported function (Obj::imports)
enum RelocSym : u8 { RS_FUNC,
                     RS_DATA,
                     RS_FDESC,
                     RS_LAYOUT,
                     RS_IMPORT };
// the load address of the data image in the code memory (Harvard targets),
// the start of the data, of the zeroed data and its end; LS_GP: the gp of
// position-independent code (DT_PLTGOT, ppc64's TOC pointer), the start of the text
enum LayoutSym : u32 { LS_LOAD,
                       LS_DATA,
                       LS_BSS,
                       LS_END,
                       LS_GP };

struct Reloc {
  u32 off;
  u16 kind;
  u8 skind;
  u32 sym;
  i64 addend;
};

// an ELF relocation for a Reloc: the addend adds to the Reloc addend and
// the referenced function or data; atLabel refers to a local label at the
// Reloc offset instead (the low part of a RISC-V PC-relative pair)
struct ElfReloc {
  u32 off;
  u32 type;
  i64 addend;
  bool atLabel;
};

// debug info: a line table row and a call frame event, at text offsets
struct LineRow {
  u32 off, file, line;
};
// text covered by the code of an inline site (IRFunc::sites, 1-based)
struct SiteRange {
  u32 site, start, end;
};
// a variable location over [start, end): per piece a DbgKind and its register
// (DWARF number), frame base offset, constant or global index
struct VarRange {
  u32 var, start, end;
  u8 pieces;
  u8 kind[DBG_PIECES];
  u32 reg[DBG_PIECES];
  i64 val[DBG_PIECES];
};

struct ObjFunc {
  static constexpr bool relocatable = true;
  Sym name = 0;
  u32 off = 0, size = 0;
  bool emitted = false;
  bool local = false;  // not exported from an object, like built-in helpers
  u8 other = 0;        // ELF st_other bits beyond the visibility (ELFv2: the local entry point)
  u32 line = 0, file = 0;
  Vec<CfiEvent> cfi;
  Vec<VarRange> vars;
  Vec<SiteRange> sites;
  Vec<i64> slotFb;  // frame base offset of each stack slot
};

// an address word in a data section (Global::Sect) at off
struct DataReloc {
  u8 sect;
  u64 off;
  u8 skind;
  u32 sym;
  i64 addend;
};

struct Obj {
  Vec<u8> text;
  Vec<u32> literalWords;  // offsets of inline data words for ELF mapping symbols
  Vec<Reloc> relocs;
  Vec<DataReloc> dataRelocs;
  Vec<ObjFunc> funcs;
  // PE: the imported functions (IRModule::imports and the start code's),
  // the offset of each one's word in the import address table
  Vec<Sym> imports;
  Vec<u32> iatSlot;
  // i386: the bytes of arguments each one's calls pass, -1 no call, -2 not all the same
  Vec<i32> importArgs;
  u32 startOff = 0, startSize = 0, textAlign = 64;
  // PE: the start code's call frame
  Vec<CfiEvent> startCfi;
  Vec<u8> rodata, data;  // read-only and writable data
  Vec<u8> relro;         // read-only data with addresses, after rodata
  u64 bss = 0;           // zeroed bytes after the writable data
  // per global: Global::Sect, offset in that section, size, exported
  Vec<u8> dataSec;
  Vec<u64> dataOff, dataSize;
  Vec<u8> dataExport;
  Vec<Sym> dataName;
  Vec<LineRow> lines;
  Vec<i64> fdesc;                // per function: its descriptor in relro, -1 none
  i32 got = -1;                  // Target::mipsDynamic: the global of the GOT's reserved words, its entries after
  i64 ehSyms = -1;               // relro offset of the frame table's word of the symbols' image, -1 none
  const IRModule* ir = nullptr;  // debug descriptions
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

struct Target : TargetCost {
  const char* name = "";
  u16 elfMachine = 0;
  u32 elfFlags = 0;
  u64 pageSize = 4096;
  bool bigEndian = false;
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
  // --- identity and ABI ---
  bool is64 = true;     // ELF class and pointer size
  bool word16 = false;  // words and pointers of 16 bits (AVR), in an ELF32
  u32 wordBits() const { return word16 ? 16 : is64 ? 64
                                                   : 32; }
  // --- DWARF call frame ---
  // DWARF call frame description: stack pointer and return address columns,
  // CFA = SP + cfaEntry at entry; x86 keeps the return address at CFA - 8
  u32 dwarfSP = 0, dwarfRA = 0;
  i32 cfaEntry = 0;
  bool raOnStack = false;
  // the stack grows upward (PA-RISC): the prologue adds the frame to SP
  bool stackUp = false;
  // --- ELF, relocations and linking ---
  u64 baseAddr = 0x10000;
  // where the image loads, for absolute address forms: the executable's
  // base, objects at the system linker's (baseAddr), the JIT anywhere (~0)
  u64 loadAddr = ~0ull;
  u32 elfAbs32 = 0, elfAbsWord = 0;  // data relocations of debug sections
  const char* codeMap = nullptr;     // a mapping symbol at the text start (ARM: $a, AAELF 5.5.5)
  bool elfRel = false;               // objects carry REL relocations, the addends in the fields (i386, ARM)
  // a REL relocation of type at p: its addend into the field (default: the size bytes)
  virtual void relAddend(u32 type, u8* p, i64 addend, u32 size) { setN(p, (u64)addend, size, bigEndian); }
  // function values are descriptors (entry, gp), in data by elfFptrWord
  bool funcDesc = false;
  bool regStack = false;  // registers to flush for an unwinder (IA-64 stack, SPARC windows): register_stack()
  u32 elfFptrWord = 0;
  u32 fdescEntry = 0;  // offset of (entry, gp) in a descriptor (PA-RISC 64-bit: 16)
  u8 elfOsabi = 0;     // EI_OSABI (PA-RISC: ELFOSABI_GNU, which BFD needs to tell Linux from HP-UX)
  // shared objects: R_*_RELATIVE, 0 where the code is not position
  // independent yet; pic asks for position-independent code where the
  // target's is not always (i386)
  u32 elfRelative = 0;
  bool pic = false;
  bool dynRel = false;  // shared objects carry REL relocations (ARM; i386 by elfRel)
  u32 elfDynWord = 0;   // their symbolic word relocation where it is not elfAbsWord
  u8 hashEnt = 4;       // DT_HASH entry bytes (Alpha: 8, as BFD and glibc)
  bool dynGp = false;   // DT_PLTGOT: the gp (LS_GP) of descriptors the loader makes (IA-64, PA-RISC)
  // relocations by the load address are elfRelative against a local section
  // symbol of the text (hppa64: BFD's __text_seg), not without a symbol
  bool relSegSym = false;
  bool picObjects = true;  // --pic objects (-c) can express the PIC code (IA-64's descriptors cannot yet)
  bool object = false;     // the output is a relocatable object (-c)
  bool macho = false;      // Mach-O output and Darwin ABI/syscalls (macOS)
  bool pe = false;         // PE output, system calls are calls of imported DLL functions (Windows)
  bool peGui = false;      // a windowed program: Windows gives it no console (-mwindows)
  // Windows: the image's manifest in place of the default (--win-manifest; empty: none), an icon file's bytes (--win-icon)
  bool peOwnManifest = false;
  std::string_view peManifest, peIcon;
  const char* gpSym = nullptr;  // objects: the linker's symbol of LS_GP (ppc64: .TOC.)
  // the MIPS dynamic ABI: a GOT (Obj::got) of two reserved words and one
  // global entry per exported data symbol, which the loader fills, DT_MIPS_*
  // entries, no DT_RELCOUNT (glibc ignores MIPS relative relocations by it)
  bool mipsDynamic = false;
  u32 elfFlagsShared = 0;           // e_flags of shared objects beyond elfFlags (MIPS: PIC, CPIC)
  const char* startSym = "_start";  // the entry point symbol (objects: weak)
  const char* symPrefix = "";       // before the names of functions, data and the entry (GNU C's for bfin-elf: _)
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
  u32 maxAlign = 0;                         // the C ABI's largest scalar alignment (m68k 2), 0: their size
  bool fpu = true;                          // floating point (without: float operations are an error)
  bool softFloat = false;                   // lower f32/f64 to integer soft-float helpers before legalize
  // Harvard targets: the data runs at this address, its image loads into
  // the code memory after the text (0: one address space)
  u64 dataVA = 0;
  // freestanding targets: system calls are calls of this runtime function
  const char* syscallFn = nullptr;
  // pe: the runtime function the start code calls for main's arguments, the
  // address of argc with argv's words after it
  const char* argsFn = nullptr;
  // --- register file and codegen hooks ---
  RegInfo ri;
  virtual ~Target() {}
  // enables an optional ISA extension by name ("all" for every one), with
  // the features it brings; false if the target has no such extension
  virtual bool enableExt(std::string_view name) { return false; }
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
  virtual void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) = 0;
  // ELF relocations of r in a relocatable object, see ElfReloc
  virtual void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) = 0;
  // the COFF relocation type of r in an object; its field holds the addend
  // (changed here by what the type implies)
  virtual u16 coffReloc(const Reloc& r, i64& addend) { return 0; }
  // r_info of a relocation to symbol sym (MIPS64 little endian differs)
  virtual u64 elfRelInfo(u32 sym, u32 type) { return is64 ? (u64)sym << 32 | type : sym << 8 | (type & 0xff); }
  // an address word in data of address S (AVR: functions as word addresses)
  virtual u64 addrWord(u64 S, u8 skind) { return S; }
  virtual const char* opName(u16 op) = 0;
  // r's name, written into buf of REG_NAME_SIZE bytes where it is not constant
  virtual const char* regName(u32 r, char* buf) = 0;
  // physical register matching name n (with or without leading %/$), ~0u if none
  u32 regByName(std::string_view n) const;
  virtual u8 symKind(u16 op) = 0;
  virtual u32 dwarfReg(u32 r) = 0;
};

inline void instOperands(Target& T, const MFunc& f, const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  if (m.op == OP_ASM) {
    clobber = false;
    const AsmBlob& b = (*f.asms)[m.sym];
    for (u32 r : b.inRegs)
      uses.push(r);
    for (u32 r : b.outRegs)
      defs.push(r);
    for (u32 r : b.clobRegs)
      defs.push(r);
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
Target* targetByName(const std::string& name);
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
