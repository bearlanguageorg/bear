// rivr - basic containers, arena, string interning, diagnostics
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <new>
#include <utility>
#include <type_traits>
#include <string_view>
#ifdef _MSC_VER
#include "msvc/gnu.h"
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;

// the element count of an array, so loops over it name no literal size
template <class T, size_t N>
constexpr u32 countof(const T (&)[N]) {
  return N;
}

// NUL-delimited string pool helpers (each entry ends with '\0')
template <size_t N>
constexpr u32 countStrs(const char (&s)[N]) {
  u32 n = 0;
  for (size_t i = 0; i + 1 < N; i++)
    if (!s[i])
      n++;
  return n;
}
const char* nthStr(const char* pool, u32 idx);

#ifndef RIVR_NOINLINE
#if defined(__GNUC__) && !defined(__clang__)
#define RIVR_NOINLINE __attribute__((noinline, noclone))
#elif defined(__GNUC__) || defined(__clang__)
#define RIVR_NOINLINE __attribute__((noinline))
#else
#define RIVR_NOINLINE
#endif
#endif

[[noreturn]] void fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// a Vec's storage grown to at least c elements of sz bytes; out of line, so
// a push carries no growth code
struct VecMem {
  void* p;
  u32 cap;
};
struct VecRaw {
  void* p;
  u32 n, cap;
};
VecMem vecGrow(void* p, u32 cap, u32 c, size_t sz) __attribute__((cold));
VecMem smallVecGrow(void* p, const void* inl, u32 n, u32 cap, u32 c, size_t sz) __attribute__((cold));
void smallVecGrowRaw(VecRaw* v, const void* inl, u32 c, size_t sz) __attribute__((cold));
void smallVecPush4(VecRaw* v, const void* inl, u32 val);
void smallVecPush8(VecRaw* v, const void* inl, u64 val);
void smallVecPushBytes(VecRaw* v, const void* inl, const void* elem, size_t sz);
void smallVecInsertRaw(VecRaw* v, const void* inl, u32 i, const void* elem, size_t sz);
void smallVecResizeZeroRaw(VecRaw* v, const void* inl, u32 m, size_t sz);
void vecGrowRaw(VecRaw* v, u32 c, size_t sz) __attribute__((cold));
void vecReserveRaw(VecRaw* v, u32 c, size_t sz);
void vecPushRaw(VecRaw* v, const void* elem, size_t sz) __attribute__((cold));
void vecPush1(VecRaw* v, u8 val);
void vecPush2(VecRaw* v, u16 val);
void vecPush4(VecRaw* v, u32 val);
void vecPush8(VecRaw* v, u64 val);
void vecPush16(VecRaw* v, const void* elem);
void vecPushBytes(VecRaw* v, const void* elem, size_t sz);
void vecResetRaw(VecRaw* v);
void vecClearVecRaw(VecRaw* v);
void vecResetVecRaw(VecRaw* v);
void vecResizeVecRaw(VecRaw* v, u32 m);
void vecResizeZeroRaw(VecRaw* v, u32 m, size_t sz);
void* vecAddZeroRaw(VecRaw* v, size_t sz);
void vecFill1(VecRaw* v, u8 val);
void vecFill2(VecRaw* v, u16 val);
void vecFill4(VecRaw* v, u32 val);
void vecFill8(VecRaw* v, u64 val);
void vecAssign1(VecRaw* v, u32 m, u8 val);
void vecAssign2(VecRaw* v, u32 m, u16 val);
void vecAssign4(VecRaw* v, u32 m, u32 val);
void vecAssign8(VecRaw* v, u32 m, u64 val);
void vecInsertRaw(VecRaw* v, u32 i, const void* elem, size_t sz);
void vecEraseRaw(VecRaw* v, u32 i, size_t sz);
void trimVecRaw(VecRaw* v, size_t sz, u32 maxBytes = 16384);
void trimNestedVecRaw(VecRaw* v, size_t innerSz, u32 maxOuter = 64, u32 maxInnerBytes = 4096);
struct TrimSlot {
  u16 off, sz;
};
void trimVecTable(void* base, const TrimSlot* slots, u32 n, u32 maxBytes = 16384);
#define TRIM_SLOT(S, f) \
  TrimSlot { (u16) offsetof(S, f), (u16)sizeof(((S*)0)->f[0]) }

