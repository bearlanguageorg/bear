// rivr - lightweight user-mode Analog Devices Blackfin ELF32 runner
// Decodes and executes Blackfin 16/32-bit instructions per the Analog Devices
// Blackfin Processor Programming Reference and translates Linux Blackfin
// syscalls (EXCPT 0) to the host.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <elf.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

static constexpr uint32_t PAGE_SHIFT = 12;
static constexpr uint32_t PAGE_SIZE = 1u << PAGE_SHIFT;
static constexpr uint32_t PAGE_MASK = PAGE_SIZE - 1;
static constexpr uint32_t NUM_PAGES = 1u << (32 - PAGE_SHIFT);

struct Mem {
  uint8_t** pages;
  uint32_t mmapCur = 0x40000000u;
  uint32_t brkCur = 0x20000000u;

  Mem() { pages = (uint8_t**)calloc(NUM_PAGES, sizeof(uint8_t*)); }
  ~Mem() {
    for (uint32_t i = 0; i < NUM_PAGES; i++)
      free(pages[i]);
    free(pages);
  }

  uint8_t* ensure(uint32_t pfn) {
    if (!pages[pfn])
      pages[pfn] = (uint8_t*)calloc(1, PAGE_SIZE);
    return pages[pfn];
  }

  uint8_t r8(uint32_t addr) {
    uint8_t* p = pages[addr >> PAGE_SHIFT];
    return p ? p[addr & PAGE_MASK] : 0;
  }
  void w8(uint32_t addr, uint8_t v) { ensure(addr >> PAGE_SHIFT)[addr & PAGE_MASK] = v; }

  uint16_t r16(uint32_t addr) {
    uint32_t off = addr & PAGE_MASK;
    if (off <= PAGE_SIZE - 2) {
      uint8_t* p = pages[addr >> PAGE_SHIFT];
      if (!p)
        return 0;
      uint16_t v;
      memcpy(&v, p + off, 2);
      return v;
    }
    return (uint16_t)r8(addr) | ((uint16_t)r8(addr + 1) << 8);
  }
  void w16(uint32_t addr, uint16_t v) {
    uint32_t off = addr & PAGE_MASK;
    if (off <= PAGE_SIZE - 2) {
      memcpy(ensure(addr >> PAGE_SHIFT) + off, &v, 2);
      return;
    }
    w8(addr, (uint8_t)v);
    w8(addr + 1, (uint8_t)(v >> 8));
  }

  uint32_t r32(uint32_t addr) {
    uint32_t off = addr & PAGE_MASK;
    if (off <= PAGE_SIZE - 4) {
      uint8_t* p = pages[addr >> PAGE_SHIFT];
      if (!p)
        return 0;
      uint32_t v;
      memcpy(&v, p + off, 4);
      return v;
    }
    return (uint32_t)r16(addr) | ((uint32_t)r16(addr + 2) << 16);
  }
  void w32(uint32_t addr, uint32_t v) {
    uint32_t off = addr & PAGE_MASK;
    if (off <= PAGE_SIZE - 4) {
      memcpy(ensure(addr >> PAGE_SHIFT) + off, &v, 4);
      return;
    }
    w16(addr, (uint16_t)v);
    w16(addr + 2, (uint16_t)(v >> 16));
  }

  void copyIn(uint32_t dst, const void* src, size_t n) {
    const uint8_t* s = (const uint8_t*)src;
    while (n) {
      uint32_t off = dst & PAGE_MASK;
      size_t chunk = PAGE_SIZE - off;
      if (chunk > n)
        chunk = n;
      memcpy(ensure(dst >> PAGE_SHIFT) + off, s, chunk);
      dst += (uint32_t)chunk;
      s += chunk;
      n -= chunk;
    }
  }
  void copyOut(void* dst, uint32_t src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    while (n) {
      uint32_t off = src & PAGE_MASK;
      size_t chunk = PAGE_SIZE - off;
      if (chunk > n)
        chunk = n;
      uint8_t* p = pages[src >> PAGE_SHIFT];
      if (p)
        memcpy(d, p + off, chunk);
      else
        memset(d, 0, chunk);
      src += (uint32_t)chunk;
      d += chunk;
      n -= chunk;
    }
  }
  void zeroRange(uint32_t dst, size_t n) {
    while (n) {
      uint32_t off = dst & PAGE_MASK;
      size_t chunk = PAGE_SIZE - off;
      if (chunk > n)
        chunk = n;
      memset(ensure(dst >> PAGE_SHIFT) + off, 0, chunk);
      dst += (uint32_t)chunk;
      n -= chunk;
    }
  }
  std::string readCStr(uint32_t addr) {
    std::string s;
    for (;;) {
      uint8_t c = r8(addr++);
      if (!c)
        break;
      s.push_back((char)c);
    }
    return s;
  }
};

struct Cpu {
  Mem mem;
  uint32_t R[8] = {};
  uint32_t P[8] = {};  // P0-P5, SP, FP (register group 1, table C-4)
  static constexpr uint32_t SPR = 6, FPR = 7;
  uint32_t I[4] = {}, M[4] = {}, B[4] = {}, L[4] = {};
  uint32_t A0X = 0, A0W = 0, A1X = 0, A1W = 0;
  uint32_t ASTAT = 0, RETS = 0;
  uint32_t LC[2] = {}, LT[2] = {}, LB[2] = {};
  uint32_t CC = 0;
  uint32_t PC = 0;
  uint32_t textEnd = 0;
  bool halted = false;
  int exitCode = 0;
  std::string exePath;
  uint32_t tracePC[16] = {};
  uint32_t traceOp[16] = {};
  uint32_t traceIdx = 0;

  void dumpTrace() const {
    for (uint32_t k = 0; k < 16; k++) {
      uint32_t i = (traceIdx + k) & 15;
      if (tracePC[i])
        fprintf(stderr, "  pc=0x%08x op=0x%08x\n", tracePC[i], traceOp[i]);
    }
    fprintf(stderr, "  SP=0x%08x RETS=0x%08x R0=0x%08x P0=0x%08x\n", P[SPR], RETS, R[0], P[0]);
  }

