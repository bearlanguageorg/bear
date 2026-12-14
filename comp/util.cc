// rivr - basic containers, arena, string interning, diagnostics
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "util.h"
#include <cstdarg>

StrTab strtab;
Vec<SrcFile> srcFiles;

void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "rivr: ");
  vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  va_end(ap);
  exit(1);
}

VecMem vecGrow(void* p, u32 cap, u32 c, size_t sz) {
  if (c > 0x80000000u)
    fatal("out of memory");
  // the first allocation fills a 24 to 32 byte chunk, or is the request
  u32 initCap = sz >= 16 ? 2 : sz >= 8 ? 3
                           : sz >= 4   ? 6
                                       : 8;
  u64 nc = cap ? (u64)cap * 2 : (u64)(c > initCap ? c : initCap);
  while (nc < c)
    nc *= 2;
  if (nc > 0x80000000u)
    nc = 0x80000000u;
  void* np = realloc(p, (size_t)nc * sz);
  if (!np)
    fatal("out of memory");
  return {np, (u32)nc};
}

VecMem smallVecGrow(void* p, const void* inl, u32 n, u32 cap, u32 c, size_t sz) {
  VecMem m = vecGrow(p == inl ? nullptr : p, cap, c, sz);
  if (p == inl && n)
    memcpy(m.p, inl, (size_t)n * sz);
  return m;
}

void smallVecGrowRaw(VecRaw* v, const void* inl, u32 c, size_t sz) {
  VecMem m = smallVecGrow(v->p, inl, v->n, v->cap, c, sz);
  v->p = m.p;
  v->cap = m.cap;
}

void smallVecPush4(VecRaw* v, const void* inl, u32 val) {
  if (v->n == v->cap)
    smallVecGrowRaw(v, inl, v->n + 1, 4);
  ((u32*)v->p)[v->n++] = val;
}

void smallVecPush8(VecRaw* v, const void* inl, u64 val) {
  if (v->n == v->cap)
    smallVecGrowRaw(v, inl, v->n + 1, 8);
  ((u64*)v->p)[v->n++] = val;
}

void smallVecPushBytes(VecRaw* v, const void* inl, const void* elem, size_t sz) {
  if (v->n == v->cap) {
    const u8* e = (const u8*)elem;
    const u8* base = (const u8*)v->p;
    bool inside = base && e >= base && e < base + (size_t)v->n * sz;
    size_t off = inside ? (size_t)(e - base) : 0;
    smallVecGrowRaw(v, inl, v->n + 1, sz);
    memcpy((u8*)v->p + (size_t)v->n * sz, inside ? (const u8*)v->p + off : e, sz);
    v->n++;
    return;
  }
  memcpy((u8*)v->p + (size_t)v->n * sz, elem, sz);
  v->n++;
}

void smallVecInsertRaw(VecRaw* v, const void* inl, u32 i, const void* elem, size_t sz) {
  const u8* e = (const u8*)elem;
  const u8* base = (const u8*)v->p;
  bool inside = base && e >= base && e < base + (size_t)v->n * sz;
  size_t off = inside ? (size_t)(e - base) : 0;
  if (v->n == v->cap)
    smallVecGrowRaw(v, inl, v->n + 1, sz);
  u8* dst = (u8*)v->p + (size_t)i * sz;
  if (i < v->n) {
    if (inside && off >= (size_t)i * sz)
      off += sz;
    memmove(dst + sz, dst, (size_t)(v->n - i) * sz);
  }
  memcpy(dst, inside ? (const u8*)v->p + off : e, sz);
  v->n++;
}

void smallVecResizeZeroRaw(VecRaw* v, const void* inl, u32 m, size_t sz) {
  if (m < v->n) {
    v->n = m;
    return;
  }
  if (m > v->cap)
    smallVecGrowRaw(v, inl, m, sz);
  if (m > v->n)
    memset((u8*)v->p + (size_t)v->n * sz, 0, (size_t)(m - v->n) * sz);
  v->n = m;
}

void vecGrowRaw(VecRaw* v, u32 c, size_t sz) {
  VecMem m = vecGrow(v->p, v->cap, c, sz);
  v->p = m.p;
  v->cap = m.cap;
}

