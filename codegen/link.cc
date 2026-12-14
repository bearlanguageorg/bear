// rivr - placement and relocation of compiled code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/link.h"
#include <sys/stat.h>

Layout layoutAt(const Obj& o, u64 textVA, u64 page) {
  Layout L;
  L.textVA = textVA;
  L.roVA = textVA + alignUp(o.text.n, page);
  L.relroVA = L.roVA + alignUp(o.rodata.n, 16);
  L.dataVA = L.roVA + alignUp(roBytes(o), page);
  L.bssVA = L.dataVA + alignUp(o.data.n, 16);
  L.loadVA = L.roVA;
  return L;
}

Layout harvardLayout(const Obj& o, u64 textVA, u64 dataVA, u32 align) {
  Layout L;
  L.textVA = textVA;
  L.loadVA = textVA + alignUp(o.text.n, align);
  L.roVA = dataVA;
  L.relroVA = L.roVA + alignUp(o.rodata.n, align);
  L.dataVA = L.relroVA + alignUp(o.relro.n, align);
  L.bssVA = L.dataVA + alignUp(o.data.n, align);
  return L;
}

void link(Obj& o, ObjTarget& T, const Layout& L) {
  for (const Reloc& r : o.relocs) {
    u64 P = L.textVA + r.off;
    u64 S = symAddr(o, L, r.skind, r.sym) + r.addend;
    T.applyReloc(o, r, P, S);
  }
  for (const DataReloc& r : o.dataRelocs) {
    u64 S = symAddr(o, L, r.skind, r.sym) + r.addend;
    Vec<u8>& sec = r.sect == Global::RELRO ? o.relro : o.data;
    setN(sec.p + r.off, T.addrWord(S, r.skind), T.wordBits() / 8, T.bigEndian);
  }
}

bool writeFile(const char* path, const Vec<u8>& img, bool exec) {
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

void putWords(Vec<u8>& buf, const u32* w, u32 n, bool be) {
  for (u32 i = 0; i < n; i++)
    putN(buf, w[i], 4, be);
}

void putULEB(Vec<u8>& b, u64 v) {
  do {
    u8 x = (u8)(v & 0x7f);
    v >>= 7;
    if (v)
      x |= 0x80;
    b.push(x);
  } while (v);
}

void mergeRodata(const Obj& o, Vec<u8>& ro, u64 relroOff) {
  appendBytes(ro, o.rodata);
  if (o.relro.n)
    padTo(ro, relroOff);
  appendBytes(ro, o.relro);
}

u32 putSymName(Vec<u8>& tab, const ObjTarget& T, const char* s) {
  u32 o = tab.n;
  if (*s != '.' && *T.symPrefix)
    putStr(tab, T.symPrefix);
  putZStr(tab, s);
  return o;
}