  uint32_t getAll(uint32_t grp, uint32_t reg) const {
    switch (grp) {
    case 0: return R[reg];
    case 1: return P[reg];
    case 2: return reg < 4 ? I[reg] : M[reg - 4];
    case 3: return reg < 4 ? B[reg] : L[reg - 4];
    case 4:
      switch (reg) {
      case 0: return A0X;
      case 1: return A0W;
      case 2: return A1X;
      case 3: return A1W;
      case 6: return (ASTAT & ~(1u << 5)) | ((CC & 1u) << 5);
      case 7: return RETS;
      }
      return 0;
    case 6:
      switch (reg) {
      case 0: return LC[0];
      case 1: return LT[0];
      case 2: return LB[0];
      case 3: return LC[1];
      case 4: return LT[1];
      case 5: return LB[1];
      }
      return 0;
    default: return 0;
    }
  }

  void setAll(uint32_t grp, uint32_t reg, uint32_t v) {
    switch (grp) {
    case 0: R[reg] = v; break;
    case 1: P[reg] = v; break;
    case 2:
      if (reg < 4)
        I[reg] = v;
      else
        M[reg - 4] = v;
      break;
    case 3:
      if (reg < 4)
        B[reg] = v;
      else
        L[reg - 4] = v;
      break;
    case 4:
      switch (reg) {
      case 0: A0X = v; break;
      case 1: A0W = v; break;
      case 2: A1X = v; break;
      case 3: A1W = v; break;
      case 6:
        ASTAT = v;
        CC = (v >> 5) & 1u;
        break;
      case 7: RETS = v; break;
      }
      break;
    case 6:
      switch (reg) {
      case 0: LC[0] = v; break;
      case 1: LT[0] = v; break;
      case 2: LB[0] = v; break;
      case 3: LC[1] = v; break;
      case 4: LT[1] = v; break;
      case 5: LB[1] = v; break;
      }
      break;
    }
  }

  // a 16- or 32-bit access must be aligned: the hardware raises the misaligned
  // data access exception (EXCAUSE 0x24)
  bool misaligned(uint32_t addr, uint32_t size, uint32_t instPC) {
    if (!(addr & (size - 1)))
      return false;
    fprintf(stderr, "bfinrun: misaligned %u-byte access of 0x%08x at 0x%08x\n", size, addr, instPC);
    dumpTrace();
    halted = true;
    exitCode = 127;
    return true;
  }

  static int32_t sext(uint32_t v, unsigned bits) {
    uint32_t shift = 32 - bits;
    return (int32_t)(v << shift) >> shift;
  }

