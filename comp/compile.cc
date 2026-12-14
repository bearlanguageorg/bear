// rivr - shared compilation pipeline of the static and the JIT mode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "comp/abi.h"
#include "comp/compile.h"
#include "front/ast.h"
#include "codegen/emit.h"
#include "codegen/cpu.h"
#include "codegen/dwarf.h"
#include "codegen/target.h"
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static char* dupStr(const char* p, size_t n) {
  char* s = (char*)malloc(n + 1);
  if (!s)
    fatal("out of memory");
  if (n)
    memcpy(s, p, n);
  s[n] = 0;
  return s;
}

char* readFile(const char* path, u32& len) {
  FILE* f = fopen(path, "rb");
  if (!f)
    fatal("cannot open '%s'", path);
  Vec<char> buf;
  char tmp[65536];
  size_t n;
  while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) {
    u32 o = buf.n;
    buf.resize(o + (u32)n);
    memcpy(buf.p + o, tmp, n);
  }
  bool err = ferror(f) != 0;
  fclose(f);
  if (err)
    fatal("cannot read '%s'", path);
  len = buf.n;
  return dupStr(buf.p, buf.n);
}

// every source's tokens, parsed once all are read (the names of generics
// are known before parsing any file)
static Vec<Vec<Token>> srcToks;
static Vec<u32> srcIds;     // their srcFiles index
static Vec<u8> srcFromLib;  // loaded from compiler's lib/ directory
static void parseSource(Module& m, const char* name, const char* text, u32 len, bool owned = false,
                        bool imported = false, bool fromLib = false) {
  SrcFile sf;
  sf.name = name;
  sf.text = text;
  sf.len = len;
  sf.owned = owned;
  sf.imported = imported;
  srcFiles.push(sf);
  srcIds.push(srcFiles.n - 1);
  srcFromLib.push(fromLib ? 1 : 0);
  lexFile(srcFiles.n - 1, srcToks.add());
}

// Imports (a prototype: the source of each module, compiled with the rest):
// 'import a.b;' loads a/b.rv from the importing file's directory, else
// from the -I directories or the compiler's lib/ directory, each file once
// by its real path; 'import sys;' resolves to sys/<target>.rv
static void defaultLibDir(StrBuf& out) {
  StrBuf probe;
  auto hasStd = [&](std::string_view d) {
    probe.clear();
    probe.put(d).put("/std.rv");
    return access(probe.c_str(), R_OK) == 0;
  };
  auto tryDir = [&](std::string_view dir) {
    out.clear();
    out.put(dir).put("/../lib");
    if (hasStd(out.sv()))
      return true;
    out.clear();
    out.put(dir).put("/lib");
    if (hasStd(out.sv()))
      return true;
    out.clear();
    return false;
  };
  Vec<char> exe;
  exe.resize(256);
#ifdef __APPLE__
  uint32_t sz = exe.n;
  if (_NSGetExecutablePath(exe.p, &sz) != 0) {
    exe.resize(sz);
    if (_NSGetExecutablePath(exe.p, &sz) != 0)
      exe.clear();
  }
  if (exe.n) {
    std::string_view sv(exe.p, strlen(exe.p));
    size_t s = sv.rfind('/');
    if (s != std::string_view::npos && tryDir(sv.substr(0, s)))
      return;
  }
#else
  for (;;) {
    ssize_t n = readlink("/proc/self/exe", exe.p, exe.n);
    if (n < 0)
      break;
    if ((size_t)n < exe.n) {
      std::string_view sv(exe.p, (size_t)n);
      size_t s = sv.rfind('/');
      if (s != std::string_view::npos && tryDir(sv.substr(0, s)))
        return;
      break;
    }
    exe.resize(exe.n * 2);
  }
#endif
  if (hasStd("lib"))
    out.put("lib");
}
static Vec<u8> loadedPath;  // by the interned real path
static bool loadOnce(Module& m, const char* path, bool imported = false, bool fromLib = false) {
  char* real = realpath(path, nullptr);
  if (!real)
    return false;
  Sym r = strtab.intern(real);
  free(real);
  if (loadedPath.n <= r)
    loadedPath.resize(r + 1);
  if (loadedPath[r])
    return true;
  loadedPath[r] = 1;
  u32 len;
  const char* text = readFile(path, len);
  parseSource(m, S(strtab.intern(path)), text, len, true, imported, fromLib);
  return true;
}
static void loadImports(Module& m, const CompileOptions& opt, const char* targetName) {
  StrBuf libDir, rel, path;
  defaultLibDir(libDir);
  std::string_view tn(targetName ? targetName : "");
  size_t dash = tn.rfind('-');
  std::string_view os = dash == std::string_view::npos ? std::string_view() : tn.substr(dash + 1);
  bool osDir = !libDir.empty() && (os == "krnl" || os == "windows");
  Vec<u8> libModLoaded;  // Sym of import path -> already loaded from lib/
  Vec<Import> ims;
  for (u32 f = 0; f < srcToks.n; f++) {
    const char* from = srcFiles[srcIds[f]].name;
    bool builtin = from[0] == '<';
    ims.clear();
    scanTopLevel(srcToks[f], builtin ? nullptr : &ims);
    if (builtin || !ims.n)
      continue;
    std::string_view dir = from;
    size_t slash = dir.rfind('/');
    dir = slash == std::string_view::npos ? std::string_view() : dir.substr(0, slash + 1);
    bool inLib = srcFromLib[f] != 0;
    for (Import& im : ims) {
      bool cachedLib = im.path < libModLoaded.n && libModLoaded[im.path];
      if (inLib && cachedLib)
        continue;
      std::string_view p = S(im.path);
      rel.clear();
      if (p == "sys")
        rel.put("sys/").put(targetName).put(".rv");
      else
        rel.put(p).put(".rv");
      bool found = false;
      // a system's own modules first: lib/krnl/, lib/windows/
      if (osDir) {
        path.clear();
        path.put(libDir.sv()).put('/').put(os).put('/').put(rel.sv());
        if (loadOnce(m, path.c_str(), true, true)) {
          found = true;
          if (libModLoaded.n <= im.path)
            libModLoaded.resize(im.path + 1);
          libModLoaded[im.path] = 1;
        }
      }
      if (!found) {
        path.clear();
        path.put(dir).put(rel.sv());
        found = loadOnce(m, path.c_str(), true, inLib);
      }
      for (u32 k = 0; k < opt.importDirs.n && !found; k++) {
        path.clear();
        path.put(opt.importDirs[k]).put('/').put(rel.sv());
        found = loadOnce(m, path.c_str(), true, false);
      }
      if (!found && !libDir.empty()) {
        if (cachedLib) {
          found = true;
        } else {
          path.clear();
          path.put(libDir.sv()).put('/').put(rel.sv());
          if (loadOnce(m, path.c_str(), true, true)) {
            found = true;
            if (libModLoaded.n <= im.path)
              libModLoaded.resize(im.path + 1);
            libModLoaded[im.path] = 1;
          }
        }
      }
      if (found)
        continue;
      path.clear();
      path.put(p);
      for (u32 k = 0; k < path.size(); k++)
        if (path.buf[k] == '/')
          path.buf[k] = '.';
      errorAt(im.loc, "cannot find module '%s': no %s next to the importing file, in -I or in lib/", path.c_str(), rel.c_str());
    }
  }
}

