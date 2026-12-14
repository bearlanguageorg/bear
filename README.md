# rivr

A minimal native compiler, SSA optimizing code generator, and lightweight C++/Rust-like systems programming language.

Copyright (C) 2026 René Rebe <rene@exactco.de>  
Licensed under the GNU General Public License, version 2 ([COPYING](COPYING)).

## Goal

- **90%+ of gcc/clang performance at <5% of their size** (size budget: ~5 MB for the whole toolchain; current stripped `-O2` binary with all targets built in is ~2.4 MB, or ~1.8 MB for a single backend via `BACKENDS=`, ~130 KLOC of dependency-free C++17).
- **Self-contained native codegen**: own encoders, linker, ELF, Mach-O 64-bit & PE writers (with ad-hoc SHA-256 code signing for macOS), DWARF debug info, and in-process JIT — no external assembler, linker, or LLVM dependency.
- **Broad CISC, RISC & SIMD coverage**: 15 backend families covering 33 targets (Linux, macOS, Windows, and `krnl` microkernel), from x86-64 AVX-512 and AArch64 SVE2 down to 32-bit classic RISC/CISC, DSPs (Blackfin), and 8-bit AVR.

## Architecture

```
  high-level language (generics, classes/RAII, move semantics, overlays)
        |  desugaring overlays
        v
  core language (statically typed, small)
        |  direct SSA lowering (Braun et al.)
        v
  RISC-like SSA IR (target-independent optimizer + loop/SLP vectorizer)
        |  instruction selection, linear-scan regalloc, list scheduling
        v
  machine code buffer --> static ELF / .o / .so (AOT) or executable memory (JIT)
```

- **Front end (`front/`)**: C-like declarations, Rust-like precedence, `if`/`switch` expressions, RAII (`defer`, destructors, destructive `move` + local escape checking), single inheritance & virtual dispatch, monomorphized generics & variadics, inline `asm` (raw bytes/words with register constraints & clobbers), clang-style diagnostics, and a built-in formatter (`rivr --format`).
- **Optimizer (`comp/`)**: SSA value numbering, constant/algebraic folding, TBAA (`-fstrict-aliasing`, including read-only `TC_RO`), SROA, load/store forwarding, Load PRE, dead store elimination, inlining, bounded specialization across nested calls for integer and boolean constants that control branches (from `-O2`), unused parameter elimination for generated functions, propagation of conditional values through comparisons and shifts, branch-to-select conversion that accounts for dependent selects, argument promotion, loop rotation/unswitching/LICM/IV reduction/LFTR/unrolling (including unswitching invariant comparisons in mixed conditions, eliminating redundant extensions of guarded counters, guarded unit-step countdowns and multi-accumulator reduction splitting), bulk `MemCopy`/`MemSet` idiom lowering, size optimization (`-Os`, `-Oz`), generic target-feature expansion & 64-bit legalization, and a loop + early-exit + 2/4-wide SLP vectorizer.
- **Code generator (`codegen/`)**: shared instruction selection driver, linear-scan register allocator with splitting/coalescing/rematerialization, machine LICM/CSE, shrink-wrapping, sibling tail calls, CPU-model list scheduler, delay-slot filler, ELF/DWARF/unwinder emitter, and JIT (with gdb JIT debug registration).
- **Standard library & tools (`lib/`, `tests/tools/`)**: freestanding Linux syscall runtime, memory/collections, `fmt`/`printf`, `regex`, `deflate`, `crypto`/`tls`, `net`/`http2`, `uring`, IEEE `math`, and 130 Unix utilities (`sh`, `awk`, `sed`, `grep`, `vi`, `tmux`, `rurl`, `ssh`, `tar`, `gzip`, `make`, `fdisk`, …).

