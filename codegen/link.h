// rivr - placement and relocation of compiled code, shared by the static
// executable writer and the JIT
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/obj.h"

// addresses of the code, the read-only data following it (relocated data
// last), the writable data on the next page and the zeroed data after that
// (Harvard targets: the data from roVA in its own address space, its image
// loaded at loadVA after the text)
struct Layout {
  u64 textVA = 0, roVA = 0, relroVA = 0, dataVA = 0, bssVA = 0, loadVA = 0;
  u64 iatVA = 0;  // PE: the import address table
};

// bytes of read-only data, the relocated ones included
inline u64 roBytes(const Obj& o) { return o.relro.n ? alignUp(o.rodata.n, 16) + o.relro.n : o.rodata.n; }
Layout layoutAt(const Obj& o, u64 textVA, u64 page);
Layout harvardLayout(const Obj& o, u64 textVA, u64 dataVA, u32 align);
inline u64 layoutAddr(const Obj& o, const Layout& L, u32 sym) {
  return sym == LS_LOAD ? L.loadVA : sym == LS_DATA ? L.roVA
                                 : sym == LS_BSS    ? L.bssVA
                                 : sym == LS_GP     ? L.textVA
                                                    : L.bssVA + o.bss;
}
inline u64 funcAddr(const Obj& o, const Layout& L, u32 idx) { return L.textVA + o.funcs[idx].off; }
inline u64 sectAddr(const Layout& L, u8 sect) {
  return sect == Global::RODATA ? L.roVA : sect == Global::DATA ? L.dataVA
                                       : sect == Global::RELRO  ? L.relroVA
                                                                : L.bssVA;
}
inline u64 dataAddr(const Obj& o, const Layout& L, u32 g) { return sectAddr(L, o.dataSec[g]) + o.dataOff[g]; }
inline u64 symAddr(const Obj& o, const Layout& L, u8 skind, u32 sym) {
  return skind == RS_FUNC ? funcAddr(o, L, sym) : skind == RS_FDESC ? L.relroVA + (u64)o.fdesc[sym]
                                              : skind == RS_LAYOUT  ? layoutAddr(o, L, sym)
                                              : skind == RS_IMPORT  ? L.iatVA + o.iatSlot[sym]
                                                                    : dataAddr(o, L, sym);
}
// resolves all relocations of o for the layout
void link(Obj& o, ObjTarget& T, const Layout& L);
bool writeFile(const char* path, const Vec<u8>& img, bool exec);
void putULEB(Vec<u8>& b, u64 v);
void mergeRodata(const Obj& o, Vec<u8>& ro, u64 relroOff);
u32 putSymName(Vec<u8>& tab, const ObjTarget& T, const char* s);

// a linked ELF image: executable with its _start stub, or a symbol file of
// JIT code at its run time addresses
void buildElf(Vec<u8>& img, Obj& o, ObjTarget& T, const Layout& L, bool debug);
bool writeElfExec(const char* path, Obj& o, ObjTarget& T, u64 base, bool debug);
// a relocatable object of unlinked code, with RELA relocations
void buildElfObject(Vec<u8>& img, Obj& o, ObjTarget& T, bool debug);
bool writeElfObject(const char* path, Obj& o, ObjTarget& T, bool debug);
// a shared object of position-independent code (ObjTarget::elfRelative), DT_SONAME soname if not null
void buildElfShared(Vec<u8>& img, Obj& o, ObjTarget& T, const char* soname, bool debug);
bool writeElfShared(const char* path, Obj& o, ObjTarget& T, const char* soname, bool debug);

// Mach-O 64-bit output for macOS (arm64-macos): PIE executable with ad-hoc
// code signature, relocatable object, and shared library (.dylib)
bool writeMachoExec(const char* path, Obj& o, ObjTarget& T, u64 base, bool debug);
bool writeMachoObject(const char* path, Obj& o, ObjTarget& T, bool debug);
bool writeMachoShared(const char* path, Obj& o, ObjTarget& T, const char* soname, bool debug);

// PE32+ or PE32 executable for Windows (x86-64-windows, i386-windows): fixed base, an import
// table of the functions the system calls name
// fixed: at base only (--image-base), else the loader may move the image
bool writePeExec(const char* path, Obj& o, ObjTarget& T, u64 base, bool debug, bool fixed);
// a DLL (-shared): the exported functions and data by name
bool writePeShared(const char* path, Obj& o, ObjTarget& T, bool debug);
// a COFF object of unlinked code for the system linker (link.exe, lld-link)
bool writePeObject(const char* path, Obj& o, ObjTarget& T, bool debug);
// x86-64: the unwind infos at rva and the function table of the code at
// textRva; chains: where the infos hold a table entry of their own (an
// object's relocations)
void buildUnwind(Vec<u8>& infos, Vec<u8>& table, const Obj& o, u32 textRva, u32 rva, Vec<u32>* chains = nullptr);
const u32 PE_FUNCTION = 12;  // bytes of a function table entry (RUNTIME_FUNCTION)