  int32_t doSyscall() {
    uint32_t nr = P[0];
    uint32_t a0 = R[0], a1 = R[1], a2 = R[2], a3 = R[3], a4 = R[4], a5 = R[5];
    (void)a4;
    (void)a5;
    switch (nr) {
    case 1:    // exit
    case 252:  // exit_group
      halted = true;
      exitCode = (int)(a0 & 0xff);
      return 0;
    case 3: {  // read
      uint8_t* buf = (uint8_t*)malloc(a2 ? a2 : 1);
      ssize_t r = read((int)a0, buf, a2);
      if (r > 0)
        mem.copyIn(a1, buf, (size_t)r);
      free(buf);
      return r < 0 ? -errno : (int32_t)r;
    }
    case 4: {  // write
      uint8_t* buf = (uint8_t*)malloc(a2 ? a2 : 1);
      mem.copyOut(buf, a1, a2);
      ssize_t r = write((int)a0, buf, a2);
      free(buf);
      return r < 0 ? -errno : (int32_t)r;
    }
    case 5: {  // open
      std::string path = mem.readCStr(a0);
      if (path == "/proc/self/exe")
        path = exePath;
      int r = open(path.c_str(), (int)a1, (mode_t)a2);
      return r < 0 ? -errno : r;
    }
    case 6: {  // close
      if ((int)a0 <= 2)
        return 0;
      int r = close((int)a0);
      return r < 0 ? -errno : r;
    }
    case 11: {  // execve
      std::string path = mem.readCStr(a0);
      std::string strs[256];
      char* args[256];
      char* envs[256];
      int na = 0, ne = 0;
      if (a1) {
        for (uint32_t p = a1; na < 255; p += 4) {
          uint32_t s = mem.r32(p);
          if (!s)
            break;
          strs[na] = mem.readCStr(s);
          args[na] = strs[na].data();
          na++;
        }
      }
      args[na] = nullptr;
      std::string estrs[256];
      if (a2) {
        for (uint32_t p = a2; ne < 255; p += 4) {
          uint32_t s = mem.r32(p);
          if (!s)
            break;
          estrs[ne] = mem.readCStr(s);
          envs[ne] = estrs[ne].data();
          ne++;
        }
      }
      envs[ne] = nullptr;
      execve(path.c_str(), args, a2 ? envs : environ);
      return -errno;
    }
    case 12: {  // chdir
      std::string path = mem.readCStr(a0);
      return chdir(path.c_str()) < 0 ? -errno : 0;
    }
    case 19: {  // lseek
      off_t r = lseek((int)a0, (int32_t)a1, (int)a2);
      return r < 0 ? -errno : (int32_t)r;
    }
    case 20:  // getpid
      return (int32_t)getpid();
    case 37:  // kill
      if ((int)a1 == SIGABRT)
        raise(SIGABRT);
      return kill((pid_t)a0, (int)a1) < 0 ? -errno : 0;
    case 45: {  // brk
      if (a0 == 0 || a0 < mem.brkCur)
        return (int32_t)mem.brkCur;
      mem.brkCur = (a0 + PAGE_MASK) & ~PAGE_MASK;
      return (int32_t)mem.brkCur;
    }
    case 55: {  // fcntl
      int r = fcntl((int)a0, (int)a1, (int)a2);
      return r < 0 ? -errno : r;
    }
    case 91:  // munmap
      if (a0 & PAGE_MASK)
        return -EINVAL;
      return 0;
    case 92: {  // truncate
      std::string path = mem.readCStr(a0);
      return truncate(path.c_str(), (off_t)a1) < 0 ? -errno : 0;
    }
    case 93:  // ftruncate
      return ftruncate((int)a0, (off_t)a1) < 0 ? -errno : 0;
    case 99: {  // statfs (32-bit struct statfs)
      std::string path = mem.readCStr(a0);
      struct statfs st;
      if (statfs(path.c_str(), &st) < 0)
        return -errno;
      uint32_t buf[16] = {};
      buf[0] = (uint32_t)st.f_type;
      buf[1] = (uint32_t)st.f_bsize;
      buf[2] = (uint32_t)st.f_blocks;
      buf[3] = (uint32_t)st.f_bfree;
      buf[4] = (uint32_t)st.f_bavail;
      buf[5] = (uint32_t)st.f_files;
      buf[6] = (uint32_t)st.f_ffree;
      buf[9] = (uint32_t)st.f_namelen;
      buf[10] = (uint32_t)st.f_frsize;
      buf[11] = (uint32_t)st.f_flags;
      mem.copyIn(a1, buf, sizeof(buf));
      return 0;
    }
    case 114: {  // wait4
      int st = 0;
      pid_t r = wait4((pid_t)a0, a1 ? &st : nullptr, (int)a2, nullptr);
      if (r < 0)
        return -errno;
      if (a1)
        mem.w32(a1, (uint32_t)st);
      return (int32_t)r;
    }
    case 120: {  // clone (fork)
      pid_t r = fork();
      if (r < 0)
        return -errno;
      return (int32_t)r;
    }
    case 122: {  // uname
      struct utsname u;
      if (uname(&u) < 0)
        return -errno;
      mem.copyIn(a0, &u, sizeof(u));
      return 0;
    }
    case 125:  // mprotect
      return 0;
    case 162: {  // nanosleep
      struct timespec ts;
      ts.tv_sec = (int32_t)mem.r32(a0);
      ts.tv_nsec = (int32_t)mem.r32(a0 + 4);
      int r = nanosleep(&ts, nullptr);
      return r < 0 ? -errno : 0;
    }
    case 174:  // rt_sigaction
      return 0;
    case 183: {  // getcwd
      char buf[4096];
      if (!getcwd(buf, sizeof(buf)))
        return -errno;
      size_t n = strlen(buf) + 1;
      if (n > a1)
        return -ERANGE;
      mem.copyIn(a0, buf, n);
      return (int32_t)n;
    }
    case 192: {  // mmap2(addr, len, prot, flags, fd, pgoffset)
      uint32_t len = (a1 + PAGE_MASK) & ~PAGE_MASK;
      if (!len)
        len = PAGE_SIZE;
      uint32_t addr = mem.mmapCur;
      mem.mmapCur += len;
      mem.zeroRange(addr, len);
      if ((int32_t)a4 >= 0) {
        uint8_t* buf = (uint8_t*)malloc(a1 ? a1 : 1);
        ssize_t r = pread((int)a4, buf, a1, (off_t)a5 << 12);
        if (r > 0)
          mem.copyIn(addr, buf, (size_t)r);
        free(buf);
      }
      return (int32_t)addr;
    }
    case 220: {  // getdents64
      uint8_t* buf = (uint8_t*)malloc(a2 ? a2 : 1);
      long r = syscall(SYS_getdents64, (int)a0, buf, (size_t)a2);
      if (r > 0)
        mem.copyIn(a1, buf, (size_t)r);
      free(buf);
      return r < 0 ? -errno : (int32_t)r;
    }
    case 265: {  // clock_gettime (32-bit timespec)
      struct timespec ts;
      if (clock_gettime((clockid_t)a0, &ts) < 0)
        return -errno;
      mem.w32(a1, (uint32_t)ts.tv_sec);
      mem.w32(a1 + 4, (uint32_t)ts.tv_nsec);
      return 0;
    }
    case 295: {  // openat
      std::string path = mem.readCStr(a1);
      if (path == "/proc/self/exe")
        path = exePath;
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      int r = openat(dirfd, path.c_str(), (int)a2, (mode_t)a3);
      return r < 0 ? -errno : r;
    }
    case 296: {  // mkdirat
      std::string path = mem.readCStr(a1);
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      return mkdirat(dirfd, path.c_str(), (mode_t)a2) < 0 ? -errno : 0;
    }
    case 301: {  // unlinkat
      std::string path = mem.readCStr(a1);
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      return unlinkat(dirfd, path.c_str(), (int)a2) < 0 ? -errno : 0;
    }
    case 303: {  // linkat
      std::string p1 = mem.readCStr(a1), p2 = mem.readCStr(a3);
      int d1 = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      int d2 = (int)a2 == -100 ? AT_FDCWD : (int)a2;
      return linkat(d1, p1.c_str(), d2, p2.c_str(), (int)a4) < 0 ? -errno : 0;
    }
    case 304: {  // symlinkat
      std::string target = mem.readCStr(a0), linkp = mem.readCStr(a2);
      int dirfd = (int)a1 == -100 ? AT_FDCWD : (int)a1;
      return symlinkat(target.c_str(), dirfd, linkp.c_str()) < 0 ? -errno : 0;
    }
    case 305: {  // readlinkat
      std::string path = mem.readCStr(a1);
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      char buf[4096];
      ssize_t r = readlinkat(dirfd, path.c_str(), buf, a3 < sizeof(buf) ? a3 : sizeof(buf));
      if (r < 0)
        return -errno;
      mem.copyIn(a2, buf, (size_t)r);
      return (int32_t)r;
    }
    case 306: {  // fchmodat
      std::string path = mem.readCStr(a1);
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      return fchmodat(dirfd, path.c_str(), (mode_t)a2, 0) < 0 ? -errno : 0;
    }
    case 320: {  // utimensat (32-bit timespec[2])
      std::string path = mem.readCStr(a1);
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      struct timespec ts[2];
      struct timespec* tsp = nullptr;
      if (a2) {
        ts[0].tv_sec = (int32_t)mem.r32(a2);
        ts[0].tv_nsec = (int32_t)mem.r32(a2 + 4);
        ts[1].tv_sec = (int32_t)mem.r32(a2 + 8);
        ts[1].tv_nsec = (int32_t)mem.r32(a2 + 12);
        tsp = ts;
      }
      return utimensat(dirfd, path.c_str(), tsp, (int)a3) < 0 ? -errno : 0;
    }
    case 383: {  // statx
      std::string path = mem.readCStr(a1);
      int dirfd = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      struct statx stx;
      long r = syscall(SYS_statx, dirfd, path.c_str(), (int)a2, a3, &stx);
      if (r < 0)
        return -errno;
      mem.copyIn(a4, &stx, sizeof(stx));
      return 0;
    }
    case 330: {  // dup3
      int r = dup3((int)a0, (int)a1, (int)a2);
      return r < 0 ? -errno : r;
    }
    case 331: {  // pipe2
      int fds[2];
      if (pipe2(fds, (int)a1) < 0)
        return -errno;
      mem.w32(a0, (uint32_t)fds[0]);
      mem.w32(a0 + 4, (uint32_t)fds[1]);
      return 0;
    }
    case 353: {  // renameat2
      std::string p1 = mem.readCStr(a1), p2 = mem.readCStr(a3);
      int d1 = (int)a0 == -100 ? AT_FDCWD : (int)a0;
      int d2 = (int)a2 == -100 ? AT_FDCWD : (int)a2;
      return renameat(d1, p1.c_str(), d2, p2.c_str()) < 0 ? -errno : 0;
    }
    default:
      return -ENOSYS;
    }
  }