void vecReserveRaw(VecRaw* v, u32 c, size_t sz) {
  if (c > v->cap)
    vecGrowRaw(v, c, sz);
}

void vecPushRaw(VecRaw* v, const void* elem, size_t sz) {
  const u8* e = (const u8*)elem;
  const u8* base = (const u8*)v->p;
  bool inside = base && e >= base && e < base + (size_t)v->n * sz;
  size_t off = inside ? (size_t)(e - base) : 0;
  vecGrowRaw(v, v->n + 1, sz);
  memcpy((u8*)v->p + (size_t)v->n * sz, inside ? (const u8*)v->p + off : e, sz);
  v->n++;
}

void vecPush1(VecRaw* v, u8 val) {
  if (v->n == v->cap)
    vecGrowRaw(v, v->n + 1, 1);
  ((u8*)v->p)[v->n++] = val;
}

void vecPush2(VecRaw* v, u16 val) {
  if (v->n == v->cap)
    vecGrowRaw(v, v->n + 1, 2);
  ((u16*)v->p)[v->n++] = val;
}

void vecPush4(VecRaw* v, u32 val) {
  if (v->n == v->cap)
    vecGrowRaw(v, v->n + 1, 4);
  ((u32*)v->p)[v->n++] = val;
}

void vecPush8(VecRaw* v, u64 val) {
  if (v->n == v->cap)
    vecGrowRaw(v, v->n + 1, 8);
  ((u64*)v->p)[v->n++] = val;
}

void vecPush16(VecRaw* v, const void* elem) {
  if (v->n == v->cap) {
    vecPushRaw(v, elem, 16);
    return;
  }
  memcpy((u8*)v->p + ((size_t)v->n << 4), elem, 16);
  v->n++;
}

void vecPushBytes(VecRaw* v, const void* elem, size_t sz) {
  if (v->n == v->cap) {
    vecPushRaw(v, elem, sz);
    return;
  }
  u8* dst = (u8*)v->p + (size_t)v->n * sz;
  switch (sz) {
  case 12: memcpy(dst, elem, 12); break;
  case 16: memcpy(dst, elem, 16); break;
  case 24: memcpy(dst, elem, 24); break;
  case 32: memcpy(dst, elem, 32); break;
  case 40: memcpy(dst, elem, 40); break;
  case 48: memcpy(dst, elem, 48); break;
  case 64: memcpy(dst, elem, 64); break;
  default: memcpy(dst, elem, sz); break;
  }
  v->n++;
}

void vecResetRaw(VecRaw* v) {
  free(v->p);
  v->p = nullptr;
  v->n = v->cap = 0;
}

void vecClearVecRaw(VecRaw* v) {
  VecRaw* a = (VecRaw*)v->p;
  for (u32 i = 0; i < v->n; i++)
    free(a[i].p);
  v->n = 0;
}

void vecResetVecRaw(VecRaw* v) {
  vecClearVecRaw(v);
  vecResetRaw(v);
}

void vecResizeVecRaw(VecRaw* v, u32 m) {
  VecRaw* a = (VecRaw*)v->p;
  if (m < v->n) {
    for (u32 i = m; i < v->n; i++)
      free(a[i].p);
    v->n = m;
    return;
  }
  if (m > v->cap) {
    vecGrowRaw(v, m, sizeof(VecRaw));
    a = (VecRaw*)v->p;
  }
  if (m > v->n)
    memset(a + v->n, 0, (size_t)(m - v->n) * sizeof(VecRaw));
  v->n = m;
}

void vecResizeZeroRaw(VecRaw* v, u32 m, size_t sz) {
  if (m < v->n) {
    v->n = m;
    return;
  }
  if (m > v->cap)
    vecGrowRaw(v, m, sz);
  if (m > v->n)
    memset((u8*)v->p + (size_t)v->n * sz, 0, (size_t)(m - v->n) * sz);
  v->n = m;
}

void* vecAddZeroRaw(VecRaw* v, size_t sz) {
  if (v->n == v->cap)
    vecGrowRaw(v, v->n + 1, sz);
  void* dst = (u8*)v->p + (size_t)v->n * sz;
  memset(dst, 0, sz);
  v->n++;
  return dst;
}

