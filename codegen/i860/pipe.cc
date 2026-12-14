// rivr - i860 software pipelining of counted loops: pfadd, pfsub, pfmul
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// A pipelined operation writes to its destination the result of the one
// its unit took a depth earlier (the adder 3, the multiplier 2 for double
// and 3 for single sources) and starts its own: results arrive pushes
// later, not cycles. A single block counted loop (bla, before register
// allocation) is modulo scheduled with one run of its body as the
// initiation interval (Rau, "Iterative Modulo Scheduling", MICRO 1994, the
// core shared with IA-64): the kernel order of the nodes. Each node then
// gets a stage, run r handling the data of iteration r - stage (as GCC's
// i860-pipe.cc): a result lands in the register of the operation that
// pops it, which its users read in the same run after it or in the next
// one before it, as every value lives at most one run (no modulo variable
// expansion); the stages solve those equalities and the memory order as
// difference constraints. Accesses at an induction pointer address it
// from the pointer's register with a displacement for its stage. The
// loop becomes S - 1 prologue runs, the kernel N - S + 1 times and S - 1
// drain runs; in runs without its data a node is left out, a pipelined
// operation pushes f0 instead (the pops go on). The original loop stays
// for N < S and for pointers whose ranges overlap at run time. Every
// schedule is checked by simulating its runs against the loop's own
// definitions before it is used.
#include "i860.h"
#include "codegen/modsched.h"

namespace i860 {
namespace {

const u32 MAXN = 64, MAXS = 8, NONE = UINT32_MAX;
const i64 INIT = -1, GARBAGE = -2;

enum Unit : u8 { U_NONE,
                 U_ADD,
                 U_MUL,
                 U_COUNT };
Unit unitOf(const MInst& m) { return m.op == FADD || m.op == FSUB ? U_ADD : m.op == FMUL ? U_MUL
                                                                                         : U_NONE; }

bool isLoad(u16 op) { return op >= LDB && op <= LDLX; }
bool isStore(u16 op) { return op >= STB && op <= FSTQ; }
u32 accessSize(u16 op) {
  switch (op) {
  case LDB:
  case LDBU:
  case STB: return 1;
  case LDS:
  case LDSU:
  case STS: return 2;
  case FLDD:
  case FSTD: return 8;
  default: return 4;
  }
}

// nodes of a pipelined loop: no other use of the adder or multiplier
// (famov, ftrunc, compares, fmlow), no calls or transfers but the loop's
bool allowed(const MInst& m) {
  if (m.flags & MF_VOL)
    return false;
  switch (m.op) {
  case ADDU:
  case SUBU:
  case AND:
  case OR:
  case XOR:
  case ANDNOT:
  case SHL:
  case SHR:
  case SHRA:
  case ADDI:
  case ANDI:
  case ORI:
  case XORI:
  case SUBFI:
  case SHLI:
  case SHRI:
  case SHRAI:
  case ROTRI:
  case ROTR:
  case LI:
  case LDB:
  case LDS:
  case LDL:
  case LDBU:
  case LDSU:
  case FLDL:
  case FLDD:
  case LDLX:
  case STB:
  case STS:
  case STL:
  case FSTL:
  case FSTD:
  case IXFR:
  case FXFR:
  case IXFRH:
  case FXFRH:
  case FADD:
  case FSUB:
  case FMUL:
  case FNEG:
  case FABS:
  case P_MV:
  case P_FMV:
  case P_LA:
  case P_LAF:
  case P_HA:
    return true;
  case SETCC: return (m.aux & 15) < CK_PFEQ;
  default: return false;
  }
}

i32 lastReal(const Vec<MInst>& in, u32 before) {
  for (u32 k = before; k-- > 0;)
    if (!(in[k].flags & MF_DBG))
      return (i32)k;
  return -1;
}

// an access: at a root register (an induction pointer or invariant, its
// value at the iteration's start plus off), a global or a stack slot
enum AccKind : u8 { A_NONE,
                    A_UNKNOWN,
                    A_ROOT,
                    A_GLOBAL,
                    A_SLOT };
struct Acc {
  u8 kind = A_NONE;
  bool store = false;
  u32 size = 0, root = 0, obj = 0;
  i64 off = 0, step = 0;
};
struct Use {
  u32 slot, reg;
  i32 def;
  u32 dist;
};
struct Edge {
  u32 from, to;
  i32 w;
};
struct MDep {
  u32 from, to;
  u32 dist;
};
struct SDep {
  u32 from, to;
  i32 lat;
  u32 dist;
};

struct Pipeliner {
  MFunc& f;
  I860& T;
  u32 nv = 0, W = 0;
  Vec<u64> liveIn;
  Vec<Vec<u32>> preds;

  Pipeliner(MFunc& fn, I860& t) : f(fn), T(t) {}

  bool live(u32 b, u32 r) const {
    u32 x = r - VREG0;
    return liveIn[b * W + x / 64] >> (x % 64) & 1;
  }

