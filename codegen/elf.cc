// rivr - ELF writer, ELF32/ELF64 in either byte order: static executables,
// JIT symbol files and relocatable objects share sections and symbols
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/link.h"
#include "codegen/dwarf.h"
#include <sys/stat.h>

namespace {

enum { ET_REL = 1,
       ET_EXEC = 2,
       ET_DYN = 3 };
enum { PT_LOAD = 1,
       PT_DYNAMIC = 2,
       PT_GNU_STACK = 0x6474e551,
       PT_GNU_RELRO = 0x6474e552 };
enum { PF_X = 1,
       PF_W = 2,
       PF_R = 4 };
enum { SHT_PROGBITS = 1,
       SHT_SYMTAB = 2,
       SHT_STRTAB = 3,
       SHT_RELA = 4,
       SHT_HASH = 5,
       SHT_DYNAMIC = 6,
       SHT_NOBITS = 8,
       SHT_REL = 9,
       SHT_DYNSYM = 11 };
enum { SHF_WRITE = 1,
       SHF_ALLOC = 2,
       SHF_EXECINSTR = 4,
       SHF_INFO_LINK = 0x40 };
enum { STB_LOCAL = 0,
       STB_GLOBAL = 1,
       STB_WEAK = 2 };
enum { STT_NOTYPE = 0,
       STT_OBJECT = 1,
       STT_FUNC = 2,
       STT_SECTION = 3 };
enum { STV_DEFAULT = 0,
       STV_PROTECTED = 3 };
enum { DT_NULL = 0,
       DT_HASH = 4,
       DT_STRTAB = 5,
       DT_SYMTAB = 6,
       DT_RELA = 7,
       DT_RELASZ = 8,
       DT_RELAENT = 9,
       DT_STRSZ = 10,
       DT_SYMENT = 11,
       DT_PLTGOT = 3,
       DT_SONAME = 14,
       DT_REL = 17,
       DT_RELSZ = 18,
       DT_RELENT = 19,
       DT_RELACOUNT = 0x6ffffff9,
       DT_RELCOUNT = 0x6ffffffa };
// the MIPS dynamic section entries (SVR4 MIPS ABI supplement, "Dynamic Section")
enum { DT_MIPS_RLD_VERSION = 0x70000001,
       DT_MIPS_FLAGS = 0x70000005,
       DT_MIPS_BASE_ADDRESS = 0x70000006,
       DT_MIPS_LOCAL_GOTNO = 0x7000000a,
       DT_MIPS_SYMTABNO = 0x70000011,
       DT_MIPS_GOTSYM = 0x70000013,
       RHF_NOTPOT = 2 };

// fields in target byte order; addresses, offsets and sizes are word sized
struct Out {
  Vec<u8> b;
  bool be, is64;
  RIVR_NOINLINE void u8_(u64 v) { b.push((u8)v); }
  RIVR_NOINLINE void u16_(u64 v) { putN(b, v, 2, be); }
  RIVR_NOINLINE void u32_(u64 v) { putN(b, v, 4, be); }
  RIVR_NOINLINE void word(u64 v) { putN(b, v, is64 ? 8 : 4, be); }
};

struct Sec {
  u32 name, type;
  u64 flags, addr, off, size;
  u32 link, info;
  u64 align, entsize;
  const Vec<u8>* data;  // nullptr: no file contents
  bool fixed;           // loaded at off, the others follow in order
};
struct Sym {
  u32 name;
  u8 info;
  u16 shndx;
  u64 value, size;
  u8 other = 0;
};
typedef Sym ElfSym;  // outside the namespace, Sym is an interned string
// mem: memory size above size; pa: the load address where it differs (Harvard)
struct Seg {
  u32 type, flags;
  u64 off, va, size, mem = 0, pa = ~0ull;
};

// sections and symbols of one ELF file; locals precede globals in .symtab
struct ElfFile {
  ObjTarget& T;
  bool be, is64;
  Vec<Sec> secs;
  Vec<u8> shstr, str;
  Vec<Sym> locals, globals;
  Vec<Vec<u8>> owned;  // generated section contents

  RIVR_NOINLINE explicit ElfFile(ObjTarget& t) : T(t), be(t.bigEndian), is64(t.is64) {
    shstr.push((u8)0);
    str.push((u8)0);
    secs.push(Sec{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, nullptr, false});
  }
  RIVR_NOINLINE u16 section(const char* name, u32 type, u64 flags, u64 addr, u64 size, u64 align, const Vec<u8>* data) {
    secs.push(Sec{putZStr(shstr, name), type, flags, addr, 0, size, 0, 0, align, 0, data, false});
    return (u16)(secs.n - 1);
  }
  RIVR_NOINLINE u32 addCName(Vec<u8>& tab, const char* s) const {
    u32 o = tab.n;
    if (*s != '.' && *T.symPrefix)
      putStr(tab, T.symPrefix);
    putZStr(tab, s);
    return o;
  }
  RIVR_NOINLINE u32 local(const char* name, u8 type, u16 shndx, u64 value, u64 size, u8 other = 0) {
    locals.push(Sym{*name ? putZStr(str, name) : 0, (u8)(STB_LOCAL << 4 | type), shndx, value, size, other});
    return locals.n;
  }
  RIVR_NOINLINE u32 localC(const char* name, u8 type, u16 shndx, u64 value, u64 size, u8 other = 0) {
    locals.push(Sym{*name ? addCName(str, name) : 0, (u8)(STB_LOCAL << 4 | type), shndx, value, size, other});
    return locals.n;
  }
  // global symbol indices follow all locals, they are final after the last local
  RIVR_NOINLINE u32 global(const char* name, u8 bind, u8 type, u16 shndx, u64 value, u64 size, u8 other = STV_DEFAULT) {
    globals.push(Sym{putZStr(str, name), (u8)(bind << 4 | type), shndx, value, size, other});
    return globals.n - 1;
  }
  RIVR_NOINLINE u32 globalC(const char* name, u8 bind, u8 type, u16 shndx, u64 value, u64 size, u8 other = STV_DEFAULT) {
    globals.push(Sym{addCName(str, name), (u8)(bind << 4 | type), shndx, value, size, other});
    return globals.n - 1;
  }
  u32 globalIndex(u32 g) const { return 1 + locals.n + g; }