The vectorizer handles unswitched counted loops, private vector accumulators
across loop branches, adjacent array-row disjointness, descending unit-stride
accesses (x86-64, AArch64 NEON), and clamped float-to-integer lane conversions.
When deferring all stores in an unrolled vector loop would exceed the register
budget, it can defer smaller batches so adjacent narrowing stores still pair.
For independent fixed-width integer loops with one output, the cleanup loop
can end with a full vector overlapping the preceding results. Short inputs
and overlapping input and output ranges keep their scalar remainder.
For loops with runtime overlap checks and a constant signed start, the
entry guard can also check that a full vector fits. When the unrolled
loop covers the whole range and its counter is unused afterwards, it
skips the cleanup loop and its additional overlap checks.
Scalable vector loops advance a counter used after the loop by the
number of active lanes, including in the final partial vector.
On x86, different conditional moves can share the same register comparison.
On x86-64, a 32-bit operation can supply a zero-extended result even when
other users also read the low bits.
SLP discounts shared loads when costing a vector copy. When scalar uses
are conditional, it can extract words from the vector on the paths that
need them.
Scalar passes also combine byte accesses in straight-line `inline` helpers
before costing, lower single-bit products to masks, fold conditional bit
toggles into a shifted XOR, propagate exact branch conditions into phi
operands, bound guarded unit-step induction variables (through casts and
signed limit offsets), fold power-of-two and bounded remainder-zero tests,
carry shifted/masked load expressions across read-only loops, sink stores
to local fields even when a word read spans two adjacent halves, keep
both halves in one register when a copy shifts the word by one field,
keep local buffers private across noncapturing private calls,
and lower 32-bit targets' 64-bit (and soft 32-bit) division via Möller–Granlund
reciprocal multiplication.
At `-O2` and above, loop-only integer setup can move past the entry guard
into the preheader. A left shift cancels a preceding logical right shift
when the discarded bits are known zero and the left shift is at least as
large, letting indexed loads and stores use the reduced scale.
Under register pressure, linear scan compares saving a value around calls with
spilling or evicting other live values, reuses stack slots for saves around
separate calls, and at `-O2`+ can rematerialize indexed addresses at less
frequent uses to keep loop invariants in registers.

## Targets

15 backend families for 33 targets (default: host target via `rivr --host-target`):

| `--target` | Architecture & Extensions | Output |
|------------|---------------------------|--------|
| `x86-64` / `x86-64-krnl` | AMD64 + SSE2; optional AVX, AVX2, AVX-512, F16C, BMI1/2, LZCNT, MOVBE, ERMS/FSRM (`rep movs*`/`stos*`), MMX, 3DNow! | ELF64, `.o`, `.so`, JIT |
| `x86-64-macos` | Intel macOS AMD64 + SSE2; optional AVX, AVX2, AVX-512, F16C, BMI1/2, LZCNT, MOVBE, ERMS/FSRM (Darwin/XNU ABI & syscalls, `LC_DYLD_INFO_ONLY` PIE, `-g` `__DWARF`) | Mach-O 64, `.o`, `.dylib`, JIT |
| `x86-64-windows` | Windows AMD64 + SSE2; optional AVX, AVX2, AVX-512, F16C, BMI1/2, LZCNT, MOVBE, ERMS/FSRM (system calls by name import DLL functions, `kernel32.dll` runtime, `-g` DWARF) | PE32+ `.exe`, `.dll`, COFF `.obj`, JIT |
| `i386` / `i386-krnl` | 32-bit x86 (i486 + x87 stackifier); optional cmov, MOVBE, ERMS/FSRM, MMX, 3DNow!, SSE/SSE2/SSE3 | ELF32, `.o`, `.so`, JIT |
| `i386-windows` | 32-bit Windows x86 (i486 + x87 stackifier); optional cmov, MMX, 3DNow!, SSE/SSE2/SSE3 (system calls by name import DLL functions, `kernel32.dll` runtime, `-g` DWARF) | PE32 `.exe`, `.dll`, COFF `.obj`, JIT |
| `arm64` / `arm64-krnl` | AArch64 + NEON; optional FP16, FHM, MOPS (`cpyfp`/`setp`), SVE, SVE2 | ELF64, `.o`, `.so`, JIT |
| `arm64-macos` | Apple Silicon AArch64 + NEON; optional FP16, FHM, MOPS (Darwin/XNU ABI & syscalls, ad-hoc SHA-256 signing, `-g` `__DWARF`) | Mach-O 64, `.o`, `.dylib`, `MAP_JIT` |
| `arm` | ARMv7-A (A32) + VFPv3-D16 (`gnueabihf`); optional idiv, VFPv4 (FMA and native f16 ↔ f32 conversions), NEON | ELF32, `.o`, `.so`, JIT |
| `rv64` / `rv64-krnl` | RISC-V 64 (RV64GC); optional Zba/Zbb/Zbs, Zicond, Zfa, Zfh, V, Zvbb, Zvfh | ELF64, `.o`, `.so`, JIT |
| `ppc64` / `ppc64be` | PowerPC 64 LE/BE (POWER4 baseline); optional AltiVec, POWER8 VSX, POWER10 ISA 3.0 | ELF64 (ELFv2), `.o`, `.so`, JIT |
| `ppc` / `ppc-krnl` | 32-bit PowerPC BE (G3/G4 FPU); optional AltiVec | ELF32, `.o`, `.so`, JIT |
| `mips` / `mipsel` | MIPS II o32 BE/LE + FPU; optional MIPS32 / MIPS32r2 | ELF32, `.o`, `.so`, JIT |
| `mips64` / `mips64el` / `mips64-krnl` | MIPS IV n64 BE/LE (R5000) + FPU; optional MIPS64r2 | ELF64, `.o`, `.so`, JIT |
| `sparc` / `sparc64` | SPARC V7/V8/V8+ (32-bit) & V9 + VIS 1/2/3, FMAF, CBcond (64-bit) | ELF32/64, `.o`, `.so` |
| `alpha` | DEC Alpha EV56 (BWX); optional EV6 FIX/CIX/MVI | ELF64, `.o`, `.so` |
| `hppa` / `hppa64` | PA-RISC 1.1 (32-bit, +FMA, MAX-1/2) & PA 2.0 (64-bit) | ELF32/64, `.o`, `.so` |
| `ia64` | Itanium 2 (explicit bundles, `br.ctop`/`br.wtop` software pipelining, predicated execution, multimedia SIMD) | ELF64, `.o`, `.so` |
| `m68k` | Motorola 68020 + 68881/68882 FPU | ELF32, `.o`, `.so` |
| `sh4` | SuperH SH-4 + FPU (`fipr` single-quad inner products) | ELF32, `.o`, `.so` |
| `i860` | Intel i860XR (pipelined FP, dual-instruction mode, 2-lane FP SIMD) | ELF32, `.o` |
| `bfin` | Analog Devices Blackfin (ADSP-BF5xx, `LSETUP`, 2×16-bit DSP SIMD, soft-float) | ELF32, `.o` |
| `avr` | 8-bit AVR (ATmega2560, 16-bit words, Harvard `dataVA`, freestanding PoC) | ELF32, `.o` |