  // the virtual registers live into each block
  RIVR_NOINLINE void liveness() {
    u32 nb = f.blocks.n;
    nv = f.nvregs - VREG0;
    W = (nv + 63) / 64;
    Vec<u64> use, def;
    use.resize(nb * W);
    def.resize(nb * W);
    use.fill(0);
    def.fill(0);
    liveIn.assign(nb * W, 0);
    Vec<u32> us, ds;
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts) {
        if (m.flags & MF_DBG)
          continue;
        bool clob;
        us.clear();
        ds.clear();
        T.operands(m, us, ds, clob);
        for (u32 r : us)
          if (isVreg(r) && !(def[b * W + (r - VREG0) / 64] >> ((r - VREG0) % 64) & 1))
            use[b * W + (r - VREG0) / 64] |= 1ull << ((r - VREG0) % 64);
        for (u32 r : ds)
          if (isVreg(r))
            def[b * W + (r - VREG0) / 64] |= 1ull << ((r - VREG0) % 64);
      }
    for (bool ch = true; ch;) {
      ch = false;
      for (u32 b = nb; b-- > 0;)
        for (u32 w = 0; w < W; w++) {
          u64 out = 0;
          for (u32 s : f.blocks[b].succs)
            out |= liveIn[s * W + w];
          u64 v = use[b * W + w] | (out & ~def[b * W + w]);
          if (v != liveIn[b * W + w]) {
            liveIn[b * W + w] = v;
            ch = true;
          }
        }
    }
    preds.clear();
    preds.resize(nb);
    for (u32 b = 0; b < nb; b++)
      for (u32 s : f.blocks[b].succs)
        preds[s].push(b);
  }

  // --- the loop being pipelined ---
  u32 h = 0, l = 0, x = 0, p = 0, n = 0, S = 0, cnt = 0;
  Vec<MInst> body;
  Vec<Vec<Use>> uses;
  Vec<Vec<u32>> defsOf;  // per vreg (sparse: touched only) the defining nodes
  Vec<u32> touched;
  Vec<Acc> acc;
  Vec<i64> rootStep;  // per vreg: the step of a root, INT64_MIN none
  Vec<i32> rootDef;   // per vreg: the node defining a root in the loop, -1 invariant
  Vec<MDep> mdeps;
  Vec<std::pair<u32, u32>> checks;  // roots whose ranges are checked at run time
  Vec<u32> pos, stage;
  Vec<u8> piped;
  Vec<u32> unitOps[U_COUNT];  // pipelined nodes per unit in kernel order
  u32 depth[U_COUNT] = {0, 3, 0};
  // dual-operation r2p1/r2s1 (PFAM/PFSM): every FMUL(inv, x) fused with its
  // sole FADD/FSUB(y, prod) consumer, sharing one loop-invariant KR = inv
  bool dualMode = false, dualSingle = false;
  u32 dualInv = 0;
  Vec<i32> dualMul, dualAdd;
  Vec<u32> dualX, dualY, dualOps;

  Vec<u32>& defs(u32 r) { return defsOf[r - VREG0]; }