void preludeSoft(StrBuf& s, u32 wordBits, bool mul, bool wideMul, bool div, bool recip);
void preludeDiv64(StrBuf& s, bool recip);
void preludeFloat(StrBuf& s, bool sqrt, bool fma, bool round);

// every virtual register an instruction reads is defined somewhere in the
// function: a read without one would take a physical register's old value
RIVR_NOINLINE static void checkDefined(MFunc& mf, Target& T, IRFunc* f) {
  u32 nv = mf.nvregs - VREG0;
  if (!nv)
    return;
  static Vec<u8> state;
  static Vec<u32> uses, defs, pending;
  state.assign(nv, 0);
  pending.clear();
  u8* st = state.p;
  bool clobber;
  for (MBlock& b : mf.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG)
        continue;
      uses.clear();
      defs.clear();
      instOperands(T, mf, m, uses, defs, clobber);
      for (u32 r : defs)
        if (isVreg(r) && r - VREG0 < nv)
          st[r - VREG0] |= 1;
      for (u32 r : uses)
        if (isVreg(r) && r - VREG0 < nv) {
          u32 x = r - VREG0;
          if (!(st[x] & 3)) {
            st[x] = 2;
            pending.push(x);
          }
        }
    }
  for (u32 x : pending)
    if (!(st[x] & 1))
      for (MBlock& b : mf.blocks)
        for (MInst& m : b.insts) {
          if (m.flags & MF_DBG)
            continue;
          uses.clear();
          defs.clear();
          instOperands(T, mf, m, uses, defs, clobber);
          for (u32 r : uses)
            if (r == x + VREG0)
              fatal("internal: '%s' reads v%u, never defined in '%s'", T.opName(m.op), x, S(f->name));
        }
  if (state.cap > 16384)
    state.reset();
  if (uses.cap > 4096)
    uses.reset();
  if (defs.cap > 4096)
    defs.reset();
  if (pending.cap > 4096)
    pending.reset();
}

// the 64-bit helpers a backend with FT_MULDIV64 selects inline: no call
static bool inlineHelper(IRModule& M, u32 fn) {
  if (!(M.features & FT_MULDIV64))
    return false;
  std::string_view n = S(M.funcs[fn]->name);
  return n == "__muldi3" || n == "__udivdi3" || n == "__divdi3" || n == "__umoddi3" || n == "__moddi3";
}

// a program reaches the functions main calls, an object those its pub
// functions call, both those whose addresses are in data; helpers: and the
// builtin ones
static void reachRoots(IRModule& M, bool object, bool helpers, Vec<u8>& live, Vec<u32>& work) {
  live.assign(M.funcs.n, 0);
  // the runtime function of main's arguments, where main takes them (Target::argsFn)
  IRFunc* argsFn = nullptr;
  if (M.argsFn && M.hasMain && M.funcs[M.mainIdx]->nparams)
    for (IRFunc* f : M.funcs)
      if (S(f->name) == std::string_view(M.argsFn))
        argsFn = f;
  for (IRFunc* f : M.funcs)
    if ((object ? f->exported : M.hasMain && (f->index == M.mainIdx || (argsFn && f == argsFn))) ||
        (helpers && f->loc.file < srcFiles.n && std::string_view(srcFiles[f->loc.file].name) == "<builtin>")) {
      live[f->index] = 1;
      work.push(f->index);
    }
  for (const Global& g : M.globals)
    for (const GlobalRef& r : g.refs)
      if (r.func && !live[r.index]) {
        live[r.index] = 1;
        work.push(r.index);
      }
}