  void exec32(uint16_t hw1, uint16_t hw0, uint32_t instPC, uint32_t& nextPC) {
    // dsp32alu (0xC400): 1100 M10x xxHL aopcde(5); aop(2) s x dst0 dst1 src0 src1
    if ((hw1 & 0xF600) == 0xC400) {
      uint32_t aopcde = hw1 & 0x1F;
      uint32_t aop = hw0 >> 14;
      uint32_t s = (hw0 >> 13) & 1, x = (hw0 >> 12) & 1;
      uint32_t dst0 = (hw0 >> 9) & 7;
      uint32_t src0 = (hw0 >> 3) & 7;
      uint32_t src1 = hw0 & 7;
      int16_t a0 = (int16_t)(R[src0] & 0xFFFF), a1 = (int16_t)(R[src0] >> 16);
      int16_t b0 = (int16_t)(R[src1] & 0xFFFF), b1 = (int16_t)(R[src1] >> 16);
      auto sat16 = [](int32_t v) -> int16_t {
        if (v > 32767)
          return 32767;
        if (v < -32768)
          return -32768;
        return (int16_t)v;
      };
      if (aopcde == 0 && !x) {
        // +|+, +|-, -|+, -|-: the high halves' operation first
        int32_t r1 = (aop & 2) ? (int32_t)a1 - b1 : (int32_t)a1 + b1;
        int32_t r0 = (aop & 1) ? (int32_t)a0 - b0 : (int32_t)a0 + b0;
        uint16_t lo = (uint16_t)(s ? sat16(r0) : (int16_t)r0);
        uint16_t hi = (uint16_t)(s ? sat16(r1) : (int16_t)r1);
        R[dst0] = ((uint32_t)hi << 16) | lo;
        return;
      }
      if (aopcde == 6 && aop < 3 && !s && !x) {
        // MAX (V), MIN (V), ABS (V) (saturating)
        auto f = [&](int16_t a, int16_t b) -> uint16_t {
          if (aop == 0)
            return (uint16_t)(a > b ? a : b);
          if (aop == 1)
            return (uint16_t)(a < b ? a : b);
          return (uint16_t)(a < 0 ? (a == -32768 ? 32767 : -a) : a);
        };
        R[dst0] = ((uint32_t)f(a1, b1) << 16) | f(a0, b0);
        return;
      }
    }
    // dsp32shift (0xC600): PACK (sopcde 4): the high half from the low field's
    // register, its half by sop bit 1, the low half's by sop bit 0
    if ((hw1 & 0xF780) == 0xC600 && (hw1 & 0x1F) == 4) {
      uint32_t sop = hw0 >> 14;
      uint32_t hs = R[hw0 & 7], ls = R[(hw0 >> 3) & 7];
      uint16_t hi = (uint16_t)((sop & 2) ? hs >> 16 : hs);
      uint16_t lo = (uint16_t)((sop & 1) ? ls >> 16 : ls);
      R[(hw0 >> 9) & 7] = ((uint32_t)hi << 16) | lo;
      return;
    }
    // dsp32shiftimm of a Dreg (sopcde 2): sop 2 logical, 0 arithmetic; the
    // six-bit count negative to the right
    if (hw1 == 0xC682 && !(hw0 & 0x7000)) {
      uint32_t s = R[hw0 & 7], n = (hw0 >> 3) & 63;
      uint32_t& d = R[(hw0 >> 9) & 7];
      if (n < 32)
        d = s << n;
      else if (hw0 & 0x8000)
        d = n == 32 ? 0 : s >> (64 - n);
      else
        d = (uint32_t)((int32_t)s >> (n == 32 ? 31 : 64 - n));
      return;
    }
    // dsp32shift (0xC600) SIGNBITS of a Dreg (sopcde 5, sop 0) into a low half
    if (hw1 == 0xC605 && !(hw0 & 0xF1F8)) {
      uint32_t s = R[hw0 & 7], n = 0;
      while (n < 31 && ((s >> (30 - n)) & 1) == s >> 31)
        n++;
      uint32_t& d = R[(hw0 >> 9) & 7];
      d = (d & 0xFFFF0000) | n;
      return;
    }
    // dsp32shiftimm of an accumulator (sopcde 3), sop 1: An = An >> count
    if (hw1 == 0xC683 && (hw0 & 0xEE07) == 0x4000) {
      uint32_t &x = hw0 & 0x1000 ? A1X : A0X, &w = hw0 & 0x1000 ? A1W : A0W;
      uint64_t a = ((uint64_t)(x & 0xFF) << 32 | w) >> ((64 - ((hw0 >> 3) & 63)) & 63);
      x = (uint32_t)(a >> 32), w = (uint32_t)a;
      return;
    }
    // dsp32mac (0xC000), unsigned (mmod 4, FU) or signed (8, IS): 1100 M00
    // mmod(4) MM P w1 op1(2); h01 h11 w0 op0(2) h00 h10 dst src0 src1. Each
    // MAC's op: 0 An = product, 1 +=, 2 -=, 3 none, saturating at 40 bits; w
    // with P copies the accumulator, saturated to 32 bits, to its register of
    // the pair dst
    bool is = (hw1 & 0xFFF0) == 0xC100;
    if ((is || (hw1 & 0xFFF0) == 0xC080) && (!(hw1 & 4) || (hw1 & 8)) && (!(hw0 & 0x2000) || (hw1 & 8))) {
      uint32_t s0 = R[(hw0 >> 3) & 7], s1 = R[hw0 & 7];
      auto half = [&](uint32_t s, bool h) -> int64_t {
        uint32_t x = h ? s >> 16 : s & 0xFFFF;
        return is ? (int16_t)x : (int64_t)x;
      };
      auto clamp = [](int64_t a, int64_t lo, int64_t hi) {
        if (a < lo)
          return lo;
        return a < hi ? a : hi;
      };
      auto mac = [&](uint32_t op, bool h0, bool h1, bool w, uint32_t d, uint32_t& x, uint32_t& lo) {
        if (op == 3)
          return;
        int64_t p = half(s0, h0) * half(s1, h1), a = (int64_t)(x & 0xFF) << 32 | lo, top = 1ll << 39;
        if (is)
          a = (a ^ top) - top;
        a = (op ? a : 0) + (op == 2 ? -p : p);
        a = is ? clamp(a, -top, top - 1) : clamp(a, 0, 2 * top - 1);
        x = (uint32_t)(a >> 32) & 0xFF, lo = (uint32_t)a;
        if (w)
          R[d] = (uint32_t)(is ? clamp(a, INT32_MIN, INT32_MAX) : clamp(a, 0, UINT32_MAX));
      };
      uint32_t d = (hw0 >> 6) & 6;
      mac(hw1 & 3, hw0 & 0x8000, hw0 & 0x4000, hw1 & 4, d | 1, A1X, A1W);
      mac((hw0 >> 11) & 3, hw0 & 0x400, hw0 & 0x200, hw0 & 0x2000, d, A0X, A0W);
      return;
    }
    // dsp32mult (0xC200) with a 32-bit result: 1100 M01 mmod(4) MM P w1 op1(2);
    // h01 h11 w0 op0(2) h00 h10 dst src0 src1. mmod 4 (FU) unsigned, 8 (IS)
    // signed; MAC0 (w0) writes the even register of dst, MAC1 (w1) the odd one
    uint32_t mmod = (hw1 >> 5) & 0xF;
    if ((hw1 & 0xF61B) == 0xC208 && (mmod == 4 || mmod == 8) && ((hw1 & 4) || (hw0 & 0x2000))) {
      uint32_t s0 = R[(hw0 >> 3) & 7], s1 = R[hw0 & 7], d = (hw0 >> 6) & 6;
      auto mul = [&](bool h0, bool h1) -> uint32_t {
        uint32_t a = h0 ? s0 >> 16 : s0 & 0xFFFF, b = h1 ? s1 >> 16 : s1 & 0xFFFF;
        return mmod == 4 ? a * b : (uint32_t)((int32_t)(int16_t)a * (int16_t)b);
      };
      if (hw0 & 0x2000)
        R[d] = mul(hw0 & 0x400, hw0 & 0x200);
      if (hw1 & 4)
        R[d | 1] = mul(hw0 & 0x8000, hw0 & 0x4000);
      return;
    }
    if ((hw1 & 0xF000) == 0xC000) {
      fprintf(stderr, "bfinrun: unimplemented DSP32 %04x %04x at 0x%08x\n", hw1, hw0, instPC);
      halted = true;
      exitCode = 127;
      return;
    }

    // LSETUP (0xE080..0xE0FF): 1110 0000 1 rop(2) c soffset(4); reg(4) eoffset(10)
    if ((hw1 & 0xFF80) == 0xE080) {
      uint32_t rop = (hw1 >> 5) & 3;
      uint32_t c = (hw1 >> 4) & 1;
      uint32_t soff = hw1 & 0xF;
      uint32_t reg = (hw0 >> 12) & 7;
      uint32_t eoff = hw0 & 0x3FF;
      LT[c] = instPC + (soff << 1);
      LB[c] = instPC + (eoff << 1);
      if (rop == 1)
        LC[c] = P[reg];
      else if (rop == 3)
        LC[c] = P[reg] >> 1;
      return;
    }

    // LDIMMhalf (0xE100..0xE1FF): 1110 0001 Z H S grp(2) reg(3)
    if ((hw1 & 0xFF00) == 0xE100) {
      uint32_t Z = (hw1 >> 7) & 1;
      uint32_t H = (hw1 >> 6) & 1;
      uint32_t S = (hw1 >> 5) & 1;
      uint32_t grp = (hw1 >> 3) & 3;
      uint32_t reg = hw1 & 7;
      uint32_t dst = getAll(grp, reg);
      if (Z)
        dst = (uint32_t)hw0;
      else if (S)
        dst = (uint32_t)(int32_t)(int16_t)hw0;
      else if (H)
        dst = (dst & 0x0000FFFFu) | ((uint32_t)hw0 << 16);
      else
        dst = (dst & 0xFFFF0000u) | (uint32_t)hw0;
      setAll(grp, reg, dst);
      return;
    }

    // CALLa: JUMP.L (0xE2xx) / CALL (0xE3xx)
    if ((hw1 & 0xFE00) == 0xE200) {
      uint32_t S = (hw1 >> 8) & 1;
      int32_t off24 = sext(((uint32_t)(hw1 & 0xFF) << 16) | hw0, 24);
      if (S)
        RETS = nextPC;
      nextPC = instPC + (uint32_t)(off24 << 1);
      return;
    }

    // LDSTidxI (0xE400..0xE7FF)
    if ((hw1 & 0xFC00) == 0xE400) {
      uint32_t W = (hw1 >> 9) & 1;
      uint32_t Z = (hw1 >> 8) & 1;
      uint32_t sz = (hw1 >> 6) & 3;
      uint32_t ptr = (hw1 >> 3) & 7;
      uint32_t reg = hw1 & 7;
      // the offset in units of the access size
      uint32_t addr = P[ptr] + ((uint32_t)(int32_t)(int16_t)hw0 << (2 - sz));
      if (misaligned(addr, 4u >> sz, instPC))
        return;
      if (W) {
        if (sz == 0)
          mem.w32(addr, Z ? P[reg] : R[reg]);
        else if (sz == 1)
          mem.w16(addr, (uint16_t)R[reg]);
        else
          mem.w8(addr, (uint8_t)R[reg]);
      } else if (sz == 0) {
        if (Z)
          P[reg] = mem.r32(addr);
        else
          R[reg] = mem.r32(addr);
      } else if (sz == 1) {
        uint16_t v = mem.r16(addr);
        R[reg] = Z ? (uint32_t)(int32_t)(int16_t)v : (uint32_t)v;
      } else {
        uint8_t v = mem.r8(addr);
        R[reg] = Z ? (uint32_t)(int32_t)(int8_t)v : (uint32_t)v;
      }
      return;
    }

    // LINK / UNLINK (0xE800 / 0xE801)
    if (hw1 == 0xE800) {
      P[SPR] -= 4;
      mem.w32(P[SPR], RETS);
      P[SPR] -= 4;
      mem.w32(P[SPR], P[FPR]);
      P[FPR] = P[SPR];
      P[SPR] -= (uint32_t)hw0 << 2;
      return;
    }
    if (hw1 == 0xE801) {
      P[SPR] = P[FPR];
      P[FPR] = mem.r32(P[SPR]);
      P[SPR] += 4;
      RETS = mem.r32(P[SPR]);
      P[SPR] += 4;
      return;
    }

    fprintf(stderr, "bfinrun: illegal 32-bit insn %04x %04x at 0x%08x\n", hw1, hw0, instPC);
    halted = true;
    exitCode = 127;
  }

