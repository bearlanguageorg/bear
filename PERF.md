# rivr performance and benchmarks

Copyright (C) 2026 René Rebe <rene@exactco.de>
SPDX-License-Identifier: GPL-2.0-only

Compile-time and runtime benchmark results for rivr across targets and
hardware, split out from `README.md`.

## Compile time

Objects (`-c`) of the same programs on the Ryzen 9 9950X3D, mean wall time
of 30 runs (hyperfine; gcc 16.1 on the C versions, g++ for Richards, from
a quieter run of the same day; the C line counts include CoreMark's
comment headers, and gcc starts one `cc1` per file):

| program | rivr `-O0` | gcc `-O0` | rivr `-O2` | gcc `-O2` |
|---|---:|---:|---:|---:|
| CoreMark (567 / 1601 lines) | 2.5 ms | 60.3 ms | 12.6 ms | 216 ms |
| SciMark (572 / 673) | 2.7 ms | 69.4 ms | 9.4 ms | 173 ms |
| LINPACK (244 / 721) | 1.9 ms | 25.1 ms | 5.2 ms | 109 ms |
| Richards (248 / 229) | 1.4 ms | 15.8 ms | 7.4 ms | 40.5 ms |
| Dhrystone (320 / 249) | 1.8 ms | 15.8 ms | 10.7 ms | 41.1 ms |

`-O2` got 21-39% fewer cycles (perf, user mode) with the same code: the
IR cleanup returns at once when no operand, use, block or id changed
since its last run (an epoch counted by the IR helpers; 87-90% of the
calls were such), dead code is one mark and sweep, unrolling and rotation
recompute dominators only after a change, demanded bits use a worklist,
and the syntax tree and IR are freed by the exit, not their destructors
(`--free-at-exit` destroys them, for leak checkers like valgrind).

## Benchmark

The benchmark programs and the examples count loops and index with
`isize` (`usize` where unsigned): an `i64` counter is a register pair on
32-bit targets (four words on AVR), and the vectorizer needs a word-sized
induction variable. Executed instructions from the switch away from `i64`
counters (`tests/bench/qemu-insns.sh`, `i860-time.sh`):

| fewer instructions | UTF-8 | Adler-32 | SHA-256 | image | mul32 | vector | Dhrystone |
|--------------------|------:|---------:|--------:|------:|------:|-------:|----------:|
| 32-bit ARM | 77% | 61% | 40% | 31% | 24% | 16% | 7% |
| 32-bit ARM, NEON | 78% | 64% | 46% | 31% | 24% | 18% | 7% |
| PowerPC, AltiVec | 66% | 64% | 36% | 27% | 25% | 18% | 9% |
| MIPS o32 | 50% | 41% | 16% | 14% | 11% | 12% | 4% |
| i860 (MAME) | 66% | 52% | 33% | 17% | 15% | 17% | 10% |

The vector loops of the test programs (`--dump-ir`, blocks with `vload`
or `vstore`, main and remainder loops counted apart) went from 101 to 183
with NEON and from 41 to 74 with AltiVec. On x86-64, AArch64 and RISC-V
the programs that only changed `i64` to `isize` compile to the same
bytes; LINPACK, SciMark and CoreMark's matrix kernels, which counted with
`i32` and `u32`, gain there (below).

The clang rows of the Ryzen tables are one run of clang 23.1.2
(`CC=clang CXX=clang++`, the C side only; rivr's code is the same),
measured with the tcc comparison below. Two of its results stand out:
its vectorizer slows SciMark's Monte Carlo to a quarter of its scalar
build (529 against 2109 MFLOPS), and at `-O3 -march=native` LINPACK's
unrolled loops stay near its scalar speed (9094 against gcc's 19775).

`lib/sha256.rv` is a FIPS 180-4 SHA-256 in rivr, with its round
constants in a `const` global table. The run test
`tests/sha256.rv` checks it on every target with the standard vectors (one
million `a` included) and a digest over all message lengths up to 200
bytes. `make bench` compiles it with `-c` (`BENCH_OPT`, default `-O2`) and
links it into `tests/bench/sha256.c` (`tests/bench/sha256.sh`). That driver
runs the same algorithm in portable C (`tests/bench/sha256k.c`), built with
`cc -O2` and with tcc where installed; no hand-written assembly or
crypto instructions (such as OpenSSL's), which compare no code generators.
It first checks the C reference against FIPS 180-2's known answers,
then that all digests agree with it for every length up to
1 KiB and for the whole buffer, then times complete 64 MiB hashes. The
numbers below used the best of five runs.

On an AMD Ryzen 9 9950X3D (gcc 16.1):

| Implementation | MB/s | ns/block | vs C |
|----------------|------|----------|------|
| rivr `-O2` (53e5d45) | 440 | 146 | 0.94x |
| rivr `-O1` (before the levels) | 441 | 145 | 0.95x-0.97x |
| rivr `-O0` | 426 | 150 | 0.93x |
| C, `cc -O2` | 455-466 | 137-141 | 1.00x |
| C, `clang -O2` (23.1.2, one run; gcc 435 in it) | 447 | 143 | 1.03x |

How rivr `-O1` got there, as ratios to C from runs of the same session
(the clock differed between sessions):

| Step | vs C |
|------|------|
| rotates as shifts and `or` | 0.38x |
| `>>>` rotates | 0.44x |
| register allocation on live ranges with holes, copy hints, spill weights | 0.73x |
| demanded bits (no zero extensions left in the loop) | 0.77x |
| byte loads combined into a load and `bswap`, dead address arithmetic removed | 0.79x-0.80x |
| scaled-index addressing and three-address `lea` | 0.95x-0.97x |

### Dhrystone

`tests/dhrystone.rv` is Dhrystone 2.1 in rivr: records from globals
instead of `malloc`, `Enumeration` an enum, the record's variants a
`union` and `Proc_6` a `switch` as in the original, the string functions
as byte loops in rivr. The run test checks the original's final values on every
target. `tests/bench/dhrystone.c` is the C original in one file (only
the final output adapted); it prints the same values. `make bench` runs
`tests/bench/dhrystone.sh` with a calibrated iteration count and checks
the final values. The table below used 100 million iterations per sample
and the best of three. gcc `-O2` inlines the small procedures, which Dhrystone's
rules forbid, and turns `strcpy` of constants into a few stores, so
`-fno-inline` and the port's byte loops (`BYTE_STR`) show the code
generator against code generator. DMIPS are Dhrystones per second / 1757.

| Build | Dhrystones/s | DMIPS | vs gcc `-O2` |
|-------|--------------|-------|--------------|
| rivr `-O2` (53e5d45) | 307.5 M | 175006 | 2.56x |
| rivr `-O1` (before the levels) | 308.5 M | 175562 | 2.56x-2.58x |
| gcc `-O2` | 119.5-120.6 M | 67994-68664 | 1.00x |
| gcc `-O2 -fno-inline` | 92.9 M | 52869 | 0.77x |
| gcc `-O2 -fno-inline`, byte string loops | 60.6 M | 34490 | 0.50x |
| clang 23.1.2 `-O2` (one run; gcc 64477 DMIPS in it) | 292.8 M | 166642 | 2.58x |
| clang `-O2 -fno-inline` | 84.1 M | 47847 | 0.74x |
| clang `-O2 -fno-inline`, byte string loops | 52.9 M | 30097 | 0.47x |

How rivr `-O1` got there, as ratios to gcc `-O2`:

| Step | vs gcc `-O2` |
|------|--------------|
| port as is | 0.31x |
| inlining | 0.37x |
| direct branches for conditions, jump threading | 0.48x |
| redundant loads across blocks, slot and global alias analysis | 0.53x |
| loop rotation | 0.53x |
| store to load forwarding, stack slots to values | 0.58x |
| x86-64: `test`, stores of immediates, RIP-relative globals | 0.62x |
| constants folded into displacements only of sums nothing else needs | 0.64x |
| complete unrolling by evaluation, read-only loads folded, constant stores combined | 1.05x |
| early exit vectorization of `str_cmp` | 0.89x |
| escape analysis, available loads to a fixpoint, no vector loads of just stored data | 1.10x |
| unrolling evaluation through known memory | 2.58x |

With the last step rivr computes parts of Dhrystone at compile time:
`Func_2` compares strings whose contents the program set just before,
and the small loops of `Proc_2`, `Proc_8` and the `Ch_Index` loop depend
on globals stored in the same iteration. All of it unrolls and folds, as
it would for any program; gcc does not do this, so the numbers are no
longer a comparison of the same work. A run costs 18 cycles, 66
instructions and 6 branches (gcc `-O2` 49, 149, 28): 6 of them store
the string copy the program asks for in every run, and none is a spill.

Hardware counters (100 million runs, `perf stat`) before unrolling: rivr
executed 522 instructions per run at 7.1 per cycle (73 cycles), gcc `-O2`
149 at 3.0 (49 cycles). The difference was the byte loops of the string
functions, which gcc replaces by a few wide stores for constant strings
and libc's vector `strcmp`. Unrolling the copies of constant strings
brought rivr to 311 instructions and 46 cycles. Store to load forwarding conflicts
were rare in rivr's code (2.3 million, gcc's 236 million); removing the
record copy of `Proc_1` altogether saves 2 cycles per run.

Vectorizing `str_cmp` cuts the instructions to 233 per run but costs
cycles (53): `Func_2` compares `Str_2_Loc`, written by four word stores
just before, and a 16-byte load spanning several stores cannot take
their data from the store buffer (4.0 forwarding conflicts per run
instead of 0.9, `ls_bad_status2.stli_other`). The byte loads of the
scalar loop each lie within one store and forward. `--no-feature vec`
keeps the scalar search loops (44 cycles per run).

The main remaining costs, from the `-S` listing of the round loop:

- Two of the nine loop-carried values are spilled, and rotating the
  values costs a move each (intervals are not split).
- x86 two-address forms need a copy before each rotate of a value that
  stays live (BMI2 `rorx` would avoid it, but it is not baseline x86-64).

Element-wise kernels over 4096 elements, 100000 times, on the same
machine (ms, best of three; gcc with the same loops in C):

| Kernel | rivr scalar | SSE2 | AVX2 | AVX-512 | gcc -O2 | gcc -O3 -march=native |
|--------|------------:|-----:|-----:|--------:|--------:|----------------------:|
| `u32` `((a + b) >>> 7) ^ a` | 105 | 36 | 14 | 9.6 | 29 | 5.8 |
| `u8` `(a + b) ^ 0x5a` | 92 | 5 | 3 | 2 | 6 | 2 |
| `u16` `a * b - (a >> 3)` | 116 | 14 | 7 | 4 | 11 | 4 |
| `f32` `1.5 * a + b` | 151 | 20 | 10 | 6 | 21 | 6 |
| `f64` `(a - b) * 0.75` | 149 | 43 | 39 | 39 | 44 | 38 |

The `u32` row is from 10x the repetitions, after the redundant load of
`a[i]` was removed (AVX-512 14 ms before); SSE2 and AVX2 are limited by
the rotate as two shifts and `or`.

### Memory operands

Load folding and read-modify-write (x86-64 and m68k, see the
instruction selection notes) on the test programs at `-O2`: x86-64
natively on the Ryzen 9 9950X3D (a virtual machine shared with other
jobs; `perf stat`, minimum of 21 runs alternating with the build before,
whose identical binaries differ by up to 1.7%), m68k executed
instructions under qemu (`tests/bench/qemu-insns.sh`), `.text` bytes:

| Test | x86-64 instructions | x86-64 cycles | x86-64 size | m68k instructions | m68k size |
|------|--------------------:|--------------:|------------:|------------------:|----------:|
| sha256 | -4.6% | -1.5% | 0 | -3.0% | -0.5% |
| dhrystone | -11.8% | 0 | -1.4% | -2.0% | -0.3% |
| coremark | -5.4% | -3.0% | -3.5% | -9.8% | -2.5% |
| richards | -3.9% | -2.5% | -4.4% | -5.5% | -4.3% |
| linpack | -6.1% | +0.3% | -2.2% | -5.7% | -2.9% |
| scimark | -7.5% | -1.1% | -1.1% | -6.1% | -1.6% |

image, utf8 and adler32 keep their code (vector loops and byte
accesses). The read-modify-write forms alone gave coremark -3.2% and
richards -1.2% cycles on x86-64 (-3.3% and -6.1% instructions), the other
programs keep their cycles. `make bench`, two runs each of the build
before and after: SHA-256 391-394 to 394-398 MB/s, the scalar CoreMark
workloads 46869-46987 to 47720-48025 iterations/s, LINPACK, SciMark,
Dhrystone and Richards within the run to run variation.

### AArch64

`REMOTE=user@host make bench` builds rivr's code here for the remote
machine's target, the C side there (`CC`, default gcc, and tcc where
installed), and runs both there, on CPU `PIN` when set (`taskset`); `SUITES`
limits the kernel suites; `TARGET` another target the machine runs (`sparc` on
an UltraSPARC: C by `$CC -m32`, `EXTS` by default `v8 v8plus vis2`); each host builds in its own `build/bench/remote/HOST`, so
benches on several machines run at once. `RIVR_ONLY=1` (also for `make bench` here) times
only rivr's builds of the kernels and Dhrystone, for comparing compiler
changes when the C rows of an earlier run on the same machine stand. `REMOTE_LOCK=FILE` (a file on that
machine) runs the benchmarks there under `flock`, between other users of
a single-core machine. A target without a vector unit at its baseline
(`tests/bench/novec.sh`: `lib/utf8.rv` compiles alike with and without
vectorizing) runs no rivr vector row; one with no vector unit in `EXTS`
either, as the i486 or MIPS, also no unvectorized or reassociated C rows
(`BENCH_SCALAR`): only rivr scalar against C `-O2` and `-O3`. On a Cortex-A720 (2.6 GHz,
pinned, next to Cortex-A520 cores), gcc 15.2, clang 22.1:

| SHA-256 | MB/s | ns/block | vs gcc | vs clang |
|---------|-----:|---------:|-------:|---------:|
| rivr `-O1` | 166 | 385 | 1.49x | 0.80x |
| C, gcc `-O2` | 111 | 575 | 1.00x | |
| C, clang `-O2` | 207 | 309 | | 1.00x |

| Dhrystone | Dhrystones/s | DMIPS | vs gcc `-O2` | vs clang `-O2` |
|-----------|-------------:|------:|-------------:|---------------:|
| rivr `-O1` | 88.4 M | 50307 | 1.79x | 0.56x |
| gcc `-O2` | 49.1 M | 27973 | 1.00x | |
| gcc `-O2 -fno-inline` | 43.0 M | 24460 | 0.87x | |
| clang `-O2` | 155.9 M | 88755 | | 1.00x |
| clang `-O2 -fno-inline` | 40.4 M | 23007 | | 0.26x |

On a Qualcomm Oryon (Snapdragon X Elite, 12 cores, `PIN=1`, AArch64 with
NEON and FP16, no SVE), master `a736077`, rivr `-O2` (baseline NEON and
`--cpu +fp16`) against gcc 16.1.0 (default AArch64 with NEON, and `-O3
-march=native`):

| Qualcomm Oryon | rivr `-O2` scalar | rivr `-O2` NEON | gcc `-O2` | gcc `-O3 -march=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 347.7 (blocks 348.1) | — | 203.5 (1.71x) | — |
| Dhrystone (DMIPS) | 117669 | — | 58615 (2.01x) | — |
| UTF-8 ascii / count / lead (MB/s) | 3737 / 6747 / 5873 | 44095 / 92220 / 56828 | 3795 / 3797 / 2749 | 30385 / 3797 / 56309 |
| UTF-8 latin1 / valid-a / valid-m | 6954 / 3735 / 518 | 33870 / 44149 / 539 | 3796 / 3795 / 493 | 37436 / 30385 / 454 |
| Adler-32 bytes / sums (MB/s) | 3493 / 3691 | 3589 / 9993 | 2942 / 7473 | 2951 / 8615 (zlib 3736) |
| image adds / thresh / sobel / blur (Mpx/s) | 4167 / 6072 / 707 / 907 | 38026 / 57899 / 4222 / 4529 | 2081 / 3796 / 735 / 1052 | 37693 / 57835 / 6895 / 8432 |
| image rgba-y / planar-y / blend / ycbcr | 1896 / 1791 / 1443 / 941 | 7944 / 10975 / 3774 / 938 | 2210 / 2370 / 1458 / 898 | 14429 / 25943 / 11970 / 3306 |
| LINPACK 100 / 100-u / 500 / 500-u (MFLOPS) | 7877 / 7516 / 6906 / 6834 | 11362 / 11562 / 10754 / 11581 | 6230 / 9681 / 6557 / 8444 | 9473 / 14913 / 9761 / 11871 |
| SciMark FFT / SOR / MC / sparse / LU | 3627 / 3803 / 1310 / 5304 / 8574 | 3685 / 3873 / 1316 / 5305 / 12365 | 4043 / 3854 / 564 / 5407 / 5813 | 4089 / 3845 / 541 / 5407 / 9530 |
| SciMark composite (MFLOPS) | 4524 | 5309 | 3936 (1.35x) | 4683 (assoc 4980) |
| CoreMark workloads (iter/s) | 44660 | 44665 | 44655 | 50030 |
| Richards (ms, lower is better) | 30.2 | 30.2 | 31.7 | 31.5 |
| nn16 matvec / matmul / relu (`+fp16`) | 2494 / 3701 / 2241 | 2493 / 3689 / 2268 | 2455 / 3611 / 1306 | 2455 / 3452 / 1435 (assoc 18904 / 33542) |

With NEON integer `mla`/`mls`, widening `umull`/`smull`/`umlal`/`smlal`/`umlsl`/`smlsl`,
`shrn`/`rshrn` fusion, convex-combination range bounds (`a * x + (C - a) * y`),
unpacked 16-byte loads (`ld3`/`ld4` `.16b` and `ldr q` with `uxtl`/`uxtl2`) and
paired 16-byte narrowing stores (`rshrn2`/`shrn2`/`xtn2` + `str q`), the image
kernels on the same Qualcomm Oryon (`PIN=1`, rivr `-O2` NEON vs gcc 16.1.0
`-O3 -march=native`): `rgba-y` 7944 to 14156 Mpx/s (1.78x, 0.98x gcc 14396;
`+fp16` 14289), `planar-y` 10975 to 25507 (2.32x, 0.99x gcc 25801), `blend`
3774 to 12103 (3.21x, 1.01x gcc 11962), `ycbcr` 938 to 2664 (2.84x, 0.81x gcc
3305), `blur` 4529 to 4969 (0.59x gcc 8427), `sobel` 4222 to 4268 (0.62x gcc
6892), `adds` 38011 (1.01x gcc 37748) and `thresh` 58005 (1.00x gcc 57941).

Full run on master `d64d29f` (same Qualcomm Oryon, `PIN=1`, rivr `-O2` NEON
and `+fp16` vs gcc 16.1.0 `-O2` / `-O3 -march=native`): SHA-256 348.1 MB/s
(1.72x gcc 202.4), Dhrystone 118299 DMIPS (2.02x gcc 58604), UTF-8 ascii /
count / lead / latin1 / valid-a / valid-m 37314 / 64776 / 56689 / 37495 /
37280 / 538 MB/s (gcc `-O3` 30380 / 3796 / 56322 / 37442 / 30376 / 454),
Adler-32 bytes / sums 3598 / 13243 MB/s (+32.5% from 9993; 1.54x gcc `-O3`
8616), image adds / thresh / blur / sobel 37958 / 57920 / 4966 / 4262 and
rgba-y / planar-y / blend / ycbcr 12605 / 24953 / 12102 / 2661 Mpixel/s (gcc
`-O3` 37342 / 57690 / 8411 / 6882 and 14390 / 25743 / 11969 / 3304), LINPACK
100 / 100-u / 500 / 500-u 10951 / 10489 / 10689 / 11433 MFLOPS (gcc `-O3`
9416 / 15046 / 9740 / 11883), SciMark composite 5168 MFLOPS (1.31x gcc `-O2`
3938, 1.10x gcc `-O3` 4685; FFT 3684, SOR 3881, MC 1301, sparse 5304, LU
11673), CoreMark 46253 iter/s (+3.6% from 44665; 1.04x gcc `-O2` 44663, gcc
`-O3` 49768), Richards 30.4 ms (gcc `-O2` 31.0, `-O3` 31.4), nn16 `+fp16`
matvec / matmul / relu / gelu / softmax 2497 / 3695 / 2280 / 196 / 261 (gcc
`-O3` 2464 / 3445 / 1468 / 204 / 199, assoc 18895 / 33509).

With NEON widening add/sub (`uaddl`/`usubl`/`uaddw`/`usubw`) and unsigned
saturating narrow (`uqxtn`), 4-way and interleaved `st3`/`st4` narrowing
stores, paired 16-byte `ldp`/`stp q`, NEON `umaxv`+`tbz` and single-bound
EarlyExit loops, and 8-lane NEON `f16` (`+fp16` `fmax`/`fmin`/`fabs`/`fsqrt`/
`fcmp`/`faddp`) (same Qualcomm Oryon, `PIN=1`, rivr `-O2` NEON and `+fp16`
vs gcc 16.1.0 `-O2` / `-O3 -march=native`): SHA-256 348.0 MB/s (1.71x gcc
203.5), Dhrystone 117481 DMIPS (2.01x gcc 58807), UTF-8 ascii / count / lead
/ latin1 / valid-a / valid-m 48541 / 66964 / 57078 / 37495 / 48516 / 542 MB/s
(+30.1% on ascii/valid-a, 1.60x gcc `-O3` 30385), Adler-32 bytes / sums 3595
/ 13243 MB/s (1.54x gcc `-O3` 8615), image adds / thresh / blur / sobel 38125
/ 58144 / 5850 / 5142 (+17.8% blur, +20.6% sobel) and rgba-y / planar-y /
blend / ycbcr 12603 / 25188 / 14574 / 2870 Mpixel/s (+20.4% blend, 1.22x gcc
`-O3` 11964; +7.9% ycbcr), LINPACK 100 / 100-u / 500 / 500-u 11100 / 10589 /
10731 / 11484 MFLOPS, SciMark composite 5216 MFLOPS (1.33x gcc `-O2` 3921,
1.12x gcc `-O3` 4674; LU 11930), CoreMark 46275 iter/s, Richards 30.4 ms,
nn16 `-O2 +fp16` matvec / matmul / relu / gelu / softmax 2483 / 3630 / 39421
/ 195 / 261 (relu 17.3x from 2280, 26.7x gcc `-O3` 1474); nn16 `-O3 +fp16`
matvec / matmul / relu 26992 / 24835 / 35442 (`-O3` NEON matvec 27970, 1.48x
gcc `-O3` assoc 18919; matmul 25640).

### 32-bit ARM

On an Ouya Game Console (NVIDIA Tegra 3, 4× ARM Cortex-A9 at 1.70 GHz,
`armv7l`, hard-float `gnueabihf`, VFPv3-D32 + NEON, `PIN=1`), master `760fedc`
(GCC 16.2.0 reference rows from `d64d29f` on the same machine), rivr `-O2
--cpu armv7` scalar and `+neon` against gcc 16.2.0 (default `-O2` is
`-march=armv7-a+fp -mfloat-abi=hard`, matching rivr's baseline; `-O3
-march=native` enables NEON; gcc lacks `_Float16` for `nn16` on `armv7l`):

| Ouya Cortex-A9 (`arm`, `armv7l`) | rivr `-O2` scalar | gcc `-O2` (`armv7-a+fp`) | rivr `-O2` `+neon` | gcc `-O3 -march=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 37.0 (0.83x) | 44.4 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 12039 (2.10x) | 5726 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 323 / 322 / 265 | 280 / 314 / 263 | 714 / 1058 / 330 | 654 / 702 / 351 |
| UTF-8 latin1 / valid-a / valid-m | 260 / 326 / 112 | 252 / 350 / 128 | 276 / 699 / 101 | 279 / 644 / 98 |
| Adler-32 bytes / sums (MB/s) | 397 / 294 | 377 / 227 | 415 / 338 | 365 / 398 (zlib 442) |
| image rgba-y / planar-y / ycbcr / blend | 74 / 107 / 43 / 86 | 74 / 96 / 55 / 100 | 84 / 197 / 43 / 197 | 94 / 221 / 56 / 209 |
| image adds / thresh / blur / sobel | 221 / 256 / 89 / 69 | 216 / 243 / 102 / 70 | 234 / 296 / 216 / 213 | 256 / 299 / 247 / 228 |
| LINPACK 100 / 100-u / 500 / 500-u | 271 / 299 / 123 / 130 | 230 / 266 / 112 / 129 | 269 / 297 / 121 / 128 | 229 / 268 / 119 / 129 |
| SciMark FFT / SOR / MC / sparse / LU | 217 / 324 / 123 / 194 / 283 | 193 / 336 / 129 / 194 / 224 | 217 / 323 / 123 / 194 / 285 | 190 / 344 / 129 / 196 / 222 |
| SciMark composite (MFLOPS) | 228 (1.06x) | 215 (207 `-O2`) | 228 (1.06x) | 216 |
| CoreMark workloads (iter/s) | 6100 (0.99x) | 6178 | 6101 (1.01x `-O3`) | 6029 (6167 `-O2`) |
| Richards (ms, lower is better) | 240.5 (0.81x) | 194.3 | 239.9 (0.82x) | 196.7 (202.4 `-O2`) |
| nn16 matvec / matmul / relu / gelu / sm | 126 / 127 / 98 / 9 / 7 | — | 126 / 127 / 98 / 9 / 7 | — |

Progression from `d64d29f` through `f9a39b1`..`0aa08e9` (`armv6` default
in-order schedule, `armv7` out-of-order model, `reloadCopy`, barrel-shifter
`ror #imm` folding, NEON `vshrn`/`vrshrn` and `vmull`/`vmlal`/`vmlsl` fusion,
NEON `vclt #0`, `CondBr(And/Or)` folding with flag reuse), `df531fd`..`919260a`
(4-bit condition-code predication, NEON `vaddw`/`vsubw`/`vabs`/`vqmovun`/`vmvn`,
`armv7` in-order VFP/NEON register spreading via `vecInOrder`), and
`aeb0d91`..`760fedc` (reverted rotate-tree factoring, `P_TAIL` sibling tail
calls, 2-insn non-PIC `movw`/`movt`, hoisted `vdup` + `vshll`, 4× `EarlyExit`
with deferred `vclt #0` over balanced `vorr` tree):
- UTF-8 `+neon`: `ascii` 492 to **714 MB/s** (+45%, **1.09x** gcc `-O3`),
  `count` 919 to **1058** (**1.51x**), `valid-a` 491 to **699** (+42%,
  **1.09x**), `valid-m` 89 to **101** (1.03x).
- LINPACK `100`/`100-u`/`500`/`500-u` 216/211/115/115 to **271/299/123/130
  MFLOPS** (+25%/+42%/+7%/+13%, beating gcc `-O3` across all four sizes).
- SciMark composite 201 to **228 MFLOPS** (+13.4%, **1.06x** gcc `-O3` 216;
  `FFT` 185 to **217**, `sparse` 159 to **194**, `LU` 214 to **285**, 1.28x
  gcc).
- image `+neon`: `planar-y` 147 to **197** (+34%), `blend` 138 to **197**
  (+43%), `sobel` 144 to **213** (+48%, 0.93x gcc `-O3`), `blur` 173 to **216**
  (+25%), `rgba-y` 78 to **84**.
- Dhrystone 11388 to **12039 DMIPS** (2.10x gcc `-O2`); Richards 250.5 to
  **239.9 ms** (-4.2%); nn16 `relu` 72 to **98 Melem/s** (+36%).

### RISC-V

On a SpacemiT K3 (an X100 core at 2.0 GHz, pinned; RV64GCV with Zba, Zbb,
Zbs, Zvbb and the vector crypto extensions, no Zicclsm; Sv39 paging), gcc
16.1, the first run on RISC-V hardware. gcc for RISC-V has
no `-march=native`; its native builds take every extension of the ISA in
`/proc/cpuinfo` gcc accepts (gcc for PowerPC and SPARC: `-mcpu=native`).
rivr's extension rows are Zba, Zbb, Zvbb and V:

| SHA-256 | MB/s | ns/block | vs gcc |
|---------|-----:|---------:|-------:|
| rivr `-O1`, RV64GC | 63.1 | 1015 | 0.83x |
| C, gcc `-O2 -march=rv64gc` | 76.0 | 842 | 1.00x |
| rivr `-O1`, Zba, Zbb | 89.4 | 716 | 0.85x |
| C, gcc `-O2 -march=rv64gc_zba_zbb` | 105.4 | 607 | 1.00x |

gcc's default ISA here includes Zba, Zbb, Zbs and V (74.3 MB/s, slower
than with Zba and Zbb alone). rivr's RV64GC code went from 36.1 MB/s to
63.1 (104 to 56 instructions per round, gcc 52): the generic expansion's
rotates masked their operand and result to 32 bits and built the mask
each time; its code is now simplified, shared and narrowed after the
expansion, and RISC-V shifts a 32-bit zero extended value right by
`srliw` and zero extends by shifts instead of a mask constant.