static void reach(IRModule& M, bool object, bool helpers, Vec<u8>& live) {
  Vec<u32> work;
  reachRoots(M, object, helpers, live, work);
  while (work.n) {
    IRFunc* f = M.funcs[work.back()];
    work.pop();
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && (i->op == Op::Call || i->op == Op::Func) && !live[i->imm] && !(i->op == Op::Call && inlineHelper(M, (u32)i->imm))) {
          live[i->imm] = 1;
          work.push((u32)i->imm);
        }
  }
}

// targets without floating point: an error at the first float operation
// of each live function, the others with floats are not done
RIVR_NOINLINE static void noFloats(IRModule& M, Target& T, const Vec<u8>& live, Vec<u8>& done) {
  for (IRFunc* f : M.funcs) {
    bool any = false;
    for (Block* b : f->blocks)
      for (Inst* i : b->insts) {
        if (i->dead)
          continue;
        bool fl = isFloatTy(i->ty);
        for (Inst* a : i->args)
          fl |= isFloatTy(a->ty);
        if (!fl || any)
          continue;
        any = true;
        done[f->index] = 0;
        if (live[f->index])
          errorAt(i->loc, "floating point is not supported on %s yet", T.name);
      }
  }
  exitOnErrors();
}

// build_error: its message where its operand folded to a constant in code
// that runs, at the outermost call it was inlined from; then it goes
static void buildErrorsFunc(IRModule& M, IRFunc* f, bool active) {
  for (Block* b : f->blocks) {
    u32 n = 0;
    for (Inst* i : b->insts) {
      if (i->dead || i->op != Op::BuildError) {
        b->insts[n++] = i;
        continue;
      }
      if (active && i->args[0]->op == Op::Const) {
        Loc l = i->loc;
        while (l.site)
          l = f->sites[l.site - 1].call;
        errorAt(l, "%s", S((Sym)i->imm));
        if (i->loc.site)
          noteAt(i->loc, "build_error in the inlined '%s'", S(M.funcs[f->sites[i->loc.site - 1].callee]->name));
      }
      removeUser(i->args[0], i);
      i->args.clear();
      i->dead = true;
    }
    b->insts.resize(n);
  }
}

static void buildErrors(IRModule& M, const Vec<u8>& done) {
  for (IRFunc* f : M.funcs)
    buildErrorsFunc(M, f, done[f->index] && M.reach[f->index]);
  exitOnErrors();
}

// Shared objects: the code reaches exported data through a read-only word
// of its address (a GOT entry, relocated against the symbol), so an
// executable's copy relocation of the data holds for the library too. MIPS
// (got): the words are the global part of the GOT, after its two reserved
// words (the second the GNU marker), one for every exported datum in order;
// returns the reserved words' global
static i32 indirectExported(IRModule& M, bool got) {
  Vec<u32> word;  // by global: its address word + 1
  word.assign(M.globals.n, 0);
  u32 W = M.wordBits / 8, n = M.globals.n;
  StrBuf gname;
  auto add = [&](std::string_view name) -> Global& {
    Global& s = M.globals.add();
    s.name = strtab.intern(name);
    s.sect = Global::RELRO;
    s.align = W;
    s.size = W;
    return s;
  };
  auto addGot = [&](u32 g) {
    gname.clear();
    gname.put(".got.").put(S(M.globals[g].name));
    Global& s = add(gname.sv());
    for (u32 j = 0; j < W; j++)
      s.data.push((u8)0);
    s.refs.push(GlobalRef{0, false, g, 0});
    word[g] = M.globals.n;
  };
  i32 hdr = -1;
  if (got) {
    Global& h = add(".got");
    for (u32 j = 0; j < 2 * W; j++)
      h.data.push((u8)0);
    h.size = 2 * W;
    h.data[W + (M.bigEndian ? 0 : W - 1)] = 0x80;
    hdr = (i32)M.globals.n - 1;
    for (u32 g = 0; g < n; g++)
      if (M.globals[g].exported)
        addGot(g);
  }
  for (IRFunc* f : M.funcs)
    for (Block* b : f->blocks)
      for (u32 k = 0; k < b->insts.n; k++) {
        Inst* i = b->insts[k];
        if (i->dead || i->op != Op::Global || !M.globals[(u32)i->imm].exported)
          continue;
        u32 g = (u32)i->imm;
        if (!word[g])
          addGot(g);
        Inst* a = f->newInst(Op::Global, IT_W, b, i->loc);
        a->imm = word[g] - 1;
        b->insts.insert(k++, a);
        i->op = Op::Load;
        i->imm = 0;
        i->size = (u8)W;
        i->sign = false;
        addArg(i, a);
      }
  return hdr;
}

