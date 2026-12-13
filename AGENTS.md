# rivr - guidance for agents

Design and working decisions of the project owner, René Rebe. They are
settled: follow them, do not re-ask. README.md describes the current state.

## Design

- rivr is a minimal native code generator, basically an ultra-minimal
  LLVM, with a RISC-like internal SSA IR. On top sits a lightweight
  C++/Rust-like language: a high-level language whose advanced features
  are pre-processing overlays, lowered to a small statically typed core
  language. New high-level features become overlays (desugaring) where
  possible, so the core stays small.
- Size budget: about 10x LuaJIT (about 5 MB) for the whole toolchain.
- Targets CISC and RISC (x86-64, AArch64, RISC-V 64, PowerPC 64 LE/BE,
  32-bit PowerPC, IA-64), SIMD later.
- Further targets and their baselines: Alpha (Linux ABI, EV56 with BWX;
  EV6's FIX/CIX/MVI as an extension), 32-bit ARM (ARMv7-A, A32 encoding,
  VFPv3, hard-float EABI `gnueabihf`, little endian), MIPS o32 (MIPS II)
  and n64 (MIPS IV, as the R5000) in both byte orders (r2 instructions as
  an extension), SPARC V7 32-bit (V8 by `--cpu +v8`, V8+ with V9 instructions by `+v8plus` and the UltraSPARC models) and V9 64-bit with VIS 1 (UltraSPARC I;
  stack bias 2047), m68k (68020 with a 68881/2 FPU, Linux ABI), PA-RISC
  1.1 32-bit (Linux hppa ABI)
  and PA 2.0 64-bit (wide mode), SuperH SH-4 (little endian, its FPU,
  Linux SH ABI), i860XR (the Linux/i860 ABI of ~/src/i860's port), and as a
  freestanding proof of concept the 8-bit AVR ATmega2560 (avr-gcc's ABI).
- The x86 targets are named `x86-64` and `i386` (never `x64`). `i386` is
  32-bit x86 with the i486 as the code baseline (System V i386 ABI, ELF32),
  x87 floating point through a stackifier (virtual FP registers turned
  into x87 stack code with `fxch`, `fld`, `fstp`, as LLVM's
  X86FloatingPoint pass), and as extensions the vector and float units
  those CPUs had: MMX, 3DNow!, SSE and SSE2 (scalar floats in SSE/SSE2
  registers when enabled).
- 64-bit PowerPC (`ppc64`, `ppc64be`, ELFv2) has the POWER4 level as its
  baseline (64-bit ISA 2.01, without the optional `fsqrt` the e500 family
  lacks; no AltiVec, VSX, isel or ISA 2.06 instructions); CPU models and
  `--cpu +EXT` add AltiVec, POWER8's VSX, isel, the ISA 2.06
  conversions, `ldbrx` and `fsqrt` (`--cpu power8` is the POWER8 code).
- Bootstrap compiler in lightweight C++17 (no exceptions or RTTI, own
  containers), later self-hosted in rivr.
- C++-like semantics with RAII; no full borrow checker.
- AOT and JIT are both first class and share as much code as possible:
  one compile pipeline, one linker that places code at any address.
- Own encoders and linker, no external assembler or LLVM: static ELF
  executables, relocatable `.o` for the system linker (`-c`), JIT in
  memory. Calling C from rivr (`extern`) is deliberately not added yet.
- Debug information is part of the product: line table, call frames,
  variables and types (DWARF), also for JIT code through gdb's JIT
  interface. `-g` must never change the generated code.
- The front end generates optimized IR: simplification and value
  numbering while lowering, not only in later passes.
- The goal: 90% of the performance of gcc and LLVM/clang with less than
  5% of their code size.
- The generated code must be efficient. Measure against a system C
  implementation (`make bench`, SHA-256 against `cc -O2`) and fix the
  code generator where rivr loses. Never against hand-written assembly or
  crypto instructions (OpenSSL): they compare no code generators.
- Compare at equal levels, checked before the first benchmark on a machine
  or toolchain: the C compiler's real default (`gcc -Q --help=target`,
  `echo | gcc -dM -E -` for extension macros), then rivr's matching
  `--cpu NAME+EXT`; report both levels with the numbers. A distro
  gcc often defaults higher than rivr's baseline (T2's RISC-V gcc:
  RV64GC + V + Zba/Zbb/Zbs; i386: pentium-m), which makes comparisons false.
- Operations are first class in the IR and the language, even where a
  target lacks them: rotates are `<<<` and `>>>`, byte reversal is one
  `Bswap` op. Targets declare features; one generic expansion pass
  (`comp/expand.cc`) replaces what a target lacks (rotates, byte swaps,
  misaligned accesses, multiplication, division; 64-bit integers on 32-bit
  targets through legalization). No per-backend workarounds.