| Dhrystone | Dhrystones/s | DMIPS | vs gcc `-O2` |
|-----------|-------------:|------:|-------------:|
| rivr `-O1` | 39.0 M | 22211 | 2.01x |
| gcc `-O2` | 19.4 M | 11014 | 1.00x |
| gcc `-O2 -fno-inline` | 12.8 M | 7308 | 0.66x |
| gcc `-O2 -fno-inline`, byte string loops | 7.6 M | 4304 | 0.39x |

On the same SpacemiT K3 (`spacemit,x100`, 8 cores, 2.4 GHz, `PIN=1`, RVA23 +
`zfh` + `zvfh` + `zvbb`), master `20a26b6` (GCC 16.1.0 reference rows from
`21cf735` on the same machine), rivr `-O2 --cpu rva23 --cpu +zfh+zvfh` (scalar
`--no-feature vec` and RVV) against gcc 16.1.0 (default `-O2` is `rv64imafdbv`,
i.e., Zba/Zbb/Zbs + V; `-O3` native adds `zfh`/`zicond`/`zfa`/`zvbb`/`zvfh`):

| SpacemiT K3 (`rv64`, `rva23+zfh+zvfh`) | rivr `-O2` scalar | gcc `-O2` scalar | rivr `-O2` RVV | gcc `-O3` native |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 133.0 (1.63x) | 81.7 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 27156 (2.24x) | 12144 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 1099 / 2198 / 1465 | 1099 / 1032 / 1099 | 9205 / 10710 / 15965 | 2198 / 733 / 6393 |
| UTF-8 latin1 / valid-a / valid-m | 2096 / 1099 / 228 | 1099 / 1099 / 241 | 8558 / 9217 / 220 | 6732 / 2198 / 218 |
| Adler-32 bytes / sums (MB/s) | 1943 / 1135 | 1097 / 850 | 1943 / 1489 | 1097 / 876 (zlib 1846) |
| image rgba-y / planar-y / ycbcr / blend | 510 / 437 / 189 / 425 | 437 / 329 / 180 / 393 | 944 / 2278 / 446 / 2218 | 1891 / 1591 / 515 / 674 |
| image adds / thresh / blur / sobel | 884 / 1750 / 307 / 260 | 548 / 733 / 264 / 220 | 5702 / 9753 / 976 / 921 | 2923 / 7033 / 1257 / 766 |
| LINPACK 100 / 100-u / 500 / 500-u | 1545 / 1470 / 1717 / 1710 | 1293 / 1606 / 1377 / 1899 | 1746 / 2033 / 2017 / 2466 | 914 / 1933 / 967 / 2455 |
| SciMark FFT / SOR / MC / sparse / LU | 933 / 1197 / 340 / 1296 / 1827 | 981 / 741 / 155 / 978 / 1346 | 935 / 1197 / 339 / 1299 / 1949 | 975 / 1236 / 165 / 194 / 944 |
| SciMark composite (MFLOPS) | 1119 (1.33x) | 840 | 1144 (1.22x `-O2`) | 703 (936 `-O2`) |
| CoreMark workloads (iter/s) | 14761 (1.02x) | 14500 | 14781 (1.42x `-O3`) | 10377 (14146 `-O2`) |
| Richards (ms, lower is better) | 103.6 (0.91x) | 94.2 | 102.3 (0.86x) | 88.1 |
| nn16 matvec / matmul / relu / gelu / sm | 1457 / 1441 / 305 / 27 / 38 | 64 / 64 / 46 / 11 / 8 | 1457 / 1441 / 10379 / 27 / 38 | 878 / 873 / 2910 / 24 / 18 |

Progression from `21cf735` through `a6640af`..`88a3a1d` (true max-live RVV LMUL
selection, dead/redundant `vsetvli` elimination and batched `segStore`
narrowing, `vfmacc.vf` / `.vi` immediates and float/f16 vector capabilities,
Zbb `min`/`max`/`abs`/`clz`/`zext.h`/`xnor` and Zba `.uw` ops, `rvooo`/`C` FP
register order, 4-byte `jal` calls, 32-bit shifts/`mulw`, compare & Zicond
folding) and `cb9822c`..`1793df5` (inactive copy-hinted regalloc preservation,
Zvfh `vfwmacc.vv` fusion, LMUL caps for narrow strided and `f64` loops):
- nn16 `relu` 302 to **10379 Melem/s** (34.4x; 3.57x gcc `-O3` native).
- SciMark `SOR` (`-O2`) 947 to **1197 MFLOPS** (+26.4%, exact 1.00x gcc `-O2`),
  composite 1088 to **1144 MFLOPS** (1.22x gcc `-O2`).
- LINPACK RVV `100`/`100-u`/`500`/`500-u` 931/1976/985/2539 to
  **1746/2033/2017/2466 MFLOPS** (beating gcc `-O3` across all four sizes).
- image RVV `ycbcr` 228 to **446 Mpx/s** (+96%), `planar-y` 1402 to **2278**
  (+62%, 1.43x gcc `-O3`), `blur` 677 to **976** (+44%), `sobel` 677 to **921**
  (+36%, 1.20x; scalar `sobel` 188 to **260**, +38%), `blend` 1894 to **2218**
  (+17%, 3.29x), `rgba-y` recovered to **944**.
- UTF-8 RVV `ascii` 6856 to **9205 MB/s** (4.2x gcc `-O3`), `count` 8583 to
  **10710** (14.6x), `valid-a` 6854 to **9217** (4.2x); Adler-32 `bytes` 1822
  to **1943 MB/s** (ahead of zlib 1846).

A HiFive Unmatched (SiFive U74, the in-order dual-issue core of the
`generic` model, RV64GC, CPU 1 pinned, 16 GB), the model's first run on
its core, master bfb1af5: rivr's baseline with the `generic` schedule
against the board's own gcc 11.2 (2021, default `rv64imafdc`; four to
five major versions older than the gcc 15 and 16 of the other machines,
so its rows are weaker baselines and not comparable with theirs); no
vector rows (no V). SHA-256 (64 MiB) 32.9 MB/s (1.09x, gcc 30.2),
Dhrystone 18.4 M Dhry/s (2.56x, gcc 7.19 M); MB/s, Mpixel/s, MFLOPS and
iter/s, rivr against gcc `-O2`:

| U74 | rivr | gcc `-O2` | vs gcc |
|-----|-----:|----------:|-------:|
| UTF-8 ascii, count, lead | 406, 378, 272 | 268, 222, 200 | 1.51x, 1.70x, 1.36x |
| UTF-8 latin1, valid ASCII, valid mixed | 122, 406, 116 | 114, 191, 121 | 1.07x, 2.13x, 0.96x |
| Adler-32 bytes, sums | 575, 281 | 405, 255 | 1.42x, 1.10x |
| image rgba-y, planar-y, ycbcr, blend | 51, 57, 33, 55 | 45, 49, 29, 53 | 1.13x, 1.16x, 1.14x, 1.04x |
| image adds, thresh, blur, sobel | 77, 134, 54, 40 | 61, 135, 57, 47 | 1.26x, 0.99x, 0.95x, 0.85x |
| LINPACK 100, 100-u, 500, 500-u | 193, 186, 174, 170 | 171, 189, 154, 170 | 1.13x, 0.98x, 1.13x, 1.00x |
| SciMark FFT, SOR, MC, sparse, LU | 130, 229, 83, 158, 178 | 128, 224, 69, 159, 177 | 1.02x, 1.02x, 1.20x, 0.99x, 1.01x |
| SciMark composite | 155 | 152 | 1.02x |
| CoreMark workloads | 4822 | 4595 | 1.05x |
| Richards ms (lower is better) | 256.2 | 227.4 | 0.89x |

nn16 (rivr only, gcc 11.2 lacks `_Float16` here): matvec 74, matmul 70
MFLOPS, relu 55, gelu 6, softmax 6 Melem/s.

Then with C (`--cpu +c`, rivr's rows only against the same gcc rows; gcc
11.2 compiles C by default): SHA-256 32.5 MB/s, CoreMark 4972 iter/s
(1.08x), Richards 263.4 ms (0.86x), the others within a few percent of the
rows above; Dhrystone took 7.4 times as long until jump tables were
aligned (the C paragraph above). Then the `generic` model's loop heads and
functions at 8 bytes (3.2.5 and 3.2.6 of the manual; at most 6 bytes of
padding), without C, master 9b58bef with that change: Dhrystone 22.1 M
Dhry/s (3.07x, from 18.4 M), nn16 matvec 76, matmul 80, relu 60 (from
74, 70, 55), planar-y 60 (57); Richards 265.0 ms (0.86x, from 256.2),
LINPACK 500 and 500-u 170 and 166 (174 and 170); the others unchanged.
With C and that alignment (master 33dd665, `--cpu +c`): SHA-256 34.1 MB/s
(1.12x), Dhrystone 22.1 M Dhry/s (as without C), CoreMark 4930 iter/s,
Richards 258.5 ms, nn16 matvec 84, matmul 85, relu 57; Adler-32 sums 267,
planar-y 57, LINPACK 500 and 500-u 173 and 168, SciMark 154 MFLOPS, the
rest as without C. Against the aligned run without C: SHA-256 +3.6%,
CoreMark +2.0%, Richards +2.5%, matvec +10.5%; Adler-32 sums and planar-y
-5%.

### PowerPC

Executed instructions under qemu (`tests/bench/qemu-insns.sh`, `-O2`) of
the two code generation fixes found against gcc on an e6500: TOC-relative
globals (64-bit only, see Global addresses) and `ctr` loops (`mtctr`,
`bdnz`; see Counted loops). Columns: before, TOC, TOC and `ctr` (change
from the column before):

| ppc64be default (POWER4 level) | before | TOC | TOC + ctr |
|---|---:|---:|---:|
| SHA-256 | 83.87M | 81.80M (-2.5%) | 77.04M (-5.8%) |
| Dhrystone | 398864 | 238600 (-40.2%) | 238600 |
| CoreMark | 9.163M | 9.042M (-1.3%) | 9.041M |
| Richards | 78.98M | 61.12M (-22.6%) | 61.12M |
| LINPACK | 16.21M | 14.93M (-7.9%) | 14.19M (-5.0%) |
| SciMark | 24.88M | 22.09M (-11.2%) | 21.65M (-2.0%) |
| UTF-8 kernels | 1.241M | 1.212M (-2.3%) | 1.145M (-5.5%) |
| Adler-32 | 2.108M | 2.027M (-3.8%) | 1.796M (-11.4%) |

`--cpu power8` (VSX): SHA-256 -2.7%/-2.4%, Dhrystone -40.2%, Richards
-22.6%, SciMark -12.8%/-0.8%, LINPACK -6.0%/-0.7%, UTF-8 -2.5%/-5.0%,
Adler-32 -2.2%/-11.2%, CoreMark -1.4%/0. 32-bit PowerPC (`ctr` only):
SHA-256 -5.8%, CoreMark -1.7%, LINPACK -3.9%, UTF-8 -4.7%, Adler-32
-10.0%. A counted loop's body loses its increment compare (`utf8_count`
10 to 9 instructions per byte, Adler-32's inner loop 6 to 5). The test
programs' `.text` (82 programs): ppc64be 607512 to 578688 bytes (TOC,
-4.7%) to 578560, `--cpu power8` 562604 to 549096 (-2.4%) to 549104,
32-bit 815384 to 814976 bytes.

A `not` whose users in its block are all `and`, `or` or `xor` folds into
them as `andc`, `orc`, `eqv`; a `not` of a lone `and`, `or`, `xor` is
`nand`, `nor`, `eqv` (`ISel::notOperands`, `F_NOT`, for any target with
such forms). With reassociation by rank and the factored majority,
SHA-256's round on `--cpu cell` is 37 instructions instead of 39 (gcc
-mcpu=cell: 35), 5 dependent operations from `e` to the next `e`
instead of 8.