RIVR_NOINLINE static void releaseBody(IRFunc* f) {
  f->blocks.reset();
  f->slots.reset();
  f->rpo.reset();
  f->domOrder.reset();
  f->domIdom.reset();
  f->blockWeights.reset();
  f->edgeWeights.reset();
  f->A.reset();
}

RIVR_NOINLINE static void loadPreludes(Module& m, Target& T, u64 features, bool& own) {
  u32 W = T.wordBits();
  bool recip = W == 32 && (features & FT_MUL);
  // targets of narrower words get the runtime helpers for 64-bit integers
  StrBuf rt, probe;
  if (W < 64) {
    extern const char *prelude32, *prelude32Float;
    preludeDiv64(rt, recip);
    rt.put(prelude32);
    if (T.fpu)
      rt.put(prelude32Float);
  }
  // and targets without multiplication or division those for words, 16-bit
  // targets those for 32-bit division; the target's own helpers replace the
  // generic ones of their names
  const char* ownSrc = T.helpers();
  own = ownSrc != nullptr;
  auto ownFn = [&](const char* pre, const char* sfx, const char* post) {
    if (!own)
      return false;
    probe.clear();
    probe.put(' ').put(pre).put(sfx).put(post).put('(');
    return std::string_view(ownSrc).find(probe.sv()) != std::string_view::npos;
  };
  const char* sfx = W == 64 ? "di" : W == 32 ? "si"
                                             : "hi";
  bool softMul = !(features & FT_MUL) && !ownFn("__mul", sfx, "3");
  bool softWide = W < 64 && (!(features & FT_MUL) || (features & FT_MULDIV64)) && !ownFn("__muldi3", "", "");
  bool softDiv = !(features & FT_DIV) && !ownFn("__udiv", sfx, "3");
  if (softMul || softWide || softDiv || W < 32)
    preludeSoft(rt, W, softMul, softWide, softDiv, recip);
  if (rt.size())
    parseSource(m, "<builtin>", dupStr(rt.c_str(), rt.size()), rt.size(), true);
  // and those without square root or fused multiply-add the float helpers
  if (own)
    parseSource(m, "<builtin>", ownSrc, (u32)std::string_view(ownSrc).size());
  bool softSqrt = !(features & FT_FSQRT) && !ownFn("__rv_sqrt", "", "");
  if (T.fpu && (softSqrt || !(features & FT_FMA) || !(features & FT_FROUND) || T.froundModes != 0x1f)) {
    StrBuf soft;
    preludeFloat(soft, softSqrt, !(features & FT_FMA), !(features & FT_FROUND) || T.froundModes != 0x1f);
    parseSource(m, "<builtin>", dupStr(soft.c_str(), soft.size()), soft.size(), true);
  }
  if (T.fpu && (!(features & (FT_F16 | FT_F16CVT)) || !T.halfFromDouble)) {
    extern const char* preludeHalf;
    parseSource(m, "<builtin>", preludeHalf, (u32)std::string_view(preludeHalf).size());
  }
  if (T.softFloat) {
    extern const char* preludeSoftFloat;
    parseSource(m, "<builtin>", preludeSoftFloat, (u32)std::string_view(preludeSoftFloat).size());
  }
}