- Floating-point contraction is on by default, as GCC's for GNU C
  (`-ffp-contract=fast`, from `-O2` on): `a * b + c` and its negated forms
  become fused multiply-adds where the target has them (scalars and vector
  lanes); `-ffp-contract=off` turns it off. Tests that compare bits with
  code compiled without contraction pass `-ffp-contract=off`.
- Floating-point sums may be reassociated by default at `-O3` (as
  GCC's `-fassociative-math`): reductions vectorize into partial sums
  combined at the end, results may differ in the last bits from the
  sequential order; `-fno-associative-math` turns it off, and tests that
  compare bits pass it.
- x87 floating point keeps values in its 80-bit registers by default
  (excess precision, as GCC's default for GNU C): no rounding of each
  result through memory, more precision and speed; values round where
  they are stored or converted. The target option `-mieee` (as on Alpha
  and m68k) restores exact per-operation
  rounding to f32/f64, and tests that
  compare bits pass it.
- A byte swap is a swap instruction. Byte-reversed loads and stores are
  only an optional fusion that a backend detects (PowerPC `lwbrx`), never
  dedicated swapped load/store IR ops.
- Wide loads and stores, including byte order swaps, are detected from
  byte accesses in a generic optimization pass.
- CPU models: `--cpu NAME` selects a model from one shared table: the ISA
  extensions it implies, in-order or out-of-order, issue width, latency
  and occupancy per operation class, tuning values. Backends classify
  their machine ops into the shared classes; one generic list scheduler
  orders code for the models. Never a model for each individual CPU (there
  are thousands) nor GCC's and clang's fine-grained lists: only major
  generations or classes of cores with significant ISA or pipeline changes.
  The models: x86 `i486`, `i586` (the Pentium), `i686`, `atom`, `bulldozer`
  (the FX-6100); x86-64 also `x86-64-v2`, `x86-64-v3`, `x86-64-v4` (the
  psABI levels as core classes); AArch64 `armv8.2`, `armv9`; PowerPC `603`,
  `7400`, `power4`, `970`, `power6`, `e5500`, `e6500`, `cell`, `power8`,
  `power10`; MIPS `r4000`, `r10000`; RISC-V `generic`, `rva23`; 32-bit ARM
  `armv7` (the Cortex-A9); SPARC `ultrasparc` (the III's costs),
  `ultrasparc3`, `niagara4` (the T4, with VIS 3 and CBcond; untested on
  hardware so far); Alpha `ev5` (the 21164 and 21164A), `ev6` (the 21264).
  Generic levels (x86-64-v2..v4, armv8.2 and armv9) share one generic cost
  table per architecture and differ only in the extensions they imply.
- Without `--cpu`, `sparc` and `sparc64` are scheduled for the
  `ultrasparc3` model's costs (not its extensions: the baselines stay V7 and
  V9 with VIS 1) until UltraSPARC I and/or II are measured to differ
  (`Target::schedModel`; `--cpu generic` schedules nothing).
- Without `--cpu`, `alpha` is scheduled for the `ev5` model (its baseline,
  EV56, is a 21164A).
- Without `--cpu`, `ppc64` and `ppc64be` are scheduled for the `970`
  model's costs (not its extensions: the baseline stays the POWER4 level
  without AltiVec).
- MIPS keeps no default model: the speculative out-of-order `r10000` (its
  scheduling and loop placement) applies only with `--cpu r10000`; the first
  MIPS IV CPUs were in-order.
- RISC-V's two models are such classes: `generic` an in-order dual-issue
  core and rv64's default schedule without `--cpu` (costs only, no
  extensions), `rva23` an out-of-order four-wide core with the RVA23U64
  extensions. rv64's baseline is RV64GC (as gcc's and the Linux distributions');
  `--cpu -EXT` removes an extension (`-c`: RV64G), `+EXT` adds one.
- SIMD: generic vector detection (the loop vectorizer) and vector IR,
  designed for modern scalable vectors (RISC-V V, Arm SVE) first, and
  mapped as well to fixed width units wherever they exist: x86 MMX,
  3DNow!, SSE, AVX, PowerPC AltiVec/VSX, Arm NEON.
- During the bootstrap, IEEE edge cases (denormals, NaN details) do not
  hold vectorization back: vector float lanes follow the unit.
- Narrow integer arithmetic should run natively: no extensions where the
  value's users do not need them, 32-bit instruction forms where the ISA
  extends for free.
- Code generator parts are generic so backends re-use what they can
  implement (instruction selection driver, register allocator, address
  modes, expansion); backends only describe their capabilities and
  encodings.
- Language decisions so far: C-like declarations (type first), Rust-like
  operator precedence, blocks take the value of their last expression,
  `if` is an expression (`if (r < 56) 64 else 128`, the condition in
  parentheses and branches without braces where they are single
  expressions, as `rivr --format` writes it) instead of a ternary
  operator.