void vecFill1(VecRaw* v, u8 val) {
  if (v->n)
    memset(v->p, val, v->n);
}

void vecFill2(VecRaw* v, u16 val) {
  u16* p = (u16*)v->p;
  for (u32 i = 0; i < v->n; i++)
    p[i] = val;
}

void vecFill4(VecRaw* v, u32 val) {
  u32* p = (u32*)v->p;
  for (u32 i = 0; i < v->n; i++)
    p[i] = val;
}

void vecFill8(VecRaw* v, u64 val) {
  u64* p = (u64*)v->p;
  for (u32 i = 0; i < v->n; i++)
    p[i] = val;
}

void vecAssign1(VecRaw* v, u32 m, u8 val) {
  if (m > v->cap)
    vecGrowRaw(v, m, 1);
  v->n = m;
  if (m)
    memset(v->p, val, m);
}

void vecAssign2(VecRaw* v, u32 m, u16 val) {
  if (m > v->cap)
    vecGrowRaw(v, m, 2);
  v->n = m;
  vecFill2(v, val);
}

void vecAssign4(VecRaw* v, u32 m, u32 val) {
  if (m > v->cap)
    vecGrowRaw(v, m, 4);
  v->n = m;
  vecFill4(v, val);
}

void vecAssign8(VecRaw* v, u32 m, u64 val) {
  if (m > v->cap)
    vecGrowRaw(v, m, 8);
  v->n = m;
  vecFill8(v, val);
}

void vecInsertRaw(VecRaw* v, u32 i, const void* elem, size_t sz) {
  const u8* e = (const u8*)elem;
  const u8* base = (const u8*)v->p;
  bool inside = base && e >= base && e < base + (size_t)v->n * sz;
  size_t off = inside ? (size_t)(e - base) : 0;
  if (v->n == v->cap)
    vecGrowRaw(v, v->n + 1, sz);
  u8* dst = (u8*)v->p + (size_t)i * sz;
  if (i < v->n) {
    if (inside && off >= (size_t)i * sz)
      off += sz;
    memmove(dst + sz, dst, (size_t)(v->n - i) * sz);
  }
  memcpy(dst, inside ? (const u8*)v->p + off : e, sz);
  v->n++;
}

void vecEraseRaw(VecRaw* v, u32 i, size_t sz) {
  u8* dst = (u8*)v->p + (size_t)i * sz;
  if (i + 1 < v->n)
    memmove(dst, dst + sz, (size_t)(v->n - i - 1) * sz);
  v->n--;
}

void trimVecRaw(VecRaw* v, size_t sz, u32 maxBytes) {
  if ((size_t)v->cap * sz > maxBytes)
    vecResetRaw(v);
}

void trimNestedVecRaw(VecRaw* v, size_t innerSz, u32 maxOuter, u32 maxInnerBytes) {
  if (v->cap > maxOuter) {
    vecResetVecRaw(v);
    return;
  }
  VecRaw* a = (VecRaw*)v->p;
  for (u32 i = 0; i < v->n; i++)
    if ((size_t)a[i].cap * innerSz > maxInnerBytes)
      vecResetRaw(&a[i]);
    else
      a[i].n = 0;
}

void trimVecTable(void* base, const TrimSlot* slots, u32 n, u32 maxBytes) {
  u8* p = (u8*)base;
  for (u32 i = 0; i < n; i++)
    trimVecRaw((VecRaw*)(p + slots[i].off), slots[i].sz, maxBytes);
}

void putN(Vec<u8>& b, u64 v, u32 bytes, bool be) {
  b.reserve(b.n + bytes);
  setN(b.p + b.n, v, bytes, be);
  b.n += bytes;
}

void put16(Vec<u8>& b, u64 v) { putN(b, v, 2, false); }
void put32(Vec<u8>& b, u64 v) { putN(b, v, 4, false); }
void put64(Vec<u8>& b, u64 v) { putN(b, v, 8, false); }

void appendBytes(Vec<u8>& dst, const void* src, u32 n) {
  if (!n)
    return;
  dst.reserve(dst.n + n);
  memcpy(dst.p + dst.n, src, n);
  dst.n += n;
}

