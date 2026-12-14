// rivr - compiler driver: static executables or in-process JIT execution
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "comp/compile.h"
#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/diag.h"
#include "codegen/cpu.h"
#include <cerrno>
#ifdef _MSC_VER
#include <fcntl.h>
#endif

static void usage() {
  fprintf(stderr,
          "usage: rivr [options] file.rv...\n"
          "       rivr --format [-i | -w | --check] file.rv...: formatted (STYLE.md) to\n"
          "                stdout, in place, or the names of files that differ\n"
          "  -o FILE       output executable (default a.out), object or shared object\n"
          "  -I DIR        look for imports (import a.b; is a/b.rv) in DIR, after the\n"
          "                importing file's directory and before the default lib/\n"
          "  -c            relocatable ELF object (default FILE.o of the first input);\n"
          "                all functions are exported, main is optional\n"
          "  -shared       shared object of position-independent code (default FILE.so):\n"
          "                exports the pub functions and globals\n"
          "  --soname NAME its DT_SONAME (default: the output file name)\n"
          "  --pic         position-independent code also in executables and objects\n"
          "                where it differs (i386, ppc, sparc, m68k, sh4, hppa, i860,\n"
          "                ia64, mips*; -shared implies it)\n"
          "  --jit         compile into memory and run main, exits with its result;\n"
          "                the arguments after -- are main's argv[1..], argv[0] its\n"
          "                source file\n"
          "  -g            DWARF debug information (with --jit for gdb's JIT interface)\n"
          "  -O0 .. -O3    optimization level (default -O0): -O1 fast SSA without code\n"
          "                copying or global/loop passes, -O2 (-O) all, -O3 larger budgets\n"
          "  -Os           -O2 for small code: tight inlining, no vectorizing, unrolling,\n"
          "                rotation, path duplication or alignment padding\n"
          "  -Oz           aggressive code size optimization: minimal inlining, denser jump\n"
          "                tables, no load PRE, machine LICM, magic division or slot copies\n"
          "  -ffp-contract=off|fast  fused multiply-adds from a * b + c and its\n"
          "                negated forms on targets with them, from -O2 on (default fast)\n"
          "  -f[no-]associative-math  floating-point sums reassociated (vector\n"
          "                partial sums), from -O3 on (default there)\n"
          "  -f[no-]fast-math  -fassociative-math (unless -fno-associative-math)\n"
          "                and approximate division and square root: a last-bit\n"
          "                difference, infinities, NaNs, denormals and the sign of\n"
          "                zero not as IEEE (vector lanes of 3DNow!; default off)\n"
          "  -f[no-]strict-aliasing  accesses of different scalar types (integers\n"
          "                and pointers by width, floats by width; not bytes or union\n"
          "                members) never overlap, from -O2 on (default there)\n"
          "  -S            print assembly after register allocation\n"
          "  --dump-ir     print SSA IR\n"
          "  --verify-ir   verify SSA IR invariants between passes\n"
          "  --dump-mir    print machine IR before register allocation\n"
          "  --target T    target architecture: rv64, arm64, arm64-macos, x86-64,\n"
          "                x86-64-macos, x86-64-krnl, x86-64-windows, i386, i386-windows, ppc64,\n"
          "                ppc64be, ppc, ia64, arm, alpha,\n"
          "                mips64el (n64), sparc, sparc64, m68k, hppa, hppa64 (PA 2.0 wide\n"
          "                mode, untested), sh4, i860, avr (ATmega2560, freestanding),\n"
          "                bfin (ADSP-BF5xx) (default: this host, else rv64)\n"
          "  --image-base A  load address of the executable image\n"
          "  --win-manifest FILE  Windows targets: the manifest of the executable or\n"
          "                DLL in place of rivr's (an empty file: none)\n"
          "  --win-icon FILE  Windows targets: the icon (.ico) of the executable or DLL\n"
          "  --host-target print the target of this host for --jit\n"
          "  --cpu NAME+EXT-EXT...  a CPU model and optional ISA extensions (NAME\n"
          "                generic or empty: the target's baseline; --cpu +EXT adds to the\n"
          "                model chosen, -EXT removes one of the baseline's, the model's or\n"
          "                added before; all: every extension): rv64 c (baseline), zba, zbb, zbs, zicond, zicbop, zicclsm, zfa, zfh, zfhmin, v, zvbb, zvfhmin, zvfh; arm64 sve, fp16, fhm;\n"
          "                ppc altivec; ppc64* altivec, vsx, isel, fpcvt, ldbrx, fsqrt, fprnd, isa3;\n"
          "                x86-64 avx512, avx2, avx, sse4.1, ssse3, f16c, mmx, 3dnow, 3dnowext, bmi, bmi2,\n"
          "                lzcnt; arm idiv,\n"
          "                vfpv4, neon; alpha fix, cix, mvi; mips* r2; mips64* pref; i386 mmx, 3dnow,\n"
          "                3dnowext, sse, sse2, sse3, ssse3, sse4.1, cmov, bmi, bmi2, lzcnt;\n"
          "                sparc64 vis, vis2, vis3, cbcond; prefetch (-O3 prefetching) on\n"
          "                x86-64, i386 (with sse or 3dnow), arm64, ppc*, sparc (V8+), sparc64,\n"
          "                alpha, hppa* (PA 2.0)\n"
          "                Models, with the extensions they imply and, from -O1 on,\n"
          "                list scheduling for them: i386 i486, i586, i686, k6, atom, bulldozer;\n"
          "                x86-64 atom, bulldozer, x86-64-v2, x86-64-v3, x86-64-v4;\n"
          "                arm64 cortex-a53, cortex-a55, armv8.2, armv9; ppc 603, 7400;\n"
          "                ppc64* power4, 970, power6, e5500, e6500, cell,\n"
          "                power8, power10; mips, mipsel r4000, mips32, mips32r2; mips* r5000, r10000; rv64 generic, rva23;\n"
          "                arm armv6, armv7, cortex-a7, cortex-a53; sparc ultrasparc, ultrasparc3; sparc64 ultrasparc,\n"
          "                ultrasparc3, niagara4; alpha ev5, ev6; hppa* pa8000.\n"
          "                Without --cpu sparc and sparc64 are scheduled for ultrasparc3,\n"
          "                ppc64* for 970, rv64 for generic, alpha for ev5 (extensions not\n"
          "                implied); --cpu generic: no model, no scheduling\n"
          "  --unroll N    small loops of unknown trip counts unrolled N times (a power\n"
          "                of two, 0 none; from -O2 on, default 4)\n"
          "  --vec-regs N  the vectorizer's budget of vector registers per loop, where\n"
          "                vectors spill (to test their spills; default: the unit's)\n"
          "  --sched-stats print the CPU model's cycle estimate of each function's blocks\n"
          "                before and after scheduling\n"
          "  -mNAME        a target's option: alpha ieee (IEEE results for infinities,\n"
          "                NaN and subnormals by software completion, as GCC's -mieee;\n"
          "                without it they trap, as with GCC's default); m68k ieee\n"
          "                (subnormal double products and quotients rounded once); i386\n"
          "                ieee (x87 results rounded to their type at each operation;\n"
          "                without it they keep the 80-bit registers' precision and\n"
          "                range until stored, converted or cast, as GCC's default);\n"
          "                Windows targets windows (a windowed program, without a\n"
          "                console; console is the default)\n"
          "  --no-feature LIST  use the generic code instead of these target features\n"
          "                (comma separated: mul, div, rot32, rot64, bswap, bswap-mem,\n"
          "                misaligned, vec, select, fsqrt, fma, fminmax, fmove, cmp32,\n"
          "                indexed, cloop, prefetch, clz, div32, fround, f16, f16cvt, madd, all), to test the fallbacks\n"
          "  --free-at-exit  free the syntax tree, IR and code before exiting (for leak\n"
          "                checkers like valgrind; otherwise the exit frees them)\n"
          "  -Wall         enable all warnings\n"
          "  -WNAME        enable warning NAME, -Wno-NAME disables it\n"
          "  -Werror       treat warnings as errors\n"
          "  -w            disable all warnings\n"
          "  --error-limit N  stop after N errors (default 20, 0 = no limit)\n"
          "warnings: unused-variable, unused-parameter, unused-function, unused-value,\n"
          "  unreachable-code, tautological-compare, shift-count-overflow,\n"
          "  division-by-zero, shadow\n");
  exit(1);
}

