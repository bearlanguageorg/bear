// rivr - Mach-O 64-bit writer for arm64 macOS: PIE executables with ad-hoc
// SHA-256 code signatures, relocatable objects (-c) and shared libraries (.dylib)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/link.h"
#include "codegen/arm/arm.h"
#include "codegen/dwarf.h"
#include "codegen/x86/x86.h"
#include <sys/stat.h>

namespace {

enum {
  MH_MAGIC_64 = 0xfeedfacfu,
  CPU_TYPE_X86_64 = 0x01000007u,
  CPU_SUBTYPE_X86_64_ALL = 3u,
  CPU_TYPE_ARM64 = 0x0100000cu,
  CPU_SUBTYPE_ARM64_ALL = 0u,
  MH_OBJECT = 1u,
  MH_EXECUTE = 2u,
  MH_DYLIB = 6u,
  MH_NOUNDEFS = 0x1u,
  MH_DYLDLINK = 0x4u,
  MH_TWOLEVEL = 0x80u,
  MH_NO_REEXPORTED_DYLIBS = 0x100000u,
  MH_PIE = 0x200000u,
};

enum {
  LC_SYMTAB = 0x02u,
  LC_DYSYMTAB = 0x0bu,
  LC_LOAD_DYLIB = 0x0cu,
  LC_ID_DYLIB = 0x0du,
  LC_LOAD_DYLINKER = 0x0eu,
  LC_SEGMENT_64 = 0x19u,
  LC_UUID = 0x1bu,
  LC_CODE_SIGNATURE = 0x1du,
  LC_BUILD_VERSION = 0x32u,
  LC_DYLD_INFO_ONLY = 0x80000022u,
  LC_MAIN = 0x80000028u,
  LC_DYLD_EXPORTS_TRIE = 0x80000033u,
  LC_DYLD_CHAINED_FIXUPS = 0x80000034u,
};

enum : u32 {
  S_REGULAR = 0x0u,
  S_ZEROFILL = 0x1u,
  S_ATTR_PURE_INSTRUCTIONS = 0x80000000u,
  S_ATTR_DEBUG = 0x02000000u,
  S_ATTR_SOME_INSTRUCTIONS = 0x00000400u,
};

static const char* const dwarfSectNames[DS_COUNT] = {
    "__debug_abbrev",
    "__debug_info",
    "__debug_loc",
    "__debug_line",
    "__debug_frame",
    "__debug_ranges",
};

enum {
  N_EXT = 0x01u,
  N_SECT = 0x0eu,
};

enum {
  ARM64_RELOC_UNSIGNED = 0u,
  ARM64_RELOC_BRANCH26 = 2u,
  ARM64_RELOC_PAGE21 = 3u,
  ARM64_RELOC_PAGEOFF12 = 4u,
  ARM64_RELOC_ADDEND = 10u,
  X86_64_RELOC_UNSIGNED = 0u,
  X86_64_RELOC_SIGNED = 1u,
  X86_64_RELOC_BRANCH = 2u,
};

// Self-contained SHA-256 (FIPS 180-4) for ad-hoc LC_CODE_SIGNATURE and LC_UUID
void sha256(const u8* data, size_t len, u8 out[32]) {
  static const u32 K[64] = {
      0x428a2f98,
      0x71374491,
      0xb5c0fbcf,
      0xe9b5dba5,
      0x3956c25b,
      0x59f111f1,
      0x923f82a4,
      0xab1c5ed5,
      0xd807aa98,
      0x12835b01,
      0x243185be,
      0x550c7dc3,
      0x72be5d74,
      0x80deb1fe,
      0x9bdc06a7,
      0xc19bf174,
      0xe49b69c1,
      0xefbe4786,
      0x0fc19dc6,
      0x240ca1cc,
      0x2de92c6f,
      0x4a7484aa,
      0x5cb0a9dc,
      0x76f988da,
      0x983e5152,
      0xa831c66d,
      0xb00327c8,
      0xbf597fc7,
      0xc6e00bf3,
      0xd5a79147,
      0x06ca6351,
      0x14292967,
      0x27b70a85,
      0x2e1b2138,
      0x4d2c6dfc,
      0x53380d13,
      0x650a7354,
      0x766a0abb,
      0x81c2c92e,
      0x92722c85,
      0xa2bfe8a1,
      0xa81a664b,
      0xc24b8b70,
      0xc76c51a3,
      0xd192e819,
      0xd6990624,
      0xf40e3585,
      0x106aa070,
      0x19a4c116,
      0x1e376c08,
      0x2748774c,
      0x34b0bcb5,
      0x391c0cb3,
      0x4ed8aa4a,
      0x5b9cca4f,
      0x682e6ff3,
      0x748f82ee,
      0x78a5636f,
      0x84c87814,
      0x8cc70208,
      0x90befffa,
      0xa4506ceb,
      0xbef9a3f7,
      0xc67178f2,
  };
  u32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  auto rotr = [](u32 x, u32 n) { return (x >> n) | (x << (32 - n)); };
  auto block = [&](const u8* b) {
    u32 w[64];
    for (u32 i = 0; i < 16; i++)
      w[i] = (u32)b[4 * i] << 24 | (u32)b[4 * i + 1] << 16 | (u32)b[4 * i + 2] << 8 | b[4 * i + 3];
    for (u32 i = 16; i < 64; i++) {
      u32 s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      u32 s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u32 a = h[0], b0 = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (u32 i = 0; i < 64; i++) {
      u32 s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      u32 ch = (e & f) ^ (~e & g);
      u32 t1 = k + s1 + ch + K[i] + w[i];
      u32 s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      u32 maj = (a & b0) ^ (a & c) ^ (b0 & c);
      u32 t2 = s0 + maj;
      k = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b0;
      b0 = a;
      a = t1 + t2;
    }
    h[0] += a;
    h[1] += b0;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += k;
  };
  size_t off = 0;
  for (; off + 64 <= len; off += 64)
    block(data + off);
  u8 tail[128] = {};
  size_t rem = len - off;
  if (rem)
    memcpy(tail, data + off, rem);
  tail[rem] = 0x80;
  size_t pad = rem < 56 ? 64 : 128;
  u64 bits = (u64)len * 8;
  for (int i = 0; i < 8; i++)
    tail[pad - 1 - i] = (u8)(bits >> (8 * i));
  block(tail);
  if (pad == 128)
    block(tail + 64);
  for (u32 i = 0; i < 8; i++) {
    out[4 * i] = (u8)(h[i] >> 24);
    out[4 * i + 1] = (u8)(h[i] >> 16);
    out[4 * i + 2] = (u8)(h[i] >> 8);
    out[4 * i + 3] = (u8)h[i];
  }
}

void put16le(Vec<u8>& b, u16 v) { putN(b, v, 2, false); }
void put32le(Vec<u8>& b, u32 v) { putN(b, v, 4, false); }
void put64le(Vec<u8>& b, u64 v) { putN(b, v, 8, false); }
void put32be(Vec<u8>& b, u32 v) { putN(b, v, 4, true); }
void put64be(Vec<u8>& b, u64 v) { putN(b, v, 8, true); }

void putName16(Vec<u8>& b, const char* s) {
  u8 buf[16] = {};
  for (u32 i = 0; i < 16 && s[i]; i++)
    buf[i] = (u8)s[i];
  for (u32 i = 0; i < 16; i++)
    b.push(buf[i]);
}

void putUleb(Vec<u8>& b, u64 v) {
  do {
    u8 byte = (u8)(v & 0x7f);
    v >>= 7;
    if (v)
      byte |= 0x80;
    b.push(byte);
  } while (v);
}

void appendBytes(Vec<u8>& dst, const u8* src, u32 n) {
  if (!n)
    return;
  dst.reserve(dst.n + n);
  memcpy(dst.p + dst.n, src, n);
  dst.n += n;
}

u32 addStr(Vec<u8>& tab, const char* s) {
  u32 o = tab.n;
  while (*s)
    tab.push((u8)*s++);
  tab.push((u8)0);
  return o;
}

u32 addMName(Vec<u8>& tab, const ObjTarget& T, const char* s) {
  u32 o = tab.n;
  if (*s != '.')
    for (const char* p = T.symPrefix; *p; p++)
      tab.push((u8)*p);
  while (*s)
    tab.push((u8)*s++);
  tab.push((u8)0);
  return o;
}

std::string mName(const ObjTarget& T, const char* s) {
  return *s == '.' ? std::string(s) : std::string(T.symPrefix) + s;
}

struct NList {
  u32 strx;
  u8 type, sect;
  u16 desc;
  u64 value;
};

void putNList(Vec<u8>& b, const NList& s) {
  put32le(b, s.strx);
  b.push(s.type);
  b.push(s.sect);
  put16le(b, s.desc);
  put64le(b, s.value);
}

struct MachSec {
  const char *sect, *seg;
  u64 addr, size;
  u32 offset, align, reloff, nreloc, flags;
};

void putSegment(Vec<u8>& b, const char* name, u64 vmaddr, u64 vmsize, u64 fileoff, u64 filesize, u32 maxprot, u32 initprot,
                const Vec<MachSec>& secs) {
  put32le(b, LC_SEGMENT_64);
  put32le(b, 72 + secs.n * 80);
  putName16(b, name);
  put64le(b, vmaddr);
  put64le(b, vmsize);
  put64le(b, fileoff);
  put64le(b, filesize);
  put32le(b, maxprot);
  put32le(b, initprot);
  put32le(b, secs.n);
  put32le(b, 0);
  for (const MachSec& s : secs) {
    putName16(b, s.sect);
    putName16(b, s.seg);
    put64le(b, s.addr);
    put64le(b, s.size);
    put32le(b, s.offset);
    put32le(b, s.align);
    put32le(b, s.reloff);
    put32le(b, s.nreloc);
    put32le(b, s.flags);
    put32le(b, 0);
    put32le(b, 0);
    put32le(b, 0);
  }
}

void putBuildVersion(Vec<u8>& b, u32 ver) {
  put32le(b, LC_BUILD_VERSION);
  put32le(b, 24);
  put32le(b, 1);    // PLATFORM_MACOS
  put32le(b, ver);  // minos
  put32le(b, ver);  // sdk
  put32le(b, 0);    // ntools
}

// Rebase opcodes for LC_DYLD_INFO_ONLY (compatible with macOS 10.14+ x86-64 dyld)
void buildRebaseOps(Vec<u8>& out, const Obj& o, const Layout& L, u32 dataSegIdx) {
  if (!o.dataRelocs.n)
    return;
  Vec<u64> offs;
  for (const DataReloc& r : o.dataRelocs) {
    u64 secVA = r.sect == Global::RELRO ? L.relroVA : L.dataVA;
    offs.push(secVA - L.relroVA + r.off);
  }
  msort(offs, [](u64 a, u64 b) { return a < b; });
  out.push((u8)0x11);  // REBASE_OPCODE_SET_TYPE_IMM | REBASE_TYPE_POINTER
  for (u64 off : offs) {
    out.push((u8)(0x20 | (dataSegIdx & 0xf)));  // REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB
    putUleb(out, off);
    out.push((u8)0x51);  // REBASE_OPCODE_DO_REBASE_IMM_TIMES | 1
  }
  out.push((u8)0x00);  // REBASE_OPCODE_DONE
  while (out.n % 8)
    out.push((u8)0);
}

void putDylibCmd(Vec<u8>& b, u32 cmd, const char* name, u32 curVer, u32 compatVer) {
  u32 nlen = (u32)strlen(name) + 1;
  u32 sz = (u32)alignUp(24 + nlen, 8);
  put32le(b, cmd);
  put32le(b, sz);
  put32le(b, 24);
  put32le(b, 2);
  put32le(b, curVer);
  put32le(b, compatVer);
  appendBytes(b, (const u8*)name, nlen);
  while (b.n % 8)
    b.push((u8)0);
}

// Prefix trie for LC_DYLD_EXPORTS_TRIE (sorted exports)
struct ExportSym {
  u32 nameOff, nameLen;
  u64 off;
};

struct TrieEdge {
  u32 off, len, child;
};

struct TrieNode {
  static constexpr bool relocatable = true;
  bool terminal = false;
  u64 off = 0;
  Vec<TrieEdge> edges;
  u32 fileOff = 0;
};

void buildExportsTrie(Vec<u8>& out, const Vec<u8>& names, const Vec<ExportSym>& syms) {
  if (!syms.n) {
    for (int i = 0; i < 8; i++)
      out.push((u8)0);
    return;
  }
  Vec<TrieNode> nodes;
  nodes.add();
  for (const ExportSym& s : syms) {
    u32 cur = 0, remOff = s.nameOff, remLen = s.nameLen;
    while (remLen) {
      bool matched = false;
      for (u32 ei = 0; ei < nodes[cur].edges.n; ei++) {
        TrieEdge orig = nodes[cur].edges[ei];
        u32 p = 0;
        while (p < orig.len && p < remLen && names[orig.off + p] == names[remOff + p])
          p++;
        if (p == 0)
          continue;
        if (p == orig.len) {
          cur = orig.child;
          remOff += p;
          remLen -= p;
          matched = true;
          break;
        }
        // split edge at p
        u32 mid = nodes.n;
        nodes.add();
        nodes[mid].edges.push(TrieEdge{orig.off + p, orig.len - p, orig.child});
        nodes[cur].edges[ei].len = p;
        nodes[cur].edges[ei].child = mid;
        cur = mid;
        remOff += p;
        remLen -= p;
        matched = true;
        break;
      }
      if (!matched) {
        u32 nxt = nodes.n;
        nodes.add();
        nodes[cur].edges.push(TrieEdge{remOff, remLen, nxt});
        cur = nxt;
        remLen = 0;
      }
    }
    nodes[cur].terminal = true;
    nodes[cur].off = s.off;
  }
  // Fixpoint ULEB128 layout
  Vec<u8> buf;
  for (int iter = 0; iter < 16; iter++) {
    bool changed = false;
    buf.clear();
    for (u32 i = 0; i < nodes.n; i++) {
      if (nodes[i].fileOff != buf.n) {
        nodes[i].fileOff = buf.n;
        changed = true;
      }
      if (nodes[i].terminal) {
        Vec<u8> term;
        putUleb(term, 0);  // flags = EXPORT_SYMBOL_FLAGS_KIND_REGULAR
        putUleb(term, nodes[i].off);
        putUleb(buf, term.n);
        appendBytes(buf, term.p, term.n);
      } else {
        buf.push((u8)0);
      }
      buf.push((u8)nodes[i].edges.n);
      for (const TrieEdge& e : nodes[i].edges) {
        appendBytes(buf, names.p + e.off, e.len);
        buf.push((u8)0);
        putUleb(buf, nodes[e.child].fileOff);
      }
    }
    if (!changed)
      break;
  }
  appendBytes(out, buf.p, buf.n);
  while (out.n % 8)
    out.push((u8)0);
}

// Encodes DYLD_CHAINED_PTR_64_OFFSET fixups in __DATA for all o.dataRelocs
void buildChainedFixups(Vec<u8>& out, Vec<u8>& dataBuf, const Obj& o, const Layout& L, u64 base, u32 segCount, u32 dataSegIdx) {
  struct Fix {
    u64 segOff;  // byte offset inside __DATA
    u64 target;  // target VA - base
  };
  Vec<Fix> fixes;
  for (const DataReloc& r : o.dataRelocs) {
    u64 secVA = r.sect == Global::RELRO ? L.relroVA : L.dataVA;
    u64 S = symAddr(o, L, r.skind, r.sym) + r.addend;
    fixes.push(Fix{secVA - L.relroVA + r.off, S - base});
  }
  msort(fixes, [](const Fix& a, const Fix& b) { return a.segOff < b.segOff; });

  const u32 page = 0x4000;
  Vec<u16> pageStarts;
  if (fixes.n) {
    u32 maxPage = (u32)(fixes.back().segOff / page);
    pageStarts.resize(maxPage + 1);
    pageStarts.fill((u16)0xffff);
    for (u32 i = 0; i < fixes.n; i++) {
      u32 pg = (u32)(fixes[i].segOff / page);
      u32 inPg = (u32)(fixes[i].segOff % page);
      if (pageStarts[pg] == 0xffff)
        pageStarts[pg] = (u16)inPg;
      u32 nextDelta = 0;
      if (i + 1 < fixes.n && fixes[i + 1].segOff / page == pg) {
        u64 diff = fixes[i + 1].segOff - fixes[i].segOff;
        if (diff & 3)
          fatal("internal: unaligned Mach-O data relocation");
        nextDelta = (u32)(diff >> 2);
      }
      u64 encoded = ((u64)nextDelta << 51) | (fixes[i].target & 0xfffffffffull);
      setN(dataBuf.p + fixes[i].segOff, encoded, 8, false);
    }
  }

  // dyld_chained_fixups_header (28 bytes, padded to 32)
  u32 startsOff = 32;
  u32 segHeaderSz = (u32)alignUp(4 + segCount * 4, 4);
  u32 segInfoOff = !fixes.n ? 0 : segHeaderSz;
  u32 segInfoSz = !fixes.n ? 0 : (u32)alignUp(22 + pageStarts.n * 2, 4);
  u32 importsOff = (u32)alignUp(startsOff + segHeaderSz + segInfoSz, 4);
  u32 symbolsOff = importsOff;

  put32le(out, 0);           // fixups_version
  put32le(out, startsOff);   // starts_offset
  put32le(out, importsOff);  // imports_offset
  put32le(out, symbolsOff);  // symbols_offset
  put32le(out, 0);           // imports_count
  put32le(out, 1);           // DYLD_CHAINED_IMPORT
  put32le(out, 0);           // symbols_format
  put32le(out, 0);           // pad to 32

  // dyld_chained_starts_in_image
  put32le(out, segCount);
  for (u32 i = 0; i < segCount; i++)
    put32le(out, i == dataSegIdx ? segInfoOff : 0);

  if (fixes.n) {
    // dyld_chained_starts_in_segment
    put32le(out, segInfoSz);
    put16le(out, (u16)page);
    put16le(out, 6);  // DYLD_CHAINED_PTR_64_OFFSET
    put64le(out, L.relroVA - base);
    put32le(out, 0);  // max_valid_pointer
    put16le(out, (u16)pageStarts.n);
    for (u16 ps : pageStarts)
      put16le(out, ps);
    while (out.n % 4)
      out.push((u8)0);
  }
  out.push((u8)0);  // empty symbol pool
  while (out.n % 8)
    out.push((u8)0);
}

// Builds ad-hoc SHA-256 CS_SuperBlob + CS_CodeDirectory covering img[0..codeLimit)
void buildCodeSignature(Vec<u8>& sig, const u8* img, u32 codeLimit, u64 execSegLimit, bool isExec, const char* ident) {
  u32 identLen = (u32)strlen(ident) + 1;
  u32 nSlots = (codeLimit + 4095) / 4096;
  u32 cdHeaderSz = 88;
  u32 hashOff = cdHeaderSz + identLen;
  u32 cdLen = hashOff + nSlots * 32;
  u32 totalLen = 20 + cdLen;

  // CS_SuperBlob
  put32be(sig, 0xfade0cc0u);  // CSMAGIC_EMBEDDED_SIGNATURE
  put32be(sig, totalLen);
  put32be(sig, 1);  // count
  put32be(sig, 0);  // CSSLOT_CODEDIRECTORY
  put32be(sig, 20);

  // CS_CodeDirectory (version 0x20400)
  put32be(sig, 0xfade0c02u);  // CSMAGIC_CODEDIRECTORY
  put32be(sig, cdLen);
  put32be(sig, 0x20400u);  // CS_SUPPORTSEXECSEG
  put32be(sig, 0x20002u);  // CS_ADHOC | CS_LINKER_SIGNED
  put32be(sig, hashOff);
  put32be(sig, cdHeaderSz);
  put32be(sig, 0);       // nSpecialSlots
  put32be(sig, nSlots);  // nCodeSlots
  put32be(sig, codeLimit);
  sig.push((u8)32);  // hashSize (SHA-256)
  sig.push((u8)2);   // hashType (CS_HASHTYPE_SHA256)
  sig.push((u8)0);   // platform
  sig.push((u8)12);  // pageSize (log2 4096)
  put32be(sig, 0);   // spare2
  put32be(sig, 0);   // scatterOffset
  put32be(sig, 0);   // teamOffset
  put32be(sig, 0);   // spare3
  put64be(sig, 0);   // codeLimit64
  put64be(sig, 0);   // execSegBase
  put64be(sig, execSegLimit);
  put64be(sig, isExec ? 1ull : 0ull);  // CS_EXECSEG_MAIN_BINARY

  appendBytes(sig, (const u8*)ident, identLen);
  for (u32 i = 0; i < nSlots; i++) {
    u32 off = i * 4096;
    u32 n = codeLimit - off < 4096 ? codeLimit - off : 4096;
    u8 digest[32];
    sha256(img + off, n, digest);
    appendBytes(sig, digest, 32);
  }
}

u32 codeSigSize(u32 codeLimit, const char* ident) {
  u32 identLen = (u32)strlen(ident) + 1;
  u32 nSlots = (codeLimit + 4095) / 4096;
  return 20 + 88 + identLen + nSlots * 32;
}

bool writeFile(const char* path, const Vec<u8>& img, bool exec) {
  FILE* f = fopen(path, "wb");
  if (!f)
    return false;
  bool ok = fwrite(img.p, 1, img.n, f) == img.n;
  if (fclose(f) != 0)
    ok = false;
  if (ok && exec)
    chmod(path, 0755);
  return ok;
}

const char* baseName(const char* path) {
  const char* s = strrchr(path, '/');
  return s ? s + 1 : path;
}

// Shared builder for MH_EXECUTE (isExec = true) and MH_DYLIB (isExec = false)
bool writeMachoImage(const char* path, Obj& o, ObjTarget& T, u64 base, bool isExec, const char* soname, bool debug) {
  const bool x64 = T.elfMachine == 62;
  const u64 page = T.pageSize;  // 0x4000 (arm64) or 0x1000 (x86-64)
  const char* ident = baseName(path);
  bool hasData = o.relro.n || o.data.n || o.bss;
  bool hasRo = o.rodata.n != 0;

  // Compute load commands size first; reserve space for __DWARF so -g never shifts textOff
  u32 ncmds = 0;
  u32 cmdsSize = 0;
  u32 segCount = 0;
  u32 dataSegIdx = ~0u;
  if (isExec) {
    ncmds++;
    cmdsSize += 72;  // __PAGEZERO
    segCount++;
  }
  u32 textNsects = 1 + (hasRo ? 1 : 0);
  ncmds++;
  cmdsSize += 72 + textNsects * 80;  // __TEXT
  segCount++;
  u32 dataNsects = (o.relro.n || o.data.n ? 1 : 0) + (o.bss ? 1 : 0);
  if (hasData) {
    dataSegIdx = segCount;
    ncmds++;
    cmdsSize += 72 + dataNsects * 80;  // __DATA
    segCount++;
  }
  ncmds++;
  cmdsSize += 72;  // __LINKEDIT
  segCount++;

  // arm64: LC_DYLD_CHAINED_FIXUPS + LC_DYLD_EXPORTS_TRIE (2 cmds, 32 B)
  // x86-64: LC_DYLD_INFO_ONLY (1 cmd, 48 B, works on macOS 10.14+)
  // plus LC_SYMTAB, LC_DYSYMTAB, LC_UUID, LC_BUILD_VERSION, LC_CODE_SIGNATURE
  ncmds += x64 ? 6 : 7;
  cmdsSize += (x64 ? 48 : 32) + 24 + 80 + 24 + 24 + 16;
  // LC_LOAD_DYLIB (/usr/lib/libSystem.B.dylib)
  const char* libSys = "/usr/lib/libSystem.B.dylib";
  u32 libSysSz = (u32)alignUp(24 + strlen(libSys) + 1, 8);
  ncmds++;
  cmdsSize += libSysSz;
  if (isExec) {
    // LC_LOAD_DYLINKER (/usr/lib/dyld: 32 bytes) + LC_MAIN (24 bytes)
    ncmds += 2;
    cmdsSize += 32 + 24;
  } else {
    // LC_ID_DYLIB
    u32 idSz = (u32)alignUp(24 + strlen(soname) + 1, 8);
    ncmds++;
    cmdsSize += idSz;
  }

  u64 textOff = alignUp(32 + cmdsSize + 72 + DS_COUNT * 80, 0x1000);
  u64 roOff = alignUp(textOff + o.text.n, 16);
  u64 textSegSize = alignUp(roOff + o.rodata.n, page);

  Layout L;
  L.textVA = base + textOff;
  L.roVA = base + roOff;
  L.relroVA = base + textSegSize;
  L.dataVA = L.relroVA + (o.relro.n ? alignUp(o.relro.n, 16) : 0);
  L.bssVA = L.dataVA + alignUp(o.data.n, 16);
  L.loadVA = L.roVA;
  link(o, T, L);

  Vec<DebugSection> dsecs;
  u32 dwarfNsects = 0;
  if (debug) {
    buildDwarf(o, T, L, dsecs);
    for (u32 k = 0; k < dsecs.n; k++)
      if (dsecs[k].data.n)
        dwarfNsects++;
  }
  bool hasDwarf = dwarfNsects != 0;
  if (hasDwarf) {
    ncmds++;
    cmdsSize += 72 + dwarfNsects * 80;  // __DWARF
    segCount++;
  }

  // Assemble __DATA bytes (relro + data) so chained fixups can patch them
  Vec<u8> dataBuf;
  if (hasData) {
    if (o.relro.n)
      appendBytes(dataBuf, o.relro.p, o.relro.n);
    if (o.data.n) {
      padTo(dataBuf, L.dataVA - L.relroVA);
      appendBytes(dataBuf, o.data.p, o.data.n);
    }
  }
  u64 dataFileSize = hasData ? alignUp(dataBuf.n, page) : 0;
  u64 dataVmSize = hasData ? alignUp((L.bssVA - L.relroVA) + o.bss, page) : 0;
  u64 dataFileOff = textSegSize;
  u64 dwarfFileOff = textSegSize + dataFileSize;
  u64 dwarfVA = base + textSegSize + dataVmSize;
  Vec<MachSec> dwarfSecs;
  u64 dwarfRawSize = 0;
  if (hasDwarf) {
    for (u32 k = 0; k < dsecs.n; k++) {
      if (!dsecs[k].data.n)
        continue;
      dwarfSecs.push(MachSec{dwarfSectNames[k], "__DWARF", dwarfVA + dwarfRawSize, dsecs[k].data.n,
                             (u32)(dwarfFileOff + dwarfRawSize), 0, 0, 0, S_ATTR_DEBUG});
      dwarfRawSize += dsecs[k].data.n;
    }
  }
  u64 dwarfFileSize = hasDwarf ? alignUp(dwarfRawSize, page) : 0;
  u64 dwarfVmSize = dwarfFileSize;
  u64 linkeditOff = dwarfFileOff + dwarfFileSize;
  u64 linkeditVA = dwarfVA + dwarfVmSize;

  // Build __LINKEDIT blobs
  Vec<u8> fixups, exports;
  if (x64)
    buildRebaseOps(fixups, o, L, dataSegIdx);
  else
    buildChainedFixups(fixups, dataBuf, o, L, base, segCount, dataSegIdx);

  Vec<u8> expNames;
  Vec<ExportSym> expSyms;
  if (!isExec) {
    for (u32 i = 0; i < o.funcs.n; i++)
      if (o.funcs[i].emitted && !o.funcs[i].local) {
        u32 o0 = addMName(expNames, T, S(o.funcs[i].name));
        expSyms.push(ExportSym{o0, expNames.n - 1 - o0, L.textVA + o.funcs[i].off - base});
      }
    for (u32 i = 0; i < o.dataSec.n; i++)
      if (o.dataExport[i] && o.dataName[i] && o.dataSec[i] != Global::NONE) {
        u32 o0 = addMName(expNames, T, S(o.dataName[i]));
        expSyms.push(ExportSym{o0, expNames.n - 1 - o0, sectAddr(L, o.dataSec[i]) + o.dataOff[i] - base});
      }
  }
  buildExportsTrie(exports, expNames, expSyms);

  // Build symbol table (locals first, then extdefs)
  Vec<u8> strtab;
  strtab.push((u8)0);
  Vec<NList> locals, extdefs;
  u8 textSect = 1;
  u8 roSect = hasRo ? 2 : 0;
  u8 dataSect = (o.relro.n || o.data.n) ? (u8)(textNsects + 1) : 0;
  u8 bssSect = o.bss ? (u8)(textNsects + (dataSect ? 2 : 1)) : 0;
  auto sectOf = [&](u8 s) -> u8 {
    return s == Global::RODATA ? roSect : s == Global::BSS ? bssSect
                                                           : dataSect;
  };
  for (u32 i = 0; i < o.funcs.n; i++) {
    const ObjFunc& f = o.funcs[i];
    if (!f.emitted)
      continue;
    u32 nm = addMName(strtab, T, S(f.name));
    if (!f.local)
      extdefs.push(NList{nm, (u8)(N_SECT | N_EXT), textSect, 0, L.textVA + f.off});
    else
      locals.push(NList{nm, (u8)N_SECT, textSect, 0, L.textVA + f.off});
  }
  for (u32 i = 0; i < o.dataSec.n; i++) {
    if (!o.dataName[i] || o.dataSec[i] == Global::NONE)
      continue;
    u8 sc = sectOf(o.dataSec[i]);
    if (!sc)
      continue;
    u32 nm = addMName(strtab, T, S(o.dataName[i]));
    if (o.dataExport[i])
      extdefs.push(NList{nm, (u8)(N_SECT | N_EXT), sc, 0, sectAddr(L, o.dataSec[i]) + o.dataOff[i]});
    else
      locals.push(NList{nm, (u8)N_SECT, sc, 0, sectAddr(L, o.dataSec[i]) + o.dataOff[i]});
  }
  while (strtab.n % 8)
    strtab.push((u8)0);

  u32 fixupsOff = (u32)linkeditOff;
  u32 exportsOff = fixupsOff + fixups.n;
  u32 symOff = (u32)alignUp(exportsOff + exports.n, 8);
  u32 nsyms = locals.n + extdefs.n;
  u32 strOff = symOff + nsyms * 16;
  u32 sigOff = (u32)alignUp(strOff + strtab.n, 16);
  u32 sigSz = codeSigSize(sigOff, ident);
  u64 linkeditFileSize = (sigOff + sigSz) - linkeditOff;
  u64 linkeditVmSize = alignUp(linkeditFileSize, page);

  // Deterministic UUID from code/data
  u8 uuid[32];
  sha256(o.text.n ? o.text.p : (const u8*)"", o.text.n, uuid);

  Vec<u8> img;
  // mach_header_64
  put32le(img, MH_MAGIC_64);
  put32le(img, x64 ? CPU_TYPE_X86_64 : CPU_TYPE_ARM64);
  put32le(img, x64 ? CPU_SUBTYPE_X86_64_ALL : CPU_SUBTYPE_ARM64_ALL);
  put32le(img, isExec ? MH_EXECUTE : MH_DYLIB);
  put32le(img, ncmds);
  put32le(img, cmdsSize);
  put32le(img, isExec ? (MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL | MH_PIE)
                      : (MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL | MH_NO_REEXPORTED_DYLIBS));
  put32le(img, 0);

  // Load commands
  Vec<MachSec> emptySecs;
  if (isExec)
    putSegment(img, "__PAGEZERO", 0, base, 0, 0, 0, 0, emptySecs);

  Vec<MachSec> tSecs;
  tSecs.push(MachSec{"__text", "__TEXT", L.textVA, o.text.n, (u32)textOff, 4, 0, 0, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS});
  if (hasRo)
    tSecs.push(MachSec{"__const", "__TEXT", L.roVA, o.rodata.n, (u32)roOff, 4, 0, 0, S_REGULAR});
  putSegment(img, "__TEXT", base, textSegSize, 0, textSegSize, 5, 5, tSecs);

  if (hasData) {
    Vec<MachSec> dSecs;
    if (dataBuf.n)
      dSecs.push(MachSec{"__data", "__DATA", L.relroVA, dataBuf.n, (u32)dataFileOff, 4, 0, 0, S_REGULAR});
    if (o.bss)
      dSecs.push(MachSec{"__bss", "__DATA", L.bssVA, o.bss, 0, 4, 0, 0, S_ZEROFILL});
    putSegment(img, "__DATA", L.relroVA, dataVmSize, dataFileOff, dataFileSize, 3, 3, dSecs);
  }
  if (hasDwarf)
    putSegment(img, "__DWARF", dwarfVA, dwarfVmSize, dwarfFileOff, dwarfFileSize, 1, 1, dwarfSecs);
  putSegment(img, "__LINKEDIT", linkeditVA, linkeditVmSize, linkeditOff, linkeditFileSize, 1, 1, emptySecs);

  if (!isExec)
    putDylibCmd(img, LC_ID_DYLIB, soname, 0x00010000, 0x00010000);

  if (x64) {
    // LC_DYLD_INFO_ONLY
    put32le(img, LC_DYLD_INFO_ONLY);
    put32le(img, 48);
    put32le(img, fixups.n ? fixupsOff : 0);
    put32le(img, fixups.n);
    put32le(img, 0);
    put32le(img, 0);  // bind
    put32le(img, 0);
    put32le(img, 0);  // weak_bind
    put32le(img, 0);
    put32le(img, 0);  // lazy_bind
    put32le(img, exportsOff);
    put32le(img, exports.n);
  } else {
    // LC_DYLD_CHAINED_FIXUPS
    put32le(img, LC_DYLD_CHAINED_FIXUPS);
    put32le(img, 16);
    put32le(img, fixupsOff);
    put32le(img, fixups.n);

    // LC_DYLD_EXPORTS_TRIE
    put32le(img, LC_DYLD_EXPORTS_TRIE);
    put32le(img, 16);
    put32le(img, exportsOff);
    put32le(img, exports.n);
  }

  // LC_SYMTAB
  put32le(img, LC_SYMTAB);
  put32le(img, 24);
  put32le(img, symOff);
  put32le(img, nsyms);
  put32le(img, strOff);
  put32le(img, strtab.n);

  // LC_DYSYMTAB
  put32le(img, LC_DYSYMTAB);
  put32le(img, 80);
  put32le(img, 0);
  put32le(img, locals.n);
  put32le(img, locals.n);
  put32le(img, extdefs.n);
  put32le(img, nsyms);
  put32le(img, 0);
  for (int i = 0; i < 12; i++)
    put32le(img, 0);

  if (isExec) {
    // LC_LOAD_DYLINKER
    const char* dyld = "/usr/lib/dyld";
    put32le(img, LC_LOAD_DYLINKER);
    put32le(img, 32);
    put32le(img, 12);
    appendBytes(img, (const u8*)dyld, (u32)strlen(dyld) + 1);
    while (img.n % 8)
      img.push((u8)0);
  }

  // LC_UUID
  put32le(img, LC_UUID);
  put32le(img, 24);
  appendBytes(img, uuid, 16);

  // LC_BUILD_VERSION
  putBuildVersion(img, x64 ? 0x000a0e00u : 0x000e0000u);

  if (isExec) {
    // LC_MAIN
    put32le(img, LC_MAIN);
    put32le(img, 24);
    put64le(img, textOff + o.startOff);
    put64le(img, 0);
  }

  // LC_LOAD_DYLIB
  putDylibCmd(img, LC_LOAD_DYLIB, libSys, 0x05470000, 0x00010000);

  // LC_CODE_SIGNATURE
  put32le(img, LC_CODE_SIGNATURE);
  put32le(img, 16);
  put32le(img, sigOff);
  put32le(img, sigSz);

  // Section payloads
  padTo(img, textOff);
  appendBytes(img, o.text.p, o.text.n);
  if (hasRo) {
    padTo(img, roOff);
    appendBytes(img, o.rodata.p, o.rodata.n);
  }
  padTo(img, textSegSize);
  if (hasData) {
    appendBytes(img, dataBuf.p, dataBuf.n);
    padTo(img, dwarfFileOff);
  }
  if (hasDwarf) {
    for (u32 k = 0; k < dsecs.n; k++)
      if (dsecs[k].data.n)
        appendBytes(img, dsecs[k].data.p, dsecs[k].data.n);
    padTo(img, linkeditOff);
  }

  // __LINKEDIT payload
  appendBytes(img, fixups.p, fixups.n);
  appendBytes(img, exports.p, exports.n);
  padTo(img, symOff);
  for (const NList& s : locals)
    putNList(img, s);
  for (const NList& s : extdefs)
    putNList(img, s);
  appendBytes(img, strtab.p, strtab.n);
  padTo(img, sigOff);

  // Ad-hoc SHA-256 code signature covering img[0..sigOff)
  Vec<u8> sig;
  buildCodeSignature(sig, img.p, sigOff, textSegSize, isExec, ident);
  appendBytes(img, sig.p, sig.n);
  return writeFile(path, img, isExec);
}

}  // namespace

bool writeMachoExec(const char* path, Obj& o, ObjTarget& T, u64 base, bool debug) {
  return writeMachoImage(path, o, T, base, true, nullptr, debug);
}

bool writeMachoShared(const char* path, Obj& o, ObjTarget& T, const char* soname, bool debug) {
  return writeMachoImage(path, o, T, 0, false, soname, debug);
}

bool writeMachoObject(const char* path, Obj& o, ObjTarget& T, bool debug) {
  const bool x64 = T.elfMachine == 62;
  bool hasRo = o.rodata.n != 0;
  bool hasData = o.relro.n || o.data.n;
  bool hasBss = o.bss != 0;

  // Assemble merged __DATA,__data (relro + data)
  Vec<u8> dataBuf;
  u64 dataOffInSeg = 0;
  if (hasData) {
    if (o.relro.n)
      appendBytes(dataBuf, o.relro.p, o.relro.n);
    dataOffInSeg = o.relro.n ? alignUp(o.relro.n, 16) : 0;
    if (o.data.n) {
      padTo(dataBuf, dataOffInSeg);
      appendBytes(dataBuf, o.data.p, o.data.n);
    }
  }

  // Assign 1-based section numbers
  u8 nsects = 0;
  u8 textSect = ++nsects;
  u8 roSect = hasRo ? ++nsects : 0;
  u8 dataSect = hasData ? ++nsects : 0;
  u8 bssSect = hasBss ? ++nsects : 0;

  // Virtual addresses in the single unnamed MH_OBJECT segment
  u64 textVA = 0;
  u64 roVA = alignUp(o.text.n, 16);
  u64 dataVA = alignUp(roVA + o.rodata.n, 16);
  u64 bssVA = alignUp(dataVA + dataBuf.n, 16);

  Vec<DebugSection> dsecs;
  if (debug) {
    Layout L;
    L.textVA = textVA;
    L.roVA = roVA;
    L.relroVA = dataVA;
    L.dataVA = dataVA + dataOffInSeg;
    L.bssVA = bssVA;
    L.loadVA = roVA;
    buildDwarf(o, T, L, dsecs);
    for (u32 k = 0; k < dsecs.n; k++)
      if (dsecs[k].data.n)
        ++nsects;
  }

  // Build symbol table: locals first, then extdefs (so LC_DYSYMTAB ranges are exact)
  Vec<u8> strtab;
  strtab.push((u8)0);
  Vec<NList> locals, extdefs;
  Vec<u32> funcSym, dataSym;  // temporary: (isExt << 31) | idx
  funcSym.resize(o.funcs.n);
  dataSym.resize(o.dataSec.n);

  for (u32 i = 0; i < o.funcs.n; i++) {
    const ObjFunc& f = o.funcs[i];
    if (!f.emitted)
      continue;
    u32 nm = addMName(strtab, T, S(f.name));
    if (!f.local) {
      funcSym[i] = 0x80000000u | extdefs.n;
      extdefs.push(NList{nm, (u8)(N_SECT | N_EXT), textSect, 0, textVA + f.off});
    } else {
      funcSym[i] = locals.n;
      locals.push(NList{nm, (u8)N_SECT, textSect, 0, textVA + f.off});
    }
  }
  for (u32 i = 0; i < o.dataSec.n; i++) {
    u8 sec = o.dataSec[i];
    if (sec == Global::NONE)
      continue;
    u8 msect = sec == Global::RODATA ? roSect : sec == Global::BSS ? bssSect
                                                                   : dataSect;
    u64 addr = sec == Global::RODATA  ? roVA + o.dataOff[i]
               : sec == Global::RELRO ? dataVA + o.dataOff[i]
               : sec == Global::DATA  ? dataVA + dataOffInSeg + o.dataOff[i]
                                      : bssVA + o.dataOff[i];
    if (o.dataExport[i] && o.dataName[i]) {
      dataSym[i] = 0x80000000u | extdefs.n;
      extdefs.push(NList{addMName(strtab, T, S(o.dataName[i])), (u8)(N_SECT | N_EXT), msect, 0, addr});
    } else {
      u32 nm;
      if (o.dataName[i]) {
        nm = addMName(strtab, T, S(o.dataName[i]));
      } else {
        char buf[32];
        snprintf(buf, sizeof buf, "L_g%u", i);
        nm = addStr(strtab, buf);
      }
      dataSym[i] = locals.n;
      locals.push(NList{nm, (u8)N_SECT, msect, 0, addr});
    }
  }
  while (strtab.n % 8)
    strtab.push((u8)0);

  auto symIdx = [&](u8 skind, u32 sym) -> u32 {
    u32 raw = skind == RS_FUNC ? funcSym[sym] : dataSym[sym];
    return (raw & 0x80000000u) ? locals.n + (raw & 0x7fffffffu) : raw;
  };

  // Build Mach-O relocations for __text, __data, and __DWARF
  struct MRel {
    u32 addr, bits;
  };
  auto mkRel = [](u32 addr, u32 symnum, u32 pcrel, u32 len, u32 ext, u32 type) -> MRel {
    return MRel{addr, (symnum & 0xffffffu) | (pcrel << 24) | (len << 25) | (ext << 27) | (type << 28)};
  };
  Vec<MRel> textRels, dataRels;
  Vec<MRel> dbgRels[DS_COUNT];
  auto pushAddend = [&](u32 off, i64 add) {
    if (!add)
      return;
    if (add < -(1ll << 23) || add >= (1ll << 23))
      fatal("arm64 mach-o relocation addend out of range");
    textRels.push(mkRel(off, (u32)add & 0xffffffu, 0, 2, 0, ARM64_RELOC_ADDEND));
  };
  for (const Reloc& r : o.relocs) {
    u32 s = symIdx(r.skind, r.sym);
    if (x64) {
      i64 add = r.addend + 4;
      setN(&o.text[r.off], (u64)(u32)add, 4, false);
      u32 rtype = r.kind == x86::REL_CALL32 ? X86_64_RELOC_BRANCH : X86_64_RELOC_SIGNED;
      textRels.push(mkRel(r.off, s, 1, 2, 1, rtype));
    } else if (r.kind == arm::REL_CALL26 || r.kind == arm::REL_JUMP26) {
      textRels.push(mkRel(r.off, s, 1, 2, 1, ARM64_RELOC_BRANCH26));
    } else if (r.kind == arm::REL_ADRP || r.kind >= arm::REL_LO12) {
      pushAddend(r.off, r.addend);
      textRels.push(mkRel(r.off, s, r.kind == arm::REL_ADRP ? 1 : 0, 2, 1,
                          r.kind == arm::REL_ADRP ? ARM64_RELOC_PAGE21 : ARM64_RELOC_PAGEOFF12));
    } else {
      pushAddend(r.off, r.addend);
      textRels.push(mkRel(r.off, s, 1, 2, 1, ARM64_RELOC_PAGE21));
      pushAddend(r.off + 4, r.addend);
      textRels.push(mkRel(r.off + 4, s, 0, 2, 1, ARM64_RELOC_PAGEOFF12));
    }
  }
  for (const DataReloc& r : o.dataRelocs) {
    u32 off = (u32)((r.sect == Global::RELRO ? 0 : dataOffInSeg) + r.off);
    setN(dataBuf.p + off, (u64)r.addend, 8, false);
    dataRels.push(mkRel(off, symIdx(r.skind, r.sym), 0, 3, 1, ARM64_RELOC_UNSIGNED));
  }
  for (u32 k = 0; k < dsecs.n; k++) {
    if (!dsecs[k].data.n)
      continue;
    for (const DwarfFix& fix : dsecs[k].fixes) {
      if (fix.target < DS_COUNT)
        continue;
      u8 msect = fix.target == DS_TEXT     ? textSect
                 : fix.target == DS_RODATA ? roSect
                 : fix.target == DS_BSS    ? bssSect
                                           : dataSect;
      dbgRels[k].push(mkRel(fix.off, msect, 0, fix.size == 8 ? 3u : 2u, 0, ARM64_RELOC_UNSIGNED));
    }
  }

  // Load commands: LC_SEGMENT_64 + LC_BUILD_VERSION + LC_SYMTAB + LC_DYSYMTAB
  u32 segCmdSz = 72 + nsects * 80;
  u32 cmdsSize = segCmdSz + 24 + 24 + 80;
  u32 fileBase = (u32)alignUp(32 + cmdsSize, 16);
  u32 textOff = fileBase;
  u32 roOff = (u32)(fileBase + roVA);
  u32 dataOff = (u32)(fileBase + dataVA);
  u64 fileCursor = dataVA + dataBuf.n;
  u64 vmCursor = hasBss ? bssVA + o.bss : fileCursor;
  u64 dbgVA[DS_COUNT] = {};
  u32 dbgOff[DS_COUNT] = {};
  for (u32 k = 0; k < dsecs.n; k++) {
    if (!dsecs[k].data.n)
      continue;
    dbgVA[k] = vmCursor;
    dbgOff[k] = (u32)(fileBase + fileCursor);
    vmCursor += dsecs[k].data.n;
    fileCursor += dsecs[k].data.n;
  }
  u32 segFileSize = (u32)fileCursor;
  u64 segVmSize = vmCursor;

  u32 relStart = (u32)alignUp(fileBase + segFileSize, 8);
  u32 relCursor = relStart;
  u32 textRelOff = textRels.n ? relCursor : 0;
  relCursor += textRels.n * 8;
  u32 dataRelOff = dataRels.n ? relCursor : 0;
  relCursor += dataRels.n * 8;
  u32 dbgRelOff[DS_COUNT] = {};
  for (u32 k = 0; k < dsecs.n; k++) {
    if (!dsecs[k].data.n)
      continue;
    dbgRelOff[k] = dbgRels[k].n ? relCursor : 0;
    relCursor += dbgRels[k].n * 8;
  }
  u32 symOff = (u32)alignUp(relCursor, 8);
  u32 nsyms = locals.n + extdefs.n;
  u32 strOff = symOff + nsyms * 16;

  Vec<u8> img;
  put32le(img, MH_MAGIC_64);
  put32le(img, x64 ? CPU_TYPE_X86_64 : CPU_TYPE_ARM64);
  put32le(img, x64 ? CPU_SUBTYPE_X86_64_ALL : CPU_SUBTYPE_ARM64_ALL);
  put32le(img, MH_OBJECT);
  put32le(img, 4);
  put32le(img, cmdsSize);
  put32le(img, 0);
  put32le(img, 0);

  Vec<MachSec> secs;
  secs.push(MachSec{"__text", "__TEXT", textVA, o.text.n, textOff, 4, textRelOff, textRels.n,
                    S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS});
  if (hasRo)
    secs.push(MachSec{"__const", "__TEXT", roVA, o.rodata.n, roOff, 4, 0, 0, S_REGULAR});
  if (hasData)
    secs.push(MachSec{"__data", "__DATA", dataVA, dataBuf.n, dataOff, 4, dataRelOff, dataRels.n, S_REGULAR});
  if (hasBss)
    secs.push(MachSec{"__bss", "__DATA", bssVA, o.bss, 0, 4, 0, 0, S_ZEROFILL});
  for (u32 k = 0; k < dsecs.n; k++)
    if (dsecs[k].data.n)
      secs.push(MachSec{dwarfSectNames[k], "__DWARF", dbgVA[k], dsecs[k].data.n, dbgOff[k], 0, dbgRelOff[k], dbgRels[k].n, S_ATTR_DEBUG});
  putSegment(img, "", 0, segVmSize, fileBase, segFileSize, 7, 7, secs);

  putBuildVersion(img, x64 ? 0x000a0e00u : 0x000e0000u);

  put32le(img, LC_SYMTAB);
  put32le(img, 24);
  put32le(img, symOff);
  put32le(img, nsyms);
  put32le(img, strOff);
  put32le(img, strtab.n);

  put32le(img, LC_DYSYMTAB);
  put32le(img, 80);
  put32le(img, 0);
  put32le(img, locals.n);
  put32le(img, locals.n);
  put32le(img, extdefs.n);
  put32le(img, nsyms);
  put32le(img, 0);
  for (int i = 0; i < 12; i++)
    put32le(img, 0);

  padTo(img, textOff);
  appendBytes(img, o.text.p, o.text.n);
  if (hasRo) {
    padTo(img, roOff);
    appendBytes(img, o.rodata.p, o.rodata.n);
  }
  if (hasData) {
    padTo(img, dataOff);
    appendBytes(img, dataBuf.p, dataBuf.n);
  }
  for (u32 k = 0; k < dsecs.n; k++)
    if (dsecs[k].data.n) {
      padTo(img, dbgOff[k]);
      appendBytes(img, dsecs[k].data.p, dsecs[k].data.n);
    }
  padTo(img, relStart);
  for (const MRel& r : textRels) {
    put32le(img, r.addr);
    put32le(img, r.bits);
  }
  for (const MRel& r : dataRels) {
    put32le(img, r.addr);
    put32le(img, r.bits);
  }
  for (u32 k = 0; k < dsecs.n; k++)
    for (const MRel& r : dbgRels[k]) {
      put32le(img, r.addr);
      put32le(img, r.bits);
    }
  padTo(img, symOff);
  for (const NList& s : locals)
    putNList(img, s);
  for (const NList& s : extdefs)
    putNList(img, s);
  appendBytes(img, strtab.p, strtab.n);
  return writeFile(path, img, false);
}
