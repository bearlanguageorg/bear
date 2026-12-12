// rivr - freestanding C caller of tests/obj/lib.rv for every target:
// exits with the number of the first failing check, 0 when all pass
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

long long add3(long long a, long long b, long long c);
long long widen(int k);
long long widenu(unsigned k);
int lowbyte(unsigned char c, short s);
long long pick(_Bool b, long long x, long long y);
double scale(double x, float y, int k);
long long sum(const long long* p, long long n);
unsigned char nth(long long k);
struct Rec { unsigned char a; unsigned long long b; unsigned short c; unsigned char d[3]; int e; };
long long rec(struct Rec* r);
extern long long total;
long long addTotal(long long v);

struct I2 { long long a, b; };
struct I3 { long long a, b, c; };
struct F2 { float a, b; };
struct D2 { double a, b; };
struct FI { float f; int i; };
struct DI { double d; long long i; };
struct C3 { unsigned char a, b, c; };
struct H4 { float a, b, c, d; };
long long takeI2(struct I2 s);
long long takeI3(struct I3 s);
double takeF2(struct F2 s);
double takeD2(struct D2 s);
long long takeFI(struct FI s);
double takeDI(struct DI s);
long long takeC3(struct C3 s);
double takeH4(struct H4 s);
double lateD(double a, double b, double c, double d, double e, double f, double g, double h, struct D2 s, double z);
long long lateI(long long a, long long b, long long c, long long d, long long e, long long f, long long g, struct I2 s, long long z);
long long mixed(struct C3 c, double x, struct I3 m, struct F2 f, int k);
double tenD(double a, double b, double c, double d, double e, double f, double g, double h, double i, float j);
long long callback(long long (*f)(long long), long long x);
double callbackD2(struct D2 (*f)(struct D2, double), struct D2 d);
long long (*pickFn(void))(long long, long long);
struct I2 makeI2(long long x);
struct I3 makeI3(long long x);
struct F2 makeF2(float x);
struct D2 makeD2(double x);
struct FI makeFI(float x);
struct DI makeDI(double x);
struct C3 makeC3(unsigned char x);
struct H4 makeH4(float x);
union UF { float a; float b[2]; };
union UD { double d; long long i; };
union UFD { float f; double d; };
struct SU { float x; union UF u; };
double takeUF(union UF u);
long long takeUD(union UD u);
double takeUFD(union UFD u);
double takeSU(struct SU s);
union UF makeUF(float x);
union UD makeUD(double x);
struct SU makeSU(float x);
extern long long* totalPtr;
extern long long (*const fnTab[2])(long long, long long);
extern const char* const libName;

// called from rivr; data through the TOC pointer on ppc64
static long long scaleBy = 2;
static long long twice(long long x) { return scaleBy * x; }
static struct D2 swapD2(struct D2 d, double k) { struct D2 r; r.a = d.b * k; r.b = d.a; return r; }

// a value the compiler cannot see, so arguments really pass in registers
static volatile int opaque = 1;