  void exec16(uint16_t op, uint32_t instPC, uint32_t& nextPC) {
    uint32_t top4 = op >> 12;
    switch (top4) {
    case 0: {
      if (op == 0x0000)
        return;  // NOP
      if (op == 0x0010) {
        nextPC = RETS;
        return;  // RTS
      }
      if ((op & 0xFFF8) == 0x0050) {
        nextPC = P[op & 7];
        return;  // JUMP (Pn)
      }
      if ((op & 0xFFF8) == 0x0060) {
        RETS = nextPC;
        nextPC = P[op & 7];
        return;  // CALL (Pn)
      }
      if ((op & 0xFFF0) == 0x00A0) {
        // EXCPT uimm4
        if ((op & 0xF) == 0) {
          R[0] = (uint32_t)doSyscall();
          return;
        }
        halted = true;
        exitCode = 127;
        return;
      }
      // PushPopReg (0x0100..0x017F)
      if ((op & 0xFF80) == 0x0100) {
        uint32_t W = (op >> 6) & 1;
        uint32_t grp = (op >> 3) & 7;
        uint32_t reg = op & 7;
        if (!W && grp < 2)
          break;  // no pop of a data or pointer register (they load with [SP++])
        if (W) {
          P[SPR] -= 4;
          mem.w32(P[SPR], getAll(grp, reg));
        } else {
          setAll(grp, reg, mem.r32(P[SPR]));
          P[SPR] += 4;
        }
        return;
      }
      // CC2dreg (0x0200..0x0218)
      if ((op & 0xFFF8) == 0x0200) {
        R[op & 7] = CC & 1u;
        return;
      }
      if ((op & 0xFFF8) == 0x0208) {
        CC = R[op & 7] != 0 ? 1u : 0u;
        return;
      }
      if (op == 0x0218) {
        CC ^= 1u;
        return;
      }
      // PushPopMultiple (0x0400..0x05FF)
      if ((op & 0xFE00) == 0x0400) {
        uint32_t W = (op >> 8) & 1;
        uint32_t D = (op >> 7) & 1;
        uint32_t Pf = (op >> 6) & 1;
        uint32_t dr = (op >> 3) & 7;
        uint32_t pr = op & 7;
        if (W) {
          if (D)
            for (int r = 7; r >= (int)dr; r--) {
              P[SPR] -= 4;
              mem.w32(P[SPR], R[r]);
            }
          if (Pf)
            for (int p = 5; p >= (int)pr; p--) {
              P[SPR] -= 4;
              mem.w32(P[SPR], P[p]);
            }
        } else {
          if (Pf)
            for (uint32_t p = pr; p <= 5; p++) {
              P[p] = mem.r32(P[SPR]);
              P[SPR] += 4;
            }
          if (D)
            for (uint32_t r = dr; r <= 7; r++) {
              R[r] = mem.r32(P[SPR]);
              P[SPR] += 4;
            }
        }
        return;
      }
      // CCmv (0x0600..0x07FF)
      if ((op & 0xFE00) == 0x0600) {
        uint32_t T = (op >> 8) & 1;
        uint32_t d = (op >> 7) & 1;
        uint32_t s = (op >> 6) & 1;
        uint32_t dst = (op >> 3) & 7;
        uint32_t src = op & 7;
        if ((CC & 1u) == T) {
          uint32_t v = s ? P[src] : R[src];
          if (d)
            P[dst] = v;
          else
            R[dst] = v;
        }
        return;
      }
      // CCflag (0x0800..0x0FFF)
      if ((op & 0xF800) == 0x0800) {
        uint32_t I = (op >> 10) & 1;
        uint32_t opc = (op >> 7) & 7;
        uint32_t G = (op >> 6) & 1;
        uint32_t y = (op >> 3) & 7;
        uint32_t x = op & 7;
        uint32_t lhs = G ? P[x] : R[x];
        uint32_t rhs;
        if (I)
          rhs = (opc == 3 || opc == 4) ? y : (uint32_t)sext(y, 3);
        else
          rhs = G ? P[y] : R[y];
        switch (opc) {
        case 0: CC = lhs == rhs; break;
        case 1: CC = (int32_t)lhs < (int32_t)rhs; break;
        case 2: CC = (int32_t)lhs <= (int32_t)rhs; break;
        case 3: CC = lhs < rhs; break;
        case 4: CC = lhs <= rhs; break;
        default: CC = 0; break;
        }
        return;
      }
      break;
    }
    case 1: {  // BRCC
      uint32_t T = (op >> 11) & 1;
      int32_t off10 = sext(op & 0x3FF, 10);
      if ((CC & 1u) == T)
        nextPC = instPC + (uint32_t)(off10 << 1);
      return;
    }
    case 2: {  // UJUMP (JUMP.S)
      int32_t off12 = sext(op & 0xFFF, 12);
      nextPC = instPC + (uint32_t)(off12 << 1);
      return;
    }
    case 3: {  // REGMV
      uint32_t gd = (op >> 9) & 7;
      uint32_t gs = (op >> 6) & 7;
      uint32_t dst = (op >> 3) & 7;
      uint32_t src = op & 7;
      setAll(gd, dst, getAll(gs, src));
      return;
    }
    case 4: {
      if ((op & 0xFC00) == 0x4000) {
        // ALU2op
        uint32_t opc = (op >> 6) & 0xF;
        uint32_t src = (op >> 3) & 7;
        uint32_t dst = op & 7;
        uint32_t sh = R[src];  // the entire 32 bits are the magnitude
        switch (opc) {
        case 0: R[dst] = sh >= 32 ? ((int32_t)R[dst] < 0 ? 0xFFFFFFFFu : 0u) : (uint32_t)((int32_t)R[dst] >> sh); return;
        case 1: R[dst] = sh >= 32 ? 0u : (R[dst] >> sh); return;
        case 2: R[dst] = sh >= 32 ? 0u : (R[dst] << sh); return;
        case 3: R[dst] = (uint32_t)((int32_t)R[dst] * (int32_t)R[src]); return;
        case 4: R[dst] = (R[dst] + R[src]) << 1; return;
        case 5: R[dst] = (R[dst] + R[src]) << 2; return;
        case 10: R[dst] = (uint32_t)(int32_t)(int16_t)(R[src] & 0xFFFF); return;
        case 11: R[dst] = R[src] & 0xFFFFu; return;
        case 12: R[dst] = (uint32_t)(int32_t)(int8_t)(R[src] & 0xFF); return;
        case 13: R[dst] = R[src] & 0xFFu; return;
        case 14: R[dst] = (uint32_t)(-(int32_t)R[src]); return;
        case 15: R[dst] = ~R[src]; return;
        }
      } else if ((op & 0xFC00) == 0x4400) {
        // PTR2op
        uint32_t opc = (op >> 6) & 0xF;
        uint32_t src = (op >> 3) & 7;
        uint32_t dst = op & 7;
        switch (opc) {
        case 0: P[dst] -= P[src]; return;
        case 1: P[dst] = P[src] << 2; return;
        case 3: P[dst] = P[src] >> 2; return;
        case 4: P[dst] = P[src] >> 1; return;
        case 6: P[dst] = (P[dst] + P[src]) << 1; return;
        case 7: P[dst] = (P[dst] + P[src]) << 2; return;
        }
      } else if ((op & 0xF800) == 0x4800) {
        // LOGI2op
        uint32_t opc = (op >> 8) & 7;
        uint32_t u5 = (op >> 3) & 31;
        uint32_t dst = op & 7;
        switch (opc) {
        case 0: CC = ((R[dst] >> u5) & 1u) == 0; return;
        case 1: CC = ((R[dst] >> u5) & 1u) != 0; return;
        case 2: R[dst] |= 1u << u5; return;
        case 3: R[dst] ^= 1u << u5; return;
        case 4: R[dst] &= ~(1u << u5); return;
        case 5: R[dst] = (uint32_t)((int32_t)R[dst] >> u5); return;
        case 6: R[dst] >>= u5; return;
        case 7: R[dst] <<= u5; return;
        }
      }
      break;
    }
    case 5: {  // COMP3op
      uint32_t opc = (op >> 9) & 7;
      uint32_t dst = (op >> 6) & 7;
      uint32_t src1 = (op >> 3) & 7;
      uint32_t src0 = op & 7;
      switch (opc) {
      case 0: R[dst] = R[src0] + R[src1]; return;
      case 1: R[dst] = R[src0] - R[src1]; return;
      case 2: R[dst] = R[src0] & R[src1]; return;
      case 3: R[dst] = R[src0] | R[src1]; return;
      case 4: R[dst] = R[src0] ^ R[src1]; return;
      case 5: P[dst] = P[src0] + P[src1]; return;
      case 6: P[dst] = P[src0] + (P[src1] << 1); return;
      case 7: P[dst] = P[src0] + (P[src1] << 2); return;
      }
      return;
    }
    case 6: {  // COMPI2opD / COMPI2opP
      uint32_t isP = (op >> 11) & 1;
      uint32_t isAdd = (op >> 10) & 1;
      int32_t imm7 = sext((op >> 3) & 0x7F, 7);
      uint32_t dst = op & 7;
      uint32_t& r = isP ? P[dst] : R[dst];
      if (isAdd)
        r += (uint32_t)imm7;
      else
        r = (uint32_t)imm7;
      return;
    }
    case 9: {  // LDST
      // 1001 sz(2) W aop(2) Z ptr reg; sz 3 is the index register forms
      uint32_t sz = (op >> 10) & 3;
      uint32_t W = (op >> 9) & 1;
      uint32_t aop = (op >> 7) & 3;
      if (sz == 3 || aop == 3)
        break;
      uint32_t Z = (op >> 6) & 1;
      uint32_t ptr = (op >> 3) & 7;
      uint32_t reg = op & 7;
      uint32_t addr = P[ptr];
      if (misaligned(addr, 4u >> sz, instPC))
        return;
      uint32_t step = sz == 0 ? 4 : sz == 1 ? 2
                                            : 1;
      if (W) {
        if (sz == 0)
          mem.w32(addr, Z ? P[reg] : R[reg]);
        else if (sz == 1)
          mem.w16(addr, (uint16_t)R[reg]);
        else
          mem.w8(addr, (uint8_t)R[reg]);
      } else if (sz == 0) {
        if (Z)
          P[reg] = mem.r32(addr);
        else
          R[reg] = mem.r32(addr);
      } else if (sz == 1) {
        uint16_t v = mem.r16(addr);
        R[reg] = Z ? (uint32_t)(int32_t)(int16_t)v : (uint32_t)v;
      } else {
        uint8_t v = mem.r8(addr);
        R[reg] = Z ? (uint32_t)(int32_t)(int8_t)v : (uint32_t)v;
      }
      if (aop == 0)
        P[ptr] += step;
      else if (aop == 1)
        P[ptr] -= step;
      return;
    }
    case 10:
    case 11: {
      if ((op & 0xFC00) == 0xB800) {
        // LDSTiiFP
        uint32_t W = (op >> 9) & 1;
        uint32_t off5 = (op >> 4) & 31;
        uint32_t reg4 = op & 15;
        uint32_t addr = P[FPR] - ((32u - off5) << 2);
        if (W)
          mem.w32(addr, reg4 < 8 ? R[reg4] : P[reg4 - 8]);
        else if (reg4 < 8)
          R[reg4] = mem.r32(addr);
        else
          P[reg4 - 8] = mem.r32(addr);
        return;
      }
      // LDSTii
      uint32_t W = (op >> 12) & 1;
      uint32_t opc = (op >> 10) & 3;
      uint32_t u4 = (op >> 6) & 15;
      uint32_t ptr = (op >> 3) & 7;
      uint32_t reg = op & 7;
      bool half = opc == 1 || opc == 2;
      if (misaligned(P[ptr] + (u4 << (half ? 1 : 2)), half ? 2 : 4, instPC))
        return;
      if (W) {
        if (opc == 0)
          mem.w32(P[ptr] + (u4 << 2), R[reg]);
        else if (opc == 1)
          mem.w16(P[ptr] + (u4 << 1), (uint16_t)R[reg]);
        else if (opc == 3)
          mem.w32(P[ptr] + (u4 << 2), P[reg]);
      } else {
        if (opc == 0)
          R[reg] = mem.r32(P[ptr] + (u4 << 2));
        else if (opc == 1)
          R[reg] = (uint32_t)mem.r16(P[ptr] + (u4 << 1));
        else if (opc == 2)
          R[reg] = (uint32_t)(int32_t)(int16_t)mem.r16(P[ptr] + (u4 << 1));
        else
          P[reg] = mem.r32(P[ptr] + (u4 << 2));
      }
      return;
    }
    }
    fprintf(stderr, "bfinrun: illegal 16-bit insn %04x at 0x%08x\n", op, instPC);
    dumpTrace();
    halted = true;
    exitCode = 127;
  }