- Array types are `[N]T`, prefix like pointers (`*T`), nested ones in
  indexing order: `[3][4]f64 m` is indexed `m[i][j]`, `i < 3`, `j < 4`.
- Flag enums: `flags enum u8 Fmt { Left = 1, Zero = 2 }` allow `|`, `&`, `^`,
  `~` among values of the same enum (the result is that enum) and a value as
  a condition (non-zero); plain enums stay strict (no arithmetic or bits).
- Struct literals are C designated initializers, the type from the context:
  `Sink out = { .fd = 1, .cap = 256 };`, positional `Pair<i64> p = { 1, 2 };`,
  omitted fields zero; constant ones initialize globals.
- rivr code follows STYLE.md: names of one type on one line (`isize n,
  total;`, `isize i = 2, j = 4;`, also struct fields), one statement without braces on the next
  line (`if (c)` / `while (c)` / `else`, then the statement), more than one
  in a block over several lines (`if c {`, body, `}`), blank lines between
  top-level items and between a function's major steps; C++ the same
  through `.clang-format`.
- Generics use angle brackets after the name: `struct Pair<T> { ... }`,
  `fn T max<T>(T a, T b)`, uses `Pair<i64>`, `max<i64>(3, 4)`.
- Variadic functions are generics: `fn printf<>(*u8 fmt, ...args)`, `<>`
  marks the generic, a last parameter `...name` (any name) takes the rest
  of the call's arguments as a pack whose types each call deduces (one
  instance per argument types, the pack's values plain parameters);
  `inline for (auto a : args)` copies its body per element. No C
  `va_list`. `printf` uses `%` conversions; with a literal format the
  optimizer folds its parsing away (constant-driven loop peeling).
- `isize`/`usize` are the integers of the target's pointer width, distinct
  types (not aliases of `i64`/`u64` or `i32`/`u32`).
- Bit casts are the builtin `bitcast(x)`, the result type from its context
  (like `null`); without a context it is an error.
- Type-based aliasing (`-fstrict-aliasing`, on from `-O2`;
  `-fno-strict-aliasing` turns it off): scalar accesses of different
  classes do not alias. Integers form one class per width whatever their
  sign (`isize` with the fixed integer of its width, enums included),
  pointers share their width's integer class, floats one class per width.
  Byte-size types (`u8`, `i8`, `bool`) and accesses through union members
  alias everything; accesses at known offsets of the same base, slot or
  global overlap by their bytes, whatever their types.
- `for` loops are C-style: `for (init; cond; step) body`, init a
  declaration (scoped to the loop), assignment or expression, each part
  optional; `continue` runs the step.
- Visibility: private by default, `pub` exports a function or global; each
  source file is a module (private names are file-local).
- Labels are Java/Go style: `rows: while ...`, `break rows;`, `continue rows;`.
- `defer stmt;` is a core statement (scope exit, last first, like Zig);
  destructors desugar to it.
- `throw msg;` (a C string for now) is an overlay: a call of the library's
  `__rv_throw` that does not return. Until catching exists the program
  prints the message and a backtrace by itself (its own unwinder over a
  frame table of `.eh_frame` layout in the image, independent of `-g`,
  only in programs that throw) and ends with SIGABRT like C++'s
  `std::terminate`.
- Classes are `struct` with member functions (no `class` keyword), in
  rivr's `fn` syntax: `Name(...)` constructors (chosen by argument count),
  `~Name()`, `fn`, `static fn`; `T x(args);` constructs. Members are
  public by default; `private` makes one usable only by the struct's
  member functions (per type, like C++), until a better solution; `pub`
  on a member is an error. A struct with a destructor is not copyable
  (pass pointers).
- Single inheritance in C++ syntax: `struct D : B`, `D(...) : B(args)`,
  `virtual fn` in the base; a member function of the same name overrides
  (no `override` keyword); `B.f()` in D's member functions calls B's.

## Working rules

- Real, scalable solutions: no quick hacks, no faked results, no static
  sized containers; size data dynamically from the start.
- No hardcoded capacity numbers: a fixed array's length appears once (its
  declaration or a named constant); loop bounds, offsets and lengths over it
  come from `countof(a)` (comp/util.h), `sizeof` or that constant.