RIVR_NOINLINE static void configureIRModule(IRModule& M, Target& T, const CompileOptions& opt, u64 features, bool own) {
  u32 W = T.wordBits();
  M.wordBits = W;
  M.syscallFn = T.syscallFn;
  M.argsFn = T.argsFn;
  M.pe = T.pe;
  M.bigEndian = T.bigEndian;
  M.debug = opt.debug;
  M.abiExt = T.abiExt;
  M.cc = T.cc;
  M.regStack = T.regStack;
  M.features = features;
  M.vec = T.vec;
  if (opt.vecRegs && T.vecSpills())
    M.vec.regs = opt.vecRegs;
  if (opt.cpu && opt.cpu->vecAlign && !M.vec.align && M.vec.bytes >= opt.cpu->vecAlign) {
    M.vec.align = opt.cpu->vecAlign;
    M.vec.alignOpt = true;
  }
  if (opt.cpu && opt.cpu->vecXfer)
    M.vec.xfer = opt.cpu->vecXfer;
  if (opt.cpu && opt.cpu->narrowAvx && M.vec.fpBytes > 16)
    M.vec.fpBytes = T.vec.fpBytes = 0;
  M.size = opt.optSize;
  M.level = (u8)opt.optLevel;
  M.contract = opt.contract;
  M.strictAlias = opt.strictAlias < 0 ? opt.optLevel >= 2 : opt.strictAlias != 0;
  M.assoc = opt.assoc < 0 ? opt.fast || (opt.optLevel >= 3 && !opt.optSize) : opt.assoc != 0;
  M.fast = opt.fast;
  T.slowSextLoad = opt.cpu && opt.cpu->slowSextLoad;
  T.slowRecord = opt.cpu && opt.cpu->slowRecord;
  T.slowBitOps = opt.cpu && opt.cpu->slowBitOps;
  T.incDec = opt.cpu && opt.cpu->incDec;
  T.leaAgu = opt.cpu && opt.cpu->leaAgu;
  T.spreadRegs = 0;
  if (opt.cpu && opt.cpu->cost && opt.optLevel) {
    u8 io = opt.cpu->vecInOrder;
    T.spreadRegs = opt.cpu->ooo && !opt.cpu->group ? ((io & 1 ? 1 << RC_VEC : 0) | (io & 2 ? 1 << RC_FP : 0)) : 0xff;
  }
  M.unroll = opt.unroll >= 0 ? (u8)opt.unroll : 4;
  u8 md = opt.cpu && opt.cpu->cost ? opt.cpu->mulDigits(OC_MUL, T.shAddCls) : 0;
  M.mulDigits = opt.optSize && (features & FT_MUL) ? 0 : T.mulDigits > md ? T.mulDigits
                                                                          : md;
  M.mulImmDigits = opt.optSize && (features & FT_MUL)     ? 0
                   : opt.cpu && opt.cpu->cost && T.mulImm ? opt.cpu->mulDigits(OC_MULI, T.shAddCls)
                                                          : M.mulDigits;
  M.mulImm = T.mulImm;
  M.shAdd = T.shAdd;
  M.shSub = T.shSub;
  M.balance = T.balance;
  M.cost = &T;
  M.latFAdd = T.latFAdd;
  M.latFMA = T.latFMA;
  if (opt.cpu && opt.cpu->cost) {
    const CpuModel& c = *opt.cpu;
    M.latAlu = c.of(OC_ALU).lat;
    M.latShift = c.of(OC_SHIFT).lat;
    M.latMul = c.of(W == 64 ? OC_MUL64 : OC_MUL).lat;
    M.latDiv = c.of(W == 64 ? OC_DIV64 : OC_DIV).lat;
    M.latFAdd = c.of(OC_FADD).lat;
    // backends class fused multiply-adds as products; a late forwarded addend shortens a chain of them
    M.latFMA = c.fmaAcc ? c.fmaAcc : c.of(OC_FMA).lat;
  }
  M.ownHelpers = own;
  M.prefetchAhead = opt.cpu && opt.cpu->ahead ? opt.cpu->ahead : T.prefetchAhead;
  M.prefetchLine = opt.cpu && opt.cpu->line ? opt.cpu->line : T.prefetchLine;
  M.cloop = T.cloop;
  M.froundModes = T.froundModes;
  M.halfFromDouble = T.halfFromDouble;
  M.excess = T.excessFloat;
  M.addr = T.addr;
  M.addr.intRegs = M.addr.fpRegs = 0;
  u8 x87 = 0;
  for (u32 r = 0; r < NPHYS; r++) {
    bool a = T.ri.allocatable.has(r);
    M.addr.intRegs += a && (T.ri.cls[r] == RC_INT || T.ri.cls[r] == RC_ADDR);
    M.addr.fpRegs += a && T.ri.cls[r] == RC_FP;
    x87 += a && T.ri.cls[r] == RC_X87;
  }
  if (!M.addr.fpRegs)
    M.addr.fpRegs = x87;
}

RIVR_NOINLINE static void verifyIR(IRModule& M, const CompileOptions& opt, const char* stage, const Vec<u8>* only = nullptr) {
  if (!opt.verifyIr)
    return;
  for (IRFunc* f : M.funcs)
    if (f->blocks.n && (!only || f->index >= only->n || (*only)[f->index]))
      irVerify(M, f, stage);
}

RIVR_NOINLINE static void codegenFunc(IRModule& M, Target& T, const CompileOptions& opt, Obj& o, IRFunc* f) {
  splitCriticalEdges(M, f);
  MFunc mf;
  mf.asms = &M.asms;
  mf.size = opt.optSize;
  mf.level = (u8)opt.optLevel;
  // Pc: the backends' address of a function, of this one at the
  // instruction computing it (MF_HERE)
  bool hasPc = false;
  for (Block* b : f->blocks)
    for (Inst* i : b->insts)
      if (i->op == Op::Pc) {
        i->op = Op::Func;
        i->imm = FUNC_HERE;
        hasPc = true;
      }
  T.isel(M, *f, mf);
  releaseBody(f);
  if (hasPc)
    for (MBlock& b : mf.blocks)
      for (MInst& m : b.insts) {
        // (a variable holding it: unavailable)
        if (m.flags & MF_DBG) {
          for (u32 k = 0; k < dbgPieces(m); k++)
            if (dbgKind(m, k) == DK_FUNC && (u32)(k ? m.coff : m.imm) == FUNC_HERE)
              setDbgKind(m, k, DK_NONE);
        } else if (m.op != OP_TABLE && m.op != OP_ASM && T.symKind(m.op) == SYM_FUNC && m.sym == FUNC_HERE) {
          m.sym = f->index;
          m.flags |= MF_HERE;
        }
      }
  if (opt.optLevel >= 2 && opt.optSize < 2)
    hoistInvariants(mf, T);
  if (opt.dumpMir)
    printMFunc(T, M, mf, stdout);
  checkDefined(mf, T, f);
  regalloc(mf, T);
  T.afterAlloc(mf);
  u64 est[2] = {0, 0};
  if (opt.cpu && opt.optLevel && schedule(mf, T, *opt.cpu, opt.schedStats ? est : nullptr) && opt.schedStats)
    fprintf(stderr, "%s: %llu -> %llu cycles\n", S(f->name), (unsigned long long)est[0], (unsigned long long)est[1]);
  shareTempSlots(mf);
  if (opt.debug)
    markSpillWrites(mf, T);
  T.finalize(mf);
  mf.cfaFromSP = (T.stackUp ? -mf.frameSize : mf.frameSize) + T.cfaEntry;
  if (opt.debug)
    debugLocations(mf, T);
  if (opt.optLevel)
    placeBlocks(mf, T);
  if (opt.optLevel >= 2 && !opt.optSize)
    duplicateTails(mf, T);
  if (opt.dumpAsm)
    printMFunc(T, M, mf, stdout);
  if (opt.cpu) {
    mf.loopAlign = opt.cpu->loopAlign;
    mf.loopPad = opt.cpu->loopPad;
    mf.fetch = opt.cpu->fetch;
    mf.fetchBlock = opt.cpu->fetchBlock;
  }
  T.emit(mf, o);
  o.funcs[f->index].local = !f->exported;
}