int check(void) {
  long long a[5] = {1, 2, 3, 4, 5};
  int k = opaque;
  if (add3(1, -2, 40 * k) != 39) return 1;
  if (widen(-5 * k) != -5) return 2;
  if (widenu(0xfffffffbu * k) != 4294967291ll) return 3;
  if (lowbyte(200 * k, -300 * k) != -100) return 4;
  if (pick(k, 7, 8) != 7 || pick(!k, 7, 8) != 8) return 5;
  if (scale(1.5, 2.0f, -3 * k) != 0.0) return 6;
  if (sum(a, 5) != 15) return 7;
  if (nth(2 * k) != 'v') return 8;
  // fields one by one: an aggregate initializer may call memset
  struct Rec r;
  r.a = 3 * k; r.b = 40; r.c = 5; r.d[2] = 7; r.e = 0;
  if (rec(&r) != 3 + 40 + 5000 + 700000 || r.e != 6) return 9;
  if (total != 5 || addTotal(10 * k) != 15) return 10;
  total = 100;
  if (addTotal(1) != 101) return 11;
  // structs by value, set field by field
  struct I2 i2; i2.a = 1 * k; i2.b = 2;
  struct I3 i3; i3.a = 1 * k; i3.b = 2; i3.c = 3;
  struct F2 f2; f2.a = 1.0f * k; f2.b = 2.0f;
  struct D2 d2; d2.a = 1.0 * k; d2.b = 2.0;
  struct FI fi; fi.f = 1.0f * k; fi.i = 2;
  struct DI di; di.d = 1.0 * k; di.i = 2;
  struct C3 c3; c3.a = 1 * k; c3.b = 2; c3.c = 3;
  struct H4 h4; h4.a = 1.0f * k; h4.b = 2.0f; h4.c = 3.0f; h4.d = 4.0f;
  if (takeI2(i2) != 21) return 12;
  if (takeI3(i3) != 321) return 13;
  if (takeF2(f2) != 21.0) return 14;
  if (takeD2(d2) != 21.0) return 15;
  if (takeFI(fi) != 21) return 16;
  if (takeDI(di) != 21.0) return 17;
  if (takeC3(c3) != 321) return 18;
  if (takeH4(h4) != 4321.0) return 19;
  if (lateD(1, 2, 3, 4, 5, 6, 7, 8 * k, d2, 9) != 9 + 10 + 200 + 9000) return 20;
  if (lateI(1, 2, 3, 4, 5, 6, 7 * k, i2, 9) != 8 + 10 + 200 + 9000) return 21;
  if (mixed(c3, 4.0 * k, i3, f2, 5) != 321 + 4000 + 3210000 + 210000000 + 5) return 22;
  struct I2 ri2 = makeI2(5 * k);
  if (ri2.a != 5 || ri2.b != 10) return 23;
  struct I3 ri3 = makeI3(5 * k);
  if (ri3.a != 5 || ri3.b != 10 || ri3.c != 15) return 24;
  struct F2 rf2 = makeF2(1.5f * k);
  if (rf2.a != 1.5f || rf2.b != 3.0f) return 25;
  struct D2 rd2 = makeD2(1.5 * k);
  if (rd2.a != 1.5 || rd2.b != 3.0) return 26;
  struct FI rfi = makeFI(1.5f * k);
  if (rfi.f != 1.5f || rfi.i != 7) return 27;
  struct DI rdi = makeDI(1.5 * k);
  if (rdi.d != 1.5 || rdi.i != -9) return 28;
  struct C3 rc3 = makeC3(5 * k);
  if (rc3.a != 5 || rc3.b != 6 || rc3.c != 7) return 29;
  struct H4 rh4 = makeH4(1.5f * k);
  if (rh4.a != 1.5f || rh4.b != 2.5f || rh4.c != 3.5f || rh4.d != 4.5f) return 30;
  if (tenD(1 * k, 2, 3, 4, 5, 6, 7, 8, 9, 0.5f) != 1 + 80 + 900 + 500) return 31;
  if (callback(twice, 20 * k) != 41) return 32;
  if (callbackD2(swapD2, d2) != 6.0 + 10.0) return 33;
  if (pickFn()(6 * k, 7) != 43) return 34;
  union UF uf; uf.b[0] = 1.0f * k; uf.b[1] = 2.0f;
  union UD ud; ud.i = 41 * k;
  union UFD ufd; ufd.d = 1.5 * k;
  struct SU su; su.x = 1.0f * k; su.u.b[0] = 2.0f; su.u.b[1] = 3.0f;
  if (takeUF(uf) != 21.0) return 35;
#if defined(__sparc__) && defined(__arch64__)
  // the V9 ABI (GCC) passes and returns unions in integer registers, clang
  // unions of a float member in float registers: called as their images
  if (((long long (*)(long long))takeUD)(ud.i) != 42) return 36;
  union { union UFD u; long long i; } pun;
  pun.u = ufd;
  if (((double (*)(long long))takeUFD)(pun.i) != 3.0) return 37;
#else
  if (takeUD(ud) != 42) return 36;
  if (takeUFD(ufd) != 3.0) return 37;
#endif
  if (takeSU(su) != 321.0) return 38;
  union UF ruf = makeUF(1.5f * k);
  if (ruf.b[0] != 1.5f || ruf.b[1] != 3.0f) return 39;
#if defined(__sparc__) && defined(__arch64__)
  union UD rud;
  rud.i = ((long long (*)(double))makeUD)(2.5 * k);
#else
  union UD rud = makeUD(2.5 * k);
#endif
  if (rud.d != 2.5) return 40;
  struct SU rsu = makeSU(1.0f * k);
  if (rsu.x != 1.0f || rsu.u.b[0] != 2.0f || rsu.u.b[1] != 3.0f) return 41;
  if (totalPtr != &total || fnTab[1](2 * k, 3) != 7 || libName[3] != 'r') return 42;
  return 0;
}