  void run() {
    while (!halted) {
      uint32_t instPC = PC;
      uint16_t hw1 = mem.r16(instPC);
      uint32_t nextPC;
      if ((hw1 & 0xC000) == 0xC000) {
        uint16_t hw0 = mem.r16(instPC + 2);
        tracePC[traceIdx & 15] = instPC;
        traceOp[traceIdx & 15] = ((uint32_t)hw1 << 16) | hw0;
        traceIdx++;
        nextPC = instPC + 4;
        exec32(hw1, hw0, instPC, nextPC);
      } else {
        tracePC[traceIdx & 15] = instPC;
        traceOp[traceIdx & 15] = hw1;
        traceIdx++;
        nextPC = instPC + 2;
        exec16(hw1, instPC, nextPC);
      }
      // Hardware zero-overhead loop check (LC0 has priority over LC1 if both match)
      if (!halted) {
        if (instPC == LB[0] && LC[0] != 0) {
          if (--LC[0] != 0)
            nextPC = LT[0];
        } else if (instPC == LB[1] && LC[1] != 0) {
          if (--LC[1] != 0)
            nextPC = LT[1];
        }
      }
      if (!halted && textEnd && nextPC >= textEnd) {
        fprintf(stderr, "bfinrun: jump outside text: 0x%08x -> 0x%08x\n", instPC, nextPC);
        dumpTrace();
        halted = true;
        exitCode = 127;
      }
      PC = nextPC;
    }
  }
};

