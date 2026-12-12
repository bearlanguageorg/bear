# rivr

A minimal native code generator and a lightweight C++/Rust-like systems
programming language.

Copyright (C) 2026 René Rebe <rene@exactco.de>
Licensed under the GNU General Public License, version 2 (GPL-2.0).

## Goal

- 90% of the performance of gcc and LLVM/clang with less than 5% of their
  code size.
- Small: the whole toolchain should stay within about 10x the size of LuaJIT
  (LuaJIT is about 480 KB, so the budget is about 5 MB).
- Native code for CISC and RISC CPUs, with their SIMD ISA extensions.
- No dependency on an external assembler, linker or a large backend such as
  LLVM.

## Architecture

Basically an ultra-minimal LLVM, built in layers:

```
  high-level language
        |  overlays: pre-processing passes for advanced features
        v
  core language (statically typed, small)
        |  lowering
        v
  RISC-like SSA IR (target independent)
        |  instruction selection, register allocation, encoding
        v
  machine code buffer --> ELF (AOT) / executable memory (JIT)
```

- **High-level language:** what users write. Advanced features are not built
  into the compiler core. They are overlays: pre-processing passes that
  rewrite the source into the core language.
- **Core language:** small and statically typed. It is the only language the
  front-end proper type-checks and lowers.
- **RISC-like SSA IR:** a load/store, three-address IR in SSA form with
  simple, regular operations. It maps directly onto RISC targets; on CISC
  (x86-64), instruction selection folds operations into memory operands and
  addressing modes.
- **Backends:** one per target ISA. Each emits machine code straight into a
  buffer, with no external assembler.

## Design decisions

| Area             | Decision                                                      |
|------------------|---------------------------------------------------------------|
| Implementation   | Bootstrap compiler in lightweight C++ (C++17, no exceptions or RTTI, own containers), later self-hosted in rivr |
| Compilation      | AOT and JIT share one backend that writes machine code to a buffer |
| AOT output       | ELF relocatables, executables and shared objects              |
| JIT              | The same code buffer, mapped executable and run in-process; its ELF image for gdb (`-g`) and the backtraces of `throw` |
| Memory model     | C++-like with RAII: move semantics and destructors (Drop)      |
| Language core    | Structs, monomorphized generics, traits, Option/Result, bounds-checked slices |
| Borrow checking  | No full borrow checker (a simple local one may come later)     |
| SIMD             | Loop vectorizer (element-wise and search loops; mixed element widths in lanes of the width the values need, selects by lane masks, bodies with branches predicated, reductions, interleaved structures) for x86-64 SSE2 to AVX-512, MMX and 3DNow!, i386 MMX, 3DNow!, SSE and SSE2, AArch64 NEON, SVE and SVE2, RISC-V V, POWER8 VMX/VSX, AltiVec, ARMv7 NEON, SPARC VIS, IA-64's multimedia instructions and the i860's FP pairs; no vector types in the language yet |

## Targets

| `--target` | Architecture | ABI and output |
|------------|--------------|----------------|
| `rv64` | RISC-V 64, RV64GC (C removable by `--cpu -c`), optionally Zba, Zbb, Zbs, Zicond, Zicbop, Zicclsm, Zfa, Zfh, Zfhmin, V, Zvbb, Zvfhmin, Zvfh | LP64D, static ELF, shared objects, JIT |
| `arm64` | AArch64 with NEON (including `mla`/`mls`, widening `umull`/`smull`/`umlal`/`smlal`, `shrn`/`rshrn`, unpacked `ld2`-`ld4`/16-byte widening loads and paired narrowing stores), optionally FP16, FHM (`fmlal`/`fmlal2`), SVE and SVE2 | AAPCS64, static ELF, shared objects, JIT |
| `arm64-macos` | Apple Silicon AArch64 with NEON, optionally FP16 and FHM (`--cpu +fhm`); Darwin/XNU ABI (`_`, `x16` + `svc #0x80`, 16 KiB pages) | Mach-O 64-bit PIE executables (with `LC_DYLD_CHAINED_FIXUPS` and built-in ad-hoc SHA-256 `LC_CODE_SIGNATURE`), `-c` `.o`, `-shared` `.dylib`, `-g` `__DWARF`, `MAP_JIT` |
| `x86-64` | x86-64 with SSE2, optionally AVX2, AVX-512, F16C, MMX, 3DNow! (and its extensions), BMI1, BMI2, LZCNT | System V AMD64, static ELF, shared objects, JIT |
| `x86-64-macos` | Intel macOS x86-64 with SSE2, optionally AVX2, AVX-512, F16C, BMI1/2, LZCNT; Darwin/XNU ABI (`_`, `0x2000000 \| nr` + `syscall`, 4 KiB pages; verified on macOS 10.14.6 Mojave / Intel Core i7-4850HQ: 246/246 portable tests + `x86-64-v3` AVX2) | Mach-O 64-bit PIE executables (`LC_DYLD_INFO_ONLY` + ad-hoc SHA-256 `LC_CODE_SIGNATURE`), `-c` `.o`, `-shared` `.dylib`, `-g` `__DWARF`, JIT |
| `x86-64-windows` | Windows x86-64 with SSE2, optionally AVX2, AVX-512, F16C, BMI1/2, LZCNT; Microsoft's x64 calling convention, so Windows calls rivr functions (window procedures); a system call named by a string (`syscall("kernel32.dll!WriteFile", ...)`) imports that function and calls it (words and floats as arguments), the library's POSIX-like calls a runtime function over `kernel32.dll` (`lib/sys/windows.rv`) | PE32+ executables (movable by base relocations, `--image-base` fixes them; import tables, COFF symbols, `-g` DWARF), DLLs (`-shared`), COFF objects for `link.exe` and `lld-link` (`-c`); JIT on Windows (a rivr built by `msvc.bat`) |
| `i386-windows` | 32-bit Windows x86, the i486 baseline with the x87 (set to 64-bit precision at the start), the extensions of `i386`; functions are stdcall (as MSVC's `/Gz`), imported ones and those called through pointers may also follow the C convention; the runtime of `x86-64-windows` | PE32 executables, DLLs, COFF objects (`_name@bytes`; 64-bit fields aligned to 8 as MSVC's); JIT on Windows (a 32-bit rivr built by `msvc.bat`) |
| `i386` | 32-bit x86, the i486 baseline with the x87, optionally cmov, MMX, 3DNow! (and its extensions), SSE, SSE2, SSE3, BMI1, BMI2, LZCNT | System V i386, static ELF32, objects, shared objects, JIT |
| `ppc64` | PowerPC 64 little endian, POWER4 level (ISA 2.01 without `fsqrt`), POWER8 with VSX by `--cpu power8`, POWER10 with ISA 3.0 (`+isa3`: `lxv`/`stxv`, `mod*`, `xxspltib`) by `--cpu power10` | ELFv2, static ELF, shared objects, JIT |
| `ppc64be` | PowerPC 64 big endian, POWER4 level (ISA 2.01 without `fsqrt`), POWER8 with VSX by `--cpu power8`, POWER10 with ISA 3.0 (`+isa3`: `lxv`/`stxv`, `mod*`, `xxspltib`) by `--cpu power10` | ELFv2, static ELF, shared objects, JIT |
| `ppc` | 32-bit PowerPC big endian, classic G3/G4 FPU, optionally AltiVec | SysV, static ELF32, JIT |
| `ia64` | IA-64 (Itanium 2) | Itanium software conventions, static ELF, JIT |
| `arm` | 32-bit ARM, ARMv7-A (A32) with VFPv3-D16, little endian, optionally idiv, VFPv4 and NEON | AAPCS-VFP (`gnueabihf`), static ELF32, shared objects, JIT |
| `alpha` | DEC Alpha, EV56 with BWX, optionally EV6's FIX, CIX, MVI | Linux Alpha (OSF/1 calling standard), static ELF, JIT |
| `mips` | MIPS big endian, MIPS II with FPU, optionally MIPS32 / MIPS32r2 | o32, static ELF32, JIT |
| `mipsel` | MIPS little endian, MIPS II with FPU, optionally MIPS32 / MIPS32r2 | o32, static ELF32, JIT |
| `mips64` | MIPS 64 big endian, MIPS IV (R5000), optionally MIPS64r2 | n64, static ELF, JIT |
| `mips64el` | MIPS 64 little endian, MIPS IV (R5000), optionally MIPS64r2 | n64, static ELF, JIT |
| `sparc` | SPARC V7, 32-bit big endian, register windows, optionally V8's multiply and divide (`--cpu +v8`) or V8+ (V9 instructions, `--cpu +v8plus`, the UltraSPARC models) | SysV SPARC ABI (V8+: SCD 2.4), static ELF32 |
| `sparc64` | SPARC V9 with VIS 1 (32 double FP regs, `BPr`/`MOVR`, `ASI_PRIMARY_LITTLE`, `P_TAIL`), 64-bit big endian, register windows; optionally VIS 2/3, FMAF, CBcond (`--cpu niagara4`) | SPARC V9 ABI (stack bias 2047), static ELF, objects |
| `m68k` | Motorola 68020 with a 68881/68882 FPU, big endian | Linux m68k (gcc's), static ELF32 |
| `hppa` | PA-RISC 1.1, big endian, optionally PA 2.0's fused multiply-add (`--cpu +fma`) and the multimedia halfword lanes MAX-1 and MAX-2 (`+max1`, `+max2`) | 32-bit Linux hppa runtime, static ELF32 (JIT not run: no PA-RISC host here); tested on a PA-8900 (`REMOTE`) |
| `hppa64` | PA-RISC 2.0 wide mode, big endian | HP's 64-bit runtime (as hppa64-linux), static ELF64, objects; **not working in wide mode yet**: a PA-8900 with a 64-bit Linux 6.6 kernel starts the executables, but their system calls fail (`write` ENOTDIR, `exit` EFAULT under strace), not analyzed; checked in narrow mode (see below) |
| `sh4` | SuperH SH-4 with its FPU, little endian | Linux SH (gcc's), static ELF32 |
| `i860` | Intel i860XR, little endian, pipelined FP, dual-instruction mode, 2-lane vectors in FP pairs | Linux/i860 (the port's gcc), static ELF32, objects |
| `avr` | 8-bit AVR, the ATmega2560 (avr6), 16-bit words in register pairs, freestanding (proof of concept) | avr-gcc's, static ELF32 with a startup stub, no floats yet |
| `bfin` | Analog Devices Blackfin (ADSP-BF5xx), 32-bit little endian DSP, split data (`R0`–`R7`) and pointer (`P0`–`P5`) registers, 16/32-bit encodings, hardware zero-overhead loops (`LSETUP`), 2×16-bit DSP SIMD, IEEE 754 soft-float | Linux Blackfin ABI (`R0`–`R2` + 12-byte home area, `EXCPT 0`), static ELF32, user-mode runner (`tests/bfinrun.cc`) |

The default target is the host (`rivr --host-target` prints it), or `rv64`
on other hosts. All targets run the same test suite (avr a subset), natively on a
matching host and otherwise under qemu user-mode emulation.

## Status

The bootstrap compiler is about 68900 lines of C++ in its `clang-format`
layout (48900 before that reformat, which put every statement of an `if`,
`else` or loop and every block statement on a line of its own), with 15 backend families for 23 targets. Built with `-Os` and stripped, the binary is about
1.0 MB.

The newest target is i386 (`codegen/x86/` in a 32-bit mode, the x87
through a stackifier): executables, objects and the JIT under qemu, all
test modes. Before it, Alpha (`codegen/alpha/`), MIPS (`codegen/mips/`; o32 and n64 in both
byte orders), SPARC (`codegen/sparc/`; V7, V8 and V9), m68k
(`codegen/m68k/`), PA-RISC (`codegen/hppa/`; 1.1 and 2.0 wide mode),
SuperH SH-4 (`codegen/sh/`) and i860 (`codegen/i860/`) are the newest
backends: executables under qemu (i860 in Linux/i860 on MAME, also
objects; PA-RISC 2.0 converted to run in narrow mode), MIPS also objects
and the JIT, SPARC objects on V9; Alpha's, m68k's, 32-bit PA-RISC's and
SH-4's objects need toolchains not at hand here, their JIT their hosts
(see the backends below). Before them, IA-64 (`codegen/ia64/`): executables and
objects, no JIT (see below and the limitations). The 8-bit AVR
(`codegen/avr/`, the ATmega2560) is a freestanding proof of concept, the
first target whose words are narrower than 32 bits: executables under
qemu-system-avr, a subset of the tests (see the AVR backend below).

Working end to end on all targets:

- Lexer, recursive descent parser, and type checker for the core language (v0)
- Lowering straight to SSA form (Braun et al.): scalar locals never touch
  memory, unlike the alloca/load/store IR that clang and gcc emit and
  clean up later. While building, the IR is also simplified with the rules
  `-O1` uses (constant folding, algebraic identities, constants of
  chained sums, products and bit operations combined: `(x + 12) + 8` is
  `x + 20`, so nested field addresses are one sum), and identical pure
  instructions in a block are numbered to one. Within a block, stack slot
  stores are forwarded to later loads, repeated loads reuse the first, and
  stores overwritten before any read are dropped. Calls and accesses
  through other pointers make this conservative.
- A target-independent linear scan register allocator with register
  classes (integer and floating point), on SSA-derived live ranges with
  holes (Wimmer and Franz), so phi temporaries share registers with the
  values they carry. Both sides of a copy prefer the same register, which
  removes most phi and calling-convention moves. Intervals are not split.
  When registers run out, the cheapest choice is spilled, with uses
  weighted by loop depth (natural loops of the retreating edges) and the
  sum divided by the instructions the interval covers plus 25, so short
  temporaries count by their uses and long values by their use density
  (Chaitin's cost / degree, "Register allocation & spilling via graph
  coloring", 1982; LLVM's `normalizeSpillWeight`). An interval no other
  of its class starts inside is not spilled while an eviction is possible
  (spilling it frees the register for no later interval; Chaitin's
  infinite spill cost): i386 SHA-256 runs 40% fewer instructions, m68k
  37%, the image kernels 22% and 12%. Spilled
  values go through reserved per-class scratch registers (an instruction
  with more spilled uses of a class, a fused multiply-add, borrows another
  register of the class, saved around it in an emergency slot as LLVM's
  RegScavenger does; also where a scratch register shares storage with
  another operand's), and a copy to or from a spilled value becomes one
  load or store. Registers of classes that share storage
  (`RegInfo::alias`: SH-4's quads and their pairs; or the same registers
  in two classes' orders: scalar floats and vectors in x86's `xmm` and
  AArch64's `v` registers) block each other in the scan, are not evicted
  across classes, and spill code of one class through its scratch
  registers keeps the other from allocating those it shares. Vector values
  spill like the others (Chaitin's spill everywhere; the spill hooks take
  the value's class, as one register may hold either): to slots of the
  unit's vector size (`Target::spillSize`, 8 to 64 bytes) aligned to it up
  to the stack's alignment (`Target::spillAlign`), loaded and stored whole
  by the backend's vector move. x86-64's System V stack is aligned to 16
  bytes, so AVX2's and AVX-512's 32 and 64-byte slots are 16-byte aligned
  and moved by `vmovdqu`/`vmovdqu64`, which take any alignment, instead of
  realigning frames (which needs a frame pointer); 16-byte slots stay
  aligned for legacy SSE's memory operands, into which x86 folds spilled
  vector sources (`padd`, `psub`, `pand`, `por`, `pxor`, `pmullw`,
  `pcmpeqd`, `addps` and the other float operations, `punpckl`, 3DNow!'s:
  `X86::foldSpill`, the same as for scalars). AArch64 NEON spills `q`
  registers by `ldr q`/`str q`; a vector stays out of `v8`-`v15` across
  calls, which preserve only their low halves `d8`-`d15`
  (`RegInfo::vecClobbered`, AAPCS64); PowerPC's AltiVec by `lvx`/`stvx`
  through `v0` and `v1`. Scalable vectors (SVE, RISC-V V) have no slot of
  a fixed size and do not spill yet; nor does 32-bit ARM's NEON
  (`Target::vecSpills`). `--vec-regs N` sets the vectorizer's budget
  beyond the registers to test vector spills (`tests/vecspill.rv`). A value whose only
  definition is a single-instruction constant load (on AArch64, RISC-V
  64 and 64-bit PowerPC also a global's address) is rematerialized
  instead (Briggs, Cooper and Torczon): no slot, the load again at each
  use, a quarter of its spill weight. Before allocation,
  machine instructions whose results nobody reads are removed, like
  address arithmetic that selection folded into load and store offsets.
  Classes with scratch registers to spare allocate them too
  (`RegInfo::scratchFree`, per register): their spilled values are
  rewritten into short-lived temporaries, loaded before each use and
  stored after each definition, and the scan runs again with the full
  set until nothing new spills (spill everywhere, iterated: Chaitin 1982,
  Poletto and Sarkar 1999), so one cold spill no longer costs a function
  two registers (i386 adler32: no stack reload in the inner loop; the
  kernel suites 9% less i386 code, 21-23% fewer stack accesses in
  loops); only a temporary without a register makes the scan reserve
  them. A spilled value that a loop reads but does not define is loaded
  once before the loop (at its preheader's jump) into a temporary of its
  own, for the outermost such loop around its reads where a register
  holds values of less spill cost there than the reloads saved, the
  heaviest values first; a loop temporary spilled again splits only at
  loops within its own (spill code at loop boundaries: Callahan and
  Koblenz, "Register allocation via hierarchical graph coloring", PLDI
  1991). CoreMark i386 `--cpu i686` 8187 to 8129 million instructions
  (the matrix code 3106 to 3046), the test programs under qemu up to 4.7%
  fewer on i386 (adler32; scimark 4.4%), x86-64 CoreMark 1.2%, none more
  (`tests/spillloops.rv`). After allocation a reload of a spill slot into a register that
  still holds it goes (per block, until the register or the slot is
  written or a call clobbers; spill slots have no address): on the Atom
  CoreMark +0.9%, SciMark's sparse multiply +10%. A reload of a slot
  another register holds becomes a register copy where the target offers
  one (x86: a store and its reload, or two reloads of one slot, as
  `mov %ebx,8(%esp)` then `mov %ebx,%edx`), and a spill store that the
  block overwrites before any reload goes, so does a store of a register
  still holding the slot's value and a reload whose register the block
  writes before reading it. Reloads fold into memory operands where the
  target has the form (`Target::foldSpill`; Appel and George, "Optimal
  spilling for CISC machines with few registers", 2001): a spilled use
  becomes the instruction's memory operand instead of a load into a
  register (x86 `and.m`, `xor.m`, `add.m`, `sub.m`, `imul.m`, `cmp` on the
  slot, SSE `addsd` and friends, `ucomisd`; m68k `add.l`, `sub.l`,
  `and.l`, `or.l`, `muls.l`, `divs.l`/`divu.l` from `<ea>`, `cmp.l`,
  `cmpi.l`, `tst.l`, 68881 `fadd.d` and friends, `fcmp.d`), and a spilled
  two-address def of the same value becomes read-modify-write on the slot
  (`add [m], r`, `and [m], imm`; m68k for data registers, x86-64 only for
  full-width forms, whose 32-bit ones would leave the slot's upper half),
  in the spill everywhere rewriting and in the final one: one instruction
  and one temporary register less per folded use. Spill slot coalescing
  (Chaitin's coalescing applied to slots) runs after the allocation on
  the final code, as the rewriting rounds each see only part of the
  spilled values: every spilled value gets its own slot, a slot's liveness
  comes from its loads and stores (a memory operand that writes it, as
  read-modify-write, interferes with all slots live there), a slot
  interferes with those live at its stores but the one whose value the
  store copies (a register still holding it), and slots copied into each
  other share one where they do not interfere; innermost loops' copies
  first, along each chain of copies from the value no copy stores (breadth
  first), so a rotation pairs each phi with the value it carries into the
  round instead of in its middle. Slots no copy joins stay apart (debug
  locations, below). SHA-256's round on i386 (`lib/sha256.rv`, objdump
  of the loop) went from 62 instructions with 25 memory accesses to 54
  with 20 (gcc 16 `-m32 -march=i486 -O2`: 52 and 18; x86-64 49 and 2
  unchanged, gcc 47 and 2); executed instructions under qemu, before and
  after: i386 SHA-256 test 119225 to 112486 (-5.7%), CoreMark -1.7%,
  linpack -0.8%, SciMark -0.3%, Dhrystone -0.2%; x86-64 CoreMark -0.5%,
  linpack -0.6%; m68k SHA-256 -3.6%, CoreMark -1.1%, linpack -0.4%;
  Richards unchanged, nothing grows. The rest of that rotation is not a
  slot problem: b, c, d (f, g, h) live at once in the round, so each
  chain of copies needs a slot change per value per round however slots
  are shared; gcc keeps h in a register and the counter in memory where
  rivr does the reverse (no interval splitting). Extended basic blocks
  for the reload forwarding (a latch inheriting its single
  predecessor's registers) measured no gain there or in the suites. Caller saved ones come before the first callee saved register, so leaf functions take them instead
  of saving one. Allocated where nothing outside the allocator writes
  them: x86-64 `r10`/`r11`, `xmm14`/`xmm15` (for floats and vectors;
  MMX `mm6`/`mm7`); AArch64 `x16`/`x17`, `v30`/`v31` (NEON vectors too);
  RISC-V `t0`/`t1`, `ft10`/`ft11`; i386 `esi`/`edi`, `FP5`/`FP6`,
  `xmm6`/`xmm7` (floats and vectors; MMX `mm6`/`mm7`); m68k `d6`/`d7`,
  `a5`/`a6`, `fp6`/`fp7`; PowerPC `r11` and on 32-bit `r12` (ppc64: `r12`
  holds the global entry's address and the high part of TOC-relative
  accesses), `f0`/`f31`, `v0`/`v1`;
  MIPS `t9` and, without PIC, `t8` (PIC long jumps keep `ra` in it), the
  float scratch pair; 32-bit ARM `lr` (a frame saves it then) and
  `d14`/`d15`, not `r12` (the emitter's temporary for unencodable
  immediates and `umull`); SH-4 `r1` and `dr8`/`dr10`, not `r3` (the
  temporary of the prologue's stack adjustment, which shrink-wrapping may
  place after definitions); Alpha `t8`/`t9`, not `$f29`/`$f30` (finalize
  removes frame loads into them before `P_KEEP` as spill reloads); SPARC
  `g4`, `d28`/`d30`, not `g1` (the emitter's temporary); PA-RISC
  `r19`/`r31` (hppa64 `r31`, not `dp`, the gp of calls through the
  linker's stubs), `fr30`/`fr31`; i860 `r28`/`r29`, `f28`/`f30`; AVR X and
  `r2:r3`. IA-64 allocates none: its division sequences use `f6`/`f7`,
  the loop versioning checks `r30`/`r31`. PowerPC's `r0` is no scratch
  register: it reads as zero as a base and is the emitter's temporary for
  large offsets and the link register's save.
- Machine loop-invariant code motion (`codegen/licm.cc`, from `-O1` on,
  between selection and register allocation; LLVM's MachineLICM, Click,
  "Global Code Motion / Global Value Numbering", PLDI 1995). Selection
  materializes constants and addresses at each use; per natural loop
  (Muchnick 1997, 7.4), innermost first, what `Target::invariant`
  accepts (by default the rematerializable instructions; the backends add
  their constant chains `lui`/`addiw`/`slli`, `movz`/`movk`,
  `lis`/`ori`/`sldi`/`oris`, `sethi`/`or`/`sllx`, `lda`/`ldah`, moves of
  float bits into FPRs, slot addresses and float constant pool loads,
  which they mark) moves to the end of the preheader when its operands
  are invariant (defined outside the loop, by moved instructions, or
  physical registers nobody in the loop writes: zero, stack, gp, TOC),
  and further out with the outer loops. A vreg moves with all its
  definitions when they lie in one block that each iteration runs, no
  other instruction reads it between them and no value of it enters the
  loop (it is not live into the header), so chains move whole; only while
  the loop's register pressure (most vregs live at once per class, from
  the same block liveness) stays within the allocatable registers,
  readers decided first so a chain read only by its moved float move
  takes none. The pressure counts only vregs the loop reads or writes
  (LLVM MachineLICM's `InitRegPressure` leaves out the live-through
  registers): a value live across the loop without a use in it is spilled
  around the loop at its definition and uses outside, the cheapest choice
  of the allocator's spill weights (uses by loop depth over the length).
  SHA-256's 8 entry values, live across the round loop for the final
  `h[i] += a`, filled the count, so on sparc64 the K table address
  (`rd %pc` and 4 instructions), the 0xffffffff mask and `w`'s frame
  address stayed in the round loop: 2856 to 2264 ns per block on the
  UltraSPARC IIIi (gcc 15.2 -O2: 1755); qemu instructions sparc64
  SHA-256 -4.2%, image -3.4%, utf8 -1.7%, sparc image -1.8%, kernel text
  over all targets -148 bytes (i386 +128, sparc64 -128, hppa -120). Beside calls a single instruction stays (a callee-saved
  register costs more than it saves); chains move there too, counted in
  emitted instructions (`Target::rematCost`: 32-bit ARM's address pseudo
  is `movw`/`movt`/`add pc`, PA-RISC's `ldil`/`ldo`, MIPS's `lui`,
  `daddiu` and two `dsll`/`daddiu` pairs on n64, `lui`/`addiu` on o32,
  `lui`/`addiu`/`addu` pic, SPARC's address forms 2 to 6: qemu
  instructions sparc64/sparc Richards -9.9%/-11.5%, SciMark -3.7%/-3.1%,
  LINPACK -0.5%/-1.5%, image +1.6%/+1.3% where a merged address spills
  in `main`; kernel text -1.9%/-1.7%), and such chains
  also move out of blocks not run each iteration (speculated as LLVM's
  MachineLICM does for rematerializable code): Richards' scheduler loop
  on `arm` keeps `tcb` and `taskid` in r5 and r6 instead of building
  their addresses 3 times in its body (69 to 60 static instructions). Equal moved
  chains merge (value numbering: same operations of the same operands'
  representatives), so a one-instruction chain equal to one already held
  adds no register to the pressure count (Dhrystone's inlined main loop
  builds the same global addresses up to twelve times: they filled the
  count, and other addresses stayed in the loop). MIPS n64 with its
  6-instruction addresses counted as one moved none of them out of
  conditional blocks nor merged them across blocks: Richards' `qpkt`
  loaded and stored `qpktcount` through two chains, its scheduler loop
  rebuilt `tcb` and `taskid` (36% of its executed instructions were
  address chains). Executed instructions (qemu) MIPS64 Richards -19.2%,
  SciMark -10.9%, Dhrystone -44.5%, LINPACK -1.5%, o32 Richards -10.1%,
  Dhrystone -29.2%; the held-duplicate count alone: PowerPC Dhrystone
  -24.7%, 32-bit ARM Dhrystone -6.8%, SciMark -5.1%, x86-64 Dhrystone
  -4.6%, RISC-V -2.5%. Kernel text MIPS64 -1024 bytes, o32 -1284, hppa
  +16, arm -20. A moved single-instruction constant stays
  rematerializable: spilled, it is built again at its uses, as before.
  The pass is about 360 lines; the natural loops (`naturalLoops`) and
  predecessors (`blockPreds`) are shared with the emitter's loop
  alignment in `codegen/frame.h`, the dominators' reverse postorder
  (`blockDominators`) gives the dominance order of the moved code.
  The preheader is the single outside predecessor ending in a jump to the
  header, which the optimizer gives every loop (Preheaders, below); before
  that 185 of the 4916 loops of the test programs on x86-64 had none and
  kept their invariant code (5 of 165 in the kernels: CoreMark's
  `core_state_transition` and `calc_func`, SciMark's `rv_rempio2`); with
  them the innermost loops of the test programs (sum of instructions)
  lose 0.04% to 0.3% (AArch64 114702 to 114391, RISC-V 64 98257 to 98159,
  x86-64 113912 to 113770, 32-bit ARM 285579 to 285477) and `.text`
  0.03% to 0.11% on all targets but AArch64 (+0.1%: loop alignment
  `nop`s, the other instructions -0.07%) and AVR (-0.3%).
  Instructions per iteration of the hottest loops (`-O2
  --no-feature vec`, old/new): `rgb_ycbcr` RISC-V 64 58/38, AArch64
  41/29, 64-bit PowerPC 49/34, MIPS64 59/47, SPARC64 54/35;
  `x[i] * K1 ^ K2` with 64-bit constants 21/7 (RISC-V 64), 15/7
  (AArch64), 17/7 (PowerPC), 21/9 (MIPS64), 20/8 (SPARC64), 8/7 (x86-64,
  `movabs`); `y[i] = x[i] * 1.5 + 0.25` 13/7, 10/6, 10/6, 15/9, 20/8,
  10/7; i386 (immediates) unchanged. All innermost loops of the kernels
  and probes (sum of instructions): RISC-V 64 4517 to 4420, AArch64 3842
  to 3756, 64-bit PowerPC 3746 to 3632, 32-bit PowerPC 4192 to 4073,
  MIPS64 8020 to 7931, SPARC64 4894 to 4779, ARM 5293 to 5217, x86-64
  4204 to 4177, i386 8407 to 8404; stack accesses in them unchanged on
  i386, +1 on x86-64 (`utf8_valid` saves one more register). `.text` of
  the 98 test programs: AArch64 -1.0%, x86-64 -0.5%, IA-64 -0.3%,
  PowerPC, SPARC64 -0.2%, RISC-V 64, MIPS64 -0.1%, the others within
  0.1% (hppa +0.07%).
- Machine common subexpression elimination of the same chains after
  LICM (`Licm::cse`, from `-O1` on; dominator-based value numbering,
  Briggs, Cooper and Simpson, "Value Numbering", SPE 1997): selection
  builds a constant or a global's address at each use, so a function
  that touches one global several times built its address each time
  (Richards' `qpkt` on `arm` `qpktcount` 4 times, `movw`/`movt`/`add pc`
  each; CoreMark's `crcu16` `movw 0x4002` 16 times in one block). A
  chain (a vreg whose definitions are all invariant instructions in one
  block, nothing reading it between them, not live into its block or the
  entry) whose operands hold one value in the whole function (such
  chains, vregs defined once, registers nobody writes) is keyed like the
  moved chains above; walking the dominator tree with a scoped table, an
  equal chain of a dominating block (or earlier in the same) replaces it.
  Chains of more than one emitted instruction (`Target::rematCost`) merge
  across blocks, never into a deeper loop than the kept one (LICM left
  them there under pressure), single rematerializable instructions only
  within a block (as LLVM's MachineCSE keeps cheap ones local), and any
  chain where the kept vreg is live into the block anyway (the loop body
  reusing the constant LICM hoisted for another copy of it). Spilled,
  a single-instruction chain is rematerialized at its uses as before.
  `.text` of the kernel suites (`-O2`, all eight): `arm` -3.1%, RISC-V 64
  -3.0%, SPARC -2.3%, SPARC64 -2.3%, Alpha -2.0%, PowerPC -2.0%, PA-RISC
  -1.9%, MIPS64 -1.9%, SH-4 -1.7%, 64-bit PowerPC -1.7%, AArch64 -1.3%,
  x86-64 -1.2%, IA-64 -0.9%, m68k -0.8%, MIPS -0.8%, i386 -0.3%. On the
  Cortex-A9 (`arm`, `-O2`): Dhrystone 6791 to 5202 ms (+31%), CoreMark
  workloads 5141 to 5227 iterations/s (+1.7%), Richards 272.8 to 268.2 ms
  (+1.7%), SHA-256 and the scalar image kernels unchanged.
- Shrink-wrapping on every target (Chow, PLDI 1988; LLVM's ShrinkWrap):
  the frame (stack pointer adjustment, saved callee-saved registers, the
  return address) goes into the nearest common dominator of the blocks
  that need it (slots, stack arguments, calls, the stack pointer, a saved
  register, instructions that write the return address register like
  32-bit PowerPC's `bcl 20,31`), raised to the first dominator whose region is
  closed and loop free (`savePoint`, `codegen/frame.h`), and is restored
  before the returns it dominates. Fast paths that return early run
  without it: LINPACK's `ddot` and `daxpy` save `rbx` only on their
  strided path, Richards' tasks align the stack only where they call.
  The call frame information follows the layout: a block outside the
  frame's region placed after one inside starts in the entry state again.
  One save point for the whole frame; IA-64 places its parts separately.
- Sibling calls (`-O1`, `codegen/isel.h`; GCC's sibcall, LLVM's tail
  calls): a direct call whose result the function returns right after it
  (also through a block of only a phi and the return, the returns that
  inlining merges) becomes the epilogue and a jump to the callee
  (`insertFrame`'s tail operation), where the callee takes its arguments
  in registers and a
  stack argument area no larger than the caller's own (o32's home of
  a0-a3), returns in the same registers, and no stack slot's address
  escapes (only loads and stores at it). On x86 (`tailStack`) stack
  arguments are stored over the function's own incoming ones, after all
  argument values are in registers: i386 takes sibling calls too (not
  with `--pic`, whose PLT calls want `ebx`, nor with x87 arguments or
  results), `return qpkt(p)` in Richards' tasks a `jmp`. Richards i386
  `--cpu i586` (qemu): 17.9 to 13.2 million calls and returns (g++ 16.1
  `-O2 -march=i586` 13.2), 847.5 to 831.6 million instructions (g++
  819.4); the other qemu-insns programs unchanged on i386 and x86-64.
  Mutual recursion 100000 deep runs in a 64 KiB stack
  (`tests/opt/sibcall_i386.rv`). A call that never returns
  (`throw`) stays a call, its caller in the backtrace; a sibling call
  leaves its caller out of backtraces, as in C. Backends describe the
  jump (`tailOk`, `tailCall`): x86-64 `jmp`, AArch64 `b`
  (`R_AARCH64_JUMP26`), RISC-V `auipc t1` and `jr t1`, PowerPC `b` (64-bit
  not to an exported function in objects and shared code, whose call
  stub saves r2), MIPS `j` (not with `--pic`, whose calls go through
  t9), i386 `jmp`; the other targets opt out for now (IA-64's register
  stack and SPARC's windows need their own forms). Richards' tasks run without a frame
  (`HandlerTask.run` set one up on the path that does not call, the save
  point raised above it). Richards' executed instructions (qemu): x86-64
  -2.6%, MIPS64 -3.1%, RISC-V and AArch64 -4.1%, PowerPC -4.3%, 64-bit
  PowerPC -4.8%; on the SGI O2 (R12000) 1081-1089 to 998-1001 ms (-8%,
  g++ 16 `-O2` 905 ms); `.text` of the kernel suites -0.1% (x86-64) to -0.9%
  (PowerPC), the other targets unchanged.
- Delay slots (`codegen/delay.cc`, MIPS, SPARC and i860): delayed-branch
  scheduling after register allocation and branch layout (Gross and
  Hennessy, MICRO 1982; McFarling and Hennessy, ISCA 1986; GCC's
  `reorg.cc`). A transfer's slot takes (1) an instruction from before it
  that neither it nor the instructions in between depend on (registers,
  condition codes, memory accesses in order), (2) a copy of its target's
  first instruction, the transfer going past it (conditional branches in
  their annulling form, or where their slot always runs, `FILL_ALWAYS`,
  when the copy cannot trap or store and its results are dead on the
  fall-through; a target that is a filled jump is followed: the copy of
  its slot, to where it goes, also replacing a slot filled from before,
  whose instruction goes back before the branch), or (3) the first instruction of a
  fall-through only the branch reaches, when it cannot trap or store and
  its results are dead at the target (liveness after allocation). Moves
  come first in layout order, copies after them in reverse order; branches
  predicted taken try their target before the fall-through, the others
  the other way round, and a target whose annulling form costs when not
  taken copies only into branches predicted taken (`FILL_TAKEN`). The
  prediction is Ball and Larus's loop heuristic ("Branch prediction for
  free", PLDI 1993) on the natural loops of the machine CFG: of the
  innermost loop around the branch, the edge back to its header is taken,
  one leaving it is not (an exit laid out before the loop included);
  other branches by the layout, backward taken. Their loop header
  heuristic (an edge entering a loop taken) changed nothing measurable on
  the O2 (`utf8_valid`'s entry to its ASCII loop) and is left out.
  Targets describe
  which transfers have slots and the ways to fill them, an instruction's
  registers, implicit resources, memory accesses and whether it may sit in
  a slot or run speculatively, what a transfer reads or writes before its
  slot runs, and their hazards (instructions needed between two, `null`
  for unknown code across calls and returns): every pair whose distance
  a fill changes keeps them. One instruction word is checked by encoding.
  The fill state is `MInst::ds` (`DS_SLOT`, `DS_ANNUL`, `DS_SKIP`); the
  encoders drop their `nop` and keep the slot right in their long forms
  (the inverted branch lands on an instruction from before or the
  fall-through, past a target's copy). Debug markers are no instructions
  to it, so `-g` keeps the code. Not at `-O0`; `-O1` copies no code.
  The UTF-8, Adler-32 and image kernels as objects keep 15 `nop`s on o32
  and 7 on V9 where clang 23 `-O2` leaves 52 and 47 in the same C loops
  (`tests/bench/*k.c`, MIPS hazard `nop`s included).
- 32-bit targets: `i64`/`u64` become word pairs in a target-independent
  legalization pass (carry chains, branchless 64-bit shifts and rotates, pair compares,
  loads and stores in target byte order). An addition's carry compares
  the low sum with the second operand's low half (`lo < y.lo`, unless
  that is a constant), so the first, often a loop-carried sum, dies at
  the add and needs no copy. Targets with a carry flag (`FT_CARRY`:
  32-bit ARM, i386, 32-bit PowerPC, 32-bit SPARC, m68k, PA-RISC 1.1,
  SH-4) get the chain back as `AddC`/`SubC` ops (`formCarries` after
  expansion, as LLVM's DAG combiner forms `ADDCARRY`): `adds`/`adc`,
  `add`/`adc`, `addc`/`adde`, `addcc`/`addx`, `add.l`/`addx.l`,
  `add`/`add,c`, `clrt; addc`/`addc` (`subs`/`sbc`, `sub`/`sbb`,
  `subfc`/`subfe`, `subcc`/`subx`, `sub.l`/`subx.l`, `sub`/`sub,b`,
  `clrt; subc`/`subc` for subtractions) instead of a compare, a set and
  an add. A difference with a constant, `x - k` that simplification turned
  into `x + -k`, is a subtraction again there (the add's carry is no
  borrow): `tests/int64.rv` 6 instructions smaller on ARM, PowerPC and
  SPARC, 4 on PA-RISC, 20 bytes on m68k; Richards 3 and 2 instructions,
  12 bytes on m68k, 63 on i386. A carry compare with other users than the high word
  stays a compare: forming the carry beside it (a 64-bit compare of the
  sum) cost i386 62 bytes and gained SPARC 8. Debug markers of the sum
  do not count as its users; they move down with it, so `-g` does not
  change the code. Division and 64-bit int/float
  conversions call runtime helpers that are written in rivr
  (`comp/prelude.cc`, with libgcc names), but by a constant power of two
  or its negation: masks and shifts of the halves, signed ones with the
  bias of a negative dividend as on words (legalization runs before the
  optimizer and `expand.cc`'s `divConst`, which see only words;
  `tests/opt/divpow2.rv`).
- 16-bit targets (AVR): the word (`IT_W`, `isize`, pointers) has 16 bits
  (`Target::wordBits()`), `i32`/`u32` are the IR type `IT_I32` beside
  `IT_I64`. Legalization expands recursively by halves, as LLVM's type
  legalizer does (`ExpandIntegerResult`): 64-bit values into two `IT_I32`
  halves, then every `IT_I32` into two words, with the same operation
  sequences parameterized by the half's width; a product's high half
  (`MulHU` of halves) is the schoolbook product of the four half products
  with their carries (Knuth, TAOCP 4.3.1, algorithm M). Arguments and
  results are word sequences, low word first (`Arg` aux k + 1 is word k,
  `CallRes` k as well); calls keep the original types in `argTy`. Constant
  folding works at any width below 64 bits (words sign extended from the
  word size, `IT_I32` from 32 bits), and 32-bit division, multiplication
  without `FT_MUL` and 16-bit word division come from the same soft
  prelude templates (`__udivsi3`, `__mulhi3`, `__divhi3`, ...).
  Switches on wide values switch on their high half, then on the low half,
  recursively. Targets without floating point (`Target::fpu` off) report
  float operations in the functions a program reaches as errors and leave
  the others (the runtime's float printing) uncompiled.
- Functions that `main` cannot reach are not emitted, and a program's
  data that neither its code nor the data it keeps refers to is left out
  (the unused constants and string literals of the library: hello is 8.6 KB
  instead of 13.6 KB); objects and shared libraries keep the data they
  export (`pub`, other code may refer to it) and what that and their code
  refer to, so a named constant used by value takes no bytes (the kernel
  suites' objects at `-O2` and `-O3`, x86-64 and `ppc`: adler32 8 to 16
  bytes less data, coremark 44, richards 88 to 96, nn16 288, scimark 300
  to 304; `.text` unchanged). Debug information describes a constant left
  out by its value (`DW_AT_const_value`), so gdb still prints it.
- Harvard targets (`Target::dataVA`, AVR): the data runs in its own
  address space, its image is loaded after the text in the code memory
  (`harvardLayout`, the segment's `p_paddr`), and startup code reaches the
  layout's addresses through `RS_LAYOUT` relocations; address words in
  data have the word's size and the target's form (`Target::addrWord`).
  Freestanding targets name a runtime function for system calls
  (`Target::syscallFn`): `syscall(...)` calls it with its words, missing
  arguments 0, so `std.rv` runs on a runtime written in rivr.
- Address selection folds the constant of a sum into a displacement
  only when the sum feeds nothing but addresses. A sum that is computed
  anyway, like an induction variable's next value `i + 1`, is the index
  itself, so `i` does not stay live beside it (no copy per iteration).
- x86-64 selection: a compare with zero is `test r, r`; a store of a
  constant that fits takes it as an immediate (`movb $7, (mem)`); loads
  and stores of a global plus a constant are RIP relative
  (`mov g(%rip), %r`, generic machine flag `MF_DATA`) instead of an `lea`
  and an access through it. RISC-V and AArch64 store their zero register.
  A value whose users read only its low 32 bits (demanded bits), or that
  fits in them (known bits), is computed in 32-bit forms where each of its
  instructions has one, without REX.W (and without REX for the first eight
  registers); copies of such values and phis of them as 32-bit `mov`s.
  It saves little so far (CoreMark at `-Os` 5943 to 5898 bytes): most
  values left are pointers and 64-bit counters, and loop counters get no
  width bound yet.
- Address induction variables (`-O1`, after the expansion; strength
  reduction after Allen, Cocke and Kennedy, "Reduction of Operator
  Strength", 1981, with the formulae and costs of LLVM's
  LoopStrengthReduce reduced to the choices below): for each basic
  induction variable i of a loop (a header phi every latch steps by the
  same constant c, or by the same loop invariant register r, also one
  the loop computes from invariants, copied before it: SciMark FFT's
  `b += 2 * dual`), the
  addresses `b + (m * i + k + s)` of loop invariant bases b (m a factor
  or shift, i or its step, sums, differences and products by constants of
  them, s a sum of loop invariant registers by constant factors, as
  CoreMark's `A[i * N + k]`) are grouped by (b, m, s) and displacements
  that fit apart (IA-64, without displacements: one group per offset, each a
  pointer with its own update form). The target's address modes
  (`AddrModes`, shared by the backends' selection: index shifts by access
  size, displacements with an index, the displacements that cost nothing,
  update forms) price each group per iteration in the index form (the sum
  `b + index` where no mode adds it or a displacement cannot go with an
  index, a shift or product the mode does not scale by; the sum with s) and
  as a pointer `b + s + m * i0 + d0` stepped by `m * c` or by `m * r`
  (computed before the loop; its step, unless an update form takes it,
  one stepping by a register where the target has those, and displacements that do not fit; the update form at the
  accesses' own block where they all lie in one on each iteration's path,
  the pointer stepped there, as IA-64's `ld1 r=[p],1` of a loop whose
  counter steps in the header). Bases are loop invariants or address
  constants (a global array `K[i]`, materialized again in the preheader:
  PowerPC `lwzu`). Every choice of pointer
  groups (up to twelve), and of the scaled index `m * i` as an induction
  variable of its own where only shifts use i (PowerPC's unscaled `lfdx`),
  counts the instructions, i's step where it stays (it leaves when its
  only other use is the exit test the counted loop pass or the test
  replacement below takes over: for the replacement a chosen pointer or
  scaled index stepped by a power of two before the test; UTF-8's
  continuation loop steps its pointer behind `k < len`, which kept k and
  cost the i386 a register: valid-m on the Atom 70.7 to 63.2 MB/s until
  the choice knew it), then fewer multiplications in the loop
  (LLVM's NumIVMuls; where a pointer is no spill candidate, more than 8
  registers); a choice may not add live registers beyond those it frees
  (the bases, i: a base whose groups all become pointers; an invariant
  term s whose uses in the loop all go; one scaled register step per
  factor), one more with 24 registers or more, or what the loop's
  register pressure leaves (the integer registers less the invariants it
  reads and the most of its integer values live at once in one block,
  MaxLive as GCC's ivopts weighs it: IA-64's blur takes nine pointers,
  x86-64 FFT's butterflies two pointers stepped by `16 * dual`, Cell's
  23 and 27 instructions for 28 and 33). CoreMark's matrix loops with the
  guards below: Atom (`--cpu atom`) 2547 to 2724 iterations/s, gcc
  `-O2` (pentium-m) 3471; x86-64 (Zen 5) image +4-12%, Adler-32 +2-4%,
  SciMark sparse +2.5%, CoreMark +0.7%, FFT -2% (fewer instructions,
  9% fewer cycles in the butterflies, more in the loop around them). A group left in the
  index form with several addresses shares one `b + m * i`, the accesses
  at displacements. AArch64 `rgba_gray` 17 to 11 instructions per pixel
  (clang's), RISC-V `rgb_ycbcr` 38 to 32, e6500 `daxpy` unrolled 26 to 19
  (gcc's); all innermost loops of the kernel suites (`-O2`, scalar, with
  the update forms and the test replacement below), x86-64 4609 to 4554,
  AArch64 4183 to 4088, RISC-V 4980 to 4821, e6500 3863 to 3730, MIPS64
  5307 to 5137, SPARC64 5270 to 5175, 32-bit ARM 5322 to 5142, SH-4 7152
  to 7011, m68k 7494 to 7355, i386 8070 to 8005; the test programs'
  `.text` -0.7% (RISC-V, AArch64) to -0.02% (i386), 32-bit PowerPC +0.24%
  (pointer biases and test bounds before the loops). The invariant sums
  and register steps: CoreMark's executed instructions (qemu,
  `tests/bench/qemu-insns.sh`) 32-bit ARM -8.3%, RISC-V -8.6%, AArch64
  -3.8%, x86-64 -1.9%; Adler-32 ARM and RISC-V -5.6%; UTF-8 ARM +0.4%
  (a decoder loop of 1 to 3 iterations pays the pointer's start).
  Exit values (LLVM IndVarSimplify's `rewriteLoopExitValues`, from a
  pointer instead of a trip count): where i or its step x is used after
  the loop (search loops returning the index, `utf8_ascii`,
  `utf8_valid`), uses on exit edges (phis whose edge leaves the loop) or
  outside it become `(q - b) >> s` of a chosen pointer `q = b + (i << s)`
  (its step `q + (c << s)` where that dominates the use, x as that plus
  c), computed after the loop, so i dies and the test replacement
  applies; exact for `s = 0`, for `s > 0` under the same one-object
  assumption as there. The choice counts the kept base as a register.
  Without update forms a pointer whose accesses' block does not reach the
  exit test (a rotated loop testing in its header) is stepped right after
  i's step instead, so the test can move to it, and addresses after that
  step take the stepped pointer (displacement less `c << s`; the old one
  dies there). MIPS64 `utf8_ascii` 8 to 6 instructions per byte (gcc's),
  PowerPC 5 to 4 (`lbzu`, CTR); executed instructions (qemu) MIPS64 utf8
  -7.1%, Adler-32 -1.7%, LINPACK -1.5%; RISC-V utf8 -4.1%, LINPACK -1.5%;
  PowerPC utf8 -4.4%, SHA-256 +0.8% (byte loops of four iterations pay
  the exit value); AArch64 Adler-32 -3.5%; x86-64 (indexed modes, the
  index form stays) unchanged but CoreMark -0.3%, image +0.1%. Kernel
  text MIPS64 -28 bytes, x86-64 -228, i386 -993, PowerPC +172, AArch64
  +128, SPARC64 +148 (exit values and pointer starts around the loops).
  On the R12000 (O2, 400 MHz) `utf8_ascii` runs at 139 MB/s (gcc 16.2
  -O2: 142, before 119) where its branch target lies at word 0, 1 or 2 of
  an aligned 16-byte group, 97 at word 3, its place in the benchmark: a
  body across the 64-byte fetch block in three fetches (fetch placement,
  `--cpu r10000`, below).
- Linear function test replacement (Cocke and Kennedy, "An algorithm for
  reduction of operator strength", CACM 1977; LLVM's IndVarSimplify
  `linearFunctionTestReplace`): a counter only stepped by +-1 and tested
  against an invariant n (`x < n`, `n < x` down), entered only where `i0 <
  n` holds (a branch on it, or on `n <= i0`, unsigned `0 < n` also as
  `n != 0`, whose edge dominates the loop's entry; or constants), leaves
  at `x == n` (CoreMark's matrix loops behind the unswitched `N == 0`
  test: two pointers and an end compare, as gcc); another
  induction variable q stepped by +-2^k in a block before the test then
  leaves at `q0 +- ((n - i0) << k)`, and the test becomes `y != end` for
  q's step y, the counter dead: RISC-V `p_copy32` `bne a1, t3` without the
  counter, MIPS64 8 to 5 instructions (gcc's). Exact for k = 0; for k > 0
  an access at q on every iteration keeps its values in one object (fewer
  than 2^(w-k) steps, as LLVM's inbounds). A 32-bit compare (C's `int`)
  only of i0 and n extended from 32 bits as it compares (the counter runs
  between them, so the word compare is the same; SPARC64 `sparse_matmult`
  11 to 10).
- Induction steps after the old value's last use (`placeSteps`), so the
  value and its successor are not live at once (a copy on the back edge):
  the step `x = p + c` moves past the last use of p in its block (uses
  through address arithmetic count where their access is), the uses of x
  it passes take `p + c`; or the uses of p after x take `x - c`. Each
  rewritten access must fold the constant (a displacement, or an index
  with one); targets with pre-update forms only rewrite, so an access at x
  takes the step. x86-64 SciMark SOR 14 to 11 instructions (gcc's): the
  `leaq -1(%r14),%r13` per neighbor and the IV copy gone. A step with no
  use of p after it moves up to just after p's last use instead, as far
  as it can be from the next iteration's address (gcc's `lbz; addi`): an
  address computed just before its load waits on in-order cores. On the
  e6500 (timed, its counters do not count for users) the Adler-32 byte
  loop `lbzx; add; add; addi; bdnz` took 5.4 cycles per byte, with `addi`
  after `lbzx` 3.3; the kernel 286 to 552 MB/s (0.93x gcc, clang's 549),
  sums 224 to 275.
- Counted loops on targets with a loop count register (`FT_CLOOP`:
  IA-64 `ar.lc`, PowerPC `ctr`): an innermost loop with one latch and a test
  on each iteration's path (a block that dominates the latch, anywhere in
  the loop: the header of `for (i = 0; i < n && p[i] ...)` after rotation;
  other exits leave the register behind) that continues while `i + 1 < n` (signed or unsigned, of words or of
  their low 32 bits: C's `int` counters) for such an `i` from `i0` and a
  loop invariant `n`, takes the back edge `v < n ? n - v : 0` times for
  `v = i0 + 1` as the test computes it (wrapping; 32-bit operands extended
  for the difference); the entry sets the register to that (`CountSet`)
  and the test becomes `CountBr`. Entered only through a branch on
  `i0 < n` (the rotated loop's guard, or a dominating branch whose value
  ranges decide it, as jump threading's: PowerPC's `utf8_ascii` sets `ctr`
  to `n` instead of a branch-free max), `v <= n` and the count is `n - v`
  without the select. A register tested as a signed word (`CL_SIGNED`,
  i860's `bla`: counts below 2^(w-1)) takes larger counts in two parts
  where they are not known to be smaller (`v >= 0` for a signed test, `n`
  below 2^(w-1) for an unsigned one): a count with its sign bit set gives
  the register none (negative) and goes to a header phi `r`; the loop's
  exit goes on while `r != 0`, with one back edge and
  `min(r - 1, 2^(w-1) - 1)` in the register, the rest in `r` (two rounds
  at most; checked by a model of the code for counts up to 2^32 - 1). A
  register that calls change (`CL_NOCALL`, i860's one LCC, PowerPC's
  `ctr`) counts only loops without calls, system calls and operations the
  generic expansion turns into helper calls (`expandCalls`: division
  without `FT_DIV`, square root without `FT_FSQRT`, ...); one that
  indirect jumps use (`CL_NOJUMP`, `ctr` of `bctr`) none with a `Switch`.
  A register decremented before its test (`CL_DEC`, PowerPC's `bdnz`)
  takes the count plus one, `n - i0` behind the guard; modulo 2^w it is
  exact for every count (0 stands for 2^w), so PowerPC needs no
  `CL_SIGNED` split: `mtctr n` before the loop, `bdnz` as its test, as
  GCC. Constant folding takes the width of 32-bit compares (`imm` 32)
  into account.
- Prefetching on targets with `FT_PREFETCH` (`-O3`; IA-64 `lfetch`, RISC-V
  Zicbop `prefetch.r`/`.w`, MIPS n64 `pref` with `--cpu +pref`; Mowry,
  Lam and Gupta, ASPLOS 1992), last in the optimizer: in an innermost loop,
  the accesses at one base expression stepped by a constant stride per
  iteration (a pointer phi, or `invariant + iv * scale`) form a stream,
  which gets one `Prefetch` per iteration of the line `prefetchAhead`
  bytes (at least one stride) beyond its leading access, for a store
  stream exclusive. Streams of strides below a quarter line are left out.
  IA-64 prefetches 352 bytes ahead, the distance IA-32 EL uses for
  sequential streams; Mowry's distance from the memory latency and the
  iteration time needs the latency measured on the machine first.
  The address induction variables count a prefetch as an access at its
  address (`addressOnly`, `accessesAt`) without an index or update form,
  so its stream still becomes a pointer (RISC-V's prefetching loops
  stepped an index and computed each address by a shift and an add;
  IA-64's `lfetch` takes no displacement, which the cost model now sees).
  The other targets' prefetches are `--cpu +prefetch` (opt-in until
  measured on the machines; CPU models imply it where documented to
  pay); each instruction never faults on any address, the pass's
  contract (streams run past the arrays' ends):
  - x86 (`--cpu +prefetch`, implied by `bulldozer`): `prefetcht0` (SSE, 0F
    18 /1; x86-64's baseline, on i386 with `sse` or `sse2`), with 3DNow!
    (`3dnow`) its `prefetch` and for stores `prefetchw` (0F 0D /0, /1);
    never `prefetchw` without 3DNow! (Intel's CPUs before Broadwell lack
    PRFCHW). None faults: PREFETCHh lists only #UD for a LOCK prefix
    (Intel SDM vol. 2B, 325383-093US), and AMD's APM vol. 3 (24594 rev.
    3.26) treats both as a NOP on a memory fault. Off by default: on the
    Ryzen 9 9950X3D (Zen 5) host the hardware prefetchers cover these
    streams and the instructions cost (`-O3` against `-O3 --no-feature
    prefetch`, best of three interleaved runs, pinned; rivr's SSE2
    baseline, gcc's default there is `-march=nocona`): LINPACK
    100/100-u/500/500-u scalar -14.9/-4.3/-10.6/+0.2%, SSE2
    -8.8/-7.8/-1.8/-2.8%, AVX2 -7.2/-9.3/-2.3/-5.0%; SciMark sparse -13 to
    -16%, LU -6 to -8%, composite -6 to -8%; UTF-8 ascii and valid-a -12%
    (vector builds); CoreMark -2%; the image thresholds +6 to +13%, nn16 0
    to +3%. 1024 bytes ahead instead of 256 lost alike (LINPACK -3 to
    -12%, sparse -13 to -16%). AMD's Family 15h guide recommends the
    prefetch instructions for sequentially read data (47414 rev. 3.08,
    6.5), so the `bulldozer` model implies it. On the Atom Z550
    (one run at a pinned 1.33 GHz, no PROCHOT; `-O3 --cpu atom+prefetch`
    against `--cpu atom`, both with SSE2 vectors; gcc's default is
    `-march=pentium-m`) it is mixed: LINPACK 100/100-u/500/500-u
    +3.0/+1.7/+10.3/+9.3%, SciMark sparse +4.2%, composite +1.3%; UTF-8
    ascii and valid-a +10%, but count -28% and lead -9%; the image
    planar-y +6%, adds -16%, thresh -8%; CoreMark, Richards, adler32 and
    nn unchanged. The vector loops of count, lead and thresh step 64
    bytes (four copies), one prefetch per line already. Hardware counters
    (perf, a harness of utf8_count and adds) show why: prefetcht0 silences
    the Atom's hardware prefetchers (their L2 requests -99%), and 256
    bytes ahead the in-order core keeps fewer bus requests outstanding
    (count 4.05 to 2.44 per cycle, 41% more cycles). 512 bytes ahead
    (`CpuModel::ahead`, Mowry et al.'s distance; the models give no
    memory latency, so in bytes) recovers them (3.50): one run against
    `--cpu atom` at 256/512/1024 bytes, kernels geomean -0.3/+1.9/+1.6%;
    at 512 UTF-8 count +27%, ascii +14%, valid-a +37%, LINPACK
    +1.5/0/+9.7/+9.2%, sparse +4.2%, image planar-y +6%, but adds -22%,
    thresh -16% and lead -8% at every distance. Not from the store
    streams: alone (rivr's objects in a C driver of the suites' buffers)
    the prefetched store lines arrive exclusive on the single-core Atom,
    bus RFOs and invalidations fall rather than rise; adds loses 12.7%
    cycles as its three prefetched streams cut the outstanding bus
    requests (6.50 to 3.58 per cycle; load streams only: 2.1%), lead
    loses 7-8% with load streams only as well, and thresh shows no loss
    in isolation (an interaction in the image suite or run variance).
    So the `atom` model implies prefetching 512 bytes ahead, for x86-64
    too (the same core; unmeasured, the Z550 runs i386 only).
  - AArch64 (`--cpu +prefetch`): `prfm pldl1keep`, `pstl1keep` for a
    store stream, in the load forms (scaled 12-bit, unscaled 9-bit,
    register offset); a prefetch cannot cause a synchronous exception
    (Arm ARM DDI 0487 M.d, B2.7.5, C3.2.16). No model implies it yet:
    GCC enables its loop prefetching only for the qdf24xx and ThunderX
    T88 tunings.
  - PowerPC (`--cpu +prefetch`, all PowerPC): `dcbt`, `dcbtst` for a
    store stream (TH/CT 0: the L1 cache), X-form only: base + index, or
    base + the displacement in a register set before the loop. Never an
    interrupt: Power ISA 2.07B Book II 4.3.2 (no data storage error
    handler), Book III-E 7.6.4 (no Data Storage interrupt for any
    address), the 603e and 7400 manuals (a missing translation makes it
    a no-op), the e500mc and e6500 reference manuals (NOP where a DSI or
    DTLB miss would occur, no alignment interrupt). Lines of 32 bytes on
    `ppc` (603, 7400), 128 on `ppc64*` (POWER4 to POWER8, the 970FX
    manual 2.2.8.4), 64 with the `e5500` and `e6500` models
    (`CpuModel::line`; E6500RM 1.1 and table 1-2).
  - SPARC V9 (`--cpu +prefetch` on sparc64 and on V8+ sparc, implied by
    `ultrasparc3`): `prefetch` fcn 0 (several reads) or 2 (several
    writes). It "shall not trap if it is applied to an illegal or
    nonexistent memory address" (SPARC V9 manual A.42); the UltraSPARC
    I and II execute it as a NOP (UltraSPARC User's Manual 802-7220-02,
    14.4.5), so the `ultrasparc` model leaves it out; the UltraSPARC
    III takes no MMU miss trap for fcn 0-4 (JPS1 Commonality 1.0.4,
    A.49). 64-byte blocks (A.42: at least 64 bytes prefetched).
  - Alpha (`--cpu +prefetch`, implied by `ev5`): `ldl $31` (normal
    prefetch) and for a store stream `lds $f31` (with modify intent),
    the Alpha Architecture Handbook v4's table A-1 from the 21164 on; "an
    exception is never signaled for a load that specifies R31 as a
    destination" (3.1.2, F31 3.1.3), whatever the address and its
    alignment (the 21264 dismisses them in PALcode, 21264 HRM 2.6).
    Linux's `do_page_fault` skips a faulting load to `$31`/`$f31`
    either way. 32-byte lines (the 21164's Dcache blocks, 21164 HRM
    2.1.6.1).
  - PA-RISC 2.0 (`--cpu +prefetch`, on 32-bit `hppa` a PA 2.0 extension
    as `fma`): `ldw` into r0 for a read stream, `ldd` into r0 for a
    written one, in all load address forms. All interruptions of a
    prefetch are suppressed and its address is never unaligned (PA-RISC
    2.0 Architecture, 6-11, table 6-10); PA 1.1 defines none (a load
    into r0 is an ordinary load there, PA-RISC 1.1 Architecture, 2-7).
    64-byte lines until measured (no PA-8x00 manual at hand).
- Floating-point reassociation (`-O3` on, `-f[no-]associative-math`, as
  GCC's `-fassociative-math`): float sum reductions vectorize into partial
  sums combined after the loop, results may differ in the last bits from
  the sequential order. The benchmarks add a gcc row with
  `-fassociative-math -fno-signed-zeros -fno-trapping-math` ("C -O3 native
  assoc") for an equal comparison: on this host it matches gcc's plain
  `-O3` (gcc does not vectorize nn16's sums of converted f16 values), while
  rivr -O3 with AVX2 takes nn16's matvec from 3284 to 65669 MFLOPS (gcc
  4887) and matmul from 4424 to 36416 (gcc 5980).
- Approximate floating-point math (`-ffast-math`, off by default at every
  level including `-O3`; the name of GCC's flag for compatibility): it
  implies `-fassociative-math` (unless `-fno-associative-math` is given)
  and allows division and square root that are not correctly rounded (a
  last-bit difference) and need not handle infinities, NaNs, denormals and
  the sign of zero as IEEE does. A unit declares such lanes by `VC_FAPPROX`
  (f32 lanes: `FDiv` and `FSqrt` by refined estimates); the vectorizer
  takes them only with the module's `fast` flag, where the unit has no
  exact division (`VC_FDIV`) or, for square roots, at all. So far 3DNow!
  (see the x86 units); scalar division and square root stay correctly
  rounded, and without `-ffast-math` the code is the same as before (i386
  `--cpu k6+3dnow`, `+3dnowext` and x86-64 `+3dnow`, `+3dnowext` on the
  test programs and benchmarks at `-O2` and `-O3`). Vector `FDiv`, `FSqrt`
  and `FMA` are never turned into helper calls (`expand`): the unit's.
  `tests/opt/vapprox.rv` compares the lanes with the correctly rounded
  scalar results (within 2 ulps for the reciprocal and reciprocal square
  root, 4 for the quotient and square root; under qemu, whose estimates
  are the correctly rounded values, the largest difference is 1 ulp) and
  checks `sqrt(0) = 0`; it runs in the vector variants.
- Floating-point contraction (`-O2` on; GCC's default `-ffp-contract=fast`
  for GNU C, its `convert_mult_to_fma` in the `widening_mul` pass, which
  GCC runs from `-O2` on; `-ffp-contract=off` disables it, `on` is not
  supported), last in the optimizer: an add or subtract of a float type
  with the target's fused multiply-add (feature `fma`, `VC_FMA` for vector
  lanes) whose operand is a product used only there and in its block (also
  through a negation) becomes one `FMA`; `a * b - c`, `c - a * b` and
  `-(a * b) - c` get negated operands (an `FNeg`, or a negated constant).
  A product with other uses stays rounded, so all its uses see one value;
  where both operands qualify, the first one fuses, as in GCC. A scalar
  accumulator's add (`s = s + x * y` whose sum is the loop phi's value
  from the latch) stays unfused where the CPU model's multiply-add
  latency (its `OC_FMUL` class) exceeds its add's, as GCC's
  `avoid-fma-max-bits` for Zen: the loop then waits on the add, the
  product runs ahead. Without a model, and on models of equal latencies
  (Cell, Bulldozer), it fuses. Selection
  folds an `FNeg` that only an `FMA` of its block uses into the target's
  form (`ISel::fmaNegs`): AArch64 `fmsub`, `fnmadd`, `fnmsub`, NEON
  `fmla`/`fmls`, SVE `fmla`, `fmls`, `fnmla`, `fnmls`; RISC-V `fmsub`,
  `fnmsub`, `fnmadd`, V `vfmacc`, `vfnmsac`, `vfmsac`, `vfnmacc`; x86-64
  FMA3 `vfmadd231`, `vfmsub231`, `vfnmadd231`, `vfnmsub231` (scalar,
  VEX.256, EVEX.512); PowerPC `fmsub` and VSX `xvmadda`/`xvmsuba` (its
  `fnmadd` and `fnmsub` negate the rounded sum, which gives other signed
  zeros: `fneg` and `fmadd` there). 32-bit ARM, IA-64 and AltiVec fuse
  scalars without the negated forms and no vector lanes yet. MIPS n64
  (MIPS IV) contracts too, through the feature `madd`: MIPS IV's
  `madd.fmt` rounds the product on the R5000 and R10000 (the rounded
  model of the MIPS IV manual; the R8000 and Loongson's GS464 fuse), which
  contraction permits but `fma()` does not, so such an `FMA` carries aux 1
  (`fma.madd` in `--dump-ir`), and `fma()` calls `__rv_fma` there; see the
  MIPS backend. i386 with `-mieee` contracts the same way while its floats are on the
  x87 (feature `madd`, not with `sse` or `sse2`): the product stays in
  its register at 53 bits in the x87's exponent range, neither scaled nor
  stored, and only the sum is rounded; that equals separate rounding
  inside double's normal range, a product or sum outside it can differ.
  With the vector
  lanes fused too, LINPACK and SciMark give the same bits on every target
  with FMA (vector loops and their scalar remainders alike).
  Executed instructions (qemu, `tests/linpack.rv` and `tests/scimark.rv`
  with contraction against `-ffp-contract=off`, which gives the former
  code): LINPACK AArch64 -10.0% (`daxpy` unrolled -14.0%, rolled -12.6%),
  RISC-V -8.7% (-10.7%, -10.9%), with V -6.9% (-10.5%, -5.0%), x86-64
  with AVX2 -1.5% (rolled -8.5%; unrolled unchanged, its `mulsd` and
  `addsd` read memory, `vfmadd231sd` takes no memory operand yet), ppc64be
  -7.9% (-12.2%, -10.5%); SciMark -2.5%, -2.9%, -1.8%, -2.1%, -1.9%, its
  FFT -8.3%, -5.2%, -5.2%, -7.7%, -5.0%.
- Sinking out of loops (`-O1`, before block placement): a pure value
  of a loop (no load, division or vector) that only code after the loop
  uses moves to the latest block dominating its uses where that lies in
  fewer loops (Click, "Global code motion / global value numbering", PLDI
  1995: scheduled late, at the least loop depth); a phi uses its operand
  in the predecessor, the exit edge's own block (critical edges into phis
  are split before). Adler-32's `zext32` of `a` and `b` for the exit join
  ran in the loop as `mov %edi,%ecx` and `mov %r8d,%ebx` every byte; sunk,
  they run once and the allocator coalesces the rest (no callee-saved
  registers left). Debug markers the new place does not dominate become
  unavailable, so `-g` keeps the code.
- Preheaders (`-O1`, before block placement; LLVM's LoopSimplify): a
  natural loop's header entered from several blocks outside, or from one
  that branches elsewhere too, gets a block of its own that the outside
  edges enter (`splitEdges` in `comp/ir.cc`, shared with the vectorizer's
  preheaders and exits; phis only for values that differ), so every
  loop has one place before it for the machine loop-invariant code
  motion. Empty, it costs nothing: its phi copies are then those of the
  edges before, and the emitter forwards its jump. Without the code
  motion `.text` of the test programs even shrinks slightly (x86-64
  -0.05%, RISC-V 64 -0.09%: one copy for several edges).
- Block placement (`-O1`, last before selection): static branch
  probabilities by Wu and Larus ("Static branch frequency and program
  profile analysis", MICRO 1994, Algorithm 1): a branch with a back edge
  takes it 88% (the loop branch heuristic); a two-way branch otherwise
  combines all of Ball and Larus' heuristics ("Branch prediction for
  free", PLDI 1993) that apply, each predicting with the hit rate Wu and
  Larus list, by Dempster-Shafer (`p q / (p q + (1 - p)(1 - q))`):
  pointer 60% (pointers equal to null or to each other fail; the front
  end marks pointer compares, `Inst::ptr`), call 78% (a successor that
  calls, or passes control to a block it dominates that calls, is
  avoided), opcode 84% (integers less than or equal to zero, or equal to a
  constant, fail, as Wu and Larus state it; floats equal fail), loop exit
  80% (a branch in a loop whose successors are no loop headers stays),
  return 72% (a successor that returns, or jumps to a return, is
  avoided), store 55%, loop header 75% (a successor that is a loop's
  header or preheader is taken), guard 62% (a successor that uses a
  compared value is taken). Call, store, loop header and guard apply to
  successors that do not postdominate the branch (postdominators by
  Cooper, Harvey and Kennedy's algorithm on the reversed graph);
  successors are seen as the machine code branches, past blocks of only a
  jump. A successor that throws stays 1/2^20. The IR listing shows each
  branch's permille (`condbr %3, b3, b1 p160`; `tests/opt/branchprob.rv`).
  Before, LLVM's subset in its order (the first that applied; no `x ==
  c`, pointer, store, guard or loop header heuristics) estimated
  Richards' `st == S_WAITPKT` even. qemu-insns at `-O2` against it: i386
  Richards -0.85%, utf8 -0.52%, sha256 -0.44%, CoreMark +0.47%, the others
  within 0.15%; x86-64 Richards -1.03%, vector -0.40%, CoreMark +0.39%
  (`core_list_mergesort` +6.6%: `cmp(...) <= 0` predicted false, the
  opcode heuristic), utf8 +0.67%, sha256 +0.24%; PowerPC Richards -0.71%,
  CoreMark +0.84%, the others within 0.3%. Text i386 +0.43%, x86-64
  -0.05%, PowerPC -0.16%. Block frequencies follow (a loop header's times
  8), and
  Pettis and Hansen's bottom-up chains (1990): the heaviest edges join a
  chain's tail to another's head, back edges excepted; a loop's run from
  a header that tests for the exit to its latch is rotated, the header
  last (LLVM's rotateLoop), so the loop ends in one conditional branch;
  chains are placed from the entry, the next the one reached by the
  heaviest edge. Richards takes 24% fewer taken branches, CoreMark gains
  3%.
- Final block placement (`-O1`, `placeBlocks` in `codegen/emit.cc`, all
  targets): after register allocation, whose linear scan keeps the IR
  order (a loop's header first), the machine blocks are placed again by
  the IR's edge frequencies (`MBlock::weight`) in Calder and Grunwald's
  cost model ("Reducing Branch Costs via Branch Alignment", ASPLOS 1994):
  a taken branch costs 1, a jump 2 (an instruction and a taken branch).
  Pettis and Hansen's chains are formed again over the forward edges
  (blocks of only a jump, which emission bypasses, left out); then, the
  innermost loops first, a loop's run in a chain from its header on has
  the header's part moved behind a latch where that costs less (the latch
  falls into the header, the loop is entered by a jump, also for headers
  that do not test for the exit), and the chains join again. Richards'
  scheduler loop (i386 `--cpu i586`, qemu, the benchmark's 1000000 idle
  task runs) takes 18.9 instead of 40.4 million jumps, 847.5 instead of
  869.0 million instructions (g++ 16.1 `-O2 -march=i586`: 11.4 million
  jumps, 819.4 million). The qemu-insns programs at `-O2`: i386 Richards
  -2.5%, vector -0.7%, mul32 -0.8%, linpack -0.2%, utf8 +0.4% (loop
  alignment `lea` padding run where a loop is entered by falling in, moved
  since: see loop alignment), the
  others within 0.2%; x86-64 Richards -3.4%, sha256 -1.1%, mul32 -1.6%,
  the others -0.3% to 0.
- Tail duplication (`-O2`, not `-Os`; `duplicateTails` in
  `codegen/emit.cc`, all targets, after the final placement; Mueller and
  Whalley, "Avoiding unconditional jumps by code replication", PLDI
  1992): a block whose only transfer is a jump to a block of at most 4
  instructions (a compare and branch, a return sequence) that does not
  follow it gets a copy of that block right after it, where the jump runs
  at least as often as the function is entered (by the estimates) and
  the Calder and Grunwald costs fall with the copy's branches seen from
  its new place; the copy takes the jump's share of the block's edge
  weights, an original nothing reaches any more is dropped. On machine
  code after register allocation rather than on the IR: a copy needs no
  SSA repair (new values and phis where its values meet) and whether a
  jump stays is known only once the placement is done. Blocks with jump
  table entries, `MF_HERE` addresses or a shrink-wrapped frame's save
  point are not copied, and the target's hazards (MIPS) where the code
  runs into the copy are checked; `-g` keeps the code (markers are no
  instructions). Richards' scheduler loop gets gcc's layout: the link
  path ends in a copy of the `tcb != null` test instead of a jump back to
  it (`tests/opt/taildup.rv`). Richards, i386 `--cpu i586`, qemu, the
  benchmark's runs, against g++ 16.1 `-O2 -march=i586 -fno-exceptions
  -fno-rtti` (pentium, no extensions; its default and rivr's level):

  | | before (915770f) | probabilities | and tail duplication | g++ -O2 |
  |---|---:|---:|---:|---:|
  | instructions | 831.6 M | 824.6 M | 811.3 M | 819.4 M |
  | `jmp` | 23.6 M | 24.8 M | 11.5 M | 11.4 M |
  | `call` / `ret` | 13.2 / 13.2 M | 13.2 / 13.2 M | 13.2 / 13.2 M | 13.2 / 13.2 M |

  The probabilities alone leave the call path jumping to the shared test
  (13.2 million), the duplication removes those jumps; what stays is the
  `S_WAITPKT` path's jump to the call (4.7 million, as gcc's) and the
  tasks'. qemu-insns at `-O2` against 915770f, the probabilities, the
  duplication and the padding hosts (below) together, executed
  instructions and `.text`:

  | | i386 | x86-64 | PowerPC |
  |---|---:|---:|---:|
  | sha256 | -0.58% | -0.73% | -0.27% |
  | dhrystone | -1.32% | -1.62% | -1.09% |
  | coremark | +0.33% | -0.12% | +0.82% |
  | richards | -2.44% | -2.96% | -2.03% |
  | linpack | -0.15% | -0.34% | -0.03% |
  | scimark | +0.11% | +0.05% | 0.00% |
  | image | -0.08% | -0.04% | -0.03% |
  | utf8 | -0.93% | +0.26% | -0.26% |
  | adler32 | -0.17% | -0.32% | -0.24% |
  | vector | -0.06% | -0.55% | -0.10% |
  | mul32 | 0.00% | -0.34% | -0.06% |
  | `.text` of all | +1.12% | +1.14% | +0.46% |

  Of the text, the duplication adds i386 +0.49%, x86-64 +0.98%, PowerPC
  +0.62%; the probabilities +0.43%, -0.05%, -0.16%; the moved padding
  +0.20%, +0.21%, 0. Copying also for jumps that run less often than the
  function is entered (any weight; measured before the padding hosts)
  grew the programs' text by 0.6-5.2% instead of up to 3.8% (i386
  CoreMark) for mixed results: i386 CoreMark +0.16% instead of +0.45%,
  linpack +0.23% instead of -0.14%, x86-64 sha256 -0.73% instead of
  -0.50%, Richards 9.5 instead of 11.5 million jumps (in its tasks).
- Emission bypasses blocks of only a jump (branches go to its target,
  blocks nobody reaches disappear) before it drops jumps to the following
  block and inverts conditional branches over it.
- Optimization levels: `-O0` optimizes nothing (debugging: no inlining,
  no IR passes, on IA-64 no if-conversion, pipelining or scheduling);
  `-O1` runs fast SSA optimizations without the transformations that copy
  code (vectorization, unrolling that grows, loop rotation, scalar
  promotion with loop versioning, DFA path copies, IA-64 loop versioning,
  tail duplication) or expensive global dataflow and loop-analysis passes
  (global load elimination, load PRE, dead store elimination, strength
  reduction, reassociation, IR/machine LICM, IV reduction); `-O2` (also
  `-O`) all of them; `-O3` doubles the
  budgets of complete unrolling (1200 instructions), inlining (callees up
  to a cost of 80) and IA-64 software pipelining (128 instructions),
  prefetches, and enables the i860's FP pipelining (MAME, without a cycle
  model, shows only its cost: LINPACK +4.4% instructions). Results below
  labelled `-O1` from before this split were measured with today's `-O2`
  set.
- `-Os` (also `-Oz`, a first version): `-O2` without what copies code for
  speed. Callees are inlined up to a cost of 10 (about a call, like
  LLVM's `-Os` threshold at a fifth of `-O2`'s) or when called once; no
  vectorization, loop rotation, scalar promotion, runtime unrolling or
  DFA path copies;
  complete unrolling only where the copies' operations of unknown value
  (what does not evaluate to constants) are no more than the loop's own,
  branches included; no
  loop alignment padding, functions at the instruction alignment. Text
  size against `-O1` (then the full set, today's `-O2`; and `-O0`),
  x86-64 / AArch64 / RV64:

  | program | `-O0` | `-O1` | `-Os` |
  |---------|------:|------:|------:|
  | CoreMark | 7062 / 8728 / 8064 | 8934 / 9816 / 8312 | 5943 / 5580 / 5980 |
  | SciMark | 10819 / 11372 / 10296 | 11107 / 10848 / 10984 | 8826 / 7688 / 8788 |
  | LINPACK | 5642 / 5864 / 4620 | 5466 / 5416 / 4096 | 4576 / 4024 / 4044 |
  | Dhrystone | 2944 / 3648 / 3324 | 4416 / 4752 / 2632 | 1991 / 2192 / 2396 |
  | SHA-256 | 2079 / 2380 / 2636 | 3187 / 3384 / 3164 | 2122 / 1884 / 2236 |

  On the Ryzen CoreMark runs 8% slower than at `-O1`, SHA-256 as fast.
- Inlining (`-O1`, `comp/inline.cc`): bottom-up over the call graph's
  strongly connected components, so callees are complete before their
  callers and recursion is never inlined. A call becomes a copy of the
  callee's IR when the callee is small (cost up to 40, roughly its
  instructions; up to 80, the `-O3` budget, for a leaf called on a cycle
  of the caller's CFG, where the call is all its overhead, as GCC weighs
  calls by their frequency), when a program calls it only once and the call is not in
  an `inline fn` (whose copies would each take one; objects export every
  function, so there only the size counts), or when it is declared
  `inline fn`. A caller grows to a cost of at most 4000 (20000 for
  `inline`). Inlined code keeps its source lines under an inline site and
  its variables, for debug information. `-O0` never inlines. The leaf
  budget inlines SciMark's `random_next` into Monte Carlo's loop: Atom
  31 to 67 MFLOPS (gcc `-O2`, which cannot inline across its files, 46),
  Cell 25 to 31 (gcc 36), x86-64 host +17%; the rest of the suites within
  noise but the Cell's LU, 261 to 241 with unchanged code (its layout).
- In-out argument promotion (`-O1`, after inlining, `comp/argpromote.cc`):
  copy-in/copy-out (value-result, Ada's `in out`) for a pointer
  parameter of a private function whose address is never taken, when the
  function only loads and stores one scalar at offset 0 through it and
  every call passes a stack slot of the caller that is otherwise only
  loaded and stored the same way (or passed at that position to other
  calls of the function): no other pointer reaches that memory during the
  call. The parameter becomes the value, every return also returns it
  (several results, each in its register, else nothing changes), the
  callers load their slot before the call and store the result after it;
  slot promotion then keeps both sides in registers. The read-only case
  is LLVM's ArgumentPromotion and GCC's IPA-SRA. C-style CoreMark's
  `core_state_transition(**u8 instr, ...)` returns its state and the
  pointer this way; debug markers of the pointer become unavailable, so
  `-g` keeps the code.
- AArch64 fuses a word multiplication only a sum or difference uses into
  `madd`/`msub` (remainders too), and starts loops at a 32-byte boundary
  with up to 7 `nop`s, run once where the loop is entered by falling into
  it. x86-64 moves an innermost loop of at most 64 bytes that would cross
  a 64-byte line to the next one (multi-byte `nop`s): LINPACK's rolled
  `daxpy` loop ran at half speed on the Ryzen where its 36 bytes crossed a
  line (4598 instead of 8327 MFLOPS, identical code); aligning every loop
  instead cost the sparse multiply 5%, whose short inner loops run the
  padding per row. RISC-V does the same with 32-byte lines (`nop`, `c.nop`):
  SciMark's LU update loop, 28 bytes, took 1.25x the time on the SpacemiT
  X100 where code before it moved it across a 16-byte block (LU 1327
  instead of 1672 MFLOPS; 16-byte lines 1662, 64-byte 1675). A loop here is a natural loop (the blocks reaching a
  back edge to a header that dominates it, Muchnick 1997, 7.4, on the
  machine CFG), its head the first of its blocks in the layout, where the
  iterations restart. Before, every target of a branch from a later block
  counted, also joins that out-of-line blocks jump back to, as `printf`'s
  cold `Sink.spill` call or a vector search's exit: AArch64 padded them
  with up to 7 `nop`s each, on the hot path (`printf("x=%d\n", x)` 185
  instead of 160 bytes per call), and x86-64 moved such a "loop" of up
  to 64 bytes to the next line. The test programs' code (`.text` at
  `-O2`, 129 programs) shrinks by 5.7% on AArch64 (789264 to 744284
  bytes), 0.9% on x86-64 (847319 to 839645, only `Sink`'s functions and
  `main`s change; with `--cpu bulldozer`'s 32-byte loop heads 6.3%,
  924585 to 866408). The benchmark kernels' loops keep their alignment;
  LINPACK's `daxpy_r` had three `nop` runs in its setup before its
  loops, Sobel's outer loop ran three `nop`s per row after its inner loop.
- Narrow induction increments: an extension from b bits of `p + 1`, `p`
  a b-bit value, is dropped where `p < n` for a b-bit `n`: a branch on it
  dominates the increment, or every value entering the phi `p` is below
  such an `n` (rotated loops); such an increment counts as a b-bit value
  itself. Counters of `u8` to `u32` and `i8` to `i32` loops need no
  extension.
- 32-bit compares (`-O1`, last; `FT_CMP32`: x86-64 `cmpl`, AArch64 `w`
  registers, 64-bit PowerPC `cmpw`/`cmplw`): a word compare of two values
  extended from 32 bits compares their low 32 bits (signed order of sign
  extended values is that of `i32`, unsigned order that of `u32`, either
  for zero extended ones), so the extensions only the compares needed go.
  RISC-V compares words; its `addw` results are sign extended already.
- 32-bit divisions (`-O1`, last; `FT_DIV32`: x86-64 `divl`/`idivl`,
  AArch64 `udiv`/`sdiv` on `w` registers, RISC-V `divw`/`divuw`/`remw`/
  `remuw`, 64-bit PowerPC `divw`/`divwu`, MIPS n64 `div`/`divu`): a
  division or remainder by a variable of two values extended from 32 bits
  (signed of sign extended ones, unsigned of zero extended ones, a signed
  one of zero extended values unsigned) divides their low 32 bits (`imm`
  32, the result extended by its signedness), so the operands'
  extensions go and the 32-bit divide runs (POWER8 15 cycles instead of
  23, the R10000 35 instead of 67, by the CPU models). Where the
  instruction's own extension differs and the users read more than the
  low half, the backend extends the result: x86-64 and AArch64 zero
  extend (`movslq`/`sxtw` for signed ones), RISC-V sign extends (a zero
  extension for unsigned ones), PowerPC leaves the upper half undefined
  (`extsw`/`clrldi`); MIPS n64 needs sign extended operands (`sll x, 0`
  unless known). Constant divisors are the generic expansion's
  multiplications (below). `i32::MIN / -1` behaves as on the 32-bit
  targets (x86 traps, as `i64::MIN / -1` already does). Constant folding
  takes the width into account; a division by 1 of `imm` 32 is not its
  operand.
- Operator strength reduction (`-O1`, after the loop passes; Allen,
  Cocke and Kennedy 1981, on SSA after Cooper, Simpson and Vick 2001): a
  product of a loop invariant v and an induction variable p (stepped by a
  constant or an invariant s) or p + c (c a constant) becomes q + c * v of
  one induction variable q per (p, v), q stepped by s * v (as SCEV's
  `{c, +, s} * v`), c * v and s * v computed before the loop. The copies
  of a runtime-unrolled loop (p stepped by 4, the copies at p + 1 to p +
  3) share one q: CoreMark's `matrix_mul_matrix` (`B[k * N + j]`) kept
  a 64-bit multiply per element in the unrolled loop (19.7 cycles per
  element on the R12000 against gcc's 10.5), which the address induction
  variables now turn into pointers. CoreMark's executed instructions
  (qemu): MIPS64 -2.5%, RISC-V -1.8%, i386 -1.5%, 64-bit PowerPC -1.3%,
  PowerPC -1.2%, x86-64 +0.1% and AArch64 +0.1% (four pointers and their
  starts where `imul` or `madd` took one instruction; no multiply in the
  address chains); image -0.1 to -0.5%. On the SGI O2 (R12000, `-O2
  --no-feature vec`) CoreMark 1525-1538 to 1637-1646 iterations/s
  (+7%), gcc 16 `-O2` (`-march=vr5000`) 1548. `.text` of the kernel suites
  -0.01% (SPARC64) to -0.5% (i386, hppa; hppa64 -1.3%), IA-64 +0.04%,
  SPARC +0.02%.
- Reassociation by rank (`-O1`, after strength reduction; Briggs and
  Cooper, "Effective partial redundancy elimination", PLDI 1994; LLVM's
  Reassociate): a tree of one associative and commutative integer
  operation (`+`, `*`, `&`, `|`, `^`) in a block becomes a chain that
  combines its operands earliest available first. A value's rank is its
  block's position in reverse postorder, then its depth in the block;
  phis, loads and effects take their block's rank, a phi the tree feeds
  within the iteration (a recurrence) comes last, constants after it
  (immediates, address offsets). A tree is rewritten only when the chain
  is lower than the tree (tree height, Baer and Bovet 1968) or factors;
  each new operation goes right after its operands, not before the tree's
  first; sums used only as addresses stay to the address modes. Leaves `x & y` and `x & z` of a `^` or
  `|` tree factor to `x & (y ^ z)` (also `|` over `&`, `*` over `+`), so
  SHA-256's majority is four operations. SHA-256's round adds `h`, `K[i]`,
  `w[i]` and `Ch` before `S1`: from `e` to the next `e` 5 dependent
  operations instead of 8 (ppc64be `--cpu cell`). Register pressure: with
  fewer than 24 integer registers a tree that feeds no recurrence is
  rewritten only where no more of its leaves are live at once than
  before (definition to use, the chain placed as early as its leaves
  allow). On i386 the rank order kept 5 of blur's 9 scalar loads live
  instead of 2, and as the allocator spills whole live ranges, the
  pointers of the vector loop went to the stack as well (the vector
  loop's IR is the same): `--cpu atom` blur's vector loop 41 stack
  accesses, now 13 again (scalar loop 13 to 4, 35 to 26 instructions);
  SHA-256 and the targets with 24 or more registers (Cell's round path
  5) are unchanged. A factored tree is kept (it is rewritten in place
  before the check). Measured on the Atom (1.333 GHz, Mpixel/s): vector
  blur 168 to 201, scalar blur 43 to 36: the scalar sum keeps the
  source's serial chain (about 9 dependent operations instead of 5), and
  the in-order core cannot overlap its loads. Future work: live ranges
  split around loops in the register allocator (Chow and Hennessy's
  priority-based coloring with splitting), so one loop's pressure does
  not spill another's values; then the scalar loop keeps its parallel
  tree with its pointers spilled, and this rule can be relaxed.
- DFA jump threading (`-O2`, after the loop passes; LLVM's
  DFAJumpThreading, after Mueller and Whalley's path duplication): a
  switch on a state that a loop carries in phis dispatches on every
  transition. A case whose path around the loop keeps the state gets a
  copy of that path as its own loop, and an edge that sets a constant state
  gets a copy of its path to the switch that jumps to the case; the
  path's other branches stay as exits; a path that enters the state's phi
  again decides the switch only by the value it gets there (budgets: 16 blocks and 48
  operations per path; the copies at most double the function). The copies may leave loops
  irreducible, so only the later passes see them.
- Merged conditions (`-O1`, LLVM's SimplifyCFG FoldBranchToCommonDest
  and switch lowering by clusters): a chain of branches on compares of
  `x` with constants, each to a common target O or on to the next, goes
  to O for the union of their sets. The sets are kept as intervals of
  words; the union or its complement, whichever needs fewer, is tested one
  interval per branch, `(x - lo) <=u len` (`c >= '0' && c <= '9'`), two
  values a power of two d apart in one, `((x - lo) & ~d) == 0` or
  `(x & ~d) == lo` (`c == 'E' || c == 'e'`); `st == 3 || st == 0 || st
  == 1` becomes `st <=u 1` and `st == 3`. The prefix of a chain that saves
  the most branches is taken; constants of the bypassed blocks that value
  numbering shared with others move to its head. (A bit test of the set instead cost
  Richards 16% more instructions: the chain usually ends at its first
  compare.)
- If-conversion (`-O1`, Allen et al. 1983): a diamond or triangle whose
  sides each have at most three operations (so the path not taken adds at
  most three) that are pure, read no memory and
  cannot trap (no division), joining in a block that merges words in
  its phis, becomes those operations in the branch's block and a `Select`
  per phi. Targets with selects (`FT_SELECT`) take `cmov` (x86-64),
  `csel` (AArch64) and `isel` (64-bit PowerPC with `--cpu +isel`: POWER7 and later, e5500), the
  compare folded in (a compare of the block that only selects and its
  branch use is computed again by each, not materialized and tested); the others (RISC-V, the G3 and G4) get the branch
  free `b ^ ((a ^ b) & -c)` from the generic expansion.
- Shared condition flags (`ISel::flagsHold`, `flagsSet` in
  `codegen/isel.h`): the users of one compare in a block (its selects,
  `setcc`/`cset` and the branch) compare once while no instruction
  between them writes the flags. A target opts in with
  `Target::flagsRes`, the flags resource its `schedInfo` reports, so the
  scheduler and the passes after the allocation keep the flags between
  the compare and its users; the selection asks `flagsHold` before
  emitting a compare. x86 (EFLAGS) and AArch64 (NZCV) do: CoreMark's
  `matrix_sum` compares once for its two `cmov`s or `csel`s per element
  (`tests/opt/flags.rv`; CoreMark -1.09% instructions on i386, -0.82% on
  x86-64, -0.37% on AArch64). i386's `matrix_sum` still builds its zero
  per element (`mov $0`): all seven registers are live there, and the
  move is cheaper than a spill and reload.
- Conditions of `if` and `while` branch directly: `&&` and `||`
  short-circuit into the two targets and `!` swaps them, without a boolean
  value (also at `-O0`).
- Compares sunk to their tests (`-O1`, after the generic expansion; LLVM's
  CodeGenPrepare `sinkCmpExpression`): a compare that only branches and
  selects use, some of them in other blocks, is computed again right before
  the tests of each block, so the backends branch on the compare instead of
  materializing a boolean and testing it (`setcc`, `movzbl`, `test`, `jcc`;
  `cset`, `cbz`; `slt`, `bnez`; `mfcr`, `rlwinm`, `cmpdi`, `bc`). A
  boolean that stays (other users, or a test inside a loop of a compare
  from outside it) keeps its register tests: `cbz`, `beqz` are shorter
  than a compare and branch (`li`, `bne` against a constant on RISC-V),
  `test` as long. A branch on a constant compared with a value tests the
  value: `c < x` as `!(x <= c)` with the targets swapped (loop guards `0 <
  n` as `test`/`jle`). In the kernels (below) the booleans tested after
  materializing went from 29 to 5 on x86-64, 46 to 8 on AArch64, 16 to 3
  on RISC-V.
- Conditions computed by their users (`ISel::foldsUse`, `testsAnd`,
  `prepare` in `codegen/isel.h`): a target computes the 0/1 value of a
  compare inside an add, subtract or negation of it, tests an `and` against
  0 in one instruction, or takes the parts of a two-word compare as one.
  x86: float compares branch and select (`ucomis` with `ja`/`jae`, `==`
  and `!=` with `jp` or a second `cmov`); `x + c`, `x - c`, `-c` and
  `select(c, k, 0)` of a compare that is the carry flag (unsigned `<` and
  `<=`, `== 0` and `!= 0` through the constant plus one) as `cmp` and
  `adc $0`, `sbb $0`, `sbb $-1`, `sbb r, r` (LLVM's X86 `SETCC_CARRY`; F12),
  the mask anded with k where the low bits a store reads are not all set;
  `(x & y) == 0` as `test`, `test $imm`, and as such an `x & y` that only a
  select or branch takes as its condition (`!= 0`: CoreMark's CRC, `and
  $1`, `test`, `cmov` to `test $1`, `cmov`); a constant compared first swapped
  (`test` for 0), a `cmov` keeping a condition of one flag (two run at
  half throughput on Zen 5); i386: the legalized 64-bit compare `hi < ||
  (hi == && lo <)` as `cmp` of the low and `sbb` of the high words, then
  `setl`/`setb`/`jl`/`cmovl` (11 instructions to 4). AArch64: float
  compares branch and select (`fcmp`, `b.mi`, `b.ls`); `x + c` as `cinc`,
  `-c` and `select(c, -1, 0)` as `csetm`; `== 0` and `!= 0` as `cbz`,
  `cbnz` (of `w` registers for 32-bit compares), a one-bit mask's as
  `tbz`, `tbnz` (32 KiB, relaxed by inversion), others as `tst` (of a
  bitmask immediate, `logImm`, valid for both widths); constants that
  `movz`/`movk` need two or more instructions for by `orr` from `xzr`
  where they are bitmask immediates; float constants as
  `fmov`'s 8-bit immediate (the Arm ARM's `VFPExpandImm`). PowerPC: a
  compare's value without `mfcr` (5 cycles on the e6500's CFX, E6500RM
  table 10-4; about 34 unpipelined on the Cell PPE, its Handbook's table
  A-1): `cmp` and `isel` of 1 and 0 where the CPU has `isel` (e5500, e6500, POWER8);
  else `==` by `cntlzw`/`cntlzd` and a shift, `!=` by `addic` and `subfe`,
  unsigned `<` and `<=` by `subfc` and `subfe` (Hacker's Delight 2-12), `x
  < 0` and `x >= 0` by the sign bit, other signed orders by the sign bits
  and the carry (`a >= b` is `sradi a` + `srdi b` + CA of `subfc`, one
  `adde`; `<` its `xori` complement), compares of 32-bit low words on
  ppc64 by the sign of the difference of their extensions (`extsw` or
  `clrldi`, `subf`, `srdi`), so no integer compare value takes `mfcr`;
  `x + c`, `x - c`, `-c` of an unsigned compare by the carry of its `subfc`
  (`addze`, `subfe`), CA a scheduler resource the algebraic shifts set
  too; float compares branch (`a <= b`: neither `gt` nor unordered) and
  select by `isel`; a float compare's value reads its CR field by
  `mfocrf` on ppc64 (ISA 2.01; on the G5 2 cycles after the compare where
  `mfcr` takes 5, measured; SciMark MC at the 970 level 53 to 68
  MFLOPS), `mfcr` on 32-bit. SPARC V8: signed `<` and `<=` and a constant first by
  the carry with the sign bits flipped (Hacker's Delight 2-12), the sign
  bit for 0, no branch.

  Measured on the kernel suites (`lib` adler32, coremark, image,
  linpack, richards, scimark with math, sha256, utf8, and the audit's
  probes) at `-O2 --no-feature vec`, objects disassembled (`nop`s left
  out), against master before these steps:

  | Target | instructions | in innermost loops | 0/1 materialized |
  |--------|-------------:|-------------------:|------------------|
  | x86-64 | 11647 to 11247 (-3.4%) | 4752 to 4617 | `setcc` 125 to 70 |
  | AArch64 | 11156 to 10712 (-4.0%) | 4275 to 4119 | `cset` 111 to 71 (with `cinc`, `csetm`) |
  | RISC-V 64 | 13057 to 13030 | 5005 to 5010 | `slt`, `seqz`, ... 134 to 122 |
  | ppc64be `--cpu e6500` | 12748 to 12501 (-1.9%) | 3876 to 3821 | `mfcr` 122 to 0 (`isel` 91 to 176) |
  | i386 | 22019 to 21319 (-3.2%) | 8281 to 8111 | `setcc` 322 to 178 |

  Hot loops in instructions per iteration (before/after): threshold 8/7
  (x86-64, `sbb`), 10/8 (i386); Monte Carlo 25/22 (x86-64), 19/16
  (AArch64); LU factorization 16/13, 14/13, 16/13 (x86-64, AArch64,
  e6500); `idamax` 20/17, 11/10, 13/10; UTF-8 count 7/6 (AArch64, `cinc`),
  8/6 (e6500); `adds` 21/17 and the audit's count `c += a[i] > t` 28/17
  (i386, the 64-bit compare by `cmp`/`sbb`). RISC-V's extra 5 are cold
  paths of `pow` and `rv_ktan` whose branches on a compare with a
  constant need the constant (`li`) at each test. The `.text` of all 101
  tests at `-O2`: x86-64 -5.1%, AArch64 -3.4%, RISC-V -0.1%, ppc64be
  -3.7%, i386 -3.9%.
- `-O1` optimizes the SSA IR to a fixpoint: constant folding and algebraic
  simplification (shared with lowering), constant branch folding, merging
  of straight-line blocks, forwarding of jumps through empty blocks,
  dominator-based common subexpression elimination (also of the phis of
  one block with equal operands: the runtime unroller's exit left two
  for one sum, and the sum's register a copy on each path, two `fmr`
  of a 6-cycle FPU latency per row of SciMark's `sparse_matmult`, G5
  `--cpu 970` 526 to 584 MFLOPS; instructions of the tests and kernels
  x86-64, AArch64, RISC-V, ppc64be -0.03 to -0.04%, ppc -0.1%), code
  hoisting (an operation both successors of a branch compute, each with
  the branch's block as its only predecessor, runs once before the
  branch; loads and divisions only from before any side effect of their
  blocks; Muchnick, "Advanced Compiler Design and Implementation", 13.5:
  SciMark's `random_next` converts `k` to a double on both of its
  `haveRange` paths, `tests/opt/hoist.rv`), jump threading,
  demanded bits (an `and` with a constant demands only the mask's bits, a
  right shift by c of d bits only c + d; an extension or mask that keeps
  every bit its users read goes, a single user reading only such bits
  takes the operand itself, after LLVM's SimplifyDemandedBits), a sign
  extension of a value that already is the sign extension of its low bits
  (its sign width, after LLVM's ComputeNumSignBits, in reverse postorder:
  a narrow load's bits, one more for an unsigned one or a value of known
  zero high bits, sums one more than the wider operand, products the sum,
  shifts by constants, selects and phis the widest operand),
  a loop header's phi of b-bit extended values, some of them extensions,
  whose users in the loop need only the low b bits is extended at its
  uses after the loop (on the exit edge, split for it), so a narrow loop
  accumulator is extended where it leaves the loop (the values its latches
  pass it count as well: a rotated loop is left there; a phi on a cycle of
  phis, as of nested loops, is extended when the values entering the
  cycle are);
  known bits (an upper bound on a value's significant bits, depth-limited
  like LLVM's `computeKnownBits`: masks that keep every possible bit,
  extensions of values that fit, `x == 1` of a 0 or 1 disappear; where a
  query reaches the depth limit, the simplification takes the widths of
  the whole function, computed once per run as an optimistic fixpoint over
  reverse postorder, phis widened to the full word where they grow after
  their first evaluation (Cousot and Cousot, POPL 1977): CoreMark's bitwise
  CRC keeps no `& 0x7fff` in its 16 steps, which the depth of 6 kept from
  the third on; the table also spares the queries' recursion: the compiler
  runs 7% fewer instructions for `tests/regex.rv`, 5% for CoreMark), and dead
  code removal (unused values, then mark and sweep from the effects, which
  also removes cycles of phis no effect reads, like an induction variable
  a counted loop no longer tests). Jump threading: a block of phis and
  a few pure operations whose branch a predecessor already decides (a
  constant, or the predecessor's own branch condition, also through
  compares with constants) gets a copy for that predecessor, which folds to
  a jump; an SSA repair (Braun et al.) adds the phis where the copy's
  values meet the original's. A block whose predecessors all took copies
  is unreachable: it and what only it reached lose their edges out before
  the repair, so that one and later repairs of the sweep never walk into
  them (`tests/threaddead.rv`). Loop headers are left to the vectorizer.
  After the loop passes and DFA jump threading the same copies also take
  branches that the value ranges known on the incoming edge decide (as
  LLVM's JumpThreading with LazyValueInfo): the conditions of the branches
  that lead to the edge (the predecessor's, then those of each dominator
  entered over a single conditional edge) give equalities, exclusions and
  signed and unsigned ranges of a value, which decide its compares with
  constants; one edge after the other this threads whole chains of
  conditions (Richards' `st == 3` goes straight to the dispatch instead of
  testing `st <= 1 || st == 3` again), within a budget of copied
  operations of an eighth of the function's.
- Masked compares as range compares (`-O1`, `foldMaskedCmp` in
  `comp/opt.cc`; LLVM's InstCombine): `(x & m) == c` (and `!=`) folds to
  a constant when `c` has bits outside `m` or `x`'s known width, and to a
  single signed or unsigned range compare when the matching values form
  one interval at a domain boundary of `x`'s signed or unsigned width:
  unsigned bottom (`(x & ~7) == 0` as `x <u 8`), unsigned top (`(b &
  0xc0) == 0xc0` as `191 <u b`), signed bottom (`(b & 0xc0) != 0x80` as
  `-65 <s sext8(b)`), signed top (`(b & 0xc0) == 0x40` as `63 <s
  sext8(b)`), and sign-bit tests (`(b & 0x80) == 0` as `0 <=s sext8(b)` on
  a matching byte load). `narrowLoads` promotes an unsigned load whose
  users only read its bytes and include a matching `SExt` to a signed
  load (`loadu8` + `sext8` becomes `loads8`; also fuses LP64D `u32`
  return extensions on RISC-V). In the vectorizer (`comp/vectorize.cc`),
  `LeS`/`LeU` with a constant folds to `LtS`/`LtU` (one compare, no
  `Not`), unsigned compares at the sign-bit boundary (`x <u 128`) become
  signed compares against `-1`/`0`, and `EarlyExit` accepts ordered
  compares (`LtS`, `LeS`, `LtU`, `LeU`) with AVX-512, SVE and RVV
  (`vmslt.vx`, `vmsle.vv`/`vx`, `vmsgt.vx`) `VAll`/`VFirst` fusion and
  AArch64 `tbz`/`tbnz` sign-bit branches (`tests/opt/maskedcmp.rv`).
  On the Ryzen 9 9950X3D (`kernels.sh utf8`): `utf8_count` 4506 MB/s scalar
  (gcc `-O2` scalar 3728), 120.8 GB/s SSE2, 153.1 GB/s AVX2, 208.0 GB/s
  AVX-512 (gcc `-O3 -march=native` 20.6 GB/s); `utf8_ascii` and `valid-a`
  179.0 and 180.6 GB/s AVX-512 (gcc `-O3 -march=native` 157.1 and 168.8).
  On the SpacemiT K3 (X100, `PIN=1`, `--cpu rva23`, against gcc 16.1 whose
  default is `rv64imafdbv_zba_zbb_zbs` without C, and `-O3` native ISA):
  `utf8_count` 1030 to 2198 MB/s scalar (gcc `-O2` scalar 1034) and 3668 to
  8585 MB/s RVV (gcc `-O3` native 733), `utf8_ascii` 3044 to 6249 MB/s RVV
  (gcc `-O3` 2198), `valid-a` 3044 to 6251 MB/s RVV, `valid-m` 211 to 225
  MB/s RVV (235 scalar); SHA-256 116.6 MB/s (1.53x gcc `-O2`), Dhrystone
  28058 DMIPS (2.30x), Adler-32 bytes/sums 1823/1398 MB/s (zlib 1849, gcc
  `-O3` 1374/876), LINPACK 100-u/500-u 1975/2505 MFLOPS (gcc `-O3`
  1962/2343), SciMark composite 1142 MFLOPS (gcc `-O2` 1040, `-O3` 702),
  CoreMark 13089 iter/s (gcc `-O2` 14211, `-O3` 10522), Richards 98.2 ms
  (g++ `-O2` 95.4, `-O3` 88.5).
- Dominating conditions (`-O1`, in the fixpoint): a branch or select
  whose condition the same facts decide at its block's entry (the
  branches into its dominators entered over a single conditional edge)
  takes the known value, without copying code. A loop's own test of what
  its guard tested folds: CoreMark's matrix loops tested `N == 0` again in
  each inner loop's guard, once per row and once per element of the
  product (`tests/opt/unswitch.rv`).
- Switches: a `Switch` terminator in the IR, its targets the block's
  successors, so a switch on a constant folds to a jump (also inside
  unrolling by evaluation). The generic expansion turns each into a
  binary search tree of compares over clusters of its cases: ranges of
  consecutive values with one target, and jump tables for at least 4 cases
  filling at least 10% of their entries, chosen by the dynamic program of
  Kannan and Proebsting (the fewest clusters, as in LLVM). The tree tracks
  the bounds its compares establish, so leaves check only what is unknown.
  A table's index `x - lo` is computed once for its range check and the
  table, and is `x` itself for tables from 0.
  A jump table holds 32-bit offsets of the targets from the table, after
  the function's code (no relocations, also in objects and the JIT; i386
  without a PC base absolute addresses, see the i386 backend); the
  backends load the table address PC-relative (`lea`, `adr`,
  `auipc`/`addi`, `bcl`/`mflr`), the entry, and jump through a register.
  On 32-bit targets a 64-bit value switches on its high word, then on its
  low word.
- Complete unrolling by evaluation (after vectorizing; `-O1` and `-Os`
  only where it does not grow the code, `-O3` up to 1200 instructions): a loop
  whose values entering it decide when it exits is evaluated iteration by
  iteration, following each iteration's path through the loop (GCC's
  `loop_niter_by_eval`, generalized to paths): constants, addresses of
  globals plus offsets, and loads of read-only data at such addresses.
  When an exit is decided within 128 iterations and 600 instructions, the
  iterations' paths become straight code with their branches decided, and
  the SSA repair gives later uses the last copy's values (uses in the
  exits the copies do not take, now unreachable, keep the loop's value
  until those blocks go: `tests/opt/unrollexit.rv`). A copy of a
  constant string thereby becomes stores of constants. Loads of read-only
  data at constant addresses fold to their values anywhere. The evaluation
  also reads memory whose contents are known at the loop's entry: a slot
  or global that is private there (its address escapes nowhere, or for a
  slot only where no path leads to the loop) and that the loop does not
  write, with its bytes from a forward dataflow to its fixpoint (constant
  stores set bytes, other stores into it end them, calls end a global's;
  in `main` globals start with their initial data unless code calls
  `main`). Loops get one entry and one latch funneled first. Unrolling and
  the fixpoint alternate (up to four rounds), so loops whose values only
  become known through earlier unrolling unroll as well; after each loop
  its copies' values and branches fold, so the next loop in the same
  round sees the values entering it. A loop whose decided branches read
  constant data (a value loaded from read-only or known memory, or
  computed from one: an interpreter of that data, as printf of its literal
  format) is unfolded by its static control as in partial evaluation
  (Jones, Gomard and Sestoft 1993): its budget is the copies' operations
  that do not fold (600, 1200 at `-O3`), the evaluation bounded at 16
  times that; counted loops keep the budget of evaluated instructions, so
  every other test's code is the same at `-O1`, `-O2` and `-O3` (x86-64,
  AArch64; RISC-V 64 one function 28 bytes smaller). `printf("x=%d
  y=%.3f\n", a, b)` at `-O2` becomes (`tests/opt/printf.rv`):

  ```
  store s.cap, 256; store s.total, 0; store s.fd, 1  ; the call's sink s
  zero out; store s.buf, out                   ; and its buffer out, on the stack
  store16 out, 0x3d78; store s.n, 2            ; "x=" (n = 0: no room check)
  call Sink.int_ &s, a, 'd', Flag.Signed, 0, -1
  store16 s.buf+n, 0x7920; store8 s.buf+n+2, '='  ; " y=" (if n + 3 <= 256, else a cold call)
  call Sink.float_ &s, b, 'f', 0, 0, 3
  store8 s.buf+n, '\n'
  write(1, out, n)                             ; the flush
  ```

  no load of the format, no loop but the zeroing of `out` (a declared
  local starts at zero); the 90 bytes of text after the
  conversion of `printf("[%5d] a longer ...\n", a)` are 11 stores of 8
  bytes and one of 2. The printf test's code shrinks by 23% (x86-64,
  171560 to 131432 bytes; AArch64 22%, RISC-V 64 22%).
  `tests/memeval.rv` checks memory that escaped before a loop, is written
  in it or by a call.
- Loop rotation (`-O2`, after vectorizing): a loop tested at its top,
  whose header has phis and at most 16 operations without side effects,
  gets a copy of the header at its end. The header runs once as the guard,
  the copy branches back into the loop, so an iteration takes one
  conditional branch instead of a branch and a jump. A header that two
  nested loops share (the inner loop's preheader empty) is separated
  first, after LLVM's LoopSimplify: the latches that pass a phi its own
  value are the inner loop's (also through the phis of the inner loop's
  own header that are not simplified yet), the other edges get a header
  of their own.
  Several entries or latches are funneled into one block each first; the SSA repair merges
  the header's values and the copy's where they meet. The fixpoint runs
  again afterwards. Last, edges from a branch into a block with phis get
  blocks of their own, so the phi copies only run on that edge (loop
  exits).
- Scalar promotion with loop versioning (`-O2`, after loop rotation; Lu
  and Cooper, "Register promotion in C programs", PLDI 1997; LLVM LICM's
  promoteLoopAccessesToScalars and LoopVersioningLICM): a location at a
  loop-invariant address that an innermost loop without calls loads and
  stores, only at that address and in one size and kind of value, is
  loaded in the preheader, kept in a phi, and stored once on every exit
  edge. A store of it must run before every exit (its block dominates the
  exiting blocks; a rotated loop runs its header once entered), so the
  loop wrote it on every path and the store after the loop writes no
  memory the loop did not. Other accesses that alias analysis cannot
  separate from it must be affine in the iteration (`a + t * s`, `a` and
  `s` invariant, `s` also unknown at compile time) in blocks of every
  iteration, in a loop left only by its counted exit test: one unsigned
  compare each before the loop checks that the bytes they touch over the
  trip count stay apart from the location's (at most 8, LLVM's runtime
  check threshold), and a copy of the loop that promotes runs then, the
  original loop otherwise. Loops of at most 64 operations (`-O3` 128).
  The checks move before the outermost loop around it over which they
  still hold, with the ranges of the whole nest (each access's lowest
  and highest address over all iterations, as Polly's run-time alias
  checks; Doerfert, Grosser and Hack, "Optimistic loop optimization",
  CGO 2017): the addresses affine in each loop's iteration with steps
  and trip counts invariant in the outermost, counted loops whose
  iterations each enter the inner loop (on every path or under a
  condition invariant in them). The inner loop's preheader then only
  branches on that result, the original loop runs where it fails (one
  check, as LoopVersioningLICM's). CoreMark's matrix products check
  once per call instead of before each inner loop: on the Cortex-A9
  4834 to 5194 iterations/s (scalar, `-O2`), 4828 to 5187 with `vec`
  (x86-64 host: about 2% closer to gcc); the products alone 17% and 12%
  (`matrix_mul_matrix`, its bit extraction) faster.
  CoreMark's matrix products keep their sums in registers: the inner
  loops on ppc64be from 10 to 8 and from 18 to 16 instructions, without
  a load and a store of `C[i * N + j]` per iteration (x86-64: no change in
  the CoreMark score within the host's noise; `add` to memory was one
  instruction there, and the CPU forwards it). `tests/loopversion.rv`,
  `tests/opt/loopversion.rv`.
- Loop unswitching (`-O2`, after scalar promotion; Allen and Cocke, "A
  catalogue of optimizing transformations", 1971; Muchnick 1997, ch.
  18): a loop that branches on a condition invariant in it (defined
  before it, or computed in it only from such values and constants, which
  move to the preheader) runs in two copies behind one test of it before
  the loop, the copies' tests decided; the outermost such loop of at most
  64 operations (`-O3` 128), all copies of a function at most its own
  size. The promotion's run-time check, tested in the inner loop's
  preheader, moves before the outer loops (CoreMark's matrix products)
  and LINPACK's `roll` and pivot tests before the row loop. Executed
  instructions (qemu, the bench tests, with the dominating conditions
  above): CoreMark i386 (`--cpu i686+mmx`) -1.0%, x86-64 -1.4%, PowerPC
  -0.9%, RISC-V 64 -0.4%; LINPACK i386 -2.3%, PowerPC +0.7% (a copy's
  unrolled loop keeps its counter); Pentium model clocks (`--cpu
  i586+mmx`) CoreMark -1.7%, LINPACK -1.8%; `.text` +0.9 to 1.7 KB per
  target over the tests, most of it LINPACK's (`tests/opt/unswitch.rv`).
- Loop-invariant code motion in the IR (`-O1` on, after the loop
  passes, when the preheaders exist; Aho, Lam, Sethi and Ullman 2006,
  9.5.2): a pure operation of a loop whose operands are defined outside
  it (or by operations moved before) moves with its constants to the end
  of the preheader, inner loops first so outer loops take it further,
  where it merges with an equal value there. That covers what lies in
  only some paths of the loop (a conditional store's index product, the
  row bases of CoreMark's matrix loops) and what the machine LICM above
  cannot move (non-rematerializable chains). Not moved: divisions (they
  may trap in a loop that runs zero times), vector operations, compares
  only tests use (they fold into the branch), and address sums of a base
  and a displacement the target's address mode takes. Without a register
  pressure limit: a limit at the target's integer registers less the
  values live through the loop measured worse on i386 (CoreMark +1.4%,
  geometric mean +0.4%), a spilled invariant costs a reload, less than
  recomputing it. Executed instructions (qemu, the bench tests, against
  the unswitching above): CoreMark i386 -1.4%, x86-64 -1.2%, PowerPC
  -1.3%, AArch64 -0.9%, RISC-V 64 -1.9%; image i386 -1.3%; LINPACK
  -0.2 to -0.9%; geometric mean over the suites i386 -0.41%, x86-64
  -0.27%, PowerPC -0.33%, AArch64 -0.17%, RISC-V 64 -0.29%, Pentium model
  clocks -0.13%; losses SHA-256 PowerPC +0.5%,
  AArch64 +0.1%; `.text` +0.4 to 0.6 KB per target
  over the tests (`tests/opt/licm.rv`).
- Runtime unrolling (`-O2`, after scalar promotion, `comp/unroll.cc`;
  Davidson and Jinturkar, "Aggressive loop unrolling in a retargetable
  optimizing compiler", CC 1996; LLVM's UnrollRuntimeLoopRemainder with
  its epilog remainder): an innermost loop of unknown trip count without
  calls or vector operations, of at most 16 operations, one latch and one
  exit at its test `i + s < n` (`s` a power of two), runs by four copies
  (two where the copies exceed 64 operations; `--unroll N`, 0 none) while
  whole steps remain, then in a remainder loop. An access whose address
  scales the counter by an invariant (a column, `b[k * n]`) takes a
  pointer of its own per copy, no constant offset from one: the factor is
  halved while those pointers exceed the integer registers the loop
  leaves (its invariants and most values live at once, as for the
  address modes; Davidson and Jinturkar bound unrolling by register
  pressure), and below two the loop stays rolled. CoreMark's matrix
  multiplication on i386 unrolled took 33 instructions per four elements
  with two pointers and the sum spilled, rolled it takes 8 per element
  without setup and remainder (`--cpu i686` 8129 to 7877 million
  instructions; under qemu the coremark test 2.6% fewer on i386, 0.2%
  more on x86-64, where that loop unrolls by two instead of four;
  `tests/opt/unrollregs.rv`). The trip count
  `((n - i0 - 1) >> log2 s) + 1` shifted by log2 of the factor counts
  the unrolled loop with its own counter, so count register targets make
  it a `bdnz`/`ar.lc` loop; without a guard `i0 < n` dominating the loop
  the count is masked by it. Under such a guard the remainder runs the
  trip count mod the factor times, counted by a counter of its own after
  a test of that count (the guard counted loops take), so it is a count
  register loop with pointer induction variables as well (a remainder
  test of `i < n` was folded on the path around the unrolled loop, which
  left the remainder uncounted, indexed addresses each iteration; Cell
  CoreMark 3498 to 3546 with it). Values used after the loop pass through phis of an exit block;
  constants of the body move before the loop (shared by the copies, a
  vector length stays a constant); a phi of equal constants from several
  blocks (a loop entered from two such preheaders) becomes one constant
  in its block, so a shift by it folds again (`shladd`, not a shift by a
  register). Vector loops' scalar remainders are
  left alone. Zen 5, scalar builds, `--unroll 0` to 4: UTF-8 count 3547
  to 4558 MB/s, lead 4898 to 6489, latin1 5650 to 10260, Adler-32 bytes
  5498 to 5662, sums 3382 to 3712, image adds 3838 to 4451, thresh 4854
  to 5589, LINPACK 100 8763 to 9792, 500 9222 to 9945, SciMark sparse
  7102 to 7609, CoreMark unchanged. Cell (`--cpu cell`): UTF-8 count 184
  to 222, latin1 271 to 326, Adler-32 bytes 235 to 375, SciMark LU 264 to
  315, composite 214 to 221; CoreMark 3722 to 3498 (-6%), sparse 239 to
  222 and adds 152 to 146 lose (short inner loops: the trip count, the
  remainder entry and the second loop on every entry).
- Redundant loads (`-O1`, in the fixpoint and after vectorizing): a load
  of the same address, size and lanes as one available on every path to
  it is that load. The available loads and stores are a forward dataflow
  to its fixpoint (Kildall): a block takes what all its visited
  predecessors provide, so a value loaded or stored before a loop that
  does not overwrite it stays available in the loop. A store ends the
  loads it may alias: different stack slots and globals never alias,
  accesses to one at constant offsets only when their bytes overlap,
  nothing writes read-only data, and an address of unknown origin never
  points into a private object, nor into a slot whose address escapes
  only where no path leads to the store (flow sensitive). A call ends all
  but loads of read-only data and of slots private at the call.
- Load PRE (`-O1`, after the last redundant load elimination; Kennedy et
  al., "Partial redundancy elimination in SSA form", TOPLAS 1999; LLVM
  GVN's load PRE): a word or float load at a join, its address from a
  block strictly dominating it and nothing before it in its block that
  may write memory, takes a phi of what each predecessor provides at its
  end (a stored value or an equal load, from the converged dataflow);
  one predecessor that provides none and leads only there loads it at its
  end. Richards' scheduler reloaded the global `tcb` each iteration after
  every path had just stored it (gcc keeps it in a register): e6500
  276.2 to 215.9 ms (gcc 186.8); `std.fmt` and `printf` keep a String's
  or buffer's length across the cold call that empties a full one.
- Scalar replacement of array references across iterations (`-O2`, after
  load PRE; Callahan, Carr and Kennedy, "Improving register allocation
  for subscripted variables", PLDI 1990; Carr and Kennedy, TOPLAS 1994;
  GCC's predictive commoning): in an innermost loop of one latch, word
  and float accesses at `B + m * iv + k` (B invariant, iv a basic
  induction variable of constant step c, the access in a block of every
  iteration, iteration 0 included) form chains of the same bytes
  (`k` congruent modulo `m * c`, `|m * c|` at least the access size). A
  load whose latest earlier access in its chain lies d > 0 iterations
  back takes that access's stored or loaded value through d header phis,
  preloaded in the preheader (between two addresses iteration 0 accesses,
  so no new fault). No calls, volatile or vector stores in the loop; any
  other store must be of a different object (iteration independent alias
  analysis) or, at the chain's base and stride, miss its bytes. The
  carried values per loop are at most a third of the target's integer or
  float registers (i386 x87: 2), generators ranked by loads saved per
  value, stores first. scimark SOR (`Gi[j-1]` from the previous store,
  `Gi[j]` from the previous `Gi[j+1]`, 3 loads per point instead of 5),
  MFLOPS on this host (PIN=6): x86-64 2140 to 4160 scalar, 2136 to 4175
  vector (gcc -O2 4168), composite 6168 to 6559; i386 `--cpu atom` code
  2124 to 4174 scalar, composite 4356 to 4716. linpack, image and
  coremark unchanged within noise (`tests/opt/scalarrepl.rv`). On
  hardware: RISC-V (SpacemiT X100) SOR 741 to 1198 (gcc -O2 1197); the
  Atom 268 to 245 at first, two copies of the carried value on the
  recurrence (x86's two-operand add wrote a new register), 261 since the
  add whose operands both die keeps the loop-carried phi's register. The
  remaining copy rotates `Gi[j]`; unrolling by two would alternate
  registers (future work).
- Escape analysis: a slot or global is private when every value derived
  from its address by adding or subtracting integers free of other
  addresses is only the address of loads and stores into it, or compared,
  and the disambiguation finds the object in each (`addrObject`, also
  through subtractions: a load at `(&q.c as usize - 8 * x) as *i64` read
  `q` unnoticed before, `tests/opt/deadstore.rv`). In a program
  globals are private unless their address escapes somewhere; in an
  object every exported global escapes, other code may take its address.
  The optimizer checks a global's addresses in the function again with its
  slots' before each use of the analysis, since transformations merge
  them: at `-O3` the inlined loops of `tests/vecpair.rv` reached one store
  through a phi of two copies of `&y[o + 3]`, a pointer of unknown object
  to the stale analysis, so a load of `y[5]` after it took the infinity
  stored before the loop (64-bit targets without a vector unit). A
  load of what an available store wrote is the stored value, extended
  like the load.
- Dead stores (`-O1`, once after the last redundant load elimination): a
  store is dead when every path from it overwrites its bytes before
  anything may read them (Muchnick 1997, 18.10; LLVM's
  DeadStoreElimination). A backward dataflow to its greatest fixpoint
  (Kildall) keeps per block the bytes of slots and globals that are
  written before they are read, as ranges per object, intersected over
  the successors (a successor not visited yet holds all bytes). Only
  stores at a constant offset into a slot or global count as writes
  that end bytes, so a 4-byte store does not end an 8-byte one, an
  8-byte store ends a 4-byte one or two of them, and vector and
  volatile stores end nothing. A load reads the bytes it may alias (by
  the disambiguation of redundant loads: its object at a constant
  offset, or all of it; through an address of unknown origin the
  objects other code may reach); a call or system call reads every
  global and every slot whose address escapes on a path to it; a
  volatile access reads its object and what other code may reach; a
  return reads the globals and ends the slots. Debug markers are no
  accesses, so `-g` does not change the result. The zeroing of a
  declaration that an inlined constructor then stores again goes (the
  front end drops such stores only within a block, of equal place and
  size, before inlining): each `printf` call site stored its Sink's
  `buf`, `cap` and, for text before the first conversion, `n` twice.
  `printf("%d\n", x)` costs 234 instead of 257 bytes per call on x86-64
  (RISC-V 64 176 instead of 184, IA-64 384 instead of 400; AArch64 two
  stores fewer, taken up by the alignment of a branch target); the test
  programs' code (`.text` at `-O2`, 124 programs) shrinks by 2.0%
  (x86-64, 828348 to 811747 bytes), 1.0% (AArch64), 1.6% (RISC-V 64) and
  0.9% (IA-64). Of the benchmark kernels, Richards' setup loses the
  zeroing of its tasks, the vtable pointers the derived constructors
  overwrite and the stores of the global `tasklist` the next constructor
  replaces (same speed), the math library's `rv_rempio2` the zeroing of
  its array `tx`; the other kernels are unchanged.
  Stores through any address go the same way, before that dataflow, by a
  search forward from each store: dead when every path writes the same
  address value again (an equal or larger store) before a load that may
  alias it (by addresses and the type rule below), a call, a volatile
  access or a return; a path into the block that defines the address ends
  the search (the value changes there), as do 512 steps. CoreMark's
  `C[i * N + j] = 0` before the promoted sum goes (`tests/opt/tbaa.rv`).
- Type-based alias analysis (`-O2`, `-f[no-]strict-aliasing`; Diwan,
  McKinley and Moss, "Type-based alias analysis", PLDI 1998, the
  TypeDecl level): the front end tags each load and store with the class
  of its source type (the language's aliasing rule below; copies of
  aggregates by the scalar field under each chunk), and where the
  addresses do not decide (different bases, unknown offsets), accesses of
  different classes do not alias, in redundant load elimination, load
  PRE, scalar promotion and its run-time checks, scalar replacement and
  the dead stores above. An access available in another class than a
  later load's stands only for loads of its class or of any. CoreMark's
  matrix products and matrix-vector product (`*i32` results over `*i16`
  inputs) promote their sums in place, without run-time checks and loop
  copies (Lu and Cooper, PLDI 1997). The runtime unrolling's guard
  (`i0 < n` on entry, so the remainder counts `tc & (K - 1)`) is now also
  found across an outer loop's header entered from its test, and
  remainder loops (fewer than K iterations) are no longer aligned or
  placed for fetch, so the padding before them is not run. Executed
  instructions (qemu, against the LICM above): CoreMark i386 -1.0%,
  x86-64 -0.8%, PowerPC -0.4%, AArch64 -0.8%, RISC-V 64 -0.4%, Pentium
  model clocks -0.3%; LINPACK PowerPC -2.1%, RISC-V 64 -2.4%, x86-64
  +0.7% (a vector remainder's alignment padding now runs); geometric mean
  i386 -0.15%, x86-64 -0.04%, PowerPC -0.27%, AArch64 -0.16%, RISC-V 64
  -0.35%, Pentium -0.07%; `.text` -1.4 to -2.6 KB per target over the
  tests. `tests/loopversion.rv` stores `*i32` over `*i16` on purpose and
  is compiled with `-fno-strict-aliasing`.
- Stack slots to values (`-O1`): a slot only loaded and stored at its own
  address, in one size and kind of value, so its address does not escape
  (after inlining, locals passed by pointer to inlined functions), becomes
  an SSA value: the stores define it, the SSA repair joins them with phis.
  Its variable is then described by debug markers at the stores. A slot
  that is only written (nothing reads it, its address does not escape)
  loses its stores. Both slots shrink to nothing in the frame. Before,
  scalar replacement of aggregates (LLVM's SROA) gives a slot accessed only
  at its address plus constants, one size per offset and no accesses
  overlapping in part, a slot per field (a struct an inlined function took
  the address of); a store of an integer constant over whole fields, as
  the zeroing of a declaration, becomes one per field. The struct's debug
  variable is then unavailable.
- Stack slot coloring (`-O1`, as LLVM's StackColoring, the interference
  graph of Chaitin et al., "Register allocation via coloring", 1981):
  slots whose lifetimes do not overlap share memory. Lowering marks where
  a slot's variable goes out of scope (`SlotEnd`): a block's variables at
  its end, at `break` and `continue`, a statement's temporaries at the
  statement's end (C11 6.2.4); the inliner ends a callee's slots at each
  of its returns. After the last pass that moves code (before the block
  layout), a slot is live from every use of its address (through address
  arithmetic: a load, store, call or other effect) forward to such an end,
  a dataflow over the CFG; a slot whose address only loads and stores use
  is live only where another use follows (a backward dataflow), so it needs
  no ends. Slots live at one point interfere; greedily, the largest first,
  each slot joins the first color of slots it does not interfere with
  (the strictest alignment of them), and a slot nothing uses gets no
  memory. The ends are no uses (cleanup drops those of a slot without
  address uses, inlining costs skip them); a block of only ends and a jump
  is bypassed by the predecessors without other successors, which take its
  ends; one with others keeps the block on its edge until the coloring,
  which bypasses it then (but into phis: it is the edge's split), as an end left out kept its
  slots live to the function's end on that path: the frame depended on the
  CFG's shape (SciMark's `main` took 1336 or 1624 bytes on x86-64 with
  `FFT_N` or `2 * FFT_SIZE` at the calls, now 456 either way; over the
  tests and kernel suites at `-O2` the frames of 151 functions on x86-64
  and 152 on `ppc` shrink, none grows, in sum by 12%, and `.text` by 21080
  and 940 bytes, no object grows; `tests/opt/slotedge.rv`). Three inlined calls
  of a function with a `[32]u64` buffer whose address escapes to `write`
  took 776 bytes of frame on x86-64, now 264 (`tests/opt/slots.rv`;
  `tests/slots.rv` checks values across nested scopes, loops with `break`
  and `continue`, inlined calls and temporaries). Of the 135 test programs
  at `-O2`, the frames of 49 (x86-64), 36 (AArch64) and 23 (RISC-V 64)
  shrink, none grows; `.text` shrinks by 4672 bytes on x86-64 (shorter
  displacements) and 32 on AArch64, none grows. The register allocator's
  spill slots stay one per spilled value: a variable's debug location in a
  spill slot holds beyond the value's live range, until its next marker.
- A sign-extending load whose users read no more than the loaded bits
  zero extends instead, the plain form on every target (`movl` instead of
  `movslq`, `lhz` instead of `lha`). An extension of a load that already
  extends from no more bits is the load itself (an argument extended by
  the callee, after inlining, or a forwarded store); such loads keep their
  extension until it is gone. A load whose users read fewer of its bytes,
  among them a mask or zero extension that keeps all of those, reads only
  them (the low end: at the start little endian, the end big endian; as
  LLVM's `ReduceLoadWidth`), so the mask or extension goes: CoreMark's
  list search on `data16 & 0xff` is `movzbl` instead of `movzwl` and `and
  $0xff` (i386 57 million instructions less); other loads keep their
  width, so a narrower mask stays one x86 `and` of memory (Richards'
  `andl $0xfffb`, narrowed a load, `and` and store: 0.4% more). Then loops are
  vectorized (below), redundant loads are removed again, and byte accesses
  combine (below). The default is still `-O0`.
- Early exit vectorization (`-O2`, `comp/vectorize.cc`, units with lane
  compares `VC_CMP`: SSE2 to AVX-512, NEON, SVE and RVV): a search loop, a chain of
  blocks that each leave the loop on a condition, with loads of
  `base + i * S`, lane operations, equality compares and bounds `i < n`
  (`while a[i] != 0 && a[i] == b[i] { i += 1 }`), gets a vector loop ahead
  of it. It continues while every lane of every condition continues
  (lane masks, `VAll`); at a lane that stops, the original loop runs from
  that lane's index (`VFirst`) and leaves; where a vector is not safe it
  runs one iteration and returns. The original loop runs the first
  iteration, so every load of the previous index has happened; a vector is
  only loaded within the page of that element (4 KiB, the smallest page of
  every target), so it never faults where the scalar loop would not.
  Fixed width units peel for alignment as GCC does: the first array the
  scalar loop surely loads at the next index (before any lane condition)
  is read by aligned vectors, which never cross a page, in a loop without
  its page check; a page-checked vector ahead of that loop continues at the
  next aligned index (at least one element on, the lanes already tested
  again), so short runs still take one vector and arrays whose elements
  are not aligned stay in the page-checked loop.
  Units with partial vectors and first-faulting loads (SVE `ldff1`, RVV
  `vle*ff.v`) load
  the lanes below the bound (`VLen`), first-faulting (only the first lane
  faults, the others end the vector instead), and work on the lanes all
  loads read (`VLoaded`): only the first lane must be safe, so only loads
  behind an earlier condition check its page (the first block's loads are
  what the scalar loop reads next), and the vector length is the unit's.
  Their vector attempts cost more than the instructions say (the words
  from lanes, `VLoaded`, `VAll` and `VFirst`, wait for the vector unit:
  `VecUnit::xfer`), so the scalar loop runs first, as in the ski rental
  problem (Karlin, Manasse, Rudolph and Sleator, "Competitive snoopy
  caching", 1988): `kc` scalar steps from the preheader, as many as cost
  what one attempt does (the vector blocks' instructions, each word from
  lanes at `xfer`, over the chain's; of an aligned and an unaligned loop
  the unaligned one's), in a copy of the scalar chain that is a loop of
  its own (the probe): only its latch compares with `lim`, and where it
  would leave, the original step at that index does instead. The scalar
  loop itself keeps no `lim`; after a vector's exit or a failed check the
  vector is tried again after one step. On the SpacemiT X100 (RVV `xfer`
  32, measured: 18 steps) UTF-8 validation of mixed text (ASCII runs of
  a few bytes) went from 144 to 211 MB/s (scalar code 220, the attempt
  after every step before), ASCII text unchanged at 3516. Fixed units
  probe where the CPU model prices the words from lanes
  (`CpuModel::vecXfer`, which sets `xfer`): on the Atom a word from
  lanes ends in `bsf`, 16 cycles (Agner Fog's instruction tables), and
  valid-m on the Z550 went from 59.4 to 62.5 MB/s (i386 `--cpu atom`;
  the build without vectors 70.5), ASCII text unchanged; units without
  a price (x86-64 by default, NEON, VIS, AltiVec) keep their code. With
  ASCII runs of about three bytes the probe (`kc` 7) takes them: the
  vector code has 6% of the cycles, the probe 20% (its bound and n, n
  reloaded from the stack on i386), the multibyte decoding 59%. Measured
  and not taken: the probe's lim in the scalar loop itself (57.2), an
  exit block per exit of the probe (unchanged).
  A compare that only `VAll` and `VFirst` take (also through a `not`)
  is not turned into a vector mask on units with predicates or mask
  registers: each compares again into them (AVX-512 `k2` and `kortest`,
  SVE `cmpne`/`cmpeq` into `p1` and `b.none`, RVV `vmsne`/`vmseq` into
  `v0` and `vcpop.m`).
  `tests/vsearch.rv` places strings right before a page without access.
  On 1000-byte strings `strlen` and `strcmp` run 7.3 times (SSE2),
  13.4 times (AVX2) and 17.3 times (AVX-512) faster than the scalar loops; on a Cortex-A720
  (SVE at 128 bits) 3.9 times (NEON) and 4.4 times (SVE). A loop whose arrays a
  store narrower than a vector wrote among the 256 instructions before it
  (on its dominator path) stays scalar: that data is likely still in the
  store buffer, and a vector load spanning several such stores cannot
  take it from there but waits for them.
- Vector code ends before calls and returns of a function with vectors:
  x86 `vzeroupper` after `ymm`/`zmm` (no transition penalty for the SSE
  code after it); `emms`/`femms` after `mm` registers (the x87 state the
  ABI expects) where the MMX code ends (`X86::placeEmms`, the i386
  extensions below). Vector values are never live across a call, so none is
  lost; ending it after each loop would clear the splats of an inner loop
  that outer code keeps. Within a function, scalar SSE after vector code
  would still merge the dirty upper halves (a legacy-SSE daxpy loop took
  3.4x the time on Zen 5; LINPACK's unrolled `daxpy_ur`, after a vector
  loop's splat, ran at 2600 instead of 8200 MFLOPS): with AVX enabled,
  every SSE instruction is VEX-encoded (`vaddsd`, `vmovsd`, `vmovd`, ...,
  the 2-byte prefix where it suffices; the 128-bit vector helpers too, by
  the emitter), as GCC and LLVM do.
- Vector values stay in their block in CSE and load reuse: they have no
  spill slots, and the vectorizer counts their registers per block.
- Vector values may cross blocks: every backend copies them for phis
  (`movdqa`, `orr`, `vmv<n>r.v` of the whole register group, `vor`).
  Rotation shares the header's operations on invariants instead of
  copying them, the guard dominates the loop.
- Loop vectorizer (`-O2`, `comp/vectorize.cc`): an element-wise loop
  `while i < n { ... c[i] = f(a[i], b[i]) ...; i += 1 }` becomes a vector
  loop. Its body is one block, or several without cycles (predicated,
  below), of loads and stores (8 to 64-bit integers, or one of `f32` and
  `f64`), lane operations, branches and the increment, without calls;
  values carried between iterations only as reductions (below). The IR has vector types and `VLen`, `VLoad`,
  `VStore`, `VSplat`, `VRed`, `VIota`. Lane
  operations are the scalar operations with a vector type. A target
  describes its vector unit (`VecUnit`): the width (fixed, or scalable for
  RVV and SVE), whether a last partial vector exists, the registers, the
  alignment needed and the lane operations per lane type.
  - Every vector loop is rotated: a test before it, one conditional
    branch at the end of its body.
  - Every loop of a function is a candidate, in the form of LLVM's
    LoopSimplify: a header entered from several blocks (the two exits of
    a search loop before it) gets one preheader for those edges, phis
    there merging the values that differ, and so does a header entered
    from a block of a loop that does not contain it (the header of the
    loop before, which leaves directly into this one; natural loops of
    the back edges by dominators), so code placed before the loop runs
    once, not in the other loop. A header of a loop around it stays the
    preheader (rotation moves its invariants out). Units with partial
    vectors leave into an exit block of their own (the header its only
    predecessor, no phis), where the reductions' results meet; the exit of
    fixed width loops is untouched, so phis there no longer matter. Until
    then only the last of several loops in sequence vectorized: a loop
    left into the next one's header, whose phis kept it scalar, and a
    header with three predecessors was not a loop. Over the test programs
    and suites (the sources' own functions, `-O2`) the vectorized
    element-wise loops grew from 170 to 192 on x86-64 (171 to 193 with
    AVX2), 193 to 215 on arm64 and 203 to 228 on rv64 with V (blocks
    with vector accesses 509 to 556, 505 to 550, 560 to 607, 290 to 314),
    search loops stay 48; `tests/opt/vmulti.rv` 7 to 14. Of the benchmark
    suites only LINPACK (`dgefa`'s scaling of the multipliers, `matgen`'s
    zeroing of `b`) and SciMark (`array2d_copy`'s remainder loop, in the
    LU kernel) compile to other code, their times within the noise of the
    loaded Ryzen (7 alternating runs, identical scalar builds varying by
    5%): LINPACK AVX2 100 x 100
    16576-17497 MFLOPS before, 16696-17475 after, SSE2 12587-13119 and
    12739-13343, SciMark LU AVX2 18523-19254 and 19042-19502 (3 runs).
  - Units with partial vectors strip-mine:
    `while i < n { vl = VLen(n - i); ...; i += vl }`, with no scalar
    remainder. Where `VLen` is exactly `min(rem, lanes)` (SVE `whilelt`),
    the step is the whole vector's lanes (`VLanes`, `cntb`): the index
    does not wait for the predicate of the previous step.
  - Fixed width units run four full vectors per step while they fit,
    then one, then the original loop for the remainder. The copies are
    emitted one after another (the register need stays that of one) and
    reach their elements through displacements. Where the registers
    allow, the copies interleave by four or two (LLVM's interleave count
    by register pressure): copy j adds to accumulator j mod c of each
    reduction (the others start from the identity, combined pairwise after
    the loop; integer reductions only, so the order is exact), and the
    induction variables of copy j are `cur + j * step` (j < c) or c steps
    after copy j - c, not one chain through all four copies.
  - Integer loops take the narrowest lanes, at least as wide as their
    widest access, that compute every value as the scalar code does. An
    interval analysis of the body's words decides it: sums, products,
    logic and left shifts are exact modulo the lane width, right shifts
    need operands that fit in it (before, `(a as u32 * b as u32) >> 8` of
    16-bit `a` and `b` ran in 16-bit lanes and lost the product's high
    half). `blend`'s `(t + (t >> 8)) >> 8` of
    bytes takes 32-bit lanes, `planar_gray`'s sum of three products 16-bit
    ones. On units with `VC_WIDEN` narrower loads extend into the lanes
    and narrower stores truncate. x86: `pmovzx`/`pmovsx` from SSE4.1 on,
    unpacking with zeros or the sign on SSE2; stores through packs with
    signed saturation of lanes sign-extended from their low bits, or
    AVX-512's `vpmov`, masked in the partial vector. NEON: `ldr` of the
    narrow bytes, `ushll`/`sshll #0` a width at a time, `xtn` and `str`;
    32-bit ARM NEON: `vld1.8 {d}` or `vld1.32 {d[0]}`, `vmovl.u`/`vmovl.s`
    a width at a time, `vmovn.i16`/`vmovn.i32` and `vst1`.
    SVE: `ld1b {z.s}` to `ld1sw {z.d}` and `st1b {z.s}` to `st1w {z.d}`
    directly. RVV: `vle8` under the lanes' SEW (a fractional EMUL), then
    `vzext`/`vsext.vf2` to `vf8` (an early def: the wider destination
    may not overlap its source); stores by `vnsrl.wi` under vtypes of half
    the SEW and LMUL (`vsetvli x0, x0` keeps vl), the lanes' vtype after. Extensions narrower
    than the lanes become a mask or two shifts, products by powers of two
    (the constant on either side) shifts.
  - `f16` (`IT_VF16` lanes, `VC_HALF`): a loop whose float accesses are
    all `f16` takes `f16` lanes where the unit has their arithmetic
    (RVV Zvfh, `--cpu +zvfh`: the `f32` instructions under SEW 16;
    NEON with `fp16`: the FP16 forms `fadd`, `fsub`, `fmul`, `fdiv`,
    `fmla`, `fneg` `.8h`, `dup .h`; SVE: its `.h` forms), else `f32` lanes
    with the `f16` elements converted by the accesses (`VC_HALF`) where
    the values only convert (`x as f32`, `s as f16`, copies): x86-64 F16C
    `vcvtph2ps` from and `vcvtps2ph` to memory (VEX.128/256, EVEX.512
    under k1 in the partial vector; SDM vol. 2), NEON `ldr d` and `fcvtl
    .4s` / `fcvtn .4h` and `str d` (ARMv8.0), RVV Zvfhmin (RVA23U64)
    `vle16` and `vfwcvt.f.f.v` / `vfncvt.f.f.w` and `vse16` under SEW 16
    and half the LMUL. `f16` arithmetic without `f16` lanes stays scalar
    (each operation rounds to `f16`).
  - Compares are lane masks (all ones or zero): equality (`VC_CMP`) and
    signed less-than (`VC_LT`) from the unit, `!=` and `<=` through not
    and swapped operands, unsigned ones as signed with the sign bits
    flipped (an `xor` of a splat) unless both values fit below them. The
    interval analysis checks that the operands fit the lanes (a 32-bit
    compare: values that fit in 32 bits). A select is `e ^ ((t ^ e) & m)`,
    an `and` (`pandn` on x86) when one side is 0, the mask itself for all
    ones and 0; a compare used as a value is the negated mask (0 or 1).
    Units: x86 `pcmpgt` (`pcmpgtq` from AVX2, AVX-512 through `k2`),
    NEON `cmgt` (32-bit ARM `vcgt.s`), SVE `cmpgt` into a predicate, RVV `vmslt.vv` and
    `vmerge`.
  - Float lanes (so far 3DNow!'s, see the x86 units): compares are masks
    of the float lanes where the unit says so for that lane type (`VC_CMP`
    `==`, `VC_LT` `<` and `<=`, `!=` as not `==`, `VC_LOGIC` their bit
    operations), for branches only (a float compare used as 0 or 1 keeps
    the loop scalar); predicated bodies and their phis then select float
    values as integer ones. `FMin` and `FMax` (`VC_FMIN`) are lane
    operations, and a select `p < q ? p : q` of a mask `p < q` is
    `FMin(p, q)`, `p < q ? q : p` `FMax(q, p)`: their definitions, so
    `min()` on targets that branch for it (i386's x87) and `x < 0.0 ? 0.0
    : x` become them. Conversions (`VC_CVT`): a float loop may access
    integers of its lanes' width (mixed loops, without masks, counter
    lanes, structures or realignment), held in integer lanes beside the
    float ones, with `IToF` of values the unit converts correctly
    (`VecUnit::cvtBits` signed bits by the interval analysis, or the
    signed word itself) and `FToI` (signed, words of the lanes' width:
    out-of-range results are target-specific, so lanes follow the unit).
    A right shift by `c` of an unknown word has `W - c` signed bits.
  - Bodies with branches are predicated (Allen, Kennedy, Porterfield and
    Warren, "Conversion of control dependence to data dependence", POPL
    1983; block predicates as in Park and Schlansker, "On predicated
    execution", HP Labs 1991; LLVM's VPlan today): the blocks from the
    header's successor to the latch, at most 16, without cycles or other
    exits, run for all lanes in reverse postorder, while the original
    loop stays as it was (the remainder, and the loop where checks fail).
    A block every path passes (a cut: without it the entry does not reach
    the latch) has no mask, the others the OR of their incoming edges'
    masks, an edge's mask its block's AND the branch condition's mask (a
    compare's, or a value's nonzero lanes, with the exactness rules of
    compares) or its complement, a switch's edges the equality masks of
    its cases and the default where none holds. Phis of joins become
    selects by their edges' masks (a chain for more edges), their interval
    the union of their operands'. Operations under a mask are lane
    operations, none traps. A load under a mask needs its location (array,
    index term, displacement and size, or interleaved group) accessed on
    every path; a location stored under a mask needs a store on every path
    and no load of it: the values each lane's path stored last (selects by
    the stores' block masks) are stored once, at the last store. Other
    loads and stores keep the loop scalar (masked loads and stores of
    AVX-512, SVE and RVV are a later extension). Reductions may update on
    some paths only, through phis, selects (the scalar if-conversion's) and
    extensions of one kind: each node of the chain carries what its paths
    added, the identity (0, all ones for `&`) on the lanes that did not
    update, and the root adds it to the accumulator (`tests/opt/vbranch.rv`).
    A switch in the body gives joins of more edges. On x86 the eight
    vector registers of the budget then (`xmm6` to `xmm13`) kept larger predicated bodies
    scalar below AVX-512. Blocks with vector accesses across the test
    programs and suites (`--dump-ir`): x86-64 AVX2 2749 before, 2772 after;
    arm64 2792, 2831 (`vselect`'s `pick`, `narrowacc`'s `count`, loops of
    `viota`'s and `widen`'s `main`, the kernels of `vbranch`); the image
    and UTF-8 suites compile to the same code as before.
  - Reductions: a header phi `r = r op x` (`+`, `-`, `^`, `|`, `&`, maybe
    under an extension) that feeds nothing else in the loop. Sums take
    lanes of the word, or at least of their extension or of the low bits
    their users read (the optimizer's demanded bits, `Inst::lowBits`; the
    scalar result is modulo those), logic operations values that fit, an
    `&` in narrower lanes also its initial value (lanes that never update
    hold the identity of their width only; before, `u32 m = ~0; m &= x`
    of 16-bit `x` returned `0xffff` for an empty loop). Fixed width units
    accumulate in lanes from the identity and combine them after the loop
    through a stack slot (AVX-512 then finishes with the scalar loop, not
    a masked vector); scalable units add a reduction of each vector to
    the word (`VRed`: SVE `uaddv`, `eorv`, `orv`, `andv`; RVV `vredsum`
    and friends onto the identity in element 0), and a phi past the loop
    takes the result. Float sums (`f32`, `f64`: `+`, `-` of terms, also
    multiply-adds contracted afterwards) vectorize only where they may be
    reassociated (`-fassociative-math`, from `-O3` on; LLVM's reassoc
    reductions): fixed width units accumulate partial sums in lanes from
    `+0.0` (the four interleaved copies in four accumulators), scalable
    units over whole vectors, then add the lanes to the sum once
    (`VRed` of floats: RVV `vfredusum.vs`, SVE `faddv`; of fixed width
    units with `VC_RED` on their float lanes, 3DNow!'s `pfacc`, else
    through a stack slot) and each partial vector after it. Units whose float lanes only take inner products
    (`VC_DOT`, `VDot(a, b)` the sum of the lanes' products in any order,
    possibly approximate) vectorize sums of adds in loops without stores:
    each vector's `VDot` (of a product term's operands, of other terms with
    a splat of 1) goes onto a scalar accumulator, the products are no
    vectors. Otherwise they stay scalar. Ordered sums of each
    vector onto the sum (RVV `vfredosum.vs`, SVE `fadda`) were measured
    and dropped: the `f16` matrix-vector product of `lib/nn16.rv` on the
    SpacemiT X100 1428 MFLOPS scalar, 1112 with `vfredosum` (its latency
    grows with the lanes); reassociated 5621.
  - Narrow sums (LLVM LoopVectorize's VF from the narrowest type, with
    the wider accumulator split off): a sum whose terms are nonnegative
    and bounded (their intervals) may take lanes narrower than its result
    on fixed width units. The lanes stay exact for `(2^bits - 1) / (sum of
    the terms' maxima)` vector steps per accumulator (at least four); a
    counter in each vector loop adds every accumulator's lanes to a word
    (through the stack slot) when they are used up, and the exits do the
    same, so `c += ((p[i] & 0xc0) != 0x80) as isize` compares 16 bytes per
    SSE2/NEON vector (`pcmpeqb`, `cmeq .16b`) and subtracts the mask,
    flushing every 255 steps, where it took `i64` lanes before (two bytes
    per vector, each widened). Wider operations of the other values still
    split through the four copies of a step and widening loads and
    truncating stores (no register widen or narrow ops yet). Scalable
    units (sums only) run such a loop of whole vectors first, `VLen` of
    2^17 lanes (RVV 1.0 6.3: an AVL of at least twice VLMAX gives VLMAX;
    SVE `ptrue`), so every lane of the accumulators stays defined, then the
    partial vectors; the flushes and the partial vectors reduce exactly
    (`VRed` aux 1: the lanes zero-extended into the word): SVE `uaddv`
    as before, RVV `vwredsumu.vs` (14.2: a 2 * SEW sum, exact for the at
    most 2^15 16-bit lanes of VLEN 65536), bytes first as 16-bit lanes of
    their pairs' sums after a tail-undisturbed copy zeroed the lanes past
    `vl`, `vl` and `vtype` restored after (`csrr vl`, `vsetvli x0`).
    Before, RVV took 64-bit lanes and a `vredsum`, `vmv.x.s` and add per
    vector: the UTF-8 character count on the SpacemiT X100 ran at 400
    MB/s against 1030 scalar, now 3668 (`tests/opt/vnarrow.rv`).
  - Cost model (as LLVM LoopVectorize's: `VectorCost(VF) / VF` against
    the scalar cost, runtime checks against small trip counts): every
    operation costs one, an access narrower than the lanes one more per
    halving, compares, selects and join phis two (their masks), address
    arithmetic one per vector step. A loop whose vector step is not
    cheaper than its lanes' scalar iterations stays scalar; a trip count
    the intervals bound below 64 vectors also weighs the setup (the two
    fixed width loop guards, six per overlap check, the splats) and the
    scalar remainder. Intervals know remainders by constants and their
    expansion `a - ((a + t) & -2^k)`, so LINPACK's unrolled prologues
    (`n % 4`, at most three iterations) stay scalar; on i386 a vector loop
    anywhere in a function also moves its scalar floats to the x87, which
    made `daxpy_ur`'s unrolled main loop x87 code (Atom model on this
    host: 100-u 2479 to 7533 MFLOPS, scalar 7650). Scalable units also
    count the `VLen` of each step and, for reductions not kept in lanes,
    three per vector (`VRed`, the move to a word, the add).
  - Loops unrolled by hand (`comp/reroll.cc`, LLVM's LoopReroll; the
    copies matched operation by operation as the isomorphic packs of
    Larsen and Amarasinghe, "Exploiting superword level parallelism with
    multimedia instruction sets", PLDI 2000): `while i < n { body(i);
    body(i + 1); ... body(i + K - 1); i += K }` of K isomorphic copies
    gets a rolled copy `while i < n' { body(i); i += 1 }` ahead of it for
    the vectorizer, and goes again where that copy does not vectorize.
    A value belongs to the copy of its operands (`i + j`: copy j), the
    copies' memory accesses stand in copy order, values used by all
    copies are invariants; a reduction chained through the copies
    (`s = s + x[i] * y[i] + x[i + 1] * y[i + 1] ...`) keeps its order in
    the rolled loop, so only its vectorization reassociates (`-O3`,
    `-fassociative-math`). `n' = i0 + K * ceil((n - i0) / K)` runs the
    original's whole steps (a last one that runs past `n` included); a
    guard takes the original where `i0 >= n` or `n'` would wrap. The
    cost model weighs the vector step against the unrolled one (its loop
    overhead once per K elements). Re-rolling over SLP packing because
    the rolled loop gets everything the loop vectorizer has (partial
    vectors, the alignment peel, overlap checks, interleaving) and SLP of
    a K-copy body would give vectors of K lanes only. LINPACK's
    `daxpy_ur`, `dscal_ur` and `ddot_ur` vectorize (x86-64, AArch64,
    RVV; SciMark's `array2d_copy` by 4 too); bodies whose copies differ,
    run out of order (the loads of both before the stores) or read each
    other stay scalar (`tests/opt/reroll.rv`).
  - The counter as a lane value (`c[i] = i * 3 + a[i]`, Adler-32's
    `w += (m - k) * p[i + k]`): lane j of the vector of elements
    `i..` holds `i + j`, modulo the lane width like every lane value.
    Its interval for right shifts and compares is `i0 <= i < n` from
    those of the first index and the bound (unsigned bounds: when `n`
    is known nonnegative), unknown otherwise. Fixed width units reduce
    the strength of what is affine in the counter, `a * i + b` (`a` a
    constant; sums, differences, negations, constant products, left
    shifts) as in Allen, Cocke and Kennedy, "Reduction of operator
    strength" (1981): the values other lane operations, stores or
    reductions use become vector induction variables, one register each
    and one splat of `a * lanes` per coefficient, stepped by a vector add
    per copy. Their first vector comes from the counter's `i0 + j`, the
    constants `j` stored to a stack slot (word stores after
    `combineConstStores`) and loaded once, plus a splat of `i0`; the
    four copies of a step add the splat one after another. Scalable
    units (`VC_IOTA`) take `VIota(i, vl)` per step: SVE `index z.T,
    xi, #1`, RVV `vid.v` and `vadd.vx` under the step's `vl`, so no splat
    or `vsetvli` enters the strip-mined loop and a `vl` below VLMAX before
    the last strip changes nothing; the increment `i + 1` as a value is
    its sum with a splat of 1.
  - Addresses index the counter plus constants and at most one invariant
    term in any association (`p[i + k]` of a loop over `k`, `x - 1`, the
    increment `x + 1`; constants become a displacement, the invariant
    term `base + (i << size)` is added once before the loop, and arrays
    count as the same only with the same base and term); invariant
    arithmetic of the header, a bound like `w - 1`, moves to the
    preheader.
  - Interleaved accesses (Nuzman, Rosen and Zaks, "Auto-vectorization of
    interleaved data for SIMD", PLDI 2006): addresses `base + i * st *
    size + c`, an index of sums, constant products and shifts of the
    counter with a stride of 2 to 8 elements (no invariant term yet; the
    counter may be a lane value beside them), form groups per array from
    their lowest offset on, one structure per lane. A group is loaded
    once per vector at its first member and stored at its last; a store
    group writes every field once (gaps keep the loop scalar). Units with
    structure loads and stores (`VecUnit::seg`; `VLoad` and `VStore` of
    `imm` fields, `VField` takes one) use them: NEON `ld2` to `ld4` and
    `st2` to `st4` in `v28` to `v31` (structure by structure into lanes
    where a field's vector has less than 8 bytes), extended by `ushll` or
    narrowed by `xtn`; SVE `ld2b` to `ld4d` and `st2b` to `st4d`, fields
    narrower than the lanes under `p1` of the same count, then
    `uunpklo`/`sunpklo` or `uzp1`; RVV a strided `vlse` or `vsse` per
    field it uses. The other units load a structure of 2, 4 or 8 bytes
    packed in each lane (a widening load where narrower) and take its
    fields apart by shifts and masks (signed ones shifted up and
    arithmetically back), stores put them together by masks, shifts and
    `or`; the byte order places the fields. A group that reads a gap at its
    end (RGBA without alpha) leaves the last element to the scalar loop,
    the vector reading up to the next structure; RVV reads only the
    fields used. Other structures (strides of 3, 5 or 6 elements, any whose
    packing does not fit) are permuted on units with a byte permute (`VecUnit::perm`, the
    block size it permutes in; the 128-bit inserts and in-lane shuffles
    of AoS to SoA in Intel's optimization manual, generalized): the
    vector is split into blocks of `perm` bytes, block j holding the lanes
    j * B to j * B + B - 1 (B = perm / lane size); the structures of a
    block span a window of B structures, read by ceil(window / perm)
    source vectors whose block j is loaded at `j * window` (`VLoad` aux 4,
    the last source ending at the window's end); each field is one
    `VPerm` per source with a constant control (bytes outside the field
    zero, or'ed together), signed fields placed at the lane's top and
    shifted back. Stores build each piece of the window by `VPerm`s of
    all fields or'ed together and write its blocks (`VStore` aux 4, fewer
    bytes where the window is shorter: `permPart`). The controls are
    read-only data (`.LvpermN`, deduplicated in the module) and count as
    registers unless the unit reads them from memory (`permMem`), the
    permutes count in the cost. The loads read past the last structure:
    the elements of a window beyond it run in the scalar loop (no masked
    partial step). x86 SSSE3 to AVX2: `pshufb` with the control from
    memory, blocks by `movdqu`, `vbroadcasti128` and `vinserti128`,
    stores by `vextracti128` (partial blocks by `movq`/`movd` pieces);
    AVX-512 (BW) `vpshufb` on zmm, `vbroadcasti32x4`/`vinserti32x4`
    (rivr's AVX-512 level has no VBMI, so no `vpermt2b`; no partial
    blocks); POWER8 VSX `vperm` of the source and zero (little endian
    with the operands swapped and the control complemented once at its
    load), partial blocks by `mfvsrd` pieces. SSE2, MMX, AltiVec without
    VSX and the other units keep such groups scalar; NEON and SVE keep
    `ld3`, RVV its strided loads. `rgb_ycbcr` vectorizes so on AVX-512, AVX2 and POWER8
    (before, their budgets of 8 and 16 kept it scalar: its
    nine constants alone exceeded them); AVX2 880 to 2886 Mpixel/s.
  - Rotates the unit lacks become shifts and `or`; operations a unit lacks
    otherwise keep the loop scalar.
  - Units that need aligned accesses (AltiVec) and CPU models whose
    unaligned vector moves are slow (`vecAlign` of the model table: the
    Atom, where a daxpy loop takes 18.2 cycles per element with `movdqu`,
    10.6 with `movapd` and 13.6 scalar on a Z550) peel for alignment (Bik,
    Girkar, Grey and Tian, "Automatic intra-register vectorization for
    the Intel architecture", IJPP 2002; GCC and LLVM): when the arrays'
    addresses are congruent modulo the alignment at the start (Larsen,
    Witchel and Amarasinghe, "Increasing and detecting memory address
    congruence", PACT 2002) and advance by the same bytes, the scalar loop
    runs until the first array is aligned, its header then enters the
    vector loops while a full vector is left; the vector accesses carry
    the alignment (VLoad/VStore aux 2: x86 `movdqa`, SSE `movaps`).
    Two checked accesses of one array a distance apart that is no multiple
    of the alignment (a stencil's `x - 1`, `x`, `x + 1` of narrower
    elements, which realignment does not cover) would never pass the
    checks: such loops stay scalar instead of paying for checks and code
    that never runs (measured on the Cell: the 3x3 blur 83 Mpixel/s
    scalar, 44 with those checks; Sobel 51 and 35).
    On AltiVec, loads of arrays that are not congruent are realigned
    (Eichenberger, Wu and O'Brien, "Vectorization for SIMD architectures
    with alignment constraints", PLDI 2004; GCC's explicit realignment,
    Motorola's AltiVec PEM `lvsl`/`lvsr` and `vperm`): the scalar loop
    peels a stored array to alignment (the first array without stores),
    and a second copy of the vector loops, entered when only loads are not
    congruent, reads each such load as `vperm` of two aligned `lvx`
    (VLoad aux 3) by a control from `lvsr` of the negated address (`lvsl`
    and swapped operands on little endian; VAlignCtl, VRealign), made once
    before the loops. The `lvx` of a vector's last byte is the next
    vector's first (carried in a phi, one `lvx` per vector and one before
    each loop where it runs), so an aligned address takes the whole second
    vector and no block past an array's last byte is read; stores stay
    aligned and never touch bytes outside their array. Two registers per
    stream count against the unit's; streams beyond them load both aligned
    vectors each step (no carried vector, one register), and loads that
    still do not fit need congruence like other accesses, so a stencil's
    `x - 1`, `x`, `x + 1` then keeps the scalar loop. Narrower elements
    widened into the lanes (bytes into 16-bit lanes) are realigned too
    (VecUnit::unpack): in the loop of four vectors per step a stream reads
    a whole vector of them per `lanes / elements` steps, and each step
    takes its part by `VUnpack` (`vmrghb`/`vmrglb` with zero, `vupkhsb`/
    `vupklsb` signed; as gcc's `-O3` code for these loops); the loop of one vector per step
    reads them misaligned (two `lvx` and a `vperm` each). The AltiVec budget
    is 28 of the 30 vector registers v2..v31 (v20..v31 callee saved, `stvx`
    and `lvx` in the prologue and epilogue); vector registers spill to
    16-byte stack slots on PowerPC. On the G5 the 3x3 blur rose from 136
    (scalar, its rows never congruent) to 619 Mpixel/s and Sobel from 76 to
    516 (gcc 16.1 `-O3 -mcpu=970` 790 and 603), planar-y 812 to 916,
    blend 299 to 391, Adler-32's sums 831 to 927 MB/s. Other stores not
    congruent keep the scalar loop. A CPU model only prefers alignment, so there a second copy of the vector
    loops with unaligned accesses runs instead, entered when the
    congruence check fails and the overlap checks pass; loops without a
    full-width access to align (bytes widened to 16-bit lanes, as image
    rows) are not peeled at all. On the Atom Z550 the image kernel
    `blur` (rows not congruent) ran 32 Mpixel/s with peeling and the
    scalar loop, 201 with unaligned vectors, 36 scalar. Other x86
    models keep unaligned accesses without peeling: a build that peels for
    every x86 model gains up to 10% on the Zen 5 (LINPACK, SSE2) but loses
    up to 94% where rows are not congruent (image blur3x3 SSE2 4781 to
    1358, AVX-512 21729 to 1353, best of 3, `tests/bench/kernels.sh`).
  - When arrays may overlap so that a store reaches another element's
    access, or the unit needs aligned accesses, a check before the loop
    runs the scalar loop instead. Different stack slots and identical
    arrays need no check: accesses of one array that advance by the same
    bytes per iteration overlap at a distance of d iterations, from their
    offsets and sizes. d > 0 (a store a later load reads, `a[i + 1] =
    a[i]`) and two stores at d != 0 keep the loop scalar, d < 0 needs the
    load ahead of the store in the vector body and d = 0 the body's order
    (until this check, `a[i] = b[i]; c[i] = a[i + 1]` was vectorized with
    the load after the store). Arrays of different element sizes or
    strides must not overlap at all from the first index on, a group
    checked as one range. Distinct arrays checked at run time keep the
    same rules: an access after the store in the vector body is checked
    in both directions (before, `c[i] = 7; e[i] = d[i]` with `d = c + 1`
    read the stored 7s), an access between the stores of a merged location
    (its scalar order depends on the path) against any overlap.
  - The vectorizer limits the vector values live at once to the unit's
    budget (`VecUnit::regs`); where vectors spill (x86, AArch64 NEON,
    PowerPC; see the register allocator) it bounds the spills, elsewhere
    (SVE, RISC-V V, 32-bit ARM's NEON) the code depends on it. Where
    vectors spill the budget is the register file (the spill scratch
    registers are allocated where nothing spills): x86-64 16, with AVX-512
    32 (before 8 and 24), i386 SSE and MMX 8, AArch64 NEON 32 (before 12);
    PowerPC 28 (VSX before 16). Unchanged: SVE 12 and RISC-V V 31 (no
    vector spills), 32-bit ARM's NEON 8 (no vector spill slots); SPARC VIS
    12, PA-RISC 12, IA-64 16, i860 8 and SH-4 2 (not measured in this
    step). 14 and 30 (the
    file less the scratch pair) gave the same code in the qemu suites. On
    the Ryzen 9 9950X3D, AVX2 (Mpixel/s, MB/s): `sobel` 735 to 6141,
    `planar-y` 15046 to 17287, `rgba-y` 6505 to 7589, UTF-8 count 95799 to
    127940, Adler-32 sums 18980 to 28073 (four accumulators instead of
    one); executed instructions (qemu, x86-64): `image` -22% (AVX2 -24%),
    `utf8` +0.7% and `adler32` +0.3% (their short lengths pay for the
    larger interleaving), arm64 `image` -0.6%. Where the splats
    of invariants exceed them, those used least are made at each use
    instead of before the loop (rematerialized, Briggs, Cooper and Torczon
    1992; x86 and AArch64, `VecUnit::splatLocal`): AVX2 `rgba-y` and
    `planar-y`, NEON and SVE `ycbcr` with its nine constants. i386 with
    SSE2 too (8 registers): on the Atom `planar-y` 46 to 277 Mpixel/s and
    `rgba-y` 51 to 91 (gcc -O2 71 and 70), before scalar for one register.
  - Lane operations are selected from a table (`ISel::vecForm` in
    `codegen/isel.h`), as the read-modify-write forms are: a backend
    lists its forms (`VecForm`: the IR operation, the lane types, the
    instruction, its operands as `d = a op b`, `op a`, `a op a`,
    `a op #imm`, `zero op a`, or a shift or rotate count, and an
    immediate field such as IA-64's lane size). The shared driver picks
    the row and builds the instruction; the backend adds its lane fields,
    a two-address copy or, on the i860, the two halves (`vecPut`). Loads, stores, splats, phis, lane
    masks and what is special to a unit stay in the backends: SVE's
    `movprfx` forms and `xar`, x86 `pandn` and sign masks, RVV `.vx`
    forms, AltiVec products, IA-64 word products and float pairs.

  Vector units so far:
  - x86-64 SSE2, the baseline: no byte shifts, no 64-bit multiplication,
    less-than or arithmetic right shift. 32-bit products are two `pmuludq`,
    of the even lanes and of the odd ones (`pshufd [1,1,3,3]`, a splat's
    are its own), their low words joined by `pshufd` and `punpckldq` (as
    LLVM lowers `mul <4 x i32>` without SSE4.1); 64-bit equality is
    `pcmpeqd` and its halves swapped (`pshufd $0xb1`) and `pand`. The
    64-bit less-than (LLVM's `pcmpgtq` emulation, eight instructions for
    two lanes) is left out: these kernels need none, and nothing yet
    weighs such a sequence against the scalar loop. Vectors and floats
    share the 16 `xmm` registers in functions with vectors: vectors from
    `xmm6` up, floats from `xmm5` down, both spill; the vectorizer's
    budget is the 16 (SSE2 to AVX2; before vectors spilled 8, `xmm6` to
    `xmm13`), the spill scratch pair `xmm14`/`xmm15` allocated where
    nothing spills.
    i386 SSE2 takes the same products (`tests/opt/vlanes.rv`).
  - x86-64 SSSE3, SSE4.1 and AVX (`--cpu +ssse3`, `sse4.1`, `avx`;
    each includes the ones before, AVX2 all of them): SSSE3 splats bytes
    by `pshufb` with zeros; SSE4.1 multiplies 32-bit lanes by `pmulld`,
    compares 64-bit ones by `pcmpeqq` and tests a negated mask by `ptest`,
    and rounds (`FRound`, feature `fround`) by `roundsd`/`roundss`
    (`vroundsd` with AVX): toward zero, down, up and to even by the
    immediate (precision exception suppressed), halves away from zero as
    LLVM's X86 `LowerFROUND` does, toward zero of x + copysign(pred(0.5),
    x) (exact for every x); i386 has no `sse4.1` extension (expansion);
    AVX takes the same operations in three-operand VEX.128 forms (no
    copies, no `vzeroupper`). The tests run them on qemu's Conroe, Penryn
    and SandyBridge, which have nothing newer.
  - RISC-V V (`--cpu +v`, with Zvbb also `vror.vi`): partial vectors
    through `vsetvli` (tail and mask agnostic), every integer lane width
    and `f32`/`f64`. Operands that are splats use the `.vx`/`.vf` forms.
    The register groups (LMUL 1 to 8) are as large as the function's
    vector values allow. Splats before the loop set `vl` to VLMAX first.
    Search loops: lane masks are `vmseq` into `v0`, then `vmv.v.i` and
    `vmerge.vim`; `VAll` counts the zero lanes (`vmseq.vi`, or `vmsne.vi`
    for a negated mask, and `vcpop.m`) into `beqz`, `VFirst` is `vmsbf.m`
    and `vcpop.m`; `vle*ff.v` trims `vl`, `csrr vl` reads it. A `VLen`
    of a constant of at least 2^17 is `vsetvli rd, zero` (VLMAX). Exact
    sums (`VRed` aux 1) of narrower lanes: `vwredsumu.vs` onto a zeroed
    register (`vmv.v.i` under VLMAX), `vmv.x.s` under SEW 2 * the lanes'.
    The tests run at VLEN 128, 256 and 1024.
  - AArch64 NEON, the baseline: 128-bit `ldr`/`str q`, no 64-bit
    multiplication, rotates as `shl` and `sri`; lane masks by `cmeq`,
    `VAll` as `uminv`, `VFirst` from `shrn` (4 bits per byte), `rbit` and
    `clz`.
  - AArch64 SVE (`--cpu +sve`): partial vectors through
    `whilelt p0` (`ptrue` without a bound) and `cntp`, `ld1`/`st1` with
    `[xn, xm, lsl #size]`, the destructive `mul`/`fdiv` after `movprfx`;
    rotates as shifts and `or`. Lane masks are `cmpeq` into `p1`, then
    `mov z, p1/z, #-1`; `VAll` is `cmpeq #0` and `b.none`, `VFirst`
    `brkb` and `cntp`; first-faulting `ldff1` after `setffr`, `rdffr`
    gives the lanes read. The tests run at 128, 256, 512 and 2048 bits,
    and natively on a Cortex-A720 (128 bits, `REMOTE`).
  - AArch64 SVE2 (`--cpu +sve2`, included in `all`): rotates as
    `lsl` and `sri`, a rotate of an xor as `movprfx` and `xar`.

    Vectors and floats share the registers. NEON vectors take `v16` up,
    then `v0` to `v15` (`v8` to `v15` not across calls, which keep only
    their low halves), floats `v7` down; the budget is the 32 registers
    (12 before vectors spilled). SVE's scalable vectors do not spill: they
    keep `z16` to `z27` alone and a budget of 12. Vector moves (`orr` of a register with
    itself) are copies to the register allocator: coalesced, and removed
    where both ends share a register (before, three `mov v.16b` of the
    accumulators ran in every step of a reduction loop).
  - PowerPC 64 POWER8 VMX/VSX (`--cpu +vsx`, `--cpu power8`; the
    baseline has no vector unit): misaligned `lxvw4x`/`lxvd2x`
    (their element order is the same for loads and stores, which
    element-wise loops need only; on little endian, functions with
    extending loads, truncating stores or `VFirst` keep the lanes in
    memory order by `lxvd2x`/`stxvd2x` and `xxswapd`, as GCC's code for
    POWER8 before its swap optimization), native rotates `vrl*`, shift counts by
    `vspltis*` or `mtvsrd`, `vmuluwm` for 32-bit lanes only, VSX `xv*` for
    floats. Vectors are `v2` to `v31` apart from the FPRs, with AltiVec's
    budget of 28 (16 before; not measured
    on POWER8 hardware).
  - PowerPC AltiVec (`--cpu +altivec`: the G4 on 32-bit PowerPC, the
    970 on 64-bit): aligned `lvx`/`stvx`
    behind a runtime alignment check with peeling, loads realigned by
    `lvsr`/`vperm` (below), integer lanes up to 32 bits, splats
    through an aligned stack slot, `f32` add, sub and mul (`vmaddfp` with
    `-0.0`), no division. Both PowerPC units multiply 16-bit lanes with
    `vmladduhm` and a zero addend. An `f32` splat stores its single by
    `stfs` (a word by `stw`) and splats element 0 with `vspltw` (element
    3 on little endian, where `lvx` reverses the bytes; tested on qemu's
    POWER7, the first it runs little endian).
  - Lane capabilities of both PowerPC units (Motorola's AltiVec Technology
    Programming Environments Manual, ALTIVECPEM; Power ISA 2.07B, Book I
    ch. 6 and 7 for POWER8's additions): compares `vcmpequ*`, `vcmpgts*`
    (less-than with swapped operands) and `vcmpgtu*` where both operands
    are sign-flipped (the
    vectorizer's unsigned compare); the blend `e ^ ((t ^ e) & m)` is one
    `vsel`; a 16-bit product feeding an add `vmladduhm` with that addend;
    AltiVec's 32-bit products `vmulouh` plus the cross products of
    `vmsumuhm` (the halves of b rotated) shifted up by 16 (POWER8:
    `vmuluwm`), only `vmulouh` where both operands' lanes stay below 2^16
    (`ISel::laneMax`: narrower elements zero-extended, constants, and
    sums, differences from a constant, products, masks and right shifts of
    them): `blend` and `rgba_gray` 486 to 402 and 265 to 203 instructions
    on `--cpu 970` (G5, AltiVec rows: blend 384 to 530, rgba-y 303 to 488
    Mpixel/s, one run). Loads of narrower integers (VC_WIDEN) take their n bytes
    into the vector, POWER8 by a general register load and `mtvsrd`
    (shifted to the top on big endian), AltiVec by `vperm` of the aligned
    vectors of the first and the last byte with the control of `lvsl`
    (`lvsr` and the operands swapped on little endian; one `lvx` where the
    vectorizer's alignment checks make the access aligned to its bytes,
    VLoad aux 2), and extend by merges with zero (`vmrgh*`, or `vmrgl*`
    where little endian left the lanes in the low half) or the signed
    unpacks `vupk[hl]s*`. Truncating stores pack modulo (`vpkuhum`,
    `vpkuwum`, `vpkudum`) a vector with itself, which repeats the n bytes
    over the whole vector, and store them by `mfvsrd` and `std`/`stw`/`sth`
    (POWER8) or by `stvewx` at the address aligned to n (AltiVec, the word
    elements of its offset). `VAll` is the record form of the fused
    compare (all lanes true in cr6) or of `vcmpequ*.` against zero (no
    lane zero), branched on by `bc` on cr6; POWER8's `VFirst` gathers the
    zero lanes' bits by `vbpermq` with the bit numbers 8 j of the bytes in
    lane order and counts leading zeros. Search loops stay scalar on
    AltiVec (aligned loads only). `vspltis*` comes once per block and
    leaves loops (LICM). The image kernels and Latin-1 to UTF-16 vectorize
    on both units (RGB to YCbCr, which has three stores, on neither, as on
    x86).
  - 32-bit ARM NEON (`--cpu +neon`, ARMv7 Advanced SIMD per the ARM
    Architecture Reference Manual ARMv7-A/R, ARM DDI 0406C, A7.4 and
    A8.8): 128-bit `q8` to `q15` (`d16` to `d31` of the D32 register file
    NEON brings, caller saved, apart from the VFP registers `d0` to `d15`),
    `vld1.8`/`vst1.8` (no alignment needed), integer lanes of 8 to 32 bits
    (`vadd`, `vsub`, `vmul`, `vand`, `vorr`, `veor`, `vmvn`, `vneg`,
    `vshl`/`vshr` by constants, a right shift by 0 as `vshl #0`), rotates
    as `vshl` and `vsri`, `f32` add, sub, mul and neg; no `f64` lanes and
    no division (`vrecpe` is not IEEE). Bytes and halves extend into
    wider lanes and narrow on stores (`VC_WIDEN`: `vld1.8 {d}`/`vld1.32
    {d[0]}`, `vmovl`, `vmovn`, `vst1`), signed less-than masks are
    `vcgt.s` (`VC_LT`). Splats are `vdup` from a core register or the
    single's `d` register, made again at each use beyond the 8 registers.
    The image kernels vectorize but for `rgb_ycbcr` (three stores) and
    `sobel` (7 vectors live at its peak, 11 with its splats). Cortex-A9,
    Mpixel/s: planar-y 107 to 220 (gcc -O3 NEON 222), blur 88 to 172 (247),
    thresh 238 to 297 (299), adds 212 to 247 (255). Search loops: lane masks are
    `vceq`; `VAll` takes the zero lanes (`vceq #0`, or the compare's mask
    for a negated compare), ors the halves (`vorr d`), moves them to two
    core registers (`vmov r, r, d`) and compares their `orr` with 0;
    `VFirst` narrows those masks to 4 bits per byte (`vshrn.i16 #4`) and
    counts trailing zeros with `rbit` and `clz` per word. Integer lanes
    of 64 bits do not arise on 32-bit words (and ARMv7 has no `vmul.i64`,
    `vneg.s64` or `vceq.i64`); loops vectorize with word counters (`isize`,
    `i32`), not with `i64` ones, which are pairs here. NEON flushes
    denormals in `f32` lanes. The tests run it with idiv and VFPv4 on
    qemu's Cortex-A15 and alone on the Cortex-A8 (`tests/opt/neon.rv`
    checks that its loops vectorize). Executed instructions under qemu of
    that test's kernels over 4096 elements, scalar to NEON: the `i8` loop
    13.9x fewer, the `u16` products 6.8x, the `u32` rotate 2.9x, the
    `f32` product and sum 5.3x, the byte search 5.3x, the word search
    1.3x. The kernel suites and examples count with `isize`, so their
    loops vectorize here too (see PERF.md: UTF-8, Adler-32,
    SHA-256's padding, the vector and search tests).
  - x86-64 AVX2 (`--cpu +avx2`): 256-bit `ymm` in three-operand VEX
    forms, `vpmulld`, `vpbroadcast`, `vpcmpeqq`, `vptest`.
  - x86-64 AVX-512 F/BW/DQ (`--cpu +avx512`): 512-bit `zmm16` to
    `zmm31` first, then the 16 shared with scalar floats as below
    AVX-512: a budget of the 32. Before vectors spilled it was 24 (`zmm6`
    to `zmm13` besides, floats `xmm0` to `xmm5`), measured on the Zen 5
    against 16 (`zmm16` up only) and 20 (`zmm10` up): of the suites only
    Adler-32 sums changes its loop, interleaved by four instead of two,
    0.1145 to 0.1027 cycles per byte (1.12x; 20 gives the same); LINPACK
    and SciMark change register names only, the same cycles; 28 spilled
    scalar floats in SciMark's `lu_factor` then (with the shared file and
    32 it has no float or vector spill). EVEX forms with
    compressed displacements, native `vprold`/`vprolq`, 64-bit
    multiplication and arithmetic shifts. After the full vectors, the
    remainder is one partial vector under `k1 = bzhi(-1, min(rem, lanes))`,
    zero-masked loads and merge-masked stores, instead of the scalar loop.
    Search loops take full vectors: lane masks are `vpcmpeq*` into `k2`
    and `vpmovm2*`; `VAll` is `vpmovb2m` and `kortestq` (`vptestmb` for a
    negated mask), `VFirst` `kmovq`, `not` and `bsf`.
  - x86-64 MMX (`--cpu +mmx`) and 3DNow! (`--cpu +3dnow`, `+3dnowext`):
    64-bit `mm0` to `mm7`, 3DNow! `f32` pairs as on i386 (see there).
  - SPARC VIS 1, the sparc64 baseline (UltraSPARC Architecture 2005; Sun's
    VIS Instruction Set User's Manual): 8 bytes in the doubles `%d0` to
    `%d26` with the scalar floats (all caller saved, as the V9 ABI's),
    12 for one loop. Integer lanes of 16 and 32 bits add and subtract
    (`fpadd16/32`, `fpsub16/32`, negation from `fzero`), logic on any
    lanes (`fand`, `for`, `fxor`, `fnot1`, an and of a not `fandnot2`); no
    8-bit adds, shifts, multiplications or float lanes, so those loops
    stay scalar. Compares (`fcmpeq`, `fcmpne`, `fcmpgt` for signed
    less-than with swapped operands, `fcmple` for its not; 16 and 32-bit)
    give their lanes' bits in an integer register (bit L - 1 the first
    lane); a mask is the double of those bits in a 16 (or 4) entry table,
    one per module. `ldd`/`std` need 8-byte alignment: stores are peeled
    to it, loads of other arrays realigned (the vectorizer's realignment,
    as AltiVec's) by `alignaddr` of the address (GSR.align, set again
    before each `faligndata`, as streams differ) and `faligndata` of the
    two aligned doubles; an aligned address takes the
    second whole (`fmovrdz` on the address modulo 8, a V9 move on an
    integer register's value). Splats of constants load from the pool,
    others go through a stack slot (`stx`, `ldd`). Search loops stay
    scalar (aligned loads only). GSR is a resource of the delay slot
    filler. Executed instructions under qemu-sparc64, before to after
    (`tests/bench/qemu-insns.sh`): UTF-8 1171820 to 1105884 (-5.6%),
    Adler-32 1726481 to 1652150 (-4.3%), SHA-256 82033 to 81374, vector
    701266 to 697933 (its loops shift and multiply), the others the same.
    VIS 3 (`--cpu +vis3`) adds shifts of 16 and 32-bit lanes (and so
    rotates) and splats by `movxtod`; VIS 1 to VIS 3 (on the T2 with
    `+vis3`, also its scalar instructions): UTF-8 1105884 to 937069
    (-15.3%), vector 697933 to 670384 (-3.9%), SciMark 15620639 to
    15340281 (-1.8%, conversions by register moves), Adler-32 -0.9%,
    LINPACK -0.3%, image -0.02%, SHA-256 81374 to 81658 (+0.3%: the
    output loop of `sha256`, 8 words stored as bytes, vectorizes as words
    of shifted and masked bytes, which the scalar loop unrolls into byte
    stores instead; the shifts and masks that rebuild the word are not
    simplified away). VIS 2 (`--cpu +vis2`) extends bytes into 16-bit
    lanes and truncates them back (bshuffle, see the SPARC backend);
    executed instructions with all extensions before and after (qemu
    11.1.4 with the bshuffle fix): UTF-8 938068 to 878658 (-6.3%), image
    662233 to 700575 (+5.8%) and vector 669308 to 689325 (+3.0%), whose
    byte loops (`adds`, `threshold`, `kern8`) now vectorize but mostly run
    with arrays not congruent modulo 8, where the scalar fallback is
    slower than the plain loop (see the limitations); Adler-32 unchanged
    (its sums multiply 32-bit lanes, VIS has no exact product of them).
    With congruent arrays, per pixel: `threshold` 8.0 to 3.6, `adds` 9.0
    to 7.2 instructions.

  Vector float lanes follow the unit, not IEEE in every corner: AltiVec
  may flush denormals, 3DNow! has no denormals, infinities or NaNs.

  On 32-bit targets, loop counters must be word-sized (`isize` or
  `i32`): 64-bit ones are word pairs after legalization, which comes
  first. On 64-bit targets, `i32` counters (extended after the increment)
  vectorize too. The examples and benchmarks count with `isize`.
- Constant stores combine (`-O1`): a run of stores of integer constants
  at one base plus constants, with no other memory access between, is a
  map of known bytes (later stores override earlier ones), stored again
  with the fewest word or narrower stores; only aligned ones on targets
  without misaligned accesses.
- Byte access combining (`-O1`): an `|` of shifted byte loads from
  consecutive offsets of one base is one 16-, 32- or 64-bit load, and
  consecutive byte stores of `v >> 8k` are one wide store, if no store or
  call (for stores: no load either) comes between them. When the byte
  order is the opposite of the target's, the value goes through a `Bswap`
  op, so `q[0] as u32 << 24 | ... | q[3] as u32` is a load and `bswap` on
  x86-64, `rev` on AArch64 and a plain `lwz` on big-endian PowerPC. The
  combined accesses may be misaligned and are marked so.
- Target features and generic expansion (`comp/expand.cc`): every target
  declares what it has (word multiplication and division, 32- and 64-bit
  rotates, byte reversal in registers or only in loads and stores,
  misaligned access). After optimization, on every function and at every
  level, one target-independent pass replaces the rest. Rotates become
  shifts with counts below the width; a value rotated twice or more in a
  block on a word at least twice its width is doubled once, d = x << w |
  x, and each rotation is the low w bits of d >> s (a rotation is the
  funnel shift of x with itself, LLVM's `fshr(x, x, s)`; Hacker's
  Delight, 2nd ed., "Rotate Shifts"): one shift per rotation instead of
  two and an `or`. The demanded bits of a constant left shift are the
  user's less the count (LLVM's `SimplifyDemandedBits`), so the low-word
  masks of the rotations go. SHA-256's Σ0/Σ1 take 8 instructions instead
  of 11 on sparc64 (no 32-bit rotate), its σ0/σ1 7 instead of 9; qemu
  instructions of SHA-256: sparc64 -5.2%, MIPS64 -5.7%, Alpha -4.2%,
  RV64 without Zbb -4.0%, nothing else changes; on the UltraSPARC IIIi
  SHA-256 2220 to 1860 ns per block (gcc 15.2 -O2: 1762). Byte swaps become shifts and masks. A
  misaligned access becomes byte accesses, with a byte swap folded into
  their order (a signed load's top byte signed). Misaligned are the
  combined accesses and, on targets without misaligned access, every
  integer access whose address is provably not a multiple of its size:
  its known low bits (a global's or stack slot's alignment through
  additions, subtractions, products, shifts and masks with constants, as
  the trailing bits of LLVM's `computeKnownBits` for `getKnownAlignment`)
  are not zero, like `*(&m.b[1] as *u32)` of a byte array in an aligned
  global (`tests/globaladdr.rv`, `tests/opt/misalign.rv`). Accesses
  through pointers of unknown origin stay assumed aligned, as in C;
  volatile and float accesses are kept. A multiplication by a constant
  becomes the shortest chain of shifts, adds and subtracts (Bernstein,
  "Multiplication by Integer Constants", Software: Practice and
  Experience 16(7), 1986: branch and bound over the steps of an odd n,
  `n = (m << k) +- 1` and `n = m (2^k +- 1)`, then the shift of the even
  part, or the negated constant's chain and a negation) where it takes
  at most the instructions of the target's `mulDigits` signed digits (d
  shifts and d - 1 adds, at least two; or the CPU model's; 7 without
  multiplication) or, with only a fused shift and add (`shAdd`: the counts k of one
  `y + (x << k)` instruction; x86 `lea`, AArch64 and ARM `add` with a
  shifted register, RISC-V Zba `shNadd`, Alpha `s4addq` and `s8addq`,
  PA-RISC and IA-64 `shladd`), two: an add with a shift in `shAdd`
  counts one, as a subtract with one in `shSub` (`(x << k) - y`, Alpha
  `s4subq` and `s8subq`). `x * 5` is one instruction, `x * 10` and `x * 45` two,
  IA-64's `x * 19595` five `shladd`. Other multiplications
  call `__muldi3`/`__mulsi3`, except with multiply steps (`FT_MULSTEP`,
  SPARC V7): those by constants and by operands of at most 16 known bits
  stay inline, as do `MulHU` and `u64` products by constants (word products
  and `MulHU` after legalization), and in the target's own `__mulsi3` and
  `__muldi3` (`Target::helpers`) the products stay for the backend. The
  target's helpers replace the generic ones of their names, the others stay.
  Constants of commutative operations go to
  the right before (`2 * x` is `x << 1` on every target).
  Division by a power of two becomes shifts, by other constants (with
  multiplication or multiply steps) a multiply-high `MulHU` with shifts and corrections
  (Granlund and Montgomery 1994: the multiplier of figure 6.2, figure 4.2
  unsigned with a pre-shift for even divisors whose multiplier exceeds a
  word, the precision of a dividend with known zero high bits, `n >= d`
  for d above 2^63; figure 5.2 signed, its signed product high as `MulHU`
  minus m where n is negative; by -1 a negation; nonnegative dividends
  divide unsigned), also on targets that divide (by cost, below). The
  precision p of the dividend is its known zero high bits, a zero
  extension, an unsigned load or argument (signed: a sign extension or a
  signed load). Every multiplier in figure 6.2's interval (m_low, m_high]
  divides exactly (theorem 4.2): rivr takes the one of the lowest
  constant cost (`TargetCost::constCost`; m_high with low bits cleared, the
  most where equal). For p <= W / 2 the word multiplier needs no shift: a
  `u32 / 10` is one `MulHU` by `0x19999999a0000000` (three `mov`s on
  AArch64 instead of four for GM's m_high, one `mulhdu` on PowerPC where
  `u32 / 7` took five instructions), its constant loop invariant. SPARC
  V9 and PA 2.0 wide mode, whose `MulHU` are sequences of four `mulx` or
  `xmpyu` (`TargetCost::mulHighCost`), instead
  takes the multiplier of the dividend's own width (CHOOSE_MULTIPLIER for N
  = p, Hacker's Delight 10-8 and 10-9, as clang and GCC): m * n fits the
  word, q = m * n >> (p + sh) (SPARC `mulx` and `srlx`); a p + 1 bit m of an odd
  divisor with 2p = W uses figure 4.2's correction on the low product.
  Signed dividends of s <= W / 2 bits multiply by the s-bit m on every
  target and shift arithmetically: (m * n >> (s + sh)) - (n >> 63), no
  `MulHU` correction. `tests/divmagic.rv` checks every
  divisor class (33-bit multipliers, even divisors, near 2^31 and 2^32,
  negative, 16- and 8-bit dividends) against division at run time; other division and
  remainder call `__divdi3`, `__udivsi3` and so on. These
  helpers are rivr code (`comp/prelude.cc`), compiled in only when needed,
  as local symbols. Without multiplication, and for 32-bit words, they
  shift and subtract one bit at a time. With multiplication and 64-bit
  words they return early for |n| < |d| and handle the signs in rivr. The
  unsigned division in them is then expanded branch free by the reciprocal
  of the divisor: a binary search for its leading zeros, which also
  normalizes it to d >= 2^63. Then v = floor((2^128 - 1) / d) - 2^64 from a
  table of 11-bit approximations (`.Lrecip`, 512 bytes, only when a
  reachable function divides by a variable). Three Newton steps follow,
  and the 2/1 division q = (u1 u0) / d by v with one `MulHU`, one product
  and at most two corrections (Möller and Granlund, "Improved division by
  invariant integers", IEEE Transactions on Computers 60(2), 2011,
  algorithms 2 and 4, as GMP's `invert_limb` and `udiv_qrnnd_preinv`). It is
  exact for every operand, n / 0 is ~0 and n % 0 is n, as in the bitwise
  helpers. Byte reversal on PowerPC is only
  fused into `lhbrx`/`lwbrx`/`ldbrx` loads and `sthbrx`/`stwbrx`/`stdbrx`
  stores: a `Bswap` right after its single-use load (debug markers
  between them aside), or one that is only
  stored; any other `Bswap` is expanded first. 64-bit PowerPC without
  `ldbrx`/`stdbrx` (ISA 2.06, `--cpu +ldbrx`) swaps doublewords as
  two `lwbrx`/`stwbrx` (as GCC's `bswapdi2` before POWER7). RISC-V has no guaranteed
  misaligned access, so combined accesses turn back into byte accesses
  there unless Zicclsm is enabled; without Zbb it also has no rotates or
  byte reversal. Square root and fused multiply-add without instructions
  (features `fsqrt`, `fma`: the G3, G4 and the e500 family have no
  `fsqrt`, 64-bit PowerPC takes it from `--cpu +fsqrt`, x86-64 has
  FMA3 from AVX2 on) call `__rv_sqrt`/`__rv_sqrtf` (fdlibm's bit by bit
  square root) and `__rv_fma`/`__rv_fmaf` (musl's), both correctly
  rounded; float `min` and `max` without `fminmax` (instructions with
  exactly `a < b ? a : b` semantics: x86 `minsd`/`maxsd`, AArch64
  `fcmp` and `fcsel`) branch in the front end. `FRound` without an
  instruction for its mode (feature `fround`, with the target's
  `froundModes`) calls `__rv_trunc`, `__rv_floor`, `__rv_ceil`,
  `__rv_round`, `__rv_rint` (and `f` forms through `f64`) of the prelude:
  the significand rounded as an integer, the former `rv_round` of
  `lib/math.rv`. `--no-feature LIST` (or `all`) drops
  features to run the fallbacks on any target. 64-bit integers on 32-bit
  targets remain the job of legalization, which calls `__muldi3` for
  products when the target cannot multiply.
- `f16` (`comp/half.cc`, first in the expansion): targets with `f16`
  arithmetic (`FT_F16`: RISC-V Zfh, AArch64 FP16) keep it. The others
  compute each operation in `f32` and round the result to `f16` once,
  exact for `+ - * /` and `sqrt` since `f32` has more than 2p + 2 bits of
  `f16`'s p = 11 (Figueroa, "When is double rounding innocuous?", SIGNUM
  Newsletter 30(3), 1995; Roux, "Innocuous double rounding of basic
  arithmetic operations", JFR 7(1), 2014); compares widen, integers convert
  through `f32` (exact below 65520, infinite above). With `f16` conversions
  (`FT_F16CVT`: Zfhmin, AArch64's baseline `fcvt`, `ldr h`) the values stay
  in float registers; without them they are their bits in words (2-byte
  integer loads and stores, sign bit operations as `and`/`xor`), converted
  by the soft prelude's `__extendhfsf2` and `__truncsfhf2` (bit
  manipulation, rounding to nearest even) and `__truncdfhf2` (`f64`
  rounded to odd into `f32`, then once to `f16`: Boldo and Melquiond,
  "Emulation of FMA and correctly rounded sums: proved algorithms using
  rounding to odd", IEEE TC 57(4), 2008). x86-64 with F16C (`--cpu +f16c`,
  implied by `avx2`, `avx512` and the `bulldozer` model; it implies
  `avx`, all F16C CPUs have it, and the scalar code in VEX form avoids
  mixing with legacy SSE, which took GELU to 0.4x on Zen 5) converts with
  `vcvtph2ps` and `vcvtps2ph` (imm8 4: MXCSR rounding); its `f16` bits
  move through a general register (`movzx`, `vmovd`), `f64` to `f16` is
  the soft `__truncdfhf2` (F16C has no direct conversion, two roundings
  would differ). i386, PowerPC, 32-bit ARM (VFPv3 has no `vcvtb`) and the
  other targets take the soft path; `--no-feature f16,f16cvt` (and `all`)
  selects it anywhere.
  AArch64 FP16 (`--cpu +fp16`, in `all`; ARMv8.2-A FEAT_FP16):
  the `h` forms of `fadd` .. `fsqrt`, `fcmp`, `fcsel`, `scvtf` and
  `fcvtzs`; bit moves are `fmov` of `s` on every level (writes of `h`
  clear the register above it), `uxth` where the bits must be zero
  extended.
- Narrow integers: `i8` to `i32` (and `u8` to `u32`) are kept sign or zero
  extended in 64-bit registers. The demanded-bits pass removes an
  extension when all users read only the bits it keeps: stores of that
  size, rotates of that width, and wrapping arithmetic (`+ - * << & | ^ ~`
  and negation) whose own result is only needed that narrow. Narrow
  arithmetic then runs at word width, extended only where a full value is
  needed (compares, division, right shifts, wider conversions, calls,
  returns). An operation whose only user is a 32-bit extension is emitted
  in the ISA's 32-bit form when that form performs the extension: x86-64
  and AArch64 W registers zero extend, RISC-V `addw`/`subw`/`mulw`/`slliw`
  sign extend (also the 32-bit divisions, above). 8- and 16-bit ALU forms
  would not save instructions: x86's keep the upper bits (and stall on
  partial registers), and the other ISAs have none. Products whose users
  read only the low 32 bits use the faster 32-bit multiplies (AArch64
  `mul`/`madd`/`msub` on `w` registers, 64-bit PowerPC `mullw`; RISC-V's
  `mulw` above); PowerPC multiplies by 16-bit constants with `mulli`.
  Arguments that the calling convention extends by type (PowerPC, and
  narrower than 32 bits RISC-V and MIPS n64) are known zero or sign
  extended from their width, unsigned ones too.
- Constants by demanded bits (`-O1`, after the generic expansion; LLVM's
  `TargetLowering::ShrinkDemandedConstant` and the RISC-V and AArch64
  `targetShrinkDemandedConstant`): the constant of an `&`, `|`, `^` or `+`
  of whose bits only the low b matter (the users' demanded bits; for a
  mask also the other operand's known zero high bits, where that operand's
  own users read at least b bits: above its demanded bits a backend leaves
  the register undefined, as Alpha's `ldl` of a `u32`) becomes the one of
  lowest immediate cost (`TargetCost::immCost`: 0 where the instruction
  takes it as an immediate, else the target's constant materialization)
  among those with the same low b bits, zero, one or sign filled above:
  `u32 & 0xffff0000` is `lui` and `and` on RISC-V and MIPS (one instead of
  three), `andq $-65536` on x86-64, while MIPS keeps `andi 0x80` of a byte
  (unsigned immediates). x86-64 32-bit forms take a constant's low 32
  bits as their immediate (`andl $0xffff0000`). 64-bit PowerPC selects
  masks of contiguous ones as one rotate and mask (`rlwinm` within the
  low word, `rldicl`/`rldicr` from either end), `ori` for 16-bit
  constants, and builds a 32-bit constant with bit 31 set without the
  shift of a zero upper half (`li 0`, `oris`, `ori`).
  A compare of an `andi.` result with 0 in the same block, CR0 unchanged
  since, is dropped: the record form's CR0 (of a value from 0 to 0xffff)
  answers every compare of it with 0 (record forms, PowerPC Compiler
  Writer's Guide 3.1.1.3;
  `ISel::recorded`, the `andi.` kept for its CR0).
  Without `isel`, `-(a < b)` of a low-word compare (and `x - c`, `x + c`
  of it, `-(a <= b)` by `nor`) is the sign mask of the extended operands'
  difference, `sradi` by 63 (GCC's `subf`, `sradi` for the Cell);
  operands extended already (known zero high bits) take no `clrldi` or
  `extsw`: a threshold `-(t < p[i])` of bytes is `lbzu`, `subf`,
  `sradi`, `stbu` (7 instructions before).
- Bit field insertion (`-O1`, `ISel::bitInsert` in `codegen/isel.h`, as
  `ISel::bitField` for extraction): `(x & ~F) | ((y >> off << lsb) & F)`,
  F a field of ones, recognized once from known bits (`zeroAbove`,
  `lowBits`) rather than from fixed trees: an `|`, `^` or `+` of disjoint
  operands, one a mask of x, the other the bits of y that shifts, masks
  and extensions place (`(y & m) << s`, `(y << s) & M`, `y & F` in
  place, `y >> s`, a zero-extended `u8 << 8`, or a constant), and the
  masked merge `x ^ ((x ^ y) & F)` (S. E. Anderson, Bit Twiddling Hacks).
  Each block's insertions are decided before its selection: the masks,
  shifts and extensions only they read are not computed (`F_INS`). On
  64-bit targets a 32-bit form is offered too, telling whether the
  result's upper half may be zero or x's. Backends say which forms they
  encode (`insertOk`: source bits at y's bit 0 or elsewhere, constants);
  without it a target's code is unchanged. `tests/opt/bitins.rv` has 24
  cases (1-bit fields at bit 0 and at the top, width minus one, signed,
  32-bit forms of 64-bit values). Over tests, tests/opt, tests/tools and
  the kernel suites at `-O2`, without the library's share per program:
  - AArch64 `bfi`/`bfxil` (`bfm`; W forms where the upper half is zero,
    also for an extension the insertion's only user; a field of y
    elsewhere `ubfx` first; a constant one where `orr` takes no logical
    immediate of it): 61 insertions, 160 bytes less code (3 programs);
    every case of the test is one `bfm` (two with a `ubfx`).
  - PowerPC `rlwimi` (any field of y's low word, rotated; on 64-bit
    keeping x's upper half, else after a `clrldi`) and `rldimi` (y's low
    bits into a doubleword field); a constant field from `li` where `andi.`
    or `rlwinm` and `ori` would not do: `ppc` 104 insertions, 592 bytes
    less (11 programs; the library's 64-bit division steps 3 more),
    `ppc64` 85 and 860 bytes, `ppc64be` 80 and 856 bytes.
  - PA-RISC `dep` (PA 2.0 `depd`) of y's low bits, a field elsewhere
    `extru` first; `depi`/`depdi` of a constant field the sign-extended
    5-bit immediate gives, else `dep` of a loaded one where the `or`
    would load it too: `hppa` 97 insertions, 508 bytes less (11
    programs; the library 16 bytes), `hppa64` 71 and 520 bytes.
    Not run on PA-RISC hardware yet (qemu only).
  - m68k `bfins` (68020) of y's low bits, a field elsewhere `bfextu`
    first; constants stay `andi.l`/`ori.l` (as many instructions). With
    `bfextu`/`bfexts` for the extractions of `ISel::bitField` that took a
    shift and a mask or two shifts: 77 insertions and 252 extractions,
    2154 bytes less (36 programs; the library 106 bytes). Cycle counts of
    the bit field instructions against the shifts and masks are not
    measured on a 68020/68030 yet.
  - ARMv7 `bfi` of y's low bits, a field elsewhere `ubfx` first; a
    constant field where `orr` takes no modified immediate of it; `bfc`
    for masks of one field of zeros no immediate takes: 432 bytes less
    (30 programs; 64 of the `bfi` are the library's 32-bit division
    steps, `bfi` there as short as `ubfx` and `orr` with a shifted
    operand).
  - IA-64 `dep` (fields up to 16 bits, three-operand), a field elsewhere
    `extr.u` first: 29 insertions, 656 bytes less (6 programs). The
    `dep` of a 1-bit immediate (`I14`, fields of all zeros or ones up to
    64 bits) is not used yet.
  x86 (BMI2 `pdep` scatters bits, no field insert) and RISC-V (no insert
  in the base ISA or the Zb* extensions used) have none.
- Single bits (`-O1`, `ISel::singleBit` in `codegen/isel.h`): `x | (1 <<
  n)`, `x & ~(1 << n)`, `x ^ (1 << n)` (set, clear, invert), `(x >> n) &
  1` (logical or arithmetic) and `x & (1 << n)` whose only user compares
  it with 0 (where bit n is the same to it), each also of a constant bit
  k. The bit number is taken modulo the word as the IR's shifts take it,
  so extensions of at least log2(word) bits and masks keeping those bits
  are left out of it. Of narrower values (`u32` on 64-bit words), `op(ext
  x, ext(1 << n))` is `ext(op(x, 1 << n))` for the same extension of x
  (zero-extended: known zero bits above), so the word operation and the
  extension after it are exact for bit numbers beyond the narrow width
  too; a cleared or tested bit of a zero-extended value needs no
  extension, nor do results whose users read only the narrow bits. Each
  block's operations are decided before its selection (backends opt in
  by `bitOk`); the shifts, nots and extensions only they read are not
  computed (`F_BIT`). Without it a target's code is unchanged (RISC-V's
  Zbs selection, below, matches its forms itself still).
  - x86-64 and i386: `bts`/`btr`/`btc r, r` and `bt r, r` (the 386's
    register forms, which take the bit number modulo the operand width;
    not the memory forms, whose register bit number addresses beyond the
    operand), the test as `jc`/`jnc`, `setc`/`setnc` or `cmovc` on CF;
    `(x >> k) & 1` compared with 0 as `test x, 2^k` (`bt x, k` beyond bit
    31). Constant bits only where the mask takes no imm32, bits 31 to 63
    of 64-bit values (`btsq $52`, `btrq $63`; with an immediate `bts` is
    never faster than `and`, `or`, `xor`, Agner Fog's instruction
    tables). `(x >> n) & 1` as a value stays `shr`, `and`, as
    GCC's: `bt`, `setc`, `movzx` was 80 bytes and 68 instructions more
    over the programs below. Not with `--cpu i486`, `i586` or `i686`
    (`slowBitOps`): the i486's `bt` takes 3 clocks, `bts`, `btr`, `btc`
    6, against 1 for `or` (Intel486 Programmer's Reference Manual, 1992,
    chapter 26), the Pentium's 4 and 7-14, not pairable (Agner Fog); the
    Pentium Pro's register forms are single micro-ops as `or` (Agner
    Fog), its `slowBitOps` without a source. Over tests, tests/opt, tests/tools
    (executables) and the kernel suites (objects) at `-O2`, x86-64: 34
    programs change, 2023 bytes and 508 instructions less (189 `bts`, 53
    `btr`, 8 `btc`, 15 `bt`; most are the math library's bit 52 and sign
    bit, a `movabs` less each); i386: `tests/bits.rv` only. SHA-256, the
    SciMark, NN16 and CoreMark kernels are unchanged within the noise.
    `tests/bits.rv` runs 16 and 32-bit values with bit numbers to 63
    against a reference through memory, `tests/opt/bt_x86.rv` checks the
    forms.
  Follow-ups: m68k (`btst`/`bset`/`bclr`/`bchg Dn,Dm`, modulo 32 on data
  registers) and IA-64 (`tbit`) could opt in; RISC-V Zbs could use the
  shared matcher.
- Shared drivers for instruction selection (phi copies, compare and branch
  fusion, 32-bit forms, address modes, memory operands) and emission
  (branch relaxation by encoding, delay slot filling)
- Address modes: the instruction-selection driver decomposes every load and store address
  into base (a value or a stack slot), index, shift and displacement. It
  folds constant terms anywhere in an add chain, including `(i + c) << k`
  where a displacement goes with the index and `i + c` only feeds
  addresses (also through a shift). An access at an induction step
  (`p + c` a phi takes) is at the step itself, so p need not live on. A
  backend states what it encodes in one table, `AddrModes` (`comp/ir.h`),
  which the address induction variables price too: the index shifts by
  access size, whether a displacement goes with an index, the
  displacements that cost no instruction, the update forms; and the
  displacements its selection folds (`dispOk`).
  - x86-64: `[base + index * 1/2/4/8 + disp32]` with SIB, stack slots as
    `rsp` bases. Sums and scaled indices also become three-address `lea`;
    after register allocation, before scheduling (`X86::afterAlloc`), an
    `lea d, [d + x]` or `[d + imm]` whose flags are dead (liveness over the
    blocks) is `add` (`sub` for negative immediates but -128 and for 128, which
    keeps 8-bit immediates; `inc` and `dec` for 1 and -1 on the `i486` and
    `i586` models, which run them as fast as `add` in one byte): never
    longer, an ALU operation whose inputs are no addresses (no AGI on the
    i486 and Pentium), and the scheduler sees it as one. On the Atom
    (`leaAgu`) only where an ALU operation or a load in the block feeds
    it: its address generation waits on those, and the Adler-32 byte loop
    took 9.2 cycles per byte, with `add` 6.2 (gcc 3.2; the rest a reload);
    a `lea` fed by another or from outside the block stays, off the ALUs:
    rewriting those as well cost UTF-8 lead 27%, thresh 23%, SciMark LU
    11% on the Atom. A three-address `lea` whose source stays live (the
    state machine's `lea -0x30(%eax),%ebx` of each character) remains the
    one instruction it is; copy hints for its result to a dying source's
    register were tried and dropped (CoreMark's Pentium model clocks
    +0.1%, executed instructions mixed: x86-64 CoreMark -0.8%, SHA-256
    +0.7% on both).
  - AArch64: register offset `[xn, xm]` or `[xn, xm, lsl #log2(size)]`,
    without displacement; a stack slot base becomes a register; a global
    plus a constant `adrp` and the access at `:lo12:` (see Global addresses).
  - PowerPC: X-form `lwzx`/`stwx`/... without shift or displacement; an
    unsupported shift stays one instruction whose result is the index;
    64-bit: a global plus a constant `addis` of the TOC pointer and the
    access at `@toc@l` (see Global addresses).
  - RISC-V: base + imm12 only, with the displacement folding; with Zba
    the address arithmetic `base + (i << 1..3)` is one `sh1add`..`sh3add`;
    a global plus any constant `auipc` and the access at `%pcrel_lo`.
- Update forms (pre- and post-indexed accesses, as LLVM's DAGCombiner
  `CombineToPreIndexedLoadStore` and `CombineToPostIndexedLoadStore`;
  `ISel::updates`, decided per block before its selection): an access at
  p computes its block's step `u = p + c` of a value computed anyway: a
  post form, the last access at p before u; a pre form, an access at u as
  its first use. The access defines u from a copy of p (coalesced where p
  dies there); stores of u itself keep the plain form. The targets (bits
  of `AddrModes::post` and `pre` by size, loads and stores, the steps
  that fit; `updateOk` refines them):
  - AArch64: `ldr x, [p], #c` and `ldr x, [p, #c]!` (9 bits, all sizes).
  - 32-bit ARM: `ldr r, [p], #c` and `[p, #c]!` of words, bytes and
    halfwords (8 bits); floats `vldmia p!, {d}` and `vldmdb p!, {d}`
    (`vstm`) of one register, stepping by its size only
    (`AddrModes::fpStep`).
  - PowerPC: `lwzu`, `lbzu`, `lhzu`, `lhau`, `ldu`, `lfsu`, `lfdu` and the
    stores (pre, 16 bits; `ldu`/`stdu` at multiples of 4, no `lwa` form).
  - m68k: `(an)+` and `-(an)` of an address register by the size.
  - SH-4: `mov.l @rm+, rn` loads and `mov.l rm, @-rn` stores by the size
    (`fmov.s` alike, doubles in two).
  - IA-64: post-increments by 9 bits; PA-RISC: `,ma` by 5 bits.
  PowerPC `daxpy`: `lfdu`, `lfdu`, `fmadd`, `stfd 0(p)`, `bdnz` (gcc's 5);
  AArch64 `p_copy32` `ldr w, [x1], #4`, `str w, [x0], #4`, `cmp`, `b.ne`.
  The step may be a register from outside the block (`u = p + r`;
  `AddrModes::postReg` and `preReg`, the register the access's last use):
  32-bit ARM `ldrh r, [p], rm` and `[p, rm]!` of words, bytes and
  halfwords; PowerPC `lhaux`, `lwzux`, `ldux`, `lwaux`, `lfdux` and the
  stores (the X forms' update opcodes). CoreMark's matrix product, whose
  column `B[k * N + j]` steps by `2 * N`, 32-bit ARM `ldrsh r, [p], #2`,
  `ldrsh r, [q], rs`, `mla`, `add`, `cmp`, `blo` (gcc's `ldrsh`, `ldrh
  [r10], r8`, 9 in all); PowerPC `lhau`, `lhaux`, `mullw`, `add`, `bdnz`.
  The other accesses at the step u take u as their base (`ISel::address`),
  not `p + r` again, which kept p live beside u and cost copies: SciMark's
  FFT butterfly on PowerPC 22 to 18 instructions (four `mr` fewer), G5
  `--cpu 970` 604 to 636 MFLOPS; other targets unchanged. Not yet: IA-64's `ld8 r = [p], r2` (its bundling and renaming know
  immediate post-increments only).
- Global addresses (AArch64, RISC-V 64; `ISel::dataStretch`, the
  backends state `dataFold` and `dataNear`): an access at a global plus a
  constant takes the low part of the address as its offset (`MF_DATA`):
  `adrp x, g+d` and `ldr`/`str [x, :lo12:g+d]`, scaled, so only where the
  global's alignment and d make g+d a multiple of the access size (else
  `adrp`/`add` and the access at d); `auipc t, %pcrel_hi(g+d)` and
  `ld`/`sd r, %pcrel_lo(t)` at any offset. A load computes the page in its
  integer destination, stores and float loads in the emitter's temporary
  (`x15`, `t2`). In each stretch of a block without calls the driver
  counts the uses of every global: a folded access costs one instruction
  more than an access from the address in a register, any other use (the
  address as a value, an indexed or misaligned access) two; above two, the
  first use materializes the address (`adrp`/`add`, `auipc`/`addi`) and
  the stretch shares it, rematerialized where the allocator spills it. A
  global's access alone 12 to 8 bytes, four fields of a struct global 48
  to 24 bytes; the test programs' `.text` (127 programs, `-O2`) AArch64
  787752 to 782084 bytes (-0.7%), RISC-V 64 624524 to 618268 (-1.0%),
  other targets unchanged; executed instructions under qemu (AArch64,
  RISC-V 64): Dhrystone -21%, -23%, Richards -7.3%, -9.5%, LINPACK
  -2.1%, -0.3%, SciMark -1.6%, -1.2%, the others within 0.2%. A global
  as the index register of an access counts too (two): `printf`'s store
  pair at `outbuf + n` (`strh` with `n` as the base and `outbuf` as the
  index, `strb` at the sum, `outbuf + n + 2` has no indexed form) built
  `outbuf`'s address twice, once uncounted; counted, the stretch shares it
  (AArch64 `printf("a=%d b=%d\n", x, x)` 284 to 276 bytes per call, the
  test programs' `.text` 744284 to 741644 bytes; RISC-V has no indexed
  accesses, other targets do not fold globals: unchanged).
  64-bit PowerPC (ELFv2) addresses everything TOC-relative as GCC does:
  `addis rX, r2, g+d@toc@ha` and the D-form access at `g+d@toc@l(rX)`
  (DS-form `ld`/`std`/`lwa` only where alignment and d keep the low part
  a multiple of 4), a load computing it in its destination, stores and
  float loads in `r12`; addresses are `addis`/`addi` (functions, jump
  tables, float constants as `lfd` at `@toc@l`). This replaced
  `bcl 20,31; mflr; addis; addi` at every use, whose `bcl` wrote LR and
  gave even leaves a frame saving it. r2 holds the TOC pointer: a function
  with TOC-relative accesses or direct calls has a global entry point
  `addis r2, r12, .TOC.-f@ha; addi r2, r2, .TOC.-f@l` and its local entry
  point 8 bytes on (`st_other` 3, ELFv2 ABI "Symbol Values"); calls enter
  at the local one (`R_PPC64_REL24`, rivr's linker adds the offset), calls
  through values set `r12` and restore r2 from 24(r1), `_start` sets r2
  from the PC, the JIT on an ELFv1 host enters main's local entry through
  a descriptor with the TOC pointer. Objects carry `R_PPC64_TOC16_HA`,
  `_LO`, `_LO_DS`, the global entry `R_PPC64_REL16_HA`/`_LO` against
  `.TOC.`, and a `nop` after a call of a global function (the linker's
  `ld r2, 24(r1)` behind a PLT stub). rivr's own images (executables,
  `-shared`, JIT) put the TOC pointer at the start of the text (`LS_GP`).
  ppc64be `-O2`: Richards' `qpkt` 85 to 58 instructions (no frame),
  `IdleTask.run` 102 to 71, `DevTask.run` 55 to 39, `WorkTask.run` 55 to
  49; the test programs' `.text` (82 programs) 607512 to 578688 bytes
  (-4.7%; `--cpu power8` 562604 to 549096, -2.4%); executed instructions
  under qemu: Richards -22.6%, Dhrystone -40%, SciMark -11.2%, LINPACK
  -7.9%, SHA-256 -2.5%, CoreMark -1.3% (see PERF.md, PowerPC).
  32-bit PowerPC keeps absolute `lis`/`addi` (pic: `bcl`) at each use.
- Memory operands (`-O1` and up; `ISel::memOperands`): the load folding of
  tree pattern selection (Aho, Ganapathi and Tjiang, TOPLAS 11(4), 1989),
  decided as LLVM's `SelectionDAGISel::IsLegalToFold` and
  `X86DAGToDAGISel::foldLoadStoreIntoMemOperand` do. Per block, a
  non-volatile load whose only user (debug markers aside) is in its block
  becomes that user's memory operand where the target's instruction for
  it reads memory (`memSource`); a load, an operation of it and the store
  of the result to the same address and size, each the only user of the
  one before, become one read-modify-write instruction (`memUpdate`; a
  backend lists its forms in a table, `RmwForm`: the IR operation, whether
  it commutes, the register and immediate instructions and their encoding
  fields, which selection and the emitter share). One
  memory operand per instruction; a compare folded into its branch or
  select reads it there; a sum an address takes apart keeps its operands
  in registers. Where selection would otherwise put the operand that dies
  into the destination (float sums and products) or use a three-address
  `lea`, a load folds only if the other operand dies there as well or is
  materialized for it (`ISel::dies`): else the copy of the live operand
  and the memory form are no shorter than the load and the register form.
  On Zen 5 the daxpy step `y[i] + a * x[i]` with both loads folded behind
  a `movaps` of the live `a` took 0.95-1.12 cycles per element, every
  other form 0.86-0.88 (an aligned loop over 100 elements), and LINPACK's
  rolled kernel lost 24% that way. Nothing between the load and the place it is now read, in
  the emitted order, may write what it reads: stores and vector stores by
  the optimizer's disambiguation (`mayAlias` in `comp/ir.h`, shared with
  redundant load elimination: distinct slots and globals, disjoint
  offsets of one base, objects no pointer of unknown origin reaches),
  calls and system calls unless the load reads a read-only global or a
  slot whose address does not escape, volatile accesses unless the object
  is private. A volatile load or store is never folded: it keeps its own
  access. Folded loads have no register, so debug locations of their
  values are unavailable; the decision skips debug markers, so `-g` does
  not change the code. The search from a load to its use is bounded (256
  instructions).
  - x86-64: `add`/`sub`/`and`/`or`/`xor`/`imul r, [m]` of 8-byte loads,
    and of 4-byte loads in the 32-bit forms where the users read only the
    low half or the value fits; `cmp r, [m]`, `cmp [m], r`, `cmp [m], imm`
    (also for compares with 0); `addsd`/`subsd`/`mulsd`/`divsd`/`minsd`/
    `maxsd`/`ucomisd` and their single forms (VEX with AVX); `add`/`sub`/
    `and`/`or`/`xor [m], r` and `[m], imm` of 1 to 8 bytes. Sums take the
    memory operand only where `lea` would add two registers (no scaled
    index, displacement or slot).
  - m68k: `add.l`/`sub.l <ea>,Dn` (`adda.l`/`suba.l` into address
    registers), `and.l`/`or.l`/`muls.l`/`divs.l`/`divu.l <ea>,Dn`,
    `cmp.l <ea>,Rn` (operands swapped and the condition mirrored),
    `tst.l <ea>`, `cmpi.l #,<ea>`, the 68881's `fadd`/`fsub`/`fmul`/
    `fdiv`/`fcmp` `.s`/`.d <ea>,FPn`; `add`/`sub`/`and`/`or`/`eor Dn,<ea>`
    and `addq`/`subq`/`addi`/`subi`/`andi`/`ori`/`eori #,<ea>` in
    `.b`/`.w`/`.l`.
- Optional ISA extensions, off by default so the code runs on the base
  ISA, enabled with `--cpu NAME+EXT+...` (or `+all`; NAME `generic` or empty for the target's baseline). A target maps each
  extension to the generic features it brings and to its own instruction
  forms. RISC-V (Zba, Zbb, Zbs and Zicclsm are mandatory in the RVA22U64 profile):
  - Zbb: `rol`/`ror`/`rori` and their W forms, `rev8` for byte swaps (and
    `srli` for 16 and 32 bits), `andn`/`orn`/`xnor` for an operand under
    `~`, `sext.b`/`sext.h`/`zext.h`. The W rotates sign extend; the zero
    extension a 32-bit rotate defines is only added when demanded bits
    show that users read more than 32 bits (`Inst::lowBits`, from `-O1`).
  - Zba: `sh1add`/`sh2add`/`sh3add`, and `add.uw` as a one-instruction
    `u32` zero extension.
  - Zbs: `bset`/`bclr`/`binv` for `x | (1 << n)`, `x & ~(1 << n)`,
    `x ^ (1 << n)`, `bext` for `(x >> n) & 1` (logical or arithmetic) and
    for a compare of `x & (1 << n)` with zero (the `and`'s only use),
    `bset` from `zero` for `1 << n`. These are exact for every `n`: the
    IR's word shifts take the count modulo 64 as the instructions do, so
    extensions of at least 6 bits and `& 63` on the count are left out.
    32-bit values need nothing more: the patterns are word operations of
    the IR, and the `u32`/`i32` normalization after them (`addiw` for a
    sign extension) stays; an `i32` `1 << n` is a sign extended shift in
    the IR, not a bit, so it only gets `bset` for the shift. With
    constants, `bseti`/`bclri`/`binvi` take single bits (all but one for
    `and`) beyond the 12-bit immediates, `bexti` a constant count (below
    an extension's width of the operand's own bit) and single-bit tests
    beyond `andi` (a `!=` of any bit). Constants are built as LLVM's
    RISCVMatInt does: `bseti` from `zero` for a single bit `lui` or
    `addi` cannot give, and a 32-bit `lui`/`addiw` value with the bits
    above bit 30 set by `bseti` or cleared by `bclri` where that is
    shorter. `tests/bits.rv` checks them against a reference by division.
    With `--cpu rva23`, executed instructions under qemu: CoreMark
    -1.4%, the vector test -1.5%, `mul32` -0.9%, Dhrystone -0.6%,
    SciMark, UTF-8 and LINPACK below 0.1%, SHA-256, Richards, image and
    Adler-32 unchanged.
  - Zicclsm: misaligned loads and stores to main memory work (perhaps
    slowly), so combined byte accesses stay wide, `lwu` and `rev8` for a
    big-endian word.
  - Zicbop (RVA23U64; RISC-V CMO 1.0): `FT_PREFETCH`, the `-O3`
    prefetches as `prefetch.r`/`prefetch.w` (for a store), the `ori` hint
    encodings with `rd` x0 (offset in `imm[11:5]`, `imm[4:0]` 1 or 3). A
    displacement that is a multiple of 32 folds into the offset, others
    compute the address. 256 bytes (four 64-byte blocks, the Za64rs size)
    ahead.
  - Zfa (RVA23U64; RISC-V Zfa 1.0): float constants of its 32-entry
    table (-1, the smallest normal, 2^-16 .. 2^16 steps, infinity, the
    canonical NaN) as one `fli.s`/`fli.d` instead of `li` and `fmv`,
    rematerialized and hoisted like those. `tests/opt/fli.rv`. `FRound`
    as `fround.s`/`fround.d` with the static rounding mode (RTZ, RDN,
    RUP, RMM, RNE; `froundnx` is not needed, rivr has no exception flags).
  - Zfhmin (RVA23U64) and Zfh (an RVA23 option; RISC-V Zfh 1.0): `flh`,
    `fsh`, `fmv.h.x`, `fmv.x.h` (zero extended by `zext.h` or two shifts)
    and `fcvt` between `h` and `s`/`d`; Zfh adds the `f16` arithmetic in
    `.h` forms (`fadd.h` .. `fsqrt.h`, compares, integer conversions).
  - V and Zvbb: scalable vectors for the loop vectorizer (above).
  - C (part of the baseline since the U74 runs below; `--cpu -c` removes it,
    as `-EXT` any extension of the baseline, the model or added before):
    the emitter replaces each 32-bit instruction that has a 16-bit form
    (as GNU `as` does; relocated ones stay), branches on x8..x15 against
    zero and jumps start as `c.beqz`/`c.bnez`/`c.j` in the relaxation,
    functions align to 2 bytes, objects carry `EF_RISCV_RVC`; the
    allocator takes `a0`..`a5` first (most 16-bit forms reach x8..x15
    only). Text 19% to 31% smaller (CoreMark 8312 to 5788 bytes at
    `-O1`, 5980 to 4134 at `-Os`; SciMark 10984 to 8744). On the K3 about
    as fast (CoreMark +1.7%, SciMark +5%, the image `adds` -17%). Jump
    tables align to their 4-byte entries (all targets, in the shared
    emitter): after 16-bit code a table at a 2-byte boundary made each
    entry load misaligned, which the U74 traps and emulates (U74 Core
    Complex Manual 3.4): Dhrystone with `+c` there 785 to 126 ms per 2
    million runs (97 without C).

  Zbb's `ctz`, `cpop`, `min` and `max` wait for IR operations and
  language builtins that use them; its `clz` could select `Clz`, which
  the backend does not do yet.

  x86-64 and i386 (`codegen/x86/`; VEX encodings of the Intel SDM vol. 2
  and the AMD APM vol. 3, W1 for 64 bits; `all` has all three on both
  targets; i386's ext mode runs on qemu's Haswell without TSX):
  - `bmi` (BMI1): `blsr`, `blsi`, `blsmsk` for `x & (x - 1)`, `x & -x`,
    `x ^ (x - 1)` (the shared single-bit matcher's lowest-set-bit forms:
    of `u32` the 32-bit forms, of `i32` with `movsxd` after them; a
    compare of `blsr`'s or `blsi`'s result with 0 takes its ZF, so
    `x & (x - 1) == 0` is one instruction and the branch); `andn` for
    `x & ~y` and `x & zext32(~y)` (no copy, no `not`; the `and` then takes
    no load). `bextr` is not selected: a constant field needs its control
    in a register (a `mov` of an immediate), no shorter than `shr`, `and`,
    and GCC does not use it either (only TBM's immediate form).
  - `bmi2` (BMI2): `shlx`, `shrx`, `sarx` for shifts by a register count
    (three operands, no copy and no `rcx`), `rorx` for rotates by a
    constant (a left rotate by `w - k`; no flags), `bzhi` for `x & ((1 <<
    n) - 1)` where `n` is known to be below the word (`bzhi` keeps every
    bit from 64 on, the IR's shift by `n % 64` none), also of 32 bits for
    a mask zero-extended from them. Shift counts drop the extensions and
    masks that keep their bits modulo the word (`bitNum`), also for the
    `cl` forms without BMI2 (x86-64: 132 bytes less in 26 programs; i386,
    whose 64-bit shifts mask their counts: 9727 bytes and 3525
    instructions less in 123 programs).
  - `lzcnt` (ABM): `Clz` as `lzcnt` of 64 or 32 bits, of 8 and 16
    bits `movzx`, `lzcnt`, `sub` (24 or 16); without it `bsr` (below).
    The `bulldozer` model implies it (AMD's Family 15h guide, 47414 rev.
    3.08: LZCNT new in the family, 9.7; BMI from models 10h, the
    Piledriver, 2.1); the Atom has none. Without ABM `lzcnt`'s encoding runs as `bsr`, so it must not
    be enabled for CPUs without it. qemu 11.1 decodes it only with BMI1
    (`decode_0FBD`), so the runner's i386 `bulldozer` mode runs qemu's
    `Opteron_G4` with `bmi1=on`.
  Over tests, tests/opt, tests/tools (executables) and the kernel suites
  (objects) at `-O2`, `--cpu +bmi+bmi2+lzcnt` against the baseline:
  x86-64 54 programs, 10273 bytes and 2874 instructions less (BMI1 alone
  67 bytes in 9 programs, BMI2 4646 bytes in 54, LZCNT 5503 bytes in the
  6 programs with `clz`, the math library's mostly); i386 128 programs,
  31309 bytes and 15106 instructions less (`shlx`, `shrx` and `andn` of
  the legalized 64-bit shifts). On the Ryzen 9 9950X3D (`PIN=14`, gcc 16.1,
  whose default is `-march=nocona` without BMI1, BMI2 or LZCNT): SHA-256
  474 MB/s for rivr `-O2` against 460 for gcc `-O2`, 513 for rivr
  `--cpu +bmi+bmi2+lzcnt` against 472 for gcc `-O2 -mbmi -mbmi2 -mlzcnt`
  (the `andn` of the rounds' choice function alone gives 510, `rorx`
  nothing measurable); the kernel suites stay within their run-to-run
  noise (UTF-8 `lead` and `latin1` vary by 10% either way).
  `tests/bmi.rv` runs the forms against references by loops (ext mode,
  natively), `tests/opt/bmi_x86.rv` checks them in the listing.

  Without LZCNT both targets declare `Clz` (`FT_CLZ`) for the 386's `bsr`,
  `clz(x) = (n - 1) - bsr(x)` as an `xor` with `n - 1` (GCC's form). `bsr`
  of 0 sets ZF and leaves its destination undefined (Intel SDM) or
  unchanged (AMD APM); rivr relies on neither: of 32 and 64 bits a `cmov`
  on ZF replaces it with `2n - 1` (LLVM's `ctlz` lowering: `xor` makes it
  `n`); without `cmov` (the i486 baseline) `cmp x, 1`, `sbb k, k` give
  `k = -(x == 0)`, `bsr d, x`, `or d, k` (-1 for 0), `neg`, `add 31`. Of
  8 and 16 bits `x` shifted to the top of 32 over a sentinel bit
  (`shl 32 - n`, `or 1 << (31 - n)`: bsr's index is `31 - n` for 0, the
  higher bits of `x` drop out), `bsr`, `xor 31`: no zero extension, no
  `cmov`. i386's 64-bit counts are the legalized pair. Against the generic
  binary search (5 or 6 steps of shift, compare, `setcc`, shifts, about
  50 instructions): x86-64 4927 bytes less (`clz.rv`, `mathlib.rv`, the
  math library in `nn16` and `scimark`), i386 5888; every other target's
  output unchanged. On the Ryzen 9 9950X3D (a loop of 82 M counts of
  log-uniform values with 0, `taskset`): x86-64 32-bit counts 4.17 to
  0.36 s, 64-bit 4.69 to 0.35 s, a dependent chain of them 13.49 to 3.23 s;
  i386 (no `cmov`) 3.94 to 0.68, 7.56 to 1.44, 12.68 to 3.90 s; `fmod`
  plus `remquo` of the math library over normal and subnormal arguments
  1.40 to 1.12 s (x86-64), 2.54 to 2.17 s (i386). The kernel suites
  stay within their noise (their loops count no zeros). On the Atom Z550
  (1.333 GHz pinned, no PROCHOT; Agner Fog: `bsr` 10 uops, latency 16)
  with `--cpu atom` (i386, `cmov`): 3.69 to 1.57 s, 7.29 to 3.04 s, the
  chain 3.90 to 1.64 s; the i486 baseline code there 3.81 to 1.74, 7.90 to
  3.48, 3.75 to 1.75 s, so `bsr` takes every model. The i486's `bsr`
  costs `7 + 3 (32 - n)` clocks for the highest set bit `n` (6 for 0;
  Intel486 data sheet, clock count summary note 14), 10 to 103, against
  about 95 for the search's five dependent steps (`setcc` 4, `movzx` 3,
  `shl cl` 3 clocks each): faster for every value from 16 up.
  `tests/clz.rv` runs every width against a reference loop (plain: x86-64
  `cmov`, i386 without; cpu: i686's `cmov`; ext: `lzcnt`; soft: the
  search), `tests/opt/clz_x86.rv` and `tests/opt/clz_i386.rv` check the
  forms in the listing.

  The index is a regular operand (`MInst::base`, `index`, `shift`). When a
  store's base, index and value are all spilled, more than the two scratch
  registers, register allocation adds the index to the base first through
  the target's `addIndex` hook (`lea`, `add ... lsl`, `add`).
- Backends with instruction selection, frame layout and direct binary
  encoding: RISC-V 64, AArch64, x86-64 (two-address forms, fixed registers
  for division and shifts, variable-length encoding) and ppc64le
  (condition-register compares, DS-form offsets, ELFv2 frames)
- A built-in linker that writes static ELF32 or ELF64 executables in either
  byte order (no libc). The
  runtime in `lib/std.rv` is written in rivr: printing (`print`, a
  string and a newline; `put` without it; `putc`; `printf`, `fprintf` and
  `snprintf`, see "Formatted output") on `std.io`
  (`open`, `close`, `read`, `write`), `std.sys` (`exit`, `abort`, `alloc`/`free`
  over 64 KiB demand-paged size-class slabs for 16..4080-byte blocks and direct
  `map`/`unmap` above, and pages: `map`, `protect`, `unmap`), `std.str` (`strlen`, `strcmp`) and `std.unwind` (throw's runtime) in `lib/std/`; `std.string`
  (`lib/std/string.rv`, see Strings below), `std.fmt` (`lib/std/fmt.rv`,
  printf into a `String`, see "Formatting into strings"), `std.regex` (`lib/std/regex.rv`, see
  "Regular expressions"), `std.bufio`, `std.args`, `std.vector` and `std.errno`
  (see "Tools' library") are added by the programs that use them. Those use the
  target's Linux system call numbers from `lib/sys/TARGET.rv`, which
  shares a table where targets share one (`generic.rv` for AArch64 and
  RISC-V, `powerpc.rv` for the PowerPCs, `o32.rv` and `n64.rv` for MIPS in
  both byte orders, `sparclinux.rv` for SPARC, `hppa.rv` for PA-RISC, 32 and 64-bit), with the `open` and `mmap`
  flags (`O_RDONLY` .. `O_APPEND`, `MAP_PRIVATE`, `MAP_ANONYMOUS`), which
  differ between architectures (`flags.rv` of asm-generic, Alpha its own,
  MIPS `mipsflags.rv`, SPARC `sparcflags.rv`, PA-RISC in `hppa.rv`); addresses the kernel
  returns become pointers through `usize`. System calls return `-errno` on
  every target.
- The math library `lib/math.rv` (1400 lines, 31 KB of x86-64
  code, its only table Payne-Hanek's 2/pi bits): C99's double functions
  under their C names, ported as they are from freely licensed C, each
  function naming its source: fdlibm 5.3 (`sin`, `cos`, the existing
  port), FreeBSD's msun (fdlibm's successor, as in Firefox's
  `modules/fdlibm`: `exp`, `log`, `log2`, `pow`) and musl 1.2.6 (MIT;
  FreeBSD's code restyled where it came from there: `tan`, `asin`,
  `acos`, `atan`, `atan2`, `expm1`, `log1p`, `log10`, `cbrt`, `hypot`,
  `fmod`, `remquo`, `remainder`, `scalbn`, `ldexp`, `frexp`, `modf`,
  `nextafter`, `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh`).
  `floor`, `ceil`, `trunc`, `round`, `rint` and `nearbyint` (and their
  `f` forms) are the `fround` builtin: one instruction where the target
  has it (RISC-V Zfa `fround`, AArch64 `frintz`/`frintm`/`frintp`/`frinta`/`frintn`, x86-64 SSE4.1
  `roundsd`/`roundss`, POWER6/POWER8 `frin`, `friz`, `frip`, `frim`
  except to even), else the expansion's integer code;
  `fabs`, `copysign`, `signbit`, `isnan`, `isinf` and `isfinite` work on
  the bits, `sqrt` is the builtin. The f32 forms (`sinf` .. `tanhf`, 30)
  round the double function's result once: exact where it is, else
  faithful; `expf` and `tanhf` (GELU and softmax of `lib/nn16.rv`) have
  their own single precision code in double arithmetic: `expf` glibc's
  (ARM optimized-routines, Szabolcs Nagy) x = (k + r) ln2 / 32, a table
  of 2^(i/32) and a cubic for 2^(r/32), at most 0.502 ulp and glibc's
  bits; `tanhf` CORE-MATH's (Sibidanov, glibc 2.41+) odd rational of
  degree 15/14 with one division, correctly rounded, saturating beyond
  |x| > 9.01. Against the double functions on x86-64 (`kernels.sh nn16`,
  scalar) gelu went from 88 to 148 and softmax from 54 to 117 Melem/s. Results are those of rounding to nearest; there is no fenv, so
  no exception flags. Out arguments are pointers as in C (`frexp(x, &e)`).
  One change to the sources: fdlibm's `pow` for |y| > 2^31 with |1 - x| <=
  2^-20 multiplies x - 1 (up to 33 bits) by a 24-bit head of 1/ln2, which
  rounds and costs up to hundreds of ulps
  (`pow(0x1.00000307eec25p+0, -0x1.c62d094725432p+31)` was 626 ulp off);
  a 20-bit head makes the product exact. `make ulp` (`tests/libm/ulp.sh`,
  `TARGET=i386` for the x87 code, `OPT`, `FLAGS`) links the library as an
  object, its symbols prefixed `rv_` by `llvm-objcopy`, with
  `tests/libm/ulp.cc`, which measures each function against the host's
  long double libm (the f32 forms against the double one) over special
  values, any bits, log-uniform and function specific sweeps (pow's y for
  results across the range, x near 1, negative x with integers, C99
  F.9.4.4's cases) and checks the exact functions against the host's bit
  for bit. Maximal errors in ulps, x86-64 at `-O2`, 1 to 2 million
  arguments each (i386's x87 code, `-O0` and code without target features
  give the same bits): `sin` 0.825, `cos` 0.836, `tan` 0.836, `asin` 0.846, `acos`
  0.888, `atan` 0.762, `atan2` 1.330, `exp` 0.862, `expm1` 0.806, `log`
  0.890, `log2` 0.733, `log10` 0.680, `log1p` 0.786, `pow` 0.823, `cbrt`
  0.666, `hypot` 1.014, `sinh` 1.637, `cosh` 1.252, `tanh` 2.045, `asinh`
  1.538, `acosh` 1.947, `atanh` 1.583; the f32 forms 0.5 (`expf` 0.502); the others
  exact. Those above 1 ulp round an intermediate by design (the quotient
  y / x, the sum under `sqrt`, `expm1` or `log1p` in musl's hyperbolics,
  which it documents with up to 2 ulp); the musl ports give musl's C bits
  for 2 million arguments each, `exp`, `log`, `log2`, `tan` and `pow`
  (outside the changed branch) FreeBSD's. `tests/mathlib.rv` checks the
  bits of every function on every target. Public functions are global
  symbols under their C names: C linked with a library object gets
  rivr's `sin` instead of libm's. The benchmarks keep the C side on libm:
  `tests/bench/libsyms.sh` makes the public functions of a suite's `needs:`
  libraries local symbols of its rivr objects (`llvm-objcopy
  --localize-symbol`), so SciMark's C FFT calls libm's `sin`.
- Static executables and JIT are two outputs of one pipeline. `compile()`
  (`comp/compile.cc`) produces machine code, read-only data and
  relocations in memory. `link()` (`codegen/link.cc`) places them at any
  address. The static mode links at the image base and writes an ELF file.
  `--jit` maps the code and data together, links them at the mapped
  address, makes the code read-only and executable (never writable at the
  same time), flushes the instruction cache, and calls `main` through the
  host ABI. The process exits with `main`'s result, as the executable's
  `_start` does. A `main(isize argc, **u8 argv)` gets the arguments after
  `--` on rivr's command line, `argv[0]` the name of `main`'s source
  file as given, a null after the last (`jitCallMain`).
- Process start (`Target::emitStart`, the executable's `_start`): `main`
  is called, its result (or 0) is the `exit` system call's code. Only a
  `main` with parameters gets code that fetches `argc` and `argv`; a
  `main()` gets the same `_start` byte for byte. The kernel's ELF loader
  (`create_elf_tables` in `fs/binfmt_elf.c`) writes `argc` as a word
  (`elf_addr_t`), then the `argv` pointers, a null, `envp`, the auxiliary
  vector; `start_thread` sets the stack pointer per architecture. Where
  `argc` is, as glibc's `start.S` (or musl's `crt_arch.h`) reads it, and
  rivr's extra code:

  | Target | `argc` at entry | `argv` | extra code in `_start` |
  |---|---|---|---|
  | x86-64 | `[rsp]` | `rsp + 8` | `mov edi, [rsp]` (zero extends), `lea rsi, [rsp+8]` |
  | i386 | `[esp]` | `esp + 4` | `lea eax, [esp+4]`, 3 x `push eax`, `push [esp+12]` (stack args, `esp` 16-byte aligned at the call) |
  | AArch64 | `[sp]` | `sp + 8` | `ldr x0, [sp]`, `add x1, sp, 8` |
  | RISC-V 64 | `0(sp)` | `sp + 8` | `ld a0, 0(sp)`, `addi a1, sp, 8` |
  | ARM | `[sp]` | `sp + 4` | `ldr r0, [sp]`, `add r1, sp, #4` |
  | PowerPC | `0(r1)` | `r1 + 4` / `+ 8` | `lwz`/`ld r3, 0(r1)`, `addi r4, r1, 4`/`8` (glibc's `libc-start.c`: the static case reads the stack) |
  | Alpha | `0(sp)` | `sp + 8` | `ldq a0, 0(sp)`, `lda a1, 8(sp)` |
  | MIPS o32/n64 | `0(sp)` | `sp + 4` / `+ 8` | `lw`/`ld a0, 0(sp)`, `addiu`/`daddiu a1` in the call's delay slot |
  | SPARC V8 | `[sp + 64]` | `sp + 68` | `ld [sp+64], o0`, `add` to `o1` in the call's delay slot |
  | SPARC V9 | `[sp + 2047 + 128]` | `+ 136` | `ldx`, `add` in the delay slot (`start_thread`: one register window save area below, the stack bias) |
  | m68k | `(sp)` | `sp + 4` | `pea 4(sp)`, `move.l 4(sp), -(sp)` (stack args) |
  | SH-4 | `@r15` | `r15 + 4` | `mov.l @r15, r4`, `mov r15, r5`, `add #4, r5` in the `jsr` delay slot |
  | PA-RISC 1.1, 2.0 | `r25` | `r24` | `copy r25, r26`, `copy r24, r25` in the `bl` delay slot (`start_thread` in `asm/processor.h` loads them) |
  | IA-64 | `[sp + 16]` | `sp + 24` | `alloc` with two outputs, `adds r33 = 16, sp`, `ld8 r32 = [r33], 8` in the call's bundle: no extra bundle (T2's glibc `crt1.o`: Linux 7.3 and glibc 2.44 have no IA-64 any more) |
  | i860 | `0(r2)` | `r2 + 4` | `ld.l 0(sp), r16`, `adds 4, sp, r17` in the call's delay slot (the port's `start_thread` and musl `crt_arch.h`) |
  | AVR | - | - | freestanding: `main` with parameters is an error |
- `-c` writes a relocatable ELF object for the system linker (GNU `ld`,
  `ld.lld`, or `gcc` with libc). It contains unlinked code and data with
  RELA relocations in each target's standard types, for example
  `R_X86_64_PLT32`, `R_AARCH64_ADR_PREL_PG_HI21` with `ADD_ABS_LO12_NC` or
  the access's `LDST8`..`LDST128_ABS_LO12_NC`, `R_RISCV_PCREL_HI20` with
  its `PCREL_LO12_I` or `_S` label, `R_PPC64_TOC16_HA` with `TOC16_LO`/`_LO_DS` (i386: REL relocations as
  its psABI has them, the addends in the relocated fields, `Target::elfRel`,
  which GNU `ld` needs; it ignores RELA addends there). With `-g`, the debug
  sections carry relocations for their addresses and section offsets.
  - An object exports the `pub` functions and globals of its sources (and
    `main`) and needs no `main`, so C code can call rivr functions as a
    library. Everything else is a local symbol, emitted only when reachable
    from them; the built-in helpers too, so they cannot clash with libgcc.
  - An object with `main` carries a weak `_start`, so it links standalone
    into a static executable, while a C runtime's `_start` takes precedence.
  - `main` without a result returns 0, also to a C runtime.
  - A C runtime calls `main(isize argc, **u8 argv)` as C's `int main(int,
    char**, char**)`: `argc` is a C `int` there, whose upper half the
    x86-64, AArch64, IA-64 and PA 2.0 conventions leave unspecified (the
    host's glibc passes it zero extended, checked on x86-64).
- rivr functions follow each platform's C calling convention, including
  how narrow integers are passed. x86-64 and AArch64 leave the upper bits
  of narrow arguments unspecified, so rivr extends `i8`..`u32` and `bool`
  parameters on entry. RV64 sign-extends 32-bit values, `u32` too, so
  rivr converts `u32` arguments and results at calls, returns and entry.
  PowerPC, 32-bit ARM (AAPCS rule B.2: the caller extends) and SPARC
  extend by type, which is how rivr keeps narrow values anyway.
- Every target uses a PC-relative code model for calls and data (ppc64 data
  relative to its TOC pointer r2, which it sets from the function address
  in r12 as ELFv2 has it; ppc32 and sparc
  use absolute addresses, which wrap in 32 bits, unless `--pic`, sparc64
  absolute ones in the form of the load address (GCC's code models,
  see SPARC), PC-relative with `--pic`; Alpha
  addresses data from a gp it computes from the PC; i386, m68k, SH-4,
  PA-RISC 1.1, i860, IA-64 and MIPS (see below) absolute ones unless
  `--pic`). The code runs at any address, which `--image-base` tests for
  the static mode; position independent (with `--pic` where that
  differs), `-shared` links it into shared objects (see Shared objects).

i386 backend (`codegen/x86/`, `--target i386`; the x86-64 backend in a
32-bit mode, `codegen/x86/i386.cc` for what differs):

- Shared with x86-64: one operation set, instruction selection and
  encoder. The 32-bit mode drops REX prefixes (operations are 32 bits
  wide, `cqo` becomes `cdq`), addresses data and functions absolutely
  (`mov r, imm32`, `[disp32]`; `R_386_32`, calls `R_386_PC32`) instead of
  RIP relative. A jump table without a PC base (not `--pic`) holds
  absolute addresses (`R_386_32` of the function plus the target's
  offset) and is one `jmp *table(, i, 4)` instead of `mov $table`, the
  load of the offset, `add` and `jmp *reg` with two registers:
  CoreMark's `core_state_transition` saves two callee-saved registers
  less (50 million instructions less). A global
  indexed by a register is `[disp32 + index * scale]` (`K(,%esi,4)`)
  instead of the address in a register, which i386 has few of (not on
  x87 operations or accesses without another operand, whose index would
  have to be operand 0). With
  `--pic` (implied by `-shared`) they are relative to a PC base register
  that a call of `__x86.get_pc_thunk.REG` sets (see Shared objects). Alignment
  padding is `lea 0(%esi), %esi` in its 3, 4, 6 and 7-byte forms (2: `mov
  %esi, %esi`), one instruction per 7 bytes: the long `nopl` came with the
  P6 (SDM, NOP), and single-byte `nop`s were 5.5% of CoreMark's executed
  instructions (485 of 8849 million), run where code falls into a loop.
- The baseline is the i486: `bswap` for byte swaps, `xadd`/`cmpxchg`
  available; no `cmov`, so selects take the generic expansion.
  `--cpu +cmov` (P6) enables word selects by `cmov`.
- Registers: `eax`, `ecx`, `edx`, `ebx`, `ebp` are allocated (the
  byte-addressable ones first), `esi` and `edi` are the spill scratch
  registers, saved by the frame when used (callee saved, like `ebx` and
  `ebp`). With so few, the allocator takes the scratch registers too
  (`RegInfo::scratchFree`: spilled values go through short-lived
  temporaries, reserving them only if a temporary finds no register),
  seven registers; likewise `FP5`/`FP6` and `xmm6`/`xmm7`.
  `setcc` results and the values of byte stores are restricted to
  `eax`-`ebx` (`MFunc::vsub`, a register subset per vreg as LLVM's
  `GR8_ABCD` class: the allocator only picks or evicts in it, and other
  values overlapping such ones prefer registers outside it). A byte
  operand still in `ebp`, `esi` or `edi` (a spilled value reloaded into
  a scratch register) goes through `al` with `eax` exchanged around the
  instruction (`xchg` leaves the flags alone); zero and sign extension
  from them by `and` and shifts.
- System V i386 calling convention: all arguments on the stack in 4-byte
  steps (a 64-bit pair low word first, aggregates as their memory image),
  results in `eax`, `edx:eax`; aggregates are returned through memory at
  a hidden pointer that the callee pops (`ret 4`, the caller re-adjusts
  `esp`) and returns in `eax`. rivr's several results take `eax`, `edx`,
  `ecx`, a float result `st(0)`. Outgoing arguments are stored into an
  area at the stack pointer (no pushes), the frame keeps `esp` 16-byte
  aligned at calls as the current psABI expects. `double` and 64-bit
  integers are 4-byte aligned in structs (the C layout, like SH-4's).
- System calls: `int 0x80` with the number in `eax`, the arguments in
  `ebx`, `ecx`, `edx`, `esi`, `edi`, `ebp`.
- 64-bit integers are split into register pairs by the generic
  legalization (`comp/legalize.cc`), as on 32-bit ARM.
- Floating point on the x87, through a stackifier (`codegen/x86/x87.cc`,
  the method of LLVM's `X86FloatingPoint` pass): selection and the
  register allocator see seven virtual registers `FP0`-`FP6` (`RC_X87`,
  all caller saved; `FP5`/`FP6` are the spill scratch ones), then the
  pass turns them into stack code from the liveness of each instruction:
  operands come to `st(0)` by `fxch` or are copied by `fld st(i)` where
  they live on, the arithmetic takes the `st(0), st(i)` form, its
  reversed (`fsubr`, `fdivr`) or popping one (`faddp st(i)`) by which
  operands die, dead values leave by `fstp st(i)` (which moves the top
  into their slot). Blocks joined by edges form bundles (connected
  components of block entries and exits, LLVM's EdgeBundles) with one
  fixed stack order for the registers live into any of their blocks:
  the first block entering or leaving one fixes it, the others shuffle
  to it before their branches (two `fxch` per position, from the bottom),
  popping dead registers and loading `fldz` for missing ones. Calls see an
  empty stack, results and returns use `st(0)`. Spills are 80-bit
  (`fstp tbyte`), as intermediates may lie outside the double range.
  Debug information marks values in x87 registers unavailable (their
  stack position changes).
- Precision by default: values stay in the x87's 80-bit registers (64-bit
  significand, 15-bit exponent), as GCC's default for GNU C and C's
  `FLT_EVAL_METHOD` 2: no rounding after each operation, no scaling, the
  precision control left at its Linux default (64 bits; only conversions
  to integers switch to truncation). A value rounds to its type where the
  program observes it: stores of its type (`fst` rounds to the
  destination format; globals, arrays, fields, arguments on the stack,
  bit casts through memory), conversions with `as` (to `f32`; to `f64`
  unless the operand holds no more than its type: a load, constant,
  argument or conversion; to integers `fistp` truncates the extended
  value) and `as` to the same type (the library's rounding points; Intel
  SDM vol. 1, chapter 8: the precision control applies to the arithmetic,
  `fst` rounds to the destination format). Comparisons, `min`, `max`, `sqrt`,
  negation and selects take the extended values, results return in
  `st(0)` unrounded (the i386 ABI's C callers keep them so too); spills
  are 80-bit, so results do not depend on register allocation, also
  across calls. A stored value that the optimizer forwards to a later
  load (store-to-load forwarding, promoted locals) stays extended, as in
  GCC; conversions to integers truncate the extended value, the 64-bit
  ones too (until their inline form the helpers took a rounded `f64`).
  Contraction is not formed (on the x87 the fused form
  is the same product and sum, the IR stays plain). The library rounds
  where its algorithms need doubles: `lib/math.rv` (a sum's bits and its
  residual, Dekker's split), the digits of `printf`, the prelude's soft
  `fmaf` and `u64` conversions. Its errors (`tests/libm/ulp.sh` with
  `TARGET=i386`, 20000 arguments per sweep) mostly drop to about 0.5 ulp:
  `sin` 0.81 to 0.53, `cos` 0.79 to 0.53, `tan` 0.78 to 0.57, `exp` 0.86
  to 0.52, `log` 0.79 to 0.51, `pow` 0.80 to 0.50, `tanh` 1.85 to 0.50,
  `sinh` 1.61 to 0.55, `asinh`, `acosh`, `atanh` 1.38-1.62 to 1.27-1.28;
  `atan2` 1.24 to 1.33, the `f32` forms unchanged. Executed instructions
  (`qemu-insns.sh i386`): LINPACK 15866673 to 10850299 (-31.6%), SciMark
  21782806 to 16653974 (-23.5%), `vector` 5415272 to 5350984 (`--cpu
  i586`: 16362730 to 11274411, 22402353 to 16684307, 5421572 to 5366520),
  the others unchanged; `tests/excess.rv` shows the semantics.
- Precision with `-mieee` (the target option, `tests/run.sh` passes it to
  the tests that compare bits through `// flags-i386:`): every result is
  the IEEE result of its type, as on the other
  targets. A function with x87 arithmetic sets the precision control to
  53 bits on entry (`fnstcw`/`fldcw`, the caller's word restored before
  each return; constants from read-only data); each result goes through
  a store and load in its format (skipped where stores of that format are
  its only users), which gives the format's exponent range (overflow,
  subnormals) and the f32 rounding, a double rounding from 53 bits that
  is innocuous for `+`, `-`, `*`, `/` and `sqrt` as 53 >= 2 * 24 + 2
  (Figueroa, "When is double rounding innocuous?", 1995). The store
  would round a subnormal f64 product or quotient a second time: those
  operations run on one operand scaled by 2^-15360 (an 80-bit constant),
  where the x87's denormals round at the double's subnormal grid with the
  precision control at 53 bits, and the result is scaled back by 2^15360
  (the strictfp scaling of HotSpot's x87 code); sums are exact where
  subnormal and square roots never are. The two factors are values of
  the function loaded once at its entry (`fld tbyte` is slow; loops keep
  them in registers, 2.2x LINPACK). This costs two multiplications per
  f64 product or quotient and a store and load per result, which the
  default (as GCC's x87 code) does not pay.
- x87 arithmetic takes a load as its memory operand (`fadd qword [m]`,
  `fsubr`/`fdivr` where the load is the left operand; a quotient then
  scales its denominator up instead).
- Conversions: `fild`/`fistp` through a stack slot (an unsigned word as
  the low half of a 64-bit integer), truncation by a control word with
  round toward zero around `fistp`, with SSE3 by `fisttp`, which
  truncates without it (Intel SDM vol. 2A, FISTTP). The control word is
  costly (Agner Fog's tables): `fldcw` takes 8 clocks on the Pentium, has
  a latency of 10 on the Pentium II and III and a reciprocal throughput
  of 8 on the Atom and 3 on Bulldozer, two per conversion. Conversions
  between floats and 64-bit integers are inline on every level, as the
  x87 has them (`FT_FCVT64`: legalization keeps `IToF` of a word pair and
  the two halves of `FToI` as operations, and unsigned word conversions,
  instead of calls of the prelude's `__floatdidf` .. `__fixunssfdi` and
  `__fixunsdfsi`; the other 32-bit targets keep the helpers). `f64` to
  `i64`: `fld qword` (a load folded into it, also one both halves read;
  an SSE value through memory), `fldcw`, `fistp qword` to a slot,
  `fldcw`, two `mov` of the words (with SSE3 `fld`, `fisttp`, two
  `mov`). `u64` from 2^63 on converts as x - 2^63 (`fld st(0)`, `fsub
  dword` of 2^63) beside x, both under one control word switch, and
  `sar`, two `and` and two `or` take x - 2^63's words with the top bit
  where x's signed conversion gave the indefinite 2^63 (the SSE sequence
  of x86-64): 17 instructions with the switch, 15 with `fisttp`. `u32`
  from an SSE register by that SSE sequence on words (`cvttsd2si` of x
  and of x - 2^31), from the x87 as the low word of the 64-bit
  conversion. `i64` to floats: the words to the slot, `fild qword`
  (exact, the 64-bit significand holds every `i64`; from memory where
  both words are loads of one place), the result rounded once by the
  store to its type (`fstp`, `fld` or the load into SSE), also in the
  default mode (a conversion's result is of its type). `u64` adds 2^64
  where its top bit is set, an `f32` operand its mask selects (`sar`,
  `and` 0x5F800000, a store beside the words, `fadd dword`): exact at
  64-bit precision. Under `-mieee` a caller may have set 53 bits, where
  that sum rounds once and the store to `f32` again (2^62 + 2^38 + 1
  goes to 2^62 instead of 2^62 + 2^39), so an `f32` result switches to
  64-bit precision around `fild` and `fadd`; `f64` results round once at
  either precision. `tests/fcvt64.rv` and `tests/fcvt64ieee.rv` check the
  edges against the helpers' results (and x86-64's, ppc's). Out of range
  and NaN (target-specific): signed results are the indefinite integer
  (0x8000000000000000, 0x80000000 for words), `u64` ones from 2^64 and
  NaN 0x8000000000000000, of negative values the signed conversion's
  bits, as x86-64's; `u32` the low word of the 64-bit conversion on the
  x87, 0x80000000 from SSE registers; the helpers gave other bits (two
  32-bit conversions). Executed instructions under qemu, before to after,
  of a kernel converting 4096 `i64` to `f64` (scaled sum) and 4096 `f64`
  to `i64` (truncated sum) 200 times (gcc 16.1 `-O2` on the same C loops
  at the same level): `--cpu i686+sse2` 71430641 to 18385802 (gcc
  `-march=pentium4 -mfpmath=sse` 16644692), `+sse3` 16747398 (gcc with
  `-msse3` 15005086), `i686` 80445565 to 17570900 (gcc `pentiumpro`
  13365494), `i586` 91095254 to 17775572 and in Pentium model clocks
  (`p5cycles.cc`) 146895740 to 35274919 (gcc `pentium` 13365704 and
  30566792); the conversions match gcc's instructions, the rest of the
  gap is the 64-bit sum (`add`/`adc` of the stored words, which gcc takes
  as memory operands). SciMark has no 64-bit conversions in its kernels
  (their code is unchanged; gcc's one `fisttpll` with SSE3 is in the C
  driver's timing): 15589395 to 15588379 (`+sse3` 15588373) executed
  instructions, the printing's conversions. Compares: `fucom`/`fucomp`/`fucompp`, then `fnstsw ax` and
  tests of the condition codes in `ah` (`test ah, 0x41` for `<`, `and ah,
  0x44; cmp ah, 0x40` for `==`), as GCC's code without `sahf`: qemu
  11.0.2 computes the carry flag of `sahf` wrongly when the flags before
  came from a logical operation (`or edx, 1` then `fucom`, `fnstsw ax`,
  `sahf`, `setae` gives 1 for `0 < 2^31`; with `-one-insn-per-tb` it is
  right, as on the host). `--cpu +cmov` (P6) uses `fucomi`/
  `fucomip` instead, which set the flags directly. Float constants: `fldz`,
  `fld1`, else loads from a read-only pool; constant stores of floats are
  integer stores of their bits.
- Extensions (`--cpu +EXT`), the units of the CPUs that brought them;
  the last vector unit named holds the vectors, `all` is SSE3 with
  `cmov`:
  - `mmx` (Pentium MMX): 8-byte vectors of 8 to 32-bit integers in
    `mm0`-`mm7`, the x86-64 backend's MMX selection; splats by unpacks
    only (`pshufw` came with SSE and AMD's MMX extensions). The mm
    registers alias the x87 stack: selection marks their instructions
    (`MF_TGT`), which then define all x87 registers for the allocator (the
    scratch `FP5` and `FP6` too, which it allocates where no x87 value
    spills), so no x87 value lives across them. `emms` (`femms` with
    3DNow!) goes between MMX code and the x87 code, calls, returns and
    stackifier shuffles at block edges after it, on x86-64 too
    (`X86::placeEmms`, after scheduling): the points are a minimum cut
    (Edmonds and Karp) between the ends of MMX code and those needs,
    weighted by block and edge frequencies propagated from the static
    branch probabilities (Wu and Larus' Algorithm 1): partial redundancy
    elimination as a minimum cut (Cai and Xue, CGO 2003) after lazy code
    motion (Knoop, Rüthing and Steffen, PLDI 1992). A need ends the MMX
    state, so a loop that cleans before its calls is not dirty at its head
    through the back edge; a point in a loop costs at least the loop's
    entry, so MMX code before a loop is ended before it; among equal costs
    fewer instructions win, then the point nearest the MMX code; an edge
    from a branch into a join gets a block of its own for it. `emms` only
    empties the tag word and keeps the mm registers (Intel SDM vol. 2), so
    an early one is correct; a check of the result rejects any path from
    MMX code to a need without one (`tests/opt/emms.rv`). Under qemu
    Richards' benchmark executes 3 instead of 13.2 million `emms`.
  - `3dnow` (K6-2): MMX with f32 pairs, every 3DNow! instruction an IR
    operation means (AMD 3DNow! Technology Manual, 21928G): `pfadd`,
    `pfsub`, `pfmul`; `pfmin`/`pfmax` for `FMin`/`FMax` (`a < b ? a : b`
    and `a > b ? a : b`, as the IR defines them; two zeros give `+0`);
    masks by `pfcmpeq`, `pfcmpgt` and `pfcmpge` (`a < b`, `a <= b` with
    swapped operands) and `pand`/`pandn`/`pxor`; `pi2fd` for `IToF` of
    values of at most 25 signed bits (it truncates, so larger integers
    stay scalar), `pf2id` for `FToI` (truncating; i386's words); `pfacc`
    for the final sum of `f32` partial sums. Constant splats load their
    bits by `mov` and `movd` (zero by `pxor`), other x87 scalars reach the
    lanes through memory. With `-ffast-math` (`VC_FAPPROX`) vector
    `FDiv` and `FSqrt` by the estimates and one Newton-Raphson step of
    21928's chapter 3 "Division and Square Root" (the refined reciprocal
    is the correctly rounded one for about 99% of the arguments and 1 ulp
    off otherwise, the reciprocal square root for 87%; the product takes
    another rounding): `pfrcp` and `pfrsqrt` estimate the low lane only
    (chapter 2: a scalar result in both halves), so the high lane is
    moved down (`psrlq` by 32, with `3dnowext` `pswapd`), estimated, and
    `punpckldq` joins the two, as the iteration steps need each lane's
    own estimate; `a / b` is `a * X2` with `X1 = pfrcpit1(b, X0)`, `X2 =
    pfrcpit2(X1, X0)`; `sqrt(x)` is `x * X3` with `X1 = pfmul(X0, X0)`,
    `X2 = pfrsqit1(X1, x)`, `X3 = pfrcpit2(X2, X0)`, and 0 where `x <= 0`
    (`pfcmpge` against zero, `pandn`): on the hardware `pfrsqrt(0)` is the
    largest normal (table 18) and the product is 0, but an IEEE estimate
    (qemu's, which computes `1/sqrt` exactly and treats the iteration steps
    as moves; SSE's `rsqrtps` later) is infinite and the product NaN.
    `1.0 / b` and `1.0 / sqrt(x)` take no product (the splat of 1.0 is
    left out), `a / sqrt(x)` of a square root only this division uses is
    `a` times the reciprocal square root. Without `-ffast-math` 3DNow! has
    no vector division or square root (both are correctly rounded); `pfsubr` (a subtraction
    copies its minuend into the destination as the other two-address
    operations; the reversed form would save that copy only where the
    minuend stays live and the subtrahend dies, not selected yet);
    `pavgusb`, `pmulhrw` (no IR operation means them). Executed
    instructions under qemu (`tests/bench/qemu-insns.sh i386` with
    `--cpu k6+3dnow` on the Athlon model, before to after): vector 5456203
    to 5455738, the other benchmarks the same (their float code is `f64`
    or scalar); `k6+3dnowext` the same as `k6+3dnow`; x86-64 `+3dnow`
    vector 492229 to 492121; i386 and x86-64 without extensions and `ppc`
    unchanged.
  - `3dnowext` (K6-2+, K6-III+, Athlon; implies `3dnow`): AMD's five
    extensions (AMD Extensions to the 3DNow! and MMX Instruction Sets,
    22466D): `pswapd` moves the high lane down for the estimates of
    `-ffast-math`; the others are not used yet: the vectorizer's float
    sums need no differences of lanes (`pfnacc`, `pfpnacc`), and
    the IR has no conversions of 16-bit lanes (`pi2fw`, `pf2iw`: in 32-bit
    lanes `pi2fd` and `pf2id` convert the same values; folding a sign
    extension into `pi2fw` needs loads widened into 32-bit MMX lanes,
    which the unit lacks). The Athlon's MMX extensions (`pshufw`,
    `pmovmskb`, `pminub`, ...) are a separate extension.
  - `sse` (Pentium III): f32 scalars in `xmm` registers (SSE arithmetic,
    `ucomiss`, `cvtsi2ss`/`cvttss2si`, constants from memory, `andps`/
    `xorps` for abs and negation), f64 stays on the x87; f32 vectors of 16
    bytes (`addps` .. `divps`). SSE's integer operations work on mm
    registers only, so no integer lanes; moves and bit operations take
    the `ps` forms (`movups`, `movaps`, `xorps`, `shufps` for splats), not
    SSE2's.
  - `sse2` (Pentium 4): f64 scalars in `xmm` too, `movd` for bit casts of
    f32, and the vector unit of the x86-64 baseline (all integer lane
    widths up to 32 bits, f32 and f64 lanes, compares, widening and
    narrowing accesses); no 64-bit integer lanes as rivr's words are 32
    bits. Results to and from the ABI's `st(0)` go through memory.
  - `sse3` (Prescott; implies `sse2`): `fisttp`, the x87's truncating
    store to integers, for all conversions to integers on the x87 (the
    64-bit ones, and the words of floats the x87 holds), without the
    control word switch around `fistp`. In the `atom` and `bulldozer`
    models (Agner Fog's tables list the Atom's `fisttp`; Family 15h has
    SSE3, CPUID Fn0000_0001_ECX bit 0).
  - `ssse3` (Conroe; implies `sse3`): `pshufb` byte permutes and splats
    (enabling stride-3 interleaved kernels such as `rgb_ycbcr`) and
    `pabsb`/`pabsw`/`pabsd`. In the `atom` model.
  - `sse4.1` (Penryn; implies `ssse3`): `pmulld`, `pmin`/`pmax` across
    8/16/32-bit lanes, `pmovzx`/`pmovsx` widening loads, `ptest`, and
    `roundss`/`roundsd`. In `all`.
  - `cmov` (P6): word selects by `cmov`, float compares by `fucomi`.
  - `bmi`, `bmi2`, `lzcnt`: the scalar forms of x86-64 (see the optional
    ISA extensions), in 32-bit operand size; in `all` (over the tests and
    kernels 29721 bytes less in 122 of 208 programs than `all` with SSE2
    and cmov alone and `clz` by binary search).
  With 8 `xmm` registers, a function with SSE vectors gives all eight to
  them and keeps its scalar floats on the x87 (they reach a lane through
  memory); otherwise scalar floats use `xmm0`-`xmm5` (`xmm6`, `xmm7` the
  spill scratch). x86-64's selection serves all units: one operation
  table, unit flags, and the encoder's 32-bit mode (no REX, `ps` forms for
  SSE without SSE2).
- Tests run under `qemu-i386 -cpu 486`; the ext mode (`all`) on Haswell
  (without TSX), the vector tests also with `mmx` on the Pentium II, `3dnow` and
  `3dnowext` on the Athlon, `sse` on the Pentium III and `sse2` on the Core Duo (qemu has no
  Pentium 4 model); objects link with `ld.lld` (and
  C code by `clang -march=i486`), the JIT runs in rivr built for i386
  (`make cross`, the host compiler with `-m32`) under qemu as the Core Duo
  (the host's 32-bit libraries need more than a 486), and natively on the
  x86-64 host. Debug information passes `llvm-dwarfdump --verify`
  (executables and objects); gdb on the x86-64 host runs i386 code
  natively and shows the source backtrace, locals (64-bit values in
  register pairs) and types of `tests/debug.rv` for an executable, an
  object linked by GNU `ld -m elf_i386` and the JIT (in rivr built for
  i386), checked by hand, as the runner runs i386 programs under qemu.
- Limitations: `bitcast` fails at `-O0` only (all modes): the x87 quiets
  a signaling NaN it loads, and unoptimized code passes the test's
  doubles through it (`of()` returns one in `st(0)` as the ABI requires,
  so with SSE2 too; C on this ABI does the same; optimized, the calls
  are inlined and the bits stay in integer registers), as on m68k. The
  control word a function with x87 arithmetic loads is a constant (53
  bits, round to nearest, all exceptions masked; rivr has no rounding
  modes), the caller's restored at returns. Values in x87 registers have
  no debug location. No 64-bit integer vector lanes, no AVX; MMX's
  `pshufw`-less splats; selects without `cmov` are branches.

IA-64 backend:

- Registers: the static r8-r11 and r14-r29 for values that do not cross
  calls, then the stacked registers by role (8 inputs, 78 locals, 8
  outputs) that the allocator treats like any other; `finalize` renames
  them to r32 and up once the counts are known and sizes the frame with
  one `alloc` (with ar.pfs and b0 in two more locals when the function
  calls). Locals survive calls through the register stack engine without
  saves; leaf functions that only read their arguments need no `alloc`.
  f8-f15 and f32-f127 are scratch, f16-f31 preserved (`stf.spill`).
- Calls follow the Itanium software conventions: eight argument slots in
  out0-7, floats and homogeneous float aggregates in f8-f15 taking their
  slots, the rest at 16(sp), results in r8-r11 or f8-f15, a result
  address in r8, callee extension of narrow integers. Function values are
  function descriptors (entry and gp): an executable's are rivr's own
  (gp 0, rivr code does not use gp), an object's the linker's
  (`R_IA64_FPTR64I` for `movl`, `R_IA64_FPTR64LSB` in data, `RS_FDESC`).
  Indirect calls load entry and gp from the descriptor and restore the
  caller's gp afterwards; objects otherwise use `R_IA64_IMM64` and
  `R_IA64_PCREL21B`. With `--pic` (`-shared`) addresses are gp-relative:
  `movl` of S - gp and `add` of gp, gp the start of the text (as Alpha's);
  `_start` sets gp, rivr's descriptors carry it, a shared object's
  `DT_PLTGOT` gives it to the descriptors the loader makes for calls from
  other modules (`R_IA64_IPLTLSB`), so every function is entered with it
  and direct calls keep it. `-c --pic` is refused: function values would
  need the linker's descriptors through the linkage table
  (`LTOFF_FPTR`), not yet.
- Selection: memory operands are one register: a base plus displacement
  is an `adds` into an allocated register (shared by the block's equal
  addresses; spill code uses r2/r3), the access keeping base and
  displacement as alias information; global and function addresses are
  one `movl` per block; compares set the p6/p7 pair, branches, selects (two predicated
  moves) and set-to-0/1 read it; multiplication by `setf.sig`, `xma.l` /
  `xma.hu`, `getf.sig`, products whose users read only the low word in
  general registers from 16-bit `pmpyshr2` products (as IA-32 EL
  translates `imul`: `lo16(al bl) + (hi16(al bl) + lo16(al bh) + lo16(ah
  bl) << 16)`, 8 instructions instead of the float unit round trip);
  rotates by `shrp`, of 32 bits by a constant as
  `extr.u` and `dep.z` of the two parts and `or` (two cycles; the
  multimedia `unpack4.l` takes four to an integer consumer), by a register
  from the word doubled by `dep.z` and `shrp`, then `shr.u`; `FMin`/`FMax` by
  `fmin`/`fmax` (the same `a < b ? a : b`), byte swaps by `mux1 @rev`,
  shifts and extensions by `dep.z`/`extr`, `shladd` for scaled adds,
  `cmp4` for 32-bit compares, `tbit.z` for tests of one bit
  (`(x & 0x80) == 0`, the generic `testsAnd` hook), f32 to f64 conversion by `fnorm.d` (`ldfs` and
  `setf.s` leave f32 denormals unnormalized, which `getf.d` misreads). Loads
  and stores at a pointer that is
  incremented by up to 9 bits after them in their block post-increment
  it (`ld8 r=[p],8`), the last access of the pointer taking the step (the shared update forms). Inner
  loops of the counted loop pass (`FT_CLOOP`) end in `br.cloop`, with
  `ar.lc` set before the loop and saved and restored by the function.
  Constant products of up to seven instructions become `shladd`, shift
  and add chains (`mulDigits` 4, `shAdd` 1-4), shifts by 1 to 4
  `shladd` with `r0` (six A-units instead of two I-units); misaligned
  accesses trap, so wide accesses are only formed where alignment is
  known. Sums of four or more terms become balanced trees (`balance`:
  tree-height reduction, Baer and Bovet, "Compilation of arithmetic
  expressions for parallel computations", IFIP 1968; level by level a
  shift that `shladd` takes pairs with another term, constants last), so
  the in-order groups and the pipelined values stay short.
- Vectors for the loop vectorizer: 8 aligned bytes in general registers
  for byte, half and word lanes (`padd`, `psub`, `pmpyshr2` for half
  products, `pmpy2.r` for word products whose operands fit in signed 16
  bits, otherwise word products from the three 16-bit products of each lane's
  halves, the cross ones of `b`'s halves swapped by `mux2`, summed into
  the high half and merged by `mix2.r`, `pshl`/`pshr` by constants for halves and words, splats by
  `mux1 @brcst`, `mux2`, `unpack4.l`, widening/narrowing on both 16- and
  32-bit lanes with paired `pack2.uss` + `st8` / `mux2` + `unpack4.l` +
  `pack2.uss` + `st4` stores) and in float registers for f32 pairs
  (`ldf8`/`stf8`, `fpma`/`fpms` with a pair of ones, `fpack` splats,
  `fpmerge.ns`); `ISel::cls` puts vector values in those classes.
- Division has no instructions: the target's own helpers `__rv_fdiv`,
  `__rv_fdivf`, `__rv_sqrt`, `__rv_sqrtf`, `__divdi3`, `__udivdi3`,
  `__moddi3` and `__umoddi3` (`Target::helpers`) are the operation itself,
  which IA-64 selects as Intel's `frcpa`/`frsqrta` and Newton-Raphson
  sequences (for floats as gcc emits them for throughput, for words as
  libgcc's, the remainder by `xma.l`); the generic expansion calls them
  (`FT_FDIV`, not an optional feature, and `FT_DIV`). Constant divisors
  multiply (see the expansion).
- Emission packs instructions in program order into bundles by template
  and inserts a stop before every instruction with a RAW or WAW
  dependency in its instruction group (registers, predicates, branch
  registers, ar.pfs, the frame marker), except the cases the architecture
  allows: writes under complementary predicates, and branches reading
  predicates of integer compares, branch registers and ar.pfs. Branch
  targets start bundles; calls end them; `br.cloop` takes the last slot.
  Conditional branches carry dynamic hints from block placement's static
  probabilities (`dptk` when taken at least half the time, else `dpnt`;
  CondBr `aux`), moves into branch registers for indirect calls, jumps
  and returns are scheduled six cycles ahead of their branch (Itanium 2's
  BTA preparation distance), and straight-line unconditional jumps to
  small loop-internal traces are fused into their predecessor so indirect
  calls' descriptor loads and `mov b6` overlap with preceding work.
  Compound `And`/`Or` compare trees and consecutive same-target
  fallthrough branches emit parallel `cmp.or.andcm` compares (no WAW
  stop bits in the same group), and superblocks rotate scratch predicate
  pairs `p6/p7`..`p14/p15` across side-exit compares so independent
  branches issue in parallel.
- If-conversion after register allocation: a block ending in a branch
  whose side (a triangle) or two sides (a diamond) of at most 8
  instructions are reached only from it runs them under the branch's
  predicate or its complement, the branch gone (Allen, Kennedy,
  Porterfield and Warren 1983, by predication); a side that returns
  becomes the predicated epilogue and `(p) br.ret`. Sides with compares,
  selects, calls, other branches or the division sequences stay.
- Software pipelining (Rau's iterative modulo scheduling, MICRO 1994,
  its core in `codegen/modsched.h`, shared with the i860, kernel-only
  code as the architecture provides it): a single-block
  counted loop of up to 64 predicate-free instructions after register
  allocation is scheduled modulo an initiation interval II from its
  resource and recurrence bounds (4 M with 2 loads and 2 stores, 2 I, 2 F,
  6 slots, one for `br.ctop`), with register dependences and their
  distances (float registers whose values all rotate need no anti or
  output dependences) and memory dependences across iterations disproved
  by the strides of base registers stepped by constants. Float values
  living longer than II, not carried into the next iteration nor live
  out, rotate through f32 and up, read at their stage distance; others
  stay (at most II long); stage s runs under p16 + s, `ar.ec` holds the
  stages, `mov pr.rot` starts p16, `br.ctop` drains, `clrrrb` on the exit
  path; functions with counted loops preserve p16-p63 (`mov r=pr`).
- Pipelining by trip count (`-O2`): the pipeline pays from
  `ceil((4 + (S - 1) II) / (L - II))` iterations on (L = an iteration
  alone, max of its critical path and resource bound; the setup and the
  stages' drain), fewer run the original loop after an `ar.lc` check (as
  GCC's modulo scheduler versions on the count).
- Loop versioning for pipelining (`-O2`): when only accesses through different
  pointers stand in the way of a shorter II, the loop runs pipelined
  after runtime checks that their ranges over the trip count (`ar.lc`)
  are apart, the original loop otherwise. A pointer stepped by the
  post-increment of its last access (load or store) after an earlier one
  gives that access a copy in a free static register, set in the preheader,
  so the recurrence through the shared base disappears. Base registers the
  preheader sets from one register value plus constants (copies and
  `adds`) and the loop steps alike are one base at offsets: their
  dependences are exact, and the checks take one range per such group.
  Runtime unrolling's copies have a pointer per offset (`y`, `y + 8`,
  `y + 16`, `y + 24`, each stepped by 32): before, daxpy's 4 copies had
  22 checks, among them the always overlapping `y` pointers, so it ran
  the original loop every time.
- Before bundling, a list scheduler orders each block's instructions
  between calls, `alloc` and system calls, by the longest latency path to
  the region's end (Itanium 2 latencies: 1 for integer operations and
  loads, 2 for `fcmp`, 4 for multimedia operations and variable shifts
  (measured; 2 to another of them), 4 for the float unit, 5 for `getf`, 6 for
  `setf` and float loads), cycle by cycle on the issue of two bundles (4 M
  of which 2 load and 2 store ports, 2 I, 2 F and 3 B units), dependences as the bundler sees them (RAW by
  latency, WAW one cycle, WAR in the cycle, memory accesses in order
  against stores they may overlap, branches last); a cycle's instructions
  in template order of their units. Alias classes: frame accesses (sp
  based) of disjoint ranges do not overlap, nor do frame slots whose
  address is never a value (`MSlot::taken`, spill slots) and pointer
  accesses; distinct globals or disjoint ranges of one; disjoint ranges at
  one base register value; volatile accesses overlap everything.
- Data speculation: a load that waits only for earlier stores that may
  (not must) overlap it becomes an advanced load (`ld8.a`, `ldfd.a`)
  free to move above them, with a check load `ld.c.clr` at its place that
  loads again only when an overlapping store took its ALAT entry; its
  users wait for the check. The region is scheduled with and without
  speculation, and speculation stays only where its schedule is shorter
  (check loads take load ports too). No control speculation (`ld.s`/`chk.s`):
  the scheduler does not move loads across branches.
- Superblock scheduling (Hwu et al., "The superblock", J. Supercomputing
  1993): the blocks after one that only their fall-through enters are
  scheduled with it as one region; its conditional branches and returns
  are side exits. An instruction moves above one only without effects
  (no store, call or plain load) and writing only registers dead at the
  exit's target (returns: their values and the preserved registers). A
  load after an exit may become `ld.sa` (control and data speculative)
  and move above it: its `ld.c.clr` check stays, and loads again where a
  deferred fault or a store left no ALAT entry, so no recovery code is
  needed. The liveness maps the calls' output registers through the
  frame's renaming (`alloc`); a predicated write does not end a value,
  but a read under the same predicate (not written in between) reads it
  (Johnson and Schlansker, "Analysis techniques for predicated code",
  MICRO 1996): an if-converted `(p6) ld f9; (p6) st f9` after a loop
  leaves `f9` dead in it, so the pipeliner may rotate the loop's `f9`.
- Tail duplication (`-O2`, Hwu et al. 1993): a block its layout
  predecessor falls into that forward branches enter too gets, for those
  branches, a copy of the trace's tail from it to the trace end (after
  the code, jumping back where the trace went on), so the trace becomes
  one superblock. Without a profile only in loops (a tail ending an
  iteration), up to 16 instructions (`-O3` 64); not for loop headers or
  blocks whose address is taken. A loop such as CoreMark's list search,
  whose latch the loop's entry jumps to, becomes one superblock. It costs
  text: CoreMark +7.7%, Richards +5.5%, LINPACK +4.3% (8 instructions
  keep no gain).
- Register renaming in superblocks and blocks (Hwu et al. 1993): after
  register allocation a definition takes a free scratch register (`r8`
  to `r11`, `r14` to `r29`, `f8` to `f15`, `f32` to `f127` without a
  pipelined loop), its readers up to the next definition too, which
  removes the anti and output dependences of reused registers. Where the
  old name is still read later (at an exit, implicitly, after the
  superblock, past a predicated write) it stays only when a copy at the
  original place lets the definition move above an exit (its operands
  ready there; loads count as late). Not renamed: post-increment bases
  (one field read and written), values across calls, rotating registers
  of functions with a pipelined loop.
- Renaming against false dependences before pipelining and scheduling:
  in every block a value defined and read there,
  dead after its last reader or redefined, takes the free scratch
  register referenced longest ago (`r8` to `r11`, `r14` to `r29`, `f8`
  to `f15`, `f32` and up outside counted loops), and in a counted loop
  of a leaf without system calls also registers past the frame (`alloc`
  grows its size; callees and the kernel's out0-out7 see none). The
  linear-scan allocator hands the lowest free register to the next value,
  so `rgb_ycbcr`'s three sums ran through `r25` to `r28` one after the
  other (39 groups for 84 instructions); renamed they interleave, and
  values no longer bound the initiation interval of the pipeliner by
  their reuse. The versioning checks multiply the iterations by steps
  other than powers of two in the float unit (`xma.l`).
- Speculation chosen on the bundles: when the list schedule with
  `ld.a`/`ld.sa` is shorter, both schedules are placed on trial and the
  one whose bundles issue in fewer cycles (a group waits for its
  operands and takes a cycle per two bundles) is kept; the checks take
  slots.
- Shrink-wrapping per part of the frame (the generic `savePoint` of
  every target, above): `b0` and `ar.pfs` (calls), `ar.lc` and the
  rotating predicates (counted loops) and the stack frame each get their
  own save point, restored only before the returns it dominates; `alloc`
  stays at the entry. CoreMark's
  `calc_func`, called per list comparison, returns from its fast path
  without saving anything.
- Bundling per scheduler cycle: the instructions of a cycle go into the
  bundles in the order (of those their same-cycle dependences allow) that
  occupies the fewest slots, tried on the bundler state (GCC minimizes
  nops by dynamic programming over template states, Makarov 2003): 7%
  fewer executed bundles for Dhrystone, 2.4% for CoreMark in the qemu
  model.
- A load after a store in one instruction group stalls when the two
  addresses agree in bits 11:3 (measured on the 9140M: twice the time of
  the loop with the load first). A cycle's loads precede its stores, and
  the bundler starts a new group at a load that follows a store.
- Checked against GNU as: rivr's executables disassembled, reassembled in
  explicit mode (`as -x`) report no dependency violations.
- All tests pass on an Itanium 2 9140M (HP rx2660) at `-O0` and `-O1` in
  all modes. The qemu-ia64 used for `make test` has two floating-point
  bugs (fixed by a proposed patch outside this tree): `fma.s` with f4 in
  f32-f39, f64-f71, f80-f87, f96-f103 or f112-f119 runs as fcmp, fmin and
  others (and `fnorm.s` adds +0), and `.s`/`.d` results keep the wide
  exponent (no IEEE overflow or subnormals); unpatched, `builtins` and
  `math` fail there, as gcc's code does. A third proposed patch: it
  decodes `fpneg`, `fpnegabs` and `fpabs` (`fpmerge` pseudo-ops) as their
  scalar forms, which change the register's sign instead of the two
  lanes'; unpatched, `opt-neon` fails there (its `f32` vector negation).

32-bit ARM backend (`codegen/arm32/`, `--target arm`; ARMv7-A, A32
encoding, VFPv3-D16, hard-float EABI, little endian):

- Registers: `r0-r11` allocated (`r0-r3` caller saved), `r12` and `lr` are
  the spill scratch registers; `d0-d13` for floats, `d14`/`d15` spill
  scratch (saved when used). A single lives in the low half of a `d`
  register (`s2n` of `dn`) and is moved by `vmov.f32`, so the odd half
  stays; the odd singles `s1`, `s3`, ... exist only as calling convention
  locations, whose moves read and write their `d` register for the
  allocator.
- Constants and addresses: `mov`/`mvn` of modified immediates (8 bits
  rotated), else `movw` and `movt`, one instruction for the allocator
  (rematerialized like a constant); no literal pools. Addresses of data
  and functions are PC-relative `movw`/`movt` and `add rd, pc, rd`
  (`R_ARM_MOVW_PREL_NC`, `R_ARM_MOVT_PREL` in objects), so the code runs at
  any address; calls are `bl` (`R_ARM_CALL`), indirect ones `blx`.
  Objects carry REL relocations as the AAELF has them, the addends in the
  instruction fields (`bl`'s word offset, `movw`/`movt`'s 16 bits), data
  by its own symbol so they fit: with RELA, GNU ld took a call's addend
  from the `bl` (0) and entered callees past their prologue, and gave every
  function's debug range the text start (found on a Cortex-A9; `ld.lld`
  reads RELA). Copies of q registers are `vorr`. A
  `$a` mapping symbol marks the text as A32 code (AAELF), so disassemblers
  and perf decode it. VFP
  constants of the 8-bit form are `vmov.f64 #imm`, others come from core
  registers (`vmov d, rlo, rhi`).
- Selection: immediates as modified immediates (`sub` for a negative
  `add`, `bic` for an `and` with an inverted one, `cmn`), a shift by a
  constant that only one ALU operation or compare reads as its shifted
  register operand (`orr r0, r1, r2, lsl #5`), `a & ~b` as `bic`,
  products by 2^k + 1 and 2^k - 1 as `add`/`rsb` with a shifted operand,
  a product only a sum or difference reads as `mla`/`mls` (as AArch64's
  `madd`/`msub`; CoreMark's bit-extract loop 15 to 14 instructions),
  `umull` for `MulHU`, `rev` for byte swaps, `uxtb`/`uxth`/`sxtb`/`sxth` and
  `ubfx`/`sbfx` for extensions, low masks and bit fields (the shared
  `ISel::bitField`: `(x >> s) & (2^w - 1)`, an extension of `x >> s`,
  `(x << l) >> r`; also AArch64's `ubfm`/`sbfm`; CoreMark's
  `matrix_mul_matrix_bitextract` loop 17 to 15 instructions on `arm`,
  16 to 14 on `arm64`), `bfi` for bit field insertions (`ISel::bitInsert`),
  `bfc` for a mask of one field of zeros that neither `and` nor `bic` takes
  as an immediate, shift counts masked to 5
  bits unless known to be below 32. Addresses: `[rn, #+-imm12]` and
  `[rn, rm, lsl #s]` for words and bytes, `[rn, #+-imm8]` and `[rn, rm]`
  for halfwords and signed bytes, `vldr`/`vstr` with word offsets up to
  1020; other displacements go through a register.
- Conditional execution: compares set the flags, which selects (`mov`
  and a conditional `mov`), boolean values (`mov #0`, `movCC #1`), float
  `min`/`max` (`vcmp`, `vmrs`, a conditional `vmov`) and branches read;
  spill code between them (`ldr`, `str`, `movw`) leaves the flags alone.
  Float compares fold into branches and selects like integer ones (`MI`
  and `LS` are false for unordered operands, `NE` true).
- Division: none in ARMv7-A, so word division and remainders call the
  generic helpers; `--cpu +idiv` uses `sdiv`/`udiv` and `mls`,
  `vfpv4` takes `vfma` for `fma` (both on qemu's Cortex-A15).
- Multiply-accumulate: a float sum or difference with a product only it
  uses (in its block) is VFPv3's `vmla`, `vmls` or `vnmls` (`x + a * b`,
  `x - a * b`, `a * b - x`), which round the product like `vmul` and
  `vadd` (ARM DDI 0406C A8.8.337), so the bits stay those of the
  separate operations and no contraction is involved; NEON integer and
  `f32` lanes likewise `vmla` and `vmls`. The accumulator is the
  destination, copied from x first (coalesced where x dies). On the
  Cortex-A9 (`--cpu armv7`, with the update forms and the spread
  accumulators below): LINPACK 100 223 → 283 MFLOPS, 100-u 265 → 299,
  SciMark composite 205 → 225 (LU 217 → 269, FFT 235 → 228), NEON image
  blend 98 → 136 and planar-y 174 → 201 Mpixel/s, NEON Adler-32 382 →
  428 MB/s; without `vmla` but with the spreading LINPACK 100 249 and
  100-u 250, with `vmla` and first-fit accumulators (all in `d1`) 222
  and 222.
- Frame: `push {r4-r11 used, lr}` (`lr` with every frame, so it is free as
  scratch in the body and the epilogue's `pop {..., pc}` returns),
  `vpush` per run of used `d8-d15`, then `sub sp` for slots and outgoing
  arguments, 8-byte aligned (a frame of only pushed registers pushes one
  more unused `r4-r11` instead of `sub sp`); shrink-wrapped like the other targets, with
  CFI per saved register (DWARF `r0-r15` 0-15, `d0-d15` 256-271). Slots of
  up to 8 bytes (spill slots, scalars) are placed nearest `sp`. An offset
  beyond an instruction's immediate is built in a temporary: an integer
  load's destination, else `r12` or `lr`, whichever neither the access
  nor a reload pending for the next instruction holds (their liveness is
  computed before emission).
- System calls: `svc #0` with the number in `r7` (saved by the function,
  callee saved), arguments in `r0-r5`, `-errno` in `r0`.
- Branches reach +-32 MB (`b`, `bcc`); jump tables load their address by
  PC-relative `movw`/`movt` and jump by `bx`.
- Objects use `RELA` relocations, which `ld.lld` accepts for ARM (the ARM
  ELF ABI prefers `REL`; GNU `ld` would need them).

Alpha backend (`codegen/alpha/`):

- Linux on Alpha, little endian, the EV56 baseline with BWX (`ldbu`,
  `ldwu`, `stb`, `stw`, `sextb`, `sextw`). `--cpu +fix` (EV6) adds
  `sqrtt`/`sqrts` (`FT_FSQRT`) and the moves between the register files
  `itoft`, `ftoit`, `itofs`, `ftois` (`FT_FMOVE`); `cix` adds `ctlz` for
  `Clz` (`FT_CLZ`; for narrower widths of the zero-extended operand, less
  the bits above them), its `ctpop` and `cttz` wait for IR
  operations that use them; `mvi` enables 8-byte integer vectorization in
  64-bit integer registers (`minsb8`, `maxsb8`, `minub8`, `maxub8`,
  `minsw4`, `maxsw4`, `minuw4`, `maxuw4`, bitwise logic, unsigned
  saturating add as `b + min(a, ~b)`, and misaligned load realignment via
  `ldq_u`/`extql`/`extqh`). There is
  no integer division: the generic expansion multiplies (`umulh`) for
  constant divisors and otherwise calls the helpers, which divide by the
  reciprocal (about 100 instructions, `mulq` and `umulh`, no loop; with
  CIX `ctlz` replaces the 28 of the leading zero search). In
  `tests/divide.rv` (about 160000 divisions by variables of random
  lengths) the helpers execute 9.5 million (CIX 7.4) instead of 58.9
  million instructions, the test 16.4 (14.3) instead of 65.8 million. The benchmark
  tests barely divide by variables (`vector` 869893 to 857296). With FIX,
  no value goes through the stack between the register files. Without it,
  `float`, `scimark` and `linpack` execute 60, 253286 and 40408 such store
  and load pairs, counted by a qemu plugin.
- Registers: v0, t0-t11, pv and a0-a5 are caller saved, s0-s6 (`$9`-`$15`)
  and `$f2`-`$f9` callee saved; t8 and t9 (`$22`, `$23`), `$f29` and `$f30`
  are the spill scratch registers, at (`$28`) and `$f28` the emitter's
  temporaries; gp (`$29`) is never allocated.
- Addresses: a function that needs one computes gp at its entry (`br` for
  the PC, `ldah`/`lda` of gp minus it: `R_ALPHA_GPDISP`). An address is an
  `ldah`/`lda` pair of S - gp (`GPRELHIGH`, `GPRELLOW`); outside loops,
  single and paired loads and stores of globals plus constants put the `lda`
  part into the access, while stretches of three or more share one base
  register (`foldsData`), and loop accesses use `P_LA` so machine LICM
  hoists the address (like float constants and integer constants of more
  than three instructions from read-only data). In rivr's executables and the JIT, gp is the start of the
  text, so everything within 2 GB of it is reachable at any image base; the
  system linker places its own gp for objects. gp is the same wherever it
  is computed, so the allocator recomputes it instead of spilling. Calls
  are `bsr` (4 MB, `R_ALPHA_BRADDR`), sibling tail calls `br $31, target`
  after the epilogue (`P_TAIL`), indirect ones `jsr` through pv
  (`$27`) as the Alpha calling standard has it.
- Calling convention: six argument slots, word k in `$16+k` or `$f16+k` by
  its class, the rest at 0(sp); aggregates by value as words in the slots,
  a record of one float as that float (GCC gives it the float's mode);
  results in `$0` or `$f0`, aggregates through memory at `$16`. 32-bit
  values are sign extended, `u32` too (as on RV64). rivr's further results
  go to a0-a5 and `$f1`, `$f16`-`$f21`.
- Selection: compares with zero and low-bit tests branch directly (`beq`,
  `blt`, `blbs`, ...), others through `cmpeq`/`cmplt`/`cmpule`; selects are
  `cmovXX` (a compare with zero folded in); `s4addq`/`s8addq` for scaled
  sums and `s4subq`/`s8subq` for scaled differences, `bic`/`ornot`/`eqv`
  for an operand under `~` or a constant whose
  complement is a literal, `zapnot` for byte masks and zero extensions; the
  longword forms (`addl`, `subl`, `mull`, `s4addl`) where a 32-bit sign
  extension follows, `mull` also where its sign-extended 32-bit product is
  exact (users read only the low 32 bits, or the product fits 31). On the
  21164 the multiplier is not pipelined: `mull` takes 8 cycles and holds it
  4, `mulq` 12 and 8 (21164 HRM table 2-9), so constant products of up to four
  signed digits become shift and add chains (`mulDigits` 4 from the `ev5`
  model, the default schedule; with `s4subq` and `s8subq`,
  `x * 77` is three instructions, as GCC's `s4subl` chains). Shifts left by
  1 to 3 are `addq x, x`, `s4addq x, zero` and `s8addq x, zero` as GCC's
  `ashldi3`: the 21164 issues shifts only to its E0 pipe, adds to E0 or E1
  (21164 HRM table 2-8), and E0 also takes the stores and byte operations. A
  select whose tested value is its false operand (`abs`) or whose false
  operand is an 8-bit literal moves the other one under the inverse
  condition, so its result needs no copy or constant materialization;
  `And(x, 1)` folds directly into `blbs`/`cmovlbs`, `Ne` in selects into
  `cmpeq` + `cmoveq`, and additions/subtractions of `-255..-1` emit
  `subq`/`addq` so `w32()` folds `SExt32` into `subl`/`addl`.
- IEEE: as GCC, by default float operations carry no trap qualifiers and
  need no trap shadows (`adds`, `cvttq/c`), and infinities, NaNs and
  subnormal operands trap (SIGFPE). `-mieee` (GCC's option, a target option
  `-mNAME` of the driver) gives IEEE results for them: the software
  completion qualifiers (`/su`, `cvttq/svc`, `cvtst/s`), which the kernel
  completes. Without it 71 of the 74 test programs run (`builtins`,
  `float` and `math` compute with infinities, NaN and subnormals on
  purpose), and LINPACK executes 16% fewer instructions under qemu, SciMark
  9% (no `trapb`, no copies past trapping operations); the test runner
  passes `-mieee`, as the expected outputs are IEEE results. With
  `-mieee` the trap shadow rules (Alpha Architecture Handbook 4.7.7.3) hold by a
  pass after register allocation:
  a `trapb` ends the shadow before a branch, call or system call, before
  an instruction that writes a register written or read in it, and before
  a store after a load; a trapping operation's sources stay live past it
  (`P_KEEP`), so its result never overwrites them (else it goes through
  `$f28` and a `trapb`). Compares give 2.0 in a float register: branches
  take `fbne`/`fbeq`, values a float branch over a clear (EV56) or `ftoit`
  and a shift. Without FIX, integer and float registers exchange values
  through a stack slot. `cvttq` keeps the low 64 bits of the integer, so
  unsigned conversions from 2^63 need nothing more; to float, a value with
  the top bit set is halved (the low bit kept for rounding), converted and
  doubled.
- System calls: `callsys` with the number in v0; the kernel reports an
  error by a3 = 1 and the positive errno in v0, which becomes `-errno`
  (`negq`, `cmovne`), so the runtime's convention holds. `open` and `mmap`
  flags differ from asm-generic (`O_CREAT` 0x200, `MAP_ANONYMOUS` 0x10).
  The kernel restores every register but v0 and a3 (and r1/r2, the
  syscall number in 7.x; `entry.S`, `RESTORE_ALL`), within the clobbers
  rivr declares (GNU libc's: `$1`-`$8`, `$16`-`$25`, `$27`, `$28`).
- Known issue, Linux/Alpha kernels built for EV4/EV5 (seen on 7.2.10 on
  the AlphaPC 164LX, still in 7.3): `__clear_user` (`arch/alpha/lib/
  clear_user.S`) masks a partial last quadword with `mskqh` by `$0` after
  clearing `$0`, so the bytes of that tail stay unchanged: a 4-byte `read`
  from `/dev/zero` into an aligned buffer returns 4 but zeroes nothing (gcc's
  C code the same), and `stdsys` prints 11 instead of 4. The kernel fix
  masks by `$2`, the tail's byte count; EV6 kernels (`ev6-clear_user.S`)
  are not affected.
- Scheduled for the `ev5` model (21164, 21164A) without `--cpu`: its
  classes by `Alpha::schedInfo`, branches, calls, `trapb` and the pseudo
  operations with branches barriers.
- Executables: 8 KB pages, image base 0x120000000 (the Linux Alpha default);
  branches reach 4 MB, beyond that the inverted branch skips a jump through
  at (`br`, `ldah`, `lda`, `jmp`).
- All tests pass at `-O0` to `-O3` under qemu-alpha with `-mieee`, as the
  EV56 (plain, base, soft) and the EV67 (ext). qemu does not model trap
  shadows; on an AlphaPC 164LX (EV56) the `-O2` programs pass in the
  plain, base, soft and shared modes but `stdsys` (the kernel issue above).

MIPS backend:

- One backend for four targets: `mips` and `mipsel` (o32 on MIPS II, the
  FPU in its FR=0 mode: doubles in even/odd register pairs, so only the
  even registers are allocated) and `mips64` and `mips64el` (n64 on MIPS
  IV as the R5000, 32 64-bit FPRs). On n64 the word operations are the
  doubleword ones (`daddu`, `dsll`, `dmult`, ...); MIPS64 leaves 32-bit
  `addu`, `srl` or `mult` of words that are not sign-extended undefined,
  so only `sll` (by 0 the 32-bit sign extension, and the 32-bit form of a
  shift whose user sign-extends) works on words. `--cpu +r2` adds
  MIPS32r2/MIPS64r2: rotates (`rotr`, `drotr`, `rotrv`, n64's 32-bit
  rotates on sign-extended words), byte swaps (`wsbh` and `rotr`, `dsbh`
  and `dshd`), `seb`/`seh` and `dext` for zero extension; objects then
  carry `EF_MIPS_ARCH_32R2` or `64R2`.
- Delay slots are filled by the shared filler (`codegen/delay.cc`, see
  above): every transfer's from before it, branches also from the
  fall-through and, as branch likely (`beql`, `bnel`, `blezl`, `bgtzl`,
  `bltzl`, `bgezl`, `bc1tl`, `bc1fl`, the slot annulled when not taken),
  from their target when predicted taken (`FILL_TAKEN`, as GCC's reorg
  annuls only into jumps it predicts taken), jumps from their target too.
  The R10000/R12000 treats branch likely as predicted taken: on the O2 a
  never-taken `beql` costs about 7 cycles more per iteration than `beq`
  with a `nop`, a taken one nothing (in-order cores pay a `nop`'s cycle
  either way). Loop exits filled from their target were the worst case:
  on the O2 `utf8_valid` of ASCII 36.9 to 104.7 MB/s (gcc -O2 42.1),
  of mixed text 28.9 to 36.0 (33.2), Richards 1346 to 1134 ms (gcc 892).
  Branch likely is part
  of MIPS II to IV and helps loops; MIPS32/MIPS64 deprecate it (MIPS32r6
  removed it), so with `--cpu +r2` it is not used, as GCC does. FCC0
  is a register to the filler, `$t9` and `ra` are written by calls before
  their slot runs. Branches reach 128 KB; beyond, the inverted branch
  skips a jump through `$at` to the block's absolute address, its slot the
  filled one.
- Multiplication and division are two machine ops, `mult`, `multu`, `div`
  or `divu` (n64: `dmult`, ...) writing HI and LO, and `mflo` or `mfhi`
  reading one: HI and LO are physical registers (`$hi`, `$lo` in `-S`,
  DWARF 64 and 65) outside every allocatable class, explicit operands, so
  the allocator never allocates, spills or copies them, while the list
  scheduler (true, anti and output dependences: a second `mult` stays
  after the first one's `mflo`), the delay slot filler and the hazard
  pass see the dependences through `operands()` as for any register.
  Selection numbers the HI/LO writers within a block: an operation whose
  operands the block's last `mult`/`div` already took (no call, no
  redefinition of an operand in between) only adds the `mfhi` or `mflo`,
  so a quotient and remainder share one `div`, and a 64-bit product on
  o32 takes its low word from the `multu` of its high word (`mult` and
  `multu` have the same low product). On n64 a product whose users read
  only its low 32 bits (`lowBits`) is the 32-bit `mult`, as GCC's for
  `int` (R12000: a repeat of about 4.6 cycles against `dmult`'s 7.6,
  measured on the SGI O2; R10000 manual 6 against 10 cycles latency, the
  CPU model's `OC_MUL`): MIPS64 leaves `mult` of operands that are not
  sign-extended unpredictable, so those get `sll x, x, 0` unless known
  sign-extended (narrow loads and arguments, `i32` constants, values below
  2^31 by `zeroAbove`, results of the 32-bit `mult` and `div` forms).
  `adler32_sums` on the O2 from 35.6 to 57.1 MB/s (gcc -O2 59.3), `blend`
  10.1 to 13.1 Mpixel/s (13.2), `rgb_ycbcr` 4.8 to 6.5 (6.0); kernel text
  +200 bytes of `sll`s (`mips`, o32, unchanged). Without `--cpu` the two stay
  adjacent; against the single op before, all MIPS test programs at
  `-O2` are byte-identical with the delay slot filler off and the
  sharing off. With both, 17 of 114 programs on `mips` (`mipsel` 18, n64
  16) change by one-word `mflo`, `mfhi`, `mult` or `div` now filling delay
  slots (from before, or a target's `mult` in a branch likely's slot;
  15-18 instructions fewer per target in all), and 13 (n64: 5) by the
  sharing: on `mips` 28 `mult`, 7 `div` and 53 hazard `nop`s fewer (88
  instructions; n64 30).
- Hazards (MIPS IV manual; processors before MIPS32 do not interlock
  them, the load delay slot ended with MIPS II): one predicate
  (`MIPS::hazard`, the instructions needed between two) serves a pass in
  layout order after allocation and the frame, which puts `nop`s where
  `mult` or `div` would follow `mfhi` or `mflo` within two instructions,
  and on MIPS II where the next instruction reads the GPR of `mfc1` or
  the FPR of `mtc1`, or `bc1t`/`bc1f` directly follows its `c.cond`, and
  the delay slot filler, which keeps it for every pair a fill brings
  closer, also across calls and returns into unknown code, and the list
  scheduler (`Target::hazard`), a minimum distance on its dependence
  edges, so that independent work takes the place of `nop`s. The `mfhi`
  and `mflo` rule is per instruction: one that writes HI or LO within two
  instructions after one that reads them. A transfer and
  its delay slot separate code from the transfer's target, so the pass
  checks only the layout order; an annulled slot counts as an instruction
  (as in GCC). A static check of all control paths through slots and
  targets in the disassembly of every test program at `-O0` to `-O3`
  finds no hazard (HI/LO checked again after the split, also scheduled
  for the R4000).
- Filled delay slots, measured: of 1068 transfers with a slot in six
  programs (SHA-256, Dhrystone, CoreMark, Richards, LINPACK, SciMark with
  their runtime) on `mips`, 591 take an instruction from before, 271 a
  copy from the target, 145 the fall-through, 61 keep a `nop` (94%;
  `mips64` 94% of 913). The `nop`s in CoreMark's text went from 376 to
  20, of 2489 words before and 2238 after (`mips64`: 349 to 17); the rest
  are hazards, system calls and slots with nothing to fill. Executed
  instructions under qemu (`tests/bench/qemu-insns.sh`), o32/n64:
  CoreMark -10.5%/-10.2%, Richards -10.5%/-8.3%, LINPACK -6.4%/-6.6%,
  SciMark -5.3%/-5.4%, UTF-8 -5.9%/-10.4%, Adler-32 -5.1%/-6.7%, vector
  -6.1%/-8.4%, Dhrystone -3.2%/-1.8%, SHA-256 -2.4%/-2.5%.
- Code model: absolute addresses, like GCC's non-PIC code. o32 loads an
  address by `lui` and `addiu` (`R_MIPS_HI16`, `R_MIPS_LO16`), n64 by
  `lui`, `daddiu`, `dsll` 16, `daddiu`, `dsll` 16, `daddiu`
  (`R_MIPS_HIGHEST`, `R_MIPS_HIGHER`, `HI16`, `LO16`), any 64-bit address.
  Calls are `jal` (`R_MIPS_26`) within the caller's 256 MB region (the
  linker checks it); indirect calls go through `$t9`, as position
  independent callees expect. A jump table's absolute address is loaded,
  its entries are offsets. The encoder uses `$at` for offsets beyond 16
  bits. With `--pic` (`-shared`) a function that needs addresses copies
  `$t9` at its entry, which holds its address as the MIPS ABI's calling
  sequence requires: an address is `lui`/`addiu`/`addu` of S minus the
  function's address to that copy (in a register like any value), calls
  compute their callee into `$t9` the same way and `jalr` it, long jumps
  take the PC from `bal` (ra kept in `$t8`). `$gp` is never touched, so
  callers' gp holds; no GOT entries are needed for local symbols.
- Selection: compare and branch fused (`beq`/`bne`, against zero `bltz`,
  `blez`, `bgtz`, `bgez`, else `slt`, `sltu`, `slti` or `sltiu` and a
  branch on it); float compares are `c.eq`, `c.olt`, `c.ole` and
  `bc1t`/`bc1f`, their values `movf`/`movt` (n64) or a branch over the 0
  (o32). n64 selects by `movn`/`movz` (`FT_SELECT`), converts u64 to
  floats by the half with a sticky bit, doubled, and `movn.d`, floats to
  u64 by converting x - 2^63 and `movt`; o32 converts u32 to double
  through the double 2^52 + x built in memory, minus 2^52.
- Multiply-add (n64, MIPS IV): contracted products (`-ffp-contract=fast`,
  the default from `-O2`; never with `off`) become `madd.fmt` (fs * ft +
  fr), a negated addend `msub.fmt`, and a negation of the sum `nmadd.fmt`
  or `nmsub.fmt` (`ISel::fmaNegSum`: -(a * b + c) and -(a * b - c)). The
  MIPS IV manual (Price, rev. 3.2, 1995, B 6.2) allows two models: the
  R8000's unrounded (fused) one, and the rounded one of all other
  implementations, "numerically identical to the equivalent computation
  using multiply, add, subtract, and negate instructions"; GCC models
  them so (its `*madd4`, `*nmadd4`), qemu computes them so, and the
  results equal those without contraction there. As
  PowerPC's `fnmadd`, `nmadd` and `nmsub` negate the rounded sum: c - a * b
  and -(a * b) - c would give -0 where the operations give +0, so a
  negated product stays a `neg.fmt` (GCC uses them for those only without
  signed zeros). `fma()` is the correctly rounded `__rv_fma`. Executed
  instructions (qemu, `mips64`, `tests/bench/qemu-insns.sh` with
  `NOFLAGS=-ffp-contract=off`): LINPACK -10.0%, SciMark -1.6%, the
  integer programs unchanged.
- Indexed float accesses (n64, MIPS IV): `lwxc1`, `ldxc1`, `swxc1` and
  `sdxc1` load and store FPRs at base + index (no displacement, no
  scale), through the generic address modes: `FT_INDEXED` with
  `AddrModes::fpIndex`, so the address induction variables
  (`Opt::costs`, `foldOp`) count an index only for float accesses, and
  selection asks for one only there (`indexShifts`); integer accesses
  keep base + displacement. A loop over several float arrays steps one
  byte offset instead of a pointer each: `daxpy` from 8 to 6
  instructions per element (with `madd.d`). Executed instructions
  (qemu, `mips64`, with the multiply-adds): LINPACK -2.0%, SciMark -3.8%
  more (-11.8% and -5.3% in all), the vector test -4.8% in all, the
  integer programs unchanged.
- Prefetching (n64, `--cpu +pref`, implied by `--cpu r10000`): the
  generic `-O3` streams as `pref` with hint 0 (load) or 1 (store) at base
  + offset, 256 bytes ahead (Linux's page copy on the R10000, tuned on an
  Origin 200, `arch/mips/mm/page.c`) with 32-byte lines (the R10000's
  primary data cache, `c-r4k.c`). Not in the R5000 baseline: the MIPS IV
  manual lets an implementation do nothing for `pref`, and with 32-byte
  lines a stream of doubles gets one per element, which costs issue slots
  (on the R10000 the one load/store unit) that only the machine can show
  to pay; qemu executes it as a `nop`. Executed instructions at `-O3` with
  `--cpu +pref` against without (qemu, `mips64`): LINPACK +16.6%,
  SciMark +10.5%, SHA-256 +5.0%, the vector test +6.4%.
- Calls: o32 passes the argument words as a memory image with `a0-a3` for
  the first four (callers always reserve their 16-byte home area), at
  most two leading float arguments in `f12` and `f14` (after any other
  argument, the hidden result pointer too, floats go into integer
  registers or on the stack), 64-bit integers and doubles in an aligned
  register pair or 8-byte aligned stack words, aggregates as words
  (left-justified on big endian); results in `v0`/`v1` and `f0`,
  aggregates always through memory (the pointer in `a0` comes back in
  `v0`). n64 has eight doubleword slots: slot k in `a0+k` or `f12+k` by
  its type, an aggregate's doubles in the float register of their slot,
  the rest on the stack from `0(sp)` (a float in the first four bytes of
  its slot); 32-bit integers are sign-extended, `u32` too; structs of one
  or two float fields return in `f0` and `f2`, others of up to 16 bytes in
  `v0` and `v1`. A single that a helper call of the expansion passes in
  an integer register (o32 `__rv_fmaf`'s third) moves there by `mfc1`.
- System calls: `syscall` with the number in `v0`, o32's fifth and sixth
  argument at `16(sp)` and `20(sp)`; `a3` set marks an error, `v0` then
  holds the positive errno, which becomes -errno.
- Frames are shrink-wrapped like the others, 8-byte aligned on o32, 16 on
  n64, `ra` saved when the function calls. o32 saves the even FPRs by
  `sdc1`, the call frame information describes both halves of the pair.
- ELF: `EM_MIPS` with `EF_MIPS_ARCH_2 | EF_MIPS_ABI_O32` or
  `EF_MIPS_ARCH_4` (n64 is the 64-bit class) and `EF_MIPS_NOREORDER`.
  Objects carry RELA relocations, which ld.lld and GNU ld also take for
  o32, n64's `r_info` in the MIPS64 layout (the symbol, then the type
  bytes; it differs from the generic one on little endian,
  `Target::elfRelInfo`), and a weak `__start`, the MIPS linkers' default
  entry (`Target::startSym`). DWARF numbers `$0-$31` 0-31 and `$f0-$f31`
  32-63, `ra` is the return address column.

SPARC backend (V8 `sparc`, V9 `sparc64`, one backend):

- Register windows: instruction selection always produces the windowed
  view (arguments in `%i0-%i5`, results into `%i0`.., the return address
  in `%i7`, stack arguments at `%fp`). A function with calls, stack slots
  or registers outside the leaf set gets one `save %sp, -F, %sp` at its
  entry and returns with `ret; restore`; locals and ins (`%l0-%l7`,
  `%i0-%i5`) survive calls in the window without saves, outs and globals
  (`%o0-%o5`, `%g2`, `%g3`) are caller saved, `%g1` and `%g4` are spill
  scratch. Call-free functions allocate `%i0-%i5`, `%g2`, `%g3` first and,
  when that is all they use and they need no slot, become leaf functions
  after allocation: no `save`, the ins renamed to the outs, `retl`. The
  window is not shrink-wrapped: `save` renames the registers, so code
  before a later save point would see the caller's window.
- Frames: the 16-word window save area, V8's hidden result word at
  `64(%sp)`, the 6-word argument dump area, outgoing arguments, slots;
  8-byte (V8) or 16-byte (V9) aligned, V9 addresses `%sp`/`%fp` + 2047.
  Frame offsets beyond simm13 go through `%o7` (free in a window) or
  `%g1` (leaf). Call frames: CFA `%sp` (+ 2047), the return address in
  `%o7`; after `save` `DW_CFA_def_cfa_register %fp`,
  `DW_CFA_GNU_window_save` and `DW_CFA_register %o7, %i7` (the generic
  `CFI_WINDOW` event).
- Delay slots are filled by the shared filler (`codegen/delay.cc`):
  branches from before, from the fall-through or, as `b<cc>,a` (the slot
  annulled when not taken; `Bicc`, `BPcc` and `FBfcc` alike), from their
  target; jumps, calls, indirect jumps and leaf returns (`retl`) from
  before. icc, xcc and fcc0 are one register to the filler, `%o7` is
  written by calls before their slot runs, `save` stops it; division
  (`udivx`, `sdivx`, V8's) and the FPU may trap, so they do not run
  speculatively. Unfilled, a branch keeps its `nop` and a jump is `ba,a`
  (one word); window returns are `ret; restore`, V8 calls with an
  aggregate result keep the `nop`, `unimp` follows the slot. Branch
  relaxation: `Bicc` (22 bits) on icc, V9 `BPcc` (19 bits) on xcc for
  whole words, out of range the inverted branch skips a `ba` (`ba,a`
  unless its slot is filled; it lands on an instruction from before or the
  fall-through, past a target's copy).
- Filled delay slots, measured: of 983 transfers with a slot in six
  programs (SHA-256, Dhrystone, CoreMark, Richards, LINPACK, SciMark with
  their runtime) on `sparc`, 481 take an instruction from before, 207 a
  copy from the target, 161 the fall-through; 134 stay unfilled, 81 of
  them jumps as `ba,a` (86%; `sparc64` 85% of 853, 68 of the 130 unfilled
  `ba,a`). The `nop`s in CoreMark's text went from 209 to 14 (`sparc64`
  191 to 6). Executed instructions under qemu, V8/V9: CoreMark
  -10.3%/-10.3%, Richards -8.5%/-7.4%, LINPACK -6.8%/-6.5%, UTF-8
  -5.3%/-14.0%, Adler-32 -3.9%/-8.5%, vector -3.4%/-6.1%, SciMark
  -3.0%/-3.0%, SHA-256 -2.1%/-2.6%, Dhrystone -2.1%/-1.7%.
- UltraSPARC T4 (`--cpu niagara4`): any taken branch (`CBcond`, `BICC`,
  `BPr`) crossing an 8 KiB page boundary mispredicts (~26 cycles).
  `SparcEmitter::loopLine()` returns 8192 when `cbcond` is enabled,
  `Obj::textAlign` preserves 8 KiB `.text` alignment in `.o` files, and
  `niagara4` composes 32-byte fetch-line placement (`fetch = 16`,
  `fetchBlock = 32`) with `loopLine` so innermost loops neither cross an
  8 KiB page nor needlessly cross 32-byte fetch lines.
- VIS 1 8-bit saturating add (`VC_USAT` on 8-bit lanes) uses `fexpand` +
  `fpadd16` + `fpack16` with `GSR.scale_factor = 3` set once at function
  entry and after calls; 8-to-16-bit widening loads use VIS 1 `fpmerge`
  with hoisted `fzeros` (`FZERO` in `SPARC::invariant`) instead of
  serializing `bmask` + `bshuffle`.
- Addresses: V8 `sethi %hi`/`or %lo` (`R_SPARC_HI22`/`LO10`), wrapping in
  32 bits; V9 absolute in the 64-bit ABI's code models for the load
  address (SPARC Compliance Definition 2.4.1, 3P-29 to 3P-31, figure
  3.35b; named as GCC's `-mcmodel`;
  `Target::loadAddr`: the image base, objects at the system linker's
  default, the JIT anywhere): medlow below 4 GB `sethi %hi`/`or %lo`,
  medmid below 2^44 `sethi %h44`/`or %m44`/`sllx 12`/`or %l44`
  (`R_SPARC_H44`/`M44`/`L44`, the high base test mode), medany anywhere
  `sethi %hh`/`sethi %lm`/`or %hm`/`sllx 32`/`or`/`or %lo` with a
  temporary (`R_SPARC_HH22`/`LM22`/`HM10`/`LO10`, the JIT). `rd %pc`
  drains the UltraSPARC's pipeline (issue stalls at least 7 cycles until
  all operations in flight are done, UltraSPARC IIIi User's Manual table
  4-5, note 15; about 10 cycles measured on the IIIi), so only V9
  `--pic` takes it: PC-relative
  within 2 GB, `rd %pc`, `sethi`/`or` of the offset
  (`R_SPARC_PC22`/`PC10`), `sra` to sign extend, `add`. Calls are `call`
  (`R_SPARC_WDISP30`), jump tables absolute (function plus offset), with
  `--pic` V9 `rd %pc` plus their offset, V8 from the PC by `call .+8`
  (`-shared`, see Shared objects). Executed instructions under qemu on
  sparc64 without `rd %pc` (each one 5 instructions with a temporary
  before): Dhrystone -33.6%, Richards -19.7%, SciMark -5.3%, UTF-8 -3.8%,
  LINPACK -1.9%, SHA-256 -1.2% (its K address leaves the loop); kernel
  text -13.7%. Loads and stores take
  `[reg + simm13]` or `[reg + reg]`.
- Operations: 32-bit `sparc` is SPARC V7 (The SPARC Architecture Manual,
  Version 7; Version 8's appendix "SPARC ISA Changes" lists what V8
  added: `umul`/`smul`,
  `udiv`/`sdiv` and their cc forms, `fsmuld`, quad floats, `stbar`,
  `swap`), without multiply or divide instructions. It multiplies by the
  multiply step `mulscc` (`FT_MULSTEP`): the multiplier in `%y` (`wr`,
  three instructions before its first reader: V7 and V8 write `%y` late,
  the V8 manual's B.29; `SPARC::hazard` for the scheduler and the slot
  filler, `nop`s at emission where nothing fills them), icc cleared, one
  step per multiplier bit and one that only shifts, then the word
  `(p << n) | (%y >> (32 - n))` for an n-bit multiplier (the V8 manual's
  Appendix E `.umul`), the high word `p >> (32 -
  n)`; `mulscc` adds the multiplicand as signed, so its sign adds the
  multiplier to the unsigned high word (checked against a model of the
  manual's B.17 over 2 million operand pairs). n is the operand's known
  bits (constants, zero extensions, masks, narrow loads); a word and a
  high product of the same operands share their steps. Products by
  constants, by an operand of at most 16 bits and high products
  (division by constants, `u64` products by constants) stay inline, the
  others call `__mulsi3`, the target's own helper (`SPARC::helpers`), 12
  steps where an operand is below 4096 (`.umul` takes that way only where
  both are), and `__muldi3` from the word products; division is the
  generic shift-subtract helpers (V7 has no divide step). The steps are
  marked volatile: unused partial products still feed `%y`. Executed
  instructions under qemu, V7 against `--cpu +v8` (V8's `umul`, `udiv`):
  CoreMark 12.2M/7.7M, LINPACK 30.5M/14.4M, SciMark 16.8M/16.5M, image
  3.72M/1.21M, UTF-8 2.08M/1.06M, Adler-32 5.57M/1.51M, vector
  4.99M/4.02M, SHA-256 192K/90K (its output's division by a variable
  base), Richards and Dhrystone the same; the helpers' calls and inline
  constant products took V7 from 13.7M (CoreMark), 6.07M (image), 8.54M
  (UTF-8) and 7.28M (Adler-32) where every product called a helper.
  `--cpu +v8` (`all` is V8+ with every extension): V8 `umul`/`smul`, `udiv`/`sdiv` with `%y`
  written three instructions ahead, multiply-high by `umul` and `rd %y`;
  qemu's MB86904 without its `mul` and `div` features runs the V7 code
  (they trap there), and the tests' V7 programs contain no V8 instruction
  (`llvm-objdump`).
  V8+ (`--cpu +v8plus`, implied by `+vis`, `+vis2`, `+vis3`, `+cbcond` and
  the CPUs `ultrasparc`, `ultrasparc3`, `niagara4`; the SPARC Compliance
  Definition 2.4's V8+ ABI): V9 instructions in the 32-bit ABI on a 64-bit
  CPU, ELF `EM_SPARC32PLUS` (18) with `EF_SPARC_32PLUS` (0x100) and the
  VIS flags. Word selects by `movcc` on icc, comparisons into a register
  of signed order by `movcc`, of equality and unsigned order by the carry
  (`addx`, `subx`, as V8, Hacker's Delight 2-12; also sparc64's 32-bit compares:
  one instruction to `clr` and `movcc`'s two), `fcmp` without V8's
  `nop` before a float branch, `fmovd`/`fnegd`/`fabsd`, no `nop`s after
  `wr %y` (V9 has no write delay, the V9 manual's A.63), `flushw`, and the
  VIS unit at the CPU's level as on sparc64 (a variable splat through a
  stack slot word by word). The registers keep 32-bit values: Linux
  preserves the upper halves only of `%g` and `%o` (`signal32.c`'s
  `siginfo_extra_v8plus_t`; the 32-bit window spill handlers, `ttable.h`
  `SPILL_2_GENERIC`, store `%l` and `%i` by `stwa`), so a value of 64
  bits lives only in `%g2`, `%g3` and `%o0`-`%o5` (`RegInfo::sub[1]`, the
  vregs `MFunc::restrict`s),
  and V8+ spills whole registers (`stx`, `ldx`).
  64-bit products, quotients and remainders of variables (`FT_MULDIV64`:
  legalization keeps its calls of `__muldi3`, `__udivdi3`, `__divdi3`,
  `__umoddi3`, `__moddi3`, the backend selects them inline, the helpers
  are not linked for them) are `mulx`, `udivx`, `sdivx` on the
  doublewords `sllx hi, 32` or `srl lo, 0` (`x - x / y * y` for the
  remainders), the result's words `srlx r, 32` and the register; products
  by constants stay word products. On the UltraSPARC IIIi (`--cpu
  ultrasparc3` against `+v8`, 5.12M iterations of a `u64` quotient plus
  a remainder): 0.56 s against 14.79 s (the generic helpers' bit loop)
  for operands of 64 bits, 0.55 s against 0.52 s where both are below
  2^32 (the helpers' `udiv`; `udivx` takes 71 cycles to `udiv`'s 40,
  UltraSPARC IIIi User's Manual table 4-5), products 0.08 s against 0.16 s; so `udivx`
  for every 64-bit division, without a test for narrow operands. Like
  V8's word division, a 64-bit division by zero traps (the generic
  helpers return all ones). Multiply-high stays `umul` and `rd %y`
  (`umulxhi` and V9's four-product high doubleword are 64-bit ABI only).
  Executed instructions under qemu, `--cpu +v8plus` against `+v8`:
  SHA-256 78.6K/89.7K, CoreMark 7.40M/7.72M, LINPACK 11.4M/14.0M,
  SciMark 12.5M/15.9M, image 0.93M/1.22M, UTF-8 0.99M/1.05M, Adler-32
  1.43M/1.49M, vector 0.80M/3.94M and mul32 3.4K/54.9K (their 64-bit
  products), Dhrystone and Richards the same (Richards 50.1M before the
  carry forms replaced `movcc` in comparisons); with
  `ultrasparc3`'s VIS 2 and scheduling image 1.06M, SciMark 12.1M.
  qemu runs V8+ as
  `qemu-sparc32plus` (the qemu notes below). V9
  `mulx`/`udivx`/`sdivx`, the high doubleword of a product from four
  32-bit products (VIS 3: `umulxhi`). No rotates, byte swaps or misaligned accesses (the
  generic expansion). `andn`/`orn`/`xnor` for an operand under a Not; V9
  `srl` of the low word for a 32-bit mask or a zero extension (`srl x, 0`)
  and for one shifted right by 1 to 31 (`srl x, c`, as RISC-V's `srliw`):
  SHA-256's rotates without the 0xffffffff mask and its register, qemu
  instructions sparc64 SHA-256 -1.8%, vector -0.9%, sparc vector -1.9%,
  image -0.5%, UltraSPARC IIIi SHA-256 2304 to 2220 ns per block.
  64-bit sums of word pairs carry in icc: `addcc`/`addx` and
  `subcc`/`subx` (`FT_CARRY`; icc an implicit resource of the scheduler
  and the delay slot filler), not a compare, `addx` and an add: the
  objects of `tests/int64.rv` 180 instructions smaller (2.1%),
  `tests/wide.rv` 109, the runtime's `printf` 62; the `ultrasparc3`
  estimate of `tests/int64.rv` 5774 to 5702 cycles.
  Compares: V8 values from the carry (`addx`/`subx`):
  equality, unsigned order, signed order with the sign bits flipped, a
  sign test of 0 the sign bit; V9 `movcc` on icc, xcc
  and fcc0, also for selects (`FT_SELECT`) and 32-bit compares on icc
  (`FT_CMP32`). Constants: simm13, `sethi`/`or`, negative V9 words by
  `sethi` of the complement and `xor` with a negative simm13, others from
  their halves.
- Floats: the 16 doubles `%d0-%d30` (singles in the even half, V9's
  `%d32-%d62` are not used yet), `%d28` and `%d30` spill scratch, all
  caller saved; V8 negates and moves doubles by their halves and needs a
  `nop` between `fcmp` and `fb`. Integers move to and from floats through
  a stack slot (VIS 3: `movxtod`, `movwtos`, `movdtox`, `movstouw`, also
  for bit casts, `FT_FMOVE`); V8 converts unsigned words as 2^52 + x, V9 `u64` halved
  with its low bit and `fmovd` on xcc, floats to `u64` as x - 2^63 with
  `movcc` on fcc0.
- Calling conventions: V8 passes words, floats as their bits too, in
  `%o0-%o5` and then at `68(%sp)` + 4 per word, 64-bit pairs high word
  first, unaligned, split between `%o5` and the stack; helper calls made
  after the lowering pass their floats as words through a stack slot.
  Aggregates go by reference; aggregate results through the word at
  `64(%sp)`, the caller places `unimp size` after the delay slot, the
  callee returns to `%i7 + 12`. V9 has 16 eight-byte slots: integers in
  `%o0-%o5`, then at `%sp + 2047 + 128 + 8 * slot`, singles in `%f2s+1`,
  doubles in `%d2s` below slot 16; structs up to 16 bytes pass their words
  with other data in the integer slots and their float fields (not within
  arrays or unions) in the float registers of their offsets, unions in
  integer registers, larger aggregates by reference; results up to 32
  bytes in `%o0-%o3` and `%f0-%f7`, larger ones through a pointer in
  `%o0`. Unions follow GCC (`sparc_function_arg_1`); clang passes a union
  with a float member in float registers, so `tests/obj/check.c` calls
  those through their integer images on sparc64.
- System calls: `ta 0x10` (V8) or `ta 0x6d` (V9), the number in `%g1`;
  the kernel sets the carry (of xcc for 64-bit processes) with a positive
  errno, negated in the annulled delay slot of `bcs,a`, so they return
  `-errno` too.
- VIS 1 (UltraSPARC I) is the V9 baseline: the loop vectorizer's 8-byte
  unit in the doubles (see the vector units). Its encodings follow the
  UltraSPARC Architecture 2005 and Sun's VIS Instruction Set User's
  Manual (805-1394), each checked against binutils' `sparc-opc.c` and
  disassembled by `llvm-objdump --mattr=+vis`.
- `--cpu +cbcond` (SPARC T4, Oracle SPARC Architecture 2011; `all`,
  implied by `niagara4`): a compare that feeds a conditional branch, of
  two registers or a register and a constant in -16..15 (simm5), becomes
  one `cwb<cc>` (32-bit, icc's conditions) or `cxb<cc>` (64-bit) without
  a delay slot and with a 10-bit word displacement (+-2 KB), as GCC's
  `emit_conditional_branch_insn` selects them; float compares and larger
  constants keep `cmp` and `b<cc>`. Encoding: c_hi in bit 29, 1 in bit
  28, c_lo in 27:25, op2 3, cc2 (xcc) in 21, d10 in 20:19 and 12:5, rs1,
  i, rs2 or simm5 (binutils' `sparc-opc.c` `cbcond` and
  `sparc-dis.c` `X_DISP10`; disassembled by `llvm-objdump
  --mattr=+osa2011`). Branch relaxation: beyond +-2 KB `cmp` and
  `b<cc>`/`bp<cc>` with a `nop` in its slot, beyond that range an
  inverted branch over `ba,a` (the relaxed forms write icc and xcc, which
  the delay slot filler knows). The filler puts nothing after a CBcond
  (no slot) and never moves one. A CBcond should not follow another
  transfer, a sequence of CBconds is separated by `nop`s (Oracle SPARC
  Architecture 2011, CBcond programming note), and a transfer right
  after a CBcond costs the T4 a severe penalty (OpenJDK's JDK-8038297),
  so the emitter follows a CBcond by a `nop`
  where the next instruction in the layout is a transfer, a trap or the
  end of the function, after the delay slots are filled (a filled slot
  can bring a jump next to it). qemu (11.1) does not decode CBcond and
  there is no T4 at hand: `niagara4` and `+cbcond` are compiled and their
  encodings, relaxation and nops checked statically, but untested on
  hardware so far; the test modes run under qemu leave them out (the
  sparc64 ext mode takes `vis3`, `tests/opt/cbcond.rv` checks the
  selection).
- `--cpu +vis3` (UltraSPARC T4; `all`) follows the UltraSPARC
  Architecture 2011, its encodings checked the same way
  (`--mattr=+vis3`): lane shifts `fsll16/32`, `fsrl16/32`, `fsra16/32`
  by a constant vector of counts (VC_SHL, VC_SHRL, VC_SHRA, rotates as
  shifts and `or`), `movxtod` for splats of variables, the moves between
  the register files above, `lzcnt` for `Clz` (`FT_CLZ`; narrower widths
  zero-extended, less the bits above them) and `umulxhi` for `MulHU`.
  VIS 3 implies VIS 2.
- `--cpu +vis2` (UltraSPARC III; UltraSPARC Architecture 2005 `BMASK`,
  `BSHUFFLE`; encodings checked as above): `bmask` sets GSR.mask, whose
  eight nibbles select the bytes of the result (the first its most
  significant) from the 16 of rs1:rs2 (0 the most significant byte of
  rs1), as GCC's `vector_init_bshuffle` and `sparc_expand_vec_perm_bmask`
  use it. Bytes extend into 16-bit lanes (VC_WIDEN): the four of a 4-byte
  aligned `ld` into the upper single, `bshuffle` with a zero double (mask
  `0x80818283`), signed ones `(v ^ 0x80) - 0x80` per lane (`fxor`,
  `fpsub16`); 16-bit lanes truncate to bytes by `bshuffle` (`0x13571357`)
  and `st` of the upper single. Narrower accesses are aligned to their 4
  bytes by the vectorizer's checks (VLoad/VStore aux 2). `bmask` comes
  before each `bshuffle` (GSR is one resource of the delay slot filler).
  32-bit lanes of bytes or halves would need 2-byte FP stores
  (`ASI_FL16_P`), not used; exact 16-bit products by `fmuld8sux16` and
  `fmuld8ulx16` (8 instructions per 4 lanes) were measured slower than
  the scalar code of the image kernels' constant products (`planar_gray`
  14.0 to 15.7 instructions per pixel), so 16-bit lanes do not multiply.
- ELF: `EM_SPARC` with flags 0 (V7, V8), `EM_SPARC32PLUS` with `EF_SPARC_32PLUS` (V8+) and `EM_SPARCV9`; with
  `EF_SPARC_SUN_US1` (VIS 1; with VIS 2 also `EF_SPARC_SUN_US3`), total store order, 8 KB pages (also 32-bit: the UltraSPARC's pages, qemu-sparc32plus faults on 4 KB segment alignment),
  `R_SPARC_UA32`/`UA64` for data and debug words.

m68k backend (`codegen/m68k/`, a first version: executables; objects
without a test toolchain here, no JIT):

- Registers in three classes: data registers d0-d5 (`RC_INT`), address
  registers a0-a4 (`RC_ADDR`, a class of its own for the allocator) and
  fp0-fp5 (`RC_FP`); d6/d7, a5/a6 and fp6/fp7 are the spill scratch
  registers, callee saved, so a function whose spill code uses them saves
  them. a7 is the stack pointer, no frame pointer.
- Register classes of values: a value an address register can compute (sums,
  differences, 32-bit and signed 16-bit loads, arguments, call results,
  phis) goes there when it is the base of loads and stores, the target of an
  indirect call, or in a phi web with one; the other of an unshifted
  base/index pair is the index. Pointers are inferred from bases,
  addresses, sums and phis of them. Operations that need the other class
  (`and`, multiplication, byte stores, indices) take a copy.
- Selection: memory operands `(d16,An)`, `(d8,An,Dn.l*1/2/4/8)` and the
  68020's full extension word for larger displacements, absolute globals
  (with an index, base suppressed; in an instruction without a register
  operand, as a constant store, the global's address is the base, since
  an index operand first would read as none), constant stores
  `move #`/`clr`; loads folded into arithmetic and read-modify-write
  (memory operands above); with `--pic` (`-shared`) globals are read
  PC-relative, `(bd,PC)` and `(bd,PC,Xn)` with a 32-bit `bd`
  (`R_68K_PC32` from the extension word), written through their address
  (`lea (bd,PC),An`; a data register by `pea` and `move.l (sp)+`), as
  PC-relative modes are not alterable;
  two-address arithmetic, `addq`/`subq`, `lea` as three-address sum in
  address registers, `muls.l`, `divs.l`/`divu.l`, remainders by
  `divsl.l`/`divul.l` (`Dr:Dq`), `MulHU` by `mulu.l` (`Dh:Dl`), constant
  shifts above 8 by `swap` and steps of 8, byte swaps by `rol.w #8`,
  `swap`, compares into `bcc` (`.b`, `.w`, `.l` relaxed), `scc`, `extb.l`,
  `neg.l` for values, jump tables `lea (bd,pc)` and `jmp (An,Dn.l)`,
  the 68020 bit field instructions `bfins` for insertions
  (`ISel::bitInsert`) and `bfextu`/`bfexts` for extractions
  (`ISel::bitField`) where a shift and a mask or two shifts would do.
- 64-bit sums carry in X (`FT_CARRY`): the low word `add.l`/`sub.l`
  (`<ea>`, register, `addq`/`addi.l` exactly, never `subq` for a negative
  constant, whose X is the borrow) into a data register (such a sum is
  never an address register value: `adda` sets no flags), the high word
  `addx.l`/`subx.l` of data registers, `a + X` as `negx.l`, `neg.l`
  without a register of zero; moves, `lea`, `cmp` and `tst` leave X, so
  copies and reloads may come between. Objects at `-O2`:
  `tests/int64.rv` 696 bytes smaller (2.6%), `tests/wide.rv` 434, the
  runtime's `printf` 282, Richards 6.
- 68881: values are rounded to their format after every operation: with
  the FPCR at double precision (set by `_start`) the result is rounded once
  to 53 bits, then stored and loaded in its format through a frame slot,
  which gives single precision (double rounding from 53 bits is exact for
  +, -, *, / and sqrt of singles) and the format's exponent range
  (overflow, subnormals). By default, as with GCC, a subnormal double
  product or quotient rounds twice (one unit in the last place off where
  the 53-bit result is a tie of the subnormal grid, sums and singles are
  exact as they are). `-mieee` rounds them once: the result's double is
  stored and its exponent field tested (`bftst`); where it is 0 or 1 (the
  tie (2^53 - 1) 2^-1075 stores as 2^-1022), a slow path takes t = |q| 2^1074 and, only where t is k + 1/2, decides the
  side of the exact result: with b = B 2^e (B its integer significand), for
  a quotient P = |a| 2^-e and R = |q|, for a product P = |q| 2^-e and
  R = |a|, P / R - B lies in (-1, 1) with the sign of |exact| - |q| (the
  inverse for products); P / R in extended precision decides where it is
  1/4 or more from B, else the exact `frem` remainder P - B R (its quotient
  is then B). The result is k or k + 1 times 2^-1074. The `frem` quotient
  byte is not used: qemu's saturates for quotients beyond 2^31. A normal
  result costs three instructions more (the first operand's store, `bftst`,
  `bne`): LINPACK executes 18% more instructions under qemu, SciMark 13%.
  The test runner passes `-mieee`; `tests/fdiv.rv` has 8000 such ties and
  400 at the largest, which the default gets wrong in about 2500. Compares `fcmp` and `fbcc` with IEEE predicates (`fbolt`, `fbne`
  ...; the inverse predicate for the fall-through), `fintrz` and
  `fmove.l` for conversions, `u32` to float by adding 2^32 where negative.
- Linux m68k ABI (as GCC implements it, the compatibility reference):
  every argument on the stack in
  4-byte steps (narrow ones extended), 64-bit integers high word first,
  aggregates as their memory image, below 4 bytes right-justified; results
  in d0 (d0:d1 for 64 bits), pointers in a0 as well, floats in fp0;
  aggregates of 1, 2, 4 or 8 bytes in d0/d1, a struct of one float in fp0,
  others through memory at a1 (rivr's several results: d0, d1, fp0, fp1).
  Callee saved d2-d7, a2-a6, fp2-fp7 (`movem.l`, `fmovem.x` of 12 bytes,
  shrink-wrapped). Scalars of 4 and 8 bytes are 2-byte aligned in structs
  (`Target::maxAlign`), as in C on m68k: `struct { u8; i32; u16 }` has 8
  bytes; the tests print such sizes from `tests/NAME.m68k.expect`.
- `trap #0` system calls (number in d0, arguments in d1-d5, a0); `mmap` is
  `mmap2`. ELF `EM_68K`, `R_68K_32` and `R_68K_PC32` (`bsr.l`), DWARF
  registers d0-a7 0-15, fp0-fp7 16-23, the return address column 24.
- Tests run under qemu-m68k's 68020 (`QEMU_CPU=m68020`, its model has the
  FPU). `bitcast` fails at `-O0` only: `of()` returns a signaling NaN
  in fp0 as the ABI requires, and the 68881 quiets it on loading (C on
  this ABI does the same); optimized, the call is inlined.
- Legalization loads a double that is only bit-cast to an `i64` as its two
  words (and bit casts of a pair to a double and back are the pair), on
  every 32-bit target: no float register, so the bits stay exact.

PA-RISC backend (`codegen/hppa/`, `--target hppa`: PA-RISC 1.1, the
32-bit Linux hppa runtime as Debian's port uses it):

- Registers: r3-r18 and fr12-fr21 callee saved; r20-r26, r28, r29 and
  fr4-fr11, fr22-fr29 allocated as caller saved; r1 is the temporary of
  `addil` and of sequences the emitter expands (long displacements,
  shifts by the shift amount register), r19 and r31 (and fr30, fr31) hold
  spilled operands; rp, dp (r27) and sp are not allocated. fr0-fr3 hold
  the float status.
- Calls follow the 32-bit runtime: argument words 0-3 in r26-r23, later
  ones at -36-4k(sp) in the caller's frame, 64-bit values in an even word
  pair (low word in r26 or r24), doubles in fr5/fr7 and singles in
  fr4-fr7 by word; results in r28 (r28/r29 high/low) or fr4; aggregates
  up to 8 bytes right-justified in a word or pair, larger ones by
  reference, results larger than 8 bytes through memory at r28; the
  caller extends narrow integers by type. rivr's own several results use
  r28, r29, r26 down to r21 and fr4-fr11.
- The stack grows upward: a frame lies between the entry sp (the CFA)
  and sp, in multiples of 64 bytes: saved registers at its bottom, then
  the slots, the outgoing stack arguments and at the top the four
  argument words' home and the 32-byte frame marker, where the callee
  stores rp (-20(sp) of the caller). The prologue stores rp, raises sp by
  `ldo` (`addil` for frames beyond 8 KB) and saves registers below it;
  the epilogue restores them, lowers sp and reloads rp. Shrink-wrapped
  like the other targets; the call frame information describes the CFA
  as sp minus the frame (`DW_CFA_def_cfa_offset_sf`, `Target::stackUp`).
- Delay slots and nullification: unconditional branches are `b,n`, their
  delay slot nullified, so they need no `nop`; a forward compare and
  branch (`cmpb`, `cmpib`) carries `,n`, so its delay slot is the
  fall-through instruction itself (nullified when taken); a backward one
  with `,n` runs a copy of its target's first instruction in its slot
  (only when taken) and branches to the one after it, else it gets a
  `nop`; out of the 12-bit range, the inverted condition skips a `b,n`.
  Calls (`bl`), system calls (`ble 0x100(%sr2, %r0)`) and returns
  (`bv %r0(%rp)`) take the instruction before them into their delay slot
  when it is one word and touches neither rp, r31 nor r1 (a return the
  epilogue's `ldo` of sp, after `rp` is reloaded), else a `nop`
  (`bv,n` for returns). Booleans
  and float compares use nullification within one machine instruction
  (`cmpclr` then `ldi 1`; `fcmp`, `ftest`), never across instructions
  register allocation could separate.
- Addressing: absolute, `ldil`/`ldo` for addresses of data and
  functions (32 bits cover the address space, so executables and the JIT
  run at any address), loads and stores with 14-bit displacements, float
  ones with 5-bit displacements (larger ones through r1); a global plus
  a constant is `ldil L'g, %r1` and the access at `R'g(%r1)` (`MF_DATA`,
  dhrystone 4% smaller, Richards 8%); no dp- or
  r19-relative data. Jump tables get their address from `bl .+8` with the
  privilege level in the link's low bits cleared; with `--pic`
  (`-shared`) so do the addresses of data and functions and the `MF_DATA`
  accesses (`bl .+8`, `depi` in its slot, `addil`/`ldo` or the access of
  S minus that PC, `R_PARISC_PCREL21L`/`PCREL14R`).
- Function values are entry addresses, which is what GNU ld writes for
  plabels in static links; calls through function values decode a plabel
  (bit 30 set: entry and r19 in a descriptor) like `$$dyncall`, so C
  function pointers work too, and branch with `ble 0(%sr4, %r22)`.
- Selection: `ldo` for additions of 14-bit constants, `sh1add`-`sh3add`
  for shifted sums, `zdep`/`extru`/`extrs` for shifts by constants and
  extensions, `extru` and `depi` for masks of one field of ones or zeros,
  `dep`/`depi` (`depd`/`depdi`) for bit field insertions (`ISel::bitInsert`),
  `shd` for rotates, the shift amount register (`mtsar`, `vshd`, `zvdep`,
  `vextrs`) for shifts by registers, byte swaps by `shd` and `dep`
  (`FT_BSWAP`), compare and branch with registers, r0 and 5-bit
  immediates. Multiplication (`FT_MUL`) is `xmpyu` in the float unit: both
  words through memory, the 64-bit product back (also `MulHU` for
  division by constants); the low and high word of the same product (a
  legalized 64-bit product) share one `xmpyu`; constant products of up
  to four signed digits become shifts and adds. Word division and
  remainder (no `FT_DIV`) call the target's helpers `__udivsi3`,
  `__umodsi3`, `__divsi3` and `__modsi3`, whose bodies are 32 divide steps
  (`ds`, `addc`) as HP's millicode (`$$divU`, `$$remU`, `$$divI`,
  `$$remI`), not the generic shift loop. Float
  negation multiplies by -1 (PA 1.1 has no `fneg`); integer and float
  values move between the register files through the frame marker's
  scratch doubleword at -16(sp), as GCC does (so 5-bit float
  displacements reach it, and leaf functions need no frame for it);
  unsigned words convert to floats as the doubleword `0:x`.
- Addressing modes: indexed loads (`ldwx,s`, `ldhx,s`, `ldbx`, `flddx,s`,
  `fldwx,s`) and float stores (`FT_INDEXED`, PA 1.1 has no indexed
  integer stores), and post-modify loads and stores (`ldws,ma 4(r)`,
  `fldds,ma 8(r)`) where a pointer is incremented by a 5-bit constant
  after its last access in the block (the shared update forms, as IA-64's post-increment).
- Selects (`FT_SELECT`) by nullification: `copy y,d`, `cmpiclr` of the
  inverted condition against an 11-bit constant, `copy x,d` (two
  instructions when d is x or y). Counted loops (`FT_CLOOP`): the
  decrement and test of the count become `addib,uv -1,r` (the carry of
  r + -1: r was not 0); an increment by a 5-bit constant compared for
  (in)equality with 0 also becomes `addib`, other conditions not (they
  differ from the add conditions where the sum overflows). Executed
  instructions of the benchmark tests at `-O2` under `qemu-hppa -cpu
  pa-7300lc` (`tests/bench/qemu-insns.sh hppa`), before and after these
  (divide steps, shared products, scratch doubleword, selects, post-modify,
  counted loops, indexed loads): sha256 117.0M to 113.1M, CoreMark 9.32M
  to 8.57M, Richards 50.5M to 50.2M, linpack 34.2M to 19.2M, SciMark
  22.2M to 17.0M, image 2.95M to 2.49M, utf8 7.44M to 4.28M, Adler-32
  6.59M to 5.80M, vector 6.23M to 5.70M, mul32 2.36M to 1.88M. Unfilled
  delay slots (`nop`) are below 0.4% of the executed instructions.
- 64-bit sums carry in the PSW's C/B bits (`FT_CARRY`, 32-bit only): the
  low word `add`, `addi` (11 bits; `a - k` as `addi -k`, whose carry is
  `sub`'s no-borrow for k != 0) or `sub`, `subi`, the high word `add,c`
  or `sub,b`. Every `add` and `sub` form, `sh1add` and `ds` change the
  bits, `ldo`, `ldil`, `addil`, `or` (`copy`) and loads do not: the
  pair stays adjacent but for constants, copies and reloads. Objects at
  `-O2`: `tests/int64.rv` 140 instructions smaller (2.0%),
  `tests/wide.rv` 120, the runtime's `printf` 72, Richards 8.
- System calls: `ble 0x100(%sr2, %r0)` with the number in r20 and
  arguments in r26-r21; the kernel returns `-errno` in r28 itself.
- ELF: `EM_PARISC` with `EFA_PARISC_1_1`, `ELFOSABI_GNU` as GCC's
  hppa-linux output; objects carry `R_PARISC_PCREL17F`,
  `R_PARISC_DIR21L`/`DIR14R` and `R_PARISC_DIR32`.
- Extensions (`--cpu +EXT`, `Target::enableExt`) for PA 2.0 CPUs (PA-8000
  and later) running narrow mode code, whose programs are then
  `EFA_PARISC_2_0`: `fma`, the fused multiply-adds `fmpyfadd` and
  `fmpynfadd` (PA-RISC 2.0 Architecture, Kane 1996, 9-15, 9-16; `FT_FMA`,
  so contraction makes them by default), which also brings PA 2.0's
  `fneg` (`fmpyfadd` computes a * b + c, `fmpynfadd` -(a * b) + c, both
  rounded once: `ISel::fmaNegs` folds a negated product, a negated addend
  stays an `fneg`, GCC's `fmadf4` and `fnmadf4`). Executed instructions
  (qemu `pa-8700`, `-ffp-contract=off` dropped as `NOFLAGS` does, before
  and after `--cpu +fma`): LINPACK 13.72M to 12.35M (-10.0%), SciMark
  13.50M to 13.01M (-3.6%); the results equal those of AArch64's fused
  `fmadd` bit for bit. Hardware timing is pending (no PA-RISC machine
  here yet). The ext mode of the tests runs on qemu's PA-8700.
- Multimedia (`max1`: PA-7100LC, PA-7300LC; `max2`: PA-8000 and later,
  implies `max1`; R. B. Lee, "Accelerating Multimedia with Enhanced
  Microprocessors", IEEE Micro 15(2), 1995, and "Subword Parallelism with
  MAX-2", IEEE Micro 16(4), 1996; encodings and semantics after the
  PA-RISC 2.0 Architecture, 7-57 to 7-64, 7-93, 7-107): halfword lanes of
  the integer registers as the loop vectorizer's unit (`FT_VEC`, as
  IA-64's parallel integer ops): two in a word, also on PA 2.0 CPUs (a
  32-bit kernel saves only the right halves of the registers), aligned
  `ldw`/`stw`. MAX-1: modular `hadd`, `hsub` (also negation from r0) and
  the logic of the integer unit (`VC_ADD`, `VC_LOGIC`); MAX-2 adds `hshl`
  and `hshr` (,u and ,s) by constants (`VC_SHL`, `VC_SHRL`, `VC_SHRA`).
  Splats deposit the right halfword into the left one (`dep`), constant
  ones are the replicated constant. Not used: the saturating forms (`hadd,ss`,
  `hadd,us`, `hsub,ss`, `hsub,us`), `havg` (its rounding ORs the bit
  shifted out into the result) and `hshladd`/`hshradd` (they saturate,
  PA 2.0 7-61, 7-63): the IR has no saturating or averaging operation; no
  halfword products (`VC_MUL`), compares or selects (MAX has none), and no
  bytes widened into the lanes (`VC_WIDEN`), which would vectorize none
  of `lib/image.rv`'s kernels: they need products by constants that are
  no powers of two, compares (saturation by selects) or misaligned
  neighbours (`blur3x3`). Executed instructions per element of
  `tests/vec16.rv`'s kernels over 1000 elements (qemu `pa-8700`, before,
  `+max1`, `+max2`): sum and constant 5.26, 3.41, 3.41; difference and
  negation 6.51, 3.78, 3.78; logic 7.26, 4.41, 4.41; shifts and a product
  by 4 7.26, 7.26, 4.91; arithmetic shifts 8.51, 8.51, 4.28; fill 1.26,
  1.02, 1.02; sum 2.51, 1.66, 1.66. Whole programs: the benchmarks'
  `vector` +0.01% (`max1`), -0.04% (`max2`), `image` unchanged; the
  0-19 element loops of `tests/vec16.rv` +3.7% (overlap checks and
  alignment peeling outweigh the few vector steps). qemu runs MAX-1 on its
  PA 2.0 CPUs only (its `pa-7300lc` faults on `hadd`), so `max1` is tested
  on the PA-8700 (a vector variant of the ext mode); hardware tests pending.
- On hardware: `REMOTE=user@host TARGETS=hppa tests/run.sh` runs the
  programs on a 64-bit PA-RISC Linux machine (`parisc64` runs 32-bit
  `hppa` programs). On an HP C8000 (PA-8900, 1 GHz, Linux 6.6) at master
  c9b5fc5 all 562 tests passed: plain, high base, soft, pic, ext (MAX-1)
  and shared modes (no `obj` mode: no hppa-linux GNU ld on the host).
- Benchmarks on that C8000 (`REMOTE=user@host EXTS=fma+max2
  NATIVE=-march=2.0 PIN=1 tests/bench/remote.sh`, gcc 12.2 rows from
  cb7f2e4): rivr's baseline (PA 1.1, scheduled for `pa8000`) against
  gcc 12.2 `-O2` at its default, PA 1.1 with `-mschedule=8000`; rivr
  `--cpu +fma+max2` and gcc `-O3 -march=2.0` beside them:

  | C8000, PA-8900 1 GHz | rivr PA 1.1 | gcc `-O2` | vs gcc | rivr `+fma+max2` | gcc `-O3 -march=2.0` |
  |---|---:|---:|---:|---:|---:|
  | SHA-256 (MB/s) | 34.2 | 34.0 | 1.01x | | |
  | Dhrystone (DMIPS) | 7654 | 2669 | 2.87x | | |
  | CoreMark workloads (iter/s) | 2254 | 2129 | 1.06x | 2263 | 2185 |
  | Richards ms (lower is better) | 464.0 | 392.0 | 0.84x | 432.0 | 392.0 |
  | SciMark composite (MFLOPS) | 377 | 339 | 1.11x | 440 | 418 |
  | LINPACK 100, 100-u (MFLOPS) | 723, 582 | 381, 642 | 1.90x, 0.91x | 808, 715 | 723, 763 |
  | LINPACK 500, 500-u | 395, 358 | 278, 388 | 1.42x, 0.92x | 411, 391 | 355, 403 |
  | Adler-32 bytes, sums (MB/s) | 541, 49 | 409, 39 | 1.32x, 1.26x | 559, 49 | 409, 40 |
  | UTF-8 ascii, count, lead, latin1 (MB/s) | 311, 342, 699, 233 | 294, 233, 169, 243 | 0.96-4.14x | 311, 342, 699, 233 | 294, 230, 579, 233 |
  | UTF-8 valid ASCII, valid mixed | 323, 89 | 323, 89 | 1.00x, 1.00x | 323, 89 | 294, 104 |
  | image rgba-y, planar-y, blend (Mpixel/s) | 97, 99, 19 | 86, 94, 17 | 1.05-1.13x | 97, 99, 19 | 89, 88, 17 |
  | image ycbcr, adds, thresh, blur, sobel | 26, 203, 230, 86, 50 | 26, 170, 182, 99, 64 | 0.78-1.26x | 26, 203, 230, 86, 50 | 26, 170, 182, 100, 63 |
  | nn16 matvec, matmul (MFLOPS) | 43, 42 | | | 46, 46 | |

  After PA 2.0 14-bit float displacements, PA 1.1 5-bit float
  displacement biasing (`AddrModes::fpDispLo`/`fpDispHi`), 8-bit SWAR
  bitwise vectorization (`VC_LOGIC`), register-register `cmpclr` and
  immediate-arm selects, 2-instruction `abs` (`or,>=` + `sub`),
  `mulDigits = 5`, sibling calls, loop-aware `MF_DATA`, PA 2.0 `bve,l`,
  logical `add,l`/`shladd,l`, `r31` branch delay-slot fills and the
  `pa8000` scheduling model: UTF-8 lead 200 to 699 MB/s (ahead of gcc
  `-O3 -march=2.0`'s 579), threshold 144 to 230, adds 148 to 203, ycbcr
  19 to 26, Adler-32 bytes 442 to 541/559, SciMark 338/422 to 377/440,
  LINPACK 100 572/738 to 723/808 and 100-u 470/613 to 582/715, Richards
  PA 2.0 456.0 to 432.0 ms. Behind: blur, sobel, and PA 1.1 Richards.
- Tests run under `qemu-hppa -cpu pa-7300lc` (a PA-RISC 1.1 CPU, so PA 2.0
  instructions would fault). The `obj` mode needs GNU ld for hppa-linux in
  `HPPA_CROSS` (default `hppa-linux-gnu-`); with binutils 2.47 built from
  T2's sources (`--target=hppa-linux-gnu`) its programs link and run.
  `tests/pa-roundtrip.sh -l 1.1` (with `PA_CROSS=hppa-linux-gnu-`)
  checks the encodings: every word objdump decodes, GNU as assembles again
  to the same word or to the same instruction in its short displacement
  form (all test programs at all levels: 1008059 words, 974998 identical,
  33061 such load/store forms, none different).

PA 2.0 wide mode (`--target hppa64`, the same backend): the 64-bit
runtime of HP's 64-Bit Runtime Architecture for PA-RISC 2.0 (version 3.3,
1997), as GCC implements it for hppa64-linux and GDB's `hppa64_push_dummy_call`
describes it. Nothing here runs wide mode code (see the limitations).

- Words are doublewords: `add`, `sub`, `shladd`, `ldo` are 64-bit on PA
  2.0; shifts, extracts and deposits use the doubleword forms (`depd`,
  `extrd`, `shrpd`, `depdi`, with the shift amount register `mtsarcm`
  for left shifts), as the word forms leave the upper half undefined
  (GCC uses `extrd` for extensions too); word results that must be zero
  extended (word rotates, `bswap32`) get an `extrd,u`. Loads zero-extend
  (`ldb`/`ldh`/`ldw`, as GCC relies on), `ldd`/`std` take the long form
  for multiples of 8. Compares of doublewords are the `*` conditions
  (`cmpb,*`, `cmpib,*`, whose immediate form has no `<<=` and `>>`,
  `cmpclr,*`, `cmpiclr,*`); `FT_CMP32` compares the low words with the
  word conditions. 64-bit constants: the high word, `depd,z` up 32, the
  low word deposited. Byte reversal of doublewords as GCC's `bswapdi2`
  (`permh,3210`, `hshl`, `hshr,u`, `or`).
- Multiplication: `xmpyu` products of the 32-bit halves through the
  scratch area: the low doubleword from three, `MulHU` (division by
  constants) from four with the carries of the middle sum (schoolbook,
  TAOCP 4.3.1), both words of one product from the same four; one
  `xmpyu` for words that fit 32 bits or whose low 32 bits alone are read.
  Division: the generic helpers (the divide step works on words).
- Calls: eight doubleword argument slots, r26-r19 for integers and
  aggregates, fr4-fr11 for floats by position (singles in the right
  halves, `fr4R`, where the 64-bit runtime keeps all singles: rivr uses
  the `0x0e` forms with half selection for single operations); aggregates
  left-justified, larger than a doubleword from an even slot, split
  between registers and the stack, never by reference; results in r28
  (r29) up to 16 bytes, fr4, larger ones through memory at r28. Narrow
  integer arguments are extended by the callee (GCC's callers leave the
  upper bits, its callees use `extrd,s`/`,u`; `ABI_EXT_NONE`), results
  come extended. Stack arguments: a block of at least the eight slots'
  64-byte home directly below the caller's 48-byte frame marker, slot k at
  8k, the argument pointer r29 64 bytes into it (the runtime document's
  5.3: r29 points to arg8);
  the callee reads its stack parameters through r29 (`AP - 64 + 8k`).
  rivr sets r29 for calls with stack arguments and calls through function
  values (C may be varargs there).
- Frames: rp at -16(sp) of the caller (`std rp,-16(sp)`), the 48-byte
  frame marker GCC allocates (rp at -16, the doublewords from -48 to -17
  its scratch: register file moves and products), frames multiples of 16
  bytes; the same upward growing layout and shrink-wrapping as 32-bit.
- Code model: PC-relative, any load address, data within 2 GB of the
  code: `mfia r1; addil L'(S - pc),r1` and the access at R'(r1) (`ldo`
  then the access for doublewords and floats), GCC's `mfia` sequence;
  objects carry `R_PARISC_PCREL21L`/`PCREL14R` with the addends 12 and 16
  (GCC's `$PIC_pcrel$0` + 12, + 16), calls `b,l` with 22 bits
  (`R_PARISC_PCREL22F`, 8 MB), addresses in data `R_PARISC_DIR64`. No gp
  (r27) relative data: rivr code needs no gp, callers restore it
  (64-Bit Runtime Architecture for PA-RISC 2.0, 4.1), so r27 and r31 are the spill
  scratch registers (r19 holds an argument).
- Function values are pointers to 32-byte descriptors (two reserved
  doublewords, entry, gp; `Target::fdescEntry` 16), executables get
  rivr's own (gp 0), objects the linker's: code reads a function value
  from a doubleword with `R_PARISC_FPTR64` (GNU ld creates the `.opd`
  entry); calls through them as GCC's `pa_output_indirect_call`: `ldd
  16(r31),rp; bve,l (rp),rp; ldd 24(r31),dp`. Returns `bve (rp)`.
- Fused multiply-adds: `fmpyfadd` and `fmpynfadd` are PA 2.0 base
  instructions (`FT_FMA` as with the 32-bit target's `fma`): LINPACK
  10.93M to 9.57M executed instructions (-12.4%), SciMark 14.34M to
  13.86M (-3.3%), under `tests/narrow.sh`'s PA-8700.
- MAX-2 is base architecture too: four halfword lanes in a doubleword
  (`ldd`/`std`), the 32-bit target's `max2` forms, splats by `permh,3333`.
  Executed instructions per element of `tests/vec16.rv`'s kernels over
  1000 elements, before and after: sum 5.26 to 1.80, difference 6.51 to
  1.98, logic 7.26 to 2.30, shifts 7.26 to 2.55, arithmetic shifts 8.51
  to 2.23, fill 1.26 to 0.52, sum 2.51 to 0.92; the benchmarks' `vector`
  1.243M to 1.215M (-2.2%), `image` unchanged; `tests/vec16.rv` itself
  (0-19 elements) +8.2%.
- Floats: `fneg` (PA 2.0), long displacement `fldd`/`fstd` and `fldw`/
  `fstw` (right halves); conversions between integers and singles go
  through a left half and the `0x0c` form (GNU binutils knows the `0x0e`
  form of `fcnv` for float formats only); unsigned conversions are PA
  2.0's `fcnv,udw` and `fcnv,t,*,udw`.
- Not used: `addb`/`addib` (their conditions change with the PSW W bit,
  so no counted loops), 16-bit displacements of wide mode (the 14-bit
  ones, the `s` bits 0, mean the same in both modes).
- Runtime layer: a 64-bit kernel (`CONFIG_64BIT`) loads ELFCLASS64
  executables as wide processes (`asm/elf.h`, `start_thread`) and enters
  `sys_call_table64` from the same gateway `ble 0x100(%sr2, %r0)`
  (`kernel/syscall.S`, which saves the W bit and returns to wide mode);
  `lib/sys/hppa64.rv` uses those numbers, the calls rivr's runtime
  makes are "common" ones of `syscall.tbl`, so it imports `hppa.rv`. There
  is no 64-bit C library, which rivr does not need.
- ELF64: `EFA_PARISC_2_0 | EF_PARISC_WIDE`, `ELFOSABI_GNU` (BFD tells
  Linux from HP-UX objects by it), DWARF registers as GDB's
  `hppa64_dwarf_reg_to_regnum` (fr4 at 72 in steps of 2), CFI with rp at
  CFA - 16.
- Checked without wide mode: `tests/narrow.sh` turns the ELF64
  executable into an ELF32 one with the same segments and symbol table
  (`tests/narrow.cc`) and runs it in narrow mode under `qemu-hppa -cpu pa-8700` (PA 2.0
  instructions, 32-bit effective addresses, 2 GB of address space): all
  tests pass at every level in every mode (plain, base at 1 GB, soft,
  and `obj` with GNU ld 2.47 for hppa64-linux, `-e _start
  --no-dynamic-linker`), and the C ABI test `tests/obj/check.c` compiled
  by GCC 16.2 for hppa64-linux (both built from T2's sources) passes
  against rivr's library, at `-O0` and `-O2`. Tests whose output depends
  on negative system call results are compiled only there (`// narrow:
  compile only`): qemu returns them zero extended to narrow processes;
  likewise `tests/argv.rv`, a narrow process's `argv` holds 32-bit
  pointers.
  `tests/pa-roundtrip.sh` checks every word of all test programs against
  GNU binutils (383587 words: 367919 identical, 15668 the same load or
  store in GNU as's short displacement form, none different), DWARF
  passes `llvm-dwarfdump --verify`, and `-g` does not change the code.
  Without qemu's PA-8700, or with `NORUN=hppa64`, run.sh compiles only.

SuperH SH-4 backend (`codegen/sh/`, a first version: executables; objects
without a test toolchain here, the JIT on an SH-4 host):

- 16-bit instructions, two-address arithmetic (a copy and the operation,
  so the allocator's copy hints merge them), `T` set by compares. r0 is
  never allocated: it is the index of `@(r0,Rn)` (indexed accesses, other
  displacements than `mov.l`'s 0-60, all byte, word and float accesses
  with one), the operand of `and/or/xor/cmp/eq #imm`, `mova`, and the
  result register, so a copy out of it is no copy for the allocator. r1
  and r3 are the spill scratch registers, dr8 and dr10 those of the FPU;
  allocated are r2, r4-r14 and dr0-dr6, dr12, dr14 (pairs: a single lives
  in the even, high half; the odd singles only as argument locations).
- Constants: `mov #imm8`, else `mov.l @(disp,PC)` from a literal pool, as
  are addresses (`R_SH_DIR32` words), call targets (`mov.l`, `jsr @r0`),
  float constants (`mova`, `fmov.s @r0+`), large displacements and frame
  adjustments. The pools follow the code that loads them (1020 bytes
  forward reach): placed by maximal instruction sizes, so relaxation only
  brings them closer, after an unconditional transfer while the pending
  entries still reach the next one, else in an island that a `bra` jumps
  over. Jump
  tables after the code are aligned to 4 bytes. With `--pic` (`-shared`)
  an address literal holds S minus its own address (`R_SH_REL32`; a
  block's offset directly): `mov.l` of it, `mova` of the same literal into
  r0, `add` (gcc's SH PIC sequence without the GOT); calls `mov.l` into
  r1, `mova`, `add`, `jsr @r1`. Literals stay shared by every user.
- Branches: `bt`/`bf` (no delay slot) reach 256 bytes, beyond the inverse
  over `bra` (4 KB), beyond that over `braf` with the offset built in r0
  (`mov #`, `shll8`, `or #`: 8 MB). The delay slots of `bra`, `braf`,
  `jmp`, `jsr` and `rts` take the instruction before them when it is one
  16-bit instruction that may run there (no transfer or PC-relative load,
  the slot illegal ones; no r0 for a call or jump, none writing the
  register of `jsr`/`jmp`, no pr for `rts`), else a `nop`: argument moves,
  result moves and the last pop of an epilogue (pr is pushed last, popped
  first). Selects are a move skipped by `bt`/`bf`, compare values `movt`
  or `negc`.
- FPU: FPSCR.SZ stays 0 (doubles move as two singles, low word at the
  lower address on little endian); PR is 1, double precision, at entries,
  calls and returns (the ABI's and the kernel's FPSCR_INIT). A run of
  single precision operations switches PR to 0 before its first and back
  right after its last (`sts fpscr, r0`, bit 3 of the swapped halves,
  `lds r0, fpscr`), through moves, memory accesses and the negation and
  absolute value of singles, which work in both modes. Across blocks a
  greatest fixpoint keeps the mode: a block is entered in single precision
  when all its predecessors end in it, which they do when they end in
  branches to such blocks only (blocks of only a jump count as edges,
  but for the one predecessor's conditional branch: a switch there leaves
  a loop in single precision on its exit edge, not twice per iteration) and
  their last mode bound operation is a single precision one, or they have
  none and are entered so, or all those successors start with one (a
  switch before the branches takes the place of theirs). Single precision
  loops switch on entry and exit only, no path switches more often than
  block by block. Conversions are double precision ones: `float` and `ftrc`
  of doubles, `fcnvsd`/`fcnvds` for singles (one rounding), `u32` adding
  2^32 where negative; `a <= b` is `fcmp/gt` or `fcmp/eq` (ordered).
- Fused multiply-adds of singles (`FT_FMAF`, f32 only: contraction and
  `fma`; doubles call `__rv_fma`) are `fmac fr0, frm, frn` (single
  precision, rounded once: SH-4 CPU Core Architecture, ADCS 7182230F, 6.3
  and the FMAC page), as gcc 16 emits them (`fmasf4`, `*fmasf4` under its
  default `-ffp-contract=fast`): the multiplicand that dies there is
  copied to fr0, and functions with them allocate dr0 last, so loop
  accumulators stay out of it. A correctness limit on hardware, the same
  as gcc's code: Linux runs with FPSCR.DN 0 (FPSCR_INIT), where an `fmac`
  with a subnormal operand (no NaN among them) raises the FPU error; the
  kernel's `ieee_fpe_handler` emulates it for `fadd`, `fsub`, `fmul`,
  `fdiv` and the conversions but not for `fmac`, so the program gets
  SIGFPE. Only subnormal operands of contracted products or `fma` trigger
  it (`-ffp-contract=off` avoids the contracted ones); qemu computes them
  without the trap.
- Inner products of single quads (`fipr fvm, fvn`, FPSCR.PR 0; SH-4 CPU
  Core Architecture 6.5.1 and the FIPR page) are the vector unit: 16-byte
  `f32` lanes with `VC_DOT` only, so the loop vectorizer takes sums of
  products and of lanes (with a quad of ones) where floats may be
  reassociated (`-fassociative-math`, from `-O3` on): four `fmov.s @r0+`
  load a quad, `fipr` leaves the sum in its last single, `fadd` adds it to
  the scalar accumulator. fipr is approximate (the manual's error bound:
  the largest product times 2^-MIN(digits) plus the result's 2^-23, at
  least 2^-149; FPSCR's inexact always set), so it differs from the
  sequential sum in the last bits like any reassociation; qemu computes it
  as the sequential IEEE sum, so tests compare exact values (small
  integers), not bits. Allocatable quads are fv0, fv4 and fv12 (sharing
  storage with dr0-dr6, dr12 and dr14: `RegInfo::alias`); fv8 holds the
  FPU's scratch pairs and is the quads' scratch, they spill to 16-byte
  slots. Not used yet: `fmov.d` pair moves with FPSCR.SZ 1 (a mode of its
  own), `ftrv`; `fsrra`/`fsca` are SH-4A instructions. qemu 11.0.2 takes
  `fipr` only with PR 1 (an illegal instruction with PR 0, the manual's
  mode; 11.1.3 and 11.1.4 check PR 0), so `tests/run.sh` runs SH-4 under
  `$QEMU_SH4`, default `objs/qemu-sh4/build/qemu-sh4` (qemu 11.1.4's
  `sh4-linux-user`), else the system's; its fipr and ftrv helpers read the
  bank from SR instead of FPSCR.FR, harmless while FR stays 0.
- 64-bit sums carry in T (`FT_CARRY`): `clrt` and `addc`/`subc` for the
  low word, `addc`/`subc` for the high one (as GCC's `adddi3`); between
  them come only constants (`mov`), copies and reloads, which leave T
  (compares, `tst`, `dt`, the one-bit shifts and `negc` set it). Objects
  at `-O2`: `tests/int64.rv` 132 instructions smaller (1.2%),
  `tests/wide.rv` 90, the runtime's `printf` 48; Richards 2 more (a sum
  with a constant takes it in a register for `addc`).
- No division (the helpers), `mul.l` and `dmulu.l` for `MulHU`, shifts by
  constants as `shll`/`shll2`/`shll8`/`shll16` (and right) where two
  suffice, else and for variable counts `shld`/`shad` by r0 (the count
  negated for right shifts), byte swaps by `swap.b`/`swap.w`.
- Linux SH ABI (as GCC implements it, the compatibility reference):
  words in r4-r7, singles in fr4-fr11 with the
  halves of a pair swapped on little endian (the first single in fr5),
  doubles in dr4-dr10; an argument that does not fit whole into the
  registers left goes on the stack, later ones may still take them;
  aggregates as words, a record of one float as that float; results in
  r0 (r0:r1 for 64 bits), fr0 or dr0, aggregates of an integer mode that
  their alignment allows (1 byte, 2, 4 and 8 bytes aligned) in r0/r1,
  others through memory at r2 (rivr's several results: r0, r1, dr0, dr2).
  Callee saved r8-r14, fr12-fr15, pushed with pr through `@-r15` and
  popped through `@r15+` (shrink-wrapped, the call frame notes of a pop in
  a delay slot follow it). 8-byte scalars are 4-byte
  aligned in structs (`Target::maxAlign`), the tests print such sizes from
  `tests/NAME.sh4.expect`.
- `trapa #0x1f` system calls (the unified trap of the kernel's
  `entry-common.S`; number in r3, arguments in r4-r7, r0, r1, `-errno` in
  r0); `mmap` is `mmap2`. ELF `EM_SH`, flags `EF_SH4`, `R_SH_DIR32`; DWARF
  registers r0-r15 0-15, pr 17, fr0-fr15 25-40.

i860 backend (`codegen/i860/`, a first version: executables and objects,
no JIT without an i860 host), for the i860XR and the Linux/i860 ABI of
the port in `~/src/i860` (its GCC, musl and kernel):

- Registers: r16-r27 caller saved, r3-r15 callee saved (r3 is no frame
  pointer, as with the port's gcc on Linux); r28/r29 the spill scratch,
  r31 the encoder's temporary for constants and large displacements, r30
  the thread pointer (never touched), r1 the return address. Doubles and
  singles in even FP registers (pairs, the low word in the even one);
  odd registers are only calling convention locations, which use and
  define their pair. f8-f26 caller saved, f4/f6 callee saved (saved
  together as a 16-byte aligned quad with `fst.q`/`fld.q` when both are
  used, else `fst.d`/`fld.d`), f28/f30 spill scratch. f2 stays unused
  because of a MAME model bug (below).
- Constants and addresses by `orh`/`or` (absolute; `R_860_HIGH`/`LOW0` in
  objects), loads and stores with 16-bit displacements, whose low bits
  encode the size (`ld.l` 4-aligned, `fld.d` 8-aligned; `st.x` split
  around the register); larger or misaligned displacements through r31.
  `ld.b`/`ld.s` sign extend, unsigned ones add an `and`. A global plus a
  displacement is `orh` of the high half adjusted for the sign of the low
  one (`R_860_HIGHADJ`) into a register and the access at the low half
  (`R_860_LOW0` to `LOW3` keep the field's size bits, `SPLIT0`/`SPLIT1`
  for `st.x`), for globals aligned to the access outside loops (`foldsData`
  keeps shared or in-loop globals in a register). With `--pic`
  (`-shared`) addresses come from the PC, which the i860 reads only through
  `call`: `call .+8`, `orh` of the adjusted high half of S - r1 in its
  delay slot, `adds` of the low half, `addu r1` (the port's `@pc@ha`/`@pc@l`,
  `R_860_HAPC`/`LOPC` in objects; r1 is saved as for calls, the
  shrink-wrapped frame covers their blocks: `Target::writesRA`), globals are
  accessed through such an address. `ld.x`, `fld` and `fst`
  take base + index registers (`FT_INDEXED` through the shared address
  modes; `st.x` has no register form); the index is unscaled, so scaled
  ones stay with the strength reduction (`indexUnscaled`). 4- and 8-byte
  FP loads and stores (`fld.l`/`fld.d`/`fst.l`/`fst.d`) also use
  pre-increment auto-update addressing (`A` bit = 1, aligned 16-bit
  immediate or register step), and direct sibling tail calls (`P_TAIL`)
  emit `br` after the epilogue. An in-order scalar CPU scheduling model
  (`i860` in `codegen/cpu.cc`) is enabled by default for non-pipelined
  code. Executed
  instructions: Dhrystone -15.7%, Richards -10.2%, SciMark -3.3%,
  SHA-256 -2.9%, CoreMark -2.7%, LINPACK -2.7%, Adler-32 -2.0%, image
  -1.5%, UTF-8 -1.0%.
- Compares set CC: `xor` (equal), `subs`/`subu` and the immediate forms
  `adds`/`addu` with the negated constant (signed and unsigned order,
  operands swapped for the other direction), `and` for bit tests, `pfeq`
  and `pfgt`; `a <= b` is `pfgt b, a` or else `pfeq`, not `pfle`: NaN
  operands trap, and the kernel's emulation (`fpemu.c`) treats `pfle` like
  `pfgt`, clearing CC for unordered operands where the hardware sets it.
  A compare and its branch are one machine instruction, so nothing that
  sets CC comes between: `bte`/`btne` (16-bit word offset) when they
  reach, else the compare and the non-delayed `bc`/`bnc`; a value 0/1 is
  the compare, `bc.t` over a 0 with the 1 in its slot (`bc.t` runs its
  slot only when taken).
- Delay slots by the shared filler (`codegen/delay.cc`): `br`, `call`,
  `calli` and `bri` always run theirs, filled from before them, `br` also
  from its target (going past it). `bc.t`/`bnc.t` run the slot only when
  taken, the annulling form: a compare and branch that needs `bc`/`bnc`
  becomes `bc.t`/`bnc.t` with a copy of its target's first instruction
  where the filler predicts it taken (a loop's back edge, not its exit,
  else backward; not taken, the skipped slot costs); `bte`/`btne` and the two branches of `a <= b` have no
  delayed form. `calli` sets r1 before its slot (MAME's `call` after it),
  so r1 stays out of calls' slots. The hardware interlocks, there are no
  hazards. A fault in a slot resumes at the branch (the kernel's
  `i860_fixup_delay_slot`, as the firmware and the Stardent kernel): the
  faulting instruction has not written anything, and an FP source
  exception the kernel emulated is killed by KNF on the rerun, so the
  slot needs no rule beyond the dependences. Measured on SHA-256,
  Dhrystone, CoreMark, Richards, LINPACK and SciMark with their runtime:
  599 of the 673 `br`/`call`/`calli`/`bri` slots filled (89%; the rest
  have nothing before them to take, such as calls right after calls), 95 compare and branches turned
  into `bc.t`/`bnc.t`; CoreMark's text 3021 to 2866 words. Executed
  instructions (`tests/bench/i860-time.sh`): CoreMark -1.9%, Richards
  -4.7%, LINPACK -1.2%, SciMark -1.9%, Dhrystone -1.6%, UTF-8 -1.4%,
  SHA-256 unchanged (its loops have no jumps; a `bc.t` executes as many
  instructions as a `bc`, the gain of the taken form is the real
  machine's).
- Counted loops (`FT_CLOOP`, `CL_SIGNED | CL_NOCALL`, see the optimizer):
  `bla` adds the step (-1, a register) to the count and branches while
  LCC, which it sets from the count before the add (`count >= 1`, signed);
  the entry sets the count and primes LCC by a `bla` to its own fall
  address, placed after the phi copies of the block, which may fill its
  slot. The count stays in a register (`Target::branchDef`: a spill
  store after `bla` would run on the exit alone). `bla` always runs its slot: from before, the fall-through, or the
  target's first instruction where harmless on the exit, which lets a
  latch of phi copies and a jump be passed. Beyond 16 bits, `bla` branches
  to a `br` that the way into it jumps over. A fault in the slot resumes
  at `bla` with its add undone (the kernel). Executed instructions
  (`tests/bench/i860-time.sh`): LINPACK -3.6%, SciMark -3.0%, CoreMark
  +0.05% (loops of 10 iterations: the setup, a count, the sign split, the
  step and the prime, costs what the latch saves), the rest unchanged.
- Pipelined FP (`codegen/i860/pipe.cc`, `-O3`): `pfadd`, `pfsub`,
  `pfmul`, and the dual-operation `pfam`/`pfsm` (`r2p1`/`r2s1` with a
  prologue `r2pt` KR load, fusing loop-invariant `FMUL` + `FADD`/`FSUB`
  pairs into one FP instruction) write to their destination the result
  their unit took a depth earlier (adder 3, multiplier 2 for double and 3
  for single sources;
  the last stage's precision is its producer's) and start their own. A
  single block `bla` loop is pipelined before register allocation: Rau's
  iterative modulo scheduling (`codegen/modsched.h`, with IA-64) at one
  node a cycle gives the kernel order (loads two, scalar FP three cycles
  ahead of their users), then each node a stage (run r handles iteration
  r - stage, as GCC's `i860-pipe.cc`): a result lands in the register of
  the operation that pops it, and as no value lives longer than a run
  (no modulo variable expansion, no rotating registers) its users read
  it in that run after the pop or in the next before it; these
  equalities and the memory order across iterations are difference
  constraints (Bellman-Ford). An access at an induction pointer (copies
  and constant additions, one step per iteration) addresses it from the
  pointer's register with a displacement for its stage. The loop becomes
  S - 1 prologue runs, the kernel N - S + 1 times (a second `bla`) and
  S - 1 drain runs; a node without data in a run is left out, a
  pipelined operation then pushes f0 (`pfadd f0,f0`) so the pops go on.
  The original loop stays for N < S and when two pointers, one stored
  through, cover overlapping ranges over the N iterations (checked at
  run time, power of two steps); accesses at other bases with stores,
  globals or address-taken slots beside pointers, and other units' uses
  (`fmlow`, `famov`, `ftrunc`, compares) keep a loop scalar, as do live
  out pipelined values. A pipelined operation reading a source in its
  destination register gets the popped value instead (the hardware's
  bypass), so its destination never shares a register with a source
  (`Target::earlyDef`: the allocator starts the definition at the uses;
  spilled ones take another scratch register). The kernel's traps save
  the pipelines (not system calls, which these loops do not make). Each
  schedule is checked by simulating its runs for several N: every use
  reads the definition it reads in the loop, every pointer the iteration
  its displacement assumes, the values live after it end as the loop's;
  a failing schedule is not used. `tests/pipe.rv` (built at `-O3`) runs trip
  counts 0 to 19 of axpy, scaling (double and single), sums, dot products, a
  recurrence through memory and overlapping arrays. Measured, MAME
  charging every instruction alike: LINPACK +4.4% executed instructions
  (the prologue, the drain's f0 pushes and the range checks; its daxpy
  kernel keeps its 10 instructions), `.text` 9528 to 11192 bytes. What
  it gains is the latency: the scalar loop waits on each `fld`, `fmul`,
  `fadd` and `fst` in turn, the kernel reads every FP result a run after
  it was started; unmeasured without the machine.
- Dual-instruction mode (`I860Emitter::prepare`, after the delay slots):
  a pair is an FP instruction at 8 bytes and a core one after it, one
  issue step; an FP instruction with the D bit in single mode switches to
  pairs after the next instruction, the first pair without it back after
  the next pair (the port's kernel and MAME model it so). The body of a
  single block `bla` loop of one-word instructions becomes pairs: the FP
  and core instructions as two streams in their order, each pair of
  independent halves (no register or memory conflict either way: which
  half sees the other's result is not defined), a half alone with `fnop`
  or `nop`; `bla` joins the last FP half or a `d.fnop` and goes to the
  first pair, its slot is a pair with `fnop` (a real FP half could not
  run again when the kernel resumes a faulting slot at `bla`; an FP slot
  goes before `bla`, a copy of the first instruction is dropped). The
  block starts at 8 bytes (`Emitter::blockAlign`) with `d.fnop` and `nop`
  run singly; the next block begins with two pairs of `fnop` and `nop`,
  which leave dual mode and cost nothing in single mode. Only where the
  pairs are fewer than the instructions, not at `-Os`. Executed issue
  steps (a pair one, as MAME charges it): LINPACK -3.1% (the pipelined
  daxpy kernel 8 pairs for 10 instructions), SciMark -1.3%; the rest have
  no such loops with FP instructions.
- Vectors (`FT_VEC`, 8 bytes aligned to 8, in FP pairs: `fld.d`, `fst.d`):
  only what is exactly lane-wise. Word lanes add, subtract and negate by
  the graphics unit's `fiadd.ss`/`fisub.ss`, one per half (each half its
  own instruction, the high one keeping the low half), single lanes add,
  subtract and multiply by `fadd.ss`, `fsub.ss`, `fmul.ss` per half,
  negate through the sign bits; splats by `ixfr` and `ixfr.h`, or
  `fiadd.ss` with f0 into both halves; 4x16-bit and 2x32-bit unsigned
  minimum (`UMin`) directly by the 3D graphics unit's `fzchks`/`fzchkl`,
  and unsigned maximum (`UMax`) as `~min(~a, ~b)` via 64-bit `fisub.dd`
  from `-1`. Not lane-wise, so not used:
  `fiadd.dd` (one 64-bit lane: on a 32-bit target the
  legalized 64-bit integers never reach the vectorizer), `faddp` and
  `faddz` (a 64-bit sum whose carries cross the pixels, feeding MERGE),
  `form` (OR with MERGE), `pst.d` (stores the pixels PM selects); there are no
  lane-wise logical operations, shifts, products of words or compares,
  nor any of 8-bit lanes. Executed instructions of two loops of
  4096 words and singles (add, saxpy): -30%; the vector test -0.08%;
  `tests/vecpair.rv` (lengths 0 to 19, aligned and misaligned) +0.6%, its
  loops too short for the alignment and overlap checks.
- Multiplication in the FP unit: `ixfr` both words, `fmlow.dd` (the low
  word of the product of the low words), `fxfr`; constants of up to 4
  signed digits as shifts and adds. `MulHU` (division by constants) from
  the four products of 16-bit halves. No division, square root or FP
  division instructions: the target's helpers (`codegen/i860/helpers.cc`,
  rivr source) divide and take square roots correctly rounded from IEEE
  multiplications and additions: Newton-Raphson, one step with the exact
  remainder (Dekker's product), then the exact remainder picks the
  correctly rounded neighbour; subnormal quotients round at 2^-1074 with
  ties decided by the remainder's sign. Checked bit for bit against x86
  on 18 million random and edge operands. Word division through the
  double quotient, which is exact once truncated.
- Rotates by `shr` into SC and `shrd`; FP negation and absolute value
  flip the sign bit through r31 (`fxfr`, `xorh`/`andnoth`, `ixfr`); word
  to double by 2^52 + x built from its words minus 2^52, `ftrunc` to
  words; `famov` between precisions; moves by `fiadd` with f0.
- Linux/i860 ABI (the i860 port's GCC, checked against its output): words in
  r16-r27, 64-bit pairs in the next two, unaligned; floats in the words
  f8-f15, doubles at an even one; an argument that does not fit takes the
  stack aligned to its size while later ones still count the class's
  registers; aggregates always on the stack (aligned to 4 to 16 bytes);
  results in r16/r17 or f8, aggregates through memory at r16 (returned
  there too); narrow arguments are not extended by gcc (`ABI_EXT_NONE`);
  rivr's several results in r16-r27 and f8, f10, f12, f14.
- Frames from sp: outgoing arguments, slots, saved registers, r1; 16-byte
  aligned, shrink-wrapped, DWARF CFI with gcc's register numbers (r0-r31
  0-31, f0-f31 32-63, the return address r1).
- `trap r0,r0,r0` system calls (number r28, arguments r16-r21, result
  r16, every other register kept); the asm-generic table (`mmap` is
  `mmap2`, 222). ELF `EM_860` with RELA relocations: `R_860_PC26` (the
  linker subtracts the 4), `R_860_HIGH`/`LOW0`, `R_860_32` for data and
  debug words; relocated fields in debug sections of objects are zero, as
  GNU ld's i860 adds them to the addend.
- MAME's i860 model (`insn_fldy`) loads nothing for `fld.q` into f0, which
  the kernel's trap exit uses for f0-f3, so f2/f3 keep their old value: a
  result the kernel emulated there (special operands, underflow) is lost.
  GCC's code is affected the same way; rivr leaves f2 unallocated until
  the model loads f2/f3.
- Subnormal products are rounded twice under emulation, so `tests/fdiv.rv`
  fails its two product hashes on i860 (its quotients, from `__rv_fdiv`,
  are right): MAME's `fp_calc` never sets the MA/AA bits ("rounded by
  adding one", Programmer's Reference 240329-002, 3.8 and 7.4.2), and the
  kernel's `denormalize()` (fpemu.c) rounds the trap's 53-bit result again
  without them. A handler using MA/AA and MI/AI rounds once.

AVR backend (`codegen/avr/`, the ATmega2560, a freestanding proof of
concept: executables under qemu-system-avr; no floats, objects, JIT or
call frame information yet):

- 16-bit words in register pairs: the allocator's register k is
  r(2k):r(2k+1), low byte first. r4-r17 (callee saved) and r18-r25
  (caller saved) are allocated, 11 pairs; r2:r3 and X (r26:r27) are the
  spill scratch (r2:r3 is callee saved, so a function whose spill code uses
  it saves it), r0 a temporary, r1 zero, Y the frame pointer and Z the
  emitter's temporary and pointer register (constants into r0-r15,
  displacements beyond 63, products, shift counts, indirect calls). An
  8-bit value takes a pair, extended like every narrow value.
- Selection: two-address word operations as byte pairs (`add`/`adc`,
  `sub`/`sbc`, `and`, `or`, `eor`), immediates by `subi`/`sbci`, `andi`,
  `ori`, `adiw`/`sbiw` where the register allows them, else through Z;
  constant shifts as byte moves and single bits, variable ones as a loop
  on r30 (counts modulo 16); the low word of a product from three 8x8
  `mul`, the high word (`MulHU`, so division by constants by Granlund and
  Montgomery) from four with their carries in r30, r31 and the operand's
  low byte once it is used; compares `cp`/`cpc` (`cpi` for upper
  registers) and `brxx`, a constant on the left or a `<=` turned into
  `<` k + 1, values 0/1 by a branch over `ldi`; loads and stores through Y
  or Z with `ldd`/`std`, globals with `lds`/`sts`, stores of zero from
  r1; byte swaps by moves. Features `FT_MUL`, `FT_BSWAP` (16 bits) and
  `FT_MISALIGNED` (every access is bytes): rotates, selects and division
  come from the generic expansion and the soft prelude.
- Frames: the used callee saved pairs pushed, then Y = SP - F written to SP
  with interrupts off (`in`/`sbiw`/`cli`/`out`, avr-gcc's sequence);
  outgoing stack arguments at Y + 1, the slots above them, incoming stack
  arguments above the pushed registers and the 3-byte return address of
  the 2560's 17-bit PC (Y + F + saved + 4). Shrink-wrapped.
- Branches: `brxx` within 64 words, else the inverted branch over `rjmp`
  (2K words) or `jmp`; calls `call` (22-bit word addresses), indirect ones
  `icall` through Z. Jump tables: the offsets in the code memory after the
  function, read by `elpm` with RAMPZ from the table's 24-bit address,
  then `ijmp`.
- avr-gcc's calling convention (`CC_AVR`, `comp/abi.cc`): arguments of
  their size rounded up to even from r25 down to r8 (a 32-bit value in
  r22-r25, low byte first), the first that does not fit and all after it
  on the stack unaligned (odd sizes keep their bytes: `ArgLoc::byte`);
  results in 2, 4 or 8 bytes ending at r25 (r24, r22, r18), aggregates of
  up to 8 bytes there, larger ones through memory at the pointer in r24;
  rivr's several results in r24, r22, r20, r18. The upper byte of a char
  is unspecified (`ABI_EXT_NONE`). Every type is byte aligned
  (`maxAlign` 1, as avr-gcc): `tests/enum.avr.expect`.
- Harvard memory: the data (read-only, relocated and writable) runs in the
  SRAM from 0x200 (ELF addresses 0x800200, avr-gcc's), its image is loaded
  into the flash right after the text (the segment's `p_paddr`,
  `harvardLayout` in `codegen/link.cc`, `Target::dataVA`); data pointers
  are SRAM addresses, function pointers word addresses (`Target::addrWord`).
  The startup stub at the reset vector clears r1 and SREG (interrupts off),
  sets SP to the end of the SRAM (0x21ff), copies the image with `elpm`
  (relocations of the layout's addresses, `RS_LAYOUT`), clears the zeroed
  data, calls `main` and sends the low byte of its result to USART1, then
  sleeps with interrupts off.
- The runtime (`lib/sys/avr.rv`): on a freestanding target system
  calls are calls of the runtime's function `__rv_syscall`
  (`Target::syscallFn`, words, missing arguments 0), so `std.rv` works
  unchanged: `write` sends to USART0, `exit` sends the code to USART1 and
  stops with interrupts off, everything else returns -ENOSYS.
- ELF: `EM_AVR` with `e_flags` 6 (avr6, which qemu checks against the
  machine), entry 0; for objects `R_AVR_CALL`, `R_AVR_16`,
  `R_AVR_LO8_LDI`/`HI8`/`HH8`, their `_NEG` and `_PM` forms (untested; a
  program's object needs the stub's layout symbols, not done).
- qemu-system-avr (11.0 and 11.1) ignores RAMPZ: `gen_get_addr` in
  `target/avr/translate.c` deposits the low byte of the RAMPZ value it
  keeps shifted by 16, so `elpm` reads the first 64 KB. Under qemu the data
  image and jump tables therefore have to lie below 64 KB; the tests keep
  their code below that (`tests/wide.rv` hashes its results in one place).
  On the chip the code reads all of the flash.
- Tests: `tests/avr.tests` lists the programs that fit and need no
  operating system, run under qemu-system-avr's `mega2560` machine by
  `tests/avrrun.cc` (USART0 to stdout, the first byte from USART1 is the
  exit status, then qemu is ended; a timeout as a guard).

CPU models and list scheduling (`--cpu NAME`, `codegen/cpu.cc`,
`codegen/sched.cc`):
- One table of models: the targets each applies to, the extensions it
  implies (through the target's `enableExt`, `--cpu +EXT` adds to them),
  in-order or out-of-order (an out-of-order core whose vector unit issues
  in order without renaming, `vecInOrder`: its regions with vector
  operations are list scheduled, its vector registers spread; below),
  issue width, the cycles an address register
  costs right after its definition (AGI), whether a branch's condition
  code writer stays before it, and per operation class (ALU, shift,
  multiply and divide of words and of 64 bits, load, FP/vector load,
  store, branch, FP add, multiply, divide, vector ALU, multiply, float,
  multiply by an immediate, a load that extends its narrow value) the
  latency, the cycles its unit stays busy, the cycles it holds the issue
  stage, the units it can issue to and whether it issues alone in its
  cycle (`OpCost::alone`: the Pentium's unpairable instructions take both
  pipes). A documented range takes its upper end. Without `--cpu` every target compiles as before (all test programs
  of all targets byte-identical at `-O2`), except where a target names a
  model for its default schedule (`Target::schedModel`): `sparc` and
  `sparc64` are scheduled for `ultrasparc3`, `alpha` for `ev5`, `rv64` for
  `generic`, `ppc64` and `ppc64be` for `970` (below).

  | model | targets | implies | issue | source |
  |-------|---------|---------|-------|--------|
  | `i486` | i386 | (baseline); no `bt`, `bts`, `btr`, `btc` (3 and 6 clocks against 1 for `or`: the manual's chapter 26); `inc` and `dec` for adding 1 and -1 (1 clock as `add`, one byte) | in-order, 1 | Intel486 Programmer's Reference Manual (1992), appendix E, tables 10.1 and 10.3 |
  | `i586` | i386 | (baseline: the Pentium has no cmov; MMX by `+mmx`, the Pentium MMX is no model of its own); no `bt` and its forms (`bt` 4 clocks, `bts`, `btr`, `btc` 7-14, none pairable, against 1 for shifts and logic: Agner Fog's tables); `inc` and `dec` for adding 1 and -1 (pairable in either pipe as `add`, one byte) | in-order, 2 (U and V pipes) | Agner Fog's instruction tables (Pentium and Pentium MMX) and microarchitecture manual ch. 4 |
  | `i686` | i386 | cmov (the Pentium Pro; MMX came with the Pentium II); no `bt` and its forms (as i486, without a source: Agner Fog's tables give its register forms one micro-op, as `or`) | out-of-order, 3 | MMX Technology Developer's Guide table 2-2; Agner Fog's instruction tables |
  | `k6` | i386 | mmx (the K6, no cmov; the K6-2 and K6-III with `+3dnow`, the K6-2+ and K6-III+ with `+3dnowext`); the Pentium Pro's costs (`i686`'s table, not measured) | out-of-order, 2 (two x86 instructions decoded per clock) | AMD-K6 Processor Code Optimization Application Note (21924C), chapter 3 |
  | `atom` | i386, x86-64 | i386: cmov, sse2, sse3, ssse3; x86-64: ssse3 (no LZCNT, BMI1 or BMI2: the Z550's CPUID); vector accesses peeled to 16-byte alignment (`movdqa`); prefetch, 512 bytes ahead (measured as i386 on the Z550; x86-64 follows it unmeasured); `lea` as `add` only where an ALU operation or a load feeds it (`leaAgu`, see Address modes) | in-order, 2 | Agner Fog's instruction tables (Atom) and microarchitecture manual ch. 14 |
  | `bulldozer` | i386, x86-64 | i386: cmov, sse2, sse3, lzcnt; x86-64: avx (with sse4.1, ssse3; no AVX2, no 3DNow!), lzcnt (ABM, without BMI1 and BMI2: 47414 §2.1, §9.7); prefetch (47414 §6.5) | out-of-order, 4 | Agner Fog's instruction tables (AMD Bulldozer, measured on an FX-6100) and microarchitecture manual ch. 21; AMD Software Optimization Guide for Family 15h (47414 rev. 3.08) §1.6.4, §2.1, §2.7, §6.5, §7.1.1, §9.7 |
  | `x86-64-v2` | x86-64 | sse4.1 (with ssse3); the level's CMPXCHG16B, LAHF/SAHF, POPCNT, SSE3 and SSE4.2 have no rivr extension (rivr emits none of them: no popcount operation, no 64-bit compare of vectors before AVX2) | out-of-order, 4 | the levels share one table for the out-of-order cores from Haswell to Zen 4: the upper ends of Agner Fog's instruction tables (Haswell, Skylake-X, Zen 1 to 4) and microarchitecture manual (tables 10.1, 10.2, 11.1, 11.2) |
  | `x86-64-v3` | x86-64 | avx2 (with avx, FMA), f16c, bmi, bmi2, lzcnt; MOVBE has no rivr extension (OSXSAVE is the operating system's) | out-of-order, 4 | the shared generic table |
  | `x86-64-v4` | x86-64 | avx512 (rivr's: F, BW, DQ on 64-byte vectors; CD and VL unused), f16c, bmi, bmi2, lzcnt | out-of-order, 4 | the shared generic table |
  | `603` | ppc | (baseline) | in-order, 2 + branch | MPC603e User's Manual ch. 6, tables 6-4 to 6-6 |
  | `7400` | ppc | altivec | in-order dispatch, 2 + branch | MPC7400 User's Manual ch. 6, tables 6-6 to 6-9 |
  | `power4` | ppc64, ppc64be | fsqrt (no AltiVec, isel or ISA 2.06) | out-of-order from dispatch groups of 4 + branch (`group`) | Tendler et al., "POWER4 System Microarchitecture", IBM J. Res. Dev. 46(1), 2002; the POWER4 Redbook (SG24-7041) 2.3.8, 2.3.9, 3.1.7; load-use penalties from the 970FX User's Manual 1.2.1.1; multiply, divide and branch latencies without public source |
  | `970` | ppc64, ppc64be | fsqrt, altivec (the G5: POWER4 with VMX) | out-of-order from dispatch groups of 4 + branch (`group`) | the POWER4 costs; its VMX unit's 19, 22 and 25 stages (970FX User's Manual 1.2.1.1): simple 2, complex 5, float 8 (the 2 without public source) |
  | `power6` | ppc64, ppc64be | fsqrt, altivec, fprnd (its VMX unit; GCC's `-mcpu=power6` leaves AltiVec off) | in-order, 5 | FX 1, loads 2, multiply 16 and divide 44/56 unpipelined, FP 6, divide 32, VMX on the FP units; no public source checked (Le et al., IBM J. Res. Dev. 51(6), 2007, is not freely available) |
  | `e5500` | ppc64, ppc64be | isel (no fsqrt, AltiVec or ISA 2.06 conversions; ldbrx unknown); 64-byte lines for the prefetching | out-of-order, 2 | the e5500 Core Reference Manual needs an NXP account (not read): the e6500's table 10-4, whose units the E6500RM's table 1-3 lists unchanged from the e5500 but mfocrf; Freescale's e5500 white paper (64BTTCHNLGYWP) |
  | `e6500` | ppc64, ppc64be | isel, altivec (the e5500's and AltiVec, no VSX or fsqrt; its ldbrx, E6500RM table 3-12, not implied); 64-byte lines for the prefetching | out-of-order, 2 | e6500 Core Reference Manual (E6500RM rev. 0), tables 3-1 and 10-4 |
  | `cell` | ppc64, ppc64be | fsqrt, altivec (the 970's set: no isel, VSX or ISA 2.06 conversions; ldbrx only microcoded) | in-order, 2 | Cell BE Programming Handbook v1.11 (2008), appendix A: tables A-1, A-3, A-4, A-8, A.2, A.5, A.6.1 |
  | `power8` | ppc64, ppc64be | fsqrt, isel, fpcvt, ldbrx, vsx (with altivec), fprnd | out-of-order, 8 | POWER8 Processor User's Manual (SCM) v1.3, table 10-16 |
  | `power10` | ppc64, ppc64be | the POWER8 set (Power ISA 3.1, whose AIX and Linux compliancy subsets require VMX and VSX; ISA 3.0/3.1 instructions not emitted yet) | out-of-order, 8 | approximated until IBM's POWER10 Processor User's Manual: Hot Chips 32 (2020, Starke and Thompto), Thompto et al., ISCA 2021, REDP-5675 for POWER10's structure and load latency; the POWER9 Processor User's Manual v2.1 (OpenPOWER) for the rest |
  | `r4000` | mips, mipsel (MIPS III; below n64's MIPS IV) | (no MIPS32r2) | in-order, 1 | R4000 Microprocessor User's Manual 2nd ed., §3.3, tables 2-2 and 6-16 |
  | `r10000` | mips* | (MIPS IV; no `r2`), n64: pref | out-of-order, 4 | R10000 Microprocessor User's Manual v1.1, table 1-2; fetch blocks §1.6 |
  | `armv7` | arm | (baseline; `--cpu armv7+neon` for the NEON unit) | in-order, 2 | the Cortex-A9: Cortex-A9 FPU TRM (ARM DDI 0408I) table 2-1, NEON MPE TRM (DDI 0409G) ch. 3, Cortex-A9 TRM (r4p1, ARM 100511) appendix B for the integer core |
  | `niagara4` | sparc, sparc64 | vis3 (with vis2), cbcond; sparc: V8+ | out-of-order, 2 per thread | the SPARC T4 Supplement (draft D0.4, 2012) A.3, table A-1; Oracle's T4 white paper (2012); untested on hardware |
  | `ultrasparc3` | sparc, sparc64 | vis2, prefetch; sparc: V8+ | in-order, groups of 4 | the UltraSPARC III, IIIi and IV: the UltraSPARC IIIi Processor User's Manual (Sun, 2003), 3.1.2 and table 4-5 |
  | `ultrasparc` | sparc, sparc64 | vis (VIS 1); sparc: V8+ | in-order, groups of 4 | the UltraSPARC I and II with the III's costs (no table of their own) |
  | `ev5` | alpha | (baseline: the 21164A is the EV56), prefetch | in-order, 4 (E0, E1, FA, FM) | the 21164 and 21164A: Alpha 21164 Hardware Reference Manual (EC-QAEQD-TE, 1996), 2.2, tables 2-8 and 2-9 (four-issue, integer pipeline 7 stages, FP 9) |
  | `ev6` | alpha | fix, mvi, prefetch (the 21264's AMASK, its manual's table 2-15; CIX came with the 21264A, `--cpu ev6+cix`) | out-of-order, 4 (U0, U1, L0, L1; FA, FM) | Alpha 21264/EV6 Hardware Reference Manual (Compaq DS-0027C-TE, 2002), 2.3 |
  | `generic` | rv64 | (baseline; rv64's default schedule) | in-order, 2; loop heads and functions 8-byte aligned (at most 6 bytes of padding) | the SiFive U74: U74 Core Complex Manual 21G3.02.00, 3.3 and table 6, appendix D tables 179 and 180; 3.2.5 and 3.2.6 (a branch to an unaligned 32-bit instruction costs a cycle, predicted branches are free only to 8-byte-aligned targets) |
  | `rva22` | rv64 | c, zba, zbb, zbs, zicbop, zicclsm, zfhmin (the RVA22U64 mandatory extensions rivr has; `+v` adds RVV 1.0, `+xtheadvector` experimental RVV 0.7.1 — unexecuted pending T-Head C9xx hardware or `xuantie-qemu`) | out-of-order, 4; vector unit in order | RVA22 Profiles 1.0 (shares `rva23`'s `rvooo` table) |
  | `rva23` | rv64 | c, zba, zbb, zbs, zicond, zicbop, zicclsm, zfa, zfhmin, v, zvbb, zvfhmin (the RVA23U64 mandatory extensions rivr has; zicond: selects as czero.eqz, czero.nez and or) | out-of-order, 4; vector unit in order | the SpacemiT X100 (K3), measured there (`tests/bench/rvlat.cc`; no public timing documentation found); RVA23 Profiles 1.0 |
  | `armv8.2` | arm64 | fp16 (the Cortex-A76 class: FP16 arithmetic, the N1 guide's H-form operations) | out-of-order, 4 | the generic AArch64 out-of-order table: Arm's Neoverse N1 Software Optimization Guide (PJDOC-466751330-9707 issue 4.0, the A76's core), checked against the Neoverse N2's (PJDOC-466751330-18256 issue 5.0) |
  | `armv9` | arm64 | fp16, sve2 (with SVE: the Cortex-A710 class, the N2 guide's section 2) | out-of-order, 4 | the same generic table |

  Key values: i486 ALU 1, shift 2, `imul` 13-42, `idiv` 43, the FPU
  concurrent to the integer unit after 3 clocks (`fadd` 10, `fmul` 16,
  `fdiv` 73), AGI 1; Atom ALU 1 on two ports, integer loads 1 (3 after the
  pointer changed: AGI 2), SSE loads 4, `imul` 5 (64 bits 13), `addsd` 5,
  `mulsd` 5 every 2, `divsd` 60; 603 multiply 2-5 and divide 20 in its one
  integer unit, loads 2, `fadd` 3, `fmul` 4 every 2 cycles, `fdiv` 33;
  7400 two integer units (IU1 multiplies, divides 19), FPU 3 cycles
  pipelined, AltiVec simple 1, complex 3, float 4; R4000 loads 3 (two
  delay cycles), `mult` 12 of which 10 overlap, `div` 75, `add.d` 4, `mul.d`
  8, `div.d` 36; Bulldozer (one model for the family, Bulldozer's values)
  ALU 1 on EX0/EX1, `imul` 4 every 2 cycles on EX1 (64 bits 6 every 4),
  `idiv` 48 (64 bits 79) on EX0, loads 4 (SSE 6) on two AGLUs, one store
  per cycle, `addsd`/`mulsd` 6 on P0/P1, `divsd` 27 every 11, vector
  integer 2 on P2/P3, `pmulld` 5 every 2; `cmp`/`test` fuse with a
  following `jcc` (Agner ch. 21.5); the Pentium's U and V pipes: ALU
  operations, loads and stores pair in either, shifts by an immediate
  only in U, jumps only in V, `imul` 9 and `idiv` 46 issue alone and hold
  the issue (not pairable), x87 operations issue alone on the FPU (they
  pair only with `fxch`, which the stackifier adds after scheduling),
  `fadd` and `fmul` 3 (`fmul` every 2 cycles), `fdiv` 39 with integer work
  beside it, loads 1 and a result used as an address 1 more (AGI), MMX 1
  (multiplies 3) in either pipe; not modeled: imperfect pairing (two
  accesses to one dword or cache bank, read-modify-write pairs), prefixed
  and `0F` instructions (`movzx`, `setcc`) as not pairable on the P5,
  shifts by `cl` and rotates by other counts than 1 as not pairable (in
  the shift class), `fst` 2 cycles; the x86-64 levels (one table, the
  upper ends of Haswell to Zen 4 in Agner Fog's tables) ALU 1 on four
  ports, `imul` 3 (64 bits 3), `idiv` 30 (64 bits 103), loads 4, `addsd`
  4, `mulsd` and FMA 5, `divsd` 20, `pmulld` 10; POWER4 dependent integer operations a
  cycle apart (ALU 2), loads 4 (FP 6), `mullw` 5 (`mulld` 7), `divw` 36
  and `divd` 68 in FX2, FP 6 cycles pipelined in two units, `fdiv` 33;
  e5500 ALU 1 in two simple units, multiply 4 (64 bits 4-7, every 2-4)
  and divide 4-16 (64 bits 4-26) in the complex unit, loads 3 (FP 4),
  FP 7, `fdiv` 35 every 31; e6500 the same units with 64-bit multiply 5
  every 2, `fdiv` 35 unpipelined and AltiVec simple 1, complex 4, float 6
  (its `mfcr`, 5 cycles in the CFX, is not a class of its own); the Cell PPE
  (one thread) issues two in order to one FXU, LSU, branch unit and two
  VSU pipes, ALU 2, loads 2 (FP 1-2, model 2), a result used as an
  address 5 (AGI 3), `mullw` 9, `mulld` 15, `divw` 32, `divd` 64
  unpipelined and holding the issue (Handbook table A-1), FP 10 one
  per cycle, `fdiv` 74 (`fsqrt` 84) holding the FPU only, VMX simple and
  permute 4, complex 10, float 12; `armv7` (the Cortex-A9, whose integer
  core renames registers but whose FPU and NEON unit issue in order) two
  ALU pipes (ALU 1, an operand shifted by the ALU 2, extensions 2),
  `mul`/`mla` 4 every 2 cycles and `umull` 5 every 3 in P0's slot, loads 4,
  loads, stores, VFP and NEON on one issue unit (no public source),
  `vadd` 4, `vmul.f64` 6 every 2 cycles (`.f32` 5), `vdiv.f64` 25 issuing
  20 cycles (`.f32` 15 and 10), NEON integer 3-4 (model 4), multiply 7,
  float 5-6 (model 6), Q forms 2 issue cycles; `ultrasparc3` groups of
  four from two symmetric ALUs (ALU and shifts 1), the MS pipe (loads,
  stores, the multiplier and divider), a branch pipe and the FP add and
  multiply pipes; `lduw`, `ldx` and FP loads 2, the other integer loads
  (signed, bytes, halves) 3 (`OC_LOADEXT`), `mulx`/`umul`/`smul` 7 with
  single-issue groups over the 4 cycles after it (issue held 5 cycles),
  `udiv`/`sdiv` 40 and `udivx`/`sdivx` 72 the same way, FP add and
  multiply 4, `fdivd` 20 over 18 cycles (`fsqrtd` 29, not a class of its
  own), VIS FGA 3 and FGM 4; its `movcc` (2 cycles in MS and the branch
  pipe), the store data bypass (a store issues with the producer of its
  data) and the compare issuing with its branch are not modeled. A
  multiply that holds the issue stage costs `mulDigits` those cycles (four
  digits on the UltraSPARC III); `niagara4` (the T4, one thread) two
  per cycle, integer 1 on two slots, `mulx` 12 and divides 35 in the
  second slot (with FP and most VIS operations 11, `fdivd` 37), loads 5
  and stores in the load-store unit; out of order, so not scheduled
  (its costs serve `mulDigits` and the latencies the optimizer weighs);
  `ev5` four per cycle to the integer pipes E0 and E1 and the FP pipes FA
  and FM, ALU 1 on either integer pipe, shifts, byte operations (`zapnot`,
  `sextb`) and stores on E0, loads 2, `mull` 8 holding the multiplier 4
  cycles, `mulq` and `umulh` 12 holding it 8 (the multiplier a unit of its
  own, so a product does not block E0), FP add and multiply 4, `divt` 22
  on the divider; loads and stores not issuing together, the multiplier
  taking E0 again when it completes, `cmov`'s 2 cycles and the 21164's issue
  from aligned groups of four (the INT16 slotting, 21164 HRM 2.3.1;
  padding by `unop`) are not modeled; `ev6` (the 21264, out of order, so not
  scheduled; not the default) four integer pipes in two clusters, U0 and
  U1 for shifts, byte operations and conditional branches (U1 the
  pipelined multiplier, 7 cycles for all products) and L0 and L1 for loads
  and stores, adds and logic on all four, loads 3 (FP 4), FP add and
  multiply 4, `divt` 15 holding the adder pipe 12 cycles, 64-byte Dcache
  blocks as the prefetch line (against `--cpu generic+fix+mvi+prefetch`
  31 of 125 programs and kernels change, text 1235632 to 1236252 bytes:
  constant products by 7-cycle `mulq` become longer `s4addq`, `s8addq`
  chains); RISC-V `generic` (the U74, an in-order dual-issue core) pairs
  two instructions with at most one memory access, branch, FP operation
  and multiply or divide (the manual's dual-issue rules), ALU 1 and an
  address one cycle later (AGI 1: not in the manual, unmeasured), loads 3
  (the manual's bypass to most ALU users not folded), FP loads 2, `mul`
  3 pipelined, `div` 6-68 by its operands (one quotient bit a cycle by
  the manual's formula; modeled 68, its unit busy throughout), FP add,
  multiply and `fmadd` 7 (single 5), `fdiv`/`fsqrt` 9-58 every 8-58
  (single 9-36; modeled 58), conversions and compares 4 and moves 2
  (in the FP add class's 7), no vector unit; `rva23` (the X100 of the SpacemiT K3, measured there by
  `tests/bench/rvlat.cc`: cycles of dependent chains and independent
  streams) four a cycle, three ALUs, `mulw` 2 and `mul` 3 one a cycle,
  `div` 4 every 3 cycles (63-bit and 10-bit dividends alike), two loads
  a cycle, 3, FP add 3, multiply 4 and `fmadd` 5 two a cycle, `fdiv.d` 19
  every 18 (`.s` 11); the vector unit (VLEN 256) one operation a cycle in
  order, loads among them (FP loads share their class), stores every 2
  cycles, vector registers not renamed, ALU 3, multiplies 3-4 (with
  reductions 5), float 4-5 (`vfdiv` e64 66, not modeled), a word to a
  scalar register and back 12 (`vmv.x.s`, `vcpop.m`), `vsetvli`,
  `vle8ff` and `csrr vl` 20; its scalar regions not scheduled (the costs
  serve `mulDigits`, the latencies the optimizer weighs: a division or
  remainder by a constant stays `div` or `rem`, 4 cycles), its vector
  regions list scheduled (`vecInOrder`); no public timing documentation
  of the X100 or of another RVA23 out-of-order core was found;
  `armv8.2` and `armv9` share one generic AArch64 out-of-order table (architecture levels differ only in the extensions they imply), from
  Arm's Neoverse N1 Software Optimization Guide (PJDOC-466751330-9707
  issue 4.0; the N1 is the Cortex-A76's core), section 3: two
  single-cycle integer pipes and a multi-cycle one (multiplies, divides,
  `add` with an `lsl` beyond 4 and `bfi`, 2 cycles), two load-store and
  two FP/ASIMD pipes: word `madd` 2, X-form 4 every 3 cycles, `umulh` 5
  every 4 (the 64-bit class 5), `sdiv` 5 to 12 (X 5 to 20) not pipelined
  (the upper ends), loads 4, FP and vector loads 5 to 6, FP add 2, `fmul`
  3 and `fmadd` 4 (class 4), `fdiv` 7 to 15 every 7 on V0, ASIMD integer
  2, Q-form `mul` 5 every 2 on V0, float 2 to 4; dispatch of four
  macro-ops (4.1). The Neoverse N2 guide (PJDOC-466751330-18256 issue 5.0;
  the Cortex-A710's core) differs in multiplies (2, `umulh` 3, on two
  pipes), dispatch (five) and compare and branch fusion (4.14), none of
  which changes code where the model is not scheduled. Both guides give an
  `fmadd` an accumulate latency of 2 (the addend forwarded late), an
  add's, so a chain of them through the addend takes 2 cycles
  (`CpuModel::fmaAcc`, read by the accumulator rule of the FP
  contraction): loop-carried sums stay fused; with the product class's 4
  instead the LINPACK, SciMark and nn16 kernels' sums split into `fmul`
  and `fadd` (32 bytes each). Both guides (4.9) want branch targets and
  small loops in aligned 32-byte blocks, the target's loop placement
  (measured on the Cortex-A720). Out of order, so not scheduled; at `-O2`
  all test programs and kernels are byte-identical to `--cpu +fp16` and
  `--cpu +fp16+sve2` (the constant divisions stay sequences: their depth
  stays below the divide latency). The classification was checked by
  scheduling both models as in-order ones for a run (all programs pass
  under qemu's `cortex-a76` and `neoverse-n2`). What these cores have and
  rivr does not emit: for `armv8.2` Armv8.1's LSE atomics, CRC32 and
  `sqrdmlah` (RDM), RCpc (`ldapr`) and the dot product (`sdot`, `udot`);
  for `armv9` also pointer authentication, `fjcvtzs`, complex arithmetic
  (`fcmla`), `fmlal`, `frint32`/`frint64`, BTI, the SVE2 bit permutes
  (`bdep`), I8MM (`smmla`) and BF16 (`bfdot`), the instructions of the
  Armv8.3 to Armv8.6 levels the N2 implements (its guide, section 2);
  rivr has no atomics, so those wait for them. `--cpu +EXT` adds to the implied
  extensions (`--cpu bulldozer --cpu +sse4.1` keeps AVX).
- 64-bit PowerPC: the baseline is the 64-bit PowerPC of ISA 2.01 (POWER4)
  without its optional `fsqrt`, the common part of POWER4 and the e5500,
  as i386's is the i486. Models and `--cpu +EXT` add (`ext` bits,
  `PPC::enableExt`): `altivec` (VMX, the 970), `vsx` (POWER8's VSX and
  VMX of ISA 2.07 with direct moves, the `fmove` feature; implies
  altivec), `isel` (`select`), `fpcvt` (ISA 2.06 `fcfids`, `fcfidu`,
  `fcfidus`, `fctiduz`), `ldbrx` (`ldbrx`/`stdbrx`), `fsqrt` and `fprnd`
  (ISA 2.02, POWER5+: `friz`, `frim`, `frip`, `frin` for `FRound`;
  `frin` rounds halves away from zero, so the mode to even stays the
  expansion, `froundModes` 0x0f; not in the 970FX manual's ISA 2.01, the
  Cell Handbook's table A-1 or the e6500's, E6500RM table 3-1); `all`
  gives the POWER8 set, `--cpu power8` today's POWER8 code (byte-identical
  to the former default). Sources for what the models have: the POWER4
  Redbook (2.3.9) and the 970FX User's Manual (2.2.1.2: ISA 2.01 with the
  optional `fsqrt`, `fres`, `frsqrte`, `fsel`); the e500mc Core Reference
  Manual rev. 3, table 3-1 (the e5500's 32-bit predecessor: `fsqrt`,
  `fcfid*`, `fctid*`, `lfiwax` unsupported); the e6500 Core Reference
  Manual (E6500RM rev. 0) table 3-1 (`fsqrt`, `fre`, the ISA 2.06
  conversions and `frin` group unsupported; confirmed by `fsqrt` trapping
  on a real e6500, T4240), table 3-12 (`ldbrx`, which the `e6500` model
  does not imply yet) and table 1-3 (the e5500 to e6500 changes: AltiVec,
  threads, caches, branch prediction, `mfocrf`); the e5500 manual itself
  (e5500RM) needs an NXP account and was not read, so the e5500's `ldbrx`
  is unknown. The Cell PPE has `fsqrt` and AltiVec, the 970's set, no
  `isel`, `ldbrx` only microcoded (Cell BE Programming Handbook v1.11,
  A.2, tables A-1 and A-4). Its known costs the model's classes cannot
  carry: microcoded instructions (11 cycles to the first microword, not dual issued,
  Handbook tables A-3 to A-5, A.5: shifts by a register, `lha`/`lwa`,
  record forms of shifts, logic and multiplies), `mfcr` 34 cycles
  unpipelined (compare results as values, `SETCR`, are ALU ops here), a
  load after a store to the same address (load-hit-store, A.7.4), dual
  issue only of pairs at 8-byte aligned addresses (A.6.1; PowerPC has no
  nop padding for `loopAlign` yet), `mtctr` to `bctr` 10 and an FP
  compare to its branch 6 (no public source), the PPE's second thread. Without `fpcvt` the conversions are sequences of `fcfid` and
  `fctidz`: u64 to float halved from 2^63 with the dropped bit as a
  sticky bit, converted, and doubled by `fmadd[s]` with the converted top
  bit (one rounding); a 64-bit integer to `f32` first rounded to odd at
  bit 11 outside [-2^53, 2^53) (rounding to odd, Boldo and Melquiond,
  IEEE Trans. Computers 57(4), 2008; branch free
  by masks), so `fcfid` is exact and `frsp` the only rounding; float to
  u64 by `fctidz` of x and of x - 2^63, the second plus 2^63 where the
  first saturated. `tests/fcvt.rv` checks the rounding boundaries.
  qemu runs the big-endian modes on its e5500 (baseline, `cpu e5500`), e6500,
  POWER5+ (`cpu power4`; it has no AltiVec or isel), the 970 (`cpu
  cell`: qemu has no Cell; the 970 has its extensions, AltiVec and
  `fsqrt` without isel) and POWER8, the
  little-endian ones on POWER7 (qemu's first little-endian CPU, which
  catches nothing older), and the AltiVec variant on the 970 and POWER7;
  a disassembly of every test program per model has no newer mnemonic.
  `--jit` and `make bench` compile for the baseline unless `--cpu` (or
  `--cpu +EXT`) says otherwise; the host's CPU is not detected.
- `power10` (IBM POWER10) is approximated from public material until IBM's
  POWER10 Processor User's Manual (OpenPOWER members only) replaces its
  table. POWER10's own figures: decode and dispatch of 8 instructions a
  cycle (6 on POWER9), per thread domain (the SMT4 core equivalent) four
  128-bit execution slices that also take branches (twice POWER9's SIMD),
  two loads and two stores of up to 32 bytes per cycle, L1 data
  load-to-use 4 cycles with store forwarding adding none (Hot Chips 32,
  2020, Starke and Thompto; Thompto et al., "Energy Efficiency Boost in
  the AI-Infused POWER10 Processor", ISCA 2021, II.B; IBM Redpaper
  REDP-5675, 2.2). No POWER10 latencies are public, so the others are
  POWER9's (POWER9 Processor User's Manual v2.1, OpenPOWER, tables 25-4
  and A-1), the upper ends of its ranges: ALU, shifts and rotates 2,
  `mullw`/`mulld`/`mulhdu` 5 pipelined on each slice, `divw` 12-16 and
  `divd` 12-24 every 8 cycles on one divider per two slices, `lxvd2x` 5
  (`lfd` 4), `b`/`bc` 2, `fadd`, `fmul`, `fmadd` and their VSX forms 5-7,
  `fdiv` 27-33 every 7-8, VMX simple integer 2 (compares and permutes 3),
  `vmuluwm`/`vmsumuhm` 7, VSX float 5-7. The ISCA paper says POWER10's
  unified register file added stages to the execution pipeline, so
  POWER9's latencies may be low. Not modeled: the fusion of more than 200
  instruction pairs (ISCA), `fmaAcc` (no figure), loop placement (the
  target's). Extensions: POWER10 implements Power ISA 3.1 (Hot Chips 32),
  whose AIX and Linux compliancy subsets (Power ISA 3.1B, preface) require
  the scalar FP and SIMD (VMX and VSX) features, optional only in the
  scalar subsets, and have no optional category for the rest; so it has
  the POWER8 set (FP with `fsqrt` and `fri*`, the ISA 2.06
  conversions, `isel`, `ldbrx`, VMX and VSX). What ISA 3.0 and 3.1 have
  that rivr does not emit yet: modulo (`modsw`, `modud`), `cnttzw`/`cnttzd`,
  `setb` and 3.1's `setbc`/`setnbc`, `maddld`/`maddhdu`, `extswsli`,
  `darn`, DQ-form vector loads and stores (`lxv`, `stxv`, `lxsd`),
  `mtvsrdd`/`mfvsrld`, `xxspltib`, vector extract and insert, `xxperm`,
  the byte reversals `xxbrh`/`xxbrw`/`xxbrd` and 3.1's `brh`/`brw`/`brd`,
  `vcmpne*`, `vabsdu*`, `vctz*`, `xsmaxcdp`; from 3.1 prefixed loads and
  stores with 34-bit displacements (`pld`, `pstd`, `pli`, `paddi`) and
  PC-relative addressing (no TOC), `pdepd`/`pextd`, `cfuged`,
  `cntlzdm`/`cnttzdm`, vector 64-bit multiplies, divides and modulo
  (`vmulld`, `vdivsd`, `vmodsd`), 128-bit vector integers, `xxeval`,
  `xxblendv*`, `xxpermx`, the paired 32-byte loads and stores
  (`lxvp`/`stxvp`), mask operations (`mtvsrbm`, `vexpand*`, `vextractm`),
  string isolation (`vstribl`) and MMA (`xvf64ger` and the other
  outer products). qemu's `power10` runs the cpu mode (ALL) of `ppc64`
  and `ppc64be`. At `-O2` the code is byte-identical to `--cpu power8`
  for both targets (the 117 test programs, text 1118968 and 1111656
  bytes, the 81 of `tests/opt` and the kernel suites): out of order, so
  not scheduled; no constant products (`mulDigits` 0, a pipelined
  multiplier per ALU), no constant division sequence as deep as either
  model's `divd`, and FP add and multiply-add equal in both (the
  contraction's accumulator rule).
- Loop alignment (`CpuModel::loopAlign`, `loopPad`): loop heads start at
  a multiple of `loopAlign` where that takes at most `loopPad` bytes of
  the target's nops (the emitter's generic loop placement, which otherwise
  takes the target's values: AArch64 32 and 28, none on x86). Set only
  where the model's documentation gives it: i686 16 and 7 (the Pentium
  Pro's loop entries at 16 bytes when less than 8 bytes away, Intel
  Architecture Optimization Manual 242816-003, section 3.4.1); Bulldozer
  32 and 31 (AMD's guide 47414 §1.6.4 and §7.1.1: hot loops and branch
  targets at 32 bytes, the fetch window; the FX-6100 experiment below,
  F8); Atom 16 and 15 (a loop takes 2 cycles without a 16-byte boundary
  inside, 3-4 with one: Agner Fog's microarchitecture manual, 14.8);
  i486 16 and 15, its 16-byte fetch line (the Intel486 Programmer's
  Reference Manual, 1992, G.3, recommends 16 only for call targets and 4
  for jump targets: up to 5 clocks for an instruction split across two
  lines when not cached, 2 when cached); both not measured (the i486
  not at hand; i386 pads with one-byte `nop`s); none for the Pentium (`i586`: Agner Fog's
  chapter 4 gives none) and the x86-64 levels (as plain x86-64). The FX-6100 gains up to 45% from 32-byte loop heads where the Zen
  5 loses up to 32% (below), so the default stays unaligned.
  A loop head the code before falls into takes its padding (this one and
  the line rule's, `Emitter::loopLine`) where no instruction runs it, as
  the fetch placement does: at the nearest place before it that nothing
  falls into (after a jump or a return, or before the function), the
  code between moving along, one loop per place; without one it pads
  before its head as before. After the tail duplication had made a
  preheader fall into a loop, x86-64 utf8 ran 5713 more padding `nopw`
  (+1.07% instructions against 915770f); with the padding moved +0.26%,
  CoreMark +0.47% to -0.12%, sha256 -0.50% to -0.73%; i386 (`--cpu`
  none, the line rule) utf8 -0.56% to -0.93%, CoreMark +0.45% to +0.33%.
  Measured on the FX-6100 (`make bench`, `-O2` against `-O2 --cpu
  bulldozer`, rates from user cycles at a nominal 3.3 GHz, one round, as
  Turbo Core moved wall-clock rates by about 15%): scalar UTF-8 latin1
  1.46x, valid ASCII 1.41x, lead 0.93x, LINPACK 100 1.29x, 500 1.35x,
  CoreMark +2%; the AVX builds UTF-8 count 1.10x, Sobel 1.05x, the rest
  within 4% (valid ASCII varies between 10.4k and 14.2k MB/s for the same
  code). Agner Fog's 16 bytes (ch. 21.2)
  loses Adler-32 bytes (0.67x) and gains nothing on latin1. The model's
  constant products lose: scalar image rgba-y 0.55x and planar-y 0.60x,
  `77 * r` and `150 * g` as four signed digits each (`mulDigits` 4 from
  the 64-bit `imul`'s latency 6) where the code's multiplies are the
  32-bit `imul`, latency 4, and the shifts and adds compete for the two
  ALUs; the budget now comes from the 32-bit multiply latency, so
  Bulldozer takes three digits and keeps those two `imul` (not measured
  again).
- Fetch placement (`CpuModel::fetch`, `fetchBlock`): a model whose CPU
  fetches `fetch` bytes per cycle at any alignment, but not across an
  aligned `fetchBlock`, places each innermost loop for the fewest fetch
  cycles per iteration: the bytes fetched run from the back edge's
  destination (past the head's first instruction where a branch likely
  skips it) through the back edge's delay slot, counted per block in
  `fetch`-byte steps; the head takes the fewest nops (before it, often
  unreachable behind a jump) that reach the minimum. Generic for any
  model with a fetch block; set for `r10000`: four instructions per cycle
  "independent of their alignment in the instruction cache, except that
  the processor cannot fetch across a 16-word cache block boundary" (R10000
  Microprocessor User's Manual 1.1, section 1.6, stage 1), so fetch 16,
  fetchBlock 64. Measured on the O2 (R12000, 400 MHz, n64): the
  6-instruction `utf8_ascii` loop and `utf8_valid`'s ASCII loop placed at
  each of the 16 words of a 64-byte block in one binary ran 109 MB/s at
  14 of them (gcc 16.2 -O2 110) and 84 at the two where the body needs a
  third fetch (body at words 11-16 and 15-20); a body across a 16-byte
  group, or across the block in two four-instruction fetches (words
  12-17), runs at full speed: the earlier reading of 16-byte fetch groups
  (139 MB/s at word 0-2 of 16 bytes, 97 at word 3) was this block
  boundary. The default layout had put `utf8_ascii` at word 15. Text
  with `--cpu r10000`: kernels n64 +0.34% (96584 to 96916 bytes), o32
  +0.41%; other targets and models unchanged. MIPS gained `nops()` for
  it (it had none: no MIPS padding before). Kernels with `-O2 --cpu
  r10000`, before and after in one O2 run (gcc 16.2 -O2 from the run
  before): n64 UTF-8 ascii 84 to 112 MB/s (gcc 103), count 99 to 108,
  valid-a 110 to 112, valid-m 37 to 39, Adler-32 bytes 137 to 146,
  CoreMark 1646 to 1675 iter/s (+1.8%), Richards 998.7 to 970.2 ms
  (-2.9%); image, LINPACK, SciMark (composite 135 both) and nn16 within
  the noise (identical code varies by up to 4% within a run); o32 (gcc
  -mabi=32) UTF-8 ascii 78 to 107 (gcc 99), valid-a 98 to 107.
  Set for `power4` and `970` too, fetch and fetchBlock 32: "Fetches are
  aligned on 8-word blocks", eight instructions a cycle (970FX User's
  Manual 1.7, 6.1; IBM SG24-7041 2.3.2). On the G5 at `-O2 --cpu 970`
  (one run each): Richards 204.3 to 177.4 ms, UTF-8 valid-a 607 to 774
  MB/s, SciMark LU 1073 to 1142 and MC 68 to 87 MFLOPS, but FFT 654 to 603
  (the same code 16 bytes further on, its time moved into the short
  bit-reversal loop the model places in one block either way;
  unexplained), others within the noise; kernel text +1.3%.
  The nops were run where code fell into a loop: Dhrystone on `ppc64be`
  had 46, mostly on paths into loops of a few iterations and one in its
  main loop. Fetch placement pads only where no instruction runs them
  (`Emitter::run`): before a block the code before does not fall into
  (it ends in a jump or has no successors); a loop entered by falling
  through takes its padding at the nearest such block before it, or
  before the function (the function's start moves), the code between
  moving along; one loop per place, a loop without one stays where it is.
  Dhrystone 46 to 13 nops, none run. Only `r10000`, `power4` and `970`
  code changes (with `ppc64` and `ppc64be`'s default schedule).
  A loop left without such a place lost its placement: SciMark's Monte
  Carlo loop (4 million iterations a call) shares its place with the
  zeroing loop of `Random R` before it (a remainder loop of at most three
  iterations), which takes it first; the loop head moved to the last word
  of a fetch block and MC fell from 76 to 63 MFLOPS on the G5 with the
  loop's code otherwise the same (the fetch placement had raised it from
  68 to 87 before). The manual asks for branch targets at 8-word
  boundaries where feasible, at least at 4-word ones (970FX User's Manual
  6.2): a loop without a free place pads before its head again, the nops
  run once per entry into the loop. Dhrystone's timed code runs none (19
  in its output code), the kernels 21 (CoreMark 12, 11 of them on the
  paths into `calc_func`'s loops, SciMark 7, LINPACK 2).
- Constant products (`CpuModel::mulDigits`): d signed digits take d
  shifts and d - 1 adds, a chain d deep; a model takes the most digits (up
  to four) whose depth d stays below its 32-bit multiply latency (64-bit
  targets multiply 32-bit values with it too) and whose 2d - 1 ALU
  operations take fewer cycles on the ALUs than the multiply occupies
  its units: independent products (the three of `rgb_ycbcr`) overlap,
  so throughput decides. i486, i586, 7400, POWER6, Cell, R4000 and
  R10000 four, Atom, Bulldozer, the x86-64 levels, 603, POWER4 and 970
  two, i686, e5500 and e6500 one, POWER8 none (pipelined multipliers). One digit is one instruction,
  fewer than the two a model with none (or no model) takes, so the budget
  is at least two instructions: `i686`, `e5500`, `e6500`, `armv7`,
  `niagara4` and RISC-V's `generic` and `rva23` grew 0.2-0.7% in text
  (`x * 10` as `sh2add` and `slli`, not `li` and `mul`), the `armv7` and
  `generic` estimates fell 0.7% and 0.3%; the other models and targets
  byte-identical. On the Atom `rgb_ycbcr`
  multiplies with `imul` again (7 per pixel, gcc 6) instead of about five
  `lea`, `shl` and `add` per product (ycbcr had dropped from 23 to 15
  Mpixel/s, gcc 28); IA-64 (no model) keeps its `shladd` chains. MIPS without `--cpu` takes four, what both MIPS models give.
  The image kernels' estimates (blur, Sobel): i486 960 to 561 cycles, R4000
  288 to 207, 603 204 to 161, 7400 154 to 122, Atom 1053 to 989; their
  instructions without `--cpu`: MIPS 287 to 263, RISC-V 275 to 260,
  PowerPC 64 252 to 239.
  The steps cost the class of the target's add with a shifted operand
  (`Target::shAddCls`): on ARM that is the shifted ALU operation (2
  cycles on the Cortex-A9, not 1), so `armv7` takes two digits, not four,
  and multiplies `77 * r`, `150 * g` and `29 * b` with `mul` and `mla`
  (scalar planar-y 97 to 121 Mpixel/s; first fit before the model 107).
- Division by constants on targets that divide: the shift or multiply-high
  sequence replaces the divide unless the model's latencies along the
  sequence (ALU, shift, multiply) reach its divide latency; without
  `--cpu` always, as GCC and LLVM do on current cores. A remainder weighs
  its quotient's sequence alone where the divide's remainder takes the
  same product and difference (AArch64, ARM, PowerPC, SPARC); where the
  divide gives it (`FT_REM`: x86, MIPS, RISC-V, m68k) the whole sequence
  is weighed. The i486 keeps
  `div` and `idiv` for divisors that are not powers of two (`mul` 42
  against `div` 43); every other model takes the sequence.
- Backends classify their machine ops (`Target::schedInfo`: class, memory
  access, address operands, implicit resources); x86, PowerPC, MIPS, SPARC,
  32-bit ARM, Alpha, RISC-V and AArch64 have it. Implicit resources beyond `operands()`: x86 EFLAGS (also
  i386's `movzx`/`movsx` of a register without a byte form, which encode
  as `and` or shifts), PowerPC CR0 (compares, `andi.`, `setcr`, `isel`,
  `bc`), MIPS FCC0 (`c.cond`, `movt`, `bc1t`/`bc1f`), ARM's flags
  (compares, `vcmp` with its `vmrs`; conditional moves, `setcc` and
  branches read them) and `umull`'s scratch low word (`r12`, or `lr`),
  SPARC's icc/xcc/fcc0 (`cmp`, `fcmp`; `movcc`, `fmovcc`, V8 `setcc`),
  GSR (`alignaddr`, `bmask`; `faligndata`, `bshuffle`) and `%y`
  (`umul`/`smul`; V7 `wr %y`, `mulscc`, also on icc, and `rd %y`). SPARC instructions that read or write `%pc` or `%y`
  issue alone in their group and are barriers: pic addresses (V9 by `rd
  %pc`, V8 by `call .+8`), `mulhu` (`rd %y`), V8 `udiv`/`sdiv`
  (`wr %y`), as are `save`/`restore`, `flushw` and `ta`.
  AArch64: NZCV (compares, `tst`, `fcmp`, `whilelo` and the SVE lane
  compares into p1; `b.cond`, `csel` and its forms, `fcsel` read it), the
  governing predicate p0 (`whilelo`, `ptrue`, `rdffr`; predicated SVE
  operations read it), the scratch predicate p1 and the first-fault
  register (`setffr`, `ldff1`; `rdffr` reads it); `add` with an `lsl` of
  up to 4 is an ALU operation, larger shifts and `bfi`/`bfxil` the shift
  class (1 and 2 cycles on the Cortex-A76 and Neoverse N2).
  VFP moves, negations and conversions are FP adds, between the register
  files too (the TRM: 1-4 cycles). Anything a backend
  does not classify, calls, transfers, system calls, AVX-512 mask
  operations, `vzeroupper`, `emms`, the x87 control word are barriers.
  MIPS HI and LO are register operands (`mult` and `div` write both,
  `mfhi`/`mflo` read one), so the multiplier's latency is open to
  independent work.
- The scheduler (Gibbons and Muchnick 1986; Muchnick ch. 17) works on each
  block's regions between barriers after register allocation, before the
  frame is laid out (the x87 stackifier, MIPS hazard nops and delay slot
  filling run on its order): a dependence DAG over registers and the
  implicit resources from a global liveness, true, anti and output
  dependences, where a dead definition (x86 flags) is only kept out of the
  live ranges around it instead of being chained to every other flags
  writer; memory ordered unless the addresses provably differ (distinct
  frame slots whose address is never a value, distinct globals, disjoint
  bytes off the same base and index register versions). Priority by the
  critical path of the model's latencies, then the number of successors,
  then the original order; cycle by cycle issue within the width and the
  units. A region whose new order the model estimates slower keeps its
  order. Debug markers stay after the instruction they followed (`-g`
  changes no code, tested in the cpu mode); line rows follow their
  instructions. Hazards the hardware does not interlock (`Target::hazard`,
  MIPS: `mfhi`/`mflo` then `mult`/`div`, MIPS II `mfc1`/`mtc1`) are
  minimum distances on the dependence edges (Hennessy and Gross,
  "Postpass Code Optimization of Pipeline Constraints", ACM TOPLAS 1983),
  so the estimate counts the `nop`s the hazard pass adds and independent
  work takes their place. It runs from `-O1`.
- Dependence breaking: an
  access whose base comes from an in-place add of a constant
  (`Target::addImm`: PowerPC `addi r,r,k`, x86 `lea`/`add`/`sub`) may go
  before the add with the constant in its displacement, where the target
  encodes it (`Target::dispFits`: PowerPC D forms, DS forms at multiples
  of 4, not update or indexed forms). The edge is conditional: the access
  waits for the add's latency and address penalty only where it stays
  after it. SciMark's sparse loop on the Cell becomes gcc's order (`lwz
  r,4(p)` before `addi p,p,4`): 214 to 239 MFLOPS, CoreMark 2890 to 2921;
  with the microcoded `lwa` still in place it did not pay (117 to 112).
  The Atom within noise.
- The Cell PPE (`--cpu cell`): sign-extending loads (`lwa`, `lha`, their
  indexed forms) are microcoded (Cell BE Programming Handbook table A-4), measured
  in a dependent chain 8.3 ns against 1.5 ns for `lwz` and `extsw` (`lha`
  7.3 ns; variable shifts `sld` 5.8 ns against `sldi` 1.3 ns), so the
  model (`CpuModel::slowSextLoad`) selects the zero-extending load and an
  extension; loop heads align to 8 bytes, where the PPE dispatches its
  pairs (Handbook A.6.1). Against the
  previous Cell code: sparse 117 to 214 MFLOPS (gcc `-O2 -mcpu=cell`
  150), Monte Carlo 31 to 40 (gcc 36), LU 240 to 266, SciMark composite
  183 to 209, CoreMark 2475 to 2890 (gcc 2704), Dhrystone +18%; SHA-256
  45.4 to 44.7 MB/s (the alignment padding).
  Record forms are slow on the PPE as well (`CpuModel::slowRecord`):
  `andi.` measured about 13 cycles and not pipelined (two independent
  ones 8.89 ns per iteration against 1.26 ns for two `rlwinm`), `andi.`
  and `cmpdi` 4.8 ns against `rlwinm`, `cmpwi`, `beq` 2.42 ns. The model
  selects masks of contiguous ones as rotates (`rlwinm`, `rldicl`,
  `rldicr`; GCC's `and<mode>3` takes the mask form first on every CPU),
  other 16-bit ones as `li` and `and`, the shift count masks as
  `rldicl`, and compares apart; no `andi.` is left in the Cell objects
  (UTF-8 15, CoreMark 124, SciMark 136 before). UTF-8 ascii 130 to 223
  MB/s, count 126 to 184 (gcc 195), lead 55 to 69 (gcc 68), valid ASCII
  130 to 223, valid mixed 57 to 86 (gcc 75), CoreMark 2916 to 3722
  (gcc 2725); SciMark unchanged (scalar builds against gcc 16.2 `-O2`,
  whose default is `-mcpu=power4 -mtune=cell` without AltiVec).
  Products by 16-bit constants are `mulli` (6 cycles, unpipelined, against
  `mullw`'s 9, Handbook table A-1):
  the model's `OC_MULI` class gives
  `IRModule::mulImmDigits` 2 against `mulDigits` 4, so constants of three
  and more signed digits stay `mulli` where they fit (`Target::mulImm`).
  Image planar-y 56 to 68 Mpixel/s (gcc 67), rgba-y 56 to 60, ycbcr 31 to
  33; CoreMark, LINPACK and SciMark unchanged. The threshold's sign mask
  above: thresh 183 to 221 (gcc 221). Variable shifts (`sld`, `slw`,
  `sraw`, `rlwnm`, `rldcl`) measured about 14.6 cycles each, unpipelined
  (four independent ones in a `bdnz` loop 20.8 ns per iteration, the
  empty loop 2.5 ns, four dependent `sldi` 3.8 ns; microcoded, Handbook
  table A-3); in the benchmark kernels they occur only in
  `fmod`, `remquo`, `pow` and the random generator's seeding, none in a
  hot loop, so they stay. A taken `bdnz` loop measured 8 cycles per
  iteration (one or two `addi` free, four 10 cycles).
  The PPE fetches 16-byte blocks: `lbzu`, `sthu`, `bdnz` measured 8
  cycles per iteration at offsets 0 and 4 of a block, 10 at 8 and 12
  (across one). Unchanged latin1 code at `--unroll 0` thereby went from
  271 to 232 MB/s when code before it shrank (its loop at 8 mod 16).
  Loop heads aligned to 16 (12 bytes of padding at most) gave nothing at
  the default unrolling (latin1 unrolled 326 either way, sparse 222 to
  213), so the model keeps 8. The emitter's line rule
  (`Emitter::loopLine`) tests the crossing before a loop head's
  `loopAlign` padding, so that padding can move a small loop across a
  line (x86-64 `--cpu bulldozer` and `atom` objects change when it tests
  after it; not measured).
  Runtime unrolling loses on the Cell where inner loops are short:
  CoreMark (matrices of a few elements per row) 3728 to 3556, SciMark
  sparse (a few nonzeros per row) 239 to 222; no static criterion
  separates them soundly from long ones (their bounds are parameters or
  loaded), so they stay unrolled.
- Measured: pre-pass scheduling (before register allocation, without
  register pressure) as well gave 0.8% fewer estimated cycles on x86-64
  `atom` but 3-10% more code from spills, made image fail to compile (a
  vector register spill) and i486 code slower by the estimate (41740 vs
  41286 cycles): only the post-pass runs. Out-of-order models are not
  scheduled (but those dispatching groups, below), only their extensions apply: i386 code scheduled for `i686`
  ran on the out-of-order host (Zen 5) within 1% of the unscheduled code,
  but 6% slower in one UTF-8 kernel; their tables are kept for later use.
  The x86-64 `atom` schedule on the host: with `cmp` moved away from its
  `jcc` (breaking macro-fusion) adler32 lost 13-16%; keeping the
  condition code writer before the branch (`fuse`, as Atom pairs them,
  Agner Fog's §14.4; POWER8 issues a branch two cycles after a `cmp` of
  its dispatch group) recovered the byte loop; the sums loop (same
  instructions, 6% more cycles by `perf`) and CoreMark stay about 9%
  slower on Zen 5, which is out-of-order: the schedule is Atom's.
- The psABI levels on the host (Ryzen 9 9950X3D, Zen 5, which has all
  three; `make bench`'s suites with gcc 16.1 at `-march=x86-64-vN` for
  every C row, `-O3` at the same level; one run pinned to one core): each
  model against the same extensions without a model (`--cpu +sse4.1`,
  `+avx2+f16c+bmi+bmi2+lzcnt`, `+avx512+bmi+bmi2+lzcnt`). With the former
  per-level tables (Nehalem, Haswell, Skylake-X) `x86-64-v2` compiled
  byte-identical to `+sse4.1`; v3 and v4 differed in constant products
  (two digits: `77 * r` as three `lea`) and v3 in scalar accumulators
  left unfused (FMA 5 against add 3), all within the run's noise (up to
  5% on identical code: UTF-8, Adler-32, CoreMark, Richards). So the
  levels share one generic table (the owner's decision): all three take
  two digits and leave scalar accumulators unfused (FMA 5 against add 4);
  not measured again. Against baseline x86-64 (SSE2) and gcc `-O3` at the
  level (with the former tables):
  v2 Adler-32 sums 6204 → 9544 MB/s (gcc 8597), rgba-y 1893 → 3099
  Mpixel/s (gcc 5869), planar-y 7600 (gcc 11220), blend 2221 → 4665
  (gcc 4703), LINPACK 100 14509 MFLOPS (gcc 13929), SciMark 6552 (gcc
  6639), CoreMark 53523 iter/s (gcc 56881), SHA-256 452 → 458 MB/s (gcc
  `-O2` 437); v3 UTF-8 ascii 71252 → 130744 MB/s (gcc 82147), sums 5884
  → 17730 (gcc 11005), rgba-y 1799 → 6117 (gcc 8466), planar-y 6971 →
  14099 (gcc 19555), sobel 687 (gcc 8555), LINPACK 100 13983 → 18288
  (gcc 17683), SciMark 6406 → 7969 (gcc 7694), nn16 matvec 908 → 3308
  (gcc 4682), SHA-256 452 → 489 (gcc `-O2` 443); v4 ascii 167778 (gcc
  171434), sums 52010 (gcc 31347), rgba-y 21823 (gcc 15693), planar-y
  31039 (gcc 25110), ycbcr 852 (gcc 6024), sobel 12201 (gcc 13558),
  LINPACK 500-u 24799 (gcc 25638), SciMark 8141 (gcc 7902), CoreMark
  52974 (gcc 56401), SHA-256 492 (gcc `-O2` 446).
- The models' own estimates (`--sched-stats`: each function's blocks
  summed, once each, before and after) of the test programs at `-O2`:

  | model | sha256 | coremark | linpack | scimark | image | richards |
  |-------|--------|----------|---------|---------|-------|----------|
  | x86-64 `atom` | 984 → 932 | 2329 → 2225 | 3416 → 3304 | 15663 → 15426 | 3298 → 3093 | 345 → 325 |
  | i386 `i486` | 1023 → 980 | 3370 → 3274 | 5723 → 5495 | 16687 → 15774 | 9074 → 8948 | 561 → 550 |
  | i386 `atom` | 1076 → 984 | 2494 → 2284 | 3437 → 3138 | 8372 → 7878 | 3752 → 3363 | 482 → 455 |
  | ppc `603` | 613 → 593 | 1940 → 1902 | 1795 → 1716 | 4811 → 4612 | 2025 → 1998 | 632 → 606 |
  | ppc `7400` | 547 → 501 | 1614 → 1519 | 1518 → 1413 | 4237 → 4020 | 1617 → 1534 | 602 → 575 |
  | mips `r4000` | 1055 → 983 | 2165 → 2079 | 2609 → 2428 | 9234 → 8923 | 3589 → 3303 | 705 → 672 |

  SHA-256's block function alone: atom 196 → 178, i486 406 → 374, 603
  178 → 164, 7400 148 → 137, R4000 462 → 405 cycles. No i486, 603, 7400
  or R4000 is at hand to time them. The R4000 row is with `mult` and
  `mflo` as two ops and the hazards on the edges, which count the
  `mflo`'s own cycle and the hazard `nop`s the one-op model left out
  (before: 1051 → 989, 2149 → 2084, 2553 → 2430, 8993 → 8786, 3382 →
  3311); in the same model with the issue held for the whole `mult`, as
  the single op did, the schedules reach 993, 2096, 2486, 8998 and 3484:
  the overlap saves 1.0%, 0.8%, 2.3%, 0.8% and 5.2% (image's `blur3x3`
  169 → 147, `sobel` 177 → 141 cycles). With the hazard edges scimark
  has 159 `nop`s instead of 233 (152 with the one op).
  The Pentium (`i586`) against the i486 in one build (later than the
  table): sha256 1022 → 912 (i486 1467 → 1405), coremark 3752 → 3216
  (6526 → 6240), linpack 3224 → 2916 (8296 → 7940), scimark 6068 → 5311
  (14929 → 13941), image 3822 → 3422 (8769 → 8530), richards 350 → 325
  (467 → 454); SHA-256's block function 218 → 171 (305 → 267) cycles.
  The `i686` and `k6` are out-of-order and not scheduled. No Pentium is at hand:
  the programs run under qemu's `pentium` in the cpu mode.
- Register choice for in-order models (`Target::spreadRegs`, set by a
  scheduled in-order `--cpu` model): the post-pass scheduler cannot move a
  definition above earlier readers of its register, and the allocator's
  first fit hands the register just freed to the next value (an unrolled
  loop's copies all in `d1` and `d2` on ARM). Of the registers free for
  the whole interval and costing no save (caller saved ones, callee saved
  and scratch registers already in use), the allocator takes the least
  recently used one, a round robin over the free registers ordered by
  their last use before the interval; a register last read
  by the defining instruction itself has no anti dependence and is taken
  first (x86 then keeps `add` instead of `lea`). Copy related
  vregs keep the first fit, which their partners tend to share (spreading
  them added copies: ppc 603 SciMark 84 to 126 `fmr`, 97 to 137 `mr`),
  except a float or vector vreg whose partners are all in its block and
  not allocated yet (two-address forms: ARM's `vmla` accumulator copied
  from the loaded value, x86 SSE operations): first fit put every
  unrolled copy of LINPACK's `y[i] += a * x[i]` into `d1` on ARM, and the
  partner takes the spread register through its hint. Integer vregs keep
  the first fit there: on i386 the spread copies cost moves (SHA-256 16
  more `movl`, 5% larger). On the Atom (i386 `--cpu atom`) the SSE code
  gains: UTF-8 count 2228 → 2542 MB/s, lead 513 → 691, latin1 383 → 413,
  image rgba-y 104 → 116 and planar-y 276 → 294 Mpixel/s (adds 749 →
  730); SHA-256, CoreMark and the scalar kernels unchanged.
  The x87 registers keep the first fit: the stackifier turns them into
  stack positions, and spread ones cost `fxch` and 80-bit spills (i386
  `--cpu i486` LINPACK's `fxch`, `fldt` and `fstpt` 171 → 258, executed
  instructions under qemu 21.3 → 23.9 million; kept: 172 and 21.9).
  The copy hints now accept a partner's register by the class's
  allocation order, not the register's own class: x86 vector vregs
  (`RC_VEC` in the `RC_FP` registers) never took their partner's `xmm`,
  which first fit hid (with the spreading, i386 `--cpu atom` image had 404
  `movdqa` instead of 104; without `--cpu` x86-64 image is 64 bytes smaller).
  The models' estimates (`--sched-stats` after scheduling, blocks summed)
  of sha256, coremark, linpack, scimark, image and richards, first fit
  → least recently used: x86-64 `atom` 487 → 456, 2151 → 2081, 3623 →
  3607, 12664 → 12341, 1787 → 1501, 291 → 287; i386 `i486` 676 → 633,
  5613 → 5578, 10103 → 9954, 49670 → 50277, 962 → 943, 418; i386 `atom`
  643 → 530, 2855 → 2732, 5042 → 4784, 17667 → 17304, 1964 → 1660, 375
  → 372; ppc `603` 513, 2958 → 2928, 2290 → 2188, 12145 → 11771, 447 →
  446, 497 → 490; ppc `7400` 620 → 601, 2235 → 2160, 1903 → 1803, 10073
  → 9590, 1080 → 1007, 500 → 495; mips `r4000` 765 → 680, 3162 → 3091,
  3450 → 3120, 15104 → 14176, 551 → 544, 554 → 550; ppc64be `cell` 1178 →
  989, 4143 → 3905, 4131 → 3875, 20097 → 19167, 2540 → 2155, 589 → 529;
  `power6` 650 → 583, 2475 → 2306, 2246 → 2111, 10306 → 9886, 1593 →
  1365, 333 → 306; arm `armv7` 645 → 552, 2641 → 2472, 3077 → 2720,
  12736 → 11937, 451 → 437, 553 → 543. The code sizes stay within 3%.
  On the Cortex-A9 (one core pinned, `-O2` against `-O2 --cpu armv7`,
  the scalar builds): SHA-256 37.0 → 40.2 MB/s (gcc 43.9), Dhrystone
  10931 → 11175 DMIPS, CoreMark 4835 → 5072, LINPACK 100-u 183 → 265
  and 500-u 102 → 121 MFLOPS, SciMark composite 178 → 205 (FFT 156 →
  235), Richards 254.4 → 249.7 ms, image planar-y 107 → 121 and ycbcr
  43 → 47 Mpixel/s, Adler-32 256 → 293 MB/s (the first kernel 415 →
  404), with NEON UTF-8 valid-m 83 → 98 MB/s (`vecXfer` 11).
- Tests: `make test` runs the programs once more for one mainstream model
  per instruction set (i386 `i686`, ppc `7400`, ppc64be `970`, arm64 `armv8.2`
  under qemu's `cortex-a76`, arm `armv7` under qemu's `cortex-a9`, sparc `ultrasparc3` (V8+) under `qemu-sparc32plus`'s `Sun-UltraSparc-IIIi`, sparc64 `ultrasparc3`
  under qemu's `Sun-UltraSparc-IIIi`), `make
  test-all` once per model of each target (`cpu MODEL` lines, under the qemu CPU with the implied extensions:
  `pentium` for i586, `pentium2` for i686, `n270` for i386 atom, `Opteron_G4` for i386
  bulldozer, `603`, `7400`, `power5+` for ppc64be power4, `970`, `power7` for ppc64be power6 (qemu has no POWER6), `e5500`, `e6500`, `970` for ppc64be cell, `power8`, `power10`, `cortex-a76` and `neoverse-n2` for
  arm64 armv8.2 and armv9, `ev6` for alpha ev6;
  x86-64 atom, bulldozer, x86-64-v2, v3 and v4 natively), and
  `tests/sched/*.rv` check the order of a block and the model's estimate
  (a load's delay filled on the R4000, a multiplication started first on
  the 603 and Atom, independent work between the R4000's `mult` and
  `mflo` and in a hazard's place, a multiply between the Cortex-A9's load
  and its use in a register the multiply does not write, a shift between
  the UltraSPARC III's sign-extending load and its use, in a leaf
  function's registers, a load and a multiply issued together on RISC-V's
  `generic`, two sums paired in the Pentium's U and V pipes).
- The default schedule of `sparc` and `sparc64` (the owner's decision):
  without `--cpu` they take the `ultrasparc3` model's costs, its in-order
  issue and register choice, but not the extensions it implies (sparc64
  stays V9 with VIS 1, `sparc` V7), until UltraSPARC I and/or II are
  measured to differ; `--cpu generic` gives the unscheduled code. `alpha`
  takes the `ev5` model the same way (the owner's decision): its baseline
  EV56 is the 21164A, and unscheduled code left the in-order 21164's two
  integer and two FP pipes mostly unpaired (SHA-256 0.88x of gcc with
  fewer instructions per round, 45 against 54).
  Measured on the UltraSPARC IIIi (1 core, `make bench` remote, `-O2`
  unscheduled against scheduled, rivr at fd61256; gcc 15.2 `-O2`, whose
  default is `-mcpu=v9` without VIS and `-mtune=niagara4`, rivr's
  baseline V9 with VIS 1, the `vis2` rows `--cpu +vis2`): SHA-256 2364 to
  1683 ns/block (gcc 1818), Dhrystone 5642 to 5517 ms,
  CoreMark 4254 to 4667 iter/s (gcc 4525), LINPACK 100 304 to 341,
  100-u 287 to 340, 500 131 to 144, 500-u 130 to 157 MFLOPS (gcc 343,
  346, 138, 156), SciMark composite 229 to 256 (FFT 185 to 198, SOR 403
  to 396, MC 78 to 95, sparse 187 to 264, LU 292 to 325; gcc 250), image
  rgba-y 44 to 49, planar-y 42 to 53, ycbcr 23 to 27, blend 47 to 53,
  adds 104 to 102, thresh 140 to 143, blur 41 to 79, Sobel 40 to 66
  Mpixel/s (gcc 57, 64, 28, 54, 100, 118, 84, 66), Adler-32 bytes 304
  to 443 and sums 143 to 186 MB/s (gcc 307, 156), UTF-8 ascii 226 to
  218, count 197 to 226, lead 164 to 172, latin1 154, valid-a 226 to
  218, valid-m 103 to 101 MB/s (the `vis2` count 273 to 511), Richards
  346 ms both, nn16 within 2 per kernel. The `vis2` SciMark sparse row
  fell 187 to 155 with the same code for its loop as the vec row's 264
  (single runs: layout or noise).
- The default schedule of `rv64` (the owner's decision): without `--cpu`
  it takes the `generic` model's costs (an in-order dual-issue core), its
  in-order issue and register choice, no extensions (`--cpu rva23` keeps
  its own row). No in-order dual-issue RISC-V board is at hand, so the
  model is checked by its estimates and qemu: over the test programs and
  `lib` suites the scheduler's estimate falls 14.5% at `-O2` (15.7% at
  `-O3`; SHA-256 29%, CoreMark 17%, LINPACK 13%), the code size stays
  (-0.05%). With `--cpu +c` the least recently used choice takes x8-x15
  first (`RegInfo::spread`: most 16-bit forms reach only those): the text
  2.7% below spreading over all registers (0.7% above the unscheduled
  code of baf9b72), the estimate 1.3% above it.
  Measured on the out-of-order SpacemiT K3 (X100 core, CPU 5, `make bench`
  remote, `-O2`, rivr at 830c70e unscheduled against scheduled; T2's
  gcc 16.1 `-O2` defaults to RV64GV with Zba, Zbb, Zbs (`--with-arch`,
  no C), rivr's matching level `--cpu +zba+zbb+zbs+v`, the `v` rows
  `--cpu +v`): the scalar code within a few percent (Dhrystone 1931 to
  1827 ms, LINPACK 100 1528 to 1593 and 500 1735 to 1842 MFLOPS, nn16
  matvec 212 to 229, CoreMark 11654 to 11546 iter/s, image blur 268 to
  245 and rgba-y 494 to 474 Mpixel/s, nn16 matmul 221 to 206, UTF-8 count
  1334 to 1286 MB/s, SHA-256 610 to 612 ns/block); the vector code gains
  where its unit waits on in-order results (`v` rows: image planar-y 835
  to 1378, thresh 6697 to 10033, blur 387 to 690, Sobel 301 to 492,
  adds 2006 to 2340, blend 650 to 746 Mpixel/s, UTF-8 count 3668 to 5331
  MB/s, Adler-32 sums 1036 to 1445 MB/s; UTF-8 ascii and valid-a 3516 to
  3271, LINPACK 500-u 2618 to 2495). At gcc's level (gcc `-O2`
  vectorizes too): UTF-8 3271, 5331, 16037, 8932, 3271, 207 MB/s (gcc
  733, 733, 733, 1099, 1099, 256), Adler-32 1715 and 1446 (gcc 1097,
  732), image 950, 1375, 217, 746, 2339, 10027, 690, 492 (gcc 438, 319,
  181, 393, 548, 1099, 275, 220), LINPACK 1465, 1984, 1651, 2496 (gcc
  1263, 1558, 1345, 1852), SciMark composite 1106 (gcc 920), CoreMark
  11732 (gcc 14593), Richards 116.0 ms (g++ 97.0), nn16 176, 185, 104,
  22, 17 (gcc 64, 62, 47, 11, 8); SHA-256 1.28x and Dhrystone 2.55x of
  gcc at rivr's baseline.
  `--cpu rva23` leaves the scalar code unscheduled (out of order); its
  costs change it through the optimizer only: loop-carried FP sums stay
  `fmul` and `fadd` (`fmadd` slower than `fadd`). The same code
  scheduled as `generic` (`--cpu generic+` the RVA23 extensions, at
  830c70e) ran the vector loops up to 1.8x faster (image planar-y 835 to
  1378, thresh 6697 to 10040, blur 387 to 690, Sobel 301 to 492; UTF-8
  count 3668 to 5331, Adler-32 sums 1036 to 1446), Dhrystone 7%,
  Adler-32 bytes 11%, UTF-8 ascii and valid-a 7% slower.
- The default schedule of `ppc64` and `ppc64be` (the owner's decision):
  without `--cpu` they take the `970` model's costs, its scheduling,
  register choice and fetch placement, but not its extensions (the
  baseline stays the POWER4 level without AltiVec); `--cpu generic` gives
  the unscheduled code. Only these two targets' code changes (listings of
  all test programs of all targets at `-O2`). On the G5 (`make bench`
  remote, `PIN=1`, one run; gcc 16.1 `-O2`, whose default is
  `-mcpu=power4 -mtune=cell` without AltiVec, rivr's baseline), rivr `-O2`
  from the unscheduled code at the start of this work (which also lacks
  the `mfocrf`, phi numbering and update form steps of the commits before)
  to the default schedule, gcc in parentheses: SHA-256 83.7 to 87.8 MB/s
  (81.9), Dhrystone 28.5 to 27.0 M/s (20.0), UTF-8 count 596 to 632 and
  valid-a 611 to 772 MB/s (481, 937), Adler-32 bytes 1057 to 1165, sums
  537 to 488 (935, 334), image planar-y 168 to 239, blend 179 to 207,
  rgba-y 233 to 220 Mpixel/s (215, 227, 208), LINPACK 100-u 1157 to 1482
  and 500-u 621 to 635 MFLOPS (1553, 651), SciMark FFT 593 to 577, MC 61
  to 76, sparse 527 to 621, composite 638 to 651 (623), CoreMark 7164 to
  7326 (8088), Richards 204.4 to 173.4 ms (178.2).
- An in-order vector unit beside an out-of-order core (`vecInOrder`, the
  X100's; the owner's request to make `--cpu rva23` fast on the K3):
  measured on the K3 (CPU 5, one run each, `perf stat` cycles), the
  X100's vector unit issues in order and does not rename vector
  registers (`tests/bench/rvlat.cc`: two dependent adds and four
  independent ones take 8 cycles, out of order would be 6; a load and
  its use 2 cycles a pair in distinct registers, 4 reusing them). So the
  register choice decides: the least recently used vector register
  alone (no scheduling) took image planar-y 835 to 1252, thresh 6675 to
  8783, blur 387 to 526, UTF-8 count 3668 to 4956; list scheduling the
  regions with vector operations on top 1402, 10037, 618 and 5333, with
  the same instructions in 26% fewer cycles (image 7.31 to 5.43 G cycles,
  4.50 G instructions both). Scheduling those regions with the registers
  as they were (an earlier attempt) changed nothing (835, 6696, 387,
  3668): the reused registers left no other order. Spreading the
  integer registers too cost Dhrystone 3% and CoreMark 2% (the scalar
  core renames): `Target::spreadRegs` takes register classes, the vector
  class alone for `vecInOrder`. In these regions the next pass of a loop
  waits on the values it carries, not on its predicted branch: for
  out-of-order models a live-out def of a register the region reads
  before defining it weighs its latency plus that read's path one pass
  ahead (`Sched::recurrences`), so `csrr vl` after a fault-only-first
  load stays ahead of the mask test (UTF-8 ascii and valid-a 3271 to
  3509, unscheduled 3516). Against master (one run each, D2 and the
  rvooo costs of then): UTF-8 count 5333, Adler-32 sums 1426, image
  rgba-y 892 to 976, planar-y 835 to 1402, ycbcr 181 to 225, blend 649 to
  731, adds 2004 to 2336, thresh 6696 to 10040, blur 387 to 618, Sobel 301
  to 476; the scalar rows, Dhrystone 1915, CoreMark 12573 and Richards
  within noise; other targets byte-identical.
- Dispatch groups (`CpuModel::group`, `groupSide`, `lhsDist`, `lhsCost`;
  the owner's decision: the 970 scheduled as the out-of-order core it is).
  POWER4 and the 970 issue out of order from groups of up to five
  instructions formed in program order, one group a cycle: four
  non-branch slots and a branch in the last; both instructions of a
  cracked one (update forms, X-form integer stores, `lha`/`lwa`, `andi.`,
  divides, `addc`/`subfc`) in one group; divides, `addc`/`subfc`,
  `mtspr`/`mfspr` (`mtctr`, `mtlr`, `mflr`) and CR logicals (`setcr`'s
  `cror`) first in a group; microcoded ones (`mfcr`) a group of their
  own; slots 0 and 3 feed the first, 1 and 2 the second FX, LS and FP
  queue and unit; a load that may read an older store's bytes in the
  store's group, or that executes before the store's address is known,
  flushes and refetches (about 20 cycles; the manual's rule: four
  instructions or more after the store) (970FX User's Manual 1.7,
  2.2.7.3, 6.1, 6.2; Tendler et al. 2002). The backend gives each
  instruction's slots and `GroupFlag`s (`SchedInfo::slots`, `group`;
  `addis` of TOC-relative accesses and `lis`/`ori` of large displacements
  count as slots). The scheduler simulates that machine (`Sched::dispatch`:
  group formation, slot-bound units, issue when operands and unit are
  ready, the flush for a load that may read a store in its group or fewer
  than `lhsDist` instructions after it, by the same alias test as the
  dependences), and fills each slot by the earliest start, ties by the
  critical path, then by the original order: ETF (Hwang, Chow, Anger and
  Lee, "Scheduling Precedence Graphs in Systems with Interprocessor
  Communication Times", SIAM J. Comput. 18(2), 1989) with the group's
  slots as the processors; the original order stays where the model
  estimates no gain. Latency is no objective of its own (the core issues
  out of order): what changes the estimate is fewer groups, units in
  balance through the slots and no flushes. Registers spread as for the
  in-order models: the hardware renames, but the scheduler runs after
  allocation, and a register reused at once forbids the reorderings
  (image `planar_gray`'s three `mulli` on both multipliers instead of one
  needs the loaded bytes in three registers). Other models and targets
  are byte-identical (all test programs and kernels at `-O2`, every
  target and model).
  A result has its own latency (`SchedInfo::defCls`: by def of
  `operands()`, the class whose latency it has): an update form's new
  base is its add's (the 970 cracks it into the access and an add, 970FX
  User's Manual 6.1), PowerPC's update forms and 32-bit ARM's written back
  bases; before, the base had the load's latency (4 instead of 2 on the
  970). Code changes for `ppc64`/`ppc64be` (default, `power4`, `970`,
  `power6`, `cell`), `ppc` (`603`, `7400`) and `arm` (`armv7`), the other
  targets and models are byte-identical. Adler-32's byte loop stays as it
  was: the order the in-order schedule had (the third `lbz` in slot 0 of
  the second group instead of slot 2) gains nothing in the model (23
  cycles either way), so the loss to 1050 MB/s is not explained by the
  base's latency.
  Conversions between integers and floats go through memory on the
  PowerPC CPUs without direct moves (all before POWER8's `mtvsrd` and
  `mfvsrd`): `std` and `lfd`, `stfd` and `ld`, a flush where the load
  follows too close. The scheduler saw them as a store and a dependent
  load, but SciMark MC's two conversions a sample were each alone in a
  side block of `random_next`'s `haveRange` branch, five and eight
  instructions without independent work: the load in its store's group.
  Code hoisting (`-O1` above) moves the conversion both sides make into
  the block computing `k`, where the index updates go between `std` and
  `lfd`; and each conversion of a block has a stack slot of its own (one
  slot of the function before: a second conversion's store waited for
  the first's load), so a block's stores go ahead of its loads
  (`tests/sched/cvt970.rv`, `cvt2970.rv`). The model's estimate of MC's
  blocks fell from 374 to 244 cycles; to be measured on the G5. Where a
  region has no independent work the flush stays (as where a
  conversion's result feeds the next one: `exp`'s `fctidz`, `stfd`, `ld`
  then `std`, `lfd`): work from other iterations (unrolling, software
  pipelining) is the next step. Unscheduled code (`ppc` without `--cpu`)
  keeps the store and the load in its selection order, back to back.
- RISC-V costs from primary sources instead of GCC's machine
  descriptions: `generic` from the U74 Core Complex Manual, `rva23` from
  the X100 measured by `tests/bench/rvlat.cc` (K3, CPU 5; above). With
  `rva23` the scalar code changes through the optimizer only: a division
  or remainder by a constant stays `div` or `rem` where its product took
  longer (LINPACK's `n % 5` and `n % 4`, Adler-32's `% 65521` per block).
  On the K3 (one run each, `--cpu rva23`) the geometric mean over the
  kernel rows rose 0.44% (image blur 618 to 677, Sobel 476 to 503 Mpixel/s,
  LINPACK 500-u vec 2490 to 2614 MFLOPS; Adler-32 bytes 1915 to 1897
  MB/s, its loop now over one more 16-byte fetch block). `generic` is
  rv64's default schedule (112 of 127 test programs and suites change):
  at gcc's level on the out-of-order K3 the mean rose 0.31% (SciMark MC
  286 to 314, LINPACK 500-u 2560-2581 to 2676-2709; image ycbcr scalar 189
  to 178 by five instructions of its loop reordered, blur 690 to 664);
  no U74 is at hand. Dhrystone on the K3 follows the stack's address
  (ASLR): one binary took 1917 to 2125 ms over 12 runs, under `setarch -R`
  1914 to 1951 (6 runs); its loop is byte-identical between master and
  this branch at the same addresses, so single runs of 1913 against 2083
  ms are that noise (LINPACK 500 scalar, unchanged code, 1726 to 1819).
  Final, master against this branch (one run each, `-O2 --cpu rva23`):
  geometric mean 1.068 over the kernel rows, UTF-8 count 3668 to 5333,
  Adler-32 sums 1036 to 1397, image 895, 835, 181, 649, 2006, 6698, 387,
  301 to 973, 1402, 228, 731, 2341, 10026, 677, 503, LINPACK 500-u vec 2491
  to 2614, SciMark FFT 907 to 924, CoreMark 12559 to 12573, nn16 relu 265
  to 270, Richards (identical code) 111.7-113.9 to 112.4-115.9 ms. At
  gcc 16.1's level (`-O2 --cpu +zba+zbb+zbs+v` against gcc `-O2`, both
  vectorizing): SHA-256 1.58x, Dhrystone 2.41x, UTF-8 3271, 5331, 15976,
  8843, 3270, 207 MB/s (gcc 733, 733, 733, 1099, 1099, 256), Adler-32
  1715 and 1446 (gcc 1097, 873), image 967, 1374, 217, 746, 2339, 10042,
  664, 499 (gcc 432, 344, 181, 393, 548, 733, 268, 219), LINPACK 1454,
  2009, 1704, 2676 (gcc 1265, 1559, 1358, 1875), SciMark composite 1112
  (gcc 1003), CoreMark 11734 (gcc 14672), Richards 114.1 ms (g++ 97.2),
  nn16 176, 185, 104, 22, 17 (gcc 65, 64, 46, 11, 8).
- SPARC leaf functions (no calls) run in their caller's window: the
  least recently used choice of the in-order models takes the outs and
  locals there only once one of them is in use (`MFunc::window`, one
  `save` pays for all), so a model keeps a leaf a leaf.
- Limitations: one cost per class (square roots as divisions, x87 stores
  as stores, the 603's SRU adds not modeled); an operation with a memory
  operand costs a load plus its class; whether Atom's divisions let other
  instructions issue is not documented (modeled as their port busy); no
  register pressure aware pre-pass; RISC-V's `generic` folds the U74's
  bypasses into one latency per class (loads 3 also to ALU users, FP
  moves, compares and conversions 7 as FP adds); `rva23` models no
  instruction fetch: the X100 fetches one aligned 16-byte block a cycle,
  ending at a taken branch and passing one branch (probes as
  `tests/bench/rvlat.cc`'s: a 6-instruction loop takes 2 or 3 cycles by its
  placement); placing innermost loops for that (`CpuModel::fetch` and
  branches per block, not merged) took UTF-8 valid-a scalar 549 to 1099
  MB/s but cost Adler-32 bytes, SciMark sparse and nn16 matvec 4-5%
  (geometric mean +0.65% over the kernel rows): open.

- Size optimization (`-Os` and `-Oz`, 3-level `optSize`), Div/Rem sharing,
  single-interval `.rodata` table-to-range folding, and constant-result
  switches lowered to `.rodata` value tables.
- Minimal inline assembly (`asm [volatile](bytes... : "reg"(out) : "reg"(in) : "clobber")`)
  supporting constant byte/word encodings, target register constraints via
  `Target::regByName()`, and `"memory"` clobbers across all 15 backends.
- `arm64-macos` target (`codegen/macho.cc`, `lib/sys/arm64-macos.rv`):
  self-contained Mach-O 64-bit PIE executables with `LC_DYLD_CHAINED_FIXUPS`
  and built-in ad-hoc SHA-256 `LC_CODE_SIGNATURE`, relocatable objects (`-c`),
  shared libraries (`-shared` `.dylib` with `LC_DYLD_EXPORTS_TRIE`), `__DWARF`
  debug sections (`-g`, verified with Apple `dwarfdump --verify`), Darwin BSD
  syscalls (`x16`, `svc #0x80` + `cneg x0, x0, hs`), and native Apple Silicon
  `MAP_JIT` + separate RW data mapping.
- `x86-64-windows` and `i386-windows` targets (`codegen/pe.cc`,
  `lib/sys/windows.rv`): self-contained PE32+ and PE32 executables with import
  tables, COFF function symbols and DWARF sections (`-g`), on x86-64 the
  function table with unwind infos (`.pdata`, `.xdata`) for the system's stack
  walks and exceptions. Windows has no
  stable system call numbers, so a system call named by a string imports that
  DLL function (no `extern`); the library's calls are a runtime function over
  `kernel32.dll` (files, directories, pipes, memory, time; UTF-8 paths and
  arguments; processes by the system call `NR_SPAWN` of this layer (a file,
  its arguments, environment and three descriptors) and a `std.proc` of its
  own in `lib/windows/`, found as `lib/krnl/`'s is (`spawn`, `waitpid`,
  `getenv`; Windows has no `fork`);
  no links yet) and, only in programs with socket
  calls, `ws2_32.dll`; `poll` waits for sockets and asks pipes and consoles
  again every 10 ms, which Windows cannot wait for with them. Frames of a
  page or more write to each of their pages first, for the guard page stacks
  grow through; a throw's backtrace takes its names from an
  ELF symbol image in the executable, as the JIT's. Executables are unsigned;
  `signtool` signs them as they are; `-mwindows` writes a windowed program,
  without a console.
  `fn cdecl` marks a function that C code calls where the convention differs
  (`i386-windows`: the C runtime's callbacks; an object names it `_name`).
  `-c` writes COFF objects: an
  imported function is the `__imp_` symbol of its DLL's import library, which
  the object names for the linker (`/DEFAULTLIB`), `i386-windows` by its
  stdcall name with the C name as the alternative. `-shared` writes a DLL
  exporting the `pub` functions and data by name (no entry function, no
  import library: `LoadLibrary`, a named system call, or `lib /def`).
  Images list their address words (`.reloc`), so the loader places DLLs and,
  without `--image-base`, executables where it likes (ASLR). Executables
  carry a manifest (a resource section): run as the user, Common Controls 6,
  drawn at each monitor's resolution (a program sizes its windows by their
  DPI), written for Windows Vista to 11; without one Windows runs a program
  as one from before Windows XP. `--win-manifest FILE` gives another (an empty
  file: none), `--win-icon FILE.ico` the file's icon.
  Verified on Windows 10 and, by `tests/run.sh`, under Wine 10 (all but
  `stdsys`: Wine opens Linux's `/dev/zero`).
- Codegen & optimizer improvements: `Opt::factorAddShifts()` (common left-shift
  factoring and balanced add trees), ARM64 `VXTL` shift fusion (`ushll`/`sshll #k`),
  ARM64 `FEAT_FHM` (`--cpu +fhm`: `fmlal`/`fmlal2`/`fmlsl`/`fmlsl2`), zero-cost
  `RODATA` constant loads in `instCost()`, global `Load PRE`, multi-predecessor /
  return / conditional store-overwrite `ifConvert()`, 1-hop physical register
  hints in `regalloc`, x86 `vzero` for AVX/AVX2/AVX-512 zero splats, and x86
  bitwise-mux fusion (`(e & f) ^ (~e & g)` -> `((f ^ g) & e) ^ g`) + per-block
  `P_LA` deduplication (SHA-256 +9% on Zen 4 & Zen 5), targeted live-range
  splitting around occasional/cold calls in `regalloc` (6.0x speedup on FP
  accumulator loops crossing a cold callback, plus x86 `vzeroupper` sinking
  before calls), packed-load width decoupling via `Op::VNarrow` / `VC_NARROW`
  in `vectorize` (SSE2 `rgba-y` +34.3%, 5,363 -> 7,201 Mpx/s using 8x16-bit
  `pmullw` lanes; AltiVec `vpkuhum`/`vpkuwum`), scaled-index + constant
  displacement folding in `ISel::address` (`[base + index*scale + disp]`,
  scalar `rgba-y` +16.8%), loop store sinking (`Opt::sinkLoopStores`, sinking
  invariant global/slot stores to call barriers and loop exits; Richards +7.3%
  on x86-64), ARM64/RV64 loop global-address reuse + split ARM64 `P_ADRP`
  (-6.24% ARM64 / -5.05% RV64 dynamic instructions on Richards, x86-64
  unchanged), and dominated unsigned range-check simplification + sign-extended
  unsigned compare `ZExt` elimination in `Opt::dominatingConditions()`.
- Audit fixes & AVX-512 / compile-time improvements: fixed `Repair::end[]`
  stale-load substitution in `promoteIn`/`promoteSlots`, bounded ARM64 `dataFold`
  offsets (24-bit Mach-O / 32-bit ELF), added `canonW` in 32-bit range compare
  rewriting; enabled EVEX.128 2-wide `f64` SLP on AVX-512 (`scimark` FFT
  +21.8%, composite 8,994 MFLOPS), tuned AVX-512 unroll/masked-store tails
  (`linpack` 500 +10.1%), implemented in-register integer `VRed` (`utf8_count`
  6.7 KB -> 593 B), simplified `fits()`/`VLen` guards; cut `curl.rv -O2`
  compile time by -36.7% (0.90s -> 0.57s) and peak RSS by -8% to -13.4% via
  batched `unrollLoops`, `regalloc` cursors/stamps, lazy `thread` dominators,
  per-slot `promote`, back-edge-filtered `vectorize`, and dead `Inst` buffer
  release.
- CRC-32 / CRC-32C idiom recognition (`Opt::recognizeCrc32`, `Op::Crc32`) and
  `make bench-deflate`: recognizes reflected bit-by-bit CRC-32C (`0x82f63b78`)
  and IEEE CRC-32 (`0xedb88320`) loops, lowering to x86-64 SSE4.2 `crc32b`/`crc32q`
  (`x86-64-v2`+, **14.5 GB/s** on Zen 5, 73.9x scalar / 57.9x `gcc -O3 -march=native`),
  AArch64 `FEAT_CRC32` `crc32*`/`crc32c*` (`armv8.2`/`+crc`), and a deduplicated
  256-entry `rodata` table on targets without hardware IEEE CRC-32 (683.5 MB/s,
  2.73x `gcc -O3 -march=native`). Added `tests/bench/deflate.sh` (`rivr -O2`
  DEFLATE compress 75.1 MB/s = 1.03x `zlib`, inflate 1,207.5 MB/s = 1.47x `zlib`).
- Hardware-mapped bit, high-mul, carry-less multiply, CRC-32, and prefetch
  builtins (`lib/std/bits.rv`, `tests/stdbits.rv`, `tests/opt/bits_x86.rv`):
  added `bswap`, `ctz`, `popcount`, `bitrev`, `umulh`, `smulh`, `clmul`,
  `clmulh`, `crc32`, `crc32c`, and `prefetch` as first-class builtins + IR ops
  with constant folding, 32-bit legalization, generic `comp/expand.cc`
  fallbacks for all 25 targets, and native encodings on x86-64/i386 (`popcnt`,
  `tzcnt`, `(v)pclmulqdq`, `crc32`, `prefetcht0`), AArch64 (`rbit`, `rbit+clz`,
  NEON `cnt+addv+umov`, `pmull`, `crc32*`/`crc32c*`, `prfm`), RV64 (`cpop`/`ctz`
  `Zbb`, `clmul`/`clmulh` `Zbc`), PPC64 (`popcntw`/`popcntd`), and SPARC64
  (`popc`).
- Bug fixes & cleanups (`tests/pc.rv`, `tests/opt/vecempty.rv`,
  `tests/opt/tbaa_condstore.rv`, `tests/opt/crc32c.rv`): fixed `alignOpt`
  (`--cpu atom`) empty-range unaligned vector entry guard, preserved union
  `TC_ANY` alias class in conditional-store `ifConvert`, added 3-color cycle
  rejection and width-aware constant-folded 8-trip verification in
  `Opt::recognizeCrc32`, excluded `FUNC_HERE` (`program_counter()`) from x86
  and IA-64 per-block address caches, skipped conditional-store `ifConvert` at
  `-Oz` without `FT_SELECT`, loaded fixed-width vector IV constants from
  `.rodata`, and deferred `callSplit` spill slot allocation until after
  eviction settles.
- Round-2 audit fixes, CRC/AVX-512 perf, and compile-time/RSS wins: fixed
  AArch64 `bswap` `u16` upper-bit masking (`rev16` + `uxth`), Mach-O
  `buildExportsTrie` UAF on edge split, AVR 16-bit `crc32` type/legalization,
  and DWARF variable locations across `callSplit` calls; allowed `depFed` in
  `Opt::reassociateByRank` to trace through `Op::Load` (slicing-by-8 IEEE CRC-32
  +23.4% to **3,754.8 MB/s**, 1.07x `gcc -O2`; DEFLATE inflate **1,337.8 MB/s**,
  1.61x `zlib`), enabled EVEX `vpmaddwd` (`adler32_sums` AVX-512 up to 62.5 GB/s),
  added EVEX.256 half-width epilogue (`useHalf`) for wide AVX-512 store loops,
  and used builtin `ctz` in `lib/std/deflate.rv`; cut `curl.rv -O2` compile time
  to **0.51s** (-43% cumulative from 0.90s) and peak RSS by **-14% to -18%**
  across all large tools (`sh.rv` 95.7 MiB, `curl.rv` 121.9 MiB).
- Round-3 audit fixes, cross-target codegen, and compile-time wins: fixed
  inline `asm` missing `memSync()/mem.clear()` on memory clobbers/volatile,
  `while`/`for` condition move checking, LIFO scope-exit move checking for
  `defer`, and `volatile` `plain()` stripping in `isFlags`/`memberCall`
  (`tests/volatile_ops.rv`, `tests/asm_x86.rv`, `tests/move.rv`,
  `tests/err/move.rv`); fused ARM64 `RotR`/`RotL` into logical shifted-register
  ops (`sha256_blocks` -352 insns/block) and `And` into `TSTI`/`TBNZ` (`crcu16`
  -14 insns), added baseline x86-64 `BSF+CMOV` `Ctz` and `MOVZX`/`MOV32` for
  `And(0xff/0xffff/0xffffffff)`, counted live-through values in `loopValues()`,
  added frequency-weighted `tryHint` and widened spill-reload reuse (`3 -> 8`)
  in `regalloc` (`make bench-deflate`: CRC-32 **3,772.9 MB/s** = 1.07x `gcc`,
  compress **79.1 MB/s** = 1.11x `zlib`, inflate **1,305.6 MB/s** = 1.56x
  `zlib`); deferred `needDom()` in `Opt::thread()`, generation-tagged
  `addrObj()`, and skipped unneeded `signWidths()` (`curl.rv -O2` **0.47s**,
  -48% cumulative from 0.90s).
- `krnl` microkernel targets (`x86-64-krnl`, `rv64-krnl`, `arm64-krnl`,
  `i386-krnl`, `ppc-krnl`, `mips64-krnl`, `lib/sys/krnl.rv`,
  `lib/krnl/std/{io,sys}.rv`, 31 targets total) merged from `~/src/krnl/rivr`.
- Round-4 audit fixes & codegen wins: rejected narrowed 32-bit compares in
  `Reroller::analyze`, clobbered `MM0..MM7` on x87 ops under `i386 --cpu
  +mmx/+3dnow`, guarded `F_AND` `And(Const, Const)` on ARM64, fixed `defer`
  loop-local `continue` & nested unbraced `defer defer` move checking
  (`tests/move.rv`, `tests/err/move.rv`); restored SHA-256 4x unrolling via
  `loopValues(..., liveThrough = false)` when `streams() == 0` (1.35x `gcc`),
  guarded `b = peel(b, d)` with `if (indexDisp())` (ARM64 GHASH -20%), added
  multi-user `FNeg` FMA folding (`arm64` `lu_factor` 4x `fmls`), folded
  `LtS/LeS(Sub(a,b), 0)` for non-overflowing narrow ints (CoreMark mergesort),
  and emitted `VZERO` for x86-64 `fconst(0.0)`.
- Hardware benchmark logs (final state):
  - **Qualcomm Oryon (Snapdragon X Elite, `arm64`, `PIN=0`, `rivr -O2` vs `gcc 16.1.0`)**:
    SHA-256 391.0 MB/s (1.92x, up from 348.0), Dhrystone 116,889 DMIPS (2.00x),
    CoreMark 44,701 iter/s (1.00x `-O2`), Richards 30.2 ms (1.06x `-O3`),
    SciMark 5,487 MFLOPS (1.17x `-O3`, up from 5,216), LINPACK 11,540 / 12,821 /
    10,911 / 11,705 MFLOPS, UTF-8 59.7 / 95.8 / 57.0 / 37.5 / 58.5 / 0.54 GB/s
    (1.00–25.2x `-O3`), Adler-32 3,592 / 13,292 MB/s (1.22x / 1.54x `-O3`),
    Image 14,335 / 25,866 / 2,677 / 14,560 / 38,029 / 58,030 / 9,024 / 6,204 Mpx/s
    (blur 1.07x `-O3`, blend 1.22x), NN16 `-O2 +fp16` relu 49,588 (32.9x `-O3`),
    gelu 250 (1.23x), softmax 266 Melem/s (1.35x).
  - **Apple M1 Max (`arm64-macos`, macOS 27.0, `rivr --cpu armv8.2` vs Apple `clang 21.0.0`)**:
    SHA-256 326.7 MB/s (1.48x), Dhrystone 75,875 DMIPS (0.97x), CoreMark
    36,379 iter/s (1.14x), Richards 36.9 ms (0.85x `-O2`, 0.92x `-O3`),
    SciMark 4,747 MFLOPS (1.06x), LINPACK 10,828 / 11,680 / 8,078 / 8,436 MFLOPS
    (up to 1.58x), UTF-8 51.5 / 81.5 / 45.3 / 28.2 / 51.4 / 0.46 GB/s
    (1.05–16.0x), Adler-32 2,617 / 11,317 MB/s (1.17x / 1.83x), Image
    rgba-y 12,413 / planar-y 22,675 / ycbcr 2,212 / blend 12,162 / adds 30,074 /
    thresh 44,835 / blur 8,289 / sobel 5,416 Mpx/s (blur +60%, sobel 2.11x),
    NN16 `-O2` relu 25,761 / gelu 230 / softmax 208 Melem/s, NN16 `-O3 +fhm`
    matvec 21,593 / matmul 20,686 MFLOPS.
  - **AMD Ryzen 9 3950X (`x86-64`, Zen 2, `PIN=0`, `rivr -O2` vs `gcc 16.2.0`)**:
    SHA-256 309.0 / 314.1 MB/s (0.94–0.95x), Dhrystone 81,990 DMIPS (2.03x),
    CoreMark 36,646 iter/s (1.07x), Richards 35.0–36.1 ms (1.00–1.03x),
    SciMark 4,446 MFLOPS (1.02x `-O3`), LINPACK 10,984 / 12,833 / 10,964 / 13,445 MFLOPS,
    UTF-8 79.0 / 90.1 / 49.7 / 32.7 / 79.0 / 0.52 GB/s, Adler-32 3,942 / 20,110 MB/s
    (1.18x / 3.47x), Image 8,934 / 16,110 / 1,944 / 14,612 / 35,152 / 50,679 /
    7,777 / 6,817 Mpx/s (1.71–4.54x `-O3`, blur 2.09x), NN16 2,873 / 3,140 /
    1,276 / 117 / 134.
  - **AMD Ryzen 9 7950X (`x86-64`, Zen 4, `PIN=0`, `rivr -O2` vs `gcc 16.2.0`)**:
    SHA-256 486.0 MB/s (0.97x), Dhrystone 139,784 DMIPS (2.58x),
    CoreMark 54,625 iter/s (1.06x `-O3`), Richards 21.1 ms (1.02x `-O3`),
    SciMark 7,113 MFLOPS (1.13x `-O3`), LINPACK 15,889 / 19,351 / 18,894 / 24,300 MFLOPS
    (1.06–1.10x `-O3`), UTF-8 160.2 / 158.0 / 67.0 / 45.5 / 159.0 / 0.77 GB/s
    (1.00–9.74x `-O3`), Adler-32 5,645 / 31,308 MB/s (1.31x / 1.87x `-O3`,
    1.12x zlib), Image 14,585 / 27,297 / 4,342 / 25,104 / 44,579 / 67,302 /
    13,797 / 10,996 Mpx/s (blur 1.26x, sobel 1.14x, blend 2.32x), NN16
    4,004 / 4,647 / 2,378 / 216 / 202.
  - **AMD Ryzen 9 9950X3D (`x86-64`, Zen 5, `PIN=0`, `rivr -O2` vs `gcc 16`)**:
    SHA-256 621.0 MB/s (1.34x), Dhrystone 176,001 DMIPS (2.58x), CoreMark
    61,277 iter/s (1.04x `-O3`), Richards 18.7 ms (1.20x `-O3`), SciMark
    8,775 MFLOPS (1.13x `-O3`), LINPACK 19,172 / 22,337 / 22,081 / 27,419 MFLOPS
    (1.01–1.32x `-O3`), UTF-8 183.0 / 187.1 / 82.1 / 49.8 / 181.6 / 0.74 GB/s,
    Adler-32 5,635 / 56,156 MB/s (1.02x / 1.72x `-O3`), Image blur 23,620 (1.19x) /
    sobel 19,574 Mpx/s (1.06x), NN16 5,062 / 6,222 / 4,460 / 293 / 300 (1.03–1.78x `-O3`).
  - **Intel Core i7-4850HQ (`x86-64` Linux 7.3.5 & `x86-64-macos` Mojave 10.14.6, Haswell 2.3 GHz, `rivr -O2` vs `gcc 16.2.0`)**:
    SHA-256 241.2 MB/s (1.16x; 238.4 macOS), Dhrystone 59,868 DMIPS (2.09x; 59,894 macOS),
    CoreMark 24,000 iter/s (1.04x `-O2` / 1.02x `-O3`, 25,109 1-core macOS),
    Richards 43.3 ms (1.03x `-O3`), SciMark 2,713 MFLOPS (1.17x `-O3`; 2,741 macOS),
    LINPACK 5,700 / 6,324 / 4,911 / 5,255 MFLOPS (0.98–1.01x `-O3`; 5,808 / 6,324 / 5,065 / 5,344 macOS),
    UTF-8 40.1 / 40.9 / 16.1 / 9.6 / 40.6 / 0.36 GB/s (0.99–8.24x `-O3`),
    Adler-32 2,439 / 11,094 MB/s (1.18x / 3.18x `-O3`), Image 4,106 / 7,049 / 1,182 /
    6,864 / 11,330 / 15,842 / 3,189 / 3,184 Mpx/s (1.06–3.09x `-O3`, all 8 ahead),
    NN16 1,523 / 1,521 / 879 / 85 / 81 (1.07–3.39x `-O3`, all 5 ahead).

## Building and testing

```
make                  # builds build/rivr
make test             # compiles tests/*.rv for every target, runs them under qemu
make test-all         # also -O0 in every mode, -O1 and -O3 for the programs (releases)
make cross            # rivr for arm64, rv64, ppc64be, ia64, arm, mips64, i386 (static): make test runs their JIT under qemu
TARGETS="x86-64 arm64 rv64 ppc" make test   # the targets a change tests
TARGETS=arm64 OPTS=-O1 make test     # restrict targets and optimization levels (also -Os)
JOBS=4 make test       # at most 4 test jobs at once (default: all; JOBS=1 one after another)
RIVR=wrapper TARGETS=rv64 tests/run.sh  # another compiler command, e.g. one adding --cpu +c
REMOTE=user@host TARGETS=arm64 make test   # run that machine's target there
build/rivr --target x86-64 lib/sys/x86-64.rv lib/std.rv prog.rv -o prog
build/rivr --jit lib/sys/x86-64.rv lib/std.rv prog.rv   # compile and run in-process
build/rivr -c lib.rv -o lib.o && cc main.c lib.o    # object for the system linker
build/rivr -shared lib.rv -o libx.so && cc main.c -L. -lx -Wl,-rpath,.   # shared object
build/rivr prog.rv --dump-ir -S       # print SSA IR and allocated assembly
build/rivr prog.rv --verify-ir -O2    # verify SSA IR invariants between passes
build/rivr --format -i prog.rv        # rewrite in the layout of STYLE.md (--check: name the files that differ)
build/rivr --target ppc --cpu 7400 -O2 --sched-stats prog.rv  # AltiVec, scheduled for the G4
valgrind build/rivr --free-at-exit -O2 -c lib.rv   # frees everything before exiting
make ulp              # the math library's errors in ulps against the host's libm (TARGET=i386: x87)
make bench            # SHA-256 against C, Dhrystone and the kernels against gcc and tcc
REMOTE=user@host PIN=11 CC=clang make bench   # on that machine, CPU 11, C by clang
```

Testing policy, for progress over exhaustive checking: a change is tested
on two targets, the one it is for and one of the opposite bit width or
byte order (`TARGETS="x86-64 ppc" make test`), and committed when it
passes. There are no byte-identity or compile-only sweeps over the other
targets and CPU models: their regressions are found and fixed when those
targets are used. A hardware benchmark is one run of the final state,
compared with the previous recorded numbers, without A/B pairs, repeats or
variant runs. Within a run `make bench` takes the best of `BENCH_RUNS`
samples (default 3, target 100 ms each) or the median for thorough runs
(500 ms or more per sample, see README.md). Earlier results
used fixed workloads and the best time, usually of two samples and five
for LINPACK.

`tests/run.sh` runs each mode of each target and level (plain with the
error, warning and debug tests, `base`, `soft`, `pic`, `cpu`, `ext`, `obj`,
`shared`, `jit`, the further levels) and the target-independent `ir`,
`sched` and `format` checks as jobs of their own, `JOBS` at once (default:
all); a job is the script itself in a session of its own (`setsid`, no
terminal; an interrupt ends every job with all its processes), it writes
to `tmp/tests/TARGETLEVEL` (its file names carry the mode) and its lines
to a log of its own. A target's lines print together, in the
sequential order, when its last job ends, then a `total: N passed, M
failed` line; the exit status is nonzero if anything failed. `JOBS=1` runs
the jobs one after another and prints as they go. A `REMOTE` target's
modes stay one job, as its machine runs one program at a time. On the
16-core host, the four targets of a change take about 1.5 minutes instead
of 8 one after another; with ia64 about 7, its JIT under qemu (rivr built
for IA-64 compiling every program) the longest job.

The plain mode runs every program; the other modes run the programs whose
`// modes:` comment names them (`// modes: base pic obj jit`), chosen for
the layer each mode tests, about 20-30 of the 154 programs (`ALL_MODES=1`
and `make test-all`: every program in every mode). The obj mode's C
callers, debug and `obj-reloc` checks, the ext mode's vector variants and
the jit mode's gdb check run as before. `TARGETS="x86-64 ppc"` takes 843
checks in about 1.4 minutes instead of 2400 in about 3. Each compile,
the JIT's included, ends after `RIVR_TIMEOUT` seconds (default 300): a
compiler that loops fails that test instead of holding the run, and every
process of a run is limited to `RIVR_MEMLIMIT` KiB of data (`ulimit -d`,
default 2 GiB; RLIMIT_DATA leaves qemu's reserved guest space alone): a
compiler or program that allocates without bound fails with "out of
memory" instead of driving the machine into the OOM killer. The
selection:

- base, pic, obj (24, 21, 25; relocations, addressing, object writer,
  linker): globaladdr, results (`obj-reloc` types), global, globalmem,
  opt/constaddr (global addresses and data), fnptr, opt/fnptr, inherit
  (function pointers, vtables), switch, opt/jumptable (jump tables),
  longbranch (long branches), strings, printf, struct, structlit (constant
  data, literals), float, mathlib, sha256 (constant pools and tables),
  throw (`.eh_frame` table), alias (address escapes, b2c7f8a), image,
  dhrystone, richards, hello; obj also import and vis (modules, symbol
  visibility).
- soft (29; the generic expansion without features): rotate, bits, bitops,
  clz, bytes, wide, opt/misalign (rotates, bit counts, byte swaps,
  misaligned accesses), mul32, mulconst, div32, divide, divconst, divmagic,
  shiftdiv, int64 (multiplication, division, 64-bit legalization), fcvt,
  fdiv, float, float32, math (float), sha256, opt/crc, utf8, linpack
  (kernels), vector, vec16, opt/vlanes (vectors), trips, swp (loop code with soft
  ops, fixes of the soft modes).
- cpu (19; scheduling and model-dependent selection): divconst, mulconst,
  divmagic (constant costs from the model's latencies, af19989, e1de08a),
  bits (rva23's implied zbs, 0832fda), swp, superblock, opt/swpsplit,
  opt/unroll, loops, spill, alias (scheduled loop kernels), sha256, linpack,
  coremark, dhrystone, richards, scimark, image, vector (benchmarks).
- ext (29; extensions and vector code): vector, vec16, vsearch, utf8, realign,
  opt/neon (these six also in its vector variants), opt/vconvert, opt/vreduce,
  opt/vselect, opt/vstride, opt/vmulti, opt/indvar (vector loops), bits,
  bitops, clz, rotate, bytes, opt/misalign, opt/loadext (bit and byte ops),
  float, float32, fcvt, fdiv, mathlib, opt/contract (float units, fused
  multiply-add), linpack, dhrystone, opt/reassoc, opt/jumptable (programs
  of earlier ext fixes).
- jit (22; in-memory linker, calls, globals, unwinding): throw (backtraces
  with JIT function names, 087294d), hello (the image's globals, a88d003),
  global, globaladdr, globalmem, results, fnptr, opt/fnptr, longbranch,
  switch, strings, class, inherit, defer, mathlib, float, printf,
  variadic, stdsys, errno, args, argv (arguments after `--`).

Every test runs for each target at `-O2` (`make test-all`: also `-O0` in
every mode, `-O1` and `-O3` in the plain one). Each test compares the exit code (a `// exit: N` comment, default 0) and,
if a `tests/NAME.expect` file exists (`tests/NAME.TARGET.expect` where the
output depends on a target's C layout or float evaluation,
`tests/NAME.TARGET-MODE.expect` for one mode of it), the program's
stdout. It must also
compile without any diagnostics. Per-test compiler options go in a
`// flags:` comment, those of one target in `// flags-TARGET:` (i386's
`-mieee` for the tests that compare bits with IEEE results: `builtins`,
`fdiv`, `float32`, `linpack`, `math`, `mathlib`, `memop`, `pipe`,
`scimark`), the program's arguments in a `// args:` comment
(plain words: the executable gets them on its command line, natively,
under qemu and through `tests/remote.sh`, the JIT after `--`; the i860
batch runner passes none, so `tests/argv.i860.expect` has its output).
A `// driver: SCRIPT` comment runs the program through a script of
cases instead (`tests/options.sh`): the script gets the command that starts
the program in `PROG` (the runner and executable, or the JIT and the
sources up to `--`) and a scratch directory, writes its inputs there and
prints each case's output, messages and exit status, which is compared
with the `.expect` file; on batch and remote runners such a program is
compiled only.
In the obj mode, each relocation type of a `// obj-reloc: TARGET TYPE...`
comment must be among that target's object's relocations.

IA-64 runs under `$QEMU_IA64` (default `objs/qemu-ia64/build/qemu-ia64`, a
qemu with the floating-point fixes of `tmp/qemu-ia64-fp.patch` and
`tmp/qemu-ia64-fpneg.patch`), its high image base is
0x6000000000000000 (region 3; executables load in region 2 by default).
Alpha runs under qemu-alpha as the EV56 (`QEMU_CPU=ev56`, the ext mode as
the EV67); its obj mode needs GNU ld and gcc for Alpha (`$ALPHA_LD`,
`$ALPHA_CC`, default `alpha-linux-gnu-ld` and `-gcc`) and is skipped
without them, as ld.lld and clang have no Alpha.

MIPS n64 runs on qemu's 5Kf (MIPS64r1), its `ext` mode on
MIPS64R2-generic: qemu's only MIPS IV CPU, the VR5432, refuses the COP1X
instructions (`madd.d`, `ldxc1`) in user mode, as the Status XX bit that
enables them stays clear there; the 5Kf would not trap the MIPS64r1
additions (`clz`, three-operand `mul`). qemu-mips has no MIPS II CPU with an
FPU, so o32 runs on the 24Kf (MIPS32r2), which would not trap MIPS32
instructions in the baseline code. The o32 high image base is
0x60000000, as user space ends at 2 GB there.
SPARC runs under `qemu-sparc`: V7 on the MB86904 without its `mul`
and `div` features (`Fujitsu-MB86904,-mul,-div,-fsmuld`, V8's
instructions trap), the ext mode (`+v8`) with them; V8+ (the cpu mode's
models, the vector variants `+vis` on `TI-UltraSparc-II,-vis2` and
`+vis3` on `Sun-UltraSparc-T2,+vis3`) under `qemu-sparc32plus`, as
`$QEMU_SPARC32PLUS` (default `objs/qemu-sparc32plus/qemu-sparc32plus`
where it exists, else the system's): qemu 11.1.4 with the bshuffle fix
below and `configs/targets/sparc32plus-linux-user.mak`'s
`TARGET_XML_FILES` set to `sparc32-cpu.xml sparc32-fpu.xml
sparc32-cp0.xml` (11.1.4 lists the 64-bit ones, but its sparc32plus CPU
registers the 32-bit gdb descriptions and aborts at start in
`gdb_find_static_feature`), `--target-list=sparc32plus-linux-user`. And
`qemu-sparc64`, the baseline on the UltraSPARC II without VIS 2
(`TI-UltraSparc-II,-vis2`: qemu gives every model VIS 2), the ext mode
(VIS 3) on the T2 with `+vis3` (qemu has no T4); VIS 3 code faults on
the former. qemu 11's `bshuffle` fills the bytes of its result in reverse
order (`helper_bshuffle` stores the byte of mask nibble i, the most
significant first, into `VIS_B64(i)`, which counts from the least
significant byte), so tests/run.sh runs sparc64 under `$QEMU_SPARC64`
(default `objs/qemu-sparc64/build/qemu-sparc64` where it exists, else the
system's `qemu-sparc64`, under which `tests/opt/vis.rv` fails in the ext
mode): qemu 11.1.4 with T2's
`package/emulators/qemu/sparc-vis2-bshuffle-byte-order.patch`, only its
`sparc64-linux-user` target built out of tree:
`../qemu-11.1.4/configure --target-list=sparc64-linux-user --disable-docs
--disable-werror` in `objs/qemu-sparc64/build`. `tests/bench/qemu-insns.sh`
takes it as `QEMU_SPARC64` with its plugin header in `QEMU_INC`
(`objs/qemu-sparc64/qemu-11.1.4/include/plugins`; `insns.cc` builds for
plugin API 6 and 7).

m68k runs on qemu's 68020 with its FPU; its objects need the cross binutils
and gcc in `$M68K_CROSS` (the obj mode is left out without them).
i386 runs under `qemu-i386 -cpu 486`, the ext mode (`all`: SSE2, cmov,
BMI1, BMI2, LZCNT) on `Haswell-noTSX`, its high image base is 0xa0000000.
PA-RISC runs under `qemu-hppa -cpu pa-7300lc`, the ext mode (`all`) on
the PA-8700 (narrow mode), its high image base is 0xa0000000. hppa64 runs in narrow mode through `tests/narrow.sh`
(`qemu-hppa -cpu pa-8700`), its high image base is 1 GB; its `obj` mode
needs GNU ld and gcc for hppa64-linux in `HPPA64_CROSS` (default
`hppa64-linux-gnu-`). Both build from T2's sources into `objs/`:
binutils 2.47 configured `--target=hppa64-linux-gnu` (and
`hppa-linux-gnu`) with `make all-binutils all-gas all-ld`, gcc 16.2
`--target=hppa64-linux-gnu --enable-languages=c --without-headers
--with-newlib --disable-shared --disable-threads --disable-multilib` with
`make all-gcc install-gcc`; `PATH=objs/binutils/inst/bin:$PATH` then
enables the `obj` modes and the C ABI test.

A target that nothing here runs (a runner of `-`, or one listed in
`NORUN`, e.g. `NORUN=hppa64`) is compiled only: every program in every
mode must compile without diagnostics (and link, in the `obj` mode), the
error and warning tests and the DWARF checks run as usual.

SH-4 runs on qemu's SH7750R (`QEMU_CPU=sh7750r`, not the SH-4A of the
SH7785) under `$QEMU_SH4` (default `objs/qemu-sh4/build/qemu-sh4`, a qemu
from 11.1 on for `fipr`, else the system's qemu-sh4); its high image base is 0x60000000 (user space ends at
0x7c000000), the obj mode needs a GNU ld and gcc for SuperH in `$SH4_LD`
and `$SH4_CC` (ld.lld and clang have none).

i860 has no user-mode emulator: its programs run in Linux/i860 on the
owner's MAME (`magicst2`), one boot per mode (`tests/i860/batch.sh DIR
NAME...`, which `tests/run.sh` calls after compiling a mode's programs;
skipped when MAME, the kernel tree or the toolchain in `$I860`, default
`~/src/i860`, is missing). `tests/i860/kernel.sh` builds a kernel out of
that tree into `objs/i860/linux` (its config, a quiet serial console, our
initramfs) once. Its `/init` (`tests/i860/init.c`, nolibc) reads the
programs from the disk after the kernel, runs each with stdout and stderr
in files and a time limit, and writes code and output to a result area of
the disk with the run time (µs); `tests/i860/disktool.cc` builds the image and unpacks the
results, `tests/i860/batch.lua` ends MAME on the guest's completion line.
One mode (about 100 programs) takes 12 to 15 s; the console log stays in
the test directory. The obj mode links with the port's GNU ld and checks
the C ABI against its gcc (`$I860_CROSS`).

avr runs the programs of `tests/avr.tests` (a target's list of programs,
where one exists, selects them; the others need floats, more than the 8 KB
SRAM, or files and pages) under `qemu-system-avr -machine mega2560`
through `tests/avrrun.cc` (built by `tests/run.sh` into `build/avrrun`;
`$QEMU_AVR` names another qemu), in the plain and the `soft` mode; its
code is at the reset vector (no `base` mode) and it has no objects or JIT
yet. `build/rivr --target avr lib/sys/avr.rv lib/std.rv
prog.rv -o prog && build/avrrun prog` runs one.

With `REMOTE=user@host`, the programs of the target matching that
machine (`uname -m`) run there instead of under qemu or on the host (an
x86-64 machine from an x86-64 host), over one shared ssh connection
(`tests/remote.sh`, each executable in its own temporary directory);
`EXTS` names the extensions it has for the `ext` mode (`EXTS=avx` on an
FX-6100, `EXTS=sse2,cmov` on the Atom Z550, which lacks `all`'s BMI1,
BMI2 and LZCNT); for an Alpha it follows the `cpu model` of `/proc/cpuinfo` as
the models' extensions (EV56: none, the `ext` mode is skipped; PCA56 MVI, EV6
FIX and MVI, EV67 on all three). `REMOTE_LOCK=FILE` (a file on that machine) runs each
program under `flock` between other users' timed runs on a shared
machine. The vector length variants need qemu CPU models and are
skipped; gdb and the JIT stay on the host.

The run tests repeat in more modes:

- `base`: linked at an image base above 4 GB (above 2 GB for `ppc`,
  `arm`, `sparc`, `m68k`, `hppa` and `i860`, 1.5 GB for o32 MIPS and
  SH-4), on every target: 256 GB, for RISC-V 128 GB, below the end of user
  space with Sv39 paging. This checks the code model that the JIT relies
  on.
- `obj`: compiled with `-c` and linked by `ld.lld`, on every target (IA-64:
  GNU ld and gcc of the cross toolchain in `$IA64_CROSS`; 32-bit SPARC
  only with a GNU ld in `$SPARC32_LD`, ld.lld has no `EM_SPARC`). In
  addition:
  - clang (gcc for IA-64) compiles the freestanding C caller `tests/obj/check.c` for the
    target. It calls the rivr library `tests/obj/lib.rv` with integer,
    narrow, `bool`, float and pointer arguments, so this checks the C ABI
    on every target that links objects (32-bit ARM: `armv7a-linux-gnueabihf`, hard float).
  - On the host, gcc links `tests/obj/main.c` with libc.
  - The `-g` object `tests/debug.rv`, linked, must pass
    `llvm-dwarfdump --verify`. On the host, linked by GNU `ld`, it must
    also pass the gdb check.
- `ext`: with `--cpu +all` on targets with optional ISA extensions
  (RISC-V Zba, Zbb, Zbs, Zicclsm, V, Zvbb; AArch64 SVE; qemu's default CPUs
  implement them; PowerPC AltiVec on a G4, qemu's 7400; 32-bit ARM idiv
  and VFPv4 on qemu's Cortex-A15, the other ARM modes on its Cortex-A8,
  ARMv7-A without them; x86-64 AVX-512 on the host; MIPS r2). `tests/vector.rv` also runs with x86 AVX2 and MMX on the host
  and 3DNow! on qemu's Phenom, i386 MMX, 3DNow!, SSE and SSE2 on the Pentium II,
  Athlon, Pentium III and Core Duo. `tests/vector.rv` also runs at other vector lengths.
  `tests/bitops.rv` covers the and-not, or-not, xnor and narrow extension
  forms.
- `pic`: with `--pic` where it changes the code (i386, ppc, sparc, sparc64, m68k,
  sh4, hppa, i860, ia64, MIPS), the position-independent code of their shared objects in every
  program.
- `shared`: on the targets with `-shared`, `tests/shared/lib.rv` as a
  shared object used by C programs, linked and through `dlopen`, natively
  or under qemu with T2's sysroots (`$T2`), else linked by the objects'
  linker only; see Shared objects.
- `soft`: with `--no-feature all` on every target, so multiplication,
  division, rotates, byte swaps and misaligned accesses all go through the
  generic expansion and its helpers.
- `cpu MODEL`: with `--cpu MODEL` for each CPU model of the target (not at
  `-O0`), list scheduled for the in-order ones, under a qemu CPU with the
  extensions the model implies; `-g` must not change the code here either.
- `jit`: in-process with `--jit`, on the host target. This mode also
  includes the gdb check of JIT code, with gdb's JIT events logged (`set
  debug jit on`). It failed now and then, rarely, while several runners
  shared the machine, with the program ending before the breakpoint; it
  could not be reproduced (a parallel run of four full runners, gdb under
  load and in varied environments, valgrind on the JIT compile): the gdb
  checks report their output's last lines on failure, and run under
  `RIVR_TIMEOUT`. For the other targets it runs under
  qemu with `objs/cross/T/rivr --jit` when `make cross` has built rivr
  for them (T2's cross toolchains by default, `CROSS_T` and
  `CROSS_TARGETS` choose others).

Tests in `tests/err/` must fail to compile, and tests in `tests/warn/` must
compile with warnings. Every `// error:` or `// warning:` comment must match
a reported diagnostic of that kind, in order, and no other diagnostics of
that kind may appear.

Tests in `tests/opt/` run like the others. In addition, their own
functions are checked in the `-O2` IR dump: every `// ir: text` must
appear, no `// ir-not: text` may appear, and each `// ir-count: N text`
must match exactly N times. The dump is that of `rv64`, or of the target
of `// ir-target: T` with the options of `// ir-flags:` (a target
extension, as `tests/opt/neon.rv` takes NEON). `// asm:`, `// asm-not:`
and `// asm-count:` check that target's `-S` listing of the same functions
(`pub` ones stay there when inlined), as `tests/opt/mips4.rv` the MIPS IV
instructions.

Tests in `tests/sched/` check the list scheduler on the function `k` of
an object for the target and CPU of `// sched: TARGET CPU`: its `-S`
instructions in the order of `// plain: a b ...` without `--cpu` and of
`// order:` with it, and the model's estimate `// cycles: B -> A`.

## Benchmark

Compile-time measurements, per-target hardware benchmark tables, kernel
comparisons against `gcc`, `clang` and `tcc`, and the gap analysis
("Where rivr loses") live in `PERF.md`.

`compile_flags.txt` gives clangd and other editor tooling the include paths.

## Diagnostics

Errors, warnings and notes are reported clang-style: `file:line:col`, the
source line, and a caret. Output is colored on a terminal unless `NO_COLOR`
is set. Compilation continues after errors and reports all of them:

- The lexer skips bad characters and literals.
- The parser recovers at the end of a statement (`;` or `}`), and at the next
  `fn` at the top level. Errors in a statement where the lexer already
  reported one are suppressed as follow-ons.
- The type checker gives failed expressions an error type, which suppresses
  follow-on errors.
- Parsing, type checking and lowering each stop the compile once errors
  were reported. `--error-limit N` (default 20, 0 for no limit) stops early.

| Warning | Default | Reports |
|---------|---------|---------|
| `unused-variable` | on | locals never read, or only assigned |
| `unused-value` | on | expression statements without effect |
| `unreachable-code` | on | statements after `return`, `break`, `continue` |
| `tautological-compare` | on | unsigned `x < 0` or `x >= 0` |
| `shift-count-overflow` | on | constant shift amount negative or not below the width |
| `division-by-zero` | on | constant zero divisor |
| `unused-parameter` | off | parameters never used |
| `unused-function` | off | functions never called |
| `shadow` | off | a local hiding another local of the function |

`-Wall` enables all warnings, and `-WNAME` or `-Wno-NAME` switches one.
`-Werror` turns warnings into errors, and `-w` disables them. Names
starting with `_` are exempt from the unused warnings.

## Formatter

`rivr --format FILE...` prints each file in the layout of STYLE.md,
`--format -i` (or `-w`) rewrites the files, `--format --check` names the
files whose layout differs and exits with 1 (`make test` checks the
tree's `.rv` files this way, but for the `tests/err` files with syntax
errors, and that `tests/format.in` gives `tests/format.expect`). It accepts what the parser accepts (a file with errors is left
alone). Each file is parsed alone, knowing only its own generics, so its
layout does not depend on the other files given (the generics'
syntactic disambiguation, see Generics; `make test` also checks files
that call other files' generics alone): the parser marks the roles of tokens the layout needs
(`Token::fmt`: unary and pointer operators, the angle brackets of
generics, literal braces and brackets, blocks and `else` in expressions,
function bodies), the formatter rebuilds the statement structure from
the tokens and prints them; comments come from the source between the
tokens, a comment on the line of code stays trailing it (those of
consecutive lines aligned), the others on their own lines; the author's
blank lines stay (one at most, none at a block's start or end), top-level
items over several lines get one around them. The layout:

- 4 spaces per level, `{` on the line of its statement, spaces around
  binary operators and after commas and `;`, none inside brackets or
  after unary operators; literals (numbers, characters, strings) keep
  their spelling.
- A body (`if`, `else`, `while`, `for`, `inline for`) of one statement
  without braces, the condition in parentheses: when the statement is a
  simple one, or a loop or `if` without `else` with such a body, and no
  comment is in its braces; otherwise a block (`if c {`, the parentheses
  dropped where that keeps the condition). When one branch of an `if`
  chain needs a block, all get one; a branch before `else` keeps it when
  it would end in an `if` without `else`. `else { if ... }` becomes
  `else if`. `defer` takes its one statement on its line.
- An `if` giving a value of single expressions stays on one line, a
  function's one-statement body (`fn T f() return x;`) too; a function
  block, struct and union body is over lines, an empty block `{}`.
- Lines over 100 columns break after an operator or comma, continued one
  level deeper (two in the head of a statement that opens a body: `if`,
  `while`, `for`, `switch`, a function's parameters before a block or a
  body below, a `struct` header): of the breaks that fill at least half the line the last
  one of the lowest level (bracket depth, then operator precedence),
  else the last that fits. Literals and enum bodies the source has over
  lines (a line break after the `{` or `[`) keep their lines, items one
  level deeper; others go on one line.
- Statements stay as written: declarator lists are not merged or split,
  a function's block body with one expression does not become STYLE.md's
  `return expr;` one-liner (the tree would change); so does the meaning:
  formatting the tree changed no object code (`-c -O2`, x86-64 and
  arm64) and no diagnostic.

Formatting the formatter's output changes nothing.

## Debug information

`-g` adds DWARF 4 to the executable on every target:

- `.debug_line`: every machine instruction carries the source line of its
  statement (spill code and epilogues inherit it). `gdb` can then break at
  `file.rv:LINE` and step by line, and `addr2line` or `llvm-symbolizer` map
  addresses back to source.
- `.debug_info`: a compile unit with an entry for every emitted function,
  its return type, parameters and local variables. Types are described as
  DWARF base types (integers, floats from the 2-byte `f16` on, `bool`), pointers and arrays.
- `.debug_loc`: where each variable lives over which code range. Variables
  in stack slots (arrays, address-taken scalars) have one location relative
  to the frame base, the CFA; where stack slot coloring shares a slot, it
  holds the variable's value while the variable is live, outside that
  range gdb may show another variable's bytes there. Lowering marks every assignment and loop phi
  of an SSA variable with a debug marker. Markers are not uses, so `-g`
  never changes the generated code: no pass counts them as users or
  instructions, selection gives a marker's value no register of its own
  (it resolves after selection, so the virtual register numbering stays
  the same), and the allocator's positions skip them. The test runner
  compiles every program a second time with `-g` and compares the code.
  A marker of an eliminated value means "optimized out". After register
  allocation a marker resolves to a register, a spill slot, a constant or
  an address. A forward dataflow over the machine blocks carries the
  location until its register is written, follows copies to another
  register, and continues into blocks whose predecessors agree. Caller
  saved registers end before a call, so a caller frame never shows a stale
  value. On 32-bit targets a 64-bit integer is described as two word
  pieces in memory order.
- Inlined code: a `DW_TAG_inlined_subroutine` per inline site, nested as
  the calls were inlined, with the code addresses it covers
  (`.debug_ranges`), the call's file and line, and the callee's parameters
  and variables. It refers to an abstract `DW_TAG_subprogram` of the
  callee, also when the callee is not emitted on its own. gdb shows
  inlined calls as frames of their own, with parameter values.
- `.debug_frame`: a call frame description per function, from the
  prologue and epilogue each target generates (CFA, saved return address
  and callee-saved registers). Every epilogue is wrapped in
  remember/restore state, so backtraces also work after early returns,
  and shrink-wrapped functions switch between the entry and the body
  state where the layout leaves or enters the frame's region.

`make test` verifies the DWARF of `tests/debug.rv` with
`llvm-dwarfdump --verify` on all targets. On a native host, `gdb` must
also stop at a source line, backtrace through rivr frames with the right
parameter values, and print locals and their types: at `-O0` real call
frames, at `-O1` the same frames inlined into `main`.

With `--jit -g`, rivr builds the same ELF image at the run time addresses
in memory and registers it through gdb's JIT interface
(`__jit_debug_register_code`). `gdb --args rivr --jit -g prog.rv` can
then set breakpoints in rivr source (with `set breakpoint pending on`),
step through it, print variables, and backtrace through JIT frames into
the host.

Not described yet: lexical scopes (a shadowing variable of an inner block
appears at function level), and values that only survive in a caller saved
register across a call, which show as optimized out in the caller frame.

## throw and the frame tables

A first `throw` that nothing catches: the program itself prints the
message and a backtrace on stderr, then ends with SIGABRT, independent of
`-g` and of any debugger:

```
throw: deep trouble
  #0 0x40194a leaf+0x1a
  #1 0x40199a shrink+0x4a
  #2 0x4019db early+0x2b
  #3 0x401a24 saver+0x34
  #4 0x401c3c main+0x1dc
```

One line per frame from the function that threw on: the return address
and the function containing it with the offset (inlined functions have no
frame of their own; `tests/throw.rv` calls through a table so none is).

- **The frame table:** the call frame information the backends record for
  `.debug_frame` (`CfiEvent`), in the layout of `.eh_frame` (LSB 5.0,
  "Exception Frames"; DWARF 4, 6.4): a CIE (id 0, version 1, or 3 where
  the return address column does not fit its byte, no augmentation, so
  the FDEs' start addresses are words) and an FDE per emitted function,
  ended by a zero length (a word); the word after it is the address of
  an ELF image with the program's symbols, the JIT's, 0 elsewhere.
  `codegen/dwarf.cc` writes both from one function. The table is the global `__rv_eh_frame` in `.data.rel.ro`,
  built once the code is placed and only where code refers to it
  (`eh_frame()`, so only programs that throw): every FDE's start a word
  relocated against its function. That one form serves every output:
  executables (linked), the JIT (in its memory image), shared objects
  (`R_*_RELATIVE`) and objects (`-c`: plain data with the word
  relocations against the function symbols, `R_X86_64_64` and the like;
  not a section named `.eh_frame` that the system linker merges and
  libgcc or gdb would read, the rivr runtime finds it by its address).
  Harvard targets (AVR) get an empty table: code is no data there. The
  code is the same with and without it, and with `-g`.
- **The start:** `__rv_throw` reads `stack_pointer()` and
  `program_counter()`. `Op::Sp` is a copy of the stack pointer in each
  backend (AArch64 `add xd, sp, #0`, AVR `in` of SPL and SPH); `Op::Pc`
  needs no backend code: before selection it becomes the backend's
  address of a function (`Op::Func`) with a marker, after it that of the
  function itself with `MF_HERE`, and the emitter adds the instruction's
  offset in the function to the addend of each relocation the
  instruction got (SuperH, whose addresses come from literal pools:
  `mova @(0,pc), r0`; IA-64: the bundle of its `movl`). Both are read
  after the message's call, in the body's frame state on every target
  (IA-64's scheduler moves the save of `b0` freely before the first call).
- **The unwinder** (`lib/std/unwind.rv`, rivr): it finds the FDE of
  an address, runs the CIE's initial instructions and the FDE's up to it
  (`DW_CFA_advance_loc` in all forms, `def_cfa`, `def_cfa_register`,
  `def_cfa_offset(_sf)`, `offset(_extended(_sf))`, `restore(_extended)`,
  `undefined`, `same_value`, `register`, `GNU_window_save`, `remember_state`
  by a nested call and `restore_state`; others end the backtrace) and follows two
  rules: the CFA from the stack pointer, the return address saved at an
  offset from it. The caller's stack pointer is the CFA less the CIE's
  entry offset plus a pushed return address (x86, m68k), its address the
  saved one; a return address is looked up at the byte before it (its
  call). IA-64 keeps return addresses in stacked registers, so its
  table describes the register stack instead (columns of gdb's
  numbering): the CFA is `ar.bsp` (351) plus the frame's locals (`sol`
  of its `alloc`, `def_cfa_offset` after it), where the frames of its
  callees start, and `b0` (320) is in the stacked register the prologue
  copied it to (`DW_CFA_register` after that `mov`); the events sit at
  the bundle plus the slot after the instruction, where the scheduler
  placed it. `backtrace` reads `register_stack()` (it is the frame
  above `__rv_throw`'s, whose CFA that is), and per frame the registers
  start `sol` slots below the CFA and the return address is in slot
  `rp - 32`, both counted past the NaT collection words at addresses
  with bits 3 to 8 set (Intel SDM 2, 6.4; Linux's `ia64_rse_skip_regs`);
  that start is the caller's CFA. The memory stack is not needed: rivr
  saves `b0` and `ar.pfs` only in registers. SPARC's frames after their
  `save` have the CFA in `%fp` (30) and the return address in `%i7` (31,
  `DW_CFA_register`) under `DW_CFA_GNU_window_save`: `register_stack()`
  flushes the windows there (V9 `flushw`, V8 Linux's trap 3) and is 0,
  each frame's ins and locals are then in its save area at its stack
  pointer plus the CIE's offset (the bias, 2047 on V9), `%fp` is the
  caller's stack pointer and `%i7 + 8` the return (`ret` is `jmpl
  %i7+8`, past the call's delay slot). The
  backtrace ends at a frame no FDE covers (`_start`, C code). Names come
  from `.symtab` of `/proc/self/exe` (mapped, ELF32 and ELF64, the byte
  order of the machine; qemu-user opens the guest program). In the JIT
  that file is rivr: there the table's last word gives the ELF image of
  the JIT code that `-g` registers with gdb, built also without `-g`
  where the program has a frame table (`JitImage::load` writes its
  address before it protects the data), the same symbols and names as
  the executable's. In a shared library called from C only the
  executable's functions have names. Then `abort()` (`std.sys`): `kill(getpid(), SIGABRT)`
  (`NR_GETPID`, `NR_KILL` in every `lib/sys` table; Alpha's
  `getxpid`), `exit(134)` where that returns (AVR).
- **Per target:** the full backtrace on x86-64, i386, AArch64, RISC-V 64,
  the PowerPCs (32-bit, 64-bit both byte orders), 32-bit ARM, Alpha, MIPS
  (o32 and n64, both byte orders), m68k, SH-4, PA-RISC 1.1, IA-64 and
  SPARC (V8 and V9) (tested by `make test` on x86-64, AArch64, RISC-V 64
  and 32-bit PowerPC, IA-64 on an rx2660, SPARC V9 and V8 on an
  UltraSPARC IIIi, the others run once under qemu; qemu
  keeps IA-64's backing store current, so a missing `flushrs` shows only
  on the hardware); PA-RISC's return pointers have the privilege level in
  their low two bits, cleared (`RA_FLAGS` in lib/sys). The message only on
  AVR. IA-64's table holds the rules at
  every call and after it, what a backtrace reads; a shrink-wrapped save
  of `b0` leaves blocks laid out after it but outside its region with the
  rule too, where `b0` itself still holds the address (no asynchronous
  unwinding yet). Its own unwind format (`.IA_64.unwind`, Intel 245358)
  would have needed a second table layout and a descriptor decoder for
  the same two facts.
  PA-RISC 2.0 runs in narrow mode (`tests/narrow.sh`, the symbol table
  converted to ELF32 entries for the names); its function values are
  descriptors, so `Op::Pc` takes the code address directly.
  i860 follows the generic rules but was not run.
- **Tests:** `tests/throw.rv` throws from a leaf (a frame only on the
  throwing path), through a shrink-wrapped region, past an early return's
  epilogue (remember/restore state) and a function with saved registers;
  the runner checks its exit status 134, its stdout and the frames by
  name in order (`// stderr:` lines, the same in every mode), sets
  `ulimit -c 0` (qemu writes core files), and checks that hello carries
  no frame table. `tests/warn/throw.rv` and `tests/err/throw*.rv` cover
  the diagnostics.
- **Next:** catching: landing pads in the table (an augmentation with a
  personality and language-specific data), deferred statements and
  destructors run while unwinding, typed exceptions (on IA-64 with the
  register of `ar.pfs` in the table); SPARC's windows, names in the JIT.

## Shared objects

`rivr -shared -o libx.so lib.rv` links a shared object with rivr's own
linker (`buildElfShared` in `codegen/elf.cc`). Like an object it exports
the `pub` functions and globals (and `main` if there is one) and needs no
`main`; it has no `_start` and imports nothing (rivr has no `extern`).

- The file: `ET_DYN` linked at address 0. A read-only `PT_LOAD` holds the
  ELF and program headers and the dynamic linker's tables (`.hash`,
  `.dynsym`, `.dynstr`, `.rela.dyn` or `.rel.dyn`), then the code (R+X),
  the read-only data (R), and one writable `PT_LOAD` with the relocated
  read-only data (`.data.rel.ro`) and `.dynamic` first, ending at a page
  boundary and covered by `PT_GNU_RELRO`, then `.data` and `.bss`. Further
  `PT_DYNAMIC`, `PT_GNU_STACK`, no `PT_INTERP`; section headers, `.symtab`
  and with `-g` the DWARF sections at the link-time addresses, which
  gdb relocates by the load address. `.dynamic` lies in the writable
  segment, as GNU ld and ld.lld place it: dynamic linkers may adjust its
  entries in place.
- `.dynamic`: `DT_HASH`, `DT_SYMTAB`, `DT_STRTAB`, `DT_STRSZ`,
  `DT_SYMENT`, `DT_SONAME` (the output's file name, or `--soname NAME`),
  `DT_RELA`/`DT_RELASZ`/`DT_RELAENT`/`DT_RELACOUNT` (`DT_REL`.. on i386 and
  ARM). Never `DT_TEXTREL`. `DT_HASH`, not `DT_GNU_HASH`: it is the System
  V gABI's table, every dynamic linker reads it (glibc, musl, the BSDs,
  old loaders of the older targets), and its lookup cost does not matter
  for libraries of a few hundred symbols; the bucket count is the smallest
  prime not below the number of symbols.
- `.dynsym`: functions as `STT_FUNC`, globals as `STT_OBJECT`, with sizes.
- Binding: rivr code calls the library's functions directly and takes
  their addresses directly, so exported functions are `STV_PROTECTED`
  (gABI: visible, not preemptible). Exported data cannot be bound that
  way. C executables reach a library's data directly (x86-64 also as
  PIE, non-PIC code on all targets), and their linker gives the data a
  copy relocation: the executable's copy, initialized from the library's,
  is the variable from then on, and the library must use it too. Direct
  references inside the library (`-Bsymbolic`, `DF_SYMBOLIC`) would keep
  using the original, which is silently wrong; protected data makes GNU
  ld ("copy relocation against non-copyable protected symbol") and
  ld.lld ("cannot preempt symbol") refuse to link such executables
  (checked with binutils 2.47, LLD 23 and glibc 2.43). So exported data is
  `STV_DEFAULT`, and rivr code reaches it through a word holding its
  address (a GOT entry: `.got.NAME` in `.data.rel.ro`), relocated against
  the symbol (`R_X86_64_64`, `R_AARCH64_ABS64`, ...), which the dynamic
  linker resolves to the executable's copy. The front end makes that
  rewrite in the IR (`indirectExported` in `comp/compile.cc`, before the
  optimizer, which loads the word once per function where it can), so
  every backend gets it. Addresses of exported data in initialized data
  get the same symbolic relocation; nothing else in a library is
  preemptible. Pointer equality of functions: an executable whose
  non-PIC code takes the address of a library function gets a canonical
  PLT entry, which differs from the address the library uses; the
  linkers diagnose it for protected functions (GNU ld on x86-64 refuses
  such a non-PIE executable, glibc 2.43 warns at run time when a RISC-V
  non-PIE executable gave the symbol a PLT address). Decided: exported
  functions stay `STV_PROTECTED`, the cheaper option (direct calls and
  addresses, no GOT loads in the library); the price is that diagnosis,
  so C executables that take the address of a rivr library function
  are linked as PIE.
- Relocations: every address word in data (function tables, pointers to
  data and strings, vtables) is `R_*_RELATIVE` with its link-time address
  as the addend (in the word for REL), sorted first and counted by
  `DT_RELACOUNT`, then the symbolic ones of exported data. Jump tables
  hold offsets from the table and need none.
- Position-independent code: the linker links the code at two addresses
  a page apart and requires the same bytes, so a backend that would put
  an absolute address into an instruction is an internal error, not a
  text relocation. Where a target's normal code uses absolute addresses,
  `Target::pic` (set by `-shared`, or `--pic` for executables and
  objects) selects its PIC sequences; static executables and objects
  without it are unchanged (checked byte for byte against the previous
  compiler on every test program at `-O2`: plain, `-c`, `-g`,
  `--no-feature all`). The schemes, per target:

  | target | addresses in the code | dynamic relocations (data words, exported data) |
  |---|---|---|
  | x86-64 | RIP-relative | `R_X86_64_RELATIVE`, `R_X86_64_64` |
  | i386 (pic) | one PC base per function by `call __x86.get_pc_thunk.REG`; `[base + S - anchor]` operands, `lea` | `R_386_RELATIVE`, `R_386_32` (REL) |
  | AArch64 | `adrp`/`add`, `adrp` and the access at `:lo12:` | `R_AARCH64_RELATIVE`, `R_AARCH64_ABS64` |
  | RISC-V 64 | `auipc`/`addi`, `auipc` and the access at `%pcrel_lo` | `R_RISCV_RELATIVE`, `R_RISCV_64` |
  | ppc64, ppc64be | TOC-relative `addis`/`addi` from r2 (set from r12 at the global entry, `_start`: `bcl 20,31`, `mflr`) | `R_PPC64_RELATIVE`, `R_PPC64_ADDR64` |
  | ppc (pic) | the same: `bcl 20,31`, `mflr`, `addis`/`addi` of S - PC | `R_PPC_RELATIVE`, `R_PPC_ADDR32` |
  | arm | `movw`/`movt` of S - PC, `add r, pc, r` | `R_ARM_RELATIVE`, `R_ARM_ABS32` (REL) |
  | alpha | gp from the PC (`br`, `ldah`/`lda` of `gp - .`), `ldah`/`lda` of S - gp | `R_ALPHA_RELATIVE`, `R_ALPHA_REFQUAD`; 8-byte `.hash` entries |
  | sparc (pic) | `call .+8` (PC into `%o7`), `sethi`/`or` of S - PC, `add` | `R_SPARC_RELATIVE`, `R_SPARC_32` |
  | sparc64 (pic) | `rd %pc`, `sethi`/`or`/`sra` of S - PC, `add` | `R_SPARC_RELATIVE`, `R_SPARC_64` |
  | m68k (pic) | `(bd,PC)`, `(bd,PC,Xn)` operands, `lea (bd,PC),An` | `R_68K_RELATIVE`, `R_68K_32` |
  | sh4 (pic) | literal of S - itself: `mov.l`, `mova` (r0), `add`; calls `jsr @r1` | `R_SH_RELATIVE`, `R_SH_DIR32` |
  | hppa (pic) | `bl .+8` (PC into r), `depi` of the privilege bits, `addil`/`ldo` of S - PC | `R_PARISC_DIR32` without a symbol, `R_PARISC_DIR32` |
  | hppa64 | `mfia`, `addil`/`ldo` of S - PC | `R_PARISC_DIR64` against `__text_seg`, `R_PARISC_DIR64` |
  | i860 (pic) | `call .+8`, `orh`/`adds` of S - r1, `addu r1` | `R_860_RELATIVE`, `R_860_32` |
  | ia64 (pic) | `movl` of S - gp, `add` gp (gp the start of the text) | `R_IA64_REL64LSB`, `R_IA64_DIR64LSB`; `DT_PLTGOT` the gp |
  | mips* (pic) | `$t9` at the entry (the function's address), `lui`/`addiu`/`addu` of S minus it; calls `jalr $t9` | `R_MIPS_REL32` without a symbol, `R_MIPS_REL32` (n64 with `R_MIPS_64` as second type; REL); MIPS GOT |

  i386 follows the psABI's scheme as GCC generates it: a function that
  addresses globals, functions, its jump tables or the x87 constant pool
  has one PC base, an ordinary virtual register (the allocator chooses
  it) set by `call __x86.get_pc_thunk.REG` (`mov REG, [esp]; ret`).
  Addresses are `[base + S - anchor]` memory operands (`MF_PCREL`, also
  with an index register) and `lea`, the anchor being that call's return
  address (`R_386_PC32` with the field's distance from the anchor as
  addend; a jump table's is a constant). The call moves from the entry to
  the nearest common dominator of the uses, then up the dominator tree to
  the latest block of the least loop depth (Click 1995, Global Code
  Motion), so paths without such accesses make none. The machine
  loop-invariant code motion does not replace this pass (measured on the
  `--pic` tests): it only hoists, so the base left at the entry holds a
  register over every loop (`.text` +0.45%, 98 functions with more
  instructions per loop iteration); and with only the sinking kept, its
  cost model for constants leaves the call in 35 loops that call
  functions or lack registers, where it runs each iteration. The thunks follow
  the functions, each once per output; rivr's objects have no COMDAT
  groups, so they are local symbols of each object (GCC's are hidden
  COMDAT functions that a link shares). A spilled base goes to a stack
  slot like other values (decided by measurement, the cheaper one):
  rematerializing it by another thunk call, measured (see PERF.md,
  i386), put calls into SHA-256's inner loop, where a reload is one load. The scheme replaced `call` to the next
  instruction, `pop r`, `lea` at every use. sparc's `call .+8` has no
  matching return either (ppc's `bcl 20,31` is the form return predictors
  exempt); `%l7` as a per-function base would avoid it. The sequences that
  write the return address register (`bcl`, `call .+8`) make a function
  save it: ppc's frame saves LR as for calls, a sparc function with them
  is never a leaf (a leaf keeps its return address in `%o7`).
- Alpha: the dynamic hash table has 8-byte entries on Linux/Alpha (BFD's
  `alpha_elf_size_info`, glibc's `Elf_Symndx` in
  `sysdeps/unix/sysv/linux/alpha/bits/elfclass.h`; the same holds for
  s390x), `Target::hashEnt`. glibc's `R_ALPHA_RELATIVE` adds the load
  address to the word and ignores the addend; rivr writes both. rivr's
  own gp (the start of the text) is computed from the PC at the entry of
  each function that needs it, so callers' gp and `pv` do not matter;
  callers restore their own gp after calls, as the calling standard
  requires.
- PA-RISC: glibc's hppa loader has no RELATIVE type, a relocation by the
  load address is `R_PARISC_DIR32` without a symbol (its
  `elf_machine_rela_relative`, which BFD's `elf32_hppa_reloc_type_class`
  counts in `DT_RELACOUNT`). The loader builds the function descriptors of
  calls from other modules (`R_PARISC_IPLT`) with the defining object's
  `DT_PLTGOT` as their gp, so a library needs one (`Target::dynGp`): the
  start of the text (`LS_GP`), as rivr's code does not use r19 or dp.
  hppa64 has no Linux user space or dynamic linker; its objects follow
  BFD's `elf64-hppa` (the HP-UX runtime): a relocation by the load address
  is `R_PARISC_DIR64` against the local section symbol `__text_seg`
  (`Target::relSegSym`; BFD also has `__data_seg`, for loaders that move
  the data segment apart from the text, which rivr's PC-relative code
  does not allow, so one symbol for all as the gABI keeps the segments'
  distances), no `DT_RELACOUNT`, `DT_PLTGOT` the gp; rivr's own function
  descriptors carry that gp in shared objects (and `--pic` executables).
  rivr's function values on 32-bit PA-RISC stay entry addresses, also in
  data (relocated by the load address, not `R_PARISC_PLABEL32`): C code
  calls them through `$$dyncall` (bit 30 clear), but the address C takes
  of an exported function is the loader's plabel, not equal to rivr's.
- MIPS: the dynamic ABI (SVR4 MIPS ABI supplement, glibc's
  `sysdeps/mips/dl-machine.h`) has a GOT at `DT_PLTGOT` that the loader
  fills itself: two reserved words (the second with GNU's module pointer
  marker), `DT_MIPS_LOCAL_GOTNO` local entries relocated by the load
  address (rivr needs none, 2), then one global entry per dynamic symbol
  from `DT_MIPS_GOTSYM` to `DT_MIPS_SYMTABNO`, which the loader sets to the
  symbol's definition. rivr's `.got.NAME` words of exported data are those
  global entries (`Target::mipsDynamic`: `indirectExported` makes the
  reserved words and one entry per exported datum in order, the data are
  the last dynamic symbols in that order, after the functions), so the
  executable's copies hold for the library too; a symbolic
  `R_MIPS_REL32` of exported data in data needs that entry as well (glibc
  adds the GOT entry). Relative relocations are `R_MIPS_REL32` without a
  symbol (the word plus the load address), after a leading `R_MIPS_NONE`
  as BFD writes it, and without `DT_RELCOUNT`: glibc's MIPS
  `elf_machine_rel_relative` does nothing, it would skip them. Also
  `DT_MIPS_RLD_VERSION` 1, `DT_MIPS_FLAGS` `RHF_NOTPOT`,
  `DT_MIPS_BASE_ADDRESS` 0, `e_flags` with `EF_MIPS_PIC` and
  `EF_MIPS_CPIC` (`Target::elfFlagsShared`); `readelf -A` shows the
  primary GOT as GNU ld's. GNU ld (2.47, T2's mips64 cross binutils)
  links abicalls C objects (`-fPIC`, `-mabicalls -fno-pic`) against the
  libraries with copy relocations and PLT entries; it refuses non-abicalls
  objects (`-mno-abicalls`, as the obj mode compiles them) referring to
  shared data, which ld.lld links. `-c --pic` is refused on MIPS: objects
  would need GOT relocations against `_gp_disp`.
- Targets: `-shared` works for x86-64, i386, AArch64, RISC-V 64, ppc64,
  ppc64be, 32-bit PowerPC, 32-bit ARM, Alpha, sparc, sparc64, m68k,
  SH-4, PA-RISC 1.1, hppa64, i860, IA-64 and MIPS (o32 and n64, both byte
  orders; `Target::elfRelative`). AVR stops with "target 'avr' is
  freestanding, its ABI has no dynamic loader" (`Target::syscallFn`).
  i860's dynamic linker is the port's musl
  (`~/src/i860/doc/musl-port.md`): RELA, `R_860_RELATIVE` and `R_860_32`,
  `DT_HASH` read.
  ppc64be objects are ELFv2 (as rivr's executables and objects,
  `e_flags` 2, functions without descriptors), which a big-endian ELFv2
  system (musl) loads; glibc's big-endian ppc64 is ELFv1.
- Tests (`tests/run.sh`, the `shared` mode of every target that has
  `-shared`): `tests/shared/lib.rv` as a shared object must parse in
  `readelf -W -h -l -d -r --dyn-syms` (binutils', which knows every
  target's relocation types; else llvm-readelf) without warnings, have no
  `TEXTREL`, relocations by the load address with their count, the same
  code with `-g` and valid DWARF. The C program `tests/shared/main.c`
  calls its functions, writes and reads its data (the executable's copy
  relocations, pointer identity of `&counter` in C and rivr), calls
  through function tables in the library, a jump table, float constants;
  it is linked with the library (`cc main.c -L. -lshared
  -Wl,-rpath,...`, as non-PIE and PIE) and, with `-DDL`, loads it by
  `dlopen`/`dlsym`. x86-64 runs natively (with a gdb check: a breakpoint
  in the library, the backtrace into C, the executable's copy of the
  data), i386 natively with `cc -m32`, AArch64, RISC-V 64 and 32-bit ARM
  under qemu with T2's cross toolchains and their sysroots (`$T2`, `qemu
  -L`). The other targets have no C library here: the freestanding
  `tests/shared/link.c` (calls, copy relocations of the library's data)
  is compiled by the objects' C compiler and linked against the library
  by the objects' linker (`shared_ld`: ld.lld, GNU ld for sparc in
  `$SPARC32_LD`, also for sparc64 when set, Alpha's in `$ALPHA_LD`,
  m68k's in `$M68K_CROSS`, SH-4's in `$SH4_LD` with `$SH4_CC`,
  PA-RISC's in `$HPPA_CROSS` and `$HPPA64_CROSS`, the i860 port's in
  `$I860_CROSS`), which reads its dynamic symbols, hash table and dynamic
  section. `--pic` executables of the targets where it differs (i386,
  ppc, sparc, sparc64, m68k, sh4, hppa, i860, ia64, MIPS) run in the `pic` mode
  like the plain programs, which checks the PIC sequences themselves.
- Untested: the libraries of ppc, ppc64, ppc64be, Alpha, sparc, sparc64,
  m68k, SH-4, PA-RISC, hppa64, i860, IA-64 and MIPS were never loaded by
  a dynamic linker here (no C library for them is at hand). What is
  checked: every test program links with `-shared` (the two-address PIC
  check) at `-O0`, `-O2` and `-O3`; the test library parses in binutils'
  readelf (`readelf -A` for the MIPS GOT); C callers link against it with
  copy relocations and PLT entries: ld.lld (ppc, ppc64, ppc64be, MIPS,
  sparc64 with `-fPIC`), GNU ld 2.47 for sparc, sparc64, Alpha, m68k,
  PA-RISC (gcc 16.2 callers, built for this from T2's sources) and for
  IA-64 and MIPS (T2's cross toolchains), the i860 port's ld; SH-4 and
  hppa64 (no C compiler built) with a few lines of assembly calling
  `apply` and reading `counter`. What the loaders do follows from reading
  their sources (glibc 2.44's `dl-machine.h` per target, the i860 port's
  musl, BFD's `elf64-hppa.c` for hppa64), not from runs: the relocation
  types and their addends, Alpha's hash entries, the hppa and IA-64
  descriptors' gp from `DT_PLTGOT`, the MIPS GOT and its symbol order.
  Pointer equality of exported functions between C and rivr also differs
  on IA-64 and PA-RISC (the loader's official descriptors and plabels
  against rivr's own).

## Core language v0

Declarations are C-like, with the type first. STYLE.md is the style guide
for rivr source (layout, declarations, names, comments).

```
fn isize fib(isize n) {
    if (n < 2)
        return n;
    fib(n - 1) + fib(n - 2)
}

fn isize main() {
    [16]u8 buf;  // zero-initialized stack array
    const *u8 p = &buf[0];
    isize i = 0;
    while i < 10 {
        p[i] = (i as u8) + '0';
        i += 1;
    }
    syscall(64, 1, p, 10);  // write(1, buf, 10) on rv64 and arm64
    fib(10)
}
```

- **Functions:** `fn type name(type a, type b) { ... }`. If the name follows
  `fn` directly, as in `fn main()`, the function returns nothing (`main`
  then exits with 0). The body
  may be a single statement: `fn i64 sq(i64 x) return x * x;`.
  `inline fn` asks `-O1` to inline the function's calls whatever its size
  (except recursive ones).
- **main:** `fn main()`, `fn isize main()` or the same with
  `(isize argc, **u8 argv)` (exactly these types; the names are free),
  returning nothing or an `isize`, the exit status (the kernel keeps its
  low 8 bits), the word like `argc`. `argv` holds `argc` pointers to the
  NUL-terminated arguments, `argv[0]` the program's name, and a null
  after them. `argc` is `isize`, signed like C's `int`: the word the
  kernel stores below `argv`. There is no `envp` (it follows `argv`'s
  null). The parameters cost nothing when `main` has none: only a `main`
  with them gets the two or three instructions in `_start` that fetch
  them (see "Process start"); on a freestanding target (avr) they are an
  error, there is no command line. The JIT passes the arguments after
  `--`, `argv[0]` the source file of `main`
  (`rivr --jit prog.rv -- a b`).
- **Types:** `i8` to `i64`, `u8` to `u64`, `isize` and `usize`, `f16`, `f32`, `f64`, `bool`, pointers `*T`,
  fixed arrays `[N]T` (`N` a positive integer constant expression,
  `[SIZE * 2]u8`, `[countof(tab)]u8`, also a local `const`; nested ones in indexing order like Go and Zig: `[3][4]f64 m`
  is indexed `m[i][j]` with `i < 3`, `j < 4`, `countof(m)` is 3, `countof(m[0])` 4; `*[4]i32` points to an array,
  `[4]*i32` holds pointers), structs and unions. `f128` is reserved and reported as not
  supported yet.
- **f16:** IEEE 754-2019 binary16 as C's `_Float16`: every operation is
  rounded once to `f16` (nearest even; subnormals from 2^-24, infinity
  from 65520 on). Literals take it from their context (a decimal through
  `double` that lands on an `f16` midpoint is rounded down or up again by
  the side the decimal lies on), constants fold bit-exactly, `as`
  converts to and from the integers and the other floats (`f64` to `f16`
  rounded once), `printf` prints it as `f64`, `sqrt`, `abs`, `min` and
  `max` take it (`fma` not yet), and its DWARF base type is a 2-byte
  float. Arguments and results pass as their bits in an integer register
  (not yet the C ABI's float registers). See the generic expansion below
  for the targets without `f16` instructions. `tests/f16.rv`.
- **isize and usize:** signed and unsigned integers of the target's
  pointer width (64 bits, 32 on 32-bit targets, 16 on AVR), for sizes,
  loop counters, indices and addresses: a pointer converts with `as` to
  and from them on every target (otherwise only to the fixed-width
  integer of its size). They are
  types of their own, as in Rust and Zig: `usize` and `u64` mix only
  through `as` even where both have 64 bits, so code that assumes a width
  fails to compile on every target, not only on the others. Arithmetic
  wraps at their width; debug information names them.
- **Builtins:** `sqrt(x)` (also of `f16`) and `fma(a, b, c)` of `f32`/`f64` (correctly
  rounded; `fma` rounds `a * b + c` once), `abs(x)`, `min(a, b)` and
  `max(a, b)` of integers and floats; the operands share one type (a
  literal takes the others'), which is the result's. Float `min`/`max`
  are `a < b ? a : b` and `a > b ? a : b` (so the second operand where
  they compare unordered or equal), integer `abs` of the minimum wraps,
  `abs` of a float clears its sign. `clz(x)` of an integer counts its
  leading zero bits in the type's width (the width for 0), in the type of
  `x`. `fround(x, mode)` rounds an `f32`/`f64` to an integral value of its
  type (IEEE 754 roundToIntegral: NaN, infinities and the sign of zero
  kept, no inexact flag), the mode a constant: 0 toward zero, 1 down, 2
  up, 3 to nearest with halves away from zero, 4 to nearest even. A
  function of the same name the program defines comes first. In the
  IR: `FSqrt`, `FAbs`, `FMin`, `FMax`, `FMA`, `FRound` (imm the mode,
  `FRoundMode`), `Clz` (imm the width, the bits
  above it ignored; a pair on 32-bit targets, the high word's count plus
  the low word's where the high word is 0); integers by `Select`. Targets
  without `Clz` (feature `clz`: Alpha's CIX `ctlz`, SPARC's VIS 3, x86's
  `lzcnt` or `bsr`) get a branch-free binary search of shifts and compares.
- **build_error:** `build_error(x, "message")` reports the message as an
  error where the integer `x` is a constant after the optimizations and
  the call is in code that runs (Linux's `BUILD_BUG_ON`, Rust's
  `build_error!`, GCC's `error` attribute), at the outermost call it was
  inlined from with a note where it is; otherwise it does nothing. In the
  IR one `BuildError` op, checked and removed before the generic
  expansion. So a library checks its use where it folds: `printf` with a
  literal format at `-O2`.
- **bitcast:** `bitcast(x)` reinterprets the bits of an integer or float
  as the number type of the same size its context expects (`u64 u =
  bitcast(d);`, `f32 f = bitcast(w);`, arguments, results, constant
  initializers); a literal operand is the unsigned integer or float of
  that size, and without a context type it is an error (`bitcast(x) as u64`
  is one). In the IR it is one `Bitcast` op: a register move where the
  target declares `fmove` (`movq`/`movd`, `fmov`, `fmv`, POWER8 `mtvsrd`
  and `mfvsrd`, singles through `xscvspdpn`/`xscvdpspn`), else through a
  stack slot (32-bit PowerPC, `soft`, 64-bit PowerPC before POWER8);
  constants fold. Without `fmove` 64-bit PowerPC also loads float
  constants from memory and moves the values of int and float
  conversions through a stack slot.
- **Unwinder start:** `stack_pointer()` and `program_counter()` (`usize`)
  are the stack pointer and an address of the code of the function they
  are in, in the same frame state (`Op::Sp`, `Op::Pc`); `eh_frame()`
  (`*u8`) is the program's frame table; `register_stack()` (`usize`) is
  on IA-64 `ar.bsp` of its function's register stack frame after
  `flushrs` (`Op::Bsp`; such a function is never inlined, it keeps the
  frame), 0 on targets without a register stack (`Target::regStack`).
  `std.unwind` starts its backtrace from them (see "throw and the frame
  tables").
- **null:** `null` is the zero pointer of the pointer or function type its
  context expects (`*Node n = null;`, `p != null`, `null == p`, `if c {
  p } else { null }`, arguments, constant initializers); without such a
  context it is an error.
- **Variables:** `type name = expr;`. Variables and parameters are mutable by
  default; `const` makes them immutable and requires an initializer. A
  local `const` scalar with a constant initializer is a named constant
  like a global one, scoped as other locals: `const isize N = sizeof(key)
  / 2; [N]u8 half;` (from `sizeof`/`countof` of locals, parameters'
  array types and globals too); its uses fold to the value, so the code is
  that of the literal. An array length naming a variable or a `const`
  whose initializer is not constant is an error that says which.
- **Declarator lists:** `isize n, total;` without an initializer declares
  every name with the type, zeroed, for locals, globals (`pub` exports all
  of them) and struct fields (`struct Sink { isize cap, n, total; }`,
  `private` makes all private). Unlike C the type is not split: `*u8 p,
  q;` declares two pointers, `[4]u8 a, b;` two arrays. Each name may have
  its own initializer (`isize i = 2, j = 4;`, `isize i = 2, j;`, for
  globals constant ones), the earlier names in scope of the later ones; a
  `const` list needs one per name, an `auto` list deduces each name's type
  from its own. When only the last name has one, `i64 q, r = x;`, it is
  the "Several results" form if `x` is a call giving several results
  (`i64 q, r = divmod(7, 2);`, decided by sema), else a list that
  initializes the last name only (as in C; for globals always). Errors:
  `const` and `auto` lists without initializers, names of several types
  without a call (`i64 a, i32 b;`, `i64 a = 1, i32 b = 2;`). The parser
  splits a list into single declarations (sema the call case).
- **Type inference:** `auto name = expr;` takes the initializer's type.
  Variables declared without an initializer start at zero. Untyped integer
  literals take the type of their context.
- **Declaration or expression:** a statement is parsed as a declaration when
  it starts with a type followed by a name and then `=`, `;`, `,` or `(`. So
  `*u8 q = p;` declares `q`, while `*q = 1;` assigns through the pointer.
- **Statements:** `if` / `else if` / `else`, `while`, `for`, `switch`, `break`,
  `continue`, `return`, and assignment including compound forms (`+=` ...
  `>>=`).
- **for:** `for (isize i = 0; i < n; i += 1) body` as in C: the init is a
  declaration (local to the loop), an assignment or an expression, the
  step an assignment or expression, each part optional (no condition is
  `true`); `continue` runs the step. It is a `while` with a step, so it
  optimizes like one.
- **Labels:** `rows: while ...` (or `for`) names a loop; `break rows;` leaves it and
  `continue rows;` starts its next iteration from inside nested loops and
  switches. A label must name an enclosing loop and differ from the labels
  of the loops around it.
- **defer:** `defer stmt;` (or a block) runs when its block is left: at
  its end, by `return` (after the result is taken), `break` or `continue`
  (before a `for` loop's step), the last deferred first, like Zig's. It
  may not `return`, nor `break` or `continue` past its own loops. It is a
  core primitive: lowering places the statement on each way out, and
  destructors desugar to it.
- **throw:** `throw msg;` with a C string (`*u8`, `throw "std.regex: out
  of memory";`) ends the program: nothing catches it yet, and deferred
  statements and destructors do not run. The program prints `throw: `,
  the message and a backtrace on stderr and ends as C++'s
  `std::terminate` does, with SIGABRT (see "throw and the frame tables").
  An overlay: sema makes it a call of the runtime's `__rv_throw(msg)`
  (`std.unwind`, imported by `std.rv`; without it an error), lowering
  ends the block with a `Ret` marked `RET_NEVER`. Code after it draws the
  unreachable-code warning as after `return`; the path to it is cold (the
  block placement's unreachable heuristic, 1/2^20), its call is never
  inlined, and an inlined callee keeps its `RET_NEVER` returns.
- **Switch:** `switch x { case 1, 2: stmts  case '0'..'9': stmts  case Color.Red: stmts
  default: stmts }` on integers, enums, bools and strings (`*u8` and `std.string`'s `Str`).
  Labels are constant expressions, inclusive ranges `lo..hi` (checked for `lo <= hi` and
  overlaps) or string literals, each value at most once; string switches lower inline
  (length or first-byte dispatch plus byte compares, no runtime dependency).
  There is no fallthrough: a case runs its statements, in a scope of their
  own, and the switch ends; `break` leaves a switch statement early, `continue`
  goes to the enclosing loop, running the deferred statements of the
  scopes it leaves (also those of the loop body). `switch` is also an expression
  whose arms yield the value of their last expression (or diverge); a valued
  `switch` must be exhaustive (`default:` or all variants of a plain `enum` or `bool`).
- **Bodies:** the bodies of `if`, `else`, `while` and functions are a block
  or a single statement. A single statement gets its own scope.
- **Structs:** `struct Node { i64 key; [4]u8 tag; *Node next; }` at the
  top level, fields declared type first (a list of one type, `i64 x, y;`).
  The layout is C's (every field at
  its natural alignment, the size a multiple of the largest), so pointers
  to structs pass to and from C (the `obj` tests check it on every
  target). `n.key` reads a field, also through pointers (`p.next.key`, no
  `->`). Struct variables start zeroed like arrays; initialization and
  assignment copy the whole struct. Structs pass to and return from
  functions by value (`fn V add(V p, V q)`, `make().x`), as copies, in the
  target's C calling convention, so C calls them too (the `obj` tests
  check every class of aggregate on every target against clang). Debug
  information describes structs with their members.
- **Member functions** (C++-like classes on `struct`, an overlay the
  checker resolves into the core language):

  ```
  struct Counter {
      private i64 n;  // only for its member functions
      Counter(i64 start) {
          n = start;
      }  // constructors
      Counter() {
          n = 7;
      }
      ~Counter() {
          total += n;
      }  // destructor
      fn add(i64 k) {
          n += k;
      }  // methods, implicit 'this'
      fn i64 get() {
          n
      }
      static fn i64 twice(i64 x) {
          x * 2
      }
  }
  Counter c(5);
  c.add(1);
  Counter.twice(c.get());
  ```

  A member function is a function named `Counter.add` with a first
  parameter `this` (`*Counter`); `x.add(1)` calls it with `&x` (or the
  pointer `x`), inside member functions fields and member functions are
  found by their names first (`n`, `add(1)`, or `this.n`). `T x(args);`
  calls the matching constructor, `T x;` the one without arguments
  (structs with constructors are always constructed), and `T(args)` /
  `T<U>(args)` constructs a value directly in an expression (in place into a
  destination slot when initializing a local or passing/returning a struct;
  otherwise in a temporary slot whose destructor runs at the end of the
  enclosing full expression); member functions may also be called on
  temporary struct values (`names.view().slice(a, b)`). A destructor runs
  when the variable's block is left, as a `defer` placed after the
  declaration, so on every way out, the last constructed first. Fields of
  types with constructors are constructed by their constructor without
  arguments before each constructor's body (an implicit constructor if the
  struct has none), fields with destructors destroyed after the
  destructor's body, last first. Members are public; `private` ones are
  used only by the struct's member functions (as C++'s private), for
  now. A
  struct with a destructor (its own or of a field) cannot be copied: not
  initialized from or assigned another value, nor passed or returned by
  value (pass a pointer). Not yet: arrays and globals of such types.
  After inlining objects cost nothing: a local used through its member
  functions is promoted to registers like any struct.
- **Inheritance and virtual member functions** (single inheritance, C++
  syntax):

  ```
  struct Shape {
      i64 id;
      Shape(i64 i) {
          id = i;
      }
      virtual fn i64 area() {
          0
      }
  }

  struct Square : Shape {
      i64 s;
      Square(i64 len) : Shape(4) {
          s = len;
      }
      fn i64 area() {
          s * s
      }  // overrides: the same name
  }
  *Shape p = &q;
  p.area();  // Square.area
  ```

  The base is a hidden first field, so a derived struct has its base's
  fields and member functions at the same offsets and a `*Square` is a
  `*Shape` (an implicit conversion of pointers, no adjustment). A
  constructor runs the base's first (`: Shape(args)`, else the one
  without arguments), then sets the vtable, constructs the members and
  runs its body; the destructor's body runs before the members' and the
  base's destructors. A member function with the name of a base's virtual
  one overrides it (the same signature, else an error); a field may not
  hide a base's field, private members stay the base's. The first
  polymorphic struct of a chain gets a hidden vtable pointer, each
  polymorphic struct a read-only table of its virtual member functions
  (the base's entries first); a call through a pointer (or `this`) loads
  the entry and calls it, a call on an object of known struct calls
  directly, and `Shape.area()` in a derived member function calls the
  base's. All of it desugars to core fields, globals of function
  addresses, loads and indirect calls; the optimizer forwards the vtable
  pointer a constructor stored and folds a load of a function's address
  from relocated read-only data, so a virtual call on an object whose
  struct is known becomes a direct call.
- **Unions:** `union Bits { f64 d; u64 u; [2]u32 w; }` declares fields
  that share their storage, all at offset 0, as in C: the size is the
  largest field's, rounded up to the largest alignment. Reading another
  field than the one written reinterprets the bytes. Unions are aggregates
  like structs: fields, nesting, copies, parameters and results by value
  in the C calling convention (the `obj` tests check unions against
  clang), and `DW_TAG_union_type` in debug information.
- **Aliasing rule** (C's effective types, `-fstrict-aliasing`, on from
  `-O2`; `-fno-strict-aliasing` turns it off): a scalar access (load or
  store of an lvalue) has the class of its type, integers (enums, `bool`
  excepted) of each width one class regardless of sign (`i32` with `u32`,
  `isize` with the same-width fixed one), pointers the class of the
  integers of their width, floats one class per width. Accesses of
  different classes never overlap, so storing through `*f64` keeps a
  value loaded through `*i64`. Byte accesses (`u8`, `i8`, `bool`) may
  overlap anything, as do accesses through a union's member (also within
  its fields and elements) and struct copies of parts that are not one
  scalar field. Struct fields are accesses of their own types. A pointer
  cast (`p as *u32`) changes the class of the accesses through it, as in
  C: reading an object written as `u64` through `*u32` is outside the rule
  (use bytes, a union or `bitcast`). The addresses come first: accesses
  of one stack slot or global at known offsets overlap where their bytes
  do, whatever their types.
- **Generics** (proof of concept; instances made by the checker):

  ```
  struct Pair<T> { T a; T b; }
  fn T larger<T>(T a, T b) { if a > b { a } else b }
  struct Stack<T> { [8]T items; i64 n; fn push(T x) { ... } }

  Pair<i64> p;  Pair<Pair<*u8>> q;  Stack<f64> s;  s.push(1.5);
  larger<f64>(2.5, x);  Stack<u16>.capacity();  fn i64(i64, i64) f = larger<i64>;
  larger(x, 5);  first(p);  apply(square, 12);  // inferred: i32, u16, (i32, i64)
  ```

  A top-level struct, union or function with type parameters after its
  name is a generic. The names of generics are collected from every file
  before parsing, so a generic's name followed by `<` starts type
  arguments (`>>` and `>>>` close nested lists). The parser checks a
  generic's syntax once and keeps its tokens. The checker resolves a
  use's type arguments where the use is, and each generic gets one
  instance per argument types: its declaration parsed again with the
  parameters bound to those types (monomorphization, as C++ templates
  and Rust generics), checked in the generic's file (its private
  helpers) and named by them, `Pair<i64>` in messages, debug information
  and symbols. Equal types are one instance however they are written
  (`[4]u8`, `[2 * 2]u8`, `[FOUR]u8`), and a private type of the
  using file is a valid argument. In an instance the bare name is the
  instance (constructors, `*Node<T> next`, recursion). Instances are no
  module-level names: their functions are local symbols, so objects with
  the same instance link. Errors in an instance are followed by a note
  where it was first used, and its warnings come from the generic's first
  instance only. Instances within instances stop at 64 levels.
  A call of a generic function without type arguments infers them
  (template argument deduction, C++ [temp.deduct.call]): each parameter's
  declared type is matched against its argument's type, through pointers,
  arrays, `volatile`, function types and instances of generic structs
  (`*Node<T>` with a `*Node<i16>` gives `T = i16`). The arguments that take
  their type from the context (untyped literals, `null`, array and struct
  literals) come after the others and only fill parameters still open, literals by
  their default type (`larger(x, 5)` with an `i32` `x` is `larger<i32>`);
  each argument is checked once. Two arguments that give a parameter
  different types are an error, as is a parameter no argument gives. A
  generic function of a builtin's name (`max`) comes before the builtin.
  A generic function without a result is `fn show<T>(T x)`. A declaration
  of a generic is unused (`-Wunused-variable`) when it is in every
  instance. Type arguments are decided by syntax, not by the names the
  other files declare: in a type, `<` after a name starts them when they
  close with `>` (`Vec<Range> sel;`, `sizeof(Box<Pair<u16>>)`); in an
  expression, and in the type of an `as`, only when a token follows that
  continues no comparison (`( ) [ ] } : ; , . == != & | ^ && ||`, C#'s
  rule, ECMA-334 "Grammar ambiguities"), so a variable compares (`if
  first < 0`). As comparisons do not chain, `hash<i64>(p, n)` can only be
  a generic call, whether or not `hash` is known; only several arguments
  before an operand (`(`, `[`, `&`) in a list of values,
  `f(a < b, c > (d))`, also read as two comparisons: there a name declared
  generic in the files compiled together takes the type arguments, others
  compare. A generic struct's name followed by `<` always starts them. An
  unknown generic (its module not given) or a name that is not generic is
  reported as such, not as a chained comparison. For now there are no
  generic member functions or enums and no constraints (traits).
- **Variadic generics** (an overlay on the generics, no C `va_list`):

  ```
  fn i64 sum<>(i64 base, ...xs) {
      i64 s = base;
      inline for (auto a : xs) {
          inline switch a {
          case i8, i16, i32, i64, isize:
              s += a as i64;
          case f32, f64:
              s += a as i64;
          case *u8:
              s += strlen(a);
          case *_:
              s += 1000;  // any other pointer
          default:
              continue;  // the next element
          }
      }
      s
  }
  sum(1, 2.5, "abc", &x);
  sum(7);
  sum<i32, f64>(1, k, 2.0);
  fn i64 twice<>(...xs) {
      sum(0, ...xs) * 2
  }
  ```

  `<>` marks a variadic generic, its last parameter `...name` (any name)
  is the pack: it takes the call's remaining arguments, whose types the
  call deduces like those of other generics (an untyped literal by its
  default type, `i64` or `f64`; `null`, array and struct literals have
  none). There is one instance per argument types, named by them (`sum<f64, *u8, *i32>`
  in messages, debug information and symbols), in which the pack's
  elements are plain parameters `xs.0`, `xs.1`, ..., so every target's own
  calling convention passes them. An empty pack is allowed; explicit
  arguments name the parameters' types, then the pack's (`sum<i32, f64>`,
  `sum<>`). Type parameters may come before the pack (`fn T total<T>(T
  first, ...rest)`). A `...` parameter of a function that is no generic,
  or not last, is an error. The pack is no value: it is used by `inline
  for` and passed on to another call as `...xs` among its arguments (its
  elements in order). In the instance the bare name is deduced again, not
  bound to the instance.
- **inline for:** `inline for ([const] auto a : xs) body` copies body once
  per element of the pack (at parsing, from the generic's tokens), each a
  block that declares `a` as that element, of its type; there is no loop
  at run time. `continue` goes to the next element, `break` past the last;
  a label (`elems: inline for ...`) names it for nested loops.
- **inline switch:** `inline switch x { case T, U: stmts ... default:
  stmts }` dispatches at compile time on the type of `x` (which is not
  evaluated): the first case naming its type, or a pattern of it (`_` is
  any type, `*_` any pointer), else `default`, replaces the statement; the
  other cases are only parsed (Go's type switch, C++17's `if constexpr`).
  Without a match and a `default` it is an error. It is no target of
  `break`, which leaves the enclosing loop or `inline for`.
- **Formatted output** (`lib/std.rv`, in rivr on the variadic
  generics): `printf(fmt, ...)` to stdout, `fprintf(fd, fmt, ...)` and
  `snprintf(buf, n, fmt, ...)` (the formatted length; `buf` holds what fits
  and a 0). C's conversions `%d %i %u %x %X %o %c %s %p %f %e %g` (and
  `%F %E %G`) and `%%`, the flags `-`, `0`, `+` and space, width and
  precision, `*` taking either from the arguments (a negative width is
  left-justified, a negative precision none). There are no length
  modifiers (an error): the argument's type gives the size, so `%d` of an
  `i8` is its value, `%x` and `%u` of a signed one its bits in its width
  (`%x` of an `i32` -1 is `ffffffff`), `%c` an integer's low byte, `%s` a
  `*u8`, `%p` any pointer (`0x` and hex, a null pointer `0x0` where glibc
  prints `(nil)`). Floats: `%f` is the integer part and the fraction
  scaled by 10^p (the method of the former `print_f64`), `%e` and `%g` the
  17 significant digits scaled by powers of ten in steps of exact ones
  (10^22 at most) whose errors fma carries along (double-double, Dekker
  1971); both round the exact value to nearest, ties to even, as C does:
  40000 random values match glibc in each of `%f %.3f %.0f %e %.12e %g
  %.15g %.1g %10.4f %-12.2e %+.5g`, and over the whole exponent range in
  `%e %.16e %g %.17g %.3G %E`, and `%f %.2f %.0f` from 1 to 1.7e308. `%f`
  of values from 2^64 on (integers) prints the integer exactly by dividing
  its words (1024 bits at most) by 10^9. They differ in that more than 17
  decimals are zeros (glibc the binary value's) and NaN has no sign. No tables
  (Ryu's) are needed. printf (fprintf to fd 1) collects a call's output in
  a `Sink` and a buffer of 256 bytes (8-byte aligned), both locals of the
  inlined call, on the stack, so it is reentrant: each call starts empty
  and writes its output at once at its end (or when full), so the output
  stays in order with `put`, `putc` and `print`, which write directly.
  snprintf sets up a local `Sink` (a struct literal) on the string. A
  `Sink` (`pub struct`, plain data) is where output goes, a buffer written
  to a file descriptor, (`fd < 0`) a string or (`GrowSink`, see "Formatting
  into strings") a buffer that grows. A conversion that does not fit its
  argument, a missing or extra argument and a length modifier are
  compile-time errors where the format is a literal and folds (`-O2`,
  `build_error` at the call), else they print `%!d` (the conversion),
  `%!d(MISSING)`, `%!(EXTRA)` and `%!(NOVERB)` (Go's convention). The
  generics are `inline`: a call with a literal format has its parsing
  folded away by the optimizer (complete unrolling by evaluation of the
  scanning loops over the constant string, see the optimizer), leaving
  stores of the literal text, combined into wide stores (behind a check of
  the room left, a cold out-of-line call that flushes and copies the text
  when it is full), and calls of the
  small formatters (`Sink.int_`, `Sink.str`, `Sink.float_`, out of line),
  so only those of the printed kinds are linked (no float code without a
  float). At `-O1` the parsing folds too, longer literal text is copied by
  a loop; at `-O0` the instance parses its format at run time. On the
  16-bit avr the folding is not complete yet (the format is parsed at run
  time, without the compile-time checks; `tests/err/printf.rv` is not run
  there), and its tests whose code passes 64 KB are left out under qemu
  (their formats lie in the data image above it, see the AVR backend). The former
  helpers are gone, every test prints with printf: `println(x)` is
  `printf("%d\n", x)`, `print_i64` `%d`, `print_u64` `%u`, `print_f64` and
  `print_f32` `%f`, `printf_ln(x)` `printf("%f\n", x)` (a following
  `putc(' ')` or `putc('\n')` joins the format); `print_hex` of
  `lib/testing.rv` prints `%02x` per byte. The outputs stay byte for byte
  but one: `print_f64` printed `big` from 2^64 on, `%f` the number
  (`tests/float32.expect`); its rounding (half up, from the scaled
  fraction) differs from `%f`'s exact one only where no test prints. A u64
  literal beyond `i64` needs its type, `printf<u64>("%u\n", 0xffff_ffff_ffff_ffff
  / 3)`, as a literal in a pack takes its default type. Each printf of a
  literal format costs code at its call (the reset of `n`, the call of
  `Sink.int_`, the text's store behind its room check, the write), where
  `println(x)` was a call; the test programs' code grows from 462 to 740 KB
  (x86-64; AArch64 443 to 669 KB, RISC-V 64 344 to 546 KB), with about
  1.5 KB of formatters per program that prints an integer. A static sink
  once replaced the `Sink` set up at each call (its stores, three after dead
  store elimination). Its buffer and size were constants (`outbuf`,
  `OUTCAP`), and printf and fprintf tell `format` so (`fixed`): the text
  goes to `outbuf` plus `n` and its room check compares with 256, without
  loading the sink's `buf` and `cap`. After the reset of `n`, text before
  the first conversion has no check where it fits (up to 256 bytes;
  longer text takes the cold path), as with a local sink, whose `n` and
  `cap` the optimizer knew; later text keeps its check (`n` is not known
  after a formatter). The cold path, `Sink.spill`, flushes and copies the
  text itself and does not return into the stores, so they use the `n`
  of the check. Per call (`.text` at `-O2`, (21 calls - 1) / 20; AArch64
  in parentheses without its alignment padding), master's local sink to
  the static one:

  | format | x86-64 | AArch64 | RISC-V 64 | IA-64 |
  |---|---|---|---|---|
  | `"%d\n"` | 234 → 156 | 188 → 152 (173 → 145) | 177 → 149 | 384 → 304 |
  | `"x=%d\n"` | 243 → 165 | 188 → 186 (185 → 161) | 193 → 169 | 400 → 320 |
  | `"a=%d b=%d\n"` | 383 → 287 | 346 → 304 (300 → 284) | 326 → 298 | 672 → 544 |

  fprintf and snprintf gain from the cold path as well (`fprintf(2,
  "x=%d\n", x)` x86-64 243 → 219, AArch64 188 → 180, RISC-V 64 193 → 177,
  IA-64 400 → 352). The test programs' code (`.text` of 128 programs at
  `-O2`) shrinks by 5.5% on x86-64 (872104 to 823724 bytes), 3.2% on
  AArch64, 3.5% on RISC-V 64 and 4.5% on IA-64; a local sink with the same
  text code shrinks it by 2.1%, 2.5%, 2.9% and 3.7%. AArch64 pads each
  target of a backward branch to 32 bytes as a loop's start, also the
  return of a cold path placed after the function's code. For reentrancy
  (threads, formatters that print) the sink and its buffer are locals of
  each call again: `fixed` still makes the room check a constant 256
  (also after a formatter), the text goes to the sink's `buf` plus `n`,
  before the first conversion the buffer's stack address (aligned, wide
  stores at constant offsets from `sp`); each call stores the sink's
  `cap`, `total`, `fd` and `buf` and zeroes its buffer (a declared local
  starts at zero: a loop of 32 word stores, rivr has no uninitialized
  locals). Lowering tests such a loop (any zeroing beyond 64 bytes) at
  its end, it runs at least once: no guard, which alone shrinks the test
  programs' `.text` by 0.4% (x86-64), 0.5% (AArch64) and 0.3% (RISC-V
  64). The sink is declared first, so x86-64's frame (slots in their
  order) reaches its fields with 8-bit displacements. Per call, the static
  sink to the local one:

  | format | x86-64 | AArch64 | RISC-V 64 |
  |---|---|---|---|
  | `"%d\n"` | 156 → 216 | 144 → 199 | 148 → 176 |
  | `"x=%d\n"` | 165 → 235 | 160 → 199 | 168 → 192 |
  | `"a=%d b=%d\n"` | 286 → 324 | 276 → 284 | 298 → 303 |
  | `fprintf(2, "x=%d\n", x)` | 189 → 235 | 168 → 199 | 176 → 192 |

  The test programs' `.text` at `-O2` grows by 5.0% (x86-64), 2.1%
  (AArch64) and 1.5% (RISC-V 64); a function that prints has 256 bytes
  more frame (its calls' buffers share one slot, see stack slot coloring),
  also on the avr (8 KB of SRAM), whose tests all run with it.
- **Formatting into strings** (`std.fmt`, `lib/std/fmt.rv`, on
  `std.string`; added by the programs that use it, as `std.string`):
  `fmt(&s, fmt, ...)` appends printf's output to the `String` `s`, with
  printf's engine: the same `format`, formatters, compile-time checks (their
  messages say `printf:`) and folding of literal formats; `s.clear()` first
  replaces the contents. The language cannot return a `String` (no move
  semantics), hence the out-parameter and one function rather than a
  family. The `Sink` gained a third destination, `GrowSink` (`fd` -2, a
  derived struct with a function value `more`): `fmt` puts a `StrSink`
  (`GrowSink` plus the `String`) on the room after the String's bytes
  (`buf`, `n`, `cap` from `c()`, `len()`, `capacity()`); literal text goes
  there by the text stores behind their room check, and where the room is
  full (`Sink.byte` at `n == cap`, also below `Sink.spill`'s copy) `more`
  hands the bytes so far to the String (`set_len`), grows it by its
  `reserve` (doubling, so appends stay amortized O(1)) and appends the
  byte; at the end `set_len` sets the length and the 0. An empty String and
  an empty format allocate nothing. `fmt(&s, "x=%d\n", x)` at `-O2`
  (`tests/opt/fmt.rv`) is the sink's stores, a 2-byte store of `x=` behind
  its room check (`Sink.spill` cold), `call Sink.int_`, the store of `\n`
  and `set_len`, no format parsing. As with C's `sprintf`, no argument may
  point into `s`'s bytes (they are overwritten and may move). printf's,
  fprintf's and snprintf's code stays as it was: the objects of all test
  programs (`-O2 -c`, x86-64 and AArch64) differ only in `Sink.byte` (and
  the alignment padding of `Sink.copy` after it), which tests `fd == -2`
  in its full path and calls `more` there in tail position, so its fast
  path keeps no frame; the call's zero extension of the byte is placed at
  the function's entry (one `movzbl` or `ubfx` on the fast path; pure
  values sink only out of loops, not into colder blocks). The hook is a
  function value in a derived struct, as `std.rv` cannot name `String`
  (`std.string` is optional), and has no member functions or constants of its
  own, which objects would carry; a struct literal of a struct with a base
  is not supported, so `StrSink` has a constructor.
- **Function values:** `fn i64(i64, i64) op = add;` holds a function's
  address (`fn(*i64)` for one without a result), in variables, struct
  fields, arrays and globals; `op(1, 2)`, `t.op(x, y)` and `ops[i](a, b)`
  call through it, in the same calling convention, so C function pointers
  pass both ways (C callbacks on ELFv2 get their address in `r12`, and
  `r2` is restored after the call). Function types are equal when their
  results and parameters are; values compare with `==` and `!=` and cast
  with `as` to and from pointers, words and other function types. A call
  through a known function becomes a direct one (`-O1`). Debug
  information describes them as pointers to subroutine types.
- **Several results:** `fn i64, i64 divmod(i64 a, i64 b) { return a / b, a
  % b; }` returns scalars (integers, floats, `bool`, pointers, enums,
  function values), which only calls give and only these take apart:
  declarations (`i64 q, i64 r = divmod(7, 2);`, a name alone takes its
  result's type: `auto q, r = ...`, `_` discards one), assignments to
  any places (`a[i], p.x = f();`, the call first), `return g();` and a
  body ending in such a call of the same results, and a call as a
  statement (all discarded); elsewhere the call is an error. Function
  values: `fn (i64, i64)(i64, i64) dm = divmod;`. Internally the results
  are a hidden struct (`(i64, i64)` in messages and debug information),
  but in registers they are values, never in a slot (`return a, b;`, a
  passed-on call, the targets take the call's pieces), and not passed like one: each result has its own register, like an
  argument, the C result registers first (x86-64 `rax`, `rdx`, then
  `rdi`, `rsi`, `rcx`, `r8`, `r9`; AArch64 `x0-x7`; RISC-V `a0-a7`;
  PowerPC `r3-r10`; IA-64 `r8-r11`; 32-bit ARM `r0-r3`; MIPS `v0`, `v1`,
  `a0-a5`), floats in `xmm0-7`, `v0-7`, `fa0-7`, `f1-f8`, `f8-f15`,
  back-filled `s0-s15`/`d0-d7` on 32-bit ARM, MIPS `f0`, `f2` to `f14`;
  more of a class, and 64-bit integers on 32-bit targets, return through
  memory like a large struct. Up to two
  integer words match a C struct return, so C (and gdb's `finish`) see
  those right; more registers are rivr's own convention.
- **Calling conventions** (`comp/abi.cc`): one place decides where every
  argument and result goes, scalars and aggregates, and the backends take
  its register and stack locations. System V x86-64 classifies eightbytes
  (INTEGER, SSE, MEMORY on the stack, results through a hidden pointer
  that comes back in `rax`); AAPCS64 passes homogeneous float aggregates
  of up to four members in `v` registers (a union counts as its largest
  member), composites up to 16 bytes in
  `x` registers and larger ones by reference, results through `x8`;
  RISC-V LP64D flattens structs of one or two fields into float registers
  (float and integer mixed, never with a union), uses the integer convention otherwise (the
  last register and the stack shared) and passes floats past `fa7` in
  integer registers; 64-bit PowerPC ELFv2 maps arguments to the parameter
  save area (doubleword k in `r3+k`, aggregates as their memory image,
  right-justified below 8 bytes on big endian) with float aggregates of up
  to eight members in `f1-f13`; 32-bit PowerPC passes aggregates by
  reference and returns them through memory; AAPCS32 with the VFP variant
  (32-bit ARM) back-fills floats, doubles and homogeneous float aggregates
  of up to four members into `s0-s15`/`d0-d7` (once one does not fit, the
  rest of them go on the stack), passes words in `r0-r3`, 64-bit values and
  8-byte aligned aggregates from an even register (or 8-byte aligned on the
  stack), aggregates as their memory image split between `r0-r3` and the
  stack while nothing is on it yet, and returns aggregates of up to a
  word in `r0`, larger ones through memory at `r0`; MIPS o32 passes the argument
  words as a memory image (`a0-a3`, two leading floats in `f12`, `f14`),
  n64 eight slots in `a0-a7` or `f12-f19` by position (see the MIPS
  backend); SH-4 passes words in `r4-r7` and floats in `fr4-fr11` while an
  argument fits whole (see the SH-4 backend). Results of up to eight pieces come back as the call's value
  and `CallRes` pieces.
- **Enums:** `enum Color { Red, Green = 5, Blue }` gives the values 0, 5
  and 6 (explicit values are constant expressions); `enum u8 Mode { ... }`
  picks the base type, `i32` like C without.
  Items are named through their enum, `Color.Red`. Each enum is its own
  type: values of one enum compare with `==`, `!=` and the orderings, and
  convert with `as` to and from integers, with no arithmetic and no
  untyped literals in their place. The base type gives the size and the C
  calling convention. Debug information describes enumerators, so gdb
  prints names. A `u64` base takes its item values as `u64`, up to the
  top bit (an implicit one after `0x7fffffffffffffff` is
  `0x8000000000000000`); an implicit value after the base's largest one
  is an error, not a wrap around.
- **Flags enums:** `flags enum u8 Fmt { Left = 1, Zero = 2, Plus = 4, All
  = 7 }` (`flags` is no keyword, only a word before `enum`) is an enum
  whose values are sets: `|`, `&`, `^` between values of the same flags
  enum and `~` give that enum (`~` within the base type's width), with
  `|=`, `&=`, `^=`; a value is a condition (`if`, `while`, `&&`, `||`, `!`,
  `if` as a value), true when not empty, as if written `f != 0`. The
  untyped literal `0` is the empty set wherever a flags enum is expected
  (`Fmt f = 0;`, `f & Fmt.Zero == 0`, an argument), the one literal a
  flags enum takes; other values come from items, combinations and `as`.
  Values compare with `==` and `!=`, not ordered; arithmetic, shifts and
  rotates, mixing two enums and the bit operators on plain enums stay
  errors. No new IR: the values are integers of the base type, so a flags
  enum gives the code of the integer constants it replaces (printf's
  `Flag` and `Star` in `lib/std.rv`: the same `.text` for every test
  program, x86-64 and arm64, `-O2 -c`).
- **Named constants:** a `const` scalar global or local is used as its value, not
  loaded: numbers, and addresses (`const *u32 R = &regs[2];`, a constant
  function value is called directly).
- **Constant expressions:** global initializers, enum values, case
  labels and array lengths are evaluated at compile time: literals, named constants, enum
  items, `sizeof`/`alignof`/`countof`, the arithmetic, bit, shift, rotate, compare
  and logical operators, and `as` between numbers, in the semantics of
  the running code (integers wrap at their type's width, `f32` arithmetic
  in single precision). What differs between targets at run time is an
  error: division by zero, the overflowing `MIN / -1`, shift counts beyond
  the width, and float to integer conversions out of range. Globals are
  checked on first use, so they may use later ones; a cycle is an error.
  Module-level constants see no locals or parameters: a global first
  checked inside a function's signature still means the global names.
- **Addresses in initializers:** `*i64 p = &counter;`, `&tab[3]`,
  `&s.field`, string literals and function names (`[2]fn i64(i64) ops =
  [twice, thrice];`), also cast with `as`, initialize pointers and
  function values. They are relocations: the linker or the JIT writes the
  address. Constant data with addresses goes to `.data.rel.ro` (read-only
  in executables and JIT memory, relocated by the dynamic linker for
  position-independent programs), writable data to `.data`; objects
  carry `R_X86_64_64`, `R_AARCH64_ABS64`, `R_RISCV_64`, `R_PPC64_ADDR64`,
  `R_PPC_ADDR32`, `R_ARM_ABS32`, `R_MIPS_64` and `R_MIPS_32`. A global whose address is in data escapes, so the
  optimizer keeps its accesses.
- **Sizes:** `sizeof(T)` and `alignof(T)` give the size and alignment in
  bytes of a type, or of a variable expression's type: a name, its fields
  and elements, also through pointers as field access goes (`sizeof(buf)`,
  `sizeof(a[0])`, `sizeof(s.field)`, `sizeof(p.rows[i])`), as an untyped
  integer literal (the context's integer type, `i64` without one):
  constants anywhere, global initializers and enum values included. The
  operand is never evaluated (no code, no side effects; `sizeof(a[f()])`
  calls nothing), only its type is used. `countof(x)` is the element count
  of an array, of an array type or such a variable expression
  (`countof(m[0])` of `[3][4]f64 m` is 4, `countof(p.rows[i])`), the same
  kind of constant (as C2y's `countof`); any other operand is an error.
  The operand is an expression when it starts with a name followed by `.`,
  `[` or `(` (no type continues a name so), else a type; a lone name is a
  type when one has that name (a builtin, struct, union or enum), else a
  variable or, in a member function, a field. So `*T`, `[N]T`, `volatile
  T`, `fn ...` and generic instances `Pair<i64>` are types, and an
  expression other than a name, field or element (`sizeof(n + 1)`,
  `sizeof(f())`) is an error. `tests/countof.rv`, `tests/sizeof.rv`.
- **Volatile:** `volatile T` qualifies a type: every read and write of an
  object of it happens as written, for device registers and memory others
  change. `*volatile u32 reg = 0x10000000 as *volatile u32;` points to a
  device register, `volatile u32 status;` is a volatile global or local
  (never kept in a register), `const volatile` read-only data that is still
  read. `volatile [4]u8` is an array of volatile elements, and the fields
  of a volatile struct are volatile. Values read are not volatile; a
  pointer converts to one to the volatile type, not back (only with `as`).
  The optimizations never remove, merge, forward, fold, vectorize or
  evaluate a volatile access, and keep them in order with all accesses of
  memory that other code or devices may reach (stronger than C, so a
  buffer written before a volatile doorbell store is in memory); widths
  stay as written, except 64-bit accesses on 32-bit PowerPC, which are two
  32-bit ones. CPU memory barriers for weakly ordered targets are not
  emitted. Debug information has `DW_TAG_volatile_type`.
- **Imports** (a prototype): `import a.b;` at the top level adds the
  module `a/b.rv` to the program, looked for next to the importing file,
  then in the `-I DIR` directories (the tests' `import lib.testing;` with
  `-I .`, the project root), and finally in the compiler's `lib/`
  directory (found next to the `rivr` binary or `./lib`). `import sys;`
  resolves to `sys/<target>.rv` for the selected `--target`. Each file is
  loaded once, by its real path, however often it is imported, also when
  it is named on the command line; imports may form cycles. The module's
  source is compiled with the rest of the program, as if included, and its
  names follow the visibility rules below (no qualified names yet).
  Precompiled modules (objects carrying their interface) are to come once
  the library design settles.
- **Visibility:** each source file is a module. Functions, globals,
  structs, unions and enums are private to their file unless declared
  `pub` (`pub fn u32 adler32_bytes(...)`, `pub struct Random { ... }`,
  `pub const i64 LIMIT = 7;`); `main` is always public. A private name
  comes before a `pub` one of another file, so files may each have their
  own `helper`; two definitions in one file, or two `pub` ones, clash.
  Only `pub` functions and globals are global symbols in objects, and the
  optimizer treats private ones as unseen by other code: a private function
  called once is inlined at any size and dropped, and private globals do
  not escape. `-Wunused-function` reports unused private functions only.
- **Globals:** top-level declarations like local ones:
  `i64 counter;` is zeroed (`.bss`, also a list, `i64 hits, misses;`),
  `u32 seed = 12345;` writable data
  (`.data`), `const [64]u32 K = [0x428a2f98, ...];` read-only (`.rodata`).
  Initializers are constant expressions and array and struct literals of
  them.
  Objects export `pub` globals as data symbols, so C reads and writes
  them (the `obj` tests do on every target). Executables get a read-write
  segment, the JIT a read-write mapping. Debug information describes
  globals, so gdb prints them.
- **Array literals:** `[5]u8 a = [1, 2, 3];` initializes an array, the
  missing elements zero; for locals the elements may be any expressions.
- **Struct literals** (C99 designated initializers): `Point p = { .x = 1,
  .y = 2 };`, positional `Pair<i64> q = { 1, 2 };`, the struct type from
  the context: a declaration, an assignment (`p = { .x = p.y, .y = p.x }`
  reads before it writes, through a temporary), `return`, an argument, a
  struct ending a function's body, a field or element of an enclosing
  literal (`{ .pos = { .x = 1 }, .buf = [1, 2] }`, `[2]Pair<i64> a = [{1,
  2}, {3, 4}];`). Fields left out are zero, `{}` zeroes all; a union
  literal gives one field (positional: the first), its other bytes zero.
  The values of one literal are all designated or all positional (C99
  mixes them, rivr does not); no nested designators (`.pos.x`) or array
  designators. A block of one expression, `{ x }`, is a positional literal
  of one value where a struct is expected. A literal needs its type from the context (an error with
  `auto`, a pack or a generic parameter, where `show<Pair<i64>>({1, 2})`
  names it); an unknown or repeated field, more values than fields, a
  value of another type and a private field outside the struct's member
  functions are errors. Literals are plain data: a struct with a
  constructor, destructor, base or virtual member functions is constructed
  instead (an error). Globals take constant literals at compile time, with
  addresses as relocations (`Out out = { .buf = &obuf[0], .cap = 16 };`,
  see above), into `.data`, `.rodata` or `.data.rel.ro` like other
  initializers. Locals store the values given and zero the runs of fields
  left out with the widest aligned stores (padding between given fields
  is not written); other uses build the literal in a temporary.
- **Block values:** a block whose last expression has no `;` takes its
  value, as in Rust: `const i64 t = { i64 a = 6; a * 7 };`. The body of a
  function with a result returns it: `fn i64 sq(i64 x) { x * x }`.
- **`if` as a value:** `const i64 len = if (r < 56) 64 else 128;` replaces
  the ternary operator. Branches are blocks or single expressions (preferred,
  with the condition in parentheses: STYLE.md) and must
  have the same type, and an untyped literal branch takes the type of the
  other. An `else` is required. A branch that ends with `return`, `break` or
  `continue` gives no value and fits any type. At the end of a block, an
  `if` statement whose branches end in values is the block's value too, and
  a single-expression `then` branch needs no `;` before `else`:
  `fn u32 low(u32 x, bool b) { if (b) x & 0xff else 0 }`.
- **Conditions:** with a block, the condition needs no parentheses
  (`if n < 2 { ... }`). Without one, it must be parenthesized
  (`if (n < 2) return n;`). If a binary operator follows the closing `)`, as
  in `if (a) && b { ... }`, the condition continues and a block is required.
  An `else` binds to the nearest `if`.
- **Operators:** Rust-like precedence. Comparisons cannot be chained,
  `&&` and `||` short-circuit, and `as` is an explicit cast.
- **Integer arithmetic:** wraps at the width of its type. A negative
  literal for an unsigned type is an error (`u64 x = -1;`); written with
  `as` it is the wrapped value, folded at compile time. All ones are
  `~0` (STYLE.md's preferred form) or `-1 as u64`, a high bit `1 << 63`, a low mask `(1 << n) - 1`
  (rather than long hexadecimal literals).
- **Rotates:** `x <<< n` and `x >>> n` rotate left and right at the width of
  `x`'s type, also as `<<<=` and `>>>=`, with shift precedence. The count
  may be any integer and is taken modulo the width, so negative counts
  rotate the other way. x86-64, AArch64 and PowerPC have native 32- and
  64-bit rotates (`rol`/`ror`, `ror`/`extr`, `rlwnm`/`rldcl`). The generic
  expansion turns 8- and 16-bit rotates, and all rotates on RISC-V without
  Zbb, into two shifts and an `or` with counts below the width. A rotate
  count only needs its low bits, so it is never extended.
- **Floating point:** IEEE 754 `+ - * /`, unary `-` and comparisons, with no
  `%` or bit operations. A comparison with NaN is false, except `!=`. Float
  literals (`1.5`, `2e-3`, `1_000.25`) default to `f64` and are rounded for
  their actual type. An integer literal in float context becomes a float if
  it is exactly representable. There are no implicit conversions: `as`
  converts between integers and floats (truncating toward zero) and between
  float widths. Contraction is on by default, as GCC's `-ffp-contract=fast`
  for GNU C: from `-O2` on, on targets with a fused multiply-add, `a * b + c`
  and its negated forms may round once (see the optimizer);
  `-ffp-contract=off` rounds every operation as written (ISO C's default,
  musl builds with `-std=c99` and so without it). The tests that compare
  bits with C code compiled without contraction (LINPACK, SciMark, fdlibm's
  `sin`/`cos`, the math library's hashes, `builtins`, `pipe`) pass it.
  i386's x87 keeps values in its 80-bit registers by default (excess
  precision, C's `FLT_EVAL_METHOD` 2 as GCC's default for GNU C): results
  round to their type where they are stored, converted or cast, and `as`
  to the same float type rounds there too (as C's cast; elsewhere it is no
  operation), where an algorithm needs its type's rounding (musl's
  `eval_as_double`); `-mieee` rounds every operation (see i386). Tests
  that compare bits with IEEE results pass it there (`// flags-i386:`).
- **Strings:** string literals have type `*u8` and are NUL-terminated
  read-only data. `std.string` (`lib/std/string.rv`, a draft) adds byte
  strings with a stored length, as C++'s and Lua's, so lengths are O(1)
  and zero bytes may be inside:
  - `Str` (`*u8 p; isize n`, C++'s `string_view`): a view, copied freely,
    valid while its bytes are, not necessarily followed by a 0 (views of
    a whole `String` and of a C string are). `Str v("text")`, `Str v(p,
    n)`, `Str v`. Positions are clamped to the bytes, as Lua's
    `string.sub` does (no trap): `slice(i, j)`, `from(i)`, `find(o, from)`;
    `at(i)` outside is 0, as C++'s `s[s.size()]`. Also `len`, `cmp`
    (bytes unsigned, a prefix first), `cmp_icase` (ASCII case-insensitive),
    `eq`, `eq_c`, `starts_with`, `ends_with`, `strip_suffix`,
    `find_byte`, `rfind_byte`, `rfind`, `trim`, `trim_left`,
    `trim_right`, `hash` (64-bit FNV-1a) and `to_i64` (an optional sign
    and decimal digits; a second result, false for other bytes or beyond
    `i64`). `find` and `rfind` match by two-way string matching
    (Crochemore and Perrin, JACM 38(3), 1991, as musl's `strstr`: linear
    time, constant space), `rfind` on the reversed strings; forward, the
    search skips to the next position that starts with the needle's first
    byte. `finder(needle)` gives a `Finder` whose `find(h, from)` searches
    for one needle many times, its factorization computed once (`sed`
    10-20% fewer cycles on short lines). `load32`/`store32`/`load64`/`store64`
    read and write little-endian words at any alignment; `mem_move` (C's `memmove`) moves
    up to 16 bytes with both ends loaded before the stores, as glibc's: two
    overlapping 8- or 4-byte words, combined byte accesses (one access
    where the target has misaligned ones); `cut` with short fields 9-17%
    fewer cycles than the byte loop. Up to 64 bytes it moves 8-byte words,
    the one at the far end loaded first and stored last. Also `mem_copy`,
    `mem_set`, `mem_chr`, `mem_cmp`, `mem_eq`, a 256-byte ASCII class
    table (`ascii_class`, `is_alpha`, `is_digit`, `is_alnum`, `is_blank`,
    `is_space`, `is_upper`, `is_lower`, `is_xdigit`, `is_punct`,
    `is_cntrl`, `is_print`, `is_graph`, `posix_class(name)`), and the
    32-byte `ByteSet` (`has`, `add`, `add_range`, `add_mask`, `add_class`,
    `invert`, `clear`, `join`, `fold`, `all`, `empty`).
  - `Split s(text, sep)`: `while s.next(&field)` gives the fields between
    the separators, empty ones too (n separators, n + 1 fields).
  - `Lines it(text)` / `Lines it(text, term)`: `while it.next(&line)` yields
    each line without its trailing terminator (empty text yields nothing).
  - `Words it(text)`: `while it.next(&word)` yields whitespace-delimited
    tokens (`is_space`) without copying.
  - `Str.count_byte(c)`: vectorizable count of byte `c` in the view.
  - `String` (`p`, `n`, `cap`, private): an owned buffer of `cap + 1`
    bytes from `alloc`, the bytes always followed by a 0, so `c()` is a C
    string with no copy. The empty `String` points to a literal `""` and
    allocates nothing. `String s("text")`, `String s(p, n)`, `String s`;
    `view()`, `append`, `append_c`, `append_bytes`, `push`, `append_i64`,
    `assign`, `insert`, `erase`, `replace` (all occurrences, from the left;
    the count), `clear`, `reserve`, `upper` and `lower` (ASCII), `swap`,
    `set_len` (the first k bytes, at most the capacity, as the contents,
    those after the length written into the room through `c()`, as
    `std.fmt` does; C++23's `resize_and_overwrite`), and printf-style
    appends by `fmt` (`std.fmt`, see "Formatting into strings").
    Growth doubles the capacity (at least 15), so appends are amortized
    O(1); a source that is a view of the string itself stays valid (the
    old buffer is freed after the copy, `insert` copies such a view
    first). No small-string optimization: inline bytes make `p` point
    into the object itself (fixed up on every swap) or cost a branch per
    access, and what they save, an allocation per short string, is the
    job of `std.sys`'s size-class slab allocator (8 power-of-2 slot classes
    from 32 to 4096 bytes over 64 KiB demand-paged slabs, direct `map`/`unmap`
    above). Out of memory throws (`std.string: out of memory`).
  - Language gaps: a `String` cannot be returned or copied (no move
    semantics); a literal's length is not known as a constant, so `Str("x")`
    calls `strlen` (the vectorizer turns the loop into a vector search before
    complete unrolling could fold it). Function, member function and
    constructor overloading by parameter types, constructor expressions
    (`s.append(Str("x"))`) and member calls on temporaries
    (`s.view().slice(a, b)`) are supported (`String.append` accepts `Str`,
    `*u8`, `(*u8, isize)`, `*String`, `u8`, `i64` and `u64`). Trailing default
    parameter values (`fn i64 open(*u8 path, i64 flags = O_RDONLY, i64 mode = 0)`)
    work on free functions, member/virtual/static functions, constructors and
    generics as a call-site overlay. Chained assignments (`a = b = c = val;`)
    evaluate the right-hand side once and assign right-to-left across targets
    of the same type. Destructive move (`move x`) transfers ownership of
    locals (including structs with destructors, across declarations,
    assignments, calls, returns and `if` expressions) with compile-time
    use-after-move checking and SSA drop flags (zero overhead for
    unconditional moves); returning or storing the address of a local variable
    into a global or out-parameter is rejected at compile time.
- **Regular expressions** (`std.regex`, `lib/std/regex.rv`, on
  `std.string`; added by the programs that use it, a first engine for
  drafting): `Regex re(pattern)` compiles a `Str`; `re.error()` is the
  position of a syntax error (-1 if none) and `re.message()` its text
  (regcomp's texts where POSIX has one: `Unmatched ( or \(`, `Unmatched ) or
  \)`, `Unmatched [, [^, [:, [., or [=`, `Invalid range end`, `Invalid
  preceding regular expression`, `Trailing backslash`, `Invalid content of
  \{\}`, `Unmatched \{`, `Invalid character class name`, `Regular expression
  too big`; besides `nested quantifier`, `unknown escape`), nothing aborts.
  `Regex re(pattern, mode)` takes a syntax (`ReMode`): `Basic` and
  `Extended` are POSIX's basic and extended syntax (IEEE 1003.1 9.3, 9.4;
  `\( \) \{ \}` in basic, `*` first and `^` `$` inside a pattern bytes there;
  any number of stacked quantifiers; a backslash makes any byte literal,
  inside brackets it is a byte itself; no GNU extensions such as `\|`, `\+`, `\w`, `\<`,
  `{,n}` and no back-references), `Literal` every byte itself, `Icase`
  ASCII letters in both cases. `Regex re(patterns, n, mode)` matches any of n
  patterns (alternatives of one program, also in the basic syntax).
  `re.search(text, from)` finds the leftmost match starting at `from` or
  later, `re.matches(text)` whether the whole text matches;
  after either `re.start(g)` and `re.end(g)` give the bounds of group `g`
  (0 the whole match, `re.groups()` the count; -1 for a group that took
  no part or without a match). Syntax, over bytes (no UTF-8 yet): literal
  bytes, `.` (any byte but `\n`), bracket classes `[abc]`, `[a-z0-9]`,
  `[^...]` (a `]` first and a `-` first or last are literal), `\d \w \s`
  and their negations `\D \W \S` (also inside brackets), `\n`, `\t`, `\`
  before any other byte but a letter or digit makes it literal; postfix
  `*`, `+`, `?` and their lazy forms `*?`, `+?`, `??`; intervals
  `{m}`, `{m,}`, `{m,n}` (to 32767; a brace that starts none is a byte),
  the copies in the program, at most 65536 instructions; POSIX classes
  `[:alpha:]` etc. inside brackets; alternation `|`;
  groups `( )`, numbered by their `(`; `^` and `$` the start and end of
  the text. Matches are leftmost-first as Perl's and PCRE's: of the
  matches at the leftmost start the first by the priority of
  alternatives (left first) and quantifiers (greedy longer first, lazy
  shorter first); a group in a loop keeps the last iteration it took
  part in (as PCRE: `((a)|(b))+` on `ab` leaves group 2 at 0..1, Perl
  unsets it). The cases of `tests/regex.rv` agree with Perl 5 but for
  that one and the empty loops below. The pattern is parsed by
  recursive descent into a syntax tree and compiled by Thompson's
  construction (K. Thompson, "Regular Expression Search
  Algorithm", CACM 11(6), 1968) into a program of `Byte`, `Any`, `Class`
  (a 256-bit set), `Bol`, `Eol`, `Split` (two targets, the first
  preferred), `Jmp`, `Save` (a capture slot) and `Match`, run by the Pike
  VM (R. Cox, "Regular Expression Matching: the Virtual Machine
  Approach", 2009): all threads advance together over the text, in two
  lists in priority order, each instruction at most once per position,
  each thread with its own capture slots; a `Match` ends the threads of
  lower priority. Time is O(text × program) for every pattern (no
  backtracking: `a?`×200 `a`×200 against 200 `a`s, 2^200 paths for a
  backtracker, is immediate), memory O(program × groups), all sized from
  the pattern when it compiles (one block for the lists, marks, the
  stack of the closure and the slots; the program and the classes in
  arrays that double). `e*` compiles as `(e+)?`, so an iteration that
  matches nothing ends the loop and goes on after it, as in Perl. Where
  a loop repeats something that can match nothing (`(a*)*`, `(a|b?)+`)
  the end of the match and the groups may differ from Perl's, which tell
  such an empty iteration by its start: an NFA state does not
  (`(a*)*` on `aaa` gives group 1 at 0..3, Perl 3..3). `tests/regex.rv`
  checks each element and random patterns over `a`, `b` and `\n` against
  a backtracking matcher in the test: the start of the leftmost match
  and whole-text matches always, its end and groups where no loop
  repeats an empty match. A pattern without operators (escaped ones,
  `\n` and `\t` are its bytes) is not compiled: its bytes, copied, are
  found by `Finder` (Two-Way, factored once) and compared whole by `Str.eq`, one
  allocation instead of the program and the VM's block; the test checks
  it against the VM's `(pattern)` on random texts. Non-anchored compiled
  patterns reuse `std.string`'s `ByteSet` and `posix_class` and extract
  either a leading literal prefix (`Finder`, when at least two bytes and
  not `Icase`) or a conservative first-byte `ByteSet` (when non-empty
  matches only and not all 256 bytes) to fast-skip non-matching positions
  before entering the VM. Not yet: non-capturing groups, `\b`, multi-line
  anchors, UTF-8, a DFA cache, compiling literal patterns at compile time.
- **Tools' library** (added by the programs that use them, as `std.string`):
  `std.bufio` (`lib/std/bufio.rv`, on `std.string`): `Reader r(fd)`
  reads in 64 KB blocks, `r.line(term, &v)` gives the next record up to
  and including the byte `term` (the last may lack it, as POSIX
  `getdelim`) as a `Str` into its buffer, which grows to the longest
  record (no line length limit), `r.chunk(&v)` yields each buffered block
  without copying, `r.lines_block(term, &v)` yields all complete
  `term`-terminated records in the buffer without copying (refilling if none,
  handling a final unterminated record at EOF), `r.read_all(&s)` appends all remaining bytes to a
  `String`, `r.err` the read error (-errno);
  `Writer w(fd)` buffers `byte`, `bytes`, `cstr(*u8)`,
  `i64`, `u64`, and overloaded `put` (`Str`, `*u8`, `(*u8, isize)`, `u8`,
  `i64`, `u64`; larger writes go
  directly), writes partial writes on (via `std.io`'s `write_all`), keeps the first error in `w.err`
  and flushes in `flush()` and its destructor; `is_dash(*u8)` tests for `"-"`.
  `std.fs` (`lib/std/fs.rv`) adds `is_dir`, `is_dots`, `path_join` and
  `Dir.next_entry` (skipping `.` and `..`), and `std.string` adds `digits(u64)`. `std.args`
  (`lib/std/args.rv`, on `std.string` and `std.vector`): a program
  declares its options once in a static `Opt` table (typically a
  `const []Opt` in `.data.rel.ro`, or a stack array when binding a
  local `Vec<*u8>`), each entry naming the short and long option, the
  value's metavariable, kind, target place and help text, with zero heap
  allocations in `Args`:

  ```
  const []Opt OPTS = [
      { 'b', "bytes", "LIST", Kind.Str, { .str = &list }, "select only these bytes" },
      { 0, "complement", null, Kind.Flag, { .flag = &complemented }, "complement the set of ..." },
      { 'n', null, null, Kind.Flag, { .flag = &ignored }, "(ignored)" },
  ];
  Args a("cut", "OPTION... [FILE]...", "Print selected parts of lines ...", &OPTS[0], countof(OPTS));
  a.parse(argc, argv);
  if (a.given("bcf") > 1)
      usage_error("only one list may be specified");
  ```

  Each `Opt` entry specifies a short name (`0` for none), long name
  (`null` for none), metavariable for `--help` (`null` defaults to
  `"ARG"`), `Kind` (`Flag`, `Str`, `Int`, `List`), `Place` union
  (`{ .flag = &b }`, `{ .str = &s }`, `{ .int = &n }` for decimal
  integers — else `invalid argument 'x' for '--count'`, or
  `{ .list = &v }` appending each occurrence to a `Vec<*u8>`), and help
  text. `a.parse(argc, argv)` parses as GNU
  `getopt_long`: clustered short options (`-sd:`) with attached or
  separate values (`-f2`, `-f 2`), long ones exact or by a unique prefix
  with `=VALUE` or a separate argument (prefixes of aliases, options of
  one kind, place and short name, are not ambiguous), operands anywhere
  (moved in order to `a.operand(i)`, `a.operands` of them, GNU's
  permutation), `--` ends the options. Errors print GNU's messages
  (`invalid option -- 'x'`, `option requires an argument -- 'f'`,
  `unrecognized option '--foo=1'`, `option '--c' is ambiguous;
  possibilities: '--characters' '--complement'`, `doesn't allow an
  argument`), then `Try 'cut --help' for more information.`, and exit
  with 1; the program's own usage errors do the same through
  `usage_error(fmt, ...)`, and `fail(fmt, ...)` prints the message and
  exits with `usage_status`. `Inputs in(&a, first)` iterates the file
  operands from `first` (defaulting to `"-"` for stdin), opening each
  and closing the previous one automatically via RAII. Static
  `HELP_OPT` (`--help`) and `VERSION_OPT` (`--version` when `a.version`
  is set) are checked alongside the user table: the usage line, the
  description, the options with their help aligned (from the widest
  names up to 30 columns; continuation lines of a help text indented to
  the column), `a.epilog`.
  `a.given("bcf")` counts how often the options of these short names
  were given via a `[128]u32` counter table in `Args`. `tests/options.rv` (its driver `tests/options.sh`) checks
  the kinds, clusters, abbreviations, aliases, `--`, every message and
  the generated help; its messages are those of glibc's `getopt_long`
  on the same table. `std.vector` (`lib/std/vector.rv`): `Vec<T>`
  (`push`, `pop`, `clear`, `empty`, `span`, `at`, `data`, `len`, `reserve`, `truncate`; doubling),
  `Span<T>` (`len`, `empty`, `data`, `at`, `first`, `last`, `slice`, `from`), `sort(a, n, less)`,
  merge sort (von Neumann 1945; Knuth, TAOCP vol. 3,
  5.2.4): stable, O(n log n) comparisons, runs of up to 16 by insertion, a
  run already in order merged by one comparison, a buffer of n / 2 values
  (the heapsort before took 1.6x the cycles in `sort`), plus
  `lower_bound`, `upper_bound`, and `dedup`. `std.map`
  (`lib/std/map.rv`): generic open-addressing hash map `Map<K, V>`
  (power-of-2 capacity, linear probing, backward-shift deletion per Knuth
  TAOCP vol. 3 6.4 Algorithm R, taking hash and equality functions; `put`,
  `get`, `has`, `remove`, `clear`, `reserve`, `len`, `capacity`, and slot
  iteration; `hash_u64`/`eq_u64` helpers). `std.errno`: `strerror(e)`, glibc's
  texts of the errors 1 to 34, the numbers every Linux architecture
  shares (others are "Unknown error"). `std.uring` (`lib/std/uring.rv`):
  Linux `io_uring` asynchronous I/O ring (`Ring(entries)` RAII setup/mmap/teardown
  with `IORING_FEAT_SINGLE_MMAP` and 32-bit `mmap2` page-offset support,
  `get_sqe`, `prep_nop`/`read`/`write`/`openat`/`close`/`accept`/`connect`/`send`/`recv`/`timeout`,
  `submit`, `submit_and_wait`, `peek_cqe`, `wait_cqe`, `register`), with
  examples in `examples/uring_cp.rv` (pipelined async file copy) and
  `examples/uring_echo.rv` (single-threaded async TCP echo server with `--self-test`).
- **cut** (`tests/tools/cut.rv`, 282 lines): POSIX and GNU `cut` on that
  library (its options a table of `opt` lines, `--help` generated): `-b`, `-c` (bytes, as GNU cut in the C locale; `std` has no
  UTF-8 decoding), `-f` with `-d` (default TAB; `-d ''` is NUL) and `-s`,
  LISTs of `N`, `N-M`, `N-`, `-M` separated by commas or blanks, in any
  order and overlapping (sorted and merged as GNU's `set_fields`, so each
  selected part is output once, in input order), `--complement`,
  `--output-delimiter=STR` (`-O`; between fields, and between the
  byte ranges that GNU separates), `-z`, `-n` (ignored), the long forms,
  files and `-` (stdin when none), lines of any length and the last line
  without its newline (output with one, as GNU). Messages and exit status
  are GNU's (`fields are numbered from 1`, `invalid decreasing range`,
  `cut: FILE: No such file or directory` and on with the next file,
  `write error: ...`). `tests/tools/cut.sh` runs 93 cases (fields and bytes,
  empty lines, delimiters absent with and without `-s`, overlapping and
  unsorted lists, complements, multi-byte and empty output delimiters,
  binary bytes and NULs, a 78 KB line, several files and stdin, every
  error) whose output, `tests/tools/cut.expect`, is GNU cut's (coreutils 9.12,
  `LC_ALL=C`). Not yet: `-w` and `-F` (blank-separated fields, as coreutils 9.12 has),
  `--version`, multibyte characters.
- **sort** (`tests/tools/sort.rv`): POSIX and GNU `sort` in the C locale:
  `-r`, `-n` (numbers compared as digit strings of any length, as GNU's
  `strnumcmp`), `-f`, `-u` (the first of an equal run), `-s`, `-z`,
  `-t SEP`, `-k F[,F2]` with the key letters `n`, `r`, `f`, `-o FILE`;
  the last resort a byte comparison of whole lines (not with `-s`, `-u`).
  Each line's key (and number) is found once; `std.vector`'s merge sort.
  44 cases match GNU sort's output (coreutils 9.12), messages and exit
  status 2. Not yet: character positions in keys, `-b`, `-g`, `-M`,
  `-h`, `-V`, merging (`-m`), external sorting.
- **tr** (`tests/tools/tr.rv`): POSIX and GNU `tr` in the C locale:
  translation (SET2 extended by its last byte), `-d`, `-s`, `-c`, `-t`;
  ranges, `\\NNN` and backslash escapes, the classes `[:alpha:]`
  `[:alnum:]` `[:digit:]` `[:upper:]` `[:lower:]` `[:space:]` `[:blank:]`
  `[:punct:]` `[:cntrl:]` `[:print:]` `[:graph:]` `[:xdigit:]`; 38 cases
  match GNU tr. Each 64 KB block is translated in place, or (deleting)
  copied branch-free into a second buffer, and written once: on x86-64
  translation 1.25x GNU tr's speed, deletion 2.8-3.1x (0.64x when
  nothing is deleted), squeezing 3.5x. Not yet: `[c*n]` repeats,
  equivalence classes.
- **grep** (`tests/tools/grep.rv`): POSIX `grep` in the C locale on
  `std.regex`: basic (default), extended (`-E`) and fixed (`-F`) patterns,
  several by `-e` or lines of one, `-i`, `-v`, `-x`, `-c`, `-l`, `-n`, `-q`,
  `-s`, `-h`, `-H`, files and stdin, lines of any length; pattern and file
  messages and the exit status (2 on errors) as GNU's. 86 cases match GNU grep 3.12. No GNU
  extensions (`\|`, `\w`, `-w`, `-o`, `-r`, context, binary files), no
  back-references.
- **sed** (`tests/tools/sed.rv`, 1605 lines): POSIX and GNU `sed` in the C
  locale, after minised's structure: the commands `s` (flags `g`, `p`, `N`,
  `Ng`, `w FILE`), `d D p P n N g G h H x a i c y = l q [STATUS] r w b t :label
  { } !` and `#` comments (`#n` first), addresses (line numbers, `$`, `/RE/`,
  `\cREc`, ranges `A1,A2` as GNU's), `-n`, `-e`, `-f` (in the order given),
  `-s`, files and stdin, lines of any length, the last line without its
  newline kept so. GNU's forms of `a`, `i`, `c` (one-line text, `a\` across
  `-e`), `w /dev/stdout`, empty regex the last one used; errors and exit
  status as GNU's (`-e expression #1, char 7: Unmatched ( or \(`, missing
  input files status 2). The regex: POSIX basic regular expressions (`.`
  `*` brackets with ranges and classes, `^` `$`, `\(\)`, `\1`-`\9`,
  `\{m,n\}`, GNU's `\+` `\?`, `\n` `\t`) compiled into a node chain and
  matched by backtracking, leftmost-longest as POSIX (the search goes on
  past the first match where repetitions make it ambiguous); a literal
  prefix found by a `Finder`, a pattern of only bytes found by it alone.
  `std.bufio`'s `Reader.reset` reads the files with one buffer. 85 cases
  (a 90 KB line, every script error) match GNU sed 4.10, and all 69 of
  minised's tests pass. On 95 MB of words (x86-64, user cycles, GNU / rivr and
  minised / rivr): `s/foo/bar/g` 1.56x and 1.14x, `/fox/d` 1.54x and 1.05x,
  `-n /l[a-z]*y d/p` 0.99x and 0.90x, `y/abc/xyz/` 1.15x and 1.02x,
  `s/\(o\)\([a-z]\)/\2\1/g` 1.61x and 0.91x, `s/^[a-z]* //` 1.55x and 0.92x.
  Not yet: GNU's `\|`, `addr,+N`, `first~step`, `0,/RE/`, `l N`, `s`
  flags `I` `M` `e`, `\U` `\L` in replacements, `-E`, `-i`, `-z`, `T`,
  `Q`, `R`, `W`, `z`, `F`, `e`.
- **gzip** (`tests/tools/gzip.rv`, 1480 lines): `gzip -c [FILE]...`
  compresses each file (stdin when none or `-`) into a gzip member (RFC
  1952) on stdout, with the file's base name (`FNAME`) as GNU gzip, and
  `gzip -dc` decompresses concatenated members (`FEXTRA`, `FNAME`,
  `FCOMMENT` skipped, `FHCRC` checked, the CRC-32 and length checked);
  only `-c` and `-d` (`std.args`). Inflate (RFC 1951): stored, fixed and
  dynamic blocks; canonical Huffman codes decoded by a table of 10 bits
  (lengths and literals) or 8 (distances) and subtables for longer codes,
  as zlib's `inflate_table`; a fast loop as zlib's `inflate_fast` while 8
  input bytes and a longest match of room remain, which refills a 64-bit bit
  buffer from one little-endian word per symbol pair (F. Giesen's
  branch-free refill, assembled from bytes, so byte order independent), and
  copies matches by words; near the input's end a bit by bit decoder. Every
  corrupt input is rejected without reads or writes outside the buffers:
  bad block types, over-subscribed and incomplete codes (but a single
  one-bit code), repeats past the lengths or before the first, a missing
  end of block code, distances before the member's start, truncation
  anywhere, CRC and length mismatches; messages as GNU's (`gzip: NAME:
  unexpected end of file`, `not in gzip format`, `invalid compressed
  data--format violated`, `--crc error`, `--length error`), exit status 1,
  trailing garbage 2 (zeros are ignored). Deflate: zlib's `deflate_slow`
  at level 6 (good 8, lazy 16, nice 128, chain 128; LZ77 over hash chains
  of 3-byte strings, 15 hash bits, lazy matching, a 32 KiB window slid in a
  64 KiB buffer), matches compared a word at a time (the first difference
  by `clz` of the lowest set bit); blocks of 16383 symbols as the smallest
  of stored, fixed and dynamic (zlib's `_tr_flush_block`); Huffman codes
  by two queues of the sorted leaves and the merged nodes (van Leeuwen
  1976), limited to 15 bits (7 for the code length code) by the adjustment
  of ITU-T T.81 Annex K.3, the code lengths run-length coded as zlib's
  `scan_tree`/`send_tree`. CRC-32 by slicing-by-8 (Kounavis and Berry
  2005). The output decompresses with GNU gzip and is byte-identical on
  x86-64 and 32-bit PowerPC (big endian). `tests/tools/gzip.sh` runs 49
  cases (empty input, one byte, text, binary, incompressible data, runs of
  zeros and of `ab`, 2 MB over many blocks and windows, several files,
  concatenated members, GNU gzip `-1`, `-6`, `-9` output both ways, header
  flags, every corrupt input above, missing files, a directory, a full
  disk); the `.expect` holds checksums of decompressed data, exit statuses
  and messages, GNU gzip 1.15's except in the cases the driver marks
  (`missing.gz` tried, the end after a truncated file, the `has flags`
  message, directories, in-place compression). On x86-64 (Ryzen 9 9950X3D,
  user cycles, best of 3; GNU gzip 1.15 at its default level 6, built by
  T2's gcc for `nocona`, its CRC by PCLMULQDQ; rivr `-O2` at the x86-64
  baseline):

  | input | size | GNU / rivr compressed | GNU / rivr cycles, compression | decompression |
  |---|---|---|---|---|
  | text (README.md and the compiler's sources repeated) | 81.1 MB | 25418686 / 25418518 | 10.34 / 10.27 G (1.00x) | 0.93 / 0.67 G (1.38x) |
  | binary (`build/rivr` and objects repeated) | 106.4 MB | 43251099 / 43145532 | 15.14 / 14.53 G (1.04x) | 1.41 / 1.01 G (1.39x) |
  | mixed (30 MB of each, 20 MB random) | 80.0 MB | 41785779 / 41754928 | 9.79 / 9.32 G (1.04x) | 0.84 / 0.59 G (1.42x) |

  Compression spends its time in the hash chains' loads (cache misses);
  `clz`, then a branch-free binary search of shifts on x86-64, took about
  1.3% of the compression's cycles (measured against a de Bruijn table
  instead); x86 now counts with `bsr`.
  Not yet: `-k`, `-l`, `-t`, `-r`, levels, in-place compression, the file's
  time in `MTIME` (no `stat` in `std`).
- **wc** (`tests/tools/wc.rv`, 175 lines): POSIX and GNU `wc` in the C locale
  (`-l`, `-w`, `-c`, `-m`, `-L`, multiple files with `total`, chunked scanning
  via `Reader.chunk`), verified byte-exact against GNU coreutils `wc`.
- **uniq** (`tests/tools/uniq.rv`, 137 lines): POSIX and GNU `uniq` in the C
  locale (`-c`, `-d`, `-u`, `-i`, `-f N`, `-s N`, `-z`, optional `INPUT` /
  `OUTPUT`), verified byte-exact against GNU coreutils `uniq`.
- **comm** (`tests/tools/comm.rv`, 126 lines): POSIX and GNU `comm` in the C
  locale (`-1`, `-2`, `-3`, `--output-delimiter=STR`, `-z`, streaming two-file
  comparison), verified byte-exact against GNU coreutils `comm`.
- **join** (`tests/tools/join.rv`, 330 lines): POSIX and GNU `join` in the C
  locale (`-1`, `-2`, `-j`, `-t`, `-a`, `-v`, `-e`, `-o`, `-i`, streaming
  sorted merge-join with equal-key run cross-product), verified byte-exact
  against GNU coreutils `join`.
- **hexdump** (`tests/tools/hexdump.rv`, 276 lines): util-linux `hexdump`
  (`-C`, default 16-bit hex, `-b`, `-c`, `-x`, `-n`, `-s`, `-v`, duplicate-line
  `*` squeezing, multiple files and stdin), verified byte-exact against
  util-linux `hexdump`.
- **diff** (`tests/tools/diff.rv`, 418 lines): POSIX and GNU `diff` in the C
  locale using Myers O(ND) with `std.map` line interning (normal and unified
  `-u`/`-U`, `-q`, `-s`, `-i`, `-b`, `-w`, stdin `-`), verified byte-exact
  against GNU diffutils 3.12.
- **patch** (`tests/tools/patch.rv`, 550 lines): POSIX and GNU `patch`
  (unified and normal diffs, `-p N`, `-R`, `-i`, `-o`, `-r`, `-s`, `-N`, hunk
  offset search), verified against GNU patch 2.8.
- **jq** (`tests/tools/jq.rv`, 1487 lines): minimal `jq` JSON parser,
  arena-backed evaluator, and 2-space pretty-printer (`-c`, `-r`, `-e`, `-S`,
  `-n`, field/index/slice/iterator access, `|`, `,`, `map`, `select`, `keys`,
  `length`, `type`, `has`, arithmetic/comparisons, array/object constructors),
  verified byte-exact against jq 1.8.2.
- **tar** (`tests/tools/tar.rv`, 530 lines): POSIX ustar archiver (`-c`, `-x`,
  `-t`, `-f`, `-v`, `-C`, regular files, directories, symlinks, modes, ustar
  `prefix`/`name` split, GNU `'L'` / PAX `'x'`), round-trip verified against
  GNU tar 1.35 on `std.fs` (`statx`, `getdents64`).
- **make** (`tests/tools/make.rv`, 664 lines): minimal POSIX `make` (`-f`,
  `-C`, `-n`, `-s`, `-B`, `=`/`:=`/`?=`/`+=` variables, CLI overrides, env
  lookup, `$@`/`$<`/`$^`/`$*`, `.PHONY`, `@`/`-`, `statx` mtime checks, cycle
  detection, `/bin/sh -c` via `std.proc`), verified byte-exact against GNU
  Make 4.4.1.
- **ed** (`tests/tools/ed.rv`, 1094 lines): minimal POSIX line editor (`-s`,
  `-p`, dynamic line buffer, 1-level undo `u`, `.`/`$`/`N`/`%`/`,`/`;`/relative
  and `/pat/`/`?pat?` addressing, `a`/`i`/`c`/`d`/`p`/`n`/`l`/`=`/`j`/`m`/`t`/
  `s`/`g`/`v`/`w`/`wq`/`e`/`E`/`r`/`f`/`P`/`q`/`Q` on `std.regex`), verified
  byte-exact against GNU ed 1.22.6.
- **vi** (`tests/tools/vi.rv`, 2077 lines): minimal visual screen editor
  (`std.termios` raw mode / window size and ANSI/VT100 rendering on a
  TTY, deterministic batch/piped stdin mode, normal motions
  `h`/`j`/`k`/`l`/`0`/`$`/`^`/`w`/`W`/`b`/`B`/`e`/`E`/`f`/`F`/`t`/`T`/
  `;`/`,`/`%`/`H`/`M`/`L`/`Ctrl-F`/`Ctrl-B`/`Ctrl-D`/`Ctrl-U`/`G`/`gg`/
  counts/arrows, marks `m`/`'`/`` ` ``/`''`/`` `` ``, operators
  `d`/`c`/`y`/`>`/`<` with motions and doubled forms, shortcuts
  `D`/`C`/`s`/`S`/`~`/`R`, dot repeat `.`, editing
  `i`/`I`/`a`/`A`/`o`/`O`/`x`/`X`/`p`/`P`/`r`/`J`/`ZZ`, multi-level undo
  `u`, `/`/`?`/`n`/`N` regex search, and ex `:w`/`:q`/`:q!`/`:wq`/`:x`/
  `:N`/`:N,Md`/`:N,My`/`:s`/`:%s`/`:r`/`:!`/`:f`/`:e`/`:set number`).
- **sh** (`tests/tools/sh.rv`, 5093 lines): minimal Bourne/POSIX/mksh-class
  command shell (`-c`, `-s`, `-e`, `-x`, `-u`, script and TTY interactive
  modes on `std.termios`, `std.io` `pipe2`/`dup3`/`fcntl`, `std.fs`,
  `std.map`, `std.vector`): recursive-descent AST parser, quoting, comments,
  lists (`;`/`&`/`&&`/`||`/`!`), multi-stage pipelines, redirections
  (`<`/`>`/`>>`/`>|`/`<<`/`<<-`/`<<<`/`N>&M`/`N<&M`/`N>&-`/`&>`), compound
  commands (`if`/`elif`/`else`, `while`/`until`, `for`, `case` with globs,
  `{ }`, `( )` subshells, `[[ ]]` extended test, functions with `local` and
  `return`), POSIX expansions (tilde, `${#var}`/`:-`/`-`/`:=`/`=`/`:+`/`+`/
  `:?`/`#`/`##`/`%`/`%%`, nested `$(...)` and backticks, 64-bit `$((...))`
  arithmetic, `IFS` splitting, pathname globbing), `PATH` search, and 30
  builtins (`:`, `true`, `false`, `echo`, `printf`, `test`/`[`, `cd`, `pwd`,
  `export`, `unset`, `readonly`, `local`, `set`, `shift`, `read`, `eval`,
  `exec`, `exit`, `return`, `break`, `continue`, `.`/`source`, `type`,
  `command`, `wait`, `umask`, `let`, `alias`, `unalias`).
- **curl** (`tests/tools/curl.rv`, 560 lines): minimal HTTP/1.1 and HTTPS
  (TLS 1.2) client on `std.net`, `std.tls`, `std.crypto`, `std.bufio`,
  `std.args` (`-X`, `-H`, `-d`, `-I`, `-i`, `-o`, `-s`, `-f`, `-L`, `-k`,
  `-A`): URL parsing, native TLS 1.2 (`TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256`
  over NIST P-256 with SNI), custom headers, POST bodies, `Content-Length`,
  `Transfer-Encoding: chunked`, EOF-terminated bodies, and redirect
  following; tested offline against a loopback HTTP/1.1 server in
  `tests/tools/curl.sh`.
- **Coreutils & initrd tools** (`tests/tools/`, 50 minimal tools on `std.fs`,
  `std.sys`, `std.proc`, `std.bufio`, `std.args`, `std.termios`): text/CLI
  (`true`, `false`, `yes`, `echo`, `basename`, `dirname`, `clear`, `reset`,
  `more`, `less`, `printenv`, `cat`, `cmp`, `head`, `tail`, `tee`, `dd`,
  `test`), filesystem (`pwd`, `mkdir`, `rmdir`, `rm`, `cp`, `ln`, `readlink`,
  `mktemp`, `ls`, `du`, `df`), and system/initrd (`uname`, `hostname`, `date`,
  `sleep`, `sync`, `free`, `top`, `mkswap`, `mknod`, `losetup`, `swapon`,
  `chroot`, `mount`, `umount`, `pivot_root`, `switch_root`).
- The tool ports run by `make test-tools` (`tests/tools/run.sh`: built for
  the host, each driver's output against GNU's, gzip's against its own
  with the differences marked), not in `make test`.
- **Builtin:** `syscall(nr, args...)`, with up to 6 arguments.

## Source layout

| File | Purpose |
|------|---------|
| `comp/main.cc` | Compiler driver: options, static or JIT output |
| `comp/compile.*` | Compilation pipeline shared by both outputs |
| `comp/util.*` | `Vec`, `Arena`, string interning |
| `comp/diag.*` | Errors, warnings, notes and their options |
| `comp/ir.*` | RISC-like SSA IR, use lists, cleanup, printer, escape analysis and memory disambiguation |
| `comp/fold.*` | Constant evaluation shared by lowering and the optimizer |
| `comp/simplify.*` | Algebraic simplification and value numbering keys, shared too |
| `comp/inline.cc` | Inlining, bottom-up over the call graph (`-O1`) |
| `comp/argpromote.cc` | In-out pointer parameters as values and results (`-O1`) |
| `comp/opt.*`, `comp/opt_mem.cc`, `comp/opt_loop.cc` | SSA optimizations for `-O1`..`-O3` (scalar/CFG, memory/SROA, loops/IVs) |
| `comp/legalize.cc` | Splits integers wider than the word into words: 64 bits on 32-bit targets, 64 and 32 bits on 16-bit ones |
| `comp/expand.cc` | Generic expansion of operations a target lacks |
| `comp/switch.cc` | Switches to compare trees and jump tables |
| `comp/abi.cc` | The targets' C calling conventions, scalars and aggregates |
| `comp/vectorize.cc` | Loop vectorizer for the target's vector unit |
| `comp/prelude.cc` | Runtime helpers in rivr: 64-bit integers on 32- and 16-bit targets, 32-bit division on 16-bit ones, soft multiplication and division |
| `front/lex.*`, `front/parse.cc` | Lexer and parser for the core language |
| `front/ast.h`, `front/sema.*`, `front/sema_gen.cc`, `front/sema_expr.cc` | AST, types, layout, generics/RAII, and expression/statement type checking |
| `front/lower.cc` | AST to SSA lowering |
| `front/format.cc` | Source formatter (`rivr --format`), the layout of STYLE.md |
| `codegen/target.h` | Machine IR, object model, target interface |
| `codegen/regalloc.cc` | Target-independent linear scan register allocator |
| `codegen/link.*` | Layout and relocation at any address, shared by executables and JIT |
| `codegen/elf.cc` | ELF32/ELF64 writer: executables, JIT symbol files, relocatable objects, shared objects |
| `codegen/jit.*` | Host detection, executable mapping, gdb JIT interface, calling `main` |
| `tests/obj/` | rivr library called from C: freestanding on every target, with libc natively |
| `tests/shared/` | rivr shared object used by C programs: linked, PIE, `dlopen` |
| `codegen/dwarf.*` | DWARF line table, types, variables, locations and call frames |
| `codegen/debugloc.cc` | Variable locations across machine blocks, after register allocation |
| `codegen/cfg.*` | Machine CFG predecessors, dominators, natural loops, loop depth and backward liveness |
| `codegen/frame.h` | Prologue and epilogue insertion with CFI annotations and shrink-wrapping |
| `codegen/isel.*`, `codegen/emit.*` | Shared instruction selection (address modes, memory operands) and emission drivers, printer |
| `codegen/modsched.h` | Iterative modulo scheduling core of the software pipeliners (IA-64, i860) |
| `codegen/delay.cc` | Delay slot filling for targets with delayed transfers (MIPS, SPARC, i860): from before, the target and the fall-through, with liveness and hazards |
| `codegen/riscv/` | RISC-V instruction selection, frame layout, encoding |
| `codegen/arm/` | ARM (AArch64) instruction selection, frame layout, encoding |
| `codegen/x86/` | x86 (x86-64) instruction selection, frame layout, encoding |
| `codegen/ppc/` | PowerPC instruction selection, frame layout, encoding |
| `codegen/ia64/` | IA-64 instruction selection, register stack frame, bundling, encoding |
| `codegen/arm32/` | 32-bit ARM (ARMv7-A, A32, VFP) instruction selection, frame layout, encoding |
| `codegen/alpha/` | Alpha instruction selection, frame layout, trap shadows, encoding |
| `codegen/mips/` | MIPS (o32, n64) instruction selection, frame layout, hazards, encoding |
| `codegen/sparc/` | SPARC V8 and V9 instruction selection, register windows and leaf functions, delay slots, encoding |
| `codegen/m68k/` | Motorola 68k instruction selection (data and address register classes), frame layout, encoding |
| `codegen/hppa/` | PA-RISC (1.1 32-bit, 2.0 wide mode) instruction selection, upward growing frames, delay slots, encoding |
| `codegen/sh/` | SuperH SH-4 instruction selection, frame layout, FPSCR modes, literal pools, encoding |
| `codegen/i860/` | Intel i860 instruction selection, frame layout, encoding; division and square root helpers in rivr |
| `codegen/avr/` | AVR (ATmega2560) instruction selection on register pairs, Y frames, encoding, startup stub |
| `tests/i860/` | Batch runner of i860 programs in Linux/i860 on MAME: kernel build, guest init, disk tool, MAME script |
| `lib/` | Runtime library in rivr (`std.rv`, `std/io.rv`, `std/sys.rv`, `std/str.rv`, `std/unwind.rv` (throw's runtime); `std/int.rv`, `std/string.rv`, `std/vector.rv`, `std/map.rv`, `std/bufio.rv`, `std/args.rv`, `std/errno.rv`, `std/fs.rv`, `std/proc.rv`, `std/net.rv`, `std/crypto.rv`, `std/crypto/sha.rv`, `std/crypto/aes.rv`, `std/tls.rv`, `std/fmt.rv` and `std/regex.rv` where a program adds them), the system call numbers per target (`sys/`), the math library (`math.rv`), the kernel suites, `testing.rv` (shared test helpers: `Rand`, checksums, hex output; `import lib.testing;`) |
| `tests/bench/` | Benchmark drivers in C, run by `make bench` |
| `tests/libm/` | The math library's errors in ulps against the host's libm (`ulp.sh`, `ulp.cc`; `make ulp`) |
| `tests/narrow.cc`, `tests/narrow.sh` | hppa64 executables as ELF32, run in narrow mode under qemu-hppa's PA-8700 |
| `tests/pa-roundtrip.sh` | PA-RISC encodings checked against GNU objdump and as |
| `tests/avrrun.cc`, `tests/avr.tests` | The AVR test runner under qemu-system-avr (exit code from USART1), the programs avr runs |
| `editors/rivr-mode.el` | Emacs major mode for `.rv` files (syntax highlighting, indentation, `rivr --format`, imenu, compilation errors) |
| `editors/vim/` | Vim filetype detection, syntax highlighting, and ftplugin (`STYLE.md` indentation, `rivr --format`, diagnostics) |

The front-end and code generator live in the top-level `front/` and `codegen/`
directories; shared core files stay in `comp/`. Includes resolve against the
project root and `comp/` (`-I. -Icomp`), for example `front/ast.h`,
`codegen/target.h` or `ir.h`.

## Known limitations and next steps

- Block layout follows creation order. The long-range conditional branch
  path exists in the encoder but no test reaches it yet. A reverse
  postorder layout should come next.
- Vectors: no reductions, no mixed lane widths in a loop, no vector
  spills (but on SH-4 and PowerPC), and no vector types in the language
  yet.
- Intervals are not split: a value lives in one register or in its spill
  slot everywhere. Rotating loop-carried values (`b = a; c = b`) still
  cost one move each per iteration.
- No runtime bounds checks yet; only constant indices are checked at
  compile time.
- `throw` cannot be caught yet and runs no deferred statements or
  destructors: landing pads and unwinding through them are next (see
  "throw and the frame tables"); its backtrace shows only the message on
  AVR.
- Float to integer conversion of out-of-range values or NaN is
  target-specific for now.
- `f16` and `f128` need Zfh/FP16/AVX512-FP16 (or a soft-float library) and
  a separate register class or register pairs for f128. The IR types, ISA
  format fields and register-class tables are prepared for them.
- The 32-bit support (legalization, runtime helpers, ELF32, byte order) is
  target independent; RV32 and i386 need only their backend parts (32-bit
  ARM has one).
- 32-bit ARM, current scope: no NEON vectors and no Thumb-2 yet; objects
  carry `RELA`, not `REL`, relocations (fine for `ld.lld`, not for GNU
  `ld`); variables of singles are described by their `d` register. With
  12 allocatable registers the allocator's spill choice shows: values of
  equal weight (uses by loop depth) are spilled whatever their length, so
  short temporaries of legalized 64-bit code (`__udivdi3`'s loop) get a
  slot although spilling them frees nothing; a weight per length (as
  LLVM normalizes spill weights) is the next step there.
- i860, current scope: vectors of two 32-bit lanes (word additions,
  single arithmetic, unsigned min/max) and four 16-bit lanes (unsigned
  min/max via `fzchks`), the unrolled vector loops not in dual mode (no
  `bla`); dual-instruction mode only for single block `bla`
  loops of one-word instructions; the pipelined loops fuse loop-invariant
  `FMUL` + `FADD`/`FSUB` into dual-operation `pfam`/`pfsm` (`r2p1`/`r2s1`
  with KR), but do not use `pfld` (bypasses the write-back data cache on
  i860XR, unsound for dirty arrays), `KI`/`T` dual-op paths, or the bypass
  of a popped result into its consumer; a
  recurrence through a pipelined unit keeps that unit scalar; loops with
  indexed or non-affine stores stay unpipelined; division and square root are calls
  of correct but long helpers (the `frcp`/`frsqr` estimates could start
  them). Not run on the real machine.
- JIT, current scope:
  - It runs a whole program: there are no calls from rivr into host
    functions, and functions are not compiled one at a time.
  - Errors still end the process (`fatal`, `exitOnErrors`).
  - The string, source file and type tables are process-wide, so rivr
    cannot run as an embedded library yet.
  - It runs natively on x86-64 (with gdb) and under qemu on AArch64,
    RISC-V 64, PowerPC 64 big endian, IA-64, 32-bit ARM and MIPS n64 big
    endian, with rivr itself built for them (`make cross`; ARM with T2's
    `gnueabihf` toolchain). Not yet for o32 and little-endian MIPS (no T2
    toolchains). Not yet: 32-bit PowerPC (T2's 32-bit libstdc++
    needs POWER4's `fcfid`, which no qemu-ppc CPU has), PowerPC 64 little
    endian (no toolchain) and the ELFv1 function descriptors. IA-64 calls
    `main` through a descriptor (entry, gp 0) and makes the code visible to
    instruction fetch by `fc.i` per 32 bytes, `sync.i`, `srlz.i`
    (`__builtin___clear_cache` is empty there).
- Objects, current scope:
  - An object holds everything compiled into it, the runtime library
    sources included. Two objects built from the same runtime sources
    therefore define the same symbols twice.
  - rivr calls C functions only through function values C passes in:
    there is no `extern`, and no direct calls of C; calls of global functions in
    ppc64 objects have the TOC-restoring `nop` for the linker.
  - RISC-V objects carry no `R_RISCV_RELAX`, so the linker does not relax
    them.
- IA-64, current scope: no DWARF call frames or variable
  locations (line rows only); no vector compares or f64 lanes; the
  scheduler crosses blocks only within superblocks (no hyperblocks).
- Alpha, current scope: objects (GNU ld) and the JIT on an Alpha host are
  untested, there is neither here; calls reach 4 MB (`bsr`); no
  scheduling, so trap shadows often end at the next float instruction's
  register reuse; products by constants other than 2^a + 2^b with a - b of
  2 or 3 (`s4addq`, `s8addq`) stay `mulq` until measurements on the
  machine decide whether longer shift and add chains (`mulDigits`) are
  faster;
  the reciprocal division's latency (a chain of about six products) is
  unmeasured on the machine. 32-bit targets without division (ARM without
  `idiv`, PA-RISC) still shift and subtract; Möller and Granlund's 32-bit
  reciprocal would serve them too.
- Delay slots: the filler moves one instruction at a time and copies one
  (no multi-slot targets yet); a variable location marker before a moved
  instruction stays where it was, so for the transfer between them the
  debugger may show the old value. SPARC jumps are not filled from their
  target (`ba,a` is one word; a copy would save the annulled slot's cycle
  at the cost of a word), nor window returns (`restore` in the slot) or
  V8's `fcmp`; the `nop` V8 needs after `fcmp` is not filled either.
  SuperH has delay slots too and may describe its own; PA-RISC
  keeps its own nullification scheme. qemu does not model MIPS hazards,
  so only the static check above covers them.
- MIPS, current scope: no `lwl`/`lwr`
  pairs for misaligned words (bytes instead) and no vector unit (MSA,
  Loongson MMI); calls reach the caller's 256 MB region (`jal`); n64
  returns structs of one or two float leaves in `f0`/`f2` also when they
  are nested (GCC and clang look only at the direct fields); qemu runs
  o32 on a MIPS32r2 CPU, so its MIPS II baseline is not checked there. Not
  yet run on hardware.
- SPARC, current scope: no JIT (no SPARC host build yet), no 32-bit
  objects tested (no linker at hand); the window is saved at the entry,
  not shrink-wrapped; V9's
  upper 16 double registers and its little-endian loads (`ASI_PRIMARY_LITTLE`,
  for byte-reversed accesses) are not used yet; V9 multiply-high takes
  four `mulx` without VIS 3. No hardware measurements yet; VIS runs under
  qemu only. `bshuffle` for permutes and byte swaps, the partial stores
  (`stda` with `ASI_PST*`, for tails and misaligned stores), the short
  FP loads and stores (`ASI_FL8/FL16`), `fexpand`/`fpack`, `fmul8x16`
  and `pdist` are not used yet. Loops with arrays not congruent modulo 8
  run their scalar loop through the vector loops' header (the alignment
  check every iteration) and, in the image test's `main` with global
  arrays, rematerialize the arrays' addresses (5 instructions on V9) in
  each iteration, as register pressure of the vector loops keeps machine
  LICM from hoisting them: `adds` with arrays at offsets 0 to 2 runs about
  31 instructions per pixel there instead of 9 when it stays scalar (7.2
  vectorized, congruent arrays).
- PA-RISC 1.1 (`hppa`), current scope: verified under qemu-hppa, its
  objects linked by GNU ld 2.47 run too. Not checked against real
  hardware or gcc (no 32-bit PA-RISC compiler here): the C ABI test
  (`tests/obj/check.c`) has not run, the convention follows GCC's
  `pa.cc` (`pa_function_arg`, `pa_function_value`) by reading; the JIT
  host detection is in place but has not run; the DWARF register numbers
  are GDB's (`hppa-linux-tdep.c`), not checked in a debugger. The counted
  loops cost their setup (five instructions) also where the induction
  variable stays live, which makes CoreMark's `calc_func` 3% longer
  (executed instructions; linpack and SciMark gain 4% and 7%). 64-bit
  division beyond 32-bit operands still runs the generic shift loop of
  `__udivmoddi4`. Words loaded from unaligned addresses are assembled
  from bytes (no `vshd` sequence).
- hppa64 (PA 2.0 wide mode), current scope: not executed anywhere in
  wide mode. No host here runs it, qemu-hppa's user mode loads only ELF32
  in narrow mode, and there is no 64-bit PA-RISC C library (the 64-bit
  kernel does run ELF64 processes, see above). Checked: the code in
  narrow mode under qemu's PA-8700 (every test, every level and mode,
  objects through GNU ld 2.47, the C ABI test against GCC 16.2's hppa64
  code), every instruction word against GNU binutils, DWARF by
  `llvm-dwarfdump --verify`, and that `-g` keeps the code. Not checked:
  64-bit effective addresses and space selection in wide mode (the narrow
  runs truncate addresses to 32 bits, all below 2 GB), the kernel's wide
  process start and system call entry, the call frames in a debugger,
  real hardware. It would need a 64-bit Linux kernel booted in
  qemu-system-hppa (C3700, PA-8700) running the static ELF64 executables.
  No JIT (no host); calls reach 8 MB (`b,l`), data 2 GB from the code;
  division by the generic helpers; no counted loops (`addib`).
- AVR, current scope (a proof of concept): no floating point (soft float
  helpers through the generic expansion would be next), every value takes
  a register pair (no 8-bit allocation), Z is reloaded for each memory
  access (no X/Y/Z address classes or post-increment), no objects, JIT,
  call frame information or variable locations of 64-bit values (more
  than two words); function pointers and `icall`/`ijmp` reach the first
  128 KB (EIND is not set); slots stay 8-byte multiples from the front
  end, which costs SRAM; the inliner counts 64-bit operations as one, so
  their legalized words make large functions (a `main` of 50 KB at `-O1`);
  under qemu the data image and jump tables must lie below 64 KB (its
  RAMPZ bug, see the backend). Not yet run on hardware.

## Open questions

- The order in which targets are brought up
- Surface syntax details
- Which features belong in the core language and which become overlays
  (for example traits, RAII/Drop, Option/Result; generics are instances
  the checker makes from the generic's tokens)
- How overlays are written (built-in passes, or user-definable in rivr)
- How SIMD will be exposed, when that work starts
- Whether a source file or function can turn contraction off for itself
  (C's `#pragma STDC FP_CONTRACT OFF`): `-ffp-contract` applies to the
  whole program, the math library built into a contracting program rounds
  differently from fdlibm (`make ulp` with AVX2 FMA: every function within
  its limit, the largest errors the same or smaller except `log2` and
  `log10`, 0.641 to 0.654 and 0.646 to 0.658 ulp)