### krnl targets

On `i386-krnl`, the entry stub skips the return address and task argument that
krnl places below the aligned process stack. This gives `main` the loader's
`argc` and `argv` and preserves stack alignment for calls.

The krnl runtime uses synchronous shared-memory completions for binary I/O,
the console control endpoint for terminal modes and the clock devices for
real and monotonic time. It requires krnl support for `kSqeFlagWaitReply`,
exclusive creation, creation modes, no-follow stat and packed `kSpawnArgv`
arguments. Child processes inherit the kernel environment.

On krnl, `statfs` reads block and inode counts from `/ext2/.statfs` for
ext2 and sector and inode counts from `/fs/statfs` for KPFS. As in the
shell, `df` without a path reports KPFS. Use `df /ext2` or `df -i /ext2`
for ext2 block or inode usage.

The krnl overlay uses `kFtruncate` and `kOpenExisting` for file resizing.
`uptime` reads `/proc/uptime` and `/proc/loadavg`. The process helpers for
`time`, `timeout` and `watch` use native spawn and wait operations. With
`kWaitCpuTicks`, `time` reports combined CPU time in 10 ms increments.
`less` and `more` use `kIsatty` to detect terminal output and read keys
from `/dev/cons` independently of piped data.

IPv4 UDP uses krnl's `/net/udp/datagram` service. The overlay supports
binding, sender addresses, timed polling, nonblocking receive and limited
broadcast. Payloads are limited to 1,472 bytes. `ntpdate -q SERVER` queries
without setting the clock. Clock updates use whole seconds on krnl.

In raw mode, the krnl console obtains the terminal dimensions from an ANSI
cursor position report. `vi` clears the display on entry and uses 24 rows
and 80 columns if the terminal does not answer.

`xargs` splits command lines at krnl's byte and argument limits. On krnl,
`install` rejects ownership and timestamp options before copying because
the filesystem services cannot apply them.

The krnl overlay supplies smaller initial stream buffers, stack scratch
space and DEFLATE buffers to fit the guest stack and heap mapping limits.
Linux retains its original buffer sizes.

## Building and Testing

Requires only a C++17 compiler (`g++` or `clang++`) and `make`:

```sh
make                                         # build build/rivr
TARGETS="x86-64 ppc" make test               # run compiler & runtime test suites
make test                                    # run all targets (natively or under qemu)
make test-all                                # full sweep across -O0, -O1, -O2, -O3
make test-tools                              # test the 128 Unix tool ports against host tools
make bench                                   # SHA-256, Dhrystone, and kernel suites vs gcc
```