// growable array; T must be trivially relocatable (PODs, pointers, Vec),
// which excludes std::string
template <class A, class B>
struct Pair {
  A first;
  B second;
  bool operator==(const Pair& o) const { return first == o.first && second == o.second; }
  bool operator!=(const Pair& o) const { return !(*this == o); }
};
template <class A, class B>
inline Pair<A, B> makePair(A a, B b) {
  return {a, b};
}

template <class T>
struct Vec;
template <class T, class = void>
struct IsRelocatable : std::is_trivially_copyable<T> {};
template <class T>
struct IsRelocatable<Vec<T>> : std::true_type {};
template <class A, class B>
struct IsRelocatable<Pair<A, B>>
    : std::integral_constant<bool, IsRelocatable<A>::value && IsRelocatable<B>::value> {};
template <class T>
struct IsRelocatable<T, std::enable_if_t<T::relocatable>> : std::true_type {};

template <class T, class = void>
struct IsZeroInit : std::is_trivially_default_constructible<T> {};
template <class T>
struct IsZeroInit<Vec<T>> : std::true_type {};
template <class A, class B>
struct IsZeroInit<Pair<A, B>>
    : std::integral_constant<bool, IsZeroInit<A>::value && IsZeroInit<B>::value> {};
template <class T>
struct IsZeroInit<T, std::enable_if_t<T::zeroInit>> : std::true_type {};

template <class T>
struct IsPodVec : std::false_type {};
template <class U>
struct IsPodVec<Vec<U>> : std::is_trivially_destructible<U> {};

template <class T>
struct Vec {
  T* p = nullptr;
  u32 n = 0, cap = 0;

  Vec() = default;
  Vec(const Vec&) = delete;
  Vec& operator=(const Vec&) = delete;
  Vec(Vec&& o) : p(o.p), n(o.n), cap(o.cap) {
    o.p = nullptr;
    o.n = o.cap = 0;
  }
  Vec& operator=(Vec&& o) {
    if (this != &o) {
      reset();
      p = o.p;
      n = o.n;
      cap = o.cap;
      o.p = nullptr;
      o.n = o.cap = 0;
    }
    return *this;
  }
  __attribute__((noinline)) void resetObj() {
    for (u32 i = 0; i < n; i++)
      p[i].~T();
    vecResetRaw(raw());
  }
  ~Vec() {
    if constexpr (std::is_trivially_destructible<T>::value)
      free((void*)p);
    else if constexpr (IsPodVec<T>::value)
      vecResetVecRaw(raw());
    else
      resetObj();
  }