  RIVR_NOINLINE bool analyze() {
    n = body.n;
    uses.clear();
    uses.resize(n);
    acc.clear();
    acc.resize(n);
    for (u32 r : touched) {
      defsOf[r - VREG0].clear();
      rootDef[r - VREG0] = -1;
      rootStep[r - VREG0] = INT64_MIN;
    }
    touched.clear();
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      if (!allowed(m))
        return false;
      for (u32 k = 0; k < m.nd; k++) {
        u32 r = m.r[k];
        if (!isVreg(r))
          return false;
        if (!defs(r).n)
          touched.push(r);
        defs(r).push(j);
      }
    }
    // reaching definitions of the uses
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      for (u32 k = m.nd; k < (u32)m.nd + m.nu; k++) {
        u32 r = m.r[k];
        if (!isVreg(r)) {
          if (r != R0 && r != SP && r != F0)
            return false;
          continue;
        }
        Use u{k, r, -1, 0};
        for (u32 d : defs(r))
          if (d < j)
            u.def = (i32)d;
        if (u.def < 0 && defs(r).n) {
          u.def = (i32)defs(r).back();
          u.dist = 1;
        }
        uses[j].push(u);
      }
    }
    // induction pointers: the value of each word as a register at the
    // iteration's start plus a constant, through copies and additions
    struct Val {
      u32 root;
      i64 off;
      bool known;
    };
    Vec<Val> cur;
    Vec<u8> set;
    cur.resize(nv);
    set.assign(nv, 0);
    auto val = [&](u32 r) { return set[r - VREG0] ? cur[r - VREG0] : Val{r, 0, true}; };
    Vec<Val> baseVal;
    baseVal.resize(n);
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      bool ld = isLoad(m.op) && m.op != LDLX, st = isStore(m.op);
      u32 b = ld ? m.r[1] : st ? m.r[0]
                               : 0;
      baseVal[j] = Val{0, 0, false};
      if ((ld || st) && isVreg(b))
        baseVal[j] = val(b);
      if (m.nd != 1)
        continue;
      u32 d = m.r[0];
      Val v{0, 0, false};
      if (f.vregClass(d) == RC_INT) {
        if (m.op == P_MV && isVreg(m.r[1]))
          v = val(m.r[1]);
        else if (m.op == ADDI && isVreg(m.r[1])) {
          v = val(m.r[1]);
          v.off += m.imm;
        }
      }
      cur[d - VREG0] = v;
      set[d - VREG0] = 1;
    }
    for (u32 r : touched) {
      rootStep[r - VREG0] = INT64_MIN;
      Val v = val(r);
      if (defs(r).n == 1 && v.known && v.root == r) {
        rootStep[r - VREG0] = v.off;
        rootDef[r - VREG0] = (i32)defs(r)[0];
      }
    }
    auto root = [&](u32 r, i64& step, bool& ok) {
      ok = true;
      if (!defs(r).n) {
        step = 0;
        return;
      }
      step = rootStep[r - VREG0];
      ok = step != INT64_MIN;
    };
    // the accesses
    for (u32 j = 0; j < n; j++) {
      const MInst& m = body[j];
      bool ld = isLoad(m.op), st = isStore(m.op);
      if (!ld && !st)
        continue;
      Acc& a = acc[j];
      a.store = st;
      a.size = accessSize(m.op);
      a.kind = A_UNKNOWN;
      if (m.index || m.op == LDLX)
        continue;
      if (m.flags & MF_DATA) {
        a.kind = A_GLOBAL;
        a.obj = m.sym;
        a.off = m.imm;
        continue;
      }
      if (m.flags & MF_FRAME) {
        a.kind = A_SLOT;
        a.obj = m.sym;
        a.off = m.imm;
        continue;
      }
      if (!baseVal[j].known)
        continue;
      bool ok;
      root(baseVal[j].root, a.step, ok);
      if (!ok)
        continue;
      a.kind = A_ROOT;
      a.root = baseVal[j].root;
      a.off = baseVal[j].off + m.imm;
    }
    // memory dependences: the least distance of a possible overlap, or a
    // check at run time for stores and accesses at two roots
    mdeps.clear();
    checks.clear();
    for (u32 a = 0; a < n; a++)
      for (u32 b = 0; b < n; b++) {
        const Acc &x = acc[a], &y = acc[b];
        if (!x.kind || !y.kind || !(x.store || y.store) || a == b)
          continue;
        if (x.kind == A_UNKNOWN || y.kind == A_UNKNOWN)
          return false;
        auto over = [&](i64 oa, i64 ob) { return oa < ob + (i64)y.size && ob < oa + (i64)x.size; };
        i32 d = -1;
        if (x.kind == A_ROOT && y.kind == A_ROOT && x.root == y.root) {
          for (u32 k = b > a ? 0 : 1; k <= MAXS + 1 && d < 0; k++)
            if (over(x.off, y.off + x.step * (i64)k))
              d = (i32)k;
        } else if (x.kind == A_ROOT && y.kind == A_ROOT) {
          {
            bool dup = false;
            for (auto& c : checks)
              dup |= (c.first == x.root && c.second == y.root) || (c.first == y.root && c.second == x.root);
            if (!dup)
              checks.push(std::make_pair(x.root, y.root));
          }
          continue;
        } else if (x.kind == y.kind) {
          if (x.obj == y.obj && over(x.off, y.off))
            d = b > a ? 0 : 1;
        } else if (x.kind == A_ROOT || y.kind == A_ROOT) {
          const Acc& o = x.kind == A_ROOT ? y : x;
          if (o.kind == A_GLOBAL || f.slots[o.obj].taken)
            return false;
        }
        if (d >= 0)
          mdeps.push(MDep{a, b, (u32)d});
      }
    for (auto& c : checks) {
      i64 s1 = rootStep[c.first - VREG0], s2 = rootStep[c.second - VREG0];
      if (!defs(c.first).n)
        s1 = 0;
      if (!defs(c.second).n)
        s2 = 0;
      auto pow2 = [](i64 v) { u64 u = (u64)(v < 0 ? -v : v); return !(u & (u - 1)); };
      if (!pow2(s1) || !pow2(s2))
        return false;
    }
    return true;
  }

  bool multiDef(u32 r) { return isVreg(r) && defs(r).n > 1; }

  // the node popping the result of pipelined node j, and how many runs later
  RIVR_NOINLINE u32 popper(u32 j, u32& k) {
    Unit u = unitOf(body[j]);
    Vec<u32>& ops = unitOps[u];
    u32 i = 0;
    while (ops[i] != j)
      i++;
    u32 q = i + depth[u];
    k = q / ops.n;
    return ops[q % ops.n];
  }
  RIVR_NOINLINE u32 dualIdx(u32 a) {
    u32 i = 0;
    while (dualOps[i] != a)
      i++;
    return i;
  }
  RIVR_NOINLINE u32 dualAddConsumer(u32 a, u32& kM) {
    u32 q = dualIdx(a) + depth[U_MUL];
    kM = q / dualOps.n;
    return dualOps[q % dualOps.n];
  }
  RIVR_NOINLINE u32 dualPopper(u32 a, u32& kPop) {
    u32 q = dualIdx(a) + depth[U_MUL] + depth[U_ADD];
    kPop = q / dualOps.n;
    return dualOps[q % dualOps.n];
  }
  u32 dualAddOwner(u32 i) {
    u32 K = dualOps.n;
    return dualOps[(i + K * depth[U_MUL] - depth[U_MUL]) % K];
  }
  u32 dualPopOwner(u32 i) {
    u32 K = dualOps.n, d = depth[U_MUL] + depth[U_ADD];
    return dualOps[(i + K * d - d) % K];
  }
  RIVR_NOINLINE bool findDual(bool single) {
    dualMul.resize(n);
    dualAdd.resize(n);
    dualX.resize(n);
    dualY.resize(n);
    dualMul.fill(-1);
    dualAdd.fill(-1);
    dualInv = 0;
    dualSingle = single;
    u32 nm = 0, na = 0;
    for (u32 j = 0; j < n; j++) {
      Unit u = unitOf(body[j]);
      if (!u)
        continue;
      if ((bool)(body[j].imm & 1) != single)
        return false;
      nm += u == U_MUL;
      na += u == U_ADD;
    }
    if (!nm || nm != na)
      return false;
    for (u32 m = 0; m < n; m++) {
      if (unitOf(body[m]) != U_MUL)
        continue;
      u32 rm = body[m].r[0];
      if (live(x, rm) || defs(rm).n != 1)
        return false;
      i32 a = -1;
      u32 aslot = 0;
      for (u32 j = 0; j < n; j++)
        for (const Use& u : uses[j])
          if (u.reg == rm) {
            if (a >= 0 || u.dist || unitOf(body[j]) != U_ADD || dualMul[j] >= 0)
              return false;
            if (body[j].op == FSUB && u.slot != 2)
              return false;
            a = (i32)j;
            aslot = u.slot;
          }
      if (a < 0)
        return false;
      u32 invSlot = 0;
      for (u32 sl = 1; sl <= 2; sl++) {
        u32 r = body[m].r[sl];
        if (isVreg(r) && !defs(r).n && (!dualInv || dualInv == r)) {
          invSlot = sl;
          break;
        }
      }
      if (!invSlot)
        return false;
      dualInv = body[m].r[invSlot];
      dualX[m] = invSlot == 1 ? 2 : 1;
      dualY[(u32)a] = aslot == 1 ? 2 : 1;
      if (body[m].r[dualX[m]] == rm || body[(u32)a].r[dualY[(u32)a]] == rm)
        return false;
      dualMul[(u32)a] = (i32)m;
      dualAdd[m] = a;
    }
    return true;
  }

  // stages for kernel positions pos: equalities of the lifetimes, the
  // memory order; Bellman-Ford longest paths, false for a positive cycle
  RIVR_NOINLINE bool stages() {
    if (dualMode) {
      dualOps.clear();
      for (u32 j = 0; j < n; j++)
        if (dualMul[j] >= 0)
          dualOps.push(j);
      msort(dualOps, [&](u32 a, u32 b) { return pos[a] < pos[b]; });
    } else {
      for (u32 u = U_ADD; u < U_COUNT; u++) {
        unitOps[u].clear();
        for (u32 j = 0; j < n; j++)
          if (piped[j] && unitOf(body[j]) == u)
            unitOps[u].push(j);
        msort(unitOps[u], [&](u32 a, u32 b) { return pos[a] < pos[b]; });
      }
    }
    Vec<Edge> es;
    auto eq = [&](u32 from, u32 to, i32 w) { es.push(Edge{from, to, w}); es.push(Edge{to, from, -w}); };
    if (dualMode) {
      for (u32 a : dualOps) {
        u32 m = (u32)dualMul[a], kM;
        u32 qA = dualAddConsumer(a, kM);
        eq(m, a, (i32)kM);
        for (const Use& u : uses[m]) {
          if (u.slot != dualX[m] || u.def < 0)
            continue;
          u32 d = (u32)u.def;
          if (multiDef(u.reg))
            return false;
          if (dualMul[d] >= 0) {
            u32 dkM, dkP, qP = dualPopper(d, dkP);
            dualAddConsumer(d, dkM);
            if (qP == a)
              return false;
            eq(d, m, (i32)(dkP - dkM) + (pos[a] > pos[qP] ? 0 : 1) - (i32)u.dist);
          } else
            eq(d, m, (pos[a] > pos[d] ? 0 : 1) - (i32)u.dist);
        }
        for (const Use& u : uses[a]) {
          if (u.slot != dualY[a] || u.def < 0)
            continue;
          u32 d = (u32)u.def;
          if (multiDef(u.reg))
            return false;
          if (dualMul[d] >= 0) {
            u32 dkM, dkP, qP = dualPopper(d, dkP);
            dualAddConsumer(d, dkM);
            if (qP == qA)
              return false;
            eq(d, a, (i32)(dkP - dkM) + (pos[qA] > pos[qP] ? 0 : 1) - (i32)u.dist);
          } else
            eq(d, a, (pos[qA] > pos[d] ? 0 : 1) - (i32)u.dist);
        }
      }
    }
    for (u32 j = 0; j < n; j++) {
      if (dualMode && (dualMul[j] >= 0 || dualAdd[j] >= 0))
        continue;
      const MInst& m = body[j];
      for (const Use& u : uses[j]) {
        if (u.def < 0)
          continue;
        u32 d = (u32)u.def;
        if (affineBase(j, u.slot))
          continue;
        if (multiDef(u.reg)) {
          if (piped[d] || (dualMode && dualMul[d] >= 0))
            return false;
          eq(d, j, 0);
          continue;
        }
        if (dualMode && dualMul[d] >= 0) {
          u32 kM, kP, qP = dualPopper(d, kP);
          dualAddConsumer(d, kM);
          if (qP == j)
            return false;
          eq(d, j, (i32)(kP - kM) + (pos[j] > pos[qP] ? 0 : 1) - (i32)u.dist);
        } else if (piped[d]) {
          u32 k, q = popper(d, k);
          if (q == j)
            return false;
          eq(d, j, (i32)k + (pos[j] > pos[q] ? 0 : 1) - (i32)u.dist);
        } else {
          eq(d, j, (pos[j] > pos[d] ? 0 : 1) - (i32)u.dist);
        }
      }
      (void)m;
    }
    // the nodes of a register defined twice keep their order in one stage
    for (u32 r : touched) {
      if (!multiDef(r))
        continue;
      Vec<u32>& ds = defs(r);
      for (u32 k = 1; k < ds.n; k++) {
        if (pos[ds[k]] < pos[ds[k - 1]])
          return false;
        eq(ds[k - 1], ds[k], 0);
      }
      for (u32 j = 0; j < n; j++)
        for (const Use& u : uses[j])
          if (u.reg == r) {
            for (u32 d : ds)
              if ((d < j) != (pos[d] < pos[j]) && d != j)
                return false;
          }
    }
    for (const MDep& d : mdeps)
      es.push(Edge{d.from, d.to, (pos[d.to] > pos[d.from] ? 0 : 1) - (i32)d.dist});
    Vec<i64> s;
    s.assign(n, 0);
    for (u32 it = 0;; it++) {
      bool ch = false;
      for (const Edge& e : es)
        if (s[e.from] + e.w > s[e.to]) {
          s[e.to] = s[e.from] + e.w;
          ch = true;
        }
      if (!ch)
        break;
      if (it > n + 1)
        return false;
    }
    i64 lo = INT64_MAX, hi = 0;
    for (u32 j = 0; j < n; j++)
      if (s[j] < lo)
        lo = s[j];
    stage.resize(n);
    for (u32 j = 0; j < n; j++) {
      stage[j] = (u32)(s[j] - lo);
      if ((i64)stage[j] > hi)
        hi = stage[j];
    }
    S = (u32)hi + 1;
    return S <= MAXS;
  }

  // a use that is the base of an access at a root: it addresses from the
  // root's register instead
  bool affineBase(u32 j, u32 slot) {
    const MInst& m = body[j];
    return acc[j].kind == A_ROOT && slot == (isStore(m.op) ? 0u : 1u);
  }

  // the iteration whose start the root register of access j holds in run
  // r (of N), the root defined in the loop
  RIVR_NOINLINE i64 rootIter(u32 j, i64 r, i64 N, bool clampHi) {
    u32 d = (u32)rootDef[acc[j].root - VREG0];
    i64 it = r - (i64)stage[d] + (pos[d] < pos[j] ? 1 : 0);
    if (it < 0)
      it = 0;
    if (clampHi && it > N)
      it = N;
    return it;
  }

  // the runs simulated with N iterations: each use reads the definition it
  // reads in the loop, roots the iteration the displacement assumes, the
  // values live after it end as the loop's
  RIVR_NOINLINE bool simulate(i64 N) {
    Vec<i64> writer;
    writer.assign(nv, INIT);
    Vec<i64> pipe[U_COUNT];
    for (u32 u = U_ADD; u < U_COUNT; u++)
      pipe[u].assign(depth[u] ? depth[u] : 1, GARBAGE);
    u32 head[U_COUNT] = {};
    auto expect = [&](const Use& u, i64 i) -> i64 {
      if (u.def < 0)
        return INIT;
      i64 it = i - (i64)u.dist;
      return it < 0 ? INIT : it * MAXN + u.def;
    };
    Vec<u32> order;
    for (u32 j = 0; j < n; j++)
      order.push(j);
    msort(order, [&](u32 a, u32 b) { return pos[a] < pos[b]; });
    for (i64 r = 0; r < N + (i64)S - 1; r++) {
      bool drain = r >= N;
      for (u32 j : order) {
        if (dualMode && dualAdd[j] >= 0)
          continue;
        if (dualMode && dualMul[j] >= 0) {
          u32 di = dualIdx(j), m = (u32)dualMul[j], aOwn = dualAddOwner(di), pOwn = dualPopOwner(di);
          i64 im = r - (i64)stage[m], ia = r - (i64)stage[aOwn];
          bool vm = im >= 0 && im < N, va = ia >= 0 && ia < N;
          if (vm)
            for (const Use& u : uses[m])
              if (u.slot == dualX[m] && writer[u.reg - VREG0] != expect(u, im))
                return false;
          u32 qm = head[U_MUL];
          i64 mout = pipe[U_MUL][qm];
          pipe[U_MUL][qm] = vm ? im * MAXN + m : GARBAGE;
          head[U_MUL] = (qm + 1) % depth[U_MUL];
          if (va) {
            if (mout != ia * MAXN + (i64)dualMul[aOwn])
              return false;
            for (const Use& u : uses[aOwn])
              if (u.slot == dualY[aOwn] && writer[u.reg - VREG0] != expect(u, ia))
                return false;
          }
          u32 qa = head[U_ADD];
          i64 aout = pipe[U_ADD][qa];
          pipe[U_ADD][qa] = va ? ia * MAXN + aOwn : GARBAGE;
          head[U_ADD] = (qa + 1) % depth[U_ADD];
          writer[body[pOwn].r[0] - VREG0] = aout >= 0 ? aout : GARBAGE;
          continue;
        }
        i64 i = r - (i64)stage[j];
        bool valid = i >= 0 && i < N;
        if (!valid && !piped[j])
          continue;
        if (valid)
          for (const Use& u : uses[j]) {
            if (affineBase(j, u.slot)) {
              if (rootDef[acc[j].root - VREG0] < 0)
                continue;
              i64 w = writer[acc[j].root - VREG0], got = w == INIT ? 0 : w / MAXN + 1;
              if (got != rootIter(j, r, N, drain))
                return false;
              continue;
            }
            if (writer[u.reg - VREG0] != expect(u, i))
              return false;
          }
        if (piped[j]) {
          Unit un = unitOf(body[j]);
          u32 q = head[un];
          i64 out = pipe[un][q];
          pipe[un][q] = valid ? i * MAXN + j : GARBAGE;
          head[un] = (q + 1) % depth[un];
          // the popped result lands in the register of its producer
          writer[popDest(j) - VREG0] = out >= 0 ? out : GARBAGE;
          continue;
        }
        for (u32 k = 0; k < body[j].nd; k++)
          writer[body[j].r[k] - VREG0] = i * MAXN + j;
      }
    }
    // the loop's values after it
    for (u32 r : touched) {
      if (!live(x, r))
        continue;
      i64 w = writer[r - VREG0];
      if (w < 0 || w / MAXN != N - 1 || (u32)(w % MAXN) != defs(r).back() || piped[defs(r).back()] ||
          (dualMode && (dualMul[defs(r).back()] >= 0 || dualAdd[defs(r).back()] >= 0)))
        return false;
    }
    return true;
  }

  // the destination of pipelined node j: the register of the result it pops
  RIVR_NOINLINE u32 popDest(u32 j) {
    Unit u = unitOf(body[j]);
    Vec<u32>& ops = unitOps[u];
    u32 i = 0;
    while (ops[i] != j)
      i++;
    u32 src = (i + ops.n * depth[u] - depth[u]) % ops.n;
    return body[ops[src]].r[0];
  }

  // the kernel order: modulo scheduled at one node a cycle, loads two and
  // scalar FP operations three cycles before their users
  RIVR_NOINLINE bool order(bool ims) {
    pos.resize(n);
    if (!ims) {
      for (u32 j = 0; j < n; j++)
        pos[j] = j;
      return true;
    }
    Vec<SDep> ds;
    for (u32 j = 0; j < n; j++)
      for (const Use& u : uses[j]) {
        if (u.def < 0)
          continue;
        const MInst& d = body[(u32)u.def];
        i32 lat = piped[(u32)u.def] ? 1 : isLoad(d.op) ? 2
                                      : unitOf(d)      ? 3
                                                       : 1;
        if (multiDef(u.reg))
          lat = 1;
        ds.push(SDep{(u32)u.def, j, lat, u.dist});
      }
    for (const MDep& d : mdeps)
      ds.push(SDep{d.from, d.to, 1, d.dist});
    for (u32 r : touched) {
      if (!multiDef(r))
        continue;
      Vec<u32>& dd = defs(r);
      for (u32 k = 1; k < dd.n; k++)
        ds.push(SDep{dd[k - 1], dd[k], 1, 0});
    }
    Vec<u8> row;
    row.assign(n, 0);
    Vec<i64> t;
    if (!moduloSchedule(n, ds, n, [&](u32 r, u32) { return !row[r]; }, [&](u32 r, u32) { row[r] = 1; }, t))
      return false;
    for (u32 j = 0; j < n; j++)
      pos[j] = (u32)(((t[j] % (i64)n) + n) % n);
    return true;
  }

  // --- code ---
  RIVR_NOINLINE u32 newBlock() {
    f.blocks.add();
    return f.blocks.n - 1;
  }

  // node j for iteration i of run r in the copy kind (0 prologue, 1
  // kernel, 2 drain with r the drain run): pipelined ones without data push f0
  RIVR_NOINLINE void put(Vec<MInst>& out, u32 j, i64 r, u8 kind, bool valid) {
    MInst m = body[j];
    if (piped[j]) {
      m.op = (u16)(PFADD + (m.op - FADD));
      m.r[0] = popDest(j);
      if (!valid)
        m.r[1] = m.r[2] = F0;
      out.push(m);
      return;
    }
    if (acc[j].kind == A_ROOT) {
      u32 slot = isStore(m.op) ? 0 : 1;
      m.r[slot] = acc[j].root;
      i64 delta = 0;
      if (rootDef[acc[j].root - VREG0] >= 0) {
        u32 d = (u32)rootDef[acc[j].root - VREG0];
        i64 e = (pos[d] < pos[j] ? 1 : 0) - (i64)stage[d];
        if (kind == 0) {
          i64 it = r + e;
          delta = r - (i64)stage[j] - (it < 0 ? 0 : it);
        } else if (kind == 1)
          delta = -(i64)stage[j] - e;
        else {
          i64 it = r + e;
          delta = (r - (i64)stage[j]) - (it > 0 ? 0 : it);
        }
      }
      m.imm = acc[j].off + acc[j].step * delta;
    }
    out.push(m);
  }
  // run r of the prologue, the kernel or drain run r
  RIVR_NOINLINE void run(Vec<MInst>& out, i64 r, u8 kind) {
    Vec<u32> ord;
    for (u32 j = 0; j < n; j++)
      ord.push(j);
    msort(ord, [&](u32 a, u32 b) { return pos[a] < pos[b]; });
    for (u32 j : ord) {
      if (dualMode && dualAdd[j] >= 0)
        continue;
      if (dualMode && dualMul[j] >= 0) {
        u32 di = dualIdx(j), m = (u32)dualMul[j], aOwn = dualAddOwner(di), pOwn = dualPopOwner(di);
        bool vm = kind == 1 || (kind == 0 ? r >= (i64)stage[m] : r < (i64)stage[m]);
        bool va = kind == 1 || (kind == 0 ? r >= (i64)stage[aOwn] : r < (i64)stage[aOwn]);
        MInst mi = mR(body[aOwn].op == FADD ? PFAM : PFSM, body[pOwn].r[0],
                      va ? body[aOwn].r[dualY[aOwn]] : F0, vm ? body[m].r[dualX[m]] : F0);
        mi.imm = dualSingle;
        out.push(mi);
        continue;
      }
      bool valid = kind == 1 || (kind == 0 ? r >= (i64)stage[j] : r < (i64)stage[j]);
      if (!valid && !piped[j])
        continue;
      put(out, j, r, kind, valid);
    }
  }

  RIVR_NOINLINE void generate() {
    MInst bla = f.blocks[h].insts[(u32)lastReal(f.blocks[h].insts, (u32)lastReal(f.blocks[h].insts, f.blocks[h].insts.n))];
    MInst prime;
    u32 o = newBlock(), pro = newBlock(), kb = newBlock(), dr = newBlock();
    // the preheader: the original loop for N < S or overlapping ranges
    {
      Vec<MInst>& pi = f.blocks[p].insts;
      i32 pj = lastReal(pi, pi.n), pb = lastReal(pi, (u32)pj);
      prime = pi[(u32)pb];
      MInst line = pi[(u32)pj];
      pi.erase((u32)pj);
      pi.erase((u32)pb);
      MInst& c = pushP(pi, CMPBR);
      c.line = line.line;
      c.file = line.file;
      c.nu = 1;
      c.r[0] = cnt;
      c.imm = (i64)S - 1;
      c.aux = CK_SUBS | 1u << 4;
      c.sym = o;
      MInst& j = pushP(pi, P_J);
      j.sym = pro;
      Vec<u32>& ps = f.blocks[p].succs;
      for (u32& s : ps)
        if (s == h)
          s = o;
    }
    u32 pass = pro;
    for (u32 k = checks.n; k-- > 0;)
      pass = check(checks[k].first, checks[k].second, o, pass);
    f.blocks[p].insts.back().sym = pass;
    f.blocks[p].succs.push(pass);
    {
      MBlock& ob = f.blocks[o];
      ob.insts.push(prime);
      MInst& j = pushP(ob.insts, P_J);
      j.sym = h;
      ob.succs.push(h);
    }
    u32 cnt2 = f.newVreg(RC_INT), step2 = f.newVreg(RC_INT);
    {
      Vec<MInst> out;
      if (dualMode) {
        MInst& kr = pushP(out, P_KR);
        kr.nu = 1;
        kr.r[0] = dualInv;
        kr.imm = dualSingle;
      }
      for (u32 r = 0; r + 1 < S; r++)
        run(out, r, 0);
      pushI(out, ADDI, cnt2, cnt, -((i64)S - 1));
      MInst& li = pushI(out, LI, step2, 0, -1);
      li.nu = 0;
      pushR(out, BLAP, cnt2, step2, cnt2);
      MInst& j = pushP(out, P_J);
      j.sym = kb;
      f.blocks[pro].insts = std::move(out);
      f.blocks[pro].succs.push(kb);
    }
    {
      Vec<MInst> out;
      run(out, 0, 1);
      MInst& b = pushR(out, BLA, cnt2, step2, cnt2);
      b.sym = kb;
      b.line = bla.line;
      b.file = bla.file;
      MInst& j = pushP(out, P_J);
      j.sym = dr;
      f.blocks[kb].insts = std::move(out);
      f.blocks[kb].succs.push(kb);
      f.blocks[kb].succs.push(dr);
    }
    {
      Vec<MInst> out;
      for (u32 r = 0; r + 1 < S; r++)
        run(out, r, 2);
      MInst& j = pushP(out, P_J);
      j.sym = x;
      f.blocks[dr].insts = std::move(out);
      f.blocks[dr].succs.push(x);
    }
  }

  // the bytes root r accesses: [lo, hi) relative to its start in iteration 0, before the extension by the count
  RIVR_NOINLINE void range(u32 r, i64& lo, i64& hi) {
    lo = INT64_MAX;
    hi = INT64_MIN;
    for (u32 j = 0; j < n; j++) {
      if (acc[j].kind != A_ROOT || acc[j].root != r)
        continue;
      if (acc[j].off < lo)
        lo = acc[j].off;
      if (acc[j].off + (i64)acc[j].size > hi)
        hi = acc[j].off + (i64)acc[j].size;
    }
  }
  // blocks going on to pass when the ranges of roots a and b over all N
  // iterations do not overlap, else to the original loop o: the first
  RIVR_NOINLINE u32 check(u32 a, u32 b, u32 o, u32 pass) {
    u32 g1 = newBlock(), g2 = newBlock();
    u32 rs[] = {a, b}, lo[sizeof rs / sizeof *rs], hi[sizeof rs / sizeof *rs];
    Vec<MInst> out;
    for (u32 k = 0; k < countof(rs); k++) {
      i64 l, hgh, st = defs(rs[k]).n ? rootStep[rs[k] - VREG0] : 0;
      range(rs[k], l, hgh);
      lo[k] = rs[k];
      if (l) {
        lo[k] = f.newVreg(RC_INT);
        pushI(out, ADDI, lo[k], rs[k], l);
      }
      hi[k] = f.newVreg(RC_INT);
      pushI(out, ADDI, hi[k], rs[k], hgh);
      if (!st)
        continue;
      u32 sh = 0;
      while ((1ll << sh) < (st < 0 ? -st : st))
        sh++;
      u32 e = f.newVreg(RC_INT);
      out.push(sh ? mI(SHLI, e, cnt, sh) : mI(P_MV, e, cnt, 0));
      u32 t = f.newVreg(RC_INT);
      if (st > 0) {
        pushR(out, ADDU, t, hi[k], e);
        hi[k] = t;
      } else {
        pushR(out, SUBU, t, lo[k], e);
        lo[k] = t;
      }
    }
    // disjoint: hi0 <= lo1 or hi1 <= lo0, unsigned
    MInst c = mP(CMPBR);
    c.nu = 2;
    c.r[0] = hi[0];
    c.r[1] = lo[1];
    c.aux = CK_SUBUR | 1u << 4;
    c.sym = pass;
    out.push(c);
    MInst j = mP(P_J);
    j.sym = g2;
    out.push(j);
    f.blocks[g1].insts = std::move(out);
    f.blocks[g1].succs.push(pass);
    f.blocks[g1].succs.push(g2);
    Vec<MInst> o2;
    c.r[0] = hi[1];
    c.r[1] = lo[0];
    o2.push(c);
    j.sym = o;
    o2.push(j);
    f.blocks[g2].insts = std::move(o2);
    f.blocks[g2].succs.push(pass);
    f.blocks[g2].succs.push(o);
    return g1;
  }

  RIVR_NOINLINE bool loop(u32 hb) {
    h = hb;
    {
      Vec<MInst>& hi = f.blocks[h].insts;
      i32 kj = lastReal(hi, hi.n), kb = kj >= 0 ? lastReal(hi, (u32)kj) : -1;
      if (kb < 0 || hi[(u32)kj].op != P_J || hi[(u32)kb].op != BLA)
        return false;
      x = hi[(u32)kj].sym;
      l = hi[(u32)kb].sym;
      cnt = hi[(u32)kb].r[0];
      if (x == h || x == l)
        return false;
      body.clear();
      for (u32 k = 0; k < (u32)kb; k++) {
        if (hi[k].flags & MF_DBG)
          continue;
        const MInst& m = hi[k];
        if ((m.aux & AUX_UPD) && !(m.aux & AUX_UREG) && (isLoad(m.op) || isStore(m.op))) {
          if (isLoad(m.op)) {
            pushI(body, ADDI, m.r[1], m.r[2], m.imm);
            pushI(body, m.op, m.r[0], m.r[1], 0);
          } else {
            pushI(body, ADDI, m.r[0], m.r[1], m.imm);
            pushS(body, m.op, m.r[0], m.r[2], 0);
          }
          continue;
        }
        body.push(m);
      }
    }
    if (l != h) {
      Vec<MInst>& li = f.blocks[l].insts;
      i32 lj = lastReal(li, li.n);
      if (lj < 0 || li[(u32)lj].op != P_J || li[(u32)lj].sym != h || preds[l].n != 1 || preds[l][0] != h)
        return false;
      for (u32 k = 0; k < (u32)lj; k++) {
        if (li[k].flags & MF_DBG)
          continue;
        if (li[k].op != P_MV && li[k].op != P_FMV)
          return false;
        body.push(li[k]);
      }
    }
    p = NONE;
    for (u32 q : preds[h]) {
      if (q == l || q == h)
        continue;
      if (p != NONE)
        return false;
      p = q;
    }
    if (p == NONE)
      return false;
    {
      Vec<MInst>& pi = f.blocks[p].insts;
      i32 pj = lastReal(pi, pi.n), pb = pj >= 0 ? lastReal(pi, (u32)pj) : -1;
      if (pb < 0 || pi[(u32)pj].op != P_J || pi[(u32)pj].sym != h || pi[(u32)pb].op != BLAP || pi[(u32)pb].r[0] != cnt)
        return false;
    }
    if (body.n < 2 || body.n > MAXN || !analyze())
      return false;
    // the units: the multiplier's operations of one source precision
    bool hasA = false, hasM = false, single = false, mixed = false;
    for (u32 j = 0; j < n; j++) {
      Unit u = unitOf(body[j]);
      if (u == U_ADD)
        hasA = true;
      if (u != U_MUL)
        continue;
      if (hasM && single != (bool)(body[j].imm & 1))
        mixed = true;
      hasM = true;
      single = body[j].imm & 1;
    }
    if (mixed)
      hasM = false;
    depth[U_MUL] = single ? 3 : 2;
    piped.assign(n, 0);
    // try dual-operation r2p1/r2s1 fusion first (half the FP instructions)
    if (hasA && hasM && findDual(single)) {
      dualMode = true;
      for (u32 ims = 2; ims-- > 0;) {
        if (!order(ims) || !stages())
          continue;
        bool ok = true;
        for (i64 N : {(i64)S, (i64)S + 1, 2 * (i64)S + 3})
          ok = ok && simulate(N);
        if (!ok)
          continue;
        generate();
        dualMode = false;
        return true;
      }
      dualMode = false;
    }
    u32 masks[3], nm = 0;
    if (hasA && hasM)
      masks[nm++] = 3;
    if (hasM)
      masks[nm++] = 2;
    if (hasA)
      masks[nm++] = 1;
    for (u32 c = 0; c < nm; c++)
      for (u32 ims = 2; ims-- > 0;) {
        for (u32 j = 0; j < n; j++) {
          Unit u = unitOf(body[j]);
          piped[j] = u && (masks[c] >> (u - 1) & 1);
        }
        if (!order(ims) || !stages())
          continue;
        bool ok = true;
        for (i64 N : {(i64)S, (i64)S + 1, 2 * (i64)S + 3})
          ok = ok && simulate(N);
        if (!ok)
          continue;
        generate();
        return true;
      }
    return false;
  }

  RIVR_NOINLINE void run() {
    u32 nb = f.blocks.n;
    bool any = false;
    for (u32 b = 0; b < nb; b++)
      for (const MInst& m : f.blocks[b].insts)
        any |= m.op == BLA;
    if (!any)
      return;
    liveness();
    defsOf.resize(nv);
    rootStep.resize(nv);
    rootDef.assign(nv, -1);
    for (u32 b = 0; b < nb; b++)
      loop(b);
  }
};

}  // namespace

void pipelineLoops(MFunc& f, I860& T) {
  Pipeliner(f, T).run();
}

}  // namespace i860