Reduced fuzz cases run with `make test`. The PA-RISC regression in
`tests/opt/fuzz_hppa.rv` checks that delay-slot filling preserves the
carry across both halves of a 64-bit addition.
The RISC-V test in `tests/opt/fuzz_rvv.rv` checks that vector register
groups leave room for both inputs and the accumulator copy when the
compiler fuses a multiply and an add.

`make bench` calibrates each implementation of each kernel separately. A short
pilot estimates how much work fits in 100 ms. The driver then times that
amount of work three times. Quick and default use the fastest sample
(`best ms`). Thorough uses the median elapsed time (`median ms`). Numeric
targets of 500 ms or more use the median and smaller targets use the best
time. All modes report `spread %` as the range of elapsed times divided by
the median. The pilot and correctness checks are excluded.

```sh
BENCH_MS=quick make bench                    # best of three, 50 ms per sample
PIN=2 make bench                             # best of three, 100 ms on CPU 2
BENCH_MS=thorough make bench                 # median of three, 500 ms per sample
BENCH_MS=250 BENCH_RUNS=5 make bench         # custom duration and sample count
BENCH_MS=0 BENCH_RUNS=1 make bench           # original workloads, one sample
```

The target applies to one sample, so a single core spends roughly 0.3 s per
case at the defaults, plus calibration, setup and checks. Workloads use whole
iterations. A single 64 MiB SHA-256 hash can take longer than the target.
`RUNS` fixes the Dhrystone iteration count when set. Richards reports the
time normalized to one million idle task runs. The same settings work with
`REMOTE=user@host`. The separate `make bench-deflate` has its own timing.

On Windows, `msvc.bat` builds `build\rivr.exe` with Microsoft's compiler
(from a Visual Studio "x64 Native Tools" prompt, or the x86 one for a
32-bit rivr): a cross compiler for every target, with `--jit` for
`x86-64-windows` (the 32-bit one: `i386-windows`). `comp/msvc/` holds
what the sources need there: GCC's builtins and `__int128` (`gnu.h`,
included by `util.h`) and the few POSIX calls (`unistd.h`, `sys/mman.h`).
The test scripts need a POSIX shell.

Common invocations:

```sh
build/rivr -O2 prog.rv -o prog               # static ELF executable for host
build/rivr --target arm64 -O2 prog.rv -o p   # cross-compile to another target
build/rivr --cpu +avx2 -O2 prog.rv -o prog   # select CPU model or ISA extension (+EXT / -EXT)
build/rivr --jit -O2 prog.rv                 # compile and execute in-process
build/rivr -c -O2 lib.rv -o lib.o            # relocatable object for system linker
build/rivr -shared -O2 lib.rv -o libx.so     # shared library
build/rivr -g -O2 prog.rv -o prog            # DWARF debug info (-g never changes generated code)
build/rivr --format -i prog.rv               # format source per STYLE.md
build/rivr --dump-ir -S -O2 prog.rv          # inspect SSA IR and allocated assembly
build/rivr --verify-ir -O2 prog.rv           # check SSA invariants between passes without changing optimization
```

For in-order Arm cores, select the CPU to schedule independent loads and
arithmetic around pipeline delays. On 64-bit Linux, use
`--target arm64 --cpu cortex-a53` for the Pine A64+ or Raspberry Pi 3
(baseline Armv8-A with NEON), or `--cpu cortex-a55` for the Orange Pi 3B
(FP16 and CRC). On 32-bit Linux, `--target arm --cpu cortex-a7` and
`--target arm --cpu cortex-a53` enable integer division, VFPv4 and NEON.
The A7 model covers the original Raspberry Pi 2 and Orange Pi PC.
For the original Raspberry Pi, `--target arm --cpu armv6` selects ARM11
with VFPv2 and uses literal loads for addresses and large constants. The
default `arm` target retains its ARMv7-A and VFPv3 instruction set.

## Performance Snapshot

Host x86-64 (`Ryzen 9 9950X3D`, `rivr -O2` vs `gcc 16.1`):