RIVR_NOINLINE static void compileFused(IRModule& M, Target& T, const CompileOptions& opt, Obj& o, bool lib, const Vec<u8>& done,
                                       Vec<u8>& live) {
  if (M.hasMain) {
    M.mainCalled = 0;
    for (IRFunc* g : M.funcs)
      if (done[g->index])
        for (Block* b : g->blocks)
          for (Inst* i : b->insts)
            if (!i->dead && (i->op == Op::Call || i->op == Op::Func) && (u32)i->imm == M.mainIdx) {
              M.mainCalled = 1;
              break;
            }
  }
  o.ir = &M;
  for (Sym s : M.imports)
    o.imports.push(s);
  o.funcs.resize(M.funcs.n);
  if (opt.startStub && M.hasMain)
    T.emitStart(o, M.mainIdx, M.funcs[M.mainIdx]->retTy, M.funcs[M.mainIdx]->nparams != 0);
  Vec<u32> fnWork, fnSize;
  fnSize.assign(M.funcs.n, 0);
  for (IRFunc* g : M.funcs)
    if (done[g->index]) {
      u32 n = 0;
      for (Block* b : g->blocks)
        for (Inst* i : b->insts)
          n += !i->dead && i->op != Op::DbgValue;
      fnSize[g->index] = n;
    }
  reachRoots(M, lib, false, live, fnWork);
  // min-heap by IR size (excluding DbgValue so -g cannot change order) so
  // small functions release their IR before the largest function peaks
  auto fnBetter = [&](u32 a, u32 b) {
    u32 sa = fnSize[a], sb = fnSize[b];
    return sa != sb ? sa < sb : a < b;
  };
  auto siftDown = [&](u32 i) {
    u32 v = fnWork[i];
    for (;;) {
      u32 c = 2 * i + 1;
      if (c >= fnWork.n)
        break;
      if (c + 1 < fnWork.n && fnBetter(fnWork[c + 1], fnWork[c]))
        c++;
      if (!fnBetter(fnWork[c], v))
        break;
      fnWork[i] = fnWork[c];
      i = c;
    }
    fnWork[i] = v;
  };
  auto heapPush = [&](u32 idx) {
    u32 i = fnWork.n;
    fnWork.push(idx);
    while (i > 0) {
      u32 p = (i - 1) / 2;
      if (!fnBetter(idx, fnWork[p]))
        break;
      fnWork[i] = fnWork[p];
      i = p;
    }
    fnWork[i] = idx;
  };
  for (u32 i = fnWork.n / 2; i-- > 0;)
    siftDown(i);
  while (fnWork.n) {
    u32 idx = fnWork[0];
    fnWork[0] = fnWork.back();
    fnWork.pop();
    if (fnWork.n)
      siftDown(0);
    IRFunc* f = M.funcs[idx];
    if (!done[idx])
      continue;
    optimize(M, f, opt.optLevel);
    if (opt.verifyIr)
      irVerify(M, f, "opt");
    buildErrorsFunc(M, f, true);
    expand(M, f);
    tidyExpanded(M, f, opt.optLevel);
    if (opt.optLevel)
      shrinkConstants(M, f);
    formCarries(M, f);
    if (opt.verifyIr)
      irVerify(M, f, "expand");
    for (Block* b : f->blocks)
      for (Inst* i : b->insts)
        if (!i->dead && (i->op == Op::Call || i->op == Op::Func) && !live[i->imm] &&
            !(i->op == Op::Call && inlineHelper(M, (u32)i->imm))) {
          live[i->imm] = 1;
          heapPush((u32)i->imm);
        }
    if (!f->exported && f->nparams && f->blocks.n) {
      if (f->noCapture.n < f->nparams)
        f->noCapture.resize(f->nparams);
      bool need = false;
      for (u8 v : f->noCapture)
        need |= !v;
      if (need) {
        SmallVec<u8, 16> prev;
        for (u8 v : f->noCapture)
          prev.push(v);
        for (Inst* a : f->blocks[0]->insts)
          if (!a->dead && a->op == Op::Arg && (u32)a->imm < f->nparams) {
            u32 j = (u32)a->imm;
            if (!prev[j])
              f->noCapture[j] = !f->noCapture[j] && !a->aux && a->ty == IT_W && !addressEscapes(a) ? 1 : 2;
          }
        for (u8& v : f->noCapture)
          if (!v)
            v = 2;
      }
    }
    codegenFunc(M, T, opt, o, f);
  }
  exitOnErrors();
  for (IRFunc* f : M.funcs)
    if (!live[f->index])
      releaseBody(f);
}