  VecRaw* raw() {
    static_assert(sizeof(Vec<T>) == sizeof(VecRaw), "VecRaw layout");
    return (VecRaw*)this;
  }
  void clear() {
    if constexpr (IsPodVec<T>::value)
      vecClearVecRaw(raw());
    else {
      if constexpr (!std::is_trivially_destructible<T>::value)
        for (u32 i = 0; i < n; i++)
          p[i].~T();
      n = 0;
    }
  }
  void reset() {
    if constexpr (std::is_trivially_destructible<T>::value)
      vecResetRaw(raw());
    else if constexpr (IsPodVec<T>::value)
      vecResetVecRaw(raw());
    else
      resetObj();
  }
  // c > cap
  void grow(u32 c) {
    static_assert(alignof(T) <= alignof(std::max_align_t), "Vec<T> alignment exceeds malloc");
    static_assert(IsRelocatable<T>::value, "Vec<T> requires trivially copyable or relocatable T");
    vecGrowRaw(raw(), c, sizeof(T));
  }
  void reserve(u32 c) {
    static_assert(alignof(T) <= alignof(std::max_align_t), "Vec<T> alignment exceeds malloc");
    static_assert(IsRelocatable<T>::value, "Vec<T> requires trivially copyable or relocatable T");
    vecReserveRaw(raw(), c, sizeof(T));
  }
  template <class U>
  __attribute__((noinline, cold)) void pushSlow(U&& v) {
    T tmp(std::forward<U>(v));
    grow(n + 1);
    new (p + n) T(std::move(tmp));
    n++;
  }
  template <class U>
  void push(U&& v) {
    if constexpr (std::is_trivially_copyable<T>::value) {
      static_assert(alignof(T) <= alignof(std::max_align_t), "Vec<T> alignment exceeds malloc");
      if constexpr (sizeof(T) == 1) {
        T t(std::forward<U>(v));
        u8 b;
        memcpy(&b, &t, 1);
        vecPush1(raw(), b);
      } else if constexpr (sizeof(T) == 2) {
        T t(std::forward<U>(v));
        u16 b;
        memcpy(&b, &t, 2);
        vecPush2(raw(), b);
      } else if constexpr (sizeof(T) == 4) {
        T t(std::forward<U>(v));
        u32 b;
        memcpy(&b, &t, 4);
        vecPush4(raw(), b);
      } else if constexpr (sizeof(T) == 8) {
        T t(std::forward<U>(v));
        u64 b;
        memcpy(&b, &t, 8);
        vecPush8(raw(), b);
      } else if constexpr (sizeof(T) == 16) {
        if constexpr (std::is_same<std::decay_t<U>, T>::value && std::is_lvalue_reference<U>::value)
          vecPush16(raw(), &v);
        else {
          T tmp(std::forward<U>(v));
          vecPush16(raw(), &tmp);
        }
      } else if constexpr (std::is_same<std::decay_t<U>, T>::value && std::is_lvalue_reference<U>::value) {
        vecPushBytes(raw(), &v, sizeof(T));
      } else {
        T tmp(std::forward<U>(v));
        vecPushBytes(raw(), &tmp, sizeof(T));
      }
    } else {
      if (n == cap)
        pushSlow(std::forward<U>(v));
      else {
        new (p + n) T(std::forward<U>(v));
        n++;
      }
    }
  }
  RIVR_NOINLINE T& addObj() {
    if (n == cap)
      grow(n + 1);
    new (p + n) T();
    return p[n++];
  }
  T& add() {
    if constexpr (IsZeroInit<T>::value)
      return *(T*)vecAddZeroRaw(raw(), sizeof(T));
    return addObj();
  }
  RIVR_NOINLINE void resizeObj(u32 m) {
    if (m < n) {
      for (u32 i = m; i < n; i++)
        p[i].~T();
      n = m;
      return;
    }
    if (m > cap)
      grow(m);
    for (u32 i = n; i < m; i++)
      new (p + i) T();
    n = m;
  }
  void resize(u32 m) {
    if constexpr (IsZeroInit<T>::value && std::is_trivially_destructible<T>::value)
      vecResizeZeroRaw(raw(), m, sizeof(T));
    else if constexpr (IsPodVec<T>::value)
      vecResizeVecRaw(raw(), m);
    else
      resizeObj(m);
  }
  void fill(const T& v) {
    if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 1) {
      u8 b;
      memcpy(&b, &v, 1);
      vecFill1(raw(), b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 2) {
      u16 b;
      memcpy(&b, &v, 2);
      vecFill2(raw(), b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 4) {
      u32 b;
      memcpy(&b, &v, 4);
      vecFill4(raw(), b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 8) {
      u64 b;
      memcpy(&b, &v, 8);
      vecFill8(raw(), b);
    } else {
      for (u32 i = 0; i < n; i++)
        p[i] = v;
    }
  }
  void assign(u32 m, const T& v) {
    if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 1) {
      u8 b;
      memcpy(&b, &v, 1);
      vecAssign1(raw(), m, b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 2) {
      u16 b;
      memcpy(&b, &v, 2);
      vecAssign2(raw(), m, b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 4) {
      u32 b;
      memcpy(&b, &v, 4);
      vecAssign4(raw(), m, b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 8) {
      u64 b;
      memcpy(&b, &v, 8);
      vecAssign8(raw(), m, b);
    } else {
      resize(m);
      fill(v);
    }
  }
  void insert(u32 i, const T& v) {
    if constexpr (std::is_trivially_copyable<T>::value) {
      static_assert(alignof(T) <= alignof(std::max_align_t), "Vec<T> alignment exceeds malloc");
      vecInsertRaw(raw(), i, &v, sizeof(T));
    } else {
      T tmp(v);
      reserve(n + 1);
      memmove((void*)(p + i + 1), (void*)(p + i), (size_t)(n - i) * sizeof(T));
      new (p + i) T(std::move(tmp));
      n++;
    }
  }
  void erase(u32 i) {
    if constexpr (std::is_trivially_copyable<T>::value) {
      vecEraseRaw(raw(), i, sizeof(T));
    } else {
      p[i].~T();
      memmove((void*)(p + i), (void*)(p + i + 1), (size_t)(n - i - 1) * sizeof(T));
      n--;
    }
  }
  void pop() { p[--n].~T(); }
  T& back() { return p[n - 1]; }
  T& operator[](u32 i) { return p[i]; }
  const T& operator[](u32 i) const { return p[i]; }
  T* begin() { return p; }
  T* end() { return p + n; }
  const T* begin() const { return p; }
  const T* end() const { return p + n; }
};

// growable array with N elements inline; spills to heap only when n > N
template <class T, u32 N>
struct SmallVec {
  static_assert(std::is_trivially_copyable<T>::value, "SmallVec<T, N> requires trivially copyable T");
  static_assert(alignof(T) <= alignof(std::max_align_t), "SmallVec<T, N> alignment exceeds malloc");
  T* p = inl;
  u32 n = 0, cap = N;
  T inl[N];

  SmallVec() = default;
  SmallVec(const SmallVec&) = delete;
  SmallVec& operator=(const SmallVec&) = delete;
  SmallVec(SmallVec&& o) noexcept : n(o.n), cap(o.cap) {
    if (o.p == o.inl) {
      p = inl;
      if (n)
        memcpy((void*)inl, (const void*)o.inl, (size_t)n * sizeof(T));
    } else {
      p = o.p;
      o.p = o.inl;
      o.cap = N;
    }
    o.n = 0;
  }
  SmallVec& operator=(SmallVec&& o) noexcept {
    if (this != &o) {
      if (p != inl)
        free((void*)p);
      n = o.n;
      cap = o.cap;
      if (o.p == o.inl) {
        p = inl;
        if (n)
          memcpy((void*)inl, (const void*)o.inl, (size_t)n * sizeof(T));
      } else {
        p = o.p;
        o.p = o.inl;
        o.cap = N;
      }
      o.n = 0;
    }
    return *this;
  }
  ~SmallVec() {
    if (p != inl)
      free((void*)p);
  }

  void clear() { n = 0; }
  void reset() {
    if (p != inl) {
      free((void*)p);
      p = inl;
      cap = N;
    }
    n = 0;
  }
  void grow(u32 c) { smallVecGrowRaw(raw(), (const void*)inl, c, sizeof(T)); }
  void reserve(u32 c) {
    if (c > cap)
      grow(c);
  }
  void push(const T& v) {
    if constexpr (sizeof(T) == 4) {
      u32 b;
      memcpy(&b, &v, 4);
      smallVecPush4(raw(), (const void*)inl, b);
    } else if constexpr (sizeof(T) == 8) {
      u64 b;
      memcpy(&b, &v, 8);
      smallVecPush8(raw(), (const void*)inl, b);
    } else {
      smallVecPushBytes(raw(), (const void*)inl, &v, sizeof(T));
    }
  }
  T& add() {
    reserve(n + 1);
    p[n] = T();
    return p[n++];
  }
  void resize(u32 m) {
    if constexpr (IsZeroInit<T>::value)
      smallVecResizeZeroRaw(raw(), (const void*)inl, m, sizeof(T));
    else {
      if (m < n) {
        n = m;
        return;
      }
      reserve(m);
      for (u32 i = n; i < m; i++)
        p[i] = T();
      n = m;
    }
  }
  VecRaw* raw() { return (VecRaw*)this; }
  void fill(const T& v) {
    if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 1) {
      u8 b;
      memcpy(&b, &v, 1);
      vecFill1(raw(), b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 2) {
      u16 b;
      memcpy(&b, &v, 2);
      vecFill2(raw(), b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 4) {
      u32 b;
      memcpy(&b, &v, 4);
      vecFill4(raw(), b);
    } else if constexpr (std::is_trivially_copyable<T>::value && sizeof(T) == 8) {
      u64 b;
      memcpy(&b, &v, 8);
      vecFill8(raw(), b);
    } else {
      for (u32 i = 0; i < n; i++)
        p[i] = v;
    }
  }
  void assign(u32 m, const T& v) {
    reserve(m);
    n = m;
    fill(v);
  }
  void insert(u32 i, const T& v) { smallVecInsertRaw(raw(), (const void*)inl, i, &v, sizeof(T)); }
  void erase(u32 i) { vecEraseRaw(raw(), i, sizeof(T)); }
  void pop() { n--; }
  T& back() { return p[n - 1]; }
  const T& back() const { return p[n - 1]; }
  T& operator[](u32 i) { return p[i]; }
  const T& operator[](u32 i) const { return p[i]; }
  T* begin() { return p; }
  T* end() { return p + n; }
  const T* begin() const { return p; }
  const T* end() const { return p + n; }
};

// immutable view, storage owned by an arena
template <class T>
struct Slice {
  T* p = nullptr;
  u32 n = 0;
  T& operator[](u32 i) const { return p[i]; }
  T* begin() const { return p; }
  T* end() const { return p + n; }
};

struct Arena {
  struct alignas(16) Chunk {
    Chunk* next;
    size_t size, used;
  };
  struct Dtor {
    void (*fn)(void*);
    void* obj;
  };
  Chunk* head = nullptr;
  Vec<Dtor> dtors;

  Arena() = default;
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  ~Arena();
  void reset();
  void* alloc(size_t sz, size_t align = 16);
  void* copySlice(const void* p, u32 n, size_t sz, size_t align);
  template <class T, class... A>
  T* make(A&&... a) {
    T* o = new (alloc(sizeof(T), alignof(T))) T(std::forward<A>(a)...);
    if (!std::is_trivially_destructible<T>::value)
      dtors.push(Dtor{[](void* x) { ((T*)x)->~T(); }, o});
    return o;
  }
  template <class T>
  Slice<T> slice(Vec<T>& v) {
    static_assert(std::is_trivially_copyable<T>::value, "slice needs POD");
    return {(T*)copySlice(v.p, v.n, sizeof(T), alignof(T)), v.n};
  }
};

// typed chunked arena: destroys objects directly on reset without a Dtor list
struct SlabChunk {
  SlabChunk* next;
  u32 n, cap;
};
SlabChunk* slabAllocSlow(SlabChunk* head, size_t hdrSize, size_t elemSize, u32 initCap, u32 maxCap);

template <class T, u32 InitCap = 16, u32 MaxCap = 512>
struct Slab {
  static constexpr size_t ALIGN = alignof(T) > 16 ? alignof(T) : 16;
  static constexpr size_t HDR = (sizeof(SlabChunk) + ALIGN - 1) & ~(ALIGN - 1);
  SlabChunk* head = nullptr;

  Slab() = default;
  Slab(const Slab&) = delete;
  Slab& operator=(const Slab&) = delete;
  ~Slab() { reset(); }

  void reset() {
    while (head) {
      SlabChunk* c = head;
      head = c->next;
      if (!std::is_trivially_destructible<T>::value) {
        T* p = (T*)((u8*)c + HDR);
        for (u32 i = 0; i < c->n; i++)
          p[i].~T();
      }
      free(c);
    }
  }
  template <class... A>
  T* make(A&&... a) {
    if (!head || head->n == head->cap)
      head = slabAllocSlow(head, HDR, sizeof(T), InitCap, MaxCap);
    return new ((T*)((u8*)head + HDR) + head->n++) T(std::forward<A>(a)...);
  }
};

// stable merge sort for trivially copyable T
void msortBytes(void* a, u32 n, u32 elemSize, bool (*less)(const void*, const void*, void*), void* ctx);
template <class T, class L>
inline void msort(Vec<T>& v, L less) {
  static_assert(std::is_trivially_destructible<T>::value && IsRelocatable<T>::value,
                "msort requires trivially destructible relocatable T");
  if (v.n < 2)
    return;
  msortBytes(
      v.p, v.n, (u32)sizeof(T),
      [](const void* x, const void* y, void* ctx) -> bool { return (*(L*)ctx)(*(const T*)x, *(const T*)y); },
      &less);
}

typedef u32 Sym;

struct StrTab {
  struct Ent {
    const char* s;
    u32 len, hash;
  };
  Vec<Ent> ents;
  Vec<u32> table;  // open addressing, id + 1
  Arena mem;
  Sym intern(const char* s, u32 len);
  Sym intern(std::string_view s) { return intern(s.data(), (u32)s.size()); }
  Sym internf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  const char* str(Sym s) const { return s < ents.n ? ents[s].s : ""; }
  u32 len(Sym s) const { return s < ents.n ? ents[s].len : 0; }
  u32 size() const { return ents.n; }

private:
  void place(u32 id);
};
extern StrTab strtab;
inline const char* S(Sym s) { return strtab.str(s); }

// clamped substring without std::string_view::substr's out_of_range throw stub
inline std::string_view svSub(std::string_view s, size_t pos, size_t n = std::string_view::npos) {
  if (pos >= s.size())
    return {};
  size_t rem = s.size() - pos;
  return std::string_view(s.data() + pos, n < rem ? n : rem);
}

// out-of-line string builder (avoids inlined std::string concat/growth chains)
struct StrBuf {
  Vec<char> buf;
  void clear() {
    buf.n = 0;
    if (buf.p)
      buf.p[0] = 0;
  }
  bool empty() const { return buf.n == 0; }
  u32 size() const { return buf.n; }
  void reserve(u32 c) { buf.reserve(c + 1); }
  void pop() {
    if (buf.n)
      buf.p[--buf.n] = 0;
  }
  void shrink(u32 n) {
    if (n < buf.n) {
      buf.n = n;
      buf.p[n] = 0;
    }
  }
  char back() const { return buf.n ? buf.p[buf.n - 1] : 0; }
  const char* c_str() const { return buf.n ? buf.p : ""; }
  std::string_view sv() const { return std::string_view(buf.p ? buf.p : "", buf.n); }
  Sym intern() const { return strtab.intern(sv()); }
  StrBuf& put(char c);
  StrBuf& put(const char* s);
  StrBuf& put(std::string_view s);
  StrBuf& putU64(u64 v);
  StrBuf& putN(char c, u32 n);
  StrBuf& operator+=(char c) { return put(c); }
  StrBuf& operator+=(const char* s) { return put(s); }
  StrBuf& operator+=(std::string_view s) { return put(s); }
};

// site: the inline site of inlined code (IRFunc::sites, 1-based), 0 for none
struct Loc {
  u32 line = 0, col = 0;
  u16 file = 0, site = 0;
};
static_assert(sizeof(Loc) == 12, "Loc size");
// owned: text is malloc'ed (freed with --free-at-exit)
struct SrcFile {
  const char* name;
  const char* text;
  u32 len;
  bool owned;
  bool imported = false;
};
extern Vec<SrcFile> srcFiles;

inline void put8(Vec<u8>& b, u64 v) { b.push((u8)v); }
// explicit byte order, independent of the host (out of line: the encoders
// append a word at hundreds of places)
void putN(Vec<u8>& b, u64 v, u32 bytes, bool be);
// little endian
void put16(Vec<u8>& b, u64 v);
void put32(Vec<u8>& b, u64 v);
void put64(Vec<u8>& b, u64 v);
void appendBytes(Vec<u8>& dst, const void* src, u32 n);
inline void appendBytes(Vec<u8>& dst, const Vec<u8>& src) { appendBytes(dst, src.p, src.n); }
void putStr(Vec<u8>& b, std::string_view s);
u32 putZStr(Vec<u8>& b, const char* s);
u32 putZStr(Vec<u8>& b, std::string_view s);
void putPad(Vec<u8>& b, u32 n);
void padTo(Vec<u8>& b, u64 n);
inline u64 getN(const u8* p, u32 bytes, bool be) {
  u64 v = 0;
  for (u32 i = 0; i < bytes; i++)
    v |= (u64)p[i] << (8 * (be ? bytes - 1 - i : i));
  return v;
}
inline void setN(u8* p, u64 v, u32 bytes, bool be) {
  for (u32 i = 0; i < bytes; i++)
    p[i] = (u8)(v >> (8 * (be ? bytes - 1 - i : i)));
}
inline u64 alignUp(u64 v, u64 a) { return (v + a - 1) & ~(a - 1); }
inline bool isPow2(u64 v) { return v && !(v & (v - 1)); }
inline u32 log2u(u64 v) {
  u32 r = 0;
  while (v > 1) {
    v >>= 1;
    r++;
  }
  return r;
}