On a PowerMac G5 (PowerMac11,2, PPC970MP 2.5 GHz, ppc64be, CPU 1, T2
gcc 16.1, whose default is `-mcpu=power4 -mtune=cell` without AltiVec,
rivr's baseline), at the 970 level: rivr `-O2 --cpu 970` against gcc
`-O2 -mcpu=970 -mtune=970 -maltivec` (its `-O3` rows for the vector
kernels), `make bench REMOTE=... PIN=1 BENCH_OPT="-O2 --cpu 970"`:

| G5, 970 level | before | after | gcc |
|---|---:|---:|---:|
| image blur / Sobel, AltiVec (Mpixel/s) | 136 / 76 | 619 / 516 | 790 / 603 (`-O3`) |
| image planar-y / blend, AltiVec | 812 / 299 | 916 / 391 | 925 / 848 (`-O3`) |
| Adler-32 sums, AltiVec (MB/s) | 831 | 927 | 335 |

The 970 issues out of order, but forms its dispatch groups of five in
order, and a load that runs before an older store to its bytes, or shares
its group, flushes the group (about 20 cycles; 970FX User's Manual 1.7,
6.1 and 6.2). Unscheduled (as out-of-order models are), LINPACK's
unrolled `daxpy` loaded each `dy[i + 1]` after the store of `dy[i]`;
gcc's own `-O2` code with only that order changed in its assembly fell
from 1636 to 1224 MFLOPS (100-u). The `970` model was list scheduled as
in order next (its registers spread). At `-O2 --cpu 970`, one run each:
LINPACK 100-u 1133 to 1449 MFLOPS (gcc 1636), 500-u 616 to 651, SHA-256
83.6 to 87.9 MB/s, Adler-32 bytes 1058 to 1160, UTF-8 count 599 to 633,
image scalar planar-y 167 to 238 and blend 178 to 206, AltiVec blur 616
to 703, SciMark sparse 584 to 618, CoreMark 7187 to 7324; but SciMark FFT
636 to 582 and MC 86 to 78, Adler-32 sums 534 to 486, image scalar
rgba-y 234 to 220, Dhrystone -2.5% (three runs each, `setarch -R`).
Measured on the G5 with small loops: `std` then `lfd` of its bytes 19.5
cycles per iteration, with six instructions between 9.6, another
doubleword 2.0; `mfcr` 5.75 against `mfocrf` 2.25; a load of a
non-overlapping neighbour costs nothing before or after a store, also
when the store's data comes late, but one 4096 or 8192 bytes away costs
12 to 17 cycles (partially overlapping modulo 4096: 40): the store queue
compares page offsets only. SciMark's FFT, whose `data[i]` and `data[j]`
lie 4096 and 8192 bytes apart in its last stages, runs 11% slower per
butterfly at 1024 points with spread registers (2% at 64) as in order.

Since, POWER4 and the 970 are out-of-order models with dispatch groups
(CPU models above: group formation, slot-bound queues, the load-hit-store
flush; their default schedule for `ppc64` and `ppc64be`), and fetch
placement pads only where no instruction runs the nops (Dhrystone 46 to
13 nops). One run of that final state (`-O2`, the default `970`
schedule, PIN=1), against the in-order schedule of before (master: the
default-schedule numbers above, Dhrystone 3704.6 ms) and the unscheduled
code at the start of that work (gcc 16.1 `-O2`, `-mcpu=power4`, in
parentheses): Dhrystone 27.0 to 28.1 M/s (28.5; gcc 19.9), SHA-256 87.8
to 86.2 MB/s (83.7; 81.6), UTF-8 count 637 to 623 and valid-a 771 to 770
(596, 611; 478, 941), Adler-32 bytes 1165 to 1050 and sums 488 to 477
(1057, 537; 948, 335), image scalar rgba-y 220 to 238, planar-y 239 to
241, blend 207 to 208 (233, 168, 179; gcc 208, 216, 227), blur 150
(136; 163), LINPACK 100 1596 (1172; 1256), 100-u 1482 to 1487 (1157;
1554), 500-u 635 to 633 (621; 667), SciMark FFT 577 to 624, MC 76 to
63, sparse 621 to 596 (593, 61, 527; 603, 104, 476), LU 1504 (1141;
1155), composite 651 to
731 (638; 641), CoreMark 7326 to 7347 (7164; 8099), Richards 173.4 to
174.0 ms (204.4; 178.2), AltiVec Adler-32 sums 951 (827). The Adler-32
byte loop lost its in-order interleave (one `lbz` earlier), sparse is
not explained.

Then a loop without a free padding place pads before its head again
(SciMark MC's loop had lost its placement), and a result has its own
latency (update forms' bases the add's; CPU models above). One run
(`-O2`, PIN=1) against the run before (gcc 16.1 `-O2` in parentheses):
SciMark MC 63 to 75 MFLOPS (104), sparse 596 to 603, LU 1504 to 1537,
composite 731 to 741 (641), LINPACK 100 1596 to 1623, 100-u 1487 to 1532
(1554), 500-u 633 to 647, UTF-8 count AltiVec 4640 to 5313; Adler-32
bytes 1050 to 1057 (the same loop; 948), sums 477 to 465, Dhrystone
28.1 to 27.4 M/s (20.2; its timed code runs no nops), CoreMark 7347 to
7227 (8078), SHA-256 86.2 to 86.4 MB/s, Richards 174.0 to 173.9 ms.
MC against gcc: 158 cycles and 100 instructions a sample before the fix
(perf, one run): the conversion of each `k` to a double through memory
(`std`, then `lfd` of its bytes in the same dispatch group: a flush,
manual 6.1) twice a sample, the selects of `k < 0` and the index wraps
and the `under_curve` count through `fcmpu`, `cror`, `mfocrf` (gcc
branches), `lwa` (cracked) for the indices, and the common
`haveRange == 0` path out of line (two taken branches a call).
Since, the conversion both `haveRange` paths make is hoisted into the
block computing `k` (code hoisting), where the scheduler puts the index
updates between `std` and `lfd`, and each conversion of a block has its
own stack slot (CPU models above, dispatch groups); the out-of-line path
is an empty block now. To be measured on the G5.

On a PowerBook G4 (PowerBook3,5, MPC7455 at 867 MHz, 1 core, 32 KiB L1d /
256 KiB L2 / 1 MiB L3, 32-bit big-endian `ppc`, AltiVec, `PIN=0`), master
`20a26b6` (GCC 16.1.0 reference rows from `9b3e9c6` on the same machine),
rivr `-O2` scalar (default `7400` schedule costs, no AltiVec) and `+altivec`
against gcc 16.1.0 (default `-O2` is `-mcpu=603 -mtune=espresso
-mabi=no-altivec`; `-O3 -mcpu=native` enables 7455 and AltiVec; gcc lacks
`_Float16` for `nn16` on `ppc`):

| PowerBook G4 7455 (`ppc`) | rivr `-O2` scalar | gcc `-O2` (`603`) | rivr `-O2` `+altivec` | gcc `-O3 -mcpu=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 31.9 (1.01x) | 31.4 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 4753 (2.46x) | 1934 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 193 / 113 / 168 | 192 / 150 / 151 | 193 / 542 / 250 | 205 / 503 / 205 |
| UTF-8 latin1 / valid-a / valid-m | 134 / 193 / 72 | 139 / 206 / 68 | 135 / 193 / 71 | 196 / 205 / 79 |
| Adler-32 bytes / sums (MB/s) | 267 / 206 | 252 / 154 | 266 / 330 | 264 / 313 (zlib 295) |
| image rgba-y / planar-y / ycbcr / blend | 55 / 72 / 28 / 64 | 55 / 67 / 27 / 62 | 71 / 108 / 28 / 109 | 77 / 111 / 32 / 106 |
| image adds / thresh / blur / sobel | 94 / 139 / 49 / 29 | 69 / 127 / 51 / 39 | 148 / 208 / 141 / 137 | 148 / 209 / 165 / 142 |
| LINPACK 100 / 100-u / 500 / 500-u | 278 / 275 / 95 / 95 | 287 / 279 / 91 / 92 | 278 / 275 / 95 / 95 | 287 / 283 / 91 / 92 |
| SciMark FFT / SOR / MC / sparse / LU | 145 / 240 / 30 / 155 / 272 | 162 / 230 / 25 / 211 / 239 | 145 / 240 / 31 / 158 / 273 | 161 / 316 / 26 / 211 / 240 |
| SciMark composite (MFLOPS) | 168 (0.97x) | 173 (188 `-O2`) | 169 (0.88x) | 191 |
| CoreMark workloads (iter/s) | 3337 (0.88x) | 3792 | 3335 (1.02x `-O3`) | 3257 (3805 `-O2`) |
| Richards (ms, lower is better) | 539.8 (0.88x) | 476.3 | 537.3 (0.89x) | 477.5 |
| nn16 matvec / matmul / relu / gelu / sm | 50 / 49 / 32 / 5 / 3 | — | 50 / 49 / 32 / 5 / 3 | — |

Progression from `9b3e9c6` through `1bd2648`..`557affc` (default `7400`
schedule on 32-bit `ppc` and `reloadCopy`, AltiVec `vspltis*` splats, folded
`CondBr(And/Or)` compares, shared global `la` bases) and `ed84412`..`cb9822c`
(AltiVec `vmulosh` for signed 16-bit lane products, `603`/`7400` `OC_MULI`
cost, inactive copy-hinted regalloc preservation): Adler-32 `sums` `+altivec`
157 to **330 MB/s** (**2.10x**, 1.05x gcc `-O3`), SHA-256 29.5 to
**31.9 MB/s** (+8.1%, 1.01x gcc `-O2`), UTF-8 `+altivec` `count` 507 to
**542 MB/s**, image `+altivec` `blur` 119 to **141** (+18.5%), `sobel` 113 to
**137** (+21.2%), scalar `planar-y` 66 to **72** (1.07x gcc `-O2`) and `rgba-y`
**55** (1.00x), SciMark `sparse` 140 to **158**, `SOR` 232 to **240**, `FFT`
135 to **145**, composite 161 to **169**, Richards 549.3 to **537.3 ms**.

On an IBM POWER8 (raw rev 2.0, `ppc64le`, ELFv2, 10 cores × 8 threads, `PIN=8`,
GCC 15.1.0 default `-mcpu=power8 -mtune=power8 -maltivec -mvsx`, matching rivr
`--cpu power8`), `e811515` (after `cedc3d5`..`e811515`: `LI` use count and
`*brx` `updateOk` fixes, VSX `vec.unpack`, `extLoad`/`truncStore` `addrMode`,
multi-user record-form `vcmp`, unswapped `VFirst` on LE, `xori`/`xoris`/`oris`,
`maskRot` over `andi.`, indexed `*brx`, hoisted `vmem` displacements, `FT_CLZ`,
`isel` literal-0, `carryForm`/`signForm`, 4-byte `dataFold`, and 2-insn
`0xffffffff` `li`):

| IBM POWER8 (`ppc64le`, `--cpu power8`) | rivr `-O2` scalar | gcc `-O2` | rivr `-O2` vec | gcc `-O3 -march=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 73.5 (1.00x) | 73.7 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 26316 (2.40x) | 10979 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 669 / 682 / 1342 | 688 / 2254 / 985 | 5423 / 14193 / 13249 | 7649 / 2254 / 12408 |
| UTF-8 latin1 / valid-a / valid-m | 1831 / 669 / 128 | 1026 / 683 / 153 | 7316 / 5422 / 141 | 7587 / 8079 / 132 |
| Adler-32 bytes / sums (MB/s) | 756 / 899 | 753 / 1753 | 756 / 2184 | 753 / 1754 (zlib 777) |
| image rgba-y / planar-y / ycbcr / blend | 317 / 317 / 145 / 285 | 369 / 360 / 152 / 321 | 1108 / 1682 / 336 / 1484 | 1365 / 1909 / 183 / 1190 |
| image adds / thresh / blur / sobel | 799 / 1064 / 147 / 109 | 465 / 628 / 169 / 106 | 10594 / 13609 / 812 / 747 | 4683 / 13682 / 962 / 739 |
| LINPACK 100 / 100-u / 500 / 500-u | 1546 / 1370 / 1705 / 1676 | 1418 / 1626 / 1536 / 1797 | 1059 / 1721 / 1149 / 2536 | 915 / 1989 / 1007 / 2378 |
| SciMark FFT / SOR / MC / sparse / LU | 603 / 705 / 160 / 638 / 1584 | 641 / 709 / 81 / 619 / 1175 | 607 / 706 / 164 / 634 / 1140 | 651 / 707 / 80 / 619 / 1285 |
| SciMark composite (MFLOPS) | 738 (1.14x `-O2`, 1.10x `-O3`) | 645 | 650 (0.97x) | 669 |
| CoreMark workloads (iter/s) | 8099 (0.95x) | 8498 | 8098 (0.94x) | 8584 |
| Richards (ms, lower is better) | 141.4 (0.87x) | 123.7 | 139.7 (0.90x) | 125.3 |
| nn16 matvec / matmul / relu / gelu / sm | 159 / 158 / 103 / 14 / 12 | — | 159 / 158 / 103 / 14 / 12 | — |

Progression from `cedc3d5` (HEAD + bugfixes) to `e811515`: UTF-8 `lead` 9721 to
**13249 MB/s** (+36.3%, 1.07x gcc `-O3`), `latin1` 5730 to **7316** (+27.7%),
`count` 13014 to **14193** (6.30x gcc `-O3`), Adler-32 `sums` 1881 to
**2184 MB/s** (+16.1%, 1.25x gcc `-O3`), image `rgba-y` 1006 to **1108**
(+10.1%), `planar-y` 1263 to **1682** (+33.2%), `blend` 1172 to **1484**
(+26.6%, 1.25x gcc `-O3`), `blur` 611 to **812** (+32.9%), `sobel` 571 to
**747** (+30.8%, 1.01x gcc `-O3`), `adds` **10594** (2.26x gcc `-O3`), LINPACK
`100-u` 1485 to **1721** (+15.9%) and `500-u` 2134 to **2536 MFLOPS** (+18.8%,
1.07x gcc `-O3`), CoreMark 7956 to **8099 iter/s** (0.95x gcc `-O2`),
Dhrystone 25816 to **26316 DMIPS** (2.40x gcc `-O2`).

On a Cell Broadband Engine (`powerxcell`, `ppc64be`, 1 core × 2 threads, `PIN=0`,
GCC 16.1.0 default `-mcpu=power4 -mtune=cell` without AltiVec; `-O3 -march=native`
enables Cell + AltiVec), rivr `-O2 --cpu cell` at `3e5f07e`:

| Cell Broadband Engine (`ppc64be`, `--cpu cell`) | rivr `-O2` scalar | gcc `-O2` | rivr `-O2` vec | gcc `-O3 -march=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 50.4 (1.20x) | 42.0 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 6806 (2.49x) | 2722 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 211 / 288 / 61 | 116 / 162 / 60 | 210 / 811 / 801 | 116 / 162 / 708 |
| UTF-8 latin1 / valid-a / valid-m | 287 / 211 / 82 | 264 / 118 / 66 | 748 / 210 / 82 | 712 / 118 / 69 |
| Adler-32 bytes / sums (MB/s) | 339 / 154 | 273 / 121 | 341 / 527 | 273 / 121 (zlib 447) |
| image rgba-y / planar-y / ycbcr / blend | 56 / 68 / 30 / 51 | 49 / 59 / 28 / 57 | 56 / 360 / 30 / 355 | 49 / 324 / 28 / 293 |
| image adds / thresh / blur / sobel | 147 / 209 / 75 / 53 | 89 / 198 / 86 / 52 | 714 / 836 / 256 / 287 | 504 / 732 / 312 / 268 |
| LINPACK 100 / 100-u / 500 / 500-u | 297 / 311 / 164 / 169 | 250 / 306 / 147 / 168 | 297 / 311 / 163 / 169 | 251 / 305 / 147 / 173 |
| SciMark FFT / SOR / MC / sparse / LU | 141 / 351 / 40 / 217 / 295 | 147 / 432 / 32 / 131 / 198 | 141 / 351 / 40 / 217 / 295 | 142 / 385 / 31 / 132 / 199 |
| SciMark composite (MFLOPS) | 209 (1.11x `-O2`, 1.17x `-O3`) | 188 | 209 (1.06x assoc) | 178 (assoc 197) |
| CoreMark workloads (iter/s) | 3787 (1.61x) | 2359 | 3772 (1.57x `-O3`) | 2397 |
| Richards (ms, lower is better) | 416.7 (0.94x) | 391.5 | 416.4 (0.92x `-O3`) | 383.4 |
| nn16 matvec / matmul / relu / gelu / sm | 40 / 40 / 20 / 5 / 3 | — | 40 / 40 / 20 / 5 / 3 | — |

### IA-64

On an HP rx2660 (Itanium 2 9140M, 1.67 GHz, CPU 6, gcc 16.1 `-O2`),
`make bench REMOTE=... PIN=6`. The first numbers bundled in program order
without scheduling; "before" has the list scheduler, data speculation,
if-conversion, counted loops of words, software pipelining with
versioning and vectors (b2262b6); `-O2` and `-O3` add bundling per cycle,
32-bit counted loops, shrink-wrapping, superblocks with control
speculation, renaming and tail duplication (ec03888; the machine runs
other jobs on other CPUs, the C image kernels varied by up to 7% between
the runs):

| benchmark | first | before | `-O2` | `-O3` | gcc -O2 | `-O2` vs gcc |
|---|---:|---:|---:|---:|---:|---:|
| Dhrystone (DMIPS) | 592 | 10956 | 14061 | 14059 | 6015 | 2.34x |
| SHA-256 (MB/s) | 29.9 | 36.6 | 36.6 | 37.4 | 59.4 | 0.62x |
| image rgba-y / blur (Mpixel/s) | 23 / 17 | 77 / 97 | 76 / 91 | 77 / 91 | 104 / 162 | 0.73x / 0.56x |
| UTF-8 lead, vectors (MB/s) | - | 2175 | 2203 | 2478 | 345 | 6.4x |
| UTF-8 valid-m (MB/s) | 111 | 117 | 136 | 136 | 151 | 0.90x |
| Adler-32 sums (MB/s) | 73 | 109 | 109 | 109 | 180 | 0.61x |
| LINPACK 100 / 100-u (MFLOPS) | 167 | 197 / 191 | 948 / 201 | 240 / 201 | 217 / 248 | 4.4x / 0.81x |
| LINPACK 500 (MFLOPS) | - | 196 | 1053 | 237 | 214 | 4.9x |
| SciMark composite (MFLOPS) | 137 | 177 | 360 | 362 | 227 | 1.59x |
| SciMark FFT / SOR / MC / sparse / LU | - | 114 / 297 / 78 / 201 / 197 | 158 / 324 / 77 / 292 / 947 | 159 / 324 / 87 / 292 / 948 | 145 / 439 / 92 / 235 / 223 | |
| CoreMark workloads (iter/s) | 3485 | 4301 | 4287 | 4293 | 4949 | 0.87x |
| Richards (ms, C++ -O2) | 370 | 346 | 302 | 292 | 178 | 0.59x |

Full run on the same HP rx2660 (Itanium 2 9140M, 1.67 GHz, `PIN=6`, sibling CPU
7 idle, gcc 16.1.0 `-mtune=itanium2`, GCC reference rows from `f112ff8` on the
same machine), master `8d4b1eb` (after post-increment `ld.a` speculation,
`pmpy2.r`/half-width `pmpyshr2`, `tbit` + predicated ALU folding, `br.cloop`
latch folding, shared doubled-word rotates, inactive copy-hinted regalloc,
`cmp4`/`tbit` without `extr`, GP-relative `addl` in executables and `.o` files
+ `MMI` priority + static indirect calls, probability-aware return predication,
stacked-local `renameFalse`, `P_TAIL` sibling tail calls, redundant-store
elimination, counted vector trip-counts, paired-widening `unpack.l`/`unpack.h`
+ `pack2.uss`/`padd.uuu` with multimedia software pipelining, `IA64::rematCost`
hoisting, TBAA bundle scheduling, narrowed unsigned range checks, and 1-hop
copy-hint coalescing):

| HP rx2660 (`ia64`, `8d4b1eb`) | rivr `-O2` scalar | rivr `-O2` vec | gcc `-O2` | gcc `-O3` native | rivr vs gcc `-O2` |
|---|---:|---:|---:|---:|---:|
| SHA-256 (MB/s) | 61.0 | — | 59.4 | — | 1.03x |
| Dhrystone (DMIPS) | 17767 | — | 6007 | — | 2.96x |
| UTF-8 ascii / count / lead (MB/s) | 387 / 508 / 310 | 385 / 508 / 3903 | 401 / 270 / 345 | 401 / 270 / 2510 | 0.97x / 1.88x / 11.3x (1.55x `-O3`) |
| UTF-8 latin1 / valid-a / valid-m | 359 / 527 / 129 | 2281 / 391 / 128 | 347 / 401 / 151 | 1462 / 401 / 147 | 6.57x (1.56x `-O3`) / 1.31x / 0.85x |
| Adler-32 bytes / sums (MB/s) | 1315 / 320 | 1315 / 320 | 526 / 180 | 526 / 180 (zlib 1136) | 2.50x / 1.78x |
| image rgba-y / planar-y / ycbcr / blend | 178 / 249 / 84 / 163 | 176 / 453 / 86 / 465 | 105 / 134 / 71 / 46 | 203 / 527 / 71 / 374 | 1.70x / 3.38x / 1.21x / 10.1x (1.24x `-O3`) |
| image adds / thresh / blur / sobel | 307 / 345 / 268 / 117 | 1830 / 345 / 268 / 117 | 316 / 270 / 164 / 117 | 557 / 270 / 164 / 117 | 5.79x (3.29x `-O3`) / 1.28x / 1.63x / 1.00x |
| LINPACK 100 / 100-u / 500 / 500-u | 554 / 339 / 573 / 355 | 554 / 339 / 573 / 355 | 217 / 255 / 214 / 253 | 218 / 255 / 214 / 253 | 2.55x / 1.33x / 2.68x / 1.40x |
| SciMark FFT / SOR / MC / sparse / LU | 170 / 435 / 118 / 258 / 584 | 170 / 435 / 118 / 258 / 584 | 136 / 439 / 92 / 242 / 222 | 136 / 478 / 92 / 242 / 222 | 1.25x / 0.99x / 1.28x / 1.07x / 2.63x |
| SciMark composite (MFLOPS) | 313 | 313 | 226 (213 scalar) | 234 | 1.38x (`-O2`), 1.34x (`-O3`) |
| CoreMark workloads (iter/s) | 6578 | 6581 | 4952 | 4863 | 1.33x (+53.5% vs `ec03888`) |
| Richards (ms, lower is better) | 225.9 | 226.1 | 179.0 | 177.8 | 0.79x (-25.2% vs `ec03888`) |
| nn16 matvec / matmul / relu / gelu / sm | 114 / 111 / 85 / 12 / 9 | 114 / 111 / 85 / 12 / 9 | — | — | +48% / +46% / +37% vs `f112ff8` |

LINPACK's rolled `daxpy` and SciMark's LU counted with `i32` (now
`isize`): as counted loops they pipeline (15 stages, a cycle per element), 4.8x; the
model predicted only 22% (it has no caches). `-O3` (prefetching, larger
budgets) gains where memory streams (UTF-8 lead +12%, Monte Carlo +13%,
Richards 3%). Its LINPACK loss was the inlining of `daxpy` into `solve`:
an if-converted row swap after the loop, `(p6) ldfd f9; (p6) stfd f9`,
kept `f9` live at the loop's exit in the predicate-unaware liveness, so
the pipeliner could not rotate the loaded `y` and fell back to 2 stages
(II 3, stalls on the add). Predicate-aware liveness (above) restores the
15 stages: in the model `-O3` LINPACK now equals `-O2`, and at `-O2`
mul32 takes 21% fewer cycles, Adler-32 3%, the image kernels 2%. The
machine has not measured the fixed build yet.

Later, at f140d51, LINPACK 100 / 500 and SciMark LU fell to 212 / 213 /
217 (gcc 217 / 214 / 222). The cause was runtime unrolling (3a2d70b).
Rolled `daxpy` and LU's update ran as 4 copies, with a pointer per
offset (`y`, `y + 8`, ...). The pipeliner did pipeline the copies (II 4
for 4 elements), but it checked every pair of base registers at run
time. Of its 22 checks, those between the `y` pointers always overlap,
so every call ran the original loop. Bases set from one register plus
constants now compare exactly (Loop versioning for pipelining): 1 check
for `daxpy` and LU, none for `daxpy_ur` and `dscal` (II 3). With the
folded phi of constants (Runtime unrolling) the IA-64 objects shrink:
LINPACK 34672 to 24064 bytes, SciMark 88888 to
85112, image 9200 to 6864, UTF-8 5408 to 4048, CoreMark 36064 to 32896.
SHA-256 (43.2 MB/s) and Dhrystone (16242 DMIPS) are unchanged on the
rx2660. The machine was shut down before it measured LINPACK and SciMark
with the fix.

The image kernels against gcc 16.1 `-O2` (`tests/bench/imagek.c`,
Mpixel/s, scalar, CPU 4, before and after the shift and add chains, the
renaming against false dependences, balanced sums and one pointer per
offset): rgba-y 88 to 177 (gcc 104), planar-y 89 to 251 (134), ycbcr 25
to 77 (71), blend 60 to 90, adds 293 to 316, threshold 345, blur 82 to
230 (164), Sobel 79 to 117 (117). `ycbcr`'s products by 16-bit constants
were each the general 32-bit multiply (three `pmpyshr2` on the two
I-units), its pipelined loop now 10 groups for 57 instructions where
gcc's has 19 for 87; `blur`'s loop did not pipeline: its loads at
`b + i + d` (three adds for nine loads, no displacements) were no
induction pointers the versioning could separate from the store, and
one register for its running sum bound the interval; with nine
post-incremented pointers, a balanced sum and renamed values it pipelines
at 5 cycles a pixel (gcc: 6 groups, not pipelined).

Open findings of the run: the kernel's floating-point software assist
faults (emulated, correct, slow) come from `tests/builtins.rv`, which
computes with subnormals on purpose, and from programs not attributed
yet (the kernel prints five per five seconds; a match of the addresses
pointed at `tests/swp.rv`, whose data has none, unconfirmed). The rivr
built for IA-64 (`make cross`, under qemu) picks other registers than
the one built for the host for the same input (both deterministic,
both correct); unexplained so far, maybe floating-point contraction in
the compiler's own heuristics by gcc for IA-64. Two JIT tests
(`loops`, `longbranch`) failed once in one suite run under qemu and
passed in the next two.

`tests/bench/qemu-insns.sh TARGET` counts the executed instructions of the
benchmark tests under qemu user mode for any target (the plugin
`tests/bench/insns.cc`; `PROFILE=1` adds the counts per function in
`build/bench/insns-TARGET/`): a measure for comparing builds of one target
where neither the machine nor a cycle model is at hand; `QEMU` names another
qemu (32-bit SPARC V8+: `qemu-sparc32plus` with `QEMU_CPU` and
`RIVR_FLAGS="--cpu ultrasparc3"`, its plugin header in `QEMU_INC`).

`tests/bench/i860-time.sh` runs them in one boot of Linux/i860 on MAME,
each linked at its own address, and prints each one's executed
instructions from MAME's per-address profile (`I860_PROFILE`), of them
in delay slots and `nop`s, its emulated run time in microseconds (fork to
exit, the guest's 82380 clock source at 2 µs), the `.text` bytes and
their `nop`s. MAME does not count the instructions it runs in delay
slots: `tests/i860/insns.cc` adds them, with every `br`, `call`, `calli`,
`bri` and `bla`, and with `bc.t`/`bnc.t` when taken, their taken counts
from the flow into their fall addresses. MAME charges every instruction
and every dual-mode pair the same two clocks at 40 MHz, so these count
issued instructions, not the machine's clocks (no latencies, interlocks
or cache misses). The run time includes the kernel's share (exec, page
faults, timer) and varies by up to 2% with the program's place in the
batch; the instruction counts are exact.

Without the machine, `tests/bench/qemu-ia64.sh` runs the benchmark tests
under qemu-ia64 with the `tests/bench/ia64cycles.cc` plugin: executed
instruction groups issue in order once the registers they read are ready
(latencies as the scheduler models them), two bundles a cycle; no caches,
branch prediction or port conflicts; check loads hit the ALAT (they wait
for the advanced load's data, as IA-32 EL relies on). It follows the measured changes in
direction but exaggerates them (SHA-256: e371539 to the `unpack4.l`
rotate 1.21x the cycles, the machine 1.08x the time); `PROFILE=1` adds
the modeled cycles per function (`build/bench/qemu-ia64/T.prof`). Modeled cycles
(millions) of the tests at `-O1` through the IA-64 steps:

| test | first | scheduling | hints to pipelining | store-load | rotates, latencies | `pmpyshr2` |
|---|---:|---:|---:|---:|---:|---:|
| sha256 | 55.43 | 49.91 | 61.09 | 61.09 | 43.12 | 43.12 |
| dhrystone | 0.18 | 0.15 | 0.14 | 0.14 | 0.14 | 0.14 |
| coremark | 8.35 | 7.59 | 7.71 | 7.63 | 7.63 | 6.31 |
| richards | 39.95 | 38.54 | 41.88 | 41.41 | 41.41 | 41.41 |
| linpack | 33.60 | 25.96 | 25.96 | 25.43 | 25.43 | 25.43 |
| scimark | 25.34 | 19.58 | 17.79 | 15.86 | 15.86 | 15.86 |
| image | 2.16 | 0.77 | 0.76 | 0.77 | 0.77 | 0.70 |
| utf8 | 13.88 | 1.01 | 1.00 | 1.02 | 1.02 | 0.90 |
| adler32 | 4.48 | 2.89 | 2.72 | 2.72 | 2.72 | 2.04 |
| vector | 4.15 | 0.88 | 0.68 | 0.67 | 0.67 | 0.63 |
| mul32 | 1.88 | 1.43 | 1.37 | 1.36 | 1.36 | 1.17 |

Prefetching (now `-O3`) is neutral in the model, which has no caches: the
`lfetch`es fill free slots (LINPACK and SciMark the same cycles, LINPACK
3.9% more slots; SHA-256, UTF-8, Adler-32 and the vector test at most
0.2% more cycles). Its effect needs the machine. The levels, in modeled
cycles (millions):

| test | `-O0` | `-O1` | `-O2` | `-O3` |
|---|---:|---:|---:|---:|
| sha256 | 68.88 | 48.77 | 43.12 | 43.15 |
| dhrystone | 1.33 | 0.67 | 0.14 | 0.14 |
| coremark | 16.59 | 7.32 | 6.31 | 6.31 |
| richards | 52.42 | 41.83 | 41.41 | 40.69 |
| linpack | 35.61 | 25.92 | 25.43 | 25.35 |
| scimark | 24.81 | 20.02 | 15.86 | 15.24 |
| image | 1.34 | 0.72 | 0.70 | 0.70 |
| utf8 | 1.19 | 0.86 | 0.90 | 0.92 |
| adler32 | 3.79 | 2.27 | 2.04 | 2.04 |
| vector | 1.10 | 0.87 | 0.63 | 0.63 |
| mul32 | 2.49 | 1.19 | 1.17 | 1.17 |

With `87d0e6e`..`fe4b423` (post-increment load speculation via non-updating
`ld.a` + post-inc `ld.c.clr`, `pmpy2.r` and half-width `pmpyshr2` for narrow
32-bit multiplies, `tbit` + predicated ALU/select folding, `br.cloop` latch
folding, shared doubled word for constant 32-bit rotates), `-O2` modeled cycles
in `tests/bench/qemu-ia64.sh` drop further from `21cf735`: `linpack` 16.95M to
**14.33M** (-15.5%; `daxpy_ur` -23.8%), `coremark` 4.88M to **4.15M** (-14.8%;
`calc_func` -25.5%, `crcu16` -21.9%), `adler32` 1.30M to **1.16M** (-11.0%;
`adler32_sums` -36.6%), `image` -1.6%, `scimark` -1.5%, and `sha256` -1.4%
(`sha256_blocks` -3.0%, bundles -5.6%).

The bundling, register, loop, call and scheduling steps at `-O2`, in
modeled cycles (millions; the qemu model has no branch prediction, so
counted loops show only their setup):

| test | before | bundling per cycle | template pairs | 32-bit counted loops | shrink-wrapping | superblocks | renaming | tail duplication | total |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| sha256 | 43.120 | 43.152 | 43.152 | 43.185 | 43.185 | 43.185 | 43.087 | 43.087 | -0.1% |
| dhrystone | 0.142 | 0.142 | 0.142 | 0.142 | 0.142 | 0.140 | 0.122 | 0.122 | -14.1% |
| coremark | 6.250 | 6.212 | 6.212 | 6.389 | 6.384 | 6.367 | 6.328 | 6.294 | +0.7% |
| richards | 41.406 | 41.048 | 41.048 | 41.048 | 40.938 | 39.194 | 37.894 | 37.445 | -9.6% |
| linpack | 25.428 | 25.427 | 25.427 | 20.404 | 20.376 | 20.316 | 19.822 | 19.822 | -22.0% |
| scimark | 15.857 | 15.853 | 15.853 | 15.827 | 15.827 | 15.806 | 15.579 | 15.581 | -1.7% |
| image | 0.702 | 0.702 | 0.702 | 0.698 | 0.698 | 0.697 | 0.698 | 0.698 | -0.6% |
| utf8 | 0.900 | 0.898 | 0.898 | 0.887 | 0.887 | 0.878 | 0.869 | 0.866 | -3.8% |
| adler32 | 2.038 | 2.038 | 2.038 | 2.039 | 2.039 | 2.038 | 2.024 | 2.024 | -0.7% |
| vector | 0.629 | 0.629 | 0.629 | 0.627 | 0.627 | 0.627 | 0.618 | 0.618 | -1.8% |
| mul32 | 1.171 | 1.171 | 1.171 | 1.171 | 1.171 | 1.171 | 1.131 | 1.131 | -3.4% |

### SPARC

On an Oracle UltraSPARC T4 (Niagara 4, `sparc64` big-endian, 1 socket × 8 cores
× 8 threads, parallel across 8 physical cores without SMT siblings), rivr `-O2
--cpu niagara4` (VIS 3, FMAF, CBcond, prefetch, 32 double FP regs, `P_TAIL`,
`foldsData`, `BPr`/`MOVR`, `ASI_PRIMARY_LITTLE`, `bmask` dedup, VIS cost model,
branchless `UAddSat`, multi-step LFTR, and 8 KiB page-non-crossing inner loop
placement) against GCC 15.2.0 (default `-O2` is `-m64 -mcpu=v9 -mtune=niagara4`;
`-O3 -mcpu=native` enables `niagara4` with VIS 3, CBcond, and FMAF):

| UltraSPARC T4 (`sparc64`, `--cpu niagara4`) | rivr `-O2` scalar | gcc `-O2` (`v9`) | rivr `-O2` `vec` (`vis3`) | gcc `-O3 -mcpu=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 92.9 (1.52x) | 61.0 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 12329 (1.91x) | 6477 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 866 / 877 / 806 | 732 / 640 / 600 | 872 / 882 / 2697 | 857 / 638 / 2788 |
| UTF-8 latin1 / valid-a / valid-m | 655 / 860 / 172 | 646 / 725 / 160 | 594 / 873 / 171 | 681 / 877 / 176 |
| Adler-32 bytes / sums (MB/s) | 1317 / 834 | 856 / 642 | 1314 / 832 | 851 / 637 (zlib 1446) |
| image rgba-y / planar-y / ycbcr / blend | 320 / 338 / 67 / 307 | 59 / 165 / 60 / 301 | 320 / 338 / 65 / 307 | 58 / 167 / 60 / 310 |
| image adds / thresh / blur / sobel | 211 / 778 / 162 / 97 | 510 / 618 / 188 / 111 | 212 / 821 / 166 / 110 | 573 / 720 / 189 / 102 |
| LINPACK 100 / 100-u / 500 / 500-u | 1036 / 981 / 961 / 985 | 831 / 895 / 887 / 852 | 1029 / 1003 / 1022 / 1022 | 853 / 916 / 986 / 983 |
| SciMark FFT / SOR / MC / sparse / LU | 438 / 514 / 232 / 704 / 961 | 415 / 387 / 47 (122 scalar) / 659 / 837 | 445 / 516 / 233 / 691 / 1027 | 439 / 523 / 59 / 744 / 824 |
| SciMark composite (MFLOPS) | 570 (1.22x `-O2`, 1.10x `-O3`) | 469 | 583 (1.13x `-O3`) | 518 (assoc 578) |
| CoreMark workloads (iter/s) | 10741 (1.17x `-O2`, 1.10x `-O3`) | 9203 | 10903 (1.12x `-O3`) | 9745 |
| Richards (ms, lower is better) | 196.6 (1.01x `-O2`) | 198.3 | 196.9 | 194.2 |
| nn16 matvec / matmul / relu / gelu / sm | 48 / 48 / 39 / 8 / 5 | — | 49 / 48 / 38 / 8 / 5 | — |

On UltraSPARC T4, any taken branch (`CBcond`, `BICC`, `BPr`) that crosses an
8 KiB page boundary (`(pc >> 13) != (target >> 13)`) suffers a 99.9% branch
misprediction (~26 cycles per taken crossing, verified with `perf stat` and a
page-boundary offset sweep). That caused the earlier CoreMark (6698) and scalar
LINPACK rolled `100`/`500` (401/374) cliffs (and still hits GCC on `blur` 62
and `MC` 47/59). Setting `SparcEmitter::loopLine() = 8192` for `cbcond` and
propagating `Obj::textAlign` into `.o` `.text` alignment keeps innermost loops
inside a single 8 KiB page, lifting CoreMark to **10903 iter/s** (1.12x GCC
`-O3`), scalar LINPACK `100`/`500` to **1036 / 961 MFLOPS** (2.6x), vec LINPACK
to **1029 / 1022 MFLOPS**, SHA-256 to **92.9 MB/s** (1.52x GCC `-O2`), and
SciMark composite to **583 MFLOPS** (1.13x GCC `-O3`).

### Alpha

On a Digital AlphaPC 164LX (21164A, EV56 with BWX, 600 MHz, one core,
Linux 7.2), gcc 16.2 `-O2` (its default `-mcpu=ev56`, rivr's baseline),
`REMOTE=user@alphapc REMOTE_LOCK=~/.rivr-alpha.lock tests/bench/remote.sh`,
rivr `-O2` scalar against C `-O2` (master fce4236 and cd10bc4; UTF-8
ascii 1.32x and Adler-32 bytes 1.19x besides):

| benchmark | rivr `-O2` | gcc `-O2` | vs gcc |
|---|---:|---:|---:|
| Dhrystone (DMIPS) | 3167 | 968 | 3.28x |
| SHA-256 (MB/s) | 9.5 | 10.8 | 0.88x |
| image rgba-y / planar-y / ycbcr (Mpixel/s) | 11 / 12 / 5 | 17 / 29 / 10 | 0.65x / 0.41x / 0.50x |
| image blend / blur / sobel (Mpixel/s) | 15 / 19 / 14 | 20 / 26 / 28 | 0.75x / 0.73x / 0.50x |
| image adds / thresh (Mpixel/s) | 48 / 63 | 40 / 64 | 1.20x / 0.98x |
| UTF-8 valid-m (MB/s) | 36 | 41 | 0.88x |
| Adler-32 sums (MB/s) | 34 | 39 | 0.87x |
| LINPACK 100 / 100-u (MFLOPS) | 72 / 69 | 52 / 88 | 1.38x / 0.78x |
| LINPACK 500 / 500-u (MFLOPS) | 44 / 42 | 35 / 55 | 1.26x / 0.76x |
| SciMark composite (MFLOPS) | 63 | 70 | 0.90x |
| SciMark FFT / SOR / MC / sparse / LU | 41 / 119 / 24 / 60 / 70 | 55 / 138 / 30 / 74 / 51 | |
| CoreMark workloads (iter/s) | 1287 | 1470 | 0.88x |
| Richards (ms, C++ `-O2`) | 949 | 758 | 0.80x |

The image kernels lost to the multiplier. GCC's code multiplies
by the constants of `rgba-y` and `planar-y` through `s4addl`/`s4subl`/`s8subl`
chains and by variables with `mull`; rivr used `mulq`, which holds the
21164's multiplier for 8 cycles (`mull` 4): three per pixel were 24 cycles
of the about 50 `planar-y` took (gcc about 20). Constant products of up to
four signed digits are now chains with the scaled subtracts, and 32-bit
products are `mull` (the Alpha backend above). With them, shifts by 1 to 3
as adds and the sign widths below (fcd13c5, one run of rivr's rows against
the gcc rows above): rgba-y 18 (1.06x), planar-y 21 (0.72x), ycbcr 8
(0.80x), blend 19 (0.95x), adds 49, thresh 63, blur 19 (0.73x), sobel 15
(0.54x), Adler-32 sums 43 (1.10x). blur and sobel take about gcc's
instructions per pixel (sobel 38 against 36); what they lost was issue
order, as SHA-256's, LINPACK's unrolled loops and the other suites':
without a model nothing was scheduled. The `ev5` model (CPU models above)
schedules Alpha code by default since; not yet timed on the machine. `sobel` sign-extended `gx`, `gy` and their sum for the compares
(`addl x, zero`, three per pixel; GCC needs none, signed overflow being
undefined in C): their sign width (13 bits from the byte loads) removes
them, on every 64-bit target (RISC-V's `addiw` likewise).

### MIPS

On a Creator CI20 (Ingenic JZ4780, dual-core XBurst V4.15 MIPS32r2, 1.2 GHz,
64 KiB L1i/L1d per core, 256 KiB L2, `mipsel` o32, Linux 7.3.5-t2), `gcc (T2) 16.2.0`,
`REMOTE=user@192.168.1.248 RUNS=20000000 make bench` (best of 2; `linpack` best
of 5). Levels: gcc's default is `-mabi=32 -march=mips32r2 -mel -mhard-float`,
matched by rivr `--target mipsel -O2 --cpu mips32r2` (rivr's o32 baseline is
MIPS II; `--cpu mips32` / `+r1` adds `mul`, `clz`, `movz`/`movn`/`movf`/`movt`,
`pref` and hardware FPU interlocks; `--cpu mips32r2` / `+r2` adds `rotr`/`rotrv`,
`wsbh`, `seb`/`seh`, `ext`/`ins`, FP `madd`/`msub` and indexed FP loads/stores):

| benchmark | rivr `mips32` | rivr `mips32r2` | gcc `-O2` | gcc `-O3` native | `mips32r2` vs gcc `-O2` |
|---|---:|---:|---:|---:|---:|
| SHA-256 (MB/s) | 17.1 | 20.1 (blocks 20.2) | 15.9 | — | 1.26x |
| Dhrystone (DMIPS) | 5261 | 5380 | 1652 | — | 3.26x |
| UTF-8 ascii / count / lead (MB/s) | 113 / 250 / 101 | 113 / 243 / 101 | 116 / 116 / 89 | 116 / 116 / 183 | 0.97x / 2.09x / 1.13x |
| UTF-8 latin1 / valid-a / valid-m (MB/s) | 119 / 113 / 60 | 121 / 115 / 59 | 99 / 116 / 65 | 100 / 116 / 68 | 1.22x / 0.99x / 0.91x |
| Adler-32 bytes / sums (MB/s) | 238 / 143 | 227 / 168 | 144 / 116 | 144 / 116 | 1.58x / 1.45x |
| image rgba-y / planar-y / ycbcr (Mpixel/s) | 33 / 31 / 19 | 41 / 39 / 22 | 36 / 36 / 19 | 36 / 36 / 19 | 1.14x / 1.08x / 1.16x |
| image blend / adds / thresh (Mpixel/s) | 38 / 66 / 95 | 38 / 65 / 92 | 37 / 56 / 94 | 37 / 56 / 93 | 1.03x / 1.16x / 0.98x |
| image blur / sobel (Mpixel/s) | 21 / 25 | 33 / 25 | 36 / 27 | 38 / 26 | 0.92x / 0.93x |
| LINPACK 100 / 100-u (MFLOPS) | 53 / 53 | 52 / 51 | 51 / 53 | 51 / 53 | 1.02x / 0.96x |
| LINPACK 500 / 500-u (MFLOPS) | 48 / 48 | 47 / 47 | 45 / 46 | 45 / 46 | 1.04x / 1.02x |
| SciMark composite (MFLOPS) | 51 | 51 | 47 | 47 | 1.09x |
| SciMark FFT / SOR / MC / sparse / LU | 41 / 85 / 35 / 44 / 52 | 39 / 84 / 34 / 45 / 50 | 38 / 78 / 29 / 41 / 48 | 38 / 81 / 28 / 41 / 48 | |
| CoreMark workloads (iter/s) | 2466 | 2530 | 2543 | 2568 | 0.99x |
| Richards (ms, C++ `-O2`, lower is better) | 623.2 | 607.6 | 528.1 | 526.0 | 0.87x |
| nn16 mv / mm / relu / gelu / softmax | 36 / 39 / 29 / 2 / 2 | 38 / 40 / 29 / 2 / 2 | n/a (no `_Float16`) | — | — |

Enabling the full MIPS32r1/r2 instruction set (`mul`, `clz`, `movz`/`movn`,
`movf`/`movt`, `ext`/`ins`, FP `madd`/`msub`, indexed FP loads, and removing
MIPS II FPU hazard `nop`s), adding the 24K-class `m32` cost table (`mulDigits = 2`
for pipelined 3-register `mul`), folding o32 global `%lo(sym)` offsets outside
loops (`MF_DATA`, hoisting `P_LA` inside loops), narrowing masked 64-bit
constant right-shifts in `comp/legalize.cc`, breaking in-loop anti-dependences
in `codegen/regalloc.cc`, merging single-predecessor fall-through blocks in
`codegen/emit.cc`, and filling delay slots (`FILL_TARGET | FILL_ALWAYS` and
base-`addiu` displacement adjustment in `codegen/delay.cc`) over the earlier
`+r2` baseline (`e9513e9`): SHA-256 17.8 to **20.1 MB/s** (+12.9%, 1.26x gcc),
Dhrystone 5203 to **5380 DMIPS** (3.26x gcc), UTF-8 count 160 to **243 MB/s**
(+51.9%, 2.09x gcc), Adler-32 sums 81 to **168 MB/s** (+107.4%, 1.45x gcc),
image rgba-y 32 to **41** (1.14x gcc), planar-y 27 to **39** (+44.4%, 1.08x
gcc), ycbcr 13 to **22** (+69.2%, 1.16x gcc), blend 28 to **38** (+35.7%,
1.03x gcc), blur 20 to **33** (+65.0%, 0.92x gcc), sobel 19 to **25** (+31.6%,
0.93x gcc), SciMark composite 47 to **51 MFLOPS** (+8.5%, 1.09x gcc), CoreMark
2155 to **2530 iter/s** (+17.4%, 0.99x gcc), Richards 633.5 to **607.6 ms**
(0.87x gcc).

### i386

The x86-64 host (AMD Ryzen 9 9950X3D, CPU 14 pinned) runs i386 code
natively: `tests/bench/kernels.sh` with `RIVR="build/rivr --target i386"`
against gcc 16.1 `-m32`, first the baselines (rivr's x87 code, gcc
`-march=i486 -mpc64`, whose x87 code rounds at 53 bits but keeps the
extended exponent range and rounds no f32 result; with plain extended
precision SciMark's Monte Carlo result differs from rivr's), then SSE2
(rivr `--cpu +sse2`, gcc `-march=pentium4 -mfpmath=sse`; both
IEEE). rivr's "vec" uses the extension's vector unit (none at the
baseline); gcc's -O3 column is `-march=native` (AVX-512) and not
comparable. Dhrystone by hand with 10^8 runs.

On an AMD Am5x86-WB (133 MHz, 486 class with a 16 KB write-back cache,
53 MB RAM, NFS root) the objects build here: rivr `--target i386`, the C++
side by gcc 16.1 `-m32 -march=i486`; the machine linked them (its gcc 15.2,
glibc 2.43, minutes for the driver alone), too slow for the compiles and
too small for SHA-256's 64 MiB. Its static glibc and gcc runtime, copied
to the host, let the host link the next runs.
Richards, ms per 1000000 idle task runs (lower is better):

| Am5x86-WB | Richards ms | vs gcc `-O2` |
|-----------|------------:|-------------:|
| rivr `-O2` | 6724.7 | 0.98x |
| gcc `-O2` without vectorizing | 6134.5 | 1.07x |
| gcc `-O2` | 6580.3 | 1.00x |
| gcc `-O3 -march=i486` | 5880.5 | 1.12x |

The kernel suites take 18 to 42 minutes each there (estimated from their
host times at Richards' ratio); scaled down, one run per build, built and
linked on the host:

| Am5x86-WB | rivr `-O2` | gcc `-O2` | vs gcc |
|-----------|-----------:|----------:|-------:|
| SHA-256, 4 MiB (MB/s) | 1.1 | 1.3 | 0.88x |
| Dhrystone, 5000000 runs (Dhry/s) | 243814 | 125574 | 1.94x |
| Dhrystone DMIPS | 138.8 | 71.5 | |

After the reload folding (48315c6) the same machine with a Pentium Pro
(233 MHz, 1 MB L2, 115 MB RAM, the same NFS root): rivr
`--cpu i686` against gcc 16.1 `-O2 -march=pentiumpro` (both with
`cmov`), built and linked on the host against that system's static
glibc, one run per build (`BENCH_RUNS=1` for Richards):

| Pentium Pro | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|-------------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 1913.2 | 1818.9 | 0.95x | 1735.8 |
| SHA-256, 4 MiB (MB/s) | 5.2 | 5.8 | 0.89x | |
| Dhrystone, 5000000 runs (Dhry/s) | 3096230 | 688401 | 4.50x | |
| Dhrystone DMIPS | 1762.2 | 391.8 | | |
| CoreMark workloads, best of 2 (iter/s) | 661 | 876 | 0.75x | 887 |

The same CoreMark binary reaches 0.95x of gcc on the Zen 5 host. rivr's
hot code is 13.4 KB (`calc_func` 6.5 KB with the matrix and state
benchmarks inlined) against gcc's 9.4 KB, beyond the Pentium Pro's 8 KB
instruction cache. Its counters (one run each) put the loss into the
instructions, not the fetch: 7.00 G cycles and 8.85 G instructions
against gcc's 5.29 G and 6.83 G (IPC 1.26 and 1.29), 53 M against 14 M
instruction fetch stall cycles, 64 M against 77 M mispredicted branches.

Executed instructions of that CoreMark build (`tests/bench/coremark.c`
with `BENCH_RUNS=1`, `--cpu i686` against gcc 16.1 `-O2
-march=pentiumpro`, the same on the host as on the Pentium Pro; gcc's
code also linked into rivr's slot for its profile), in millions, by
area: rivr's `calc_func` holds the matrix and state benchmarks inlined
(gcc's `matrix_*`, `core_bench_state`, `calc_func`), the CRC is gcc's
`crc16`, `crcu16` and `crcu32` (gcc's `-foptimize-crc`, on at `-O2`,
replaces CoreMark's bitwise loop by a table; rivr has no such
recognition), the list `core_bench_list`, `core_list_mergesort`,
`cmp_idx` and `cmp_complex`:

| step | total | matrix + state | `core_state_transition` | CRC | list |
|---|---:|---:|---:|---:|---:|
| gcc `-O2` | 6832 | 2334 | 1519 | 821 | 2122 |
| rivr before | 8849 | 3499 | 1719 | 1160 | 2428 |
| `lea` padding | 8458 | 3114 | 1719 | 1160 | 2423 |
| `test` of a condition's `and`, known widths | 8294 | 3106 | 1719 | 1013 | 2414 |
| narrowed loads | 8237 | 3106 | 1719 | 1013 | 2357 |
| i386 absolute jump tables | 8187 | 3106 | 1669 | 1013 | 2357 |
| reloads before loops | 8129 | 3046 | 1669 | 1013 | 2359 |
| unrolling bounded by registers | 7877 | 2795 | 1669 | 1013 | 2359 |

An AMD K5 model 0 (SSA/5, 100 MHz, no `cmov`, 51 MB RAM) in the same
machine: rivr `--cpu i586` against gcc `-march=i586` (neither has a K5
model; both schedule for the Pentium), best of 2:

| AMD K5 | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|--------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 4565.8 | 3558.0 | 0.78x | 3553.9 |
| SHA-256, 4 MiB (MB/s) | 2.2 | 2.1 | 1.04x | |
| Dhrystone, 5000000 runs (Dhry/s) | 358374 | 236491 | 1.52x | |
| Dhrystone DMIPS | 204.0 | 134.6 | | |

UTF-8 kernels on the K5 (MB/s, one run per build, `BENCH_RUNS=1`):

| AMD K5 | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|--------|------:|------:|-----:|-------:|------------:|------------:|
| rivr `-O2` | 22 | 14 | 8 | 8 | 22 | 7 |
| gcc `-O2` | 24 | 13 | 8 | 9 | 24 | 9 |
| gcc `-O3` | 24 | 13 | 23 | 9 | 24 | 10 |

An Intel Pentium (P54C, model 2, 200 MHz, no MMX, 51 MB RAM) in the same
machine, master 3bade7e (after the CoreMark instruction count work): rivr
`--cpu i586` against gcc `-march=pentium`, best of 2:

| Pentium | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|---------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 2647.9 | 2113.6 | 0.80x | 2097.0 |
| SHA-256, 4 MiB (MB/s) | 3.0 | 3.4 | 0.88x | |
| Dhrystone, 5000000 runs (Dhry/s) | 488219 | 317089 | 1.54x | |
| Dhrystone DMIPS | 277.9 | 180.5 | | |
| CoreMark workloads (iter/s) | 342 | 424 | 0.81x | 432 |
| Richards ms after block placement and tail calls (915770f) | 2545.2 | 2108.3 | 0.83x | 2090.3 |
| Richards ms after tail duplication and Wu-Larus probabilities (586e15f) | 2363.2 | 2106.2 | 0.89x | 2089.9 |

All suites that fit its memory (51 MB with zram), master 6691291 (block
placement and tail calls), rivr `--cpu i586` against gcc `-march=pentium`,
best of 2 (results in whole units, so small values are coarse):

| Pentium | rivr `-O2` | gcc `-O2` | vs gcc |
|---------|-----------:|----------:|-------:|
| SHA-256, 4 MiB (MB/s) | 3.0 | 3.4 | 0.90x |
| Dhrystone, 5000000 runs (Dhry/s) | 536320 | 313330 | 1.71x |
| CoreMark workloads (iter/s) | 336 | 422 | 0.80x |

| Pentium (MB/s) | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|----------------|------:|------:|-----:|-------:|------------:|------------:|
| rivr `-O2` | 19 | 13 | 15 | 16 | 19 | 9 |
| gcc `-O2` | 31 | 19 | 16 | 16 | 27 | 13 |
| gcc `-O3` | 31 | 19 | 37 | 16 | 31 | 14 |

| Pentium (MFLOPS) | FFT | SOR | MC | sparse | LU | composite |
|------------------|----:|----:|---:|-------:|---:|----------:|
| rivr `-O2` (x87) | 3 | 13 | 5 | 7 | 8 | 7 |
| gcc `-O2` | 4 | 32 | 7 | 10 | 12 | 13 |
| gcc `-O3` | 4 | 33 | 7 | 10 | 12 | 13 |

nn16 (rivr only, gcc lacks `_Float16` without SSE2): matvec 4, matmul 4
MFLOPS, relu 3 Melem/s, gelu and softmax below 1 Melem/s.

An IDT WinChip 2 (Centaur, 240 MHz, in order, MMX and 3DNow!, no `cmov`,
115 MB RAM) in the same machine, master a61558b: rivr `--cpu i486` (its
in-order single-issue model) against gcc `-march=winchip2` (the i486
instruction set with MMX and 3DNow!, WinChip tuning), best of 2:

| WinChip 2 | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|-----------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 2443.3 | 2425.5 | 0.99x | 2402.2 |
| SHA-256, 4 MiB (MB/s) | 2.5 | 2.6 | 0.96x | |
| Dhrystone, 5000000 runs (Dhry/s) | 551135 | 346585 | 1.59x | |
| CoreMark workloads (iter/s) | 411 | 480 | 0.86x | 477 |

| WinChip 2 (MB/s) | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|------------------|------:|------:|-----:|-------:|------------:|------------:|
| rivr `-O2` | 25 | 23 | 13 | 12 | 25 | 9 |
| gcc `-O2` | 28 | 20 | 13 | 12 | 25 | 11 |
| gcc `-O3` | 28 | 20 | 35 | 12 | 28 | 12 |

The WinChip 2 again at 225 MHz (3x 75 MHz; the bus of the 240 MHz run
not recorded), master 8a3ca50, now at gcc's level: rivr `--cpu
i486+3dnow` (the i486 model, MMX and 3DNow!) against `-march=winchip2`,
best of 2: Richards 2629.0 ms (0.98x, gcc 2588.1), SHA-256 2.3 MB/s
(0.96x, gcc 2.4), Dhrystone 648739 Dhry/s (1.86x, gcc 348367), CoreMark
387 iter/s (0.86x, gcc 451); UTF-8 ascii 24, count 22, lead 69, latin1
16, valid ASCII 24, valid mixed 9 MB/s (gcc 27, 20, 16, 16, 24, 10);
SciMark FFT 10, SOR 20, MC 5, sparse 11, LU 21, composite 13 MFLOPS
(0.68x; gcc 17, 34, 7, 18, 19, 19).
Richards scheduled for the Pentium instead (`--cpu i586+3dnow`, the same
instructions): 2719.8 ms against gcc's 2592.4 (0.95x), 3.4% slower than
the `i486` model's schedule: the WinChip wants the single-issue model.

An AMD K6-III (600 MHz, out of order, MMX and 3DNow!, no `cmov`, 494 MB
RAM) in the same machine, master b52c0fb: rivr `--cpu i586+mmx+3dnow` (no
K6 model; the Pentium's schedule) against gcc `-march=k6-3`, best of 2:

| K6-III | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|--------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 689.7 | 602.2 | 0.87x | 596.0 |
| SHA-256, 4 MiB (MB/s) | 9.5 | 9.5 | 1.00x | |
| Dhrystone, 5000000 runs (Dhry/s) | 8317040 | 1709742 | 4.86x | |
| CoreMark workloads (iter/s) | 1763 | 1858 | 0.95x | 1819 |

| K6-III (MB/s) | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|---------------|------:|------:|-----:|-------:|------------:|------------:|
| rivr `-O2` (MMX) | 74 | 68 | 68 | 39 | 97 | 35 |
| gcc `-O2` | 128 | 40 | 47 | 37 | 128 | 36 |
| gcc `-O3` | 128 | 40 | 67 | 39 | 128 | 42 |

| K6-III (MFLOPS) | FFT | SOR | MC | sparse | LU | composite |
|-----------------|----:|----:|---:|-------:|---:|----------:|
| rivr `-O2` (x87) | 16 | 32 | 13 | 30 | 42 | 27 |
| gcc `-O2` | 44 | 152 | 23 | 90 | 89 | 79 |
| gcc `-O3` | 44 | 155 | 23 | 80 | 89 | 78 |

The same K6-III with the `k6` model (out of order, not scheduled; then
implying 3DNow!, as `--cpu k6+3dnow` now), master 063e161 (with the x87
rounding slots, which change only SciMark here), one run of best of 2:

| K6-III, `--cpu k6` | rivr `-O2` | gcc `-O2` | vs gcc |
|--------------------|-----------:|----------:|-------:|
| Richards ms (lower is better) | 640.7 | 602.7 | 0.94x |
| SHA-256, 4 MiB (MB/s) | 9.2 | 9.5 | 0.98x |
| Dhrystone, 5000000 runs (Dhry/s) | 7891281 | 1699850 | 4.64x |
| CoreMark workloads (iter/s) | 1705 | 1858 | 0.92x |
| UTF-8 ascii, count, lead, latin1, valid ASCII, valid mixed (MB/s) | 97, 69, 69, 40, 97, 35 | 127, 40, 49, 39, 127, 36 | |
| SciMark FFT, SOR, MC, sparse, LU, composite (MFLOPS) | 16, 33, 12, 30, 50, 28 | 44, 152, 23, 89, 89, 79 | 0.35x |

Again with `--cpu k6+3dnowext` (the K6-III+'s level), master ad74f49
(x87 contraction, vector spill slots, byte permutes), one run of best of
2: Richards 640.9 ms (0.94x, gcc 602.3), SHA-256 9.2 MB/s (0.98x),
Dhrystone 7904131 Dhry/s (4.68x), CoreMark 1703 iter/s (0.92x), UTF-8 as
before (ascii 97, count 69, lead 71, latin1 39, valid 97, mixed 35 MB/s);
SciMark FFT 22, SOR 37, MC 14, sparse 40, LU 97, composite 42 MFLOPS
(0.53x, gcc 44, 151, 23, 89, 86, 79): LU 50 to 97, ahead of gcc's 86, by
the x87 contraction.

Again at that level, master 58ceab8 (`emms` placed where the MMX code
ends, x87 excess precision by default), one run of best of 2: Richards
642.3 ms (0.94x, gcc 606.7), SHA-256 9.2 MB/s (0.98x, gcc 9.5),
Dhrystone 8005256 Dhry/s (4.72x, gcc 1694302), CoreMark 1703 iter/s
(0.92x, gcc 1858), UTF-8 as before (ascii 97, count 69, lead 67, latin1
40, valid 97, mixed 35 MB/s; gcc 127, 40, 47, 39, 127, 36); SciMark FFT
42, SOR 135, MC 21, sparse 72, LU 103, composite 75 MFLOPS (0.95x, gcc
44, 152, 23, 89, 88, 79): from 0.53x by the excess precision (FFT 22 to
42, SOR 37 to 135, sparse 40 to 72), LU ahead of gcc.

A Cyrix MII (6x86MX core, 225 MHz: 3x 75 MHz, 115 MB RAM; CPUID cmov
and mmx, fcomi and fcmov checked on the chip) in the same machine, master
7f7f509: rivr `--cpu i686+mmx` (no Cyrix model; the 6x86 core issues out of
order with register renaming and speculation, as the `i686` model assumes:
unscheduled, the Pentium
Pro's costs) against gcc `-march=pentium2` (the same instruction set),
best of 2:

| MII | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|-----|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 2148.8 | 1873.7 | 0.87x | 1832.7 |
| SHA-256, 4 MiB (MB/s) | 3.9 | 4.5 | 0.88x | |
| Dhrystone, 5000000 runs (Dhry/s) | 2336890 | 506086 | 4.62x | |
| CoreMark workloads (iter/s) | 485 | 576 | 0.84x | 526 |
| UTF-8 ascii, count, lead, latin1, valid ASCII, valid mixed (MB/s) | 35, 33, 45, 25, 36, 12 | 42, 27, 22, 21, 35, 14 | | 42, 27, 44, 21, 35, 16 |
| SciMark FFT, SOR, MC, sparse, LU, composite (MFLOPS) | 6, 8, 4, 10, 23, 10 | 11, 28, 7, 24, 23, 19 | 0.53x | 11, 33, 7, 24, 23, 20 |

At 3.5x 67 MHz (234 MHz) the chip ran unstably: SciMark crashed there
and Richards took 2720.5 ms; those runs are discarded.
Richards' `richards()` executed an `emms` before each indirect task call
(13.2 million; MMX code before the scheduler loop leaves the x87
stackifier's state "maybe dirty" at the loop head), but built without
MMX (`--cpu i686`, no `emms`) it keeps the same ratio: 2122.9 against
1854.7 ms (0.87x), so the `emms` cost little here; rivr executes 4% more
instructions than gcc (824 against 790 million under qemu), the rest of
the gap is not analyzed. Since `X86::placeEmms` the one `emms` follows
the MMX stores before the loop (3 executed, 811 million instructions;
not measured on the MII yet).

A Rise mP6 (CPUID `RiseRiseRise` family 5 model 2, 250 MHz, 494 MB
RAM; CPUID flags only fpu, tsc and mmx: no `cmov`, no `cmpxchg8b`) in the
same machine, master cc623c3 (the x87 excess precision default): rivr
`--cpu i586+mmx` against gcc `-march=pentium-mmx` (neither has a Rise
model; both schedule for the Pentium), best of 2:

| Rise mP6 | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|----------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 1916.3 | 1645.0 | 0.86x | 1629.7 |
| SHA-256, 64 MiB (MB/s) | 5.7 | 5.6 | 1.03x | |
| Dhrystone, 5000000 runs (Dhry/s) | 757535 | 560350 | 1.35x | |
| CoreMark workloads (iter/s) | 654 | 779 | 0.84x | 771 |

UTF-8 kernels (MB/s; rivr's with MMX): ascii 40, count 45, lead 63,
latin1 15, valid ASCII 40, valid mixed 15 (gcc 48, 34, 14, 14, 48, 19).
SciMark FFT 8, SOR 38, MC 15, sparse 13, LU 19, composite 19 MFLOPS
(1.06x; gcc 8, 37, 11, 13, 19, 18): the first x87 result even with gcc,
Monte Carlo ahead.

An AMD Geode LX (CPUID family 5 model 10, 564 MHz, 128 KB cache, 470 MB
RAM; cmov, MMX and 3DNow! with its extensions, no SSE) on the same NFS
root, master 9c1fb63 (`lea` as `add`): rivr `--cpu i486+cmov+3dnowext`
(no Geode model; the i486's single-issue schedule) against gcc
`-march=geode` (cmov, MMX, 3DNow! and its extensions), best of 2:

| Geode LX | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|----------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 1392.4 | 1350.1 | 0.97x | 1327.1 |
| SHA-256, 4 MiB (MB/s) | 6.2 | 6.1 | 1.02x | |
| Dhrystone, 5000000 runs (Dhry/s) | 4563363 | 1009428 | 4.52x | |
| CoreMark workloads (iter/s) | 1019 | 1165 | 0.87x | 1193 |

UTF-8 kernels (MB/s; rivr's with MMX): ascii 73, count 67, lead 233,
latin1 103, valid ASCII 73, valid mixed 21 (gcc 85, 53, 53, 67, 85, 27).
SciMark FFT 24, SOR 61, MC 18, sparse 36, LU 47, composite 37 MFLOPS
(0.93x; gcc 25, 61, 13, 55, 48, 40): sparse behind.

A Transmeta Crusoe TM5800 (CPUID `GenuineTMx86` family 5 model 4, 800
MHz, 512 KB L2, 225 MB RAM; cmov and MMX, no 3DNow! or SSE; LongRun
without a cpufreq driver, 800 MHz before and after the run) in a Fujitsu
FUTRO S on the same NFS root, master c8f1df9: rivr `--cpu i686+mmx` (no
Crusoe model; its code morphing software translates and schedules the
x86 code) against gcc `-march=pentium2`, best of 2:

| Crusoe TM5800 | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|---------------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 642.6 | 601.5 | 0.94x | 598.8 |
| SHA-256, 4 MiB (MB/s) | 20.7 | 23.9 | 0.87x | |
| Dhrystone, 5000000 runs (Dhry/s) | 7578700 | 1604061 | 4.72x | |
| CoreMark workloads (iter/s) | 1775 | 1827 | 0.97x | 1842 |

UTF-8 kernels (MB/s; rivr's with MMX): ascii 101, count 156, lead 174,
latin1 98, valid ASCII 101, valid mixed 45 (gcc 116, 101, 93, 91, 115,
49). SciMark FFT 92, SOR 149, MC 47, sparse 106, LU 163, composite 112
MFLOPS (1.04x; gcc 110, 150, 29, 71, 180, 108): Monte Carlo and sparse
ahead, FFT and LU behind.

A Transmeta Efficeon TM8000 (CPUID `GenuineTMx86` family 15 model 2,
1.2 GHz, 1 MB L2, 977 MB RAM; cmov, MMX, SSE and SSE2, no SSE3; LongRun
without a cpufreq driver, 1197 MHz before and after the run) in an HP
t5000 on the same NFS root, master 6896d92: rivr `--cpu i686+mmx+sse2`
(scalar floats in SSE2, vectors in SSE2; not scheduled) against gcc
`-march=pentium4 -mfpmath=sse`, best of 2:

| Efficeon TM8000 | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|-----------------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 448.8 | 441.7 | 0.98x | 459.6 |
| SHA-256, 64 MiB (MB/s) | 43.8 | 40.3 | 1.09x | |
| Dhrystone, 5000000 runs (Dhry/s) | 13472915 | 3348350 | 4.02x | |
| CoreMark workloads (iter/s) | 3385 | 3991 | 0.85x | 4004 |

UTF-8 kernels (MB/s): ascii 768, count 1720, lead 346, latin1 237, valid
ASCII 805, valid mixed 59 (gcc 328, 323, 242, 208, 327, 89). SciMark FFT
228, SOR 379, MC 107, sparse 137, LU 567, composite 283 MFLOPS (1.00x; gcc
278, 379, 53, 148, 550, 282). LINPACK 100, 100-u, 500, 500-u: 565, 441,
232, 224 MFLOPS (gcc 488, 572, 253, 275). Image rgba-y 82, planar-y 171,
ycbcr 32, blend 92, adds 281, thresh 366, blur 104, sobel 44 Mpixel/s
(gcc 57, 54, 37, 53, 99, 191, 60, 40).

A VIA Esther (C7, CPUID `CentaurHauls` family 6 model 10, 1.5 GHz, 937 MB
RAM; cmov, MMX, SSE, SSE2 and SSE3, no 3DNow!) in a VIA CX700 board on the
same NFS root, master 1c11c9a: rivr `--cpu i686+mmx+sse2` (no Esther
model) against gcc `-march=c7 -mno-sse3 -mfpmath=sse` (the same
extensions; with SSE3 gcc emits one `fisttpll` in these kernels, in
SciMark), best of 2:

| VIA Esther | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|------------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 443.4 | 410.0 | 0.92x | 411.2 |
| SHA-256, 64 MiB (MB/s) | 17.8 | 17.3 | 1.03x | |
| Dhrystone, 5000000 runs (Dhry/s) | 16722333 | 2786981 | 6.00x | |
| CoreMark workloads (iter/s) | 2517 | 2856 | 0.88x | 2828 |

UTF-8 kernels (MB/s): ascii 690, count 776, lead 381, latin1 283, valid
ASCII 690, valid mixed 51 (gcc 278, 145, 169, 173, 233, 62). SciMark FFT
96, SOR 241, MC 50, sparse 136, LU 240, composite 153 MFLOPS (1.06x; gcc
117, 254, 33, 161, 159, 145): Monte Carlo and LU ahead, FFT and sparse
behind. LINPACK 100, 100-u, 500, 500-u: 232, 210, 114, 114 MFLOPS (gcc
175, 173, 121, 108). Image rgba-y 52, planar-y 138, ycbcr 15, blend 58,
adds 199, thresh 392, blur 119, sobel 14 Mpixel/s (gcc 41, 33, 19, 43,
112, 213, 34, 21; gcc `-O3` sobel 97, not analyzed). nn16 matvec and
matmul 23 MFLOPS (gcc without `_Float16` on i386, no comparison).
Adler-32 not run (the NFS root's static zlib holds LTO objects).
Again on master f8c3886 (loop unswitching, IR loop-invariant code motion,
type-based alias analysis, inline x87 64-bit conversions): CoreMark 2581
iter/s (from 2518; 0.90x, gcc 2858), Dhrystone 17519972 Dhry/s (from
16.8 M), Richards 445.0 ms (0.92x, gcc 410.3), SciMark composite 153
(sparse 142 to 137), SHA-256, UTF-8, image and LINPACK unchanged.
On master 37ebb24 (shared condition flags): CoreMark 2611 iter/s (0.92x,
gcc 2845), Richards 444.5 ms, SciMark 154 (sparse 142 again), the rest as
before. Its Dhrystone binary is byte-identical to f8c3886's, measured
285.4 and 315.9 ms: the machine's spread for it is about 10%, so the
earlier Dhrystone gain and the sparse dip are within it.

A VIA Nehemiah (C3, CPUID `CentaurHauls` family 6 model 9, 1.0 GHz, 969
MB RAM; cmov, MMX and SSE, no SSE2 or 3DNow!) in a VIA CLE266 board on
the same NFS root, master 8d03547: rivr `--cpu i686+mmx+sse` (no
Nehemiah model; f32 in SSE, f64 on the x87, vectors in MMX and SSE)
against gcc `-march=c3-2 -mfpmath=sse` (the same extensions), best of 2:

| VIA Nehemiah | rivr `-O2` | gcc `-O2` | vs gcc | gcc `-O3` |
|--------------|-----------:|----------:|-------:|----------:|
| Richards ms (lower is better) | 696.6 | 662.7 | 0.95x | 649.7 |
| SHA-256, 16 MiB (MB/s) | 11.2 | 10.9 | 1.02x | |
| Dhrystone, 5000000 runs (Dhry/s) | 10227440 | 1687579 | 6.06x | |
| CoreMark workloads (iter/s) | 1572 | 1762 | 0.89x | 1693 |

UTF-8 kernels (MB/s): ascii 98, count 83, lead 96, latin1 79, valid
ASCII 98, valid mixed 32 (gcc 106, 70, 73, 78, 98, 35). SciMark FFT 84,
SOR 181, MC 32, sparse 91, LU 110, composite 100 MFLOPS (0.96x; gcc 86,
177, 30, 119, 111, 104): sparse behind.

The x87 gap analysed without the hardware: `tests/bench/p5cycles.cc`, a
qemu plugin modelling the P54C by Agner Fog's manual (chapter 4) and
tables (pairing, AGI, FPU overlap, FXCH pairing, FST's early operand),
gives clocks per instruction (`detail=FILE`) of a short SciMark driver
(FFT 10x, SOR 10 sweeps, MC 100000, sparse 20, LU 2x), in millions:

| model clocks | SOR | LU | sparse | FFT | MC | all |
|---|---:|---:|---:|---:|---:|---:|
| rivr before | 5.79 | 14.39 | 2.80 | 12.13 | 13.60 | 50.1 |
| rivr after | 5.42 | 12.43 | 2.78 | 12.09 | 13.70 | 47.8 |
| gcc `-O2 -march=pentium` | 1.93 | 7.68 | 1.10 | 4.90 | 9.27 | 26.7 |

Most of the gap is the exact rounding: every f64 result goes through
memory (`fst` 2 clocks, needing its value a clock early, and `fld`,
about 4 clocks on each dependency chain) and products and quotients are
scaled twice. The changes: separate rounding slots per value (one slot
made false memory dependences), shared after scheduling by an interval
coloring per block (`shareTempSlots`); the x87 store as its own class
(`OC_FSTORE`, the Pentium's 2 clocks with the early operand); machine
LICM hoists a product's scaled register operand also at full pressure
when the operand dies there (SOR's and LU's invariant factors). Executed
instructions (`qemu-insns.sh i386`): LINPACK 16920183 to 15866673,
SciMark 22292336 to 21782806 (`--cpu i586`: 17414474 to 16362730 and
22811821 to 22402353), the others and x86-64 unchanged. The AMD K6
(21924C, chapter 3 and table 12) executes x87 operations in one FPU,
FADD and FMUL with a throughput of one per 2 clocks, and FXCH, FLD ST(i)
and FSTP ST(i) as FPU operations (no free FXCH): counting those
operations, SOR 2.50 to 2.32 million (gcc 1.06), LU 4.05 to 3.42 (gcc
2.06), FFT 5.11 to 5.09 (gcc 1.82). Contracting `a * b + c` on the x87
(the product unscaled and unrounded, which differs from separate
rounding only outside double's normal range) would reach SOR 4.74, LU
8.15, sparse 1.78 model clocks; it is enabled (see the contraction above).

Since then the x87 keeps excess precision by default and `-mieee` is the
exact rounding above (with contraction). The same model on a short driver
of the same kernels (`--cpu i586`, gcc 16.1 `-O2 -march=pentium`; FFT 10x
forward and inverse, SOR 10 sweeps, MC 100000, sparse 20, LU 2x; the
driver's own 1.4 million clocks in the total), in millions:

| model clocks | SOR | LU | sparse | FFT | MC | all |
|---|---:|---:|---:|---:|---:|---:|
| rivr `-mieee` | 4.74 | 8.15 | 1.78 | 9.46 | 12.90 | 38.8 |
| rivr | 2.62 | 7.77 | 1.30 | 7.02 | 10.00 | 30.5 |
| gcc `-O2 -march=pentium` | 1.94 | 7.68 | 1.10 | 5.62 | 9.27 | 27.4 |

gcc's FFT counts its separate bit reversal, its MC the calls of
`Random_nextDouble` (rivr inlines both). What remains is mostly stack
shuffling: 1.15 million `fxch` against gcc's 0.54 million (2.41 million
with `-mieee`).

CoreMark under the same model (`--cpu i586+mmx` against gcc 16.1 `-O2
-march=pentium-mmx`; the driver with 2000 iterations, rivr's 2200 with the
validation runs, gcc's 2300): `p5cycles.cc` charged every `lea` 2 clocks
as a load (capstone reports its operand as read); counted as the
1-clock pairable instruction it is (Agner Fog's tables), rivr takes
1059.8 million clocks, gcc 936.6. The `lea` to `add` rewrite before
scheduling for all models but the Atom (it was limited to the Atom's
feeding rule after scheduling) gives 1053.3 million: `calc_func` 536.5
to 531.0 (the matrix loops' `lea 0x2(%edx),%edx` and the accumulation
after `imul` are `add`), the list 184.6 to 183.8 and its merge sort 36.2
to 36.0; `core_state_transition` (185.0, gcc 140.7) and `crcu16` (95.7)
unchanged. Executed instructions stay 914 million (gcc 796).

| benchmark | rivr x87 | gcc i486 | rivr SSE2 | rivr SSE2 vec | gcc pentium4 |
|---|---:|---:|---:|---:|---:|
| Dhrystone (DMIPS) | 133800 | 40570 | | | |
| UTF-8 count / lead / valid-m (MB/s) | 3268 / 4276 / 441 | 1021 / 1707 / 487 | 3113 / 4485 / 445 | 1442 / 75055 / 514 | 3171 / 3974 / 505 |
| image rgba-y / adds / thresh / blur | 1664 / 1715 / 3039 / 344 | 957 / 2441 / 4421 / 734 | 1652 / 1716 / 3082 / 346 | 1664 / 1870 / 66437 / 1277 | 791 / 3206 / 4378 / 1280 |
| LINPACK 100 / 100-u / 500 (MFLOPS) | 2206 / 2294 / 2329 | 4743 / 4652 / 5010 | 5281 / 7000 / 6838 | 9502 / 2348 / 12942 | 8025 / 8078 / 8601 |
| SciMark composite (MFLOPS) | 917 | 2667 | 3285 | 3787 | 4201 |
| SciMark FFT / SOR / MC / sparse / LU | 273 / 391 / 231 / 1270 / 2422 | 2141 / 925 / 336 / 5244 / 4687 | 3075 / 1914 / 564 / 3821 / 7049 | 3159 / 1893 / 560 / 3804 / 9520 | 4243 / 1926 / 1382 / 6287 / 7165 |
| CoreMark workloads (iter/s) | 37494 | 52163 | 36822 | 37105 | 53078 |
| Richards (ms) | 30.0 | 25.9 | 30.2 | 30.1 | 28.1 |

The x87 columns differ mostly by the exact rounding (above, now
`-mieee`): without the scaling and reloads (then an experiment, now the
default), rivr's x87 LINPACK reached gcc's and SciMark's composite 2196. Where rivr loses besides: register pressure with five
to seven registers (loop counters and pointers spill, CoreMark,
Richards), SciMark's FFT and sparse product (also with SSE2), and
`thresh`/`adds` and blur's byte loops. A function with SSE vectors keeps
its scalar floats on the x87 (all eight `xmm` registers hold vectors),
which costs LINPACK's unrolled `daxpy` (100-u: 2348 vectorized against
7000 scalar SSE2). rivr's Dhrystone, the UTF-8 search loops and the
image's per-pixel table loops lead as on the other targets.

Executed instructions under qemu (`tests/bench/qemu-insns.sh i386`,
`-cpu 486`, and the Core Duo with `RIVR_FLAGS="--cpu +sse2"`):

| test | i486 | SSE2 |
|---|---:|---:|
| sha256 | 183810718 | 179935527 |
| dhrystone | 160573 | 192298 |
| coremark | 11542600 | 11540738 |
| richards | 63339532 | 56599190 |
| linpack | 26037839 | 20705951 |
| scimark | 29559234 | 24485853 |
| image | 2621361 | 2330317 |
| utf8 | 1718443 | 1584964 |
| adler32 | 3025491 | 2939681 |
| vector | 10523270 | 10395414 |
| mul32 | 754961 | 754961 |

Position-independent code (`--pic`, see Shared objects) against static
code, i486 baseline: the old scheme (`call` to the next instruction,
`pop`, `lea` at every address), the PC base rematerialized by thunk
calls where it spills, and the PC base as it is (spilled to a slot). The
kernels' rivr objects linked into static 32-bit executables (`gcc -m32
-static`), the rivr row only, best of 5 interleaved runs pinned to one
core, user cycles by `perf stat` in millions and against static.
Most x86 cores do not push a `call` to the next instruction onto the
return stack (Henry Wong, "Microbenchmarking Return Address Branch
Prediction", 2018: Pentium Pro to Haswell, Phenom, Bulldozer and
Piledriver; VIA's Nano does); Agner Fog ("Optimizing subroutines in
assembly language", position-independent code in 32-bit mode) calls it
bad as it "will cause subsequent returns to be mispredicted on many
CPUs". Measured, neither machine mispredicts returns by it (retired near
returns mispredicted, PMCx0C9, the same for all variants, at most 45
thousand per run), so the differences come from the instructions and the
registers.

Ryzen 9 9950X3D (Zen 5):

| benchmark | static | old PIC | rematerialized | PC base |
|---|---:|---:|---:|---:|
| SHA-256 | 12745 | 12989 +1.9% | 13210 +3.6% | 12851 +0.8% |
| CoreMark workloads | 13965 | 13913 -0.4% | 13898 -0.5% | 13906 -0.4% |
| LINPACK | 20373 | 20415 +0.2% | 20431 +0.3% | 20318 -0.3% |
| SciMark | 18211 | 18282 +0.4% | 18175 -0.2% | 18180 -0.2% |
| Richards | 912 | 926 +1.5% | 945 +3.6% | 920 +0.8% |
| image | 12156 | 12140 -0.1% | 12137 -0.2% | 12151 0.0% |

AMD FX-6100 (Bulldozer):

| benchmark | static | old PIC | rematerialized | PC base |
|---|---:|---:|---:|---:|
| SHA-256 | 52447 | 53187 +1.4% | 52416 -0.1% | 50853 -3.0% |
| CoreMark workloads | 44593 | 44142 -1.0% | 44998 +0.9% | 44532 -0.1% |
| LINPACK | 46992 | 47057 +0.1% | 47014 0.0% | 46991 0.0% |
| SciMark | 34495 | 35339 +2.4% | 36299 +5.2% | 36369 +5.4% |
| Richards | 2229 | 4135 +85.5% | 2746 +23.2% | 2792 +25.2% |
| image | 49490 | 49048 -0.9% | 48572 -1.9% | 49216 -0.6% |

Executed instructions (millions, both machines): SHA-256 58929 static,
59600 old, 58929 with the PC base; Richards 3676, 4005, 3332; SciMark
20627, 20957, 22555. Rematerialization (whose spill weight the allocator
discounts) put 335 million thunk calls into SHA-256's loop (5.3 million
more branch misses on Zen 5); as an ordinary value the base keeps its
register there. The old scheme's cost is Bulldozer's: Richards takes 85%
longer with it (some 17 cycles for each of about 110 million sequences;
branch misses rise from 16 to 25 million), 25% with the PC base (47
million thunk calls). Where
the PC base loses: it holds one of the five to seven registers for its
whole live range, which spills others in register-bound functions
(SciMark's `random_next`, its Monte Carlo score 57 against 71 old on
Bulldozer, 214 against 219 on Zen 5).

On an Intel Atom Z550 (Sony VAIO P, 2.00 GHz nominal, 1 core / 2 threads,
`PIN=0`, unpinned clock — note the Z550 can thermally throttle at 2.00 GHz;
pinning cpufreq to 1.33 GHz avoids thermal downclocking), master `62a810e`
(GCC 15.2.0 reference rows from `879ac1c` on the same machine):
rivr `-O2` scalar (`i486`/x87) against gcc `-O2` (default
`-march=i486 -mtune=i686 -mfpmath=387`), and rivr `-O2 --cpu
+cmov+sse2+ssse3` against gcc `-O3 -march=native` (`nn16` skipped: gcc
`-march=i486` rejects `_Float16` without `-msse2`):

| Intel Atom Z550 (`i386`) | rivr `-O2` scalar | gcc `-O2` (`i486`) | rivr `+cmov+sse2+ssse3` | gcc `-O3 -march=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 36.4 (1.00x) | 36.5 | — | — |
| Dhrystone (DMIPS) | 17580 (7.17x) | 2451 | — | — |
| UTF-8 ascii / count / lead (MB/s) | 383 / 334 / 294 | 383 / 242 / 309 | 1883 / 2383 / 538 | 480 / 1862 / 537 |
| UTF-8 latin1 / valid-a / valid-m | 384 / 318 / 109 | 297 / 383 / 107 | 391 / 1883 / 103 | 414 / 388 / 125 |
| Adler-32 bytes / sums (MB/s) | 501 / 215 | 473 / 216 | 501 / 406 | 611 / 405 (zlib 446) |
| image rgba-y / planar-y / ycbcr / blend (Mpx/s) | 77 / 65 / 30 / 64 | 74 / 63 / 40 / 69 | 220 / 367 / 90 / 367 | 350 / 358 / 57 / 364 |
| image adds / thresh / blur / sobel (Mpx/s) | 238 / 323 / 60 / 32 | 173 / 269 / 75 / 37 | 504 / 736 / 285 / 290 | 511 / 735 / 209 / 183 |
| LINPACK 100 / 100-u / 500 / 500-u (MFLOPS) | 258 / 247 / 194 / 193 | 242 / 254 / 189 / 195 | 211 / 200 / 177 / 177 | 245 / 258 / 189 / 193 |
| SciMark FFT / SOR / MC / sparse / LU | 129 / 311 / 64 / 245 / 261 | 145 / 297 / 54 / 277 / 245 | 162 / 358 / 92 / 248 / 218 | 151 / 351 / 70 / 284 / 247 |
| SciMark composite (MFLOPS) | 202 (0.99x) | 204 | 216 (0.98x) | 221 |
| CoreMark workloads (iter/s) | 5239 (0.99x) | 5284 | 5147 (0.93x) | 5521 |
| Richards (ms, lower is better) | 231.0 (1.05x) | 243.6 | 231.0 (1.10x) | 253.8 |

Progression from `879ac1c` (`+cmov+sse2+sse3`) through `0238d3e` (address
reassociation, pre-IV LICM, `xor`/`neg` folds, `collapsePhiBlocks`), `5773d57`..`6d74eaf`
(`ssse3`/`sse4.1`, exact live-interval vector pressure, SSE operand commute and
`VLoad` folding, x87 `DC` forms), `d3f627e`..`4f8f5e3` (`v16` `pshufb`
deinterleaving, SSE2 `pmaddwd`, `.Lvconst` pooling, parallel-copy SSA phi
lowering, `ifConvert`/`unrollRuntime` pressure tuning, complete DFA threading),
`8bd466c`..`c648a5e` (half-open `loopValues` intervals, x87 float compare
folding, split `EarlyExit` bound check and mask reuse, constant fn-ptr
specialization), and `8f898f4`..`62a810e` (incoming stack-arg rematerialization,
internal `regparm(3)` in `eax`/`edx`/`ecx`, byte-load `cmpb` memory folding,
short-window spill-temp reuse, x87 pool-constant `XOPM` folding, 1-byte
`push`/`pop` prologues with exact CFI; `i386` object sizes -7.7 to -13.7%):
- Richards 251.3 to **231.0 ms** (-8.1%; **1.05x** gcc `-O2`, **1.10x** gcc
  `-O3`).
- CoreMark scalar 4408 to **5239 iter/s** (+18.9%, **0.99x** gcc `-O2` even with
  gcc's `-foptimize-crc` table), `+ssse3` 4607 to **5147 iter/s** (+11.7%).
- UTF-8 scalar `ascii` 318 to **383 MB/s** (+20.4%, **1.00x** gcc `-O2`),
  `valid-a` 275 to **318** (+15.6%), `valid-m` 106 to **109** (1.02x gcc `-O2`);
  `+ssse3` `ascii` **1883** (3.92x gcc `-O3`), `valid-a` **1883** (4.85x),
  `valid-m` **103 MB/s**.
- image `sobel` 34 to **290 Mpx/s** (8.53x; 1.58x gcc `-O3`), `ycbcr` 30 to
  **90 Mpx/s** (3.00x; 1.58x gcc `-O3`), `rgba-y` 122 to **220 Mpx/s** (+80%),
  and scalar `adds` (**238**, 1.38x gcc `-O2`) and `thresh` (**323**, 1.20x gcc
  `-O2`).
- SHA-256 **36.4 MB/s** (**1.00x** gcc `-O2`); Adler-32 `sums` scalar 135 to
  **215 MB/s** (+59.3%, 1.00x gcc `-O2`); SciMark composite **202** scalar
  (0.99x) and **216 MFLOPS** `+ssse3` (0.98x).

### AMD Ryzen 9 5950X

`make bench` (`tests/bench/remote.sh`, `EXTS=avx2`, `NATIVE=-march=native`,
`PIN=0`) on an AMD Ryzen 9 5950X (Zen 3, 16 cores / 32 threads; Linux
6.17.10-t2), master `0dbca9f`, gcc 14.2.0 (T2 SDE), best of 2. Levels:
gcc's default is `-march=nocona -mtune=znver4` (SSE2 + SSE3), rivr's the
x86-64 baseline (SSE2); the AVX2 rows compare rivr `+avx2` against gcc
`-O3 -march=native` (AVX2, FMA, BMI/BMI2, F16C; no AVX-512 on Zen 3):

| benchmark | rivr `-O2` (scalar / vec) | gcc `-O2` | vs gcc | rivr `+avx2` | gcc `-O3` native | vs gcc |
|-----------|--------------------------:|----------:|-------:|-------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 401.2 | 373.6 | 1.07x | | | |
| Dhrystone (DMIPS) | 96880 | 44217 | 2.19x | | | |
| CoreMark workloads (iter/s) | 44052 / 44188 | 39632 | 1.11x | 44065 | 38302 | 1.15x |
| Richards (ms, lower is better) | 28.2 / 28.1 | 30.1 | 1.07x | 28.0 | 29.9 | 1.07x |
| SciMark composite (MFLOPS) | 3752 / 4363 | 3888 | 1.12x | 5262 | 5323 | 0.99x |
| LINPACK 500-u (MFLOPS) | 6922 / 10153 | 7143 | 1.42x | 14611 | 15115 | 0.97x |
| UTF-8 valid ASCII (MB/s) | 4723 / 32781 | 2362 | 13.88x | 69227 | 2363 | 29.30x |
| UTF-8 count (MB/s) | 3346 / 95448 | 1934 | 49.35x | 112134 | 5973 | 18.77x |
| Adler-32 sums (MB/s) | 2741 / 9557 | 2688 | 3.56x | 24494 | 6527 | 3.75x |
| image rgba-y (Mpixel/s) | 945 / 4398 | 1539 | 2.86x | 10385 | 4629 | 2.24x |
| image planar-y (Mpixel/s) | 1090 / 8817 | 1544 | 5.71x | 20220 | 10038 | 2.01x |
| image ycbcr (Mpixel/s) | 471 / 471 | 429 | 1.10x | 3143 | 1398 | 2.25x |
| image blend (Mpixel/s) | 1296 / 8261 | 1232 | 6.71x | 17886 | 3741 | 4.78x |
| image adds (Mpixel/s) | 2772 / 45070 | 1963 | 22.96x | 47049 | 17412 | 2.70x |
| image thresh (Mpixel/s) | 4654 / 53414 | 2741 | 19.49x | 71199 | 68807 | 1.03x |
| image blur (Mpixel/s) | 743 / 3729 | 804 | 4.64x | 7760 | 4238 | 1.83x |
| image sobel (Mpixel/s) | 532 / 3309 | 570 | 5.81x | 7323 | 4178 | 1.75x |
| nn16 matvec (MFLOPS) | 783 / 784 | 250 | 3.14x | 3294 | 3232 | 1.02x |
| nn16 matmul (MFLOPS) | 801 / 800 | 248 | 3.23x | 3750 | 3633 | 1.03x |
| nn16 relu (Melem/s) | 621 / 621 | 245 | 2.53x | 1802 | 1559 | 1.16x |
| nn16 gelu (Melem/s) | 110 / 111 | 24 | 4.63x | 168 | 94 | 1.79x |
| nn16 softmax (Melem/s) | 102 / 102 | 13 | 7.85x | 165 | 134 | 1.23x |

Progression from `e87c933` to `0dbca9f` (exact constant-trip unrolling, recurrence
critical-path reassociation, indexed alias checks, x86 FMA3 memory-operand
folding and 16-byte loop alignment, scalar FP carried-sum chains, AVX
`vpinsrw`/`vpextrw` for scalar `f16`):
- SHA-256 211.7 to **401.2 MB/s** (+89.5%; 0.87x to **1.07x** gcc `-O2`).
- `nn16` (`+avx2`): `matvec` 2362 to **3294 MFLOPS** (+39.5%, 0.75x to **1.02x**
  gcc `-O3`), `matmul` 2523 to **3750 MFLOPS** (+48.6%, 0.70x to **1.03x** gcc
  `-O3`), `relu` 1735 to **1802 Melem/s** (**1.16x**), `softmax` 151 to
  **165 Melem/s** (**1.23x**).
- LINPACK 500-u (`+avx2`): 13486 to **14611 MFLOPS** (+8.3%, 0.93x to **0.97x**
  gcc `-O3`); SciMark composite (`+avx2`) 4963 to **5262 MFLOPS** (LU **13456**
  vs gcc 12795, **1.05x**).

### AMD Custom APU 0405 (Steam Deck)

`make bench` (`tests/bench/remote.sh`, `EXTS=avx2`, `NATIVE=-march=native`,
`PIN=0`) on an AMD Custom APU 0405 (Aerith / Zen 2, 4 cores / 8 threads, up to
2.8 GHz; Linux 7.2.10-t2), master `0dbca9f`, gcc 16.1.0 (T2), best of 2. Levels:
gcc's default is `-march=nocona` (SSE2 + SSE3), rivr's the x86-64 baseline
(SSE2); the AVX2 rows compare rivr `+avx2` against gcc `-O3 -march=native`
(AVX2, FMA, BMI/BMI2, F16C; no AVX-512 on Zen 2):

| benchmark | rivr `-O2` (scalar / vec) | gcc `-O2` | vs gcc | rivr `+avx2` | gcc `-O3` native | vs gcc |
|-----------|--------------------------:|----------:|-------:|-------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 219.4 | 211.0 | 1.04x | | | |
| Dhrystone (DMIPS) | 51461 | 25807 | 1.99x | | | |
| CoreMark workloads (iter/s) | 23617 / 24008 | 22236 | 1.08x | 23436 | 21598 | 1.09x |
| Richards (ms, lower is better) | 52.4 / 50.9 | 48.4 | 0.95x | 49.6 | 47.7 | 0.96x |
| SciMark composite (MFLOPS) | 2023 / 2386 | 1924 | 1.24x | 2948 | 2874 | 1.03x |
| LINPACK 500-u (MFLOPS) | 2973 / 4702 | 3576 | 1.31x | 7273 | 6562 | 1.11x |
| UTF-8 valid ASCII (MB/s) | 2886 / 21389 | 3001 | 7.13x | 39902 | 55559 | 0.72x |
| UTF-8 count (MB/s) | 2006 / 47425 | 4096 | 11.58x | 65824 | 3860 | 17.05x |
| Adler-32 sums (MB/s) | 2140 / 5091 | 1984 | 2.57x | 11706 | 3839 | 3.05x |
| image rgba-y (Mpixel/s) | 763 / 1466 | 815 | 1.80x | 2110 | 1815 | 1.16x |
| image planar-y (Mpixel/s) | 840 / 3563 | 751 | 4.74x | 3919 | 3892 | 1.01x |
| image ycbcr (Mpixel/s) | 343 / 338 | 345 | 0.99x | 1263 | 688 | 1.84x |
| image blend (Mpixel/s) | 760 / 3478 | 837 | 4.16x | 4463 | 2123 | 2.10x |
| image adds (Mpixel/s) | 1730 / 5252 | 1265 | 4.15x | 5200 | 4298 | 1.21x |
| image thresh (Mpixel/s) | 2317 / 11485 | 1532 | 7.50x | 9235 | 11458 | 0.81x |
| image blur (Mpixel/s) | 355 / 1958 | 441 | 4.44x | 4226 | 2454 | 1.72x |
| image sobel (Mpixel/s) | 359 / 1808 | 332 | 5.45x | 4190 | 2627 | 1.59x |
| nn16 matvec (MFLOPS) | 507 / 513 | 149 | 3.44x | 2075 | 2003 | 1.04x |
| nn16 matmul (MFLOPS) | 465 / 495 | 147 | 3.37x | 2313 | 2323 | 1.00x |
| nn16 relu (Melem/s) | 322 / 343 | 106 | 3.24x | 959 | 685 | 1.40x |
| nn16 gelu (Melem/s) | 55 / 57 | 24 | 2.38x | 65 | 70 | 0.93x |
| nn16 softmax (Melem/s) | 39 / 39 | 8 | 4.88x | 88 | 72 | 1.22x |

### AMD Ryzen 7 2700

`make bench` (`tests/bench/remote.sh`, `EXTS=avx2`, `NATIVE=-march=native`,
`PIN=0`) on an AMD Ryzen 7 2700 (Zen+, 8 cores / 16 threads, double-pumped
256-bit AVX2; Linux 6.11.5-t2), master `772efea`, gcc 12.1.0, best of 2.
Levels: gcc's default on this system is `-march=znver2` (AVX2, FMA, F16C,
BMI/BMI2 enabled even at `-O2`), while rivr's `-O2` is the x86-64 baseline
(SSE2); the equal-level comparison is the `+avx2` columns (rivr `+avx2`
against gcc `-O3 -march=native`):

| benchmark | rivr `-O2` (scalar / vec) | gcc `-O2` (`znver2`) | vs gcc | rivr `+avx2` | gcc `-O3` native | vs gcc |
|-----------|--------------------------:|---------------------:|-------:|-------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 297.4 | 302.8 | 0.98x | | | |
| Dhrystone (DMIPS) | 72058 | 31854 | 2.26x | | | |
| CoreMark workloads (iter/s) | 30256 / 30627 | 27534 | 1.11x | 30340 | 29436 | 1.03x |
| Richards (ms, lower is better) | 44.2 / 44.3 | 46.9 | 1.06x | 45.7 | 41.2 | 0.90x |
| SciMark composite (MFLOPS) | 2646 / 3170 | 2569 | 1.23x | 3213 | 3072 | 1.05x |
| LINPACK 500-u (MFLOPS) | 4868 / 7905 | 4987 | 1.59x | 8365 | 8516 | 0.98x |
| UTF-8 valid ASCII (MB/s) | 4083 / 31249 | 2032 | 15.38x | 59991 | 4068 | 14.75x |
| UTF-8 count (MB/s) | 2655 / 65263 | 1622 | 40.24x | 68986 | 5786 | 11.92x |
| Adler-32 sums (MB/s) | 2831 / 6590 | 1846 | 3.57x | 6717 | 5069 | 1.33x |
| image rgba-y (Mpixel/s) | 1115 / 2832 | 1197 | 2.37x | 4088 | 3558 | 1.15x |
| image planar-y (Mpixel/s) | 1181 / 6436 | 1255 | 5.13x | 6656 | 6740 | 0.99x |
| image ycbcr (Mpixel/s) | 489 / 489 | 483 | 1.01x | 941 | 873 | 1.08x |
| image blend (Mpixel/s) | 1078 / 5672 | 1233 | 4.60x | 6725 | 3062 | 2.20x |
| image adds (Mpixel/s) | 2419 / 31853 | 1567 | 20.33x | 31766 | 14073 | 2.26x |
| image thresh (Mpixel/s) | 3289 / 37480 | 2101 | 17.84x | 42490 | 39220 | 1.08x |
| image blur (Mpixel/s) | 489 / 2744 | 615 | 4.46x | 2819 | 3434 | 0.82x |
| image sobel (Mpixel/s) | 483 / 2533 | 454 | 5.58x | 2998 | 3091 | 0.97x |
| nn16 matvec (MFLOPS) | 701 / 702 | 1657 | 0.42x | 1839 | 1953 | 0.94x |
| nn16 matmul (MFLOPS) | 680 / 680 | 1799 | 0.38x | 1858 | 1838 | 1.01x |
| nn16 relu (Melem/s) | 216 / 215 | 172 | 1.26x | 1108 | 426 | 2.60x |
| nn16 gelu (Melem/s) | 75 / 75 | 42 | 1.79x | 91 | 42 | 2.17x |
| nn16 softmax (Melem/s) | 43 / 43 | 90 | 0.48x | 106 | 90 | 1.18x |

### Intel Pentium Gold 8505

`make bench` (`tests/bench/remote.sh`, `EXTS=avx2`, `NATIVE=-march=native`,
`PIN=0`) on an Intel Pentium Gold 8505 (Alder Lake, 1 P-core + 4 E-cores / 6
threads, pinned to P-core 0, up to 4.4 GHz; Linux 6.17.9-t2), master `0dbca9f`,
gcc 15.2.0 (T2 SDE), best of 2. Levels: gcc's default is `-march=nocona` (SSE2
+ SSE3), rivr's the x86-64 baseline (SSE2); the AVX2 rows compare rivr `+avx2`
against gcc `-O3 -march=native` (AVX2, FMA, BMI/BMI2, F16C, AVX-VNNI; no
AVX-512):

| benchmark | rivr `-O2` (scalar / vec) | gcc `-O2` | vs gcc | rivr `+avx2` | gcc `-O3` native | vs gcc |
|-----------|--------------------------:|----------:|-------:|-------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 391.7 | 352.1 | 1.11x | | | |
| Dhrystone (DMIPS) | 118062 | 46011 | 2.57x | | | |
| CoreMark workloads (iter/s) | 41600 / 41613 | 39694 | 1.05x | 41545 | 38097 | 1.09x |
| Richards (ms, lower is better) | 28.8 / 28.9 | 28.3 | 0.98x | 28.9 | 28.3 | 0.98x |
| SciMark composite (MFLOPS) | 3915 / 4970 | 3667 | 1.36x | 5352 | 5230 | 1.02x |
| LINPACK 500-u (MFLOPS) | 5927 / 7614 | 5891 | 1.29x | 7702 | 8154 | 0.94x |
| UTF-8 valid ASCII (MB/s) | 4365 / 45042 | 4371 | 10.30x | 85251 | 77292 | 1.10x |
| UTF-8 count (MB/s) | 3573 / 80896 | 7094 | 11.40x | 94627 | 6680 | 14.17x |
| Adler-32 sums (MB/s) | 3847 / 8326 | 3536 | 2.35x | 15362 | 6480 | 2.37x |
| image rgba-y (Mpixel/s) | 1433 / 3170 | 1438 | 2.20x | 6200 | 4509 | 1.38x |
| image planar-y (Mpixel/s) | 1451 / 8499 | 1448 | 5.87x | 10734 | 10781 | 1.00x |
| image ycbcr (Mpixel/s) | 621 / 620 | 619 | 1.00x | 2168 | 1363 | 1.59x |
| image blend (Mpixel/s) | 1563 / 7821 | 1531 | 5.11x | 11093 | 4083 | 2.72x |
| image adds (Mpixel/s) | 4003 / 20026 | 3248 | 6.17x | 20123 | 16041 | 1.25x |
| image thresh (Mpixel/s) | 5787 / 27195 | 4319 | 6.30x | 29021 | 28558 | 1.02x |
| image blur (Mpixel/s) | 1128 / 3975 | 1150 | 3.46x | 5980 | 4767 | 1.25x |
| image sobel (Mpixel/s) | 780 / 3422 | 739 | 4.63x | 5733 | 5170 | 1.11x |
| nn16 matvec (MFLOPS) | 649 / 652 | 263 | 2.48x | 2996 | 2992 | 1.00x |
| nn16 matmul (MFLOPS) | 607 / 622 | 259 | 2.40x | 2979 | 2964 | 1.01x |
| nn16 relu (Melem/s) | 581 / 582 | 408 | 1.43x | 1744 | 1489 | 1.17x |
| nn16 gelu (Melem/s) | 104 / 104 | 34 | 3.06x | 165 | 144 | 1.15x |
| nn16 softmax (Melem/s) | 67 / 68 | 12 | 5.67x | 155 | 120 | 1.29x |

### Intel Celeron J1800

`make bench` (`tests/bench/remote.sh`, `EXTS=sse4.1`, `NATIVE=-march=native`,
`PIN=0`) on an Intel Celeron J1800 (Silvermont / Bay Trail, 2 cores / 2
threads, 2.41–2.58 GHz, SSE4.2, no AVX; Linux 6.5.9-t2), master `a40db02`, gcc
6.3.0, best of 2. Levels: gcc's default is `-march=x86-64` (SSE2), matching
rivr's x86-64 baseline; the extension columns compare rivr `+sse4.1` against
gcc `-O3 -march=native` (SSE4.2, POPCNT; `nn16` C side skipped because gcc
6.3 lacks `_Float16`):

| benchmark | rivr `-O2` (scalar / vec) | gcc `-O2` | vs gcc | rivr `+sse4.1` | gcc `-O3` native | vs gcc |
|-----------|--------------------------:|----------:|-------:|---------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 69.6 | 60.6 | 1.15x | | | |
| Dhrystone (DMIPS) | 27100 | 7834 | 3.46x | | | |
| CoreMark workloads (iter/s) | 9345 / 9335 | 9228 | 1.01x | 9327 | 9387 | 0.99x |
| Richards (ms, lower is better) | 138.7 / 139.1 | 144.2 | 1.04x | 139.0 | 135.6 | 0.98x |
| SciMark composite (MFLOPS) | 517 / 569 | 510 | 1.12x | 569 | 607 | 0.94x |
| LINPACK 500-u (MFLOPS) | 460 / 600 | 468 | 1.28x | 600 | 708 | 0.85x |
| UTF-8 valid ASCII (MB/s) | 946 / 5037 | 824 | 6.11x | 5005 | 818 | 6.12x |
| UTF-8 count (MB/s) | 694 / 9688 | 467 | 20.75x | 10058 | 806 | 12.48x |
| Adler-32 sums (MB/s) | 746 / 986 | 618 | 1.60x | 479 | 358 | 1.34x |
| image rgba-y (Mpixel/s) | 258 / 461 | 277 | 1.66x | 316 | 399 | 0.79x |
| image planar-y (Mpixel/s) | 301 / 859 | 280 | 3.07x | 922 | 527 | 1.75x |
| image ycbcr (Mpixel/s) | 137 / 138 | 139 | 0.99x | 77 | 176 | 0.44x |
| image blend (Mpixel/s) | 233 / 918 | 236 | 3.89x | 842 | 351 | 2.40x |
| image adds (Mpixel/s) | 529 / 1618 | 468 | 3.46x | 1593 | 1280 | 1.24x |
| image thresh (Mpixel/s) | 743 / 2230 | 528 | 4.22x | 2226 | 2179 | 1.02x |
| image blur (Mpixel/s) | 151 / 574 | 212 | 2.71x | 359 | 256 | 1.40x |
| image sobel (Mpixel/s) | 135 / 517 | 123 | 4.20x | 432 | 253 | 1.71x |

Note: on Silvermont, SSE4.1 `pmulld` has 10-cycle latency / 5-cycle throughput,
so both rivr `+sse4.1` and gcc `-O3 -march=native` slow down on 32-bit integer
multiplies (`adler32 sums` drops from 986 to 479 MB/s in rivr and 618 to 358 in
gcc; `image` `rgba-y`/`ycbcr`/`blur` are faster with SSE2 `vec`).

### Intel Core Ultra 5 125U

`make bench` (`tests/bench/remote.sh`, `EXTS=avx2`) on a ThinkPad with an
Intel Core Ultra 5 125U (Meteor Lake; pinned to P-core 2, its sibling
thread idle; on battery, governor `powersave`, a browser open), master
2f8fecb, gcc 16.1 (T2), best of 2. Levels: gcc's default is
`-march=nocona` (x86-64 with SSE3; rivr has no SSE3 level), rivr's the
x86-64 baseline (SSE2); the vector rows rivr `+avx2` against gcc `-O3
-march=native` (AVX2, FMA, AVX-VNNI; no AVX-512 on this CPU):

| benchmark | rivr `-O2` | gcc `-O2` | vs gcc | rivr `+avx2` | gcc `-O3` native | vs gcc |
|-----------|-----------:|----------:|-------:|-------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 350.1 | 329.1 | 1.06x | | | |
| Dhrystone (DMIPS) | 110571 | 44061 | 2.51x | | | |
| CoreMark workloads (iter/s) | 36147 | 37137 | 0.97x | 37293 | 38316 | 0.97x |
| Richards (ms, lower is better) | 28.3 | 30.5 | 1.08x | 28.5 | 30.3 | 1.06x |
| SciMark composite (MFLOPS) | 3686 | 3569 | 1.03x | 5271 | 5033 | 1.05x |
| LINPACK 500-u (MFLOPS) | 6235 | 5940 | 1.05x | 15507 | 11917 | 1.30x |
| UTF-8 valid ASCII (MB/s) | 4190 | 4187 | 1.00x | 79903 | 70180 | 1.14x |
| Adler-32 sums (MB/s) | 3282 | 3430 | 0.96x | 13108 | 6342 | 2.07x |
| image sobel (Mpixel/s) | 715 | 767 | 0.93x | 702 | 5054 | 0.14x |
| image ycbcr (Mpixel/s) | 609 | 609 | 1.00x | 609 | 1324 | 0.46x |
| image rgba-y (Mpixel/s) | 1342 | 1272 | 1.06x | 2928 | 4892 | 0.60x |
| nn16 matmul (MFLOPS) | 471 | 265 | 1.78x | 2122 | 2848 | 0.75x |

The scalar code is even with gcc or ahead except the image sobel kernel
(0.93x); with AVX2 the image kernels sobel, ycbcr and rgba-y stay scalar
or narrow in rivr (sobel 702 against gcc's 5054 Mpixel/s), and nn16's
matrix kernels reach 0.68-0.75x of gcc's.

Again after vector spill slots, the register-file budgets and the byte
permutes (master b21fbf5; same conditions, gcc's rows of the same run),
AVX2 against gcc `-O3 -march=native`, Mpixel/s: sobel 702 to 4048 (0.80x,
gcc 5060), ycbcr 609 to 1621 (1.22x, gcc 1328), rgba-y 2928 to 4180
(0.84x), planar-y 7617 to 11448 (0.92x); the SSE2 vector build's sobel
712 to 2411. Adler-32 sums 13108 to 14646 MB/s. nn16's gelu and softmax
dropped, 157 to 128 and 146 to 118 Melem/s (gcc 143 and 120 in both
runs), matmul 2122 to 2045 MFLOPS; not reproduced on AC power with the
browser closed (same code, one run): gelu 157, softmax 146, matmul 2124,
the other rows within 3% of the battery run (LINPACK 500-u's AVX2 row
varied for gcc as for rivr: rivr 11238, gcc 14589).

The same suite on a Surface Pro 2 with an Intel Core i5-4200U (Haswell,
2 cores, 4 threads; pinned to CPU 2, sharing core 0 with CPU 0, the
machine otherwise idle; on AC), master 2f8fecb, gcc 14.2 (T2 SDE,
default `-march=nocona`), best of 2:

| benchmark | rivr `-O2` | gcc `-O2` | vs gcc | rivr `+avx2` | gcc `-O3` native | vs gcc |
|-----------|-----------:|----------:|-------:|-------------:|-----------------:|-------:|
| SHA-256 (MB/s) | 127.0 | 147.9 | 0.86x | | | |
| Dhrystone (DMIPS) | 42180 | 20296 | 2.08x | | | |
| CoreMark workloads (iter/s) | 16557 | 17121 | 0.97x | 16293 | 16714 | 0.97x |
| Richards (ms, lower is better) | 53.5 | 61.0 | 1.14x | 65.0 | 62.2 | 0.96x |
| SciMark composite (MFLOPS) | 1362 | 1392 | 0.98x | 1941 | 1959 | 0.99x |
| LINPACK 500-u (MFLOPS) | 2441 | 2450 | 1.00x | 3965 | 4009 | 0.99x |
| UTF-8 valid ASCII (MB/s) | 2591 | 1804 | 1.44x | 22379 | 1531 | 14.6x |
| Adler-32 sums (MB/s) | 976 | 1177 | 0.83x | 6794 | 2726 | 2.49x |
| image sobel (Mpixel/s) | 230 | 253 | 0.91x | 214 | 2076 | 0.10x |
| image ycbcr (Mpixel/s) | 279 | 247 | 1.13x | 283 | 513 | 0.55x |
| image rgba-y (Mpixel/s) | 619 | 583 | 1.06x | 1302 | 2055 | 0.63x |
| nn16 matmul (MFLOPS) | 343 | 184 | 1.86x | 1120 | 1121 | 1.00x |

SHA-256 loses here (0.86x) where it wins on the 125U (1.06x) and Zen 5;
Richards' AVX2 build (65.0 ms) is slower than the scalar one (53.5 ms)
with the same scalar code paths, not analyzed.
Again on master 2169544 (the byte permutes, inactive on AVX2 under its
8-register budget), rivr's rows only, pinned to CPU 3 (sibling CPU 1
idle): SHA-256 123.7 MB/s, Dhrystone 41487 DMIPS, CoreMark 16777 / 17389
(scalar / AVX2), Richards 55.4 / 60.9 ms, SciMark 1510 / 1940, LINPACK
500-u 2409 / 3968, image ycbcr 276 / 267, sobel 230 / 221; within the
machine's run-to-run spread of the code unchanged there (up to about 10%
on a passively cooled tablet: SciMark's scalar LU 2523 to 2812).

### Intel Core 2 Duo T7200

On a MacBook with an Intel Core 2 Duo T7200 (Merom, 2.00 GHz, 2 cores, 4 MiB
L2, `PIN=1`, SSE to SSSE3, no SSE4.1 or AVX), master `20a26b6` (GCC 16.2.0
reference rows from `9b3e9c6` on the same machine), rivr `-O2` scalar,
baseline SSE2 (`vec`) and `+ssse3` against gcc 16.2.0 (default `-O2` is
`-march=nocona` with SSE3; `-O3 -march=native` adds SSSE3):

| MacBook Core 2 Duo T7200 (`x86-64`) | rivr `-O2` scalar | gcc `-O2` scalar | rivr `-O2` `+ssse3` | gcc `-O3 -march=native` |
|---|---:|---:|---:|---:|
| SHA-256 (MB/s) | 80.2 (0.99x) | 80.9 (`-O2`) | — | — |
| Dhrystone (DMIPS) | 27367 (2.17x) | 12616 (`-O2`) | — | — |
| UTF-8 ascii / count / lead (MB/s) | 987 / 952 / 1128 | 987 / 618 / 920 | 5692 / 7980 / 4909 | 987 / 851 / 5236 |
| UTF-8 latin1 / valid-a / valid-m | 1388 / 987 / 163 | 982 / 987 / 159 | 2250 / 5702 / 186 | 2625 / 987 / 161 |
| Adler-32 bytes / sums (MB/s) | 1457 / 938 | 890 / 587 | 1458 / 1313 | 902 / 575 (zlib 1415) |
| image rgba-y / planar-y / ycbcr / blend | 357 / 472 / 184 / 302 | 452 / 523 / 187 / 350 | 488 / 904 / 160 / 891 | 539 / 884 / 116 / 506 |
| image adds / thresh / blur / sobel | 700 / 1034 / 218 / 139 | 548 / 657 / 218 / 131 | 1445 / 4441 / 407 / 455 | 1284 / 4802 / 413 / 333 |
| LINPACK 100 / 100-u / 500 / 500-u | 1362 / 1325 / 1492 / 1505 | 1220 / 1396 / 1409 / 1518 | 891 / 826 / 986 / 972 | 1293 / 1206 / 1421 / 1332 |
| SciMark FFT / SOR / MC / sparse / LU | 519 / 850 / 324 / 833 / 1357 | 557 / 599 / 268 / 889 / 1149 | 511 / 850 / 324 / 833 / 905 | 461 / 898 / 266 / 907 / 1248 |
| SciMark composite (MFLOPS) | 777 (1.12x) | 692 | 685 (0.91x) | 756 |
| CoreMark workloads (iter/s) | 10751 (1.17x) | 9210 | 10711 (1.12x; SSE2 10700) | 9573 (9293 `-O2`) |
| Richards (ms, lower is better) | 104.4 (0.98x) | 102.4 | 95.9 (1.11x; SSE2 96.0) | 106.6 (101.0 `-O2`) |
| nn16 matvec / matmul / relu / gelu / sm | 212 / 212 / 92 / 19 / 13 | 58 / 56 / 48 / 8 / 4 | 212 / 212 / 92 / 19 / 13 | 58 / 56 / 49 / 8 / 4 |

Progression from `9b3e9c6` through `77ae9c2`..`6d453ac` (FP-domain
`movups`/`movaps`, `n - iv` range proof for SSE2 `pmaddwd`, 8/16-bit `UAddSat`
`OR`, hot-edge `fallthrough` branch polarity, `-O3` float recurrence
reassociation) and `cb9822c` (inactive copy-hinted regalloc preservation):
Adler-32 `sums` SSE2/`+ssse3` 660 to **1313 MB/s** (+99%, 2.28x gcc `-O3`),
scalar image `adds` 350 to **700 Mpx/s** (+100%, 1.28x gcc `-O2`), scalar UTF-8
`valid-a` 658 to **987 MB/s** (+50%, 1.00x gcc `-O2`), SciMark `SOR` (`-O2`)
570 to **850 MFLOPS** (+49.1%, 1.21x gcc `-O2`) and scalar composite 712 to
**777 MFLOPS** (ahead of gcc `-O3` 756), Dhrystone 18712 to **27367 DMIPS**,
SHA-256 78.8 to **80.2 MB/s** (0.99x gcc `-O2`).
On Merom Core 2, unaligned 128-bit `movupd`/`movdqu` loads still split across
64-bit halves, making unpeeled SSE2 `LINPACK` and `SciMark LU` slower than
scalar `movsd` (alignment peeling is enabled only for the `atom` model).

### VIA Nano U3500

A VIA Nano U3500 (Isaiah, 1.0 GHz, one core, 2 MB L2, 7.4 GB; SSE to
SSE4.1 with SSSE3 and POPCNT, no SSE4.2 or AVX; the `schedutil` governor
between 800 and 1000 MHz, not fixable without root) in an HP thin client,
master 550649e: rivr's baseline (SSE2; vectors in its "vec" rows) against
gcc 16.2 `-march=x86-64` (the same level; the system's gcc defaults to
`nocona`, SSE3), `-O3 -march=native` beside it:

| VIA Nano | rivr | gcc `-O2` | vs gcc |
|----------|-----:|----------:|-------:|
| SHA-256, 64 MiB (MB/s) | 29.0 | 25.8 | 1.12x |
| Dhrystone (Dhry/s) | 9.30 M | 7.90 M | 1.18x |
| CoreMark workloads (iter/s), vec | 4055 | 4160 | 0.97x |
| Richards ms (lower is better), scalar / vec | 298.6 / 277.9 | 248.5 / 261.0 | 0.83x / 0.94x |
| SciMark composite (MFLOPS), scalar / vec | 326 / 296 | 289 / 304 | 1.13x / 0.97x |
| LINPACK 100, 100-u (MFLOPS), vec | 338, 566 | 394, 483 | 0.86x, 1.17x |
| LINPACK 100, 100-u (MFLOPS), scalar | 475, 444 | 392, 488 | 1.21x, 0.91x |
| UTF-8 ascii, count, lead (MB/s), vec | 2639, 2802, 1172 | 324, 457, 241 | 8.1x, 6.1x, 4.9x |
| image adds, thresh, sobel (Mpixel/s), vec | 489, 1147, 122 | 238, 241, 58 | 2.1x, 4.8x, 2.1x |
| image rgba-y, ycbcr (Mpixel/s), vec | 130, 69 | 157, 78 | 0.83x, 0.88x |
| nn16 matmul (MFLOPS) | 66 | 34 | 1.94x |

Two-lane f64 vectors lose to scalar code on this core for both compilers:
rivr's LINPACK 100 475 scalar against 338 vectorized, SciMark's LU 494
against 341; gcc `-O3 -march=native` 328 against its scalar 392. Richards'
scalar and vector builds run the same scalar code and differ by 7%, as
gcc's by 5% (the governor).

With the chip's SSSE3 and SSE4.1 on both sides (`--cpu +sse4.1` against
gcc `-march=x86-64 -mssse3 -msse4.1 -O2`; the same master), the scalar
code is unchanged and the vectorized rows differ from SSE2's only in
the integer kernels:

| VIA Nano, `+sse4.1` | rivr | rivr SSE2 | gcc `-O2` | vs gcc | gcc `-O3 -march=native` |
|---------------------|-----:|----------:|----------:|-------:|------------------------:|
| Adler-32 sums (MB/s) | 696 | 321 | 348 | 2.00x | 366 |
| image rgba-y (Mpixel/s) | 179 | 130 | 156 | 1.15x | 286 |
| image planar-y | 346 | 466 | 190 | 1.82x | 579 |
| image ycbcr | 74 | 69 | 78 | 0.95x | 68 |
| image blend | 167 | 102 | 88 | 1.90x | 236 |
| image adds | 556 | 489 | 237 | 2.35x | 788 |
| image blur | 194 | 165 | 78 | 2.49x | 209 |
| image sobel | 137 | 122 | 58 | 2.36x | 201 |
| CoreMark (iter/s) | 4070 | 4074 | 4133 | 0.98x | 4086 |
| Richards ms (lower is better) | 274.9 | 273.9 | 245.3 | 0.89x | 238.6 |
| SciMark composite (MFLOPS) | 296 | 296 | 313 | 0.95x | 305 |

planar-y loses 26% against rivr's own SSE2 code, not analyzed;
SHA-256 (1.13x), Dhrystone (1.18x), LINPACK and SciMark are as without
the extension.

### UTF-8 kernels

`lib/utf8.rv` holds UTF-8 kernels as plain loops: the ASCII prefix
(a search loop), the character count (a sum over the bytes), continuation
byte marks (element-wise), Latin-1 to UTF-16 (two lane widths) and a
validating decoder (RFC 3629) with an inner ASCII loop. `tests/utf8.rv`
runs them on every target and vector unit against values from a C
reference. `tests/bench/kernels.sh` (in `make bench`) times rivr scalar,
with the baseline unit and each extension against the same loops in C
(`tests/bench/utf8k.c`; it, `imagek.c` and `adler32k.c` below count
with `ptrdiff_t` like rivr's `isize`; `-march=native`, or for compilers
without it, like gcc for RISC-V, every extension of `/proc/cpuinfo`'s ISA
the compiler accepts), over 1 MiB of ASCII or mixed text (an eighth
2-byte, a sixteenth each 3 and 4-byte characters), in MB/s:

| Ryzen 9 9950X3D | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|-----------------|------:|------:|-----:|-------:|------------:|------------:|
| rivr scalar | 5650 | 3530 | 4853 | 5628 | 5636 | 578 |
| rivr SSE2 | 42228 | 3477 | 76875 | 47515 | 36555 | 691 |
| rivr AVX2 | 64689 | 3393 | 79812 | 48408 | 64730 | 663 |
| rivr AVX-512 | 80271 | 3492 | 83637 | 48154 | 73925 | 632 |
| gcc 16.1 `-O2` | 5699 | 5724 | 4915 | 5663 | 5697 | 590 |
| gcc `-O3 -march=native` | 176779 | 20634 | 83004 | 50724 | 182253 | 549 |
| clang 23.1.2 `-O2` | 5313 | 5445 | 76154 | 47307 | 5314 | 570 |
| clang `-O3 -march=native` | 5319 | 49972 | 78135 | 46545 | 5308 | 547 |

| Cortex-A720 | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|-------------|------:|------:|-----:|-------:|------------:|------------:|
| rivr scalar | 1676 | 1195 | 1560 | 2496 | 1530 | 304 |
| rivr NEON | 9595 | 1195 | 26466 | 2496 | 9531 | 300 |
| rivr SVE | 4745 | 1156 | 18440 | 2309 | 4928 | 302 |
| gcc 15.2 `-O2` | 1997 | 2496 | 1785 | 2496 | 2455 | 346 |
| gcc `-O3 -march=native` | 18535 | 2424 | 26001 | 12578 | 18502 | 277 |

| SpacemiT K3 | ascii | count | lead | latin1 | valid ASCII | valid mixed |
|-------------|------:|------:|-----:|-------:|------------:|------------:|
| rivr scalar | 858 | 793 | 666 | 999 | 874 | 180 |
| rivr V | 3044 | 666 | 15425 | 999 | 3044 | 126 |
| rivr Zba, Zbb, Zvbb, V | 3044 | 666 | 15448 | 999 | 3044 | 126 |
| gcc 16.1 `-O2` | 999 | 942 | 999 | 999 | 666 | 209 |
| gcc `-O3`, native ISA | 1998 | 666 | 5810 | 6127 | 1998 | 195 |

On the K3 these loops take whole cycles per byte (666, 999 and 1998 MB/s
are 3, 2 and 1 cycles at 2.0 GHz). Its vector decoder of mixed text is
slower than the scalar one.

What the numbers show:

- Element-wise loops (`lead`) run as fast as gcc `-O3`; SVE at 0.7x of
  it, one vector per step (NEON runs four). Before the whole-vector step
  the index waited for `whilelt` and `cntp` of the previous step: 6659
  MB/s.
- Search loops reach a third to a half of gcc's: rivr checks the bound
  and the page for every vector, gcc peels to an aligned start (an
  aligned vector never crosses a page) and counts the iterations (since
  F31 rivr peels too and reaches gcc -O3: ascii 168375 against 159128,
  valid ASCII 166743 against 169083 MB/s in one run); its
  `vpcmpltb` also takes the `& 0x80` into a signed compare. SVE's
  first-faulting search (`setffr`, `rdffr`) is slower than NEON's at 128
  bits.
- Loops over two lane widths compute in lanes of the wider one: `latin1`
  runs at gcc `-O3`'s speed (bytes extended into 16-bit lanes, 47515 to
  48408 MB/s, measured after the widening). The sum over the elements
  (`count`, a compare as 0 or 1 into a word) accumulates in 64-bit lanes:
  3140 scalar, 10219 MB/s with AVX2, 16419 with AVX-512 (gcc `-O3`:
  19125). SSE2 compares the quads too now (`pcmpeqd`, `pshufd`, `pand`),
  two bytes per vector: on the FX-6100 (no AVX2) 1018 to 1233 MB/s
  (SSE4.1 2221, gcc `-O2` 3889 with byte compares), on the Ryzen 3170 to
  2930, below the scalar loop. What SSE2 lacks most is `pmovzxbq`: its
  two bytes into two quads take a 16-bit load, `movd` and three unpacks
  (with `pmovzxbq` instead: 4250; with `pcmpeqq` instead: 3630). Counting
  in byte lanes, as gcc does, would avoid both.
- The decoder of mixed text is scalar in both.

### Integer kernels

`lib/adler32.rv` is Adler-32 (RFC 1950) twice: zlib's running sums
byte by byte, and per block as two sums over the bytes (`b` weighted).
`tests/adler32.rv` checks both against zlib's values (`"Wikipedia"` is
0x11e60398) at all lengths up to 300, past the block size and continued
piece by piece. `lib/image.rv` holds 8-bit image kernels: gray from
RGBA and from planes (BT.601), RGB to YCbCr (libjpeg's `jccolor.c` fixed
point), alpha blending (exact `/ 255`), saturating add, threshold, 3x3
Gaussian blur and Sobel magnitude; `tests/image.rv` checks them against
the same loops in C. `kernels.sh` times them like the UTF-8 kernels, with
gcc also at `-O2` without vectorization, the scalar code generator
against scalar C (MB/s for Adler-32 over 1 MiB, Mpixel/s on 1920 x 1080):

| rivr scalar vs gcc `-O2` scalar | bytes | sums | rgba-y | planar-y | ycbcr | blend | adds | thresh | blur | sobel |
|---------------------------------|------:|-----:|-------:|---------:|------:|------:|-----:|-------:|-----:|------:|
| Ryzen 9 9950X3D, rivr | 5523 | 2925 | 1810 | 2111 | 719 | 1893 | 3477 | 4118 | 1170 | 693 |
| Ryzen 9 9950X3D, gcc 16.1 | 5514 | 3362 | 2339 | 2301 | 878 | 1878 | 3932 | 4844 | 1678 | 962 |
| Ryzen 9 9950X3D, clang 23.1.2 | 5324 | 4786 | 1746 | 1900 | 778 | 1687 | 4402 | 5314 | 1589 | 401 |
| Cortex-A720, rivr | 2231 | 975 | 600 | 807 | 210 | 630 | 1191 | 1665 | 357 | 244 |
| Cortex-A720, gcc 15.2 | 1636 | 1647 | 866 | 822 | 395 | 825 | 1182 | 1759 | 471 | 427 |
| SpacemiT K3, rivr | 623 | 515 | 230 | 314 | 90 | 320 | 481 | 666 | 145 | 96 |
| SpacemiT K3, gcc 16.1 | 998 | 665 | 398 | 291 | 165 | 358 | 498 | 999 | 250 | 200 |

zlib's `adler32` runs at 5651 and 2282 MB/s; gcc `-O3 -march=native`
vectorizes the block sums and every image kernel (5 to 40 times the
scalar code). rivr vectorizes the image kernels in lanes as wide as their
values need (bytes extended, stored truncated), selects by lane masks and
interleaved pixels as groups, in Mpixel/s on the Ryzen (selects measured
after the widening, a session apart; `rgba-y`, `planar-y` and `ycbcr`
the median of three runs after the interleaved groups):

| Ryzen 9 9950X3D | rgba-y | planar-y | ycbcr | blend | blur | adds | thresh | sobel |
|-----------------|-------:|---------:|------:|------:|-----:|-----:|-------:|------:|
| rivr scalar | 1635 | 1906 | 645 | 1771 | 1101 | 3164 | 3689 | 637 |
| rivr SSE2 | 1628 | 6728 | 647 | 1781 | 4609 | 11257 | 67621 | 642 |
| rivr AVX2 | 3809 | 3571 | 649 | 7100 | 8583 | 19852 | 68888 | 641 |
| rivr AVX-512 | 22651 | 30676 | 651 | 22576 | 20674 | 40926 | 67357 | 11592 |
| gcc `-O3 -march=native` | 23521 | 30486 | 6545 | 19646 | 20061 | 53509 | 78980 | 18108 |

`blend` needs 32-bit lanes (`(t + (t >> 8)) >> 8` of a sum up to 130050),
as `rgba-y`'s 32-bit pixels: SSE2 multiplies them by `pmuludq` pairs now
(the table's row is from before; after, under load, `blend` 1761 to 2135
and `rgba-y` 1761 to 1815 on the Ryzen, on the FX-6100 376 to 694 and
486 to 618, gcc `-O2` 473 and 503); `planar-y`
16-bit ones, but with its four constants it exceeds the eight vector
registers of SSE2 and AVX2 then (xmm6 to xmm13): its splats are made at each
use now (SSE2 `movd` and `pshufd`, AVX2 `vmovd` and `vpbroadcastw`, the
reason AVX2 is slower here), as `rgba-y`'s on AVX2 (one RGBA pixel per
32-bit lane, its bytes by shifts and masks; before 1692, 1699 with
AVX-512). `sobel` exceeded them; since vectors spill and the budget is the register file (16 `xmm`) it vectorizes: SSE2 746 to 3436 Mpixel/s (clang 2048), AVX2 735 to 6141 on the Ryzen 9 9950X3D. `blur` reads three rows at `x - 1`,
`x` and `x + 1` in 16-bit lanes; `thresh` compares bytes (the sign bits
flipped) and stores the mask itself. Not vectorized yet: `ycbcr` on x86
(3-byte pixels, see the loop vectorizer).
Adler-32's block sums vectorize with the counter in the lanes (`w +=
(m - k) * p[i + k]`, two sums in 32-bit lanes; `s` has no extension, its
users read 32 bits): `m - k` is a vector induction variable stepped by
`-lanes`, so a step of AVX2 is `vpmovzxbd`, two `vpaddd`, `vpmulld` and
the `vpaddd` of the variable per 8 bytes. In MB/s on the Ryzen: scalar
2681, SSE2 2708 (scalar: no 32-bit products; with `pmuludq` pairs 5951,
measured under load), AVX2 17910, AVX-512 31540
(before: 2761 with every unit); gcc `-O3 -march=native` 30587. On the
FX-6100, SSE2 782 to 2139 MB/s, gcc `-O2` 2053 (SSE4.1 6119). Under
qemu, `tests/adler32.rv` runs 32% fewer instructions on AArch64 NEON
(2.010M to 1.366M; `adler32_sums` 880K to 237K), 37% on RISC-V V at VLEN
128 (2.566M to 1.629M; `adler32_sums` 1073K to 136K) and 24% with SVE at
128 bits (2.017M to 1.540M).
NEON, SVE and RVV vectorize the same loops: `tests/image.rv` runs 16% fewer
instructions on AArch64 (NEON) and 17% on RISC-V V (VLEN 128) under qemu,
`tests/utf8.rv` 5% and 7% (`qemu-insns.sh`). With the interleaved pixels
(`ld4`/`ld3`, SVE `ld4b`/`ld3b`, RVV `vlse8`; `ycbcr`'s nine constants
rematerialized on NEON and SVE) `tests/image.rv` runs another 11% fewer
on NEON (592856 to 529520) and SVE at 128 bits (567465 to 506408), 10%
on RVV (767746 to 694480); `rgba_gray` alone over 10 x 4096 pixels
(with the setup loop of 16384 bytes) 1024212 to 246602 instructions on
NEON, 1147034 to 322824 on RVV, `rgb_ycbcr` 1966332 to 733032 and
2621634 to 953114.
What the scalar numbers show:

- `adds`, `thresh` and `sobel` lost up to 10 times (388, 445 and 168 on
  the Ryzen, 211, 225 and 86 on the Cortex-A720) while rivr branched on
  the `if` expressions (taken at random on these pixels); with
  if-conversion to selects they run at 0.85x to 1.0x of gcc, Sobel at
  0.5x to 0.66x.
- On AArch64 `madd`/`msub` took the multiply-heavy kernels from 484 to
  600 (`rgba-y`), 601 to 807 (`planar-y`) and 281 to 357 (`blur`);
  `ycbcr` and `sums` stay at about half of gcc. Aligning loop heads to
  32 bytes took the byte loop from 1299 (its loop crossed a 32-byte
  fetch block) to 2231 MB/s.

### LINPACK

`lib/linpack.rv` is netlib's `linpackc.new` (Bonnie Toy, Will
Menninger, Jack Dongarra) in double precision, ported as it is: `matgen`,
`dgefa`, `dgesl` and the BLAS `daxpy`, `ddot`, `dscal` (rolled and
unrolled), `idamax`, C's `int` as `isize` for indices and sizes (`i32` for
`matgen`'s generator and for what the C driver shares: `ipvt`, `info` and
the flags) and its `for` loops as `for`; the C functions are retyped the
same way (`ptrdiff_t`), so both run the same loops. With `isize` instead
of `i32`, `tests/linpack.rv` runs 8.8% fewer instructions on x86-64, 7.6%
on AArch64 and 0.9% on RISC-V (qemu), the same on 32-bit targets; the
Cortex-A720 and K3 rows below are from `i32` builds on both sides.
`tests/linpack.rv` solves the
original 100 x 100 system (`lda` 200) rolled, unrolled and transposed;
the bits of every result equal those of netlib's code compiled with
`-ffp-contract=off` on all six targets (the test passes it).
`kernels.sh linpack` times the solve (`dgefa` and `dgesl`, MFLOPS) on
100 x 100 and 500 x 500 against the original functions
(`tests/bench/linpackk.c`); gcc may contract into fused multiply-adds
(its default on AArch64); rivr, measured before its own contraction,
rounded every operation as written in these rows:

| MFLOPS | 100 | 100 unrolled | 500 | 500 unrolled |
|--------|----:|-------------:|----:|-------------:|
| Ryzen, rivr scalar | 8153 | 8109 | 8586 | 9187 |
| Ryzen, gcc `-O2` scalar | 8511 | 9237 | 8751 | 9436 |
| Ryzen, rivr SSE2 | 13325 | 8225 | 14172 | 9207 |
| Ryzen, rivr AVX2 | 17276 | 8201 | 20777 | 9078 |
| Ryzen, rivr AVX-512 | 15176 | 7785 | 21261 | 9198 |
| Ryzen, gcc `-O3 -march=native` | 13535 | 19775 | 20968 | 25888 |
| Ryzen, clang `-O2` scalar | 9360 | 8886 | 9284 | 9208 |
| Ryzen, clang `-O3 -march=native` | 16009 | 9094 | 21714 | 9531 |
| Cortex-A720, rivr scalar | 2620 | 2867 | 2867 | 2849 |
| Cortex-A720, gcc `-O2` scalar | 2853 | 4388 | 2922 | 3694 |
| Cortex-A720, rivr NEON | 4596 | 2752 | 4101 | 2828 |
| Cortex-A720, gcc `-O3 -march=native` | 5391 | 5251 | 4261 | 4356 |
| K3, rivr scalar | 1073 | 1129 | 1224 | 1361 |
| K3, gcc `-O2` scalar | 1324 | 1418 | 1577 | 1725 |
| K3, rivr V | 1469 | 1070 | 1785 | 1343 |
| K3, gcc `-O3`, native ISA | 826 | 1760 | 879 | 2244 |

With the unrolled loops re-rolled (above), rivr `-O3` with AVX2 on the
Ryzen (`kernels.sh linpack`, `PIN=6`): 100-u 8321 to 19760 and 500-u
9224 to 25772 MFLOPS against gcc `-O3 -march=native`'s 21527 and 27112
(with `-fassociative-math` 21305 and 26912); AVX-512 8186 to 18331 and
9261 to 24498, the rolled columns and the scalar build unchanged.

Two fixes came from it (Ryzen scalar 5345 -> 8308 rolled): an `i32`
counter below an `i32` bound needs no sign extension after `+= 1`
(`p + 1` of a phi whose every entry is guarded by `v < n`, `n` a
sign-extended 32-bit value; arguments the convention extends count as
extended), and x86 copies the dying operand of a commutative `addsd` or
`mulsd` into its destination. The unrolled loops step by 4 and keep the
extension (they could wrap); on the Cortex-A720 they lose to gcc's
`fmadd` (rivr has contracted since, see the optimizer).

### SciMark 2.0

`lib/scimark.rv` is SciMark 2.0 (Roldan Pozo and Bruce Miller,
NIST, public domain) ported from its C version as it is: the generator,
FFT, SOR, Monte Carlo, sparse matrix multiply (compressed rows) and LU;
2D arrays as row pointers, C's `int` as `isize` for sizes and indices
(`i32` in the generator and in the index arrays `row`, `col` and `pivot`
the C driver shares; SciMark's C kernels are retyped the same way, with
`ptrdiff_t`): 1.2% fewer instructions than with `i32` on x86-64, 0.9% on
AArch64 (qemu).
The FFT's sine comes from `lib/math.rv`,
fdlibm 5.3's `sin` and `cos` ported as they are (the kernels, Cody-Waite
and Payne-Hanek argument reduction; `__HI`/`__LO` by `bitcast`, its `goto
recompute` a labelled loop; `__ieee754_rem_pio2` returns its quadrant and
the two parts of the reduced argument as three results instead of through
`y[2]`, 8.4% fewer cycles for `sin` + `cos` of reduced arguments on the
Ryzen, the same bits): `tests/math.rv` checks them bit for
bit against fdlibm on every target, and a million random arguments of all
magnitudes matched fdlibm exactly (glibc within 1 ulp). `tests/scimark.rv`
runs the default problems: its bits equal those of SciMark's C code
(compiled without contraction, with fdlibm's `sin`; the test passes
`-ffp-contract=off`) on all six targets.
`kernels.sh scimark` times the five kernels against SciMark's C files
(`tests/bench/scimark`, sizes and indices `ptrdiff_t`, renamed per build
by `scimarkk.h`), in SciMark's MFLOPS (the Cortex-A720 and K3 rows from
`i32` builds on both sides):

| MFLOPS | FFT | SOR | MC | sparse | LU | composite |
|--------|----:|----:|---:|-------:|---:|----------:|
| Ryzen, rivr scalar | 4125 | 1932 | 1378 | 6895 | 8602 | 4586 |
| Ryzen, gcc `-O2` scalar | 4471 | 1946 | 1905 | 6948 | 8537 | 4761 |
| Ryzen, rivr SSE2 | 4220 | 1932 | 1378 | 7202 | 14258 | 5798 |
| Ryzen, rivr AVX2 | 4276 | 1940 | 1394 | 7124 | 19871 | 6921 |
| Ryzen, rivr AVX-512 | 4278 | 1947 | 1396 | 7186 | 19989 | 6959 |
| Ryzen, gcc `-O3 -march=native` | 5525 | 4566 | 1905 | 6935 | 17957 | 7378 |
| Ryzen, clang `-O2` scalar | 4482 | 3904 | 2109 | 8421 | 8263 | 5436 |
| Ryzen, clang `-O2` | 5422 | 3877 | 529 | 8416 | 11146 | 5878 |
| Ryzen, clang `-O3 -march=native` | 5796 | 4587 | 591 | 7504 | 14284 | 6552 |
| Cortex-A720, rivr scalar | 1274 | 1076 | 557 | 2610 | 2606 | 1624 |
| Cortex-A720, gcc `-O2` scalar | 1714 | 1189 | 414 | 2932 | 3124 | 1875 |
| Cortex-A720, rivr NEON | 1288 | 1076 | 557 | 2610 | 4974 | 2101 |
| Cortex-A720, gcc `-O3 -march=native` | 1796 | 2027 | 419 | 2127 | 5147 | 2303 |
| K3, rivr scalar | 598 | 605 | 216 | 661 | 1167 | 649 |
| K3, gcc `-O2` scalar | 893 | 673 | 143 | 852 | 1204 | 753 |
| K3, rivr Zba, Zbb, Zvbb, V | 643 | 605 | 213 | 812 | 1584 | 771 |
| K3, gcc `-O3`, native ISA | 888 | 1124 | 149 | 175 | 859 | 639 |

### CoreMark workloads

`lib/coremark.rv` ports the workloads of EEMBC's CoreMark
(Apache-2.0, kept in the file): the linked list find, reverse and merge
sort with function pointer comparators, the 16-bit matrix operations, the
number recognizing state machine, the CRCs, and `iterate` with static
memory (pointer aligned in both ports: the list at its start holds
pointers, SPARC V9 traps on misaligned ones), C's `for` loops as `for` (the matrix kernels count and index
with `usize` instead of C's `ee_u32`: 6.7% fewer instructions on RISC-V,
without zero extensions, the same on 32-bit targets). C's integer
promotions are written out (16-bit values computed at
32 bits, then truncated). The state machine returns its end state and the
input past the token as two results instead of advancing a `**u8` (the
same speed: 51152 against 51295 iterations/s, 8 alternating runs on the
Ryzen; 1.6% fewer instructions). A port is a modified copy, so these are
CoreMark-derived figures, not CoreMark scores (`tests/bench/coremark/LICENSE.md`).
`tests/coremark.rv` runs the 2K performance and validation runs (10
iterations each) on all targets: the list, matrix and state CRCs are
EEMBC's known values, and the final CRC equals the C code's.
`kernels.sh coremark` times 20000 iterations of the performance run against
EEMBC's C files in `tests/bench/coremark` (unchanged, plus a port header and
`core_run.c` with `iterate` and the setup, renamed per build by
`coremarkk.h`), which must give the same CRCs:

| iterations/s | Ryzen 9 9950X3D | Cortex-A720 | SpacemiT K3 |
|--------------|----------------:|------------:|------------:|
| rivr `-O1` scalar, first port | 33996 | 13847 | |
| rivr `-O1` scalar | 51353 | 18335 (4499fdf) | 9583 |
| rivr `-O2` scalar (53e5d45) | 53038 | | |
| rivr `-O1` Zba, Zbb | | | 9743 |
| C `-O2` scalar | 58958-59034 | 24755 | 12846 |
| C `-O3 -march=native` | 58825 | 26589 | 9128 (native ISA) |
| clang 23.1.2 `-O2` scalar | 62977 | | |
| clang `-O3 -march=native` | 66519 | | |

rivr runs at 0.90x (Ryzen, 53e5d45), 0.74x (Cortex-A720, an earlier build) and
0.75x (K3) of gcc `-O2`, from 0.57x and 0.56x for the first port. Profiled against EEMBC's C code (perf, rivr's line table),
the gap closed by generic optimizations: the CRC bit's data-dependent
diamond if-converted (a budget per side) so its loop unrolls, known and
demanded bits (masks, shifts), DFA jump threading of the state machine,
bounded narrow induction increments, strength reduction of the matrix
index products, narrow accumulators extended after their loop, and
rematerialized constants in the register allocator. gcc 15 recognizes
the bitwise CRC loop as an idiom (`-foptimize-crc`, worth 6% here);
rivr's bit loop is faster than gcc's own bit loop. Since then (0.82x to
0.87x on the Ryzen): compares folded into each select, nested loop headers
separated so inner loops rotate, 32-bit compares, merged range and
two-value conditions (the state machine runs as many instructions as
gcc's), scalar replacement of the list's key. What is left: the matrix
accumulators gcc keeps in registers (C's type-based aliasing), the
predictable branch of `matrix_sum` (gcc branches, rivr and clang select),
and register pressure in the large inlined matrix code and the merge sort
(intervals are not split).

### Richards

Martin Richards' benchmark of system implementation languages (1980,
an operating system kernel's scheduler passing packets between tasks and
devices) is the classic test of dynamic dispatch. His distribution
(cl.cam.ac.uk/~mr10/Bench.html, a C version by M. J. Jordan made ANSI C
by Richards) invites re-implementations in any language; there is no C++
one in it. `lib/richards.rv` re-implements it with the struct
overlay: a task struct per kind derived from `Task` with a virtual
`run(pkt)`, its simulated registers as fields, the scheduler and queues
as in the C version. `tests/bench/richardsk.cpp` is the same in C++
(the same classes and virtual calls, objects on the stack,
`-fno-exceptions -fno-rtti`). `tests/richards.rv` checks the packet and
hold counts the C version prints (23246 and 9297 for 10000 idle task
runs) on all targets; `kernels.sh richards` checks every build for 10000
and 1000000 runs and times 1000000, in ms (Ryzen 9 9950X3D, best of 5,
three runs; g++ 16.1, clang++ 23):

| ms | g++ | clang++ |
|----|----:|--------:|
| C++ `-O2` without vectorization | 23.0-23.3 | 25.6 |
| C++ `-O2` | 22.8-23.1 | 22.8 |
| C++ `-O3 -march=native` | 23.2-23.3 | 19.3-19.5 |
| rivr `-O1` scalar | 22.1-23.0 | |
| rivr `-O2` scalar (53e5d45) | 22.0 | |

rivr's virtual calls (a load of the vtable pointer and the entry, an
indirect call) run as fast as g++'s and clang++'s at `-O2`.

### Half precision layer

`lib/nn16.rv` is a small neural network layer in `f16`, the main use of
half precision: `f16` weights and activations, `f32` sums. `kernels.sh
nn16` (in the default suites) times a 256 x 256 matrix-vector product
(`matvec`) and a 64 x 64 x 64 matrix product with the second matrix
transposed (`matmul`) in MFLOPS, and ReLU, GELU (tanh approximation,
`tanhf`) and softmax (`expf`) over 4096 elements in Melem/s, against the
same loops in C with `_Float16` (`tests/bench/nn16k.c`). The results agree
within 2 `f16` ulps (relative 2^-9; the products near 0 within 2^-14), not
bit for bit: contracted and plain `f32` sums and libm's `expf` and `tanhf`
differ in the last `f32` bits, which can round to a neighbouring `f16`.
Where the C compiler lacks `_Float16` (32-bit and 64-bit PowerPC, gcc
before 12, tcc) a compile probe leaves the C rows out (`n/a`) and rivr's
rows run. At `-O2` none of the five loops vectorizes: the products are
ordered `f32` sums (RVV's ordered `vfredosum` lost on the X100, see the
vectorizer), ReLU needs float lane compares, GELU and softmax call
`tanhf` and `expf`; gcc keeps the products scalar too. From `-O3` on
(`-fassociative-math`) the products are partial sums in lanes: rivr
`-O3 --cpu +avx2` matvec 65329, matmul 35994 against gcc's "C -O3 native
assoc" 4878, 5975 (gcc does not vectorize sums of converted `f16`); on
the X100 matvec 5621, matmul 3504 against gcc 5180, 3842 (matmul 0.91x;
one accumulator vector per whole-vector step: interleaving the scalable
whole-vector loop with 2 or 4 accumulators measured slower on the X100,
matvec/matmul 5230/2947 for 4 at LMUL 2, 5511/3299 for 2 at LMUL 2,
5254/2824 for 2 at LMUL 4, 3107/2282 for 4 at the LMUL 1 the larger loop leaves, so the FMA chain
is not the limit at these lengths and it was not kept). Ryzen 9 9950X3D, gcc 16.1 (`PIN=6`; `f16c` implies
`avx`, `avx2` implies `f16c`; without F16C the soft conversions):

| | matvec | matmul | relu | gelu | softmax |
|---|---:|---:|---:|---:|---:|
| rivr `-O2` scalar (soft conversions) | 939 | 996 | 1095 | 150 | 128 |
| rivr `-O2 --cpu +f16c` | 4012 | 4734 | 2462 | 195 | 253 |
| rivr `-O2 --cpu +avx2` | 3284 | 4429 | 2500 | 238 | 251 |
| C `-O2` (libgcc conversions) | 316 | 312 | 299 | 49 | 15 |
| C `-O3 -march=native` (F16C conversions) | 4883 | 5968 | 2777 | 223 | 169 |

The AVX2 row's products lose to F16C alone by the fused accumulator
(`vfmadd231ss` 4 cycles a step against `vaddss` 2 on Zen 5): without a
CPU model contraction fuses it (a model of higher FMA than add latency
keeps it apart). SpacemiT X100 (`--cpu rva23 --cpu +zfh+zvfh`; gcc's
`-O2` lacks Zfh, only its `-march=native` row is at rivr's level):
matvec 1428, matmul 1441, relu 210 against gcc `-march=native` 878, 873,
2913 MFLOPS / Melem/s.

### rivr, gcc, clang and tcc

Where tcc (Fabrice Bellard's Tiny C Compiler, a single-pass compiler
without an optimizer) is installed, `make bench` builds the C side with it
as well (`TCC` names it, empty skips it): `sha256.sh`, `dhrystone.sh` and
`kernels.sh` add a tcc row, except for Richards (C++). The tcc build must
compute the same results. tcc 0.9.27-32b5977 wrote the offsets of its
unwind entries into `.eh_frame` instead of the RELA addends, so every
entry pointed at the start of `.text` and `ld` refused the overlap (T2's
package carries the fix, `eh-frame-rela.patch`); the benchmarks build tcc's
objects with `-fno-asynchronous-unwind-tables`, so they link with either.
Best of three runs of each script with gcc and three with clang as `CC`
(`CXX=clang++`) on the Ryzen 9 9950X3D at 6a9774e, pinned (`PIN=6`), gcc 16.1, clang 23.1.2, tcc 0.9.27-32b5977:
the scalar builds (`-O2` without vectorization; SHA-256's C build is plain
`-O2`, its round function stays scalar) against tcc. The rivr rows are the
best of six runs, tcc's of the three gcc sessions.

| Ryzen 9 9950X3D | rivr `-O2` | gcc `-O2` | clang `-O2` | tcc | rivr vs tcc | gcc vs tcc | clang vs tcc |
|-----------------|-----------:|----------:|------------:|----:|------------:|-----------:|-------------:|
| SHA-256 (MB/s) | 443.6 | 463.6 | 485.5 | 89.8 | 4.94x | 5.16x | 5.41x |
| Dhrystone (DMIPS) | 175329 | 68321 | 173875 | 18928 | 9.26x | 3.61x | 9.19x |
| UTF-8 ascii (MB/s) | 5651 | 5684 | 5696 | 2644 | 2.14x | 2.15x | 2.15x |
| UTF-8 count | 3598 | 3704 | 6613 | 1383 | 2.60x | 2.68x | 4.78x |
| UTF-8 lead | 4894 | 4897 | 6528 | 1798 | 2.72x | 2.72x | 3.63x |
| UTF-8 latin1 | 5655 | 5657 | 10330 | 1902 | 2.97x | 2.97x | 5.43x |
| UTF-8 valid ASCII | 5643 | 5698 | 5693 | 2643 | 2.14x | 2.16x | 2.15x |
| UTF-8 valid mixed | 584 | 584 | 590 | 385 | 1.52x | 1.52x | 1.53x |
| Adler-32 bytes (MB/s) | 5605 | 5526 | 5685 | 1693 | 3.31x | 3.26x | 3.36x |
| Adler-32 sums | 2916 | 3356 | 5088 | 1089 | 2.68x | 3.08x | 4.67x |
| image rgba-y (Mpixel/s) | 1890 | 2333 | 1855 | 617 | 3.06x | 3.78x | 3.01x |
| image planar-y | 2106 | 2296 | 1989 | 1003 | 2.10x | 2.29x | 1.98x |
| image ycbcr | 781 | 875 | 820 | 369 | 2.12x | 2.37x | 2.22x |
| image blend | 1969 | 1874 | 1787 | 781 | 2.52x | 2.40x | 2.29x |
| image adds | 3933 | 3973 | 4689 | 262 | 15.01x | 15.16x | 17.90x |
| image thresh | 4798 | 4846 | 5785 | 325 | 14.76x | 14.91x | 17.80x |
| image blur | 1482 | 1674 | 1388 | 461 | 3.21x | 3.63x | 3.01x |
| image sobel | 774 | 959 | 402 | 131 | 5.91x | 7.32x | 3.07x |
| LINPACK 100 (MFLOPS) | 8615 | 9042 | 9795 | 1921 | 4.48x | 4.71x | 5.10x |
| LINPACK 100 unrolled | 9041 | 9820 | 9255 | 2502 | 3.61x | 3.92x | 3.70x |
| LINPACK 500 | 9082 | 9237 | 9607 | 2268 | 4.00x | 4.07x | 4.24x |
| LINPACK 500 unrolled | 9747 | 9934 | 9451 | 2756 | 3.54x | 3.60x | 3.43x |
| SciMark FFT (MFLOPS) | 4280 | 4732 | 4632 | 1297 | 3.30x | 3.65x | 3.57x |
| SciMark SOR | 2135 | 2138 | 4208 | 1842 | 1.16x | 1.16x | 2.28x |
| SciMark Monte Carlo | 1485 | 2014 | 2014 | 307 | 4.84x | 6.56x | 6.56x |
| SciMark sparse | 7466 | 7274 | 8750 | 1685 | 4.43x | 4.32x | 5.19x |
| SciMark LU | 9319 | 9000 | 9541 | 2496 | 3.73x | 3.61x | 3.82x |
| SciMark composite | 4923 | 5023 | 5828 | 1525 | 3.23x | 3.29x | 3.82x |

Over the 26 rows without Dhrystone and the composite, in the geometric
mean, rivr's scalar code runs at 3.40x of tcc's, gcc's at 3.59x and
clang's at 3.83x: rivr at 0.95x of gcc and 0.89x of clang (0.94x and 0.88x
at be7aa1a, 0.92x and 0.84x before e1de08a and 4dfce73), against the
faster of the two per row at 0.83x. The vector builds over the 25 kernel rows: rivr's SSE2
build at 1.89x of gcc `-O2` (T2's gcc targets `nocona`, SSE3, and its
`-O2` vectorizer is cheap) and 0.98x of clang `-O2`; the better of rivr's
AVX2 and AVX-512 builds at 0.81x of gcc and 1.16x of clang
`-O3 -march=native`, 0.75x of the faster per row. tcc keeps
values in memory between statements and branches on every `if` (no
selects: `adds` and `thresh` branch per pixel on random data). clang's
scalar code unrolls the byte loops (UTF-8 `count`, `lead`, `latin1`,
Adler-32 `sums`) and runs SOR at twice the others, its `Gi[j]` kept in
registers; its Sobel runs at 0.42x of gcc's. Dhrystone's rivr row
includes its compile-time evaluation, as does clang's (gcc `-O2
-fno-inline` makes 51193 DMIPS, 2.70x tcc). With vectorization, clang
`-O2` runs SciMark's Monte Carlo at 573 MFLOPS, a quarter of its scalar
build.

### Where rivr loses

Measured on the Ryzen 9 9950X3D at be7aa1a: `perf stat` cycles and
instructions per element of single-kernel drivers (user mode, pinned to an
idle core; the host ran an LTO build during most of the analysis, so
cycles, not wall times, carry the comparisons), per-function counters from
`perf record`, and the hot loops of rivr (`objdump -d` of `-c` objects)
against gcc's and clang's. A cause counts as confirmed where rivr's code
edited by hand (its disassembly reassembled and linked in place of the
function) or a rivr source variant reaches the speed in the last column.
Ratios are rivr against the faster C compiler of the row.

Scalar builds (rivr `-O2 --no-feature vec` against `-O2` without
vectorization), the largest gaps first:

| Row | rivr | best C | ratio | Measured cause | Confirmed by |
|-----|-----:|-------:|------:|----------------|--------------|
| SciMark SOR | 1992 | 3933 (clang) | 0.51 | `Gi[j]` and `Gi[j - 1]` stored and loaded again by the next iteration: 70 store-to-load forwards per 1000 instructions (gcc `-O2` with its vectorizer 0.1); 16.6 cycles per element against clang's 8.4 | the values carried in registers (source): 3876 MFLOPS, 1.95x (F1) |
| UTF-8 count | 3360 | 6225 (clang) | 0.54 | one taken branch per byte; `(x & 0xc0) != 0x80` as `and`, `cmp`, `setne`, `movzx`, `lea` where clang compares the signed byte with -64 | unrolled by 4 (source): 1.725 to 1.333 cycles per byte (clang 1.144) (F4, F10) |
| UTF-8 latin1 | 5413 | 10051 (clang) | 0.54 | one taken branch per element | unrolled by 4: 9522 MB/s, 1.76x (F4) |
| Adler-32 sums | 2780 | 4796 (clang) | 0.58 | 10 instructions per byte: `m - k` recomputed (not strength-reduced), the live-out copy of `w` in the loop, no unrolling | unrolled by 4: 2.08 to 1.64 cycles per byte (clang 1.29) (F4, F9, F13) |
| SciMark Monte Carlo | 1410 | 2125 (clang) | 0.66 | 15.3 cycles per sample (gcc 11.1, clang 10.2), 77 instructions (61, 54); a dependence chain through `k`: `if k < 0` as `test`+`cmovl` on the sign-extended `k` (`movslq`, `lea`, `movslq`) where gcc's `cmovs` uses the flags of the `sub`; `cvtsi2sd` without a dependency-breaking `xorps`, which chains every call to the previous sample's `x * x + y * y`; `under_curve += (c)` as `setae`, `movzx`, `test`, `cmovne`; `x` reloaded twice from its spill | step by step by hand: loop and `xorps` 13.9, `k` in 32 bits 12.6, `sub`/`cmovb` for the index wrap 12.3, `cmovs` on the flags of the `sub` 10.7 cycles per sample: 1.43x, ahead of gcc (F5) |
| image thresh | 3807 | 5626 (clang) | 0.68 | 9 instructions per pixel (clang 4.75): 255 and 0 materialized per pixel, `cmov` where gcc uses `sbb`, no unrolling | constants hoisted 1.39 to 1.18, `cmp`+`sbb` 1.15 (gcc), unrolled by 4 0.86 cycles per pixel, ahead of clang (F11, F12, F4) |
| image adds | 3351 | 4502 (clang) | 0.74 | constants per pixel, no carry idiom for the saturation, no unrolling; `cmova` (two flags) runs at half the throughput of `cmovb` on Zen 5 | 1.60 to 1.41 (hoisted, `cmovb`), unrolled by 4 1.10 cycles per pixel, ahead of clang (F11, F7, F4, F14) |
| CoreMark workloads | 51179 | 66055 (clang) | 0.77 | the bitwise CRC (`crcu16`, about 200 instructions unrolled, 1915 of 10700 Mcycles) where clang 23 and gcc 16 use a 256-entry table; `matrix_*` sums accumulate in memory (`add %ebx,(%rsi,%r14,4)`); `calc_func` saves six callee-saved registers before its early return; the comparator of the merge sort called indirectly; outer-loop values reloaded inside the matrix loops, 879M taken branches against clang's 365M; the state machine front-end bound (43% of dispatch slots empty, clang 32%) | source variants, cumulative, in cycles: CRC table -14.4%, local matrix accumulator -1.5%, `calc_func` fast path split -1.4%, merge sort specialized -1.0%: 0.935x of clang (F15, F1, F18, F17) |
| image rgba-y | 1820 | 2236 (gcc) | 0.81 | shared `i << 2` not folded into the addresses (`mov`, `shl` per pixel); gcc stores the high byte from `%dh` | folded by hand 2.97 to 2.68 cycles per pixel, +11%; gcc's own loop with `shr` in place of the `%dh` store runs 2.60 (F19, F20) |
| image sobel | 768 | 921 (gcc) | 0.83 | a spill reloaded and two `$0xff` materialized per pixel; `abs` as `mov`, `neg`, `test`, `cmovl`; the clamp by `cmovl` | spill and constants hoisted 7.01 to 6.76, `abs` by the flags of `neg` and `cmovns` 5.67, clamp by `cmovb` 5.50 cycles per pixel, ahead of gcc (F11, F6, F7) |
| SciMark sparse | 7281 | 8534 (clang) | 0.85 | `row[r + 1]` loaded again as the next `row[r]` (across the store to `y[r]`) | the reuse in the source: +14%, clang's speed; unrolling by 4 does not help rivr (F1) |
| UTF-8 lead | 4647 | 5362 (clang) | 0.87 | one taken branch per byte | unrolled by 4: 6351 MB/s, 1.37x (F4) |
| LINPACK 100 unrolled | 8321 | 9471 (gcc) | 0.88 | `n % 4` by `idiv` (and `n % 5`); `da == 0.0` through `setcc`; `dy[i]` addressed by index where gcc advances a pointer; no clone for `incx = incy = 1` (gcc's `.constprop`) | cumulative: clone +1.5%, `n & 3` +4%, `ucomisd`+`jp`/`je` +0.4-1.4%, pointer induction +3%: 0.955x of gcc; the rest is gcc inlining `idamax` into `dgefa` (F16, F21, F13, F17) |
| image ycbcr | 744 | 839 (gcc) | 0.89 | `rgb[3 * i]` as an `lea` per pixel on every load's address | a pointer advanced by 3: 7.25 to 6.76 cycles per pixel, +7% (F13) |
| SHA-256 | 421.4 | 461.8 (clang) | 0.91 | the round's adds in source order put `S1`, the last value computed, first: `S1 + hh`, `+ ch`, `+ K[i]`, `+ w[i]`, `+ d` is five dependent adds after `S1` (clang four); `Ch` and `Maj` in five and six operations where `(f ^ g) & e ^ g` and `(b ^ c) & a ^ b & c` take three and four | `t1 = (hh + K[i] + w[i] + ch) + S1` in the source: 1.11x, with the shorter `Ch` and `Maj` 1.15x (1.04x of clang); the shorter forms alone remove 5% of the instructions and no cycles (F2, F3) |
| image blur | 1514 | 1637 (gcc) | 0.92 | one serial chain of eight `lea` | three short sums by hand: 3.56 to 3.21 cycles per pixel, ahead of gcc (F2) |
| SciMark FFT | 4331 | 4561 (gcc) | 0.95 | 37% more instructions (4153M against 3037M; IPC 6.9 against 5.2, +3.6% cycles): `2 * (b + a)` indexes recomputed per iteration; `data[i]` reloaded after the stores to `data[j]` without a test that `j - i != 0` | not confirmed by experiment (F13) |

Richards ties gcc and clang `-O2` (22.4 against 22.8 and 22.9 ms); clang's
`-O3 -march=native` build (19.6 ms) owes its lead to the Zen 5 tuning, not
the instruction set (`-march=x86-64-v3` gains nothing): it avoids indirect
calls through memory, worth -22% to clang's own code, and rivr calls
through registers already. rivr's scheduler loop stores `tcb` and loads it
again, and keeps `st == S_WAITPKT` as a `sete`/`movzbl`/`test` value tested
twice: the task in a local variable (source) takes -10% of the cycles (2.43G
to 2.07G instructions), and `qpkt` inlined (`-O3`; its cost is above the
`-O2` limit of 40) another -6%, ahead of clang `-O3 -march=native` (F22,
F23). (The `sete`/`movzbl`/`test` value is gone since: its compare is
computed again at each of its branches.)

Vector builds: rivr `-O2` (SSE2) against gcc and clang `-O2` (T2's gcc
defaults to `-march=nocona`, SSE3: its FFT uses `addsubpd`; against gcc
`-O2 -march=x86-64` rivr's FFT runs at 0.95x), and the better of rivr's
AVX2 and AVX-512 builds against `-O3 -march=native`:

| Row | rivr | best C | ratio | Measured cause | Confirmed by |
|-----|-----:|-------:|------:|----------------|--------------|
| image ycbcr, native | 745 | 6879 (gcc) | 0.11 | not vectorized: the stride-3 group fails `groupsFit` (power-of-two structures only), on every x86 unit; gcc uses `vpermt2b` and `vpmulld` (7.24 against 0.77 cycles per pixel) | F25 fixed: AVX-512 892 to 7539 Mpixel/s (gcc -O3 -march=native 7016); AVX2 with vector spills and the budget of 16: 880 to 2886 (memory controls, no spill) |
| image adds, SSE2 | 12551 | 43396 (clang) | 0.29 | widened to `i16`, a compare and `xor`/`and`/`xor` select, five instructions to narrow, 8 pixels per block where clang uses `paddusb` | `paddusb` on 16 bytes by hand: 0.428 to 0.096 cycles per pixel, memory bound (F14) |
| image blend, SSE2 | 1812 | 5474 (clang) | 0.33 | not vectorized: `a * x + (255 - a) * y + 128` needs 17 bits, so `i32` lanes, and SSE2 has no `i32` multiply | clang's mixed widths (`pmullw`, widening, `i32` adds) (F26, F27) |
| UTF-8 count, native | 16906 | 50137 (clang) | 0.34 | eight bytes per vector in `i64` lanes (`vpmovzxbq`, `vpandq`, `vpcmpeqq`), `!=` as an equal mask, `not` (`vpternlogq`, `vpxorq`), negation (zero, `vpsubq`) and add; the all-ones and zero vectors rebuilt at every use; one accumulator through all four copies | by hand, cumulative, in cycles per byte: `vpcmpneqq` and `vpsubq` of the mask 0.341 to 0.305, four accumulators 0.218, the compare on the bytes before widening (`vpcmpgtb` with -65, F10) 0.144; clang 0.133: 2.37x (F28, F29, F10) |
| LINPACK 500 / 100 unrolled, native | 9418 / 8436 | 26605 / 21093 (gcc) | 0.35 / 0.40 | the manually unrolled `daxpy`/`ddot` loops stay scalar: no SLP vectorizer | rivr's rolled loops reach 20.5k and 17k (an estimate of SLP's reach, 0.81-0.86x of gcc) (F30) |
| UTF-8 ascii / valid ASCII, native | 76179 / 73236 | 201272 / 199543 (gcc) | 0.38 / 0.37 | the early-exit vector loop checks every 64-byte load for a page crossing and runs the last 63 bytes of each page as scalar steps (rivr starts at byte 1, so every load is misaligned; alignment alone does not matter) | the loop without the check: 0.0803 to 0.0370 cycles per byte, 2.17x, gcc 0.0363 (gcc peels to an aligned load) (F31) |
| SciMark SOR, native | 1992 | 4663 (clang) | 0.43 | as in the scalar row (store-to-load forwarding); gcc and clang contract into FMA | scalar replacement by source: 16.57 to 8.42 cycles per element with AVX-512, gcc -O3 with FMA 7.08 (F1; rivr contracts by default since, measured before) |
| Adler-32 sums, SSE2 | 2778 | 5548 (clang) | 0.50 | not vectorized: no `i32` lane multiply in SSE2 (`pmulld` is SSE4.1) | `--cpu +sse4.1`: 2.08 to 0.725 cycles per byte (gcc -O2 1.14) (F27) |
| UTF-8 count, SSE2 | 3450 | 5489 (clang) | 0.63 | not vectorized: no `i64` lane compare (`pcmpeqq` is SSE4.1) | `--cpu +sse4.1`: 1.674 to 1.150 cycles per byte, gcc's (F10, F27) |
| image blur, SSE2 | 4743 | 7298 (clang) | 0.65 | `pxor` zero per load, five-instruction narrowing, half width | zero hoisted 1.13 to 0.97, `packuswb` 0.90 cycles per pixel (F24, F32, F26) |
| image sobel, native | 11950 | 18146 (gcc) | 0.66 | `abs` in seven instructions, the clamp in five | `vpabsw` 0.443 to 0.318, with `vpminsw` 0.269 cycles per pixel, ahead of gcc (F6) |
| image planar-y, SSE2 | 10670 | 15482 (clang) | 0.69 | `pxor` zero per load, half vectors (`movsd`), narrowing by `psllw`/`psraw`/`packsswb` (before, at the 8-register budget, splats of 77 and 150 rebuilt at every use: 7503 to 10670 with the budget of 16) | budget 10: 0.741 to 0.505; full width with `punpck`, `packuswb` and hoisted splats: 0.344 cycles per pixel, clang's speed (F24, F26, F32) |
| image rgba-y, SSE2 | 2421 | 3342 (clang) | 0.72 | the RGBA group as `i32` lanes multiplied by `pmuludq` pairs (1946 to 2421 with the budget of 16) | `pmaddwd` on `(r, b)`/`(g, a)` pairs by hand: 0.514 cycles per pixel, 3.1x of clang (F26, F27) |
| SciMark Monte Carlo, SSE2 and native | 1417 | 1947 (gcc) | 0.73 | not vectorized; the scalar causes (above) | (F5) |
| Adler-32 sums, native | 33745 | 44852 (clang) | 0.75 | the four copies of the AVX-512 loop chain one accumulator per sum and step the multiplier vector `m - k` four times in series | four accumulators alone or split multipliers alone: under 5%; both: 0.176 to 0.122 cycles per byte, 1.44x, ahead of clang (0.135) (F28) |
| CoreMark, native | 51440 | 68160 (clang) | 0.75 | scalar (above); clang's vector build gains 1.6% over its scalar one | |
| SciMark FFT, native | 4272 | 5653 (clang) | 0.76 | no SLP of the complex `(re, im)` pairs (+23% for gcc, +7% for clang) and the scalar causes | not confirmed (F30) |

AVX2 runs far behind AVX-512 on the image rows (rgba-y 4016 against
23814, planar-y 3769 against 30518): the splat moves a word into a vector
register with the legacy SSE `movd` between VEX instructions (`isel.cc`,
the `MOVQ_XG` aux without `X_VEX`); `vmovd` takes planar-y from 1.418 to
0.361 cycles per pixel (3.9x) and rgba-y from 1.337 to 0.846 (F33, fixed:
the emitter VEX-encodes every legacy SSE form when AVX is on; AVX2
planar-y 3608 to 13714, rgba-y 3849 to 6053 Mpixel/s).
Narrowing by `vextracti128`, four shifts and `vpacksswb` where the range
allows `vpackuswb` costs planar-y another 29%. Two facts of Zen 5 measured
on the way: `cmov` on two flags (`cmovl`, `cmovg`, `cmova`, `cmovle`) runs
at half the throughput of the single-flag forms, and the scalar image loops
are bound by the ALU scheduler, not the front end.

The fixes, by measured gain over the rows they help and their estimated
size (lines of C++, estimates from the code they would extend):

| # | Fix | Lines | Rows (measured gain) |
|---|-----|------:|----------------------|
| F33 | VEX `vmovd` in the AVX splat (fixed) | 7 | AVX2 planar-y 3.8x, rgba-y 1.58x |
| F8 | loop heads aligned per CPU model (GCC's `-falign-loops` by `-mtune`) (fixed: `CpuModel::loopAlign`, `--cpu bulldozer` 32 bytes) | 5-10 (15) | FX-6100 latin1 1.46x, ascii +35-50%, LINPACK 100 and 500 +17-28%, sparse +7-21%; harmful on the Zen 5 |
| F31 | early exits: peel to an aligned vector load instead of the per-load page check (GCC's early-break vectorization) (fixed) | 40-60 (55) | UTF-8 ascii AVX-512 71.3k to 165k MB/s (2.3x), AVX2 2.2x, SSE2 1.85x; valid ASCII AVX-512 2.3x; valid mixed unchanged |
| F28 | interleaved reductions and inductions in the four-copy vector loop: an accumulator per copy, inductions as `cur + j * step` (LLVM's interleave count) (fixed; by two where the registers are short) | 25-40 (60) | Adler-32 sums AVX-512 33.5k to 46.3k MB/s (1.38x, interleaved by two), by four with 24 AVX-512 registers 1.12x (cycles), UTF-8 count AVX-512 +4%, AVX2 +9% (the rest of the 1.40x needs F10, F29) |
| F1 | scalar replacement of array references across iterations (Callahan, Carr, Kennedy, PLDI 1990; Carr, Kennedy, TOPLAS 1994; GCC's predictive commoning, LLVM's LoopLoadElimination) | 100-200 | SOR 1.95x (scalar and native), sparse +14%, CoreMark matrix 1.5% |
| F2 | reassociation by rank, the late operand last (Briggs, Cooper, "Effective partial redundancy elimination", PLDI 1994; LLVM's Reassociate; tree height: Baer, Bovet 1968) (fixed: `reassociateByRank`, Zen 5 SHA-256 427 to 464 MB/s) | 60-120 (150) | SHA-256 1.11x, blur +11% |
| F3 | the bitwise select and majority as `(f ^ g) & e ^ g` and `(b ^ c) & a ^ b & c` (LLVM InstCombine) (majority fixed: factoring in the reassociation; PowerPC `andc` for the select) | 20-30 | SHA-256 -5% instructions (FX-6100: with F2 0.79x to 0.83-0.87x of gcc) |
| F5 | compare with 0 by the flags of the `sub`/`add`/logic op that computed it (LLVM's `optimizeCompareInstr`, preserving `test` where `OF` matters); `i32` arithmetic in 32-bit forms (`SExt`/`ZExt` pulled out of `Select`, 32-bit `cmov` and `cvtsi2sd`/`cvtsi2ss`); dependency-breaking `xorps`/`vxorps` (`FZERO`) before `cvtsi2sd`/`cvtsi2ss` and legacy-SSE partial XMM writes; carry `adc`/`sbb` for `select(c, x +/- 1, x)` (including `FLe` via `ucomisd`+`sbb $-1`) and `sub $1`+`cmovb` for `x == 0 ? alt : x - 1` (fixed: `X86::optCompare`, `FZERO`, `incSelect`, `decWrapSelect`, `tests/opt/x86scalar.rv`; Zen 5 `gcc 16.1.0`, `PIN=6`: Monte Carlo scalar 1410 to 2583 MFLOPS, AVX2 2664, AVX-512 2671 vs `gcc -O2` 2008 / `-O3 -march=native` 2012, SciMark composite AVX-512 8544 vs 7766) | 60-100 | Monte Carlo 1.43x (measured 1.83x) |
| F10 | masked compares as range compares (`(x & 0xc0) != 0x80` as the signed byte `>= -64`; LLVM InstCombine) and vector compares in the narrow type before widening (fixed: `foldMaskedCmp`, load sign promotion, ordered `EarlyExit`, AVX-512/SVE `LtS` fusion) | 30-60 (380) | UTF-8 count AVX-512 208k MB/s, AVX2 153k, SSE2 121k, scalar 4506 (gcc -O2 scalar 3728, -O3 native 20.6k); ascii/valid-a AVX-512 179k/181k |
| F29 | vector constants (all ones, zero) built once per loop, not at every use | 10-20 | part of UTF-8 count native |
| F11 | constants hoisted out of loops, rematerialized only under pressure (Briggs, Cooper, Torczon, PLDI 1992; LLVM's MachineLICM) | 40-60 | thresh +18%, adds +13%, sobel +4% |
| F12 | `sbb r, r` for `select(c, -1, 0)` (LLVM's X86 `SETCC_CARRY`) (fixed: with `adc`/`sbb` for adding a carry compare, by `ISel::foldsUse`; thresh 8 to 7 instructions per pixel, gcc's loop) | 15-25 (60) | thresh 1.18 to 1.15 cycles per pixel, gcc's |
| F14 | saturating add as an IR op (LLVM `uadd.sat`): `paddusb`/`paddusw`, `uqadd`, `vsaddu`, `vaddubs`/`vadduhs`/`vadduws`, scalar x86 `add`+`sbb`+`or`, a generic expansion (fixed: `Op::UAddSat`, `VC_USAT`, `FT_UADDSAT`, `tests/opt/uaddsat.rv`; Zen 5 `gcc 16.1.0`, `PIN=6`: adds scalar 3351 to 4839 Mpixel/s vs `gcc -O2` 3945, SSE2 12551 to 45313, AVX2 47889, AVX-512 46965 vs `-O3 -march=native` 52188; SpacemiT K3 `--cpu rva23`, `PIN=1`: RVV adds 2339 to 5325 Mpixel/s vs `gcc -O3` native 2921) | 60-80 | adds SSE2 4.5x (measured 3.61x, memory bound), scalar +44%, K3 RVV 2.28x |
| F6, F7 | integer `abs`/`min`/`max` as IR ops (`pabs`, `pminsw`, `vpabsw`, `abs`/`smin`/`smax`/`umin`/`umax`, `vmin`/`vmax`; scalar x86 `neg`+`cmovs`) and single-flag conditions (`S`/`NS`, `B`/`AE` for non-negative ranges) (fixed: `Op::Abs`/`SMin`/`SMax`/`UMin`/`UMax`, `VC_ABS`/`VC_SMIN`/`VC_UMIN`, `FT_ABS`, `tests/opt/iminmax.rv`; Zen 5 `gcc 16.1.0`, `PIN=6`: sobel scalar 768 to 936 Mpixel/s vs `gcc -O2` 962, SSE2 4585, AVX2 9742, AVX-512 11950 to 20335 vs `-O3 -march=native` 18610; SpacemiT K3 `--cpu rva23`, `PIN=1`: RVV sobel 510 to 677 Mpixel/s vs `gcc -O3` native 766) | 120-190 | sobel native 1.70x, scalar 1.22x, K3 RVV 1.33x |
| F24 | vector spill slots and the real register budget (14 xmm, 16 ymm), splats and zeros hoisted | 40-80 | SSE2 planar-y +47%, sobel vectorized (AVX2 7.8x), blur |
| F32 | narrowing by `packuswb`/`vpackuswb` (and `packusdw`) where the range allows (fixed: `VStore::sign` from `Vectorizer::range`, `tests/opt/vpackus.rv`; Zen 5 `gcc 16.1.0`, `PIN=6`: SSE2 blur 4743 to 5038, planar-y 10670 to 12238; AVX2 blur 10625, planar-y 25223; AVX-512 blur 21624 vs `-O3 -march=native` 20929, planar-y 27996) | 20-40 | SSE2 blur +6%, planar-y +15%, AVX-512 blur ahead of gcc |
| F4 | runtime unrolling with a remainder loop for scalar loops (Davidson, Jinturkar 1995) (fixed: `comp/unroll.cc`, by 4 from `-O2`; latin1 1.82x, lead 1.32x, count 1.29x, Adler-32 sums 1.10x, thresh 1.15x, adds 1.16x) | 100-150 | latin1 1.76x, lead 1.37x, count 1.29x, Adler-32 sums 1.27x, thresh 1.34x, adds 1.28x |
| F15 | CRC recognition into a table (Sarwate, CACM 1988; GCC 15's and LLVM's CRC passes) | 150-250 | CoreMark 1.17x |
| F9 | phi copies on the exit edge instead of in the loop, coalesced (Boissinot et al., "Revisiting out-of-SSA translation", CGO 2009) (fixed: the edges were split already; the copies were `zext32` values computed in the loop, now sunk to the exit edge, Click 1995) | 30-60 (70) | FX-6100: Adler-32 bytes 1289 to 1928 MB/s (1.50x, gcc's 1927), sums scalar 785 to 917, vector 2017 to 2161; Zen 5 within noise. Before: | Adler-32 bytes 1.35x on the FX-6100 (none on the Zen 5), the live-out copy of Adler-32 sums |
| F16 | division by constants also where the target divides (Granlund, Montgomery, PLDI 1994: `comp/expand.cc` has it, only without `FT_DIV`); signed remainders by powers of two (fixed, by the CPU model's latencies) | 20-40 (90) | LINPACK 100 unrolled +6.2% scalar (8033 to 8530), +2.5% vector |
| F13 | strength reduction to pointer induction variables (Cocke, Kennedy 1977; LLVM's LSR) (fixed: address induction variables by the target's `AddrModes`, test replacement, step placement, shared update forms; guards by dominating branches, steps the loop computes from invariants, MaxLive pressure: Atom CoreMark +6.9%, x86-64 image +4-12%, Adler-32 +2-4%, sparse +2.5%, FFT -2% with two pointers; on i386 FFT's register step keeps its counter, test replacement with a register step needs a proof of its sign) | 50-100 (910) | LINPACK +3%, ycbcr +7%, FFT instructions, Adler-32 `m - k` |
| F22, F23 | stored globals forwarded over loop merges (load PRE: Bodík, Gupta, Soffa, PLDI 1998) with jump threading over materialized booleans (the boolean: fixed, compares sunk to their branches); a larger inlining limit | 100 + a few | Richards -10%, -6% more |
| F19, F20, F21 | `i << s` sunk into each address (LLVM's CodeGenPrepare); high-byte stores (`%dh`); `ucomisd`+`jp`/`je` branches (F21 fixed: float compares branch, `ISel::foldsBranch`) | 45-90 | rgba-y +11%, +8%; LINPACK +1% |
| F17, F18 | function specialization on constant arguments (Callahan, Cooper, Kennedy, Torczon 1986); shrink-wrapping (Chow, PLDI 1988) | 300-400 | CoreMark 2.4%, LINPACK 1.5% |
| F26, F27 | mixed-width vectors (LLVM's minimal bit widths, GCC's over-widening patterns); `i32` multiply on SSE2 by `pmuludq` or `pmaddwd` (operands under 2^15) | 280-450 | SSE2 blend 3x, rgba-y 3x, planar-y 2x, Adler-32 sums |
| F25 | stride-3 interleaved groups by shuffles (Nuzman, Rosen, Zaks, PLDI 2006, generalized; `vpshufb` in 128-bit blocks, fixed) | 120-250 (about 500 with POWER8) | ycbcr AVX-512 8.5x |
| F30 | SLP vectorization (Larsen, Amarasinghe, PLDI 2000), or loop rerolling for LINPACK alone (200-300) | 600-1000 | LINPACK unrolled native about 2x, FFT native +7-23% |

The previous entries of this section: SOR, Monte Carlo, CoreMark's CRC and
matrix sums, UTF-8 and Adler-32 unrolling, rgba-y's address folding,
thresh and adds constants, Sobel's spill and sparse's `row[r + 1]` still
hold, with the numbers above; blur and Sobel's `imul $2` and ycbcr's
`imul $3` stay fixed (blur 1104 to 1514, Sobel 648 to 768, ycbcr 663 to 744
scalar). LINPACK's `idiv` measured +4% (was 3.5%); with F16 +6.2%. Explained since: SOR's
2.46M branch misses are at gcc's level now (105K against 123K for 1000
sweeps), CoreMark's state machine is front-end bound (above), and the
last 9% of rgba-y is gcc's
`%dh` store. One more finding: rivr vectorized at most one loop per
function in probes with two independent loops (the main loop of a rolled
`daxpy_ur` stayed scalar, its remainder loop was vectorized); the cause is
not found yet.

#### AMD FX-6100 (Bulldozer)

The same suites on an AMD FX-6100 (Bulldozer, 3.3 GHz, SSE4.1, AVX and
FMA4 without AVX2; T2 with gcc 16.2 and clang 23.1.1) by
`REMOTE=root@192.168.1.112 PIN=2 EXTS="sse4.1 avx" make bench`, best of
three runs with gcc and two with clang (`perf stat` and experiments on CPU
4, another module; the runs overlapped those, so the best of them counts):
the scalar builds, rivr against gcc and clang `-O2` without vectorization:

| FX-6100 | rivr | gcc | clang | vs gcc | vs clang |
|---------|-----:|----:|------:|-------:|---------:|
| SHA-256 (MB/s) | 101.9 | 129.9 | 120.8 | 0.78x | 0.84x |
| Dhrystone (DMIPS) | 56390 | 19669 | 43219 | 2.87x | 1.30x |
| UTF-8 ascii (MB/s) | 1372 | 972 | 1018 | 1.41x | 1.35x |
| UTF-8 count | 1014 | 1063 | 1539 | 0.95x | 0.66x |
| UTF-8 lead | 1198 | 1178 | 1241 | 1.02x | 0.97x |
| UTF-8 latin1 | 1271 | 1883 | 2463 | 0.67x | 0.52x |
| UTF-8 valid ASCII | 983 | 1296 | 1073 | 0.76x | 0.92x |
| UTF-8 valid mixed | 278 | 279 | 268 | 1.00x | 1.04x |
| Adler-32 bytes (MB/s) | 1282 | 1927 | 2766 | 0.67x | 0.46x |
| Adler-32 sums | 782 | 1006 | 1426 | 0.78x | 0.55x |
| image rgba-y (Mpixel/s) | 490 | 506 | 488 | 0.97x | 1.00x |
| image planar-y | 432 | 503 | 504 | 0.86x | 0.86x |
| image ycbcr | 212 | 216 | 208 | 0.98x | 1.02x |
| image blend | 378 | 473 | 357 | 0.80x | 1.06x |
| image adds | 713 | 876 | 1087 | 0.81x | 0.66x |
| image thresh | 965 | 1481 | 1703 | 0.65x | 0.57x |
| image blur | 328 | 371 | 387 | 0.88x | 0.85x |
| image sobel | 180 | 222 | 149 | 0.81x | 1.21x |
| LINPACK 100 (MFLOPS) | 1624 | 2184 | 2228 | 0.74x | 0.73x |
| LINPACK 100 unrolled | 1956 | 2243 | 2241 | 0.87x | 0.87x |
| LINPACK 500 | 1913 | 2583 | 2685 | 0.74x | 0.71x |
| LINPACK 500 unrolled | 2558 | 2581 | 2654 | 0.99x | 0.96x |
| SciMark FFT (MFLOPS) | 525 | 534 | 508 | 0.98x | 1.03x |
| SciMark SOR | 716 | 717 | 1164 | 1.00x | 0.62x |
| SciMark Monte Carlo | 318 | 339 | 333 | 0.94x | 0.95x |
| SciMark sparse | 1336 | 1632 | 1590 | 0.82x | 0.84x |
| SciMark LU | 1658 | 2174 | 2011 | 0.76x | 0.82x |
| SciMark composite | 910 | 1058 | 1121 | 0.86x | 0.81x |
| CoreMark workloads (iter/s) | 14527 | 16443 | 18118 | 0.88x | 0.80x |
| Richards (ms) | 86.5 | 61.6 | 67.6 | 0.71x | 0.78x |

In the geometric mean of the 27 rows without Dhrystone, Richards and the
composite, rivr runs at 0.86x of gcc and 0.82x of clang on the FX (0.94x
and 0.88x on the Zen 5). Rows that tie gcc on the Zen lose on the FX;
measured causes:

| Rows | Measured cause | Confirmed by | Fix |
|------|----------------|--------------|-----|
| UTF-8 latin1 0.67, valid ASCII 0.76, LINPACK 100 0.74 and 500 0.74, sparse 0.82 | loop heads not aligned: latin1's 19-byte loop at offset 0x11 crosses a 16-byte fetch block (the module's two cores share the 32-byte fetch); gcc aligns its loops | latin1 by hand at 32 bytes: 3.25 to 2.23 cycles per byte, gcc's 2.20; a rivr build with `loopAlign()` 32: latin1 +45%, ascii +35-50%, LINPACK 100 +17-26%, 500 +20-28%, sparse +7-21%; the same build on the Zen 5 loses (UTF-8 count -18%, thresh -32%, blur -12%) | F8 (fixed by `--cpu bulldozer`: latin1 1.46x, LINPACK 1.29-1.35x) |
| Adler-32 bytes 0.67 | the copies of `a` and `b` for the exit join (`mov %edi,%ecx`, `mov %r8d,%ebx`) inside the loop: 8 instructions per byte against 6; Bulldozer executes moves in its two ALU pipes, Zen 5 eliminates them at rename | the copies moved to the exit edge: 3.91 to 2.90 cycles per byte (gcc 2.89); on the Zen 5 1.18 before and after | F9 (fixed: 1928 MB/s, gcc's 1927) |
| thresh 0.65, adds 0.81, sobel 0.81, blend 0.80 | instructions per pixel: thresh 1931M against 1262M at the same IPC (2.21, 2.24) | (on the Zen 5: F11, F12, F14, F6, F4) | F11, F12, F14, F6 |
| Richards 0.71 | 32% more instructions (2443M against about 1853M) at the same IPC (1.18) | the task in a local variable (F22): 91.7 to 82.9 ms, -10% | F22, F23 |
| SHA-256 0.78 | 14% more instructions (29.1G against 25.5G per run) and IPC 1.84 against 2.07; the moves per round are the same (18 of 50 against gcc's 19 of 48), `lea` as `add` changes nothing | reassociation and the shorter `Ch`/`Maj` (F2, F3): 0.79x to 0.83-0.87x | F2, F3; the rest open (a spill reloaded per round) |
| SciMark LU 0.76 | the same instructions as gcc (2812M, 2785M), IPC 1.79 against 2.33 | loop alignment and registers without REX prefixes in the inner loop: no change | not explained |

Moves are thus one cause on the FX (Adler-32 bytes), not the general one:
the larger causes are fetch alignment and instruction count, which the
Zen 5's wider core (six ALUs, an op cache) hides. Monte Carlo, which loses
on the Zen, runs at 0.94x of gcc on the FX.