- Sources are the primary public documents: vendor manuals, ISA and ABI
  specifications, published measurements (Agner Fog's tables). Never quote
  GCC's or LLVM's sources for public knowledge and copy nothing from
  them (rivr is GPL-2-only); their behaviour is named only where
  compatibility with it is the point (an ABI only defined by an
  implementation, a benchmark comparison).
- Algorithms are implemented scientifically correct: the generic,
  scalable algorithm from the literature (and cited where it comes from),
  sound for every input, not a shortcut that only covers the cases at
  hand or a benchmark. Diagnose with measurements (hardware counters,
  experiments) before changing code, not from guesses.
- Do not assume. If something is unknown, ask; do not invent facts.
- Small and efficient code: the project must stay small, so avoid bloated
  code and minor edge-case optimizations that do not carry their weight in
  the size budget. Comments minimal: none for trivial lines, a one-line (at
  most two-line) comment for complex parts.
- C++ style: formatted by `clang-format -i` (`.clang-format`, STYLE.md);
  `std::string` / `std::string_view` compared with `==`, never
  `strcmp`, `memcmp` and friends. Never put `std::string` into rivr's
  `Vec` (it relocates with realloc).
- New files carry `Copyright (C) 2026 René Rebe <rene@exactco.de>` and
  `SPDX-License-Identifier: GPL-2.0-only`; the project is GPL-2.
- Tooling: bigger test harness tools in lightweight C++, not Python.
- Environment: source `/etc/profile` for `PATH`. `/tmp` is `noexec` on
  modern distros (both locally and on remote target hosts): keep
  temporary files, scripts, executables and test output in the project's
  `tmp/` locally and under `~/` (e.g. `mktemp -d ~/.rivr-XXXXXX`) on
  remote hosts — never try to execute binaries from `/tmp`. Keep build
  trees in `objs/`. Clean up stale logs and artifacts.
- Work in a temporary git worktree under `tmp/` (e.g.
  `git worktree add -d tmp/wt-<name> HEAD`) so multiple agents can edit,
  build and test concurrently without disturbing each other or the main
  checkout; cherry-pick or fast-forward tested commits onto `master` and
  remove the worktree when done.
- Never let a compile, build or test step run unbounded: a compiler
  change can loop. `tests/run.sh` and `tests/tools/run.sh` end each
  compile after `RIVR_TIMEOUT` seconds (default 300) and limit every
  process to `RIVR_MEMLIMIT` KiB of data (`ulimit -d`, default 2 GiB; the
  bench scripts too), so a runaway allocation fails instead of driving the
  machine out of memory; single compiles and builds run outside them go
  under `timeout` (a few minutes) and `ulimit -d`, and a run
  without progress for several minutes is checked (which process, which
  file) and stopped, not waited on.
- Verify for real: make sure changes are rebuilt and tests actually run;
  never report stale results. `make test` covers all targets at
  `-O2` (natively or under qemu) in all modes (plain, high image base,
  `soft` without target features, objects through `ld.lld` and C callers,
  JIT and gdb on the host): every program in the plain mode, the other
  modes the programs their `// modes:` comment names; test that for major
  changes. `make test-all` runs every program in every mode (as
  `ALL_MODES=1`) and adds `-O0` in all modes and `-O1` and `-O3` for the programs: before
  releases or for changes specific to those levels. Levels: `-O0` no
  optimizations (debugging), `-O1` without transformations that copy
  code, `-O2` all of them, `-O3` larger budgets and prefetching. With this many code
  generators, feature development tests two targets: the one being worked
  on and one from the opposite bit width and/or byte order group (x86-64
  and `ppc`, 32-bit big endian; for a 32-bit or big-endian target, x86-64;
  target-independent work: x86-64 and `ppc`), e.g. `TARGETS="x86-64 ppc"
  make test`; no byte-identity or compile-only sweeps over the other targets:
  their regressions are found when they are used. The wider set (x86-64,
  AArch64, RISC-V 64, `ppc`)
  runs after major changes, the other targets (IA-64 under qemu among
  them) before releases.
  Implement a feature completely before asking for real hardware tests;
  small steps need no hardware validation.
- Hardware benchmarks: one run of the final state, compared with the
  previous recorded numbers; no A/B pairs, repeats or variant sweeps.
- Remote machines with several cores run work in parallel: a benchmark
  pinned to one core (`PIN=n`), test runs and profiling on the others
  (the rx2660: 2 sockets x 2 cores x 2 threads; pin a benchmark to a core
  whose sibling thread stays idle). Only single-core machines (the Atom
  Z550: one core, two threads) run one thing at a time.
- Prefer fast online target hardware over slow QEMU TCG whenever a real
  machine for that architecture is reachable (e.g. the rx2660 for `ia64`,
  the SpacemiT K3 for `rv64`): run target test suites and verification on
  the online hardware (`REMOTE=user@host`) rather than waiting on QEMU TCG
  emulation, falling back to QEMU only when no hardware is online.
- Commit each major step to the local git repository (never push unless
  asked) and update README.md in the same step. Commit messages end with
  the `Co-Authored-By:` trailer of the agent.
- Professional language, no slang.
- Integrate, fix and document the findings of sub-agents.