// process entry: call check, exit with its result
#if defined(_WIN32)
// i386: rivr's functions are stdcall, so compiled with that as the default (cl /Gz)
__declspec(dllimport) void __stdcall ExitProcess(unsigned code);
void __cdecl mainCRTStartup(void) { ExitProcess((unsigned)check()); }
#elif defined(__x86_64__)
__asm__(".globl _start\n_start:\n call check\n mov %eax, %edi\n mov $60, %eax\n syscall\n");
#elif defined(__i386__)
__asm__(".globl _start\n_start:\n call check\n mov %eax, %ebx\n mov $1, %eax\n int $0x80\n");
#elif defined(__aarch64__)
__asm__(".globl _start\n_start:\n bl check\n mov x8, #93\n svc #0\n");
#elif defined(__riscv)
__asm__(".globl _start\n_start:\n call check\n li a7, 93\n ecall\n");
#elif defined(__powerpc64__)
// C code addresses data through the TOC pointer r2
__asm__(".globl _start\n_start:\n bl 1f\n1: mflr 12\n addis 2, 12, .TOC.-1b@ha\n addi 2, 2, .TOC.-1b@l\n"
        " stdu 1, -32(1)\n bl check\n nop\n li 0, 1\n sc\n");
#elif defined(__powerpc__)
__asm__(".globl _start\n_start:\n stwu 1, -16(1)\n bl check\n li 0, 1\n sc\n");
#elif defined(__ia64__)
// C code addresses data through gp; a frame for check's output register
__asm__(".globl _start\n.proc _start\n_start:\n alloc r2 = ar.pfs, 0, 0, 1, 0\n movl gp = __gp\n"
        " adds r12 = -16, r12 ;;\n br.call.sptk.many b0 = check ;;\n mov out0 = r8\n mov r15 = 1025 ;;\n"
        " break.m 0x100000 ;;\n.endp _start\n");
#elif defined(__arm__)
__asm__(".globl _start\n_start:\n bl check\n mov r7, #1\n svc #0\n");
#elif defined(__mips__)
// __start, the MIPS linkers' default entry; o32 reserves the a0-a3 home area
#if _MIPS_SIM == _ABI64
__asm__(".globl __start\n__start:\n daddiu $sp, $sp, -16\n jal check\n move $4, $2\n li $2, 5058\n syscall\n");
#else
__asm__(".globl __start\n__start:\n addiu $sp, $sp, -16\n jal check\n move $4, $2\n li $2, 4001\n syscall\n");
#endif
#elif defined(__hppa__) && defined(__LP64__)
// C code addresses data through gp (r27); a frame for check: the argument
// home and the 48-byte frame marker of the 64-bit runtime
__asm__(".globl _start\n_start:\n ldo 128(%sp),%sp\n ldil L%__gp,%r27\n ldo R%__gp(%r27),%r27\n"
        " b,l check,%r2\n nop\n copy %r28,%r26\n ldi 1,%r20\n ble 0x100(%sr2,%r0)\n nop\n");
#elif defined(__sparc__) && defined(__arch64__)
// a frame: the window save area and argument words
__asm__(".globl _start\n_start:\n add %sp, -192, %sp\n call check\n nop\n mov 1, %g1\n ta 0x6d\n");
#elif defined(__sparc__)
__asm__(".globl _start\n_start:\n add %sp, -96, %sp\n call check\n nop\n mov 1, %g1\n ta 0x10\n");
#elif defined(__i860__)
__asm__(".globl _start\n_start:\n call check\n nop\n adds 93,%r0,%r28\n trap %r0,%r0,%r0\n");
#elif defined(__bfin__)
// C names have a leading underscore; 12 bytes of argument area
__asm__(".globl __start\n__start:\n SP += -12;\n call _check;\n P0 = 1 (X);\n EXCPT 0;\n");
#endif

// gcc copies structures by memcpy also when freestanding (i860)
#if defined(__i860__)
__attribute__((optimize("no-tree-loop-distribute-patterns")))
void* memcpy(void* d, const void* s, unsigned long n) {
  unsigned char* p = d;
  const unsigned char* q = s;
  while (n--) *p++ = *q++;
  return d;
}
#endif