  RIVR_NOINLINE void symbol(Out& st, const Sym& s) {
    if (is64) {
      st.u32_(s.name);
      st.u8_(s.info);
      st.u8_(s.other);
      st.u16_(s.shndx);
      st.word(s.value);
      st.word(s.size);
    } else {
      st.u32_(s.name);
      st.word(s.value);
      st.word(s.size);
      st.u8_(s.info);
      st.u8_(s.other);
      st.u16_(s.shndx);
    }
  }
  // ELF64 keeps p_flags next to p_type, ELF32 after p_memsz
  RIVR_NOINLINE void phdr(Out& o, const Seg& s) {
    o.u32_(s.type);
    if (is64)
      o.u32_(s.flags);
    o.word(s.off);
    o.word(s.va);
    o.word(s.pa != ~0ull ? s.pa : s.va);
    o.word(s.size);
    o.word(s.mem > s.size ? s.mem : s.size);
    if (!is64)
      o.u32_(s.flags);
    o.word(s.type == PT_LOAD ? T.pageSize : 16);
  }

  RIVR_NOINLINE void finish(Vec<u8>& out, u16 type, u64 entry, const Vec<Seg>& segs) {
    u32 ehsize = is64 ? 64 : 52, phsize = is64 ? 56 : 32, shsize = is64 ? 64 : 40;
    Out st{Vec<u8>(), be, is64};
    symbol(st, Sym{0, 0, 0, 0, 0});
    for (Sym& s : locals)
      symbol(st, s);
    for (Sym& s : globals)
      symbol(st, s);
    u32 symIdx = secs.n;
    for (Sec& s : secs)
      if ((s.type == SHT_RELA || s.type == SHT_REL) && !s.link)
        s.link = symIdx;
    Sec& sy = secs[section(".symtab", SHT_SYMTAB, 0, 0, st.b.n, 8, &st.b)];
    sy.link = symIdx + 1;
    sy.info = 1 + locals.n;
    sy.entsize = is64 ? 24 : 16;
    section(".strtab", SHT_STRTAB, 0, 0, str.n, 1, &str);
    u32 nShs = putZStr(shstr, ".shstrtab");
    secs.push(Sec{nShs, SHT_STRTAB, 0, 0, 0, shstr.n, 0, 0, 1, 0, &shstr, false});

    Out img{Vec<u8>(), be, is64};
    const u8 ident[16] = {0x7f, 'E', 'L', 'F', (u8)(is64 ? 2 : 1), (u8)(be ? 2 : 1), 1, T.elfOsabi};
    appendBytes(img.b, ident, 16);
    img.u16_(type);
    img.u16_(T.elfMachine);
    img.u32_(1);
    img.word(entry);
    img.word(segs.n ? ehsize : 0);  // phoff
    u32 shoffPos = img.b.n;
    img.word(0);  // shoff, patched below
    img.u32_(T.elfFlags | (type == ET_DYN ? T.elfFlagsShared : 0));
    img.u16_(ehsize);
    img.u16_(segs.n ? phsize : 0);
    img.u16_(segs.n);
    img.u16_(shsize);
    img.u16_(secs.n);
    img.u16_(secs.n - 1);  // shstrndx
    for (const Seg& s : segs)
      phdr(img, s);
    for (Sec& s : secs) {
      if (!s.fixed || !s.data)
        continue;
      padTo(img.b, s.off);
      appendBytes(img.b, *s.data);
    }
    for (Sec& s : secs) {
      if (s.fixed || !s.type)
        continue;
      padTo(img.b, alignUp(img.b.n, s.align < 8 ? 8 : s.align));
      s.off = img.b.n;
      if (s.data)
        appendBytes(img.b, *s.data);
    }
    padTo(img.b, alignUp(img.b.n, 8));
    setN(&img.b[shoffPos], img.b.n, is64 ? 8 : 4, be);
    for (Sec& s : secs) {
      img.u32_(s.name);
      img.u32_(s.type);
      img.word(s.flags);
      img.word(s.addr);
      img.word(s.off);
      img.word(s.size);
      img.u32_(s.link);
      img.u32_(s.info);
      img.word(s.align);
      img.word(s.entsize);
    }
    out = std::move(img.b);
  }
};

// data objects and functions; built-in data and local functions are not exported
void addSymbols(ElfFile& e, const Obj& o, u16 textIdx, const u16* secIdx, u64 textVA, const Layout& L, Vec<u32>& funcSym,
                Vec<u32>& dataSym) {
  if (e.T.codeMap)
    e.local(e.T.codeMap, STT_NOTYPE, textIdx, textVA, 0);
  for (u32 off : o.literalWords) {
    e.local("$d", STT_NOTYPE, textIdx, textVA + off, 0);
    e.local(e.T.codeMap, STT_NOTYPE, textIdx, textVA + off + 4, 0);
  }
  dataSym.resize(o.dataOff.n);
  dataSym.fill(0);
  for (u32 g = 0; g < o.dataOff.n; g++)
    if (!o.dataExport[g] && o.dataSec[g] != Global::NONE)
      dataSym[g] = e.localC(S(o.dataName[g]), STT_OBJECT, secIdx[o.dataSec[g]], dataAddr(o, L, g), o.dataSize[g]);
  funcSym.resize(o.funcs.n);
  for (u32 i = 0; i < o.funcs.n; i++)
    if (o.funcs[i].emitted && o.funcs[i].local)
      funcSym[i] = e.localC(S(o.funcs[i].name), STT_FUNC, textIdx, textVA + o.funcs[i].off, o.funcs[i].size, o.funcs[i].other);
}

void addGlobals(ElfFile& e, const Obj& o, u16 textIdx, const u16* secIdx, u64 textVA, const Layout& L, u8 startBind,
                Vec<u32>& funcSym, Vec<u32>* dataSym, u8 funcOther = STV_DEFAULT) {
  if (o.startSize)
    e.globalC(e.T.startSym, startBind, STT_FUNC, textIdx, textVA + o.startOff, o.startSize);
  for (u32 g = 0; g < o.dataOff.n; g++)
    if (o.dataExport[g] && o.dataSec[g] != Global::NONE) {
      u32 s = e.globalC(S(o.dataName[g]), STB_GLOBAL, STT_OBJECT, secIdx[o.dataSec[g]], dataAddr(o, L, g), o.dataSize[g]);
      if (dataSym)
        (*dataSym)[g] = e.globalIndex(s);
    }
  for (u32 i = 0; i < o.funcs.n; i++)
    if (o.funcs[i].emitted && !o.funcs[i].local)
      funcSym[i] = e.globalIndex(e.globalC(S(o.funcs[i].name), STB_GLOBAL, STT_FUNC, textIdx,
                                           textVA + o.funcs[i].off, o.funcs[i].size, (u8)(funcOther | o.funcs[i].other)));
}

// one RELA entry: offset, symbol and type, addend; a REL entry instead
// keeps the addend in the size bytes at off of the section's data
void rela(Out& r, ObjTarget& T, u64 off, u32 sym, u32 type, i64 addend, Vec<u8>& sec, u32 size) {
  r.word(off);
  r.word(T.elfRelInfo(sym, type));
  if (T.elfRel)
    T.relAddend(type, &sec[off], addend, size);
  else
    r.word((u64)addend);
}

}  // namespace