void putStr(Vec<u8>& b, std::string_view s) { appendBytes(b, s.data(), (u32)s.size()); }

u32 putZStr(Vec<u8>& b, std::string_view s) {
  u32 o = b.n;
  appendBytes(b, s.data(), (u32)s.size());
  b.push((u8)0);
  return o;
}

u32 putZStr(Vec<u8>& b, const char* s) { return putZStr(b, std::string_view(s)); }

void putPad(Vec<u8>& b, u32 n) {
  if (!n)
    return;
  b.reserve(b.n + n);
  memset(b.p + b.n, 0, n);
  b.n += n;
}

void padTo(Vec<u8>& b, u64 n) {
  if (b.n < n)
    putPad(b, (u32)(n - b.n));
}

static void msortRecBytes(u8* a, u8* tmp, u32 n, u32 es, bool (*less)(const void*, const void*, void*), void* ctx) {
  if (n <= 16) {
    for (u32 i = 1; i < n; i++) {
      u8* ai = a + (size_t)i * es;
      if (!less(ai, ai - es, ctx))
        continue;
      memcpy(tmp, ai, es);
      u32 j = i;
      do {
        memcpy(a + (size_t)j * es, a + (size_t)(j - 1) * es, es);
        j--;
      } while (j > 0 && less(tmp, a + (size_t)(j - 1) * es, ctx));
      memcpy(a + (size_t)j * es, tmp, es);
    }
    return;
  }
  u32 h = n / 2;
  msortRecBytes(a, tmp, h, es, less, ctx);
  msortRecBytes(a + (size_t)h * es, tmp, n - h, es, less, ctx);
  if (!less(a + (size_t)h * es, a + (size_t)(h - 1) * es, ctx))
    return;
  u32 i = 0, j = h, k = 0;
  while (i < h && j < n) {
    u8* src = less(a + (size_t)j * es, a + (size_t)i * es, ctx) ? a + (size_t)(j++) * es : a + (size_t)(i++) * es;
    memcpy(tmp + (size_t)(k++) * es, src, es);
  }
  if (i < h) {
    memcpy(tmp + (size_t)k * es, a + (size_t)i * es, (size_t)(h - i) * es);
    k += h - i;
  }
  memcpy(a, tmp, (size_t)k * es);
}

void msortBytes(void* a, u32 n, u32 elemSize, bool (*less)(const void*, const void*, void*), void* ctx) {
  if (n < 2)
    return;
  alignas(std::max_align_t) u8 sbuf[512];
  size_t need = n <= 16 ? (size_t)elemSize : (size_t)n * elemSize;
  u8* tmp = need <= sizeof(sbuf) ? sbuf : (u8*)malloc(need);
  if (!tmp)
    fatal("out of memory");
  msortRecBytes((u8*)a, tmp, n, elemSize, less, ctx);
  if (tmp != sbuf)
    free(tmp);
}

SlabChunk* slabAllocSlow(SlabChunk* head, size_t hdrSize, size_t elemSize, u32 initCap, u32 maxCap) {
  u32 cap = head ? head->cap * 2 : initCap;
  if (cap > maxCap)
    cap = maxCap;
  SlabChunk* c = (SlabChunk*)malloc(hdrSize + (size_t)cap * elemSize);
  if (!c)
    fatal("out of memory");
  c->next = head;
  c->n = 0;
  c->cap = cap;
  return c;
}

Arena::~Arena() { reset(); }

void Arena::reset() {
  for (u32 i = dtors.n; i-- > 0;)
    dtors[i].fn(dtors[i].obj);
  dtors.reset();
  while (head) {
    Chunk* n = head->next;
    free(head);
    head = n;
  }
}

void* Arena::alloc(size_t sz, size_t align) {
  if (head) {
    uintptr_t base = (uintptr_t)(head + 1);
    uintptr_t p = (base + head->used + align - 1) & ~(uintptr_t)(align - 1);
    if (p + sz <= base + head->size) {
      head->used = p + sz - base;
      return (void*)p;
    }
  }
  size_t next = head ? head->size * 2 : 4096;
  if (next > 64 * 1024)
    next = 64 * 1024;
  size_t csz = sz + align > next ? sz + align : next;
  Chunk* c = (Chunk*)malloc(sizeof(Chunk) + csz);
  if (!c)
    fatal("out of memory");
  c->next = head;
  c->size = csz;
  c->used = 0;
  head = c;
  return alloc(sz, align);
}