- **SHA-256**: 627.8 MB/s (1.35× `cc -O2`)
- **Dhrystone**: 176,107 DMIPS (2.58× `gcc -O2`)
- **Adler-32** (`avx512`): `bytes` 43.2 GB/s (7.85× `gcc -O3`, 7.64× `zlib`), `sums` 60.9 GB/s (1.91× `gcc -O3`)
- **LINPACK** (`avx2` / `avx512`): 19.3–30.7 GFLOPS (1.04–1.34× `gcc -O3 -march=native`)
- **SciMark 2.0** (`avx512`): 8,909 MFLOPS composite (1.15× `gcc -O3 -march=native`; `FFT` 7,092 = 1.26×, `sparse` 8,765 = 1.21×)
- **CoreMark workloads / Richards**: 67,119 iter/s (1.15×) / 17.8–18.1 ms (1.27–1.29× faster than `gcc -O3 -march=native`)
- **Image (`avx512`) / NN16 (`avx2`/`avx512`) / UTF-8 (`avx512`)**: `blur` 25.8 / `sobel` 21.3 Gpx/s (1.27× / 1.15×) / 1.04–53.3× across all 5 kernels (`relu` 148.2 G/s) / up to 245 GB/s (up to 11.9× `gcc -O3 -march=native`)
- **Compile time & RSS**: 5,800-line `tests/tools/sh.rv` compiles in ~30 ms at `-O0` and ~330 ms at `-O2` (~35 MB RSS); `tests/tools/rurl.rv` in ~35 ms at `-O0` and ~370 ms at `-O2` (39.5 MB RSS).

HP rx2660 (`Itanium 2 9140M`, `ia64`, `rivr -O2` vs `gcc 16.1`):

- **SHA-256 / Dhrystone / CoreMark**: 72.9 MB/s (1.23× `gcc -O2`) / 15,320 DMIPS (2.51×) / 7,592 iter/s (1.53× `-O2`, 1.56× `-O3`)
- **Adler-32 / UTF-8**: `bytes` 1,316 MB/s (2.50× `gcc`, 1.16× `zlib`); UTF-8 `lead` 3,904 / `latin1` 2,283 MB/s (1.56× / 1.48× `gcc -O3`)
- **LINPACK / SciMark 2.0**: 1,043–1,165 MFLOPS (**4.11–5.37×** `gcc -O3`); SciMark composite 506 MFLOPS (**2.16×** `gcc -O3`: `LU` 1,131 = 5.09×, `FFT` 282 = 2.07×, `SOR` 708 = 1.48×)

SpacemiT K3 (`spacemit,x100`, `rv64 --cpu rva23 --cpu +zfh+zvfh`, `rivr -O2` vs `gcc 16.1`):

- **SHA-256 / Dhrystone**: 1.85× / 3.32× `gcc -O2`
- **Adler-32** (RVV): `bytes` 3,496 MB/s (4.72× `gcc -O3`, 2.90× `zlib`), `sums` 1,008 MB/s (1.70× `gcc -O3`)
- **LINPACK / SciMark / CoreMark / Richards**: 4/4 LINPACK wins (1.17–2.32×), SciMark composite 1.59× (1.13× `-O2`; `FFT` 688 vs 660), CoreMark 1.56× (1.12× `-O2`), Richards 1.23× faster (1.10× `-O2`)
- **Image / UTF-8 / NN16**: 7/8 image wins (`rgba-y` 1,084, `planar-y` 2,420 = 2.24×, `blend` 3.71×, `adds` 2.06×), 6/6 UTF-8 wins (up to 18.0×), 5/5 non-assoc NN16 wins (1.19–3.28×)

See [HISTORY.md](HISTORY.md) for detailed per-target benchmarks across x86-64, i386, AArch64, RISC-V, PowerPC, IA-64, Alpha, SPARC, PA-RISC, MIPS, m68k, SH-4, i860, and Blackfin.

## Repository Layout

- `front/` — lexer, parser, semantic analysis, generics/RAII, SSA lowering, formatter
- `comp/` — SSA IR, optimizer passes, loop/SLP vectorizer, ABI, expansion, legalization, CLI driver
- `codegen/` — target-independent ISel, regalloc, LICM, scheduler, delay slots, ELF/DWARF/JIT, and per-ISA backends
- `lib/` — standard library (`std.*`) and per-target Linux syscall layers (`sys/`)
- `tests/` — compiler/runtime/IR/scheduler/error test suites, benchmark harnesses (`tests/bench/`), and 129 Unix tool ports (`tests/tools/`)

## Further Reading

- [HISTORY.md](HISTORY.md) — full chronological design notes, language specification, and per-hardware benchmark logs
- [STYLE.md](STYLE.md) — rivr and C++ code style guide
- [AGENTS.md](AGENTS.md) — settled architecture and engineering conventions