int formatMain(int argc, char** argv);

int main(int argc, char** argv) {
#ifdef _MSC_VER
  // the output's bytes as they are: no CR before each LF
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  if (argc > 1 && std::string_view(argv[1]) == "--format")
    return formatMain(argc - 2, argv + 2);
  struct Cli {
    const char *out = nullptr, *soname = nullptr, *manifest = nullptr, *icon = nullptr, *target = nullptr;
    bool jit = false, object = false, shared = false, pic = false;
    CompileOptions opt;
  } cli;
  const char* host = hostTarget();
  cli.target = host ? host : "rv64";
  bool haveBase = false;
  u64 base = 0;
  auto& out = cli.out;
  auto& target = cli.target;
  auto& jit = cli.jit;
  auto& object = cli.object;
  auto& shared = cli.shared;
  auto& pic = cli.pic;
  auto& soname = cli.soname;
  auto& manifest = cli.manifest;
  auto& icon = cli.icon;
  auto& opt = cli.opt;
  Vec<const char*> inputs, mopts, cpuSpecs;
  int progArgs = argc;  // after --: the JIT program's arguments
  auto parseU64 = [](const char* s, int base, const char* flag) -> u64 {
    if (!*s || *s == '-' || *s == '+')
      fatal("invalid number '%s' for %s", s, flag);
    errno = 0;
    char* end = nullptr;
    unsigned long long v = strtoull(s, &end, base);
    if (errno || end == s || *end)
      fatal("invalid number '%s' for %s", s, flag);
    return (u64)v;
  };
  enum : u8 { CK_BOOL,
              CK_STR,
              CK_I8,
              CK_OPT };
  struct OptSpec {
    const char* name;
    u8 kind, v1, v2;
    u16 off;
  };
  static const OptSpec optSpecs[] = {
      {"--jit", CK_BOOL, 1, 0, (u16)offsetof(Cli, jit)},
      {"-c", CK_BOOL, 1, 0, (u16)offsetof(Cli, object)},
      {"-shared", CK_BOOL, 1, 0, (u16)offsetof(Cli, shared)},
      {"--pic", CK_BOOL, 1, 0, (u16)offsetof(Cli, pic)},
      {"-S", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.dumpAsm)},
      {"--dump-ir", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.dumpIr)},
      {"--verify-ir", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.verifyIr)},
      {"--dump-mir", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.dumpMir)},
      {"--sched-stats", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.schedStats)},
      {"-g", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.debug)},
      {"--free-at-exit", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.freeAtExit)},
      {"-ffp-contract=fast", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.contract)},
      {"-ffp-contract=off", CK_BOOL, 0, 0, (u16)offsetof(Cli, opt.contract)},
      {"-ffast-math", CK_BOOL, 1, 0, (u16)offsetof(Cli, opt.fast)},
      {"-fno-fast-math", CK_BOOL, 0, 0, (u16)offsetof(Cli, opt.fast)},
      {"-o", CK_STR, 0, 0, (u16)offsetof(Cli, out)},
      {"--soname", CK_STR, 0, 0, (u16)offsetof(Cli, soname)},
      {"--win-manifest", CK_STR, 0, 0, (u16)offsetof(Cli, manifest)},
      {"--win-icon", CK_STR, 0, 0, (u16)offsetof(Cli, icon)},
      {"--target", CK_STR, 0, 0, (u16)offsetof(Cli, target)},
      {"-fassociative-math", CK_I8, 1, 0, (u16)offsetof(Cli, opt.assoc)},
      {"-fno-associative-math", CK_I8, 0, 0, (u16)offsetof(Cli, opt.assoc)},
      {"-fstrict-aliasing", CK_I8, 1, 0, (u16)offsetof(Cli, opt.strictAlias)},
      {"-fno-strict-aliasing", CK_I8, 0, 0, (u16)offsetof(Cli, opt.strictAlias)},
      {"-O0", CK_OPT, 0, 0, 0},
      {"-O1", CK_OPT, 1, 0, 0},
      {"-O", CK_OPT, 2, 0, 0},
      {"-O2", CK_OPT, 2, 0, 0},
      {"-O3", CK_OPT, 3, 0, 0},
      {"-Os", CK_OPT, 2, 1, 0},
      {"-Oz", CK_OPT, 2, 2, 0},
  };
  for (int i = 1; i < argc; i++) {
    std::string_view a = argv[i];
    auto need = [&](const char* flag) -> const char* {
      if (i + 1 >= argc)
        fatal("option '%s' requires an argument", flag);
      return argv[++i];
    };
    if (a == "--") {
      progArgs = i + 1;
      break;
    }
    bool matched = false;
    for (const OptSpec& o : optSpecs)
      if (a == o.name) {
        char* p = (char*)&cli + o.off;
        if (o.kind == CK_BOOL)
          *(bool*)p = o.v1 != 0;
        else if (o.kind == CK_STR)
          *(const char**)p = need(o.name);
        else if (o.kind == CK_I8)
          *(i8*)p = (i8)o.v1;
        else {
          opt.optLevel = o.v1;
          opt.optSize = o.v2;
        }
        matched = true;
        break;
      }
    if (matched)
      continue;
    if (a == "--host-target") {
      if (!host)
        return 1;
      puts(host);
      return 0;
    } else if (a == "-I")
      opt.importDirs.push(need("-I"));
    else if (a == "--image-base") {
      base = parseU64(need("--image-base"), 0, "--image-base");
      haveBase = true;
    } else if (a == "--no-feature") {
      std::string_view list = need("--no-feature");
      while (!list.empty()) {
        size_t c = list.find(',');
        std::string_view n = svSub(list, 0, c);
        u64 bit = 0;
        if (n == "all")
          bit = FT_ALL | FT_CRC32C | FT_CRC32 | FT_CTZ | FT_POPCNT | FT_BITREV | FT_CLMUL;
        for (u64 b = 1; b <= FT_CLMUL && !bit; b <<= 1)
          if (n == featureName(b))
            bit = b;
        if (!bit)
          fatal("unknown feature '%.*s'", (int)n.size(), n.data());
        opt.noFeatures |= bit;
        list = c == std::string_view::npos ? std::string_view() : svSub(list, c + 1);
      }
    } else if (a == "--cpu") {
      cpuSpecs.push(need("--cpu"));
    } else if (a == "--unroll") {
      u64 k = parseU64(need("--unroll"), 10, "--unroll");
      if (k > 16 || (k & (k - 1)))
        fatal("--unroll takes a power of two up to 16, or 0");
      opt.unroll = (i32)k;
    } else if (a == "--vec-regs") {
      u64 k = parseU64(need("--vec-regs"), 10, "--vec-regs");
      if (k > 0xffffffffu)
        fatal("invalid number for --vec-regs");
      opt.vecRegs = (u32)k;
    } else if (a == "--error-limit") {
      u64 k = parseU64(need("--error-limit"), 10, "--error-limit");
      if (k > 0xffffffffu)
        fatal("invalid number for --error-limit");
      setErrorLimit((u32)k);
    } else if (diagOption(a))
      continue;
    else if (a.size() > 2 && a[1] == 'm' && a[0] == '-')
      mopts.push(argv[i] + 2);
    else if (a[0] == '-') {
      fprintf(stderr, "rivr: unknown option '%s'\n", argv[i]);
      usage();
    } else
      inputs.push(argv[i]);
  }
  if (!inputs.n)
    usage();

  Target* T = targetByName(target);
  if (!T)
    fatal("unknown target '%s'", target);
  StrBuf why;
  std::string_view cpuName;
  // each --cpu: NAME up to the first + (or the first - after a model name:
  // x86-64-v3 contains one), then +EXT and -EXT in order
  Vec<std::string_view> ops;
  for (std::string_view s : cpuSpecs) {
    size_t p = 0;
    for (; p < s.size(); p++)
      if (s[p] == '+' || (s[p] == '-' && (!p || svSub(s, 0, p) == "generic" || cpuModel(svSub(s, 0, p), T->name, why))))
        break;
    if (p)
      cpuName = svSub(s, 0, p);
    for (size_t q; p < s.size(); p = q) {
      q = s.find_first_of("+-", p + 1);
      if (q == std::string_view::npos)
        q = s.size();
      ops.push(svSub(s, p, q - p));
    }
  }
  if (!cpuName.empty()) {
    opt.cpu = cpuModel(cpuName, T->name, why);
    if (!opt.cpu && cpuName != "generic")
      fatal("%s", why.c_str());
  }
  const CpuModel* named = opt.cpu;
  // without a model the target's default schedules, its extensions not implied
  if (cpuName.empty() && T->schedModel)
    opt.cpu = cpuModel(T->schedModel, T->name, why);
  // the baseline's extensions, the model's, then the --cpu additions and removals
  Vec<std::string_view> exts;
  auto find = [&](std::string_view n) {
    u32 k = 0;
    while (k < exts.n && exts[k] != n)
      k++;
    return k;
  };
  for (std::string_view e : {std::string_view(T->baseExts), std::string_view(named ? named->exts : "")})
    for (std::string_view list = e; !list.empty();) {
      size_t c = list.find(',');
      std::string_view n = svSub(list, 0, c);
      if (find(n) == exts.n)
        exts.push(n);
      list = c == std::string_view::npos ? std::string_view() : svSub(list, c + 1);
    }
  for (std::string_view o : ops) {
    std::string_view n = svSub(o, 1);
    u32 k = find(n);
    if (o[0] == '+' && k == exts.n)
      exts.push(n);
    else if (o[0] == '-') {
      if (k == exts.n)
        fatal("extension '%.*s' is not enabled", (int)n.size(), n.data());
      exts.erase(k);
    }
  }
  for (std::string_view n : exts)
    if (!T->enableExt(n))
      fatal("target '%s' has no extension '%.*s'", target, (int)n.size(), n.data());
  for (const char* o : mopts)
    if (!T->machineOption(o))
      fatal("target '%s' has no option '-m%s'", target, o);
  if (jit && !host)
    fatal("--jit is not supported on this host");
  if (jit && std::string_view(target) != host)
    fatal("--jit runs code on this host, target '%s' is not '%s'", target, host);
  if (!jit && progArgs < argc)
    fatal("program arguments after -- need --jit");
  if (jit && (out || haveBase || object))
    fatal("--jit writes no file, -o, -c and --image-base do not apply");
  if (object && haveBase)
    fatal("--image-base does not apply to objects, the linker places them");
  if (shared && (jit || object || haveBase))
    fatal("-shared writes a shared object at address 0, --jit, -c and --image-base do not apply");
  if ((manifest || icon) && (!T->pe || object))
    fatal("--win-manifest and --win-icon are for the executables and DLLs of the Windows targets");
  u32 bytes = 0;
  if (manifest) {
    const char* p = readFile(manifest, bytes);
    T->peManifest = std::string_view(p, bytes);
    T->peOwnManifest = true;
  }
  if (icon) {
    const char* p = readFile(icon, bytes);
    T->peIcon = std::string_view(p, bytes);
  }
  if (shared && T->syscallFn && !T->pe)
    fatal("target '%s' is freestanding, its ABI has no dynamic loader: -shared is not supported", target);
  if (shared && !T->elfRelative && !T->pe)
    fatal("target '%s': no position-independent code yet, -shared is not supported", target);
  if (object && pic && !T->picObjects)
    fatal("target '%s': --pic objects are not supported yet (their code needs the system linker's GOT)", target);
  // a DLL's addresses are moved by the loader (base relocations)
  T->pic = (shared && !T->pe) || pic;
  T->object = object;
  if (!haveBase)
    base = T->baseAddr;
  if (base % T->pageSize)
    fatal("image base must be aligned to the page size %llu", (unsigned long long)T->pageSize);
  T->loadAddr = jit ? ~0ull : base;

  // destroyed only with --free-at-exit: the exit frees them faster than
  // their destructors (as clang's -disable-free)
  IRModule& M = *new IRModule;
  Obj& o = *new Obj;
  auto done = [&](int r) {
    if (opt.freeAtExit) {
      delete &M;
      delete &o;
      delete T;
      for (SrcFile& sf : srcFiles)
        if (sf.owned)
          free((void*)sf.text);
    }
    return r;
  };
  opt.startStub = !jit && !shared;
  opt.object = object;
  opt.shared = shared;
  compile(inputs, *T, opt, M, o);

  if (jit) {
    JitImage img;
    img.load(o, *T, opt.debug);
    // the program writes with system calls, ours must be out first
    fflush(stdout);
    fflush(stderr);
    // argv[0] main's source file, then the arguments after --, null last
    const IRFunc* mf = M.funcs[M.mainIdx];
    Vec<char*> args;
    args.push((char*)srcFiles[mf->loc.file].name);
    for (int i = progArgs; i < argc; i++)
      args.push(argv[i]);
    args.push(nullptr);
    i64 r = jitCallMain(img, o, M.mainIdx, mf->retTy, T->is64, mf->nparams != 0, (intptr_t)args.n - 1, args.p);
    return done((int)r);
  }
  if (object || shared) {
    StrBuf path;
    if (out)
      path.put(out);
    else {
      std::string_view in = inputs[0];
      if (size_t sl = in.rfind('/'); sl != std::string_view::npos)
        in.remove_prefix(sl + 1);
      if (in.size() > 3 && svSub(in, in.size() - 3) == ".rv")
        in.remove_suffix(3);
      path.put(in).put(shared  ? (T->macho ? ".dylib" : T->pe ? ".dll"
                                                              : ".so")
                       : T->pe ? ".obj"
                               : ".o");
    }
    size_t sl = path.sv().rfind('/');
    const char* so = soname ? soname : (sl != std::string_view::npos ? path.c_str() + sl + 1 : path.c_str());
    bool ok = T->macho ? (shared ? writeMachoShared(path.c_str(), o, *T, so, opt.debug)
                                 : writeMachoObject(path.c_str(), o, *T, opt.debug))
              : T->pe  ? (shared ? writePeShared(path.c_str(), o, *T, opt.debug) : writePeObject(path.c_str(), o, *T, opt.debug))
                       : (shared ? writeElfShared(path.c_str(), o, *T, so, opt.debug)
                                 : writeElfObject(path.c_str(), o, *T, opt.debug));
    if (!ok)
      fatal("cannot write '%s'", path.c_str());
  } else if (out || !(opt.dumpIr || opt.dumpMir || opt.dumpAsm)) {
    if (!out)
      out = "a.out";
    bool ok = T->macho ? writeMachoExec(out, o, *T, base, opt.debug) : T->pe ? writePeExec(out, o, *T, base, opt.debug, haveBase)
                                                                             : writeElfExec(out, o, *T, base, opt.debug);
    if (!ok)
      fatal("cannot write '%s'", out);
  }
  return done(0);
}