static void onAlarm(int) {
  fprintf(stderr, "bfinrun: timeout\n");
  _exit(124);
}

int main(int argc, char** argv) {
  int secs = 60, a = 1;
  if (argc > 3 && std::string_view(argv[1]) == "-t") {
    secs = atoi(argv[2]);
    a = 3;
  }
  if (a >= argc) {
    fprintf(stderr, "usage: bfinrun [-t seconds] prog.elf [args...]\n");
    return 2;
  }
  signal(SIGALRM, onAlarm);
  alarm((unsigned)secs);

  FILE* fp = fopen(argv[a], "rb");
  if (!fp) {
    perror(argv[a]);
    return 2;
  }
  fseek(fp, 0, SEEK_END);
  long fsz = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  uint8_t* img = (uint8_t*)malloc((size_t)fsz);
  if (fread(img, 1, (size_t)fsz, fp) != (size_t)fsz) {
    fclose(fp);
    free(img);
    return 2;
  }
  fclose(fp);

  if ((size_t)fsz < sizeof(Elf32_Ehdr))
    return 2;
  Elf32_Ehdr eh;
  memcpy(&eh, img, sizeof(eh));
  if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS32 || eh.e_machine != 106) {
    fprintf(stderr, "bfinrun: not a Blackfin ELF32 executable\n");
    free(img);
    return 2;
  }

  Cpu cpu;
  cpu.exePath = argv[a];
  uint32_t maxEnd = 0x10000000u;
  for (uint16_t i = 0; i < eh.e_phnum; i++) {
    Elf32_Phdr ph;
    memcpy(&ph, img + eh.e_phoff + i * eh.e_phentsize, sizeof(ph));
    if (ph.p_type != PT_LOAD)
      continue;
    if (ph.p_filesz)
      cpu.mem.copyIn(ph.p_vaddr, img + ph.p_offset, ph.p_filesz);
    if (ph.p_memsz > ph.p_filesz)
      cpu.mem.zeroRange(ph.p_vaddr + ph.p_filesz, ph.p_memsz - ph.p_filesz);
    if (ph.p_flags & PF_X)
      cpu.textEnd = ph.p_vaddr + ph.p_memsz;
    if (ph.p_vaddr + ph.p_memsz > maxEnd && ph.p_vaddr < 0x30000000u)
      maxEnd = ph.p_vaddr + ph.p_memsz;
  }
  free(img);
  cpu.mem.brkCur = (maxEnd + PAGE_MASK) & ~PAGE_MASK;

  // Setup initial Linux stack: [SP] = argc, [SP+4..] = argv[], NULL, NULL
  uint32_t sp = 0x7FFF0000u;
  int gargc = argc - a;
  uint32_t* argAddrs = (uint32_t*)malloc((size_t)gargc * sizeof(uint32_t));
  for (int i = gargc - 1; i >= 0; i--) {
    size_t len = strlen(argv[a + i]) + 1;
    sp -= (uint32_t)len;
    cpu.mem.copyIn(sp, argv[a + i], len);
    argAddrs[i] = sp;
  }
  sp &= ~15u;
  // Push NULL (envp), NULL (argv end), argv pointers, argc
  sp -= 4;
  cpu.mem.w32(sp, 0);
  sp -= 4;
  cpu.mem.w32(sp, 0);
  for (int i = gargc - 1; i >= 0; i--) {
    sp -= 4;
    cpu.mem.w32(sp, argAddrs[i]);
  }
  sp -= 4;
  cpu.mem.w32(sp, (uint32_t)gargc);
  free(argAddrs);

  cpu.P[Cpu::SPR] = sp;  // SP
  cpu.PC = eh.e_entry;
  cpu.run();
  return cpu.exitCode;
}
