// rivr - object model, relocations, debug metadata and object target interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "ir.h"

static constexpr u32 DBG_PIECES = 2;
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

struct CfiEvent {
  u32 off;
  u8 kind;
  u16 reg;
  i32 val;
};

// relocation kinds are target specific, interpreted by ObjTarget::applyReloc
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
  static constexpr bool zeroInit = true;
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
  i32 got = -1;                  // ObjTarget::mipsDynamic: the global of the GOT's reserved words, its entries after
  i64 ehSyms = -1;               // relro offset of the frame table's word of the symbols' image, -1 none
  const IRModule* ir = nullptr;  // debug descriptions
};

// Object-format, relocation, DWARF and linking view of a target (inherited by Target).
struct ObjTarget {
  const char* name = "";
  u16 elfMachine = 0;
  u32 elfFlags = 0;
  u64 pageSize = 4096;
  bool bigEndian = false;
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
  u32 maxAlign = 0;                 // the C ABI's largest scalar alignment (m68k 2), 0: their size
  // Harvard targets: the data runs at this address, its image loads into
  // the code memory after the text (0: one address space)
  u64 dataVA = 0;

  virtual ~ObjTarget() {}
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
  virtual u32 dwarfReg(u32 r) = 0;
};

void putWords(Vec<u8>& buf, const u32* w, u32 n, bool be = false);
template <u32 N>
inline void putWords(Vec<u8>& buf, const u32 (&w)[N], bool be = false) {
  putWords(buf, w, N, be);
}