void* Arena::copySlice(const void* p, u32 n, size_t sz, size_t align) {
  if (!n)
    return nullptr;
  void* dst = alloc(sz * n, align);
  memcpy(dst, p, sz * n);
  return dst;
}

static u32 fnv(const char* s, u32 len) {
  u32 h = 2166136261u;
  for (u32 i = 0; i < len; i++)
    h = (h ^ (u8)s[i]) * 16777619u;
  return h;
}

void StrTab::place(u32 id) {
  u32 mask = table.n - 1;
  for (u32 i = ents[id].hash & mask;; i = (i + 1) & mask)
    if (!table[i]) {
      table[i] = id + 1;
      return;
    }
}

// Sym 0 is the empty string, so it means "no name" (labels, bases) and no
// identifier is 0
Sym StrTab::intern(const char* s, u32 len) {
  if (!table.n) {
    table.resize(1024);
    char* z = (char*)mem.alloc(1, 1);
    z[0] = 0;
    ents.push(Ent{z, 0, fnv(z, 0)});
    place(0);
  }
  u32 h = fnv(s, len), mask = table.n - 1;
  for (u32 i = h & mask;; i = (i + 1) & mask) {
    u32 id = table[i];
    if (!id)
      break;
    Ent& e = ents[id - 1];
    if (e.hash == h && std::string_view(e.s, e.len) == std::string_view(s, len))
      return id - 1;
  }
  char* c = (char*)mem.alloc(len + 1, 1);
  memcpy(c, s, len);
  c[len] = 0;
  ents.push(Ent{c, len, h});
  u32 id = ents.n - 1;
  if (ents.n * 2 > table.n) {
    u32 nt = table.n * 2;
    table.clear();
    table.resize(nt);
    for (u32 k = 0; k < ents.n; k++)
      place(k);
  } else {
    place(id);
  }
  return id;
}

Sym StrTab::internf(const char* fmt, ...) {
  char buf[256];
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) {
    va_end(ap2);
    return intern("", 0);
  }
  if ((size_t)n < sizeof(buf)) {
    va_end(ap2);
    return intern(buf, (u32)n);
  }
  Vec<char> big;
  big.resize((u32)n + 1);
  vsnprintf(big.p, big.n, fmt, ap2);
  va_end(ap2);
  return intern(big.p, (u32)n);
}

const char* nthStr(const char* pool, u32 idx) {
  const char* p = pool;
  for (u32 i = 0; i < idx; i++)
    p += strlen(p) + 1;
  return p;
}

StrBuf& StrBuf::put(std::string_view s) {
  if (!s.empty()) {
    u32 nn = buf.n + (u32)s.size();
    if (nn + 1 > buf.cap)
      buf.grow(nn + 1);
    memcpy(buf.p + buf.n, s.data(), s.size());
    buf.n = nn;
    buf.p[nn] = 0;
  }
  return *this;
}

StrBuf& StrBuf::put(const char* s) {
  return s ? put(std::string_view(s)) : *this;
}

StrBuf& StrBuf::put(char c) {
  if (buf.n + 2 > buf.cap)
    buf.grow(buf.n + 2);
  buf.p[buf.n++] = c;
  buf.p[buf.n] = 0;
  return *this;
}

StrBuf& StrBuf::putU64(u64 v) {
  char tmp[24];
  u32 i = sizeof(tmp);
  do {
    tmp[--i] = (char)('0' + v % 10);
    v /= 10;
  } while (v);
  return put(std::string_view(tmp + i, sizeof(tmp) - i));
}

StrBuf& StrBuf::putN(char c, u32 n) {
  if (n) {
    u32 nn = buf.n + n;
    if (nn + 1 > buf.cap)
      buf.grow(nn + 1);
    memset(buf.p + buf.n, c, n);
    buf.n = nn;
    buf.p[nn] = 0;
  }
  return *this;
}