// page-aligned file offsets for text, read-only and writable data
void buildElf(Vec<u8>& out, Obj& o, ObjTarget& T, const Layout& L, bool debug) {
  ElfFile e(T);
  u64 textOff = T.pageSize;
  u64 roOff = textOff + alignUp(o.text.n, T.pageSize);
  u64 dataOff = roOff + alignUp(roBytes(o), T.pageSize);
  // Harvard: the data image follows the text in the file as in the code memory
  if (T.dataVA) {
    textOff = 256;
    roOff = textOff + (L.loadVA - L.textVA);
    dataOff = roOff + (L.dataVA - L.roVA);
  }
  bool hasRo = roBytes(o) > 0, hasData = o.data.n || o.bss;
  Vec<DebugSection> dbg;
  if (debug)
    buildDwarf(o, T, L, dbg);

  u16 textIdx = e.section(".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, L.textVA, o.text.n, 64, &o.text);
  e.secs[textIdx].fixed = true;
  e.secs[textIdx].off = textOff;
  u16 secIdx[Global::NONE] = {};  // by Global::Sect
  if (o.rodata.n) {
    secIdx[Global::RODATA] = e.section(".rodata", SHT_PROGBITS, SHF_ALLOC, L.roVA, o.rodata.n, 16, &o.rodata);
    e.secs[secIdx[Global::RODATA]].fixed = true;
    e.secs[secIdx[Global::RODATA]].off = roOff;
  }
  // relocated by now, read-only after the rest
  if (o.relro.n) {
    secIdx[Global::RELRO] = e.section(".data.rel.ro", SHT_PROGBITS, SHF_ALLOC, L.relroVA, o.relro.n, 16, &o.relro);
    e.secs[secIdx[Global::RELRO]].fixed = true;
    e.secs[secIdx[Global::RELRO]].off = roOff + (L.relroVA - L.roVA);
  }
  if (o.data.n) {
    secIdx[Global::DATA] = e.section(".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, L.dataVA, o.data.n, 16, &o.data);
    e.secs[secIdx[Global::DATA]].fixed = true;
    e.secs[secIdx[Global::DATA]].off = dataOff;
  }
  if (o.bss) {
    secIdx[Global::BSS] = e.section(".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, L.bssVA, o.bss, 16, nullptr);
    e.secs[secIdx[Global::BSS]].fixed = true;
    e.secs[secIdx[Global::BSS]].off = dataOff + (L.bssVA - L.dataVA);
  }
  for (DebugSection& d : dbg)
    e.section(d.name, SHT_PROGBITS, 0, 0, d.data.n, 1, &d.data);
  Vec<u32> funcSym;
  Vec<u32> dataSym;
  addSymbols(e, o, textIdx, secIdx, L.textVA, L, funcSym, dataSym);
  addGlobals(e, o, textIdx, secIdx, L.textVA, L, STB_GLOBAL, funcSym, nullptr);

  Vec<Seg> segs;
  segs.push(Seg{PT_LOAD, PF_R | PF_X, textOff, L.textVA, o.text.n});
  if (T.dataVA) {
    u64 img = L.bssVA - L.roVA;
    if (img + o.bss)
      segs.push(Seg{PT_LOAD, PF_R | PF_W, roOff, L.roVA, img, img + o.bss, L.loadVA});
    e.finish(out, ET_EXEC, o.startSize ? L.textVA + o.startOff : 0, segs);
    return;
  }
  if (hasRo)
    segs.push(Seg{PT_LOAD, PF_R, roOff, L.roVA, roBytes(o)});
  // writable data and the zeroed rest in memory
  // without file bytes (only .bss) at offset 0, within the file and page aligned like dataVA
  if (hasData)
    segs.push(Seg{PT_LOAD, PF_R | PF_W, o.data.n ? dataOff : 0, L.dataVA, o.data.n, (L.bssVA - L.dataVA) + o.bss});
  segs.push(Seg{PT_GNU_STACK, PF_R | PF_W, 0, 0, 0});
  e.finish(out, ET_EXEC, o.startSize ? L.textVA + o.startOff : 0, segs);
}

// Unlinked code and data at address 0 with RELA relocations (REL ones where
// the target keeps the addends in the fields, written into the bytes as
// link() writes values; text fields of 4 bytes). Objects with
// main carry a weak _start, so they link standalone and a C runtime's wins.
void buildElfObject(Vec<u8>& out, Obj& o, ObjTarget& T, bool debug) {
  ElfFile e(T);
  Vec<DebugSection> dbg;
  Layout L0;
  if (debug)
    buildDwarf(o, T, L0, dbg);
  // the RELA addends carry the values: zero fields, as GNU ld's i860 adds them
  for (DebugSection& s : dbg)
    for (DwarfFix& f : s.fixes)
      setN(&s.data[f.off], 0, f.size, T.bigEndian);
  const char* rel = T.elfRel ? ".rel" : ".rela";
  // loop heads align within it (Emitter::loopAlign)
  u16 textIdx = e.section(".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, 0, o.text.n, o.textAlign, &o.text);
  u16 secIdx[Global::NONE] = {};  // by Global::Sect
  if (o.rodata.n)
    secIdx[Global::RODATA] = e.section(".rodata", SHT_PROGBITS, SHF_ALLOC, 0, o.rodata.n, 16, &o.rodata);
  if (o.data.n)
    secIdx[Global::DATA] = e.section(".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, 0, o.data.n, 16, &o.data);
  if (o.bss)
    secIdx[Global::BSS] = e.section(".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, 0, o.bss, 16, nullptr);
  // written by the dynamic linker of a position-independent program
  if (o.relro.n)
    secIdx[Global::RELRO] = e.section(".data.rel.ro", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, 0, o.relro.n, 16, &o.relro);
  u16 dbgIdx[DS_COUNT] = {};
  for (u32 k = 0; k < dbg.n; k++)
    dbgIdx[k] = e.section(dbg[k].name, SHT_PROGBITS, 0, 0, dbg[k].data.n, 1, &dbg[k].data);
  e.section(".note.GNU-stack", SHT_PROGBITS, 0, 0, 0, 1, nullptr);

  // section symbols are relocation bases, then labels, data and functions
  u32 textSym = e.local("", STT_SECTION, textIdx, 0, 0);
  u32 secSym[Global::NONE] = {};
  for (u32 k = 0; k < countof(secSym); k++)
    if (secIdx[k])
      secSym[k] = e.local("", STT_SECTION, secIdx[k], 0, 0);
  u32 dbgSym[DS_COUNT] = {};
  for (u32 k = 0; k < dbg.n; k++)
    dbgSym[k] = e.local("", STT_SECTION, dbgIdx[k], 0, 0);
  Vec<Vec<ElfReloc>> perReloc;
  Vec<u32> label;
  perReloc.resize(o.relocs.n);
  label.resize(o.relocs.n);
  for (u32 i = 0; i < o.relocs.n; i++) {
    T.elfRelocs(o.relocs[i], perReloc[i]);
    for (ElfReloc& x : perReloc[i])
      if (x.atLabel && !label[i]) {
        std::string name = ".Lpcrel_hi" + std::to_string(i);
        label[i] = e.local(name.c_str(), STT_NOTYPE, textIdx, o.relocs[i].off, 0);
      }
  }
  Vec<u32> funcSym;
  Vec<u32> dataSym;
  addSymbols(e, o, textIdx, secIdx, 0, L0, funcSym, dataSym);
  addGlobals(e, o, textIdx, secIdx, 0, L0, STB_WEAK, funcSym, &dataSym);
  // LS_GP is the linker's symbol (ppc64's .TOC.), undefined here
  u32 gpSym = 0;
  for (const Reloc& r : o.relocs)
    if (r.skind == RS_LAYOUT && !gpSym) {
      if (r.sym != LS_GP || !T.gpSym)
        fatal("internal: %s: a layout relocation in an object", T.name);
      gpSym = e.globalIndex(e.global(T.gpSym, STB_GLOBAL, STT_NOTYPE, 0, 0, 0));
    }

  auto relaSec = [&](const char* sfx, u16 target, Vec<u8>& data) {
    if (!data.n)
      return;
    u16 s = e.section((std::string(rel) + sfx).c_str(), T.elfRel ? SHT_REL : SHT_RELA, SHF_INFO_LINK, 0, data.n, e.is64 ? 8 : 4, &data);
    e.secs[s].info = target;
    e.secs[s].entsize = (e.is64 ? 8 : 4) * (T.elfRel ? 2 : 3);
  };
  enum { OWN_RELA_TEXT = 0,
         OWN_RELA_DBG = 1,
         OWN_RELA_DATA = 1 + DS_COUNT,
         OWN_OBJ_COUNT = OWN_RELA_DATA + 2 };
  e.owned.resize(OWN_OBJ_COUNT);  // sized up front, sections point into it
  Out rt{Vec<u8>(), e.be, e.is64};
  for (u32 i = 0; i < o.relocs.n; i++) {
    const Reloc& r = o.relocs[i];
    for (ElfReloc& x : perReloc[i]) {
      if (x.atLabel) {
        rela(rt, T, x.off, label[i], x.type, 0, o.text, 4);
        continue;
      }
      bool fn = r.skind != RS_DATA;
      // REL addends live in the instruction's field (ARM movw/movt: 16
      // bits): data by its own symbol, not its section's and offset
      bool own = !fn && T.elfRel && dataSym[r.sym];
      i64 a = r.addend + x.addend + (fn || own ? 0 : (i64)o.dataOff[r.sym]);
      u32 s = r.skind == RS_LAYOUT ? gpSym : fn ? funcSym[r.sym]
                                         : own  ? dataSym[r.sym]
                                                : secSym[o.dataSec[r.sym]];
      rela(rt, T, x.off, s, x.type, a, o.text, 4);
    }
  }
  e.owned[OWN_RELA_TEXT] = std::move(rt.b);
  relaSec(".text", textIdx, e.owned[OWN_RELA_TEXT]);
  // address words in data
  for (u32 k = 0; k < 2; k++) {
    u8 sect = k ? Global::RELRO : Global::DATA;
    Out rd{Vec<u8>(), e.be, e.is64};
    for (const DataReloc& r : o.dataRelocs) {
      if (r.sect != sect)
        continue;
      bool fn = r.skind != RS_DATA;
      u32 type = r.skind == RS_FDESC ? T.elfFptrWord : T.elfAbsWord;
      rela(rd, T, r.off, fn ? funcSym[r.sym] : secSym[o.dataSec[r.sym]], type, r.addend + (fn ? 0 : (i64)o.dataOff[r.sym]),
           k ? o.relro : o.data, T.wordBits() / 8);
    }
    e.owned[OWN_RELA_DATA + k] = std::move(rd.b);
    relaSec(k ? ".data.rel.ro" : ".data", secIdx[sect], e.owned[OWN_RELA_DATA + k]);
  }
  for (u32 k = 0; k < dbg.n; k++) {
    Out rd{Vec<u8>(), e.be, e.is64};
    for (DwarfFix& f : dbg[k].fixes) {
      u32 s = f.target == DS_TEXT ? textSym : f.target >= DS_RODATA ? secSym[f.target - DS_RODATA]
                                                                    : dbgSym[f.target];
      rela(rd, T, f.off, s, f.size == 4 ? T.elfAbs32 : T.elfAbsWord, f.addend, dbg[k].data, f.size);
    }
    e.owned[OWN_RELA_DBG + k] = std::move(rd.b);
    relaSec(dbg[k].name, dbgIdx[k], e.owned[OWN_RELA_DBG + k]);
  }
  e.finish(out, ET_REL, 0, Vec<Seg>());
}

// the hash function of DT_HASH (System V gABI, "Hash Table")
static u32 elfHash(const char* s) {
  u32 h = 0;
  for (; *s; s++) {
    h = (h << 4) + (u8)*s;
    u32 g = h & 0xf0000000;
    if (g)
      h ^= g >> 24;
    h &= ~g;
  }
  return h;
}

// A shared object of position-independent code at address 0: the headers
// and the dynamic linker's tables, the code, the read-only data, then the
// relocated data with .dynamic (PT_GNU_RELRO, ending at a page) and the
// writable data. Exported functions bind locally (STV_PROTECTED);
// exported data is preemptible (an executable's copy relocation moves
// it), the code reaches it through words with symbolic relocations.
void buildElfShared(Vec<u8>& out, Obj& o, ObjTarget& T, const char* soname, bool debug) {
  ElfFile e(T);
  bool rel = T.elfRel || T.dynRel;
  u32 W = T.is64 ? 8 : 4, symEnt = T.is64 ? 24 : 16, relEnt = W * (rel ? 2 : 3);
  u64 page = T.pageSize;
  struct DynSym {
    bool func;
    u32 idx, name;
  };
  Vec<DynSym> dsyms;
  Vec<u8> dynstr;
  dynstr.push((u8)0);
  u32 soOff = soname ? putZStr(dynstr, soname) : 0;
  // relSegSym: the local section symbol first (dynamic symbol 1)
  u32 nlocal = 1 + T.relSegSym, segName = T.relSegSym ? putZStr(dynstr, "__text_seg") : 0;
  // MIPS: the data last, in the order of their global GOT entries
  bool mips = T.mipsDynamic;
  Vec<u32> dataDyn;
  dataDyn.resize(o.dataOff.n);
  auto funcSyms = [&]() {
    for (u32 i = 0; i < o.funcs.n; i++)
      if (o.funcs[i].emitted && !o.funcs[i].local)
        dsyms.push(DynSym{true, i, e.addCName(dynstr, S(o.funcs[i].name))});
  };
  if (mips)
    funcSyms();
  u32 gotsym = dsyms.n + nlocal, ngot = 0;
  for (u32 g = 0; g < o.dataOff.n; g++)
    if (o.dataExport[g] && o.dataSec[g] != Global::NONE) {
      dsyms.push(DynSym{false, g, e.addCName(dynstr, S(o.dataName[g]))});
      dataDyn[g] = dsyms.n + nlocal - 1;
      ngot++;
    }
  if (!mips)
    funcSyms();
  // the MIPS GOT: its reserved words, then a word per exported datum
  u64 gotOff = 0, gotEnd = 0;
  if (mips) {
    if (o.got < 0 || o.dataSec[(u32)o.got] != Global::RELRO)
      fatal("internal: %s: no GOT", T.name);
    gotOff = o.dataOff[(u32)o.got];
    gotEnd = gotOff + (u64)W * (2 + ngot);
  }
  auto inGot = [&](const DataReloc& r) { return mips && r.sect == Global::RELRO && r.off >= gotOff && r.off < gotEnd; };
  // DT_HASH buckets: the smallest prime not below the symbol count
  u32 nsym = dsyms.n + nlocal, nbucket = nsym < 2 ? 2 : nsym;
  for (;; nbucket++) {
    bool prime = true;
    for (u32 d = 2; d * d <= nbucket && prime; d++)
      prime = nbucket % d;
    if (prime)
      break;
  }
  // MIPS: a null relocation first (as BFD), none for the GOT entries
  u32 nrel = mips, nrelative = 0;
  for (const DataReloc& r : o.dataRelocs) {
    if (inGot(r))
      continue;
    nrel++;
    nrelative += !(r.skind == RS_DATA && o.dataExport[r.sym] && o.dataSec[r.sym] != Global::NONE);
  }
  // the tables, their sizes and DT_NULL, DT_SONAME, the relocations
  bool relCount = nrel && !T.relSegSym && !mips;
  u32 ndyn = 6 + (soname ? 1 : 0) + (nrel ? 3 : 0) + relCount + (T.dynGp || mips) + (mips ? 6 : 0);

  // headers and tables, the code, read-only data, relro data ending at a page
  u32 nph = 6 + (o.rodata.n ? 1 : 0);
  u64 hashOff = alignUp((T.is64 ? 64 : 52) + nph * (T.is64 ? 56 : 32), 8), hashSize = (u64)T.hashEnt * (2 + nbucket + nsym);
  u64 dynsymOff = alignUp(hashOff + hashSize, W), dynstrOff = dynsymOff + (u64)nsym * symEnt;
  u64 relOff = alignUp(dynstrOff + dynstr.n, W), hdrEnd = relOff + (u64)nrel * relEnt;
  u64 dynSize = (u64)ndyn * 2 * W, relroSize = alignUp(o.relro.n, 16) + alignUp(dynSize, 16);
  Layout L;
  L.textVA = alignUp(hdrEnd, page);
  L.roVA = L.loadVA = alignUp(L.textVA + o.text.n, page);
  L.relroVA = alignUp(L.roVA + o.rodata.n, page) + alignUp(relroSize, page) - relroSize;
  u64 dynVA = L.relroVA + alignUp(o.relro.n, 16);
  L.dataVA = L.relroVA + relroSize;
  L.bssVA = L.dataVA + alignUp(o.data.n, 16);

  // the code must link to the same bytes at any address: no text relocations
  Vec<u8> text0;
  for (u8 c : o.text)
    text0.push(c);
  Layout Lm = L;
  for (u64* va : {&Lm.textVA, &Lm.roVA, &Lm.relroVA, &Lm.dataVA, &Lm.bssVA, &Lm.loadVA})
    *va += page;
  link(o, T, Lm);
  Vec<u8> moved = std::move(o.text);
  o.text = std::move(text0);
  link(o, T, L);
  for (u32 k = 0; k < moved.n; k++)
    if (moved[k] != o.text[k])
      fatal("internal: %s: the code at text offset 0x%x is not position independent", T.name, k);

  Vec<DebugSection> dbg;
  if (debug)
    buildDwarf(o, T, L, dbg);
  enum { OWN_HASH = 0,
         OWN_DYNSYM,
         OWN_REL,
         OWN_DYN,
         OWN_SO_COUNT };
  e.owned.resize(OWN_SO_COUNT);
  u16 hashIdx = e.section(".hash", SHT_HASH, SHF_ALLOC, hashOff, hashSize, 8, &e.owned[OWN_HASH]);
  u16 dynsymIdx = e.section(".dynsym", SHT_DYNSYM, SHF_ALLOC, dynsymOff, (u64)nsym * symEnt, W, &e.owned[OWN_DYNSYM]);
  u16 dynstrIdx = e.section(".dynstr", SHT_STRTAB, SHF_ALLOC, dynstrOff, dynstr.n, 1, &dynstr);
  u16 relIdx = nrel ? e.section(rel ? ".rel.dyn" : ".rela.dyn", rel ? SHT_REL : SHT_RELA, SHF_ALLOC, relOff, (u64)nrel * relEnt, W, &e.owned[OWN_REL]) : 0;
  u16 textIdx = e.section(".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, L.textVA, o.text.n, 64, &o.text);
  u16 secIdx[Global::NONE] = {};  // by Global::Sect
  if (o.rodata.n)
    secIdx[Global::RODATA] = e.section(".rodata", SHT_PROGBITS, SHF_ALLOC, L.roVA, o.rodata.n, 16, &o.rodata);
  if (o.relro.n)
    secIdx[Global::RELRO] = e.section(".data.rel.ro", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, L.relroVA, o.relro.n, 16, &o.relro);
  u16 dynIdx = e.section(".dynamic", SHT_DYNAMIC, SHF_ALLOC | SHF_WRITE, dynVA, dynSize, W, &e.owned[OWN_DYN]);
  if (o.data.n)
    secIdx[Global::DATA] = e.section(".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, L.dataVA, o.data.n, 16, &o.data);
  if (o.bss)
    secIdx[Global::BSS] = e.section(".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, L.bssVA, o.bss, 16, nullptr);
  for (u16 k = 1; k < e.secs.n; k++) {
    e.secs[k].fixed = true;
    e.secs[k].off = e.secs[k].addr;
  }
  for (DebugSection& d : dbg)
    e.section(d.name, SHT_PROGBITS, 0, 0, d.data.n, 1, &d.data);
  e.secs[hashIdx].link = dynsymIdx;
  e.secs[hashIdx].entsize = T.hashEnt;
  e.secs[dynsymIdx].link = dynstrIdx;
  e.secs[dynsymIdx].info = nlocal;
  e.secs[dynsymIdx].entsize = symEnt;
  if (relIdx) {
    e.secs[relIdx].link = dynsymIdx;
    e.secs[relIdx].entsize = relEnt;
  }
  e.secs[dynIdx].link = dynstrIdx;
  e.secs[dynIdx].entsize = 2 * W;

  Out sy{Vec<u8>(), e.be, e.is64}, h{Vec<u8>(), e.be, e.is64};
  Vec<u32> bucket, chain;
  bucket.resize(nbucket);
  bucket.fill(0);
  chain.resize(nsym);
  chain.fill(0);
  e.symbol(sy, ElfSym{0, 0, 0, 0, 0});
  if (T.relSegSym)
    e.symbol(sy, ElfSym{segName, STB_LOCAL << 4 | STT_SECTION, textIdx, L.textVA, 0});
  for (u32 k = 0; k < dsyms.n; k++) {
    const DynSym& d = dsyms[k];
    if (d.func)
      e.symbol(sy, ElfSym{d.name, STB_GLOBAL << 4 | STT_FUNC, textIdx, funcAddr(o, L, d.idx), o.funcs[d.idx].size, (u8)(STV_PROTECTED | o.funcs[d.idx].other)});
    else
      e.symbol(sy, ElfSym{d.name, STB_GLOBAL << 4 | STT_OBJECT, secIdx[o.dataSec[d.idx]], dataAddr(o, L, d.idx), o.dataSize[d.idx]});
    u32 b = elfHash((const char*)&dynstr[d.name]) % nbucket;
    chain[k + nlocal] = bucket[b];
    bucket[b] = k + nlocal;
  }
  auto hw = [&](u32 v) { putN(h.b, v, T.hashEnt, h.be); };
  hw(nbucket);
  hw(nsym);
  for (u32 v : bucket)
    hw(v);
  for (u32 v : chain)
    hw(v);
  // RELATIVE ones first (DT_RELACOUNT), their addends the addresses at 0
  // (REL: in the words); then those of exported data against its symbol
  Out rt{Vec<u8>(), e.be, e.is64};
  if (mips) {
    rt.word(0);
    rt.word(0);
  }
  for (int sym = 0; sym < 2; sym++)
    for (const DataReloc& r : o.dataRelocs) {
      bool preempt = r.skind == RS_DATA && o.dataExport[r.sym];
      if (preempt != (bool)sym || inGot(r))
        continue;
      u8* p = &(r.sect == Global::RELRO ? o.relro : o.data)[(u32)r.off];
      i64 a = preempt ? r.addend : (i64)getN(p, W, T.bigEndian) - (T.relSegSym ? (i64)L.textVA : 0);
      if (preempt)
        setN(p, rel ? (u64)a : 0, W, T.bigEndian);
      rt.word(sectAddr(L, r.sect) + r.off);
      rt.word(T.elfRelInfo(preempt ? dataDyn[r.sym] : T.relSegSym, preempt ? (T.elfDynWord ? T.elfDynWord : T.elfAbsWord) : T.elfRelative));
      if (!rel)
        rt.word((u64)a);
    }
  Out dy{Vec<u8>(), e.be, e.is64};
  auto tag = [&](u64 t, u64 v) { dy.word(t); dy.word(v); };
  tag(DT_HASH, hashOff);
  tag(DT_STRTAB, dynstrOff);
  tag(DT_SYMTAB, dynsymOff);
  tag(DT_STRSZ, dynstr.n);
  tag(DT_SYMENT, symEnt);
  if (soname)
    tag(DT_SONAME, soOff);
  if (nrel) {
    tag(rel ? DT_REL : DT_RELA, relOff);
    tag(rel ? DT_RELSZ : DT_RELASZ, (u64)nrel * relEnt);
    tag(rel ? DT_RELENT : DT_RELAENT, relEnt);
  }
  if (relCount)
    tag(rel ? DT_RELCOUNT : DT_RELACOUNT, nrelative);
  if (T.dynGp)
    tag(DT_PLTGOT, L.textVA);
  if (mips) {
    u64 gotVA = dataAddr(o, L, (u32)o.got);
    for (u32 g = 0, k = 0; g < o.dataOff.n; g++)
      if (o.dataExport[g] && o.dataSec[g] != Global::NONE) {
        u8* w = &o.relro[(u32)(gotOff + (u64)W * (2 + k++))];
        if (getN(w, W, T.bigEndian) != dataAddr(o, L, g))
          fatal("internal: %s: GOT entry of '%s'", T.name, S(o.dataName[g]));
      }
    tag(DT_PLTGOT, gotVA);
    tag(DT_MIPS_RLD_VERSION, 1);
    tag(DT_MIPS_FLAGS, RHF_NOTPOT);
    tag(DT_MIPS_BASE_ADDRESS, 0);
    tag(DT_MIPS_LOCAL_GOTNO, 2);
    tag(DT_MIPS_SYMTABNO, nsym);
    tag(DT_MIPS_GOTSYM, gotsym);
  }
  tag(DT_NULL, 0);
  e.owned[OWN_HASH] = std::move(h.b);
  e.owned[OWN_DYNSYM] = std::move(sy.b);
  e.owned[OWN_REL] = std::move(rt.b);
  e.owned[OWN_DYN] = std::move(dy.b);
  if (e.owned[OWN_HASH].n != hashSize || e.owned[OWN_DYN].n != dynSize || e.owned[OWN_REL].n != (u64)nrel * relEnt)
    fatal("internal: shared object tables");

  Vec<u32> funcSym;
  Vec<u32> dataSym;
  addSymbols(e, o, textIdx, secIdx, L.textVA, L, funcSym, dataSym);
  addGlobals(e, o, textIdx, secIdx, L.textVA, L, STB_GLOBAL, funcSym, nullptr, STV_PROTECTED);
  Vec<Seg> segs;
  segs.push(Seg{PT_LOAD, PF_R, 0, 0, hdrEnd});
  segs.push(Seg{PT_LOAD, PF_R | PF_X, L.textVA, L.textVA, o.text.n});
  if (o.rodata.n)
    segs.push(Seg{PT_LOAD, PF_R, L.roVA, L.roVA, o.rodata.n});
  u64 fileEnd = o.data.n ? L.dataVA + o.data.n : dynVA + dynSize;
  segs.push(Seg{PT_LOAD, PF_R | PF_W, L.relroVA, L.relroVA, fileEnd - L.relroVA, L.bssVA + o.bss - L.relroVA});
  segs.push(Seg{PT_DYNAMIC, PF_R | PF_W, dynVA, dynVA, dynSize});
  segs.push(Seg{PT_GNU_RELRO, PF_R, L.relroVA, L.relroVA, relroSize});
  segs.push(Seg{PT_GNU_STACK, PF_R | PF_W, 0, 0, 0});
  if (segs.n != nph)
    fatal("internal: shared object segments");
  e.finish(out, ET_DYN, 0, segs);
}

static bool writeFile(const char* path, const Vec<u8>& img, bool exec) {
  FILE* fp = fopen(path, "wb");
  if (!fp)
    return false;
  bool ok = fwrite(img.p, 1, img.n, fp) == img.n;
  ok &= fclose(fp) == 0;
  if (ok && exec) {
    mode_t m = umask(0);
    umask(m);
    chmod(path, 0777 & ~m);
  }
  return ok;
}

bool writeElfExec(const char* path, Obj& o, ObjTarget& T, u64 base, bool debug) {
  Layout L = T.dataVA ? harvardLayout(o, base, T.dataVA, T.maxAlign ? T.maxAlign : 16) : layoutAt(o, base + T.pageSize, T.pageSize);
  link(o, T, L);
  Vec<u8> img;
  buildElf(img, o, T, L, debug);
  return writeFile(path, img, true);
}

bool writeElfObject(const char* path, Obj& o, ObjTarget& T, bool debug) {
  Vec<u8> img;
  buildElfObject(img, o, T, debug);
  return writeFile(path, img, false);
}

bool writeElfShared(const char* path, Obj& o, ObjTarget& T, const char* soname, bool debug) {
  Vec<u8> img;
  buildElfShared(img, o, T, soname, debug);
  return writeFile(path, img, true);
}