RIVR_NOINLINE static void compileBatch(IRModule& M, Target& T, const CompileOptions& opt, Obj& o, bool lib, const Vec<u8>& done,
                                       Vec<u8>& live) {
  for (IRFunc* f : M.funcs)
    if (done[f->index])
      optimize(M, f, opt.optLevel);
  verifyIR(M, opt, "opt", &done);
  reach(M, lib, false, M.reach);
  buildErrors(M, done);
  for (IRFunc* f : M.funcs)
    if (done[f->index]) {
      expand(M, f);
      tidyExpanded(M, f, opt.optLevel);
      if (opt.optLevel)
        shrinkConstants(M, f);
      formCarries(M, f);
    }
  verifyIR(M, opt, "expand", &done);
  if (opt.dumpIr)
    irPrint(M, stdout, &done);
  reach(M, lib, false, live);
  if (M.cc == CC_I386 && opt.optLevel)
    i386Regparm(M);

  o.ir = &M;
  for (Sym s : M.imports)
    o.imports.push(s);
  o.funcs.resize(M.funcs.n);
  if (opt.startStub && M.hasMain)
    T.emitStart(o, M.mainIdx, M.funcs[M.mainIdx]->retTy, M.funcs[M.mainIdx]->nparams != 0);
  for (IRFunc* f : M.funcs)
    if (!live[f->index])
      releaseBody(f);
  for (IRFunc* f : M.funcs)
    if (live[f->index])
      codegenFunc(M, T, opt, o, f);
}

RIVR_NOINLINE static void emitDataSections(IRModule& M, Target& T, const CompileOptions& opt, Obj& o, bool lib) {
  // the data neither the code nor the data kept refers to is left out
  // (constants used by value); libraries keep what they export
  Vec<u8> keep;
  keep.assign(M.globals.n, 0);
  Vec<u32> work;
  auto use = [&](u32 g) {
    if (!keep[g]) {
      keep[g] = 1;
      work.push(g);
    }
  };
  u32 nexport = 0;
  if (lib)
    for (u32 gi = 0; gi < M.globals.n; gi++)
      if (M.globals[gi].exported) {
        use(gi);
        nexport++;
      }
  // the MIPS GOT: its reserved words and the words of all exported data after them
  if (o.got >= 0)
    for (u32 gi = (u32)o.got; gi <= (u32)o.got + nexport; gi++)
      use(gi);
  for (const Reloc& r : o.relocs)
    if (r.skind == RS_DATA)
      use(r.sym);
  while (work.n) {
    const Global& g = M.globals[work.back()];
    work.pop();
    for (const GlobalRef& r : g.refs)
      if (!r.func)
        use(r.index);
  }
  // the frame table where code refers to it, its words of code addresses
  // relocated; Harvard targets: an empty one, code is no data there
  Vec<std::pair<u32, u32>> ehStarts;
  if (M.ehFrame >= 0 && keep[(u32)M.ehFrame]) {
    Global& g = M.globals[(u32)M.ehFrame];
    if (T.dataVA)
      g.data.assign(4, 0);
    else
      buildEhFrame(o, T, g.data, ehStarts);
    g.size = g.data.n;
  }
  for (u32 gi = 0; gi < M.globals.n; gi++) {
    Global& g = M.globals[gi];
    o.dataSec.push(keep[gi] ? g.sect : (u8)Global::NONE);
    o.dataName.push(g.name);
    o.dataExport.push(g.exported);
    if (!keep[gi]) {
      o.dataOff.push(0);
      o.dataSize.push(0);
      continue;
    }
    if (g.sect == Global::BSS) {
      o.bss = alignUp(o.bss, g.align);
      o.dataOff.push(o.bss);
      o.dataSize.push(g.size);
      o.bss += g.size;
      continue;
    }
    Vec<u8>& sec = g.sect == Global::RODATA ? o.rodata : g.sect == Global::RELRO ? o.relro
                                                                                 : o.data;
    padTo(sec, alignUp(sec.n, g.align));
    o.dataOff.push(sec.n);
    o.dataSize.push(g.data.n);
    for (const GlobalRef& r : g.refs)
      o.dataRelocs.push(DataReloc{g.sect, sec.n + r.off, r.func ? (u8)(T.funcDesc ? RS_FDESC : RS_FUNC) : (u8)RS_DATA, r.index, r.addend});
    appendBytes(sec, g.data);
  }
  for (auto& s : ehStarts)
    o.dataRelocs.push(DataReloc{Global::RELRO, o.dataOff[(u32)M.ehFrame] + s.first, RS_FUNC, s.second, 0});
  if (ehStarts.n)
    o.ehSyms = (i64)(o.dataOff[(u32)M.ehFrame] + o.dataSize[(u32)M.ehFrame]) - M.wordBits / 8;
  // an executable's descriptors of the functions whose values are taken:
  // the entry, and gp 0 (rivr code does not use it; LS_GP with pic, the
  // loader's DT_PLTGOT); objects get the linker's
  o.fdesc.assign(M.funcs.n, -1);
  if (!T.funcDesc || opt.object)
    return;
  auto desc = [&](u8 skind, u32 sym) {
    if (skind != RS_FDESC || o.fdesc[sym] >= 0)
      return;
    padTo(o.relro, alignUp(o.relro.n, 16));
    o.fdesc[sym] = (i64)o.relro.n;
    o.dataRelocs.push(DataReloc{Global::RELRO, o.relro.n + T.fdescEntry, RS_FUNC, sym, 0});
    if (T.pic || T.dynGp)
      o.dataRelocs.push(DataReloc{Global::RELRO, o.relro.n + T.fdescEntry + 8, RS_LAYOUT, LS_GP, 0});
    padTo(o.relro, o.relro.n + T.fdescEntry + 16);
  };
  for (u32 k = 0, n = o.dataRelocs.n; k < n; k++)
    desc(o.dataRelocs[k].skind, o.dataRelocs[k].sym);
  for (const Reloc& r : o.relocs)
    desc(r.skind, r.sym);
}

void compile(const Vec<const char*>& inputs, Target& T, const CompileOptions& opt, IRModule& M, Obj& o) {
  // the syntax tree is freed by the exit, with --free-at-exit on return
  Module& m = *new Module;
  struct Owner {
    Module* m;
    bool on;
    ~Owner() {
      if (on)
        delete m;
    }
  } owner{&m, opt.freeAtExit};
  u64 features = T.features & ~opt.noFeatures;
  u32 W = T.wordBits();
  loadedPath.clear();
  clearGenerics();
  bool lib = opt.object || opt.shared, own = false;
  loadPreludes(m, T, features, own);
  for (const char* path : inputs)
    if (!loadOnce(m, path))
      fatal("cannot open '%s'", path);
  loadImports(m, opt, T.name);
  for (Vec<Token>& t : srcToks) {
    parseTokens(t, m);
    t.reset();
  }
  srcToks.reset();
  srcIds.reset();
  srcFromLib.reset();
  loadedPath.reset();
  exitOnErrors();
  sema(m, W / 8, T.maxAlign, !lib, T.syscallFn && !T.argsFn, &T, opt.dumpIr);
  exitOnErrors();

  configureIRModule(M, T, opt, features, own);
  lowerModule(m, M);
  exitOnErrors();
  m.funcs.reset();
  m.structs.reset();
  m.enums.reset();
  m.globals.reset();
  m.generics.reset();
  m.A.reset();
  if (opt.shared && !T.pe)
    o.got = indirectExported(M, T.mipsDynamic);
  verifyIR(M, opt, "lower");
  Vec<u8> live, done;
  if (!opt.dumpIr) {
    reach(M, lib, true, live);
    for (u32 k = 0; k < live.n; k++)
      if (!live[k])
        releaseBody(M.funcs[k]);
  }
  if (opt.optLevel) {
    u32 firstNew = M.funcs.n;
    inlineCalls(M, !lib, !opt.dumpIr);
    promoteArgs(M, firstNew);
    verifyIR(M, opt, "inline", opt.dumpIr ? nullptr : &live);
  }
  escapeAnalysis(M, !lib);
  // without floating point, functions with float operations that nothing
  // reaches are left out (the runtime's printing), the others are errors
  reach(M, lib, true, live);
  done.resize(M.funcs.n);
  if (opt.dumpIr)
    for (u32 k = 0; k < M.funcs.n; k++)
      done[k] = M.funcs[k]->blocks.n ? 1 : 0;
  else
    for (u32 k = 0; k < live.n; k++) {
      done[k] = live[k];
      if (!live[k])
        releaseBody(M.funcs[k]);
    }
  if (!T.fpu)
    noFloats(M, T, live, done);
  if (T.softFloat) {
    for (IRFunc* f : M.funcs)
      if (done[f->index]) {
        expandHalf(M, f);
        lowerSoftFloat(M, f);
      }
    for (CallSig& s : M.sigs) {
      for (ArgLoc& l : s.locs)
        l.fp = false;
      for (ArgLoc& l : s.rets)
        l.fp = false;
      for (u8& t : s.retTy)
        if (isFloatTy(t))
          t = t == IT_F64 ? (W == 64 ? (u8)IT_W : (u8)IT_I64) : t == IT_F32 ? (W >= 32 ? (u8)IT_W : (u8)IT_I32)
                                                                            : (u8)IT_W;
    }
    verifyIR(M, opt, "softfp", &done);
  }
  if (W < 64) {
    for (IRFunc* f : M.funcs)
      if (done[f->index])
        legalize(M, f);
    verifyIR(M, opt, "legalize", &done);
  }
  // Fuse optimize -> expand -> isel -> releaseBody -> emit per function so
  // each function's IR arena is freed before the next function expands it.
  bool fuse = !opt.dumpIr && M.cc != CC_I386 && (M.features & FT_DIV);
  if (fuse)
    compileFused(M, T, opt, o, lib, done, live);
  else
    compileBatch(M, T, opt, o, lib, done, live);
  T.finishText(o);
  emitDataSections(M, T, opt, o, lib);
}
