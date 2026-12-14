// rivr - machine CFG, dominators, natural loops and backward liveness
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/frame.h"
#include "codegen/target.h"

Target::Target() = default;
Target::~Target() = default;

template <class T>
static inline void trimVec(Vec<T>& v, u32 maxBytes = 16384) {
  if ((size_t)v.cap * sizeof(T) > maxBytes)
    v.reset();
}

void blockPreds(const MFunc& f, Vec<Vec<u32>>& preds) {
  preds.clear();
  preds.resize(f.blocks.n);
  for (u32 b = 0; b < f.blocks.n; b++)
    for (u32 s : f.blocks[b].succs)
      preds[s].push(b);
}

// Lengauer, Tarjan: "A Fast Algorithm for Finding Dominators in a Flowgraph"
// (ACM TOPLAS, 1979)
void blockDominators(const MFunc& f, Vec<i32>& idom, Vec<i32>* place) {
  u32 n = f.blocks.n;
  idom.resize(n);
  if (!n) {
    if (place)
      place->clear();
    return;
  }
  memset(idom.p, -1, (size_t)n * sizeof(i32));
  idom[0] = 0;
  static Vec<u32> dfnum, vertex, parent, predHead, predSrc, predNext, order;
  struct Frame {
    u32 b, next;
  };
  static Vec<Frame> stack;
  dfnum.resize(n);
  memset(dfnum.p, 0, (size_t)n * sizeof(u32));
  vertex.resize(n + 1);
  parent.resize(n + 1);
  predHead.resize(n + 1);
  predSrc.clear();
  predNext.clear();
  predSrc.push(0);
  predNext.push(0);
  if (place)
    order.clear();
  u32* dfnumP = dfnum.p;
  u32* vertexP = vertex.p;
  u32* parentP = parent.p;
  u32* predHeadP = predHead.p;
  u32 N = 1;
  dfnumP[0] = 1;
  vertexP[1] = 0;
  parentP[1] = 0;
  predHeadP[1] = 0;
  stack.clear();
  stack.reserve(n);
  stack.push(Frame{0, 0});
  while (stack.n) {
    Frame& top = stack.back();
    u32 b = top.b;
    const Vec<u32>& succs = f.blocks[b].succs;
    if (top.next < succs.n) {
      u32 s = succs[top.next++];
      u32 sd = dfnumP[s];
      if (!sd) {
        sd = ++N;
        dfnumP[s] = sd;
        vertexP[sd] = s;
        parentP[sd] = dfnumP[b];
        predHeadP[sd] = 0;
        stack.push(Frame{s, 0});
      }
      if (s != b) {
        u32 e = predSrc.n;
        predSrc.push(dfnumP[b]);
        predNext.push(predHeadP[sd]);
        predHeadP[sd] = e;
      }
      continue;
    }
    if (place)
      order.push(b);
    stack.pop();
  }
  if (place) {
    place->resize(n);
    memset(place->p, -1, (size_t)n * sizeof(i32));
    for (u32 k = 0; k < order.n; k++)
      (*place)[order[k]] = (i32)(order.n - 1 - k);
  }
  if (N <= 1)
    return;
  static Vec<u32> semi, ancestor, label, size, child, dom, bHead, bNext, path;
  u32 cap = N + 1;
  semi.resize(cap);
  ancestor.resize(cap);
  label.resize(cap);
  size.resize(cap);
  child.resize(cap);
  dom.resize(cap);
  bHead.resize(cap);
  bNext.resize(cap);
  u32 *semiP = semi.p, *ancP = ancestor.p, *labelP = label.p;
  u32 *sizeP = size.p, *childP = child.p, *domP = dom.p;
  u32 *bHeadP = bHead.p, *bNextP = bNext.p;
  u32 *predSrcP = predSrc.p, *predNextP = predNext.p;
  semiP[0] = ancP[0] = labelP[0] = sizeP[0] = childP[0] = bHeadP[0] = 0;
  for (u32 i = 1; i <= N; i++) {
    semiP[i] = i;
    ancP[i] = 0;
    labelP[i] = i;
    sizeP[i] = 1;
    childP[i] = 0;
    bHeadP[i] = 0;
  }
  auto compress = [&](u32 v) {
    path.clear();
    for (u32 u = v; ancP[ancP[u]]; u = ancP[u])
      path.push(u);
    for (u32 k = path.n; k-- > 0;) {
      u32 u = path[k], a = ancP[u];
      if (semiP[labelP[a]] < semiP[labelP[u]])
        labelP[u] = labelP[a];
      ancP[u] = ancP[a];
    }
  };
  auto eval = [&](u32 v) -> u32 {
    if (!ancP[v])
      return labelP[v];
    compress(v);
    return semiP[labelP[ancP[v]]] >= semiP[labelP[v]] ? labelP[v] : labelP[ancP[v]];
  };
  auto link = [&](u32 v, u32 w) {
    u32 s = w;
    while (semiP[labelP[w]] < semiP[labelP[childP[s]]]) {
      if (sizeP[s] + sizeP[childP[childP[s]]] >= 2 * sizeP[childP[s]]) {
        ancP[childP[s]] = s;
        childP[s] = childP[childP[s]];
      } else {
        sizeP[childP[s]] = sizeP[s];
        s = ancP[s] = childP[s];
      }
    }
    labelP[s] = labelP[w];
    sizeP[v] += sizeP[w];
    if (sizeP[v] < 2 * sizeP[w])
      std::swap(s, childP[v]);
    while (s) {
      ancP[s] = v;
      s = childP[s];
    }
  };
  for (u32 w = N; w >= 2; w--) {
    for (u32 e = predHeadP[w]; e; e = predNextP[e]) {
      u32 u = eval(predSrcP[e]);
      if (semiP[u] < semiP[w])
        semiP[w] = semiP[u];
    }
    u32 sw = semiP[w];
    bNextP[w] = bHeadP[sw];
    bHeadP[sw] = w;
    u32 p = parentP[w];
    link(p, w);
    for (u32 v = bHeadP[p]; v; v = bNextP[v]) {
      u32 u = eval(v);
      domP[v] = semiP[u] < semiP[v] ? u : p;
    }
    bHeadP[p] = 0;
  }
  domP[1] = 1;
  i32* idomP = idom.p;
  for (u32 w = 2; w <= N; w++) {
    if (domP[w] != semiP[w])
      domP[w] = domP[domP[w]];
    idomP[vertexP[w]] = (i32)vertexP[domP[w]];
  }
  trimVec(dfnum);
  trimVec(vertex);
  trimVec(parent);
  trimVec(predHead);
  trimVec(predSrc);
  trimVec(predNext);
  trimVec(order);
  trimVec(stack);
  trimVec(semi);
  trimVec(ancestor);
  trimVec(label);
  trimVec(size);
  trimVec(child);
  trimVec(dom);
  trimVec(bHead);
  trimVec(bNext);
  trimVec(path);
}

bool blockDominates(const Vec<i32>& idom, u32 a, u32 b) {
  if (idom[b] < 0)
    return false;
  for (;;) {
    if (a == b)
      return true;
    if (!b)
      return false;
    b = (u32)idom[b];
  }
}

void blockDomTour(const Vec<i32>& idom, Vec<u32>& domIn, Vec<u32>& domOut) {
  u32 nb = idom.n;
  domIn.resize(nb);
  domOut.resize(nb);
  if (!nb)
    return;
  memset(domIn.p, 0, (size_t)nb * sizeof(u32));
  memset(domOut.p, 0, (size_t)nb * sizeof(u32));
  if (idom[0] < 0)
    return;
  static Vec<u32> firstChild, nextSib, stack;
  firstChild.resize(nb);
  nextSib.resize(nb);
  firstChild.fill(nb);
  u32 *fc = firstChild.p, *ns = nextSib.p;
  const i32* id = idom.p;
  for (u32 b = 1; b < nb; b++) {
    i32 p = id[b];
    if (p >= 0 && (u32)p != b) {
      ns[b] = fc[(u32)p];
      fc[(u32)p] = b;
    }
  }
  u32 *inP = domIn.p, *outP = domOut.p;
  stack.clear();
  stack.reserve(nb);
  stack.push(0);
  u32 timer = 0;
  inP[0] = ++timer;
  while (stack.n) {
    u32 u = stack.back();
    u32 c = fc[u];
    if (c != nb) {
      fc[u] = ns[c];
      inP[c] = ++timer;
      stack.push(c);
    } else {
      outP[u] = timer;
      stack.pop();
    }
  }
  trimVec(firstChild);
  trimVec(nextSib);
  trimVec(stack);
}

void naturalLoops(const Vec<i32>& idom, const Vec<Vec<u32>>& preds, Vec<Vec<u32>>& loops) {
  u32 nb = preds.n;
  static Vec<u32> domIn, domOut, mark, work;
  blockDomTour(idom, domIn, domOut);
  mark.resize(nb);
  mark.fill(nb);
  work.clear();
  for (u32 h = 0; h < nb; h++) {
    for (u32 p : preds[h])
      if (blockDominates(domIn, domOut, h, p))
        work.push(p);
    if (!work.n)
      continue;
    Vec<u32>& body = loops.add();
    body.push(h);
    mark[h] = h;
    while (work.n) {
      u32 b = work.back();
      work.pop();
      if (mark[b] == h)
        continue;
      mark[b] = h;
      body.push(b);
      for (u32 p : preds[b])
        if (mark[p] != h && idom[p] >= 0)
          work.push(p);
    }
  }
  trimVec(domIn);
  trimVec(domOut);
  trimVec(mark);
  trimVec(work);
}

bool hasBackEdge(const MFunc& f) {
  u32 nb = f.blocks.n;
  if (!nb)
    return false;
  static Vec<u8> state;
  static Vec<std::pair<u32, u32>> st;
  state.resize(nb);
  memset(state.p, 0, nb);
  st.clear();
  st.push(std::make_pair(0u, 0u));
  state[0] = 1;
  while (st.n) {
    auto& top = st.back();
    const MBlock& mb = f.blocks[top.first];
    if (top.second < mb.succs.n) {
      u32 s = mb.succs[top.second++];
      if (state[s] == 1) {
        trimVec(state);
        trimVec(st);
        return true;
      }
      if (!state[s]) {
        state[s] = 1;
        st.push(std::make_pair(s, 0u));
      }
    } else {
      state[top.first] = 2;
      st.pop();
    }
  }
  trimVec(state);
  trimVec(st);
  return false;
}

void naturalLoops(const MFunc& f, const Vec<i32>& idom, Vec<Vec<u32>>& loops,
                  const Vec<u32>* domInIn, const Vec<u32>* domOutIn) {
  u32 nb = f.blocks.n;
  if (!nb)
    return;
  static Vec<u32> domInBuf, domOutBuf, predOff, predData, fill, mark, work;
  const Vec<u32>* domInP = domInIn;
  const Vec<u32>* domOutP = domOutIn;
  if (!domInP || !domOutP) {
    blockDomTour(idom, domInBuf, domOutBuf);
    domInP = &domInBuf;
    domOutP = &domOutBuf;
  }
  const Vec<u32>& domIn = *domInP;
  const Vec<u32>& domOut = *domOutP;
  bool any = false;
  for (u32 p = 0; p < nb && !any; p++)
    if (idom[p] >= 0)
      for (u32 h : f.blocks[p].succs)
        if (blockDominates(domIn, domOut, h, p)) {
          any = true;
          break;
        }
  if (!any) {
    trimVec(domInBuf);
    trimVec(domOutBuf);
    return;
  }
  predOff.resize(nb + 1);
  predOff.fill(0);
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs)
      predOff[s + 1]++;
  for (u32 b = 0; b < nb; b++)
    predOff[b + 1] += predOff[b];
  predData.resize(predOff[nb]);
  fill.resize(nb);
  for (u32 b = 0; b < nb; b++)
    fill[b] = predOff[b];
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs)
      predData[fill[s]++] = b;
  mark.resize(nb);
  mark.fill(nb);
  work.clear();
  for (u32 h = 0; h < nb; h++) {
    for (u32 k = predOff[h]; k < predOff[h + 1]; k++) {
      u32 p = predData[k];
      if (blockDominates(domIn, domOut, h, p))
        work.push(p);
    }
    if (!work.n)
      continue;
    Vec<u32>& body = loops.add();
    body.push(h);
    mark[h] = h;
    while (work.n) {
      u32 b = work.back();
      work.pop();
      if (mark[b] == h)
        continue;
      mark[b] = h;
      body.push(b);
      for (u32 k = predOff[b]; k < predOff[b + 1]; k++) {
        u32 p = predData[k];
        if (mark[p] != h && idom[p] >= 0)
          work.push(p);
      }
    }
  }
  trimVec(domInBuf);
  trimVec(domOutBuf);
  trimVec(predOff);
  trimVec(predData);
  trimVec(fill);
  trimVec(mark);
  trimVec(work);
}

void loopDepth(const MFunc& f, Vec<u32>& depth) {
  u32 nb = f.blocks.n;
  depth.resize(nb);
  depth.fill(0);
  if (!nb)
    return;
  // iterative DFS; an edge to a block on the stack enters a loop header
  const u32 NONE = UINT32_MAX;
  static Vec<u8> state;  // 0 new, 1 on stack, 2 done
  static Vec<std::pair<u32, u32>> st;
  static Vec<u32> head, next, tail;
  state.resize(nb);
  state.fill(0);
  head.resize(nb);
  head.fill(NONE);
  next.clear();
  tail.clear();
  st.clear();
  st.push(std::make_pair(0u, 0u));
  state[0] = 1;
  while (st.n) {
    auto& top = st.back();
    const MBlock& mb = f.blocks[top.first];
    if (top.second < mb.succs.n) {
      u32 s = mb.succs[top.second++];
      if (state[s] == 1) {
        tail.push(top.first);
        next.push(head[s]);
        head[s] = tail.n - 1;
      } else if (!state[s]) {
        state[s] = 1;
        st.push(std::make_pair(s, 0u));
      }
    } else {
      state[top.first] = 2;
      st.pop();
    }
  }
  if (!tail.n) {
    trimVec(state);
    trimVec(st);
    trimVec(head);
    trimVec(next);
    trimVec(tail);
    return;
  }
  static Vec<u32> predOff, predData, fill, mark, work;
  predOff.resize(nb + 1);
  predOff.fill(0);
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs)
      predOff[s + 1]++;
  for (u32 b = 0; b < nb; b++)
    predOff[b + 1] += predOff[b];
  predData.resize(predOff[nb]);
  fill.resize(nb);
  for (u32 b = 0; b < nb; b++)
    fill[b] = predOff[b];
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs)
      predData[fill[s]++] = b;
  // the loop of header h: blocks reaching a tail backwards without passing h
  mark.resize(nb);
  mark.fill(NONE);
  for (u32 h = 0; h < nb; h++) {
    if (head[h] == NONE)
      continue;
    mark[h] = h;
    depth[h]++;
    work.clear();
    for (u32 e = head[h]; e != NONE; e = next[e])
      work.push(tail[e]);
    while (work.n) {
      u32 b = work.back();
      work.pop();
      if (mark[b] == h)
        continue;
      mark[b] = h;
      depth[b]++;
      for (u32 k = predOff[b]; k < predOff[b + 1]; k++) {
        u32 p = predData[k];
        if (mark[p] != h)
          work.push(p);
      }
    }
  }
  trimVec(state);
  trimVec(st);
  trimVec(head);
  trimVec(next);
  trimVec(tail);
  trimVec(predOff);
  trimVec(predData);
  trimVec(fill);
  trimVec(mark);
  trimVec(work);
}

void solveLiveness(const MFunc& f, u32 W, const Vec<u64>& gen, const Vec<u64>& kill, Vec<u64>& liveIn, Vec<u64>* liveOut) {
  u32 nb = f.blocks.n;
  liveIn.resize(nb * W);
  liveIn.fill(0);
  if (liveOut) {
    liveOut->resize(nb * W);
    liveOut->fill(0);
  }
  if (!W || !nb)
    return;
  static Vec<u32> predOff, predData, fill;
  predOff.resize(nb + 1);
  predOff.fill(0);
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs)
      predOff[s + 1]++;
  for (u32 b = 0; b < nb; b++)
    predOff[b + 1] += predOff[b];
  predData.resize(predOff[nb]);
  fill.resize(nb);
  memcpy(fill.p, predOff.p, (size_t)nb * sizeof(u32));
  for (u32 b = 0; b < nb; b++)
    for (u32 s : f.blocks[b].succs)
      predData[fill[s]++] = b;
  u32 dw = (nb + 63) / 64;
  static Vec<u64> dirty;
  dirty.resize(dw);
  dirty.fill(~0ull);
  if (nb & 63)
    dirty[dw - 1] = (1ull << (nb & 63)) - 1;
  u64* inBase = liveIn.p;
  u64* outBase = liveOut ? liveOut->p : nullptr;
  for (bool any = true; any;) {
    any = false;
    for (u32 b = nb; b-- > 0;) {
      if (!dirty[b >> 6]) {
        b &= ~63u;
        continue;
      }
      if (!(dirty[b >> 6] >> (b & 63) & 1))
        continue;
      dirty[b >> 6] &= ~(1ull << (b & 63));
      const u64 *g = gen.p + b * W, *k = kill.p + b * W;
      u64* in = inBase + b * W;
      const Vec<u32>& succs = f.blocks[b].succs;
      u32 ns = succs.n;
      bool changed = false;
      if (ns == 0) {
        for (u32 w = 0; w < W; w++) {
          u64 v = g[w];
          if (v != in[w]) {
            in[w] = v;
            changed = true;
          }
        }
      } else if (ns == 1) {
        const u64* s0 = inBase + succs[0] * W;
        if (outBase) {
          u64* out = outBase + b * W;
          for (u32 w = 0; w < W; w++) {
            u64 o = s0[w];
            out[w] = o;
            u64 v = g[w] | (o & ~k[w]);
            if (v != in[w]) {
              in[w] = v;
              changed = true;
            }
          }
        } else {
          for (u32 w = 0; w < W; w++) {
            u64 v = g[w] | (s0[w] & ~k[w]);
            if (v != in[w]) {
              in[w] = v;
              changed = true;
            }
          }
        }
      } else if (ns == 2) {
        const u64 *s0 = inBase + succs[0] * W, *s1 = inBase + succs[1] * W;
        if (outBase) {
          u64* out = outBase + b * W;
          for (u32 w = 0; w < W; w++) {
            u64 o = s0[w] | s1[w];
            out[w] = o;
            u64 v = g[w] | (o & ~k[w]);
            if (v != in[w]) {
              in[w] = v;
              changed = true;
            }
          }
        } else {
          for (u32 w = 0; w < W; w++) {
            u64 v = g[w] | ((s0[w] | s1[w]) & ~k[w]);
            if (v != in[w]) {
              in[w] = v;
              changed = true;
            }
          }
        }
      } else if (outBase) {
        u64* out = outBase + b * W;
        for (u32 j = 0; j < ns; j++) {
          const u64* sj = inBase + succs[j] * W;
          for (u32 w = 0; w < W; w++)
            out[w] |= sj[w];
        }
        for (u32 w = 0; w < W; w++) {
          u64 v = g[w] | (out[w] & ~k[w]);
          if (v != in[w]) {
            in[w] = v;
            changed = true;
          }
        }
      } else {
        for (u32 w = 0; w < W; w++) {
          u64 o = 0;
          for (u32 j = 0; j < ns; j++)
            o |= inBase[succs[j] * W + w];
          u64 v = g[w] | (o & ~k[w]);
          if (v != in[w]) {
            in[w] = v;
            changed = true;
          }
        }
      }
      if (changed)
        for (u32 e = predOff[b], ee = predOff[b + 1]; e < ee; e++) {
          u32 p = predData[e];
          dirty[p >> 6] |= 1ull << (p & 63);
          if (p >= b)
            any = true;
        }
    }
  }
  trimVec(predOff);
  trimVec(predData);
  trimVec(fill);
  trimVec(dirty);
}

void vregLiveness(MFunc& f, Target& T, Vec<u64>& liveIn, Vec<u64>* liveOut) {
  u32 nb = f.blocks.n, nv = f.nvregs - VREG0, W = (nv + 63) / 64;
  Vec<u64> gen, kill;
  gen.resize(nb * W);
  gen.fill(0);
  kill.resize(nb * W);
  kill.fill(0);
  Vec<u32> uses, defs;
  bool clob = false;
  for (u32 b = 0; b < nb; b++) {
    u64 *g = gen.p + b * W, *k = kill.p + b * W;
    for (MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      uses.clear();
      defs.clear();
      instOperands(T, f, m, uses, defs, clob);
      for (u32 u : uses)
        if (isVreg(u)) {
          u32 x = u - VREG0;
          if (!(k[x >> 6] >> (x & 63) & 1))
            g[x >> 6] |= 1ull << (x & 63);
        }
      for (u32 d : defs)
        if (isVreg(d)) {
          u32 x = d - VREG0;
          k[x >> 6] |= 1ull << (x & 63);
        }
    }
  }
  solveLiveness(f, W, gen, kill, liveIn, liveOut);
}

u32 savePoint(const MFunc& f, const Vec<i32>& idom, const Vec<u8>& need, const Vec<u32>* domIn, const Vec<u32>* domOut) {
  u32 n = f.blocks.n;
  i32 s = -1;
  for (u32 b = 0; b < n; b++) {
    if (!need[b] || idom[b] < 0)
      continue;
    if (s < 0) {
      s = (i32)b;
      continue;
    }
    // the nearest common dominator of s and b
    u32 x = (u32)s;
    while (domIn ? !blockDominates(*domIn, *domOut, x, b) : !blockDominates(idom, x, b))
      x = (u32)idom[x];
    s = (i32)x;
  }
  // up the dominators to one whose region is closed: everything it
  // reaches it dominates, and it reaches not itself (no loop)
  if (s <= 0)
    return 0;
  Vec<u32> chain;
  for (i32 x = s; x > 0; x = idom[(u32)x])
    chain.push((u32)x);
  chain.push(0);
  for (u32 i = 0, j = chain.n - 1; i < j; i++, j--)
    std::swap(chain[i], chain[j]);
  // deepest chain node dominating each reachable block
  Vec<i32> anc;
  anc.resize(n);
  anc.fill(-1);
  for (u32 j = 0; j < chain.n; j++)
    anc[chain[j]] = (i32)j;
  Vec<u32> path;
  for (u32 u = 0; u < n; u++) {
    if (idom[u] < 0 || anc[u] >= 0)
      continue;
    path.clear();
    u32 x = u;
    while (anc[x] < 0) {
      path.push(x);
      x = (u32)idom[x];
    }
    i32 a = anc[x];
    for (u32 y : path)
      anc[y] = a;
  }
  // an edge u -> v forbids every chain[j] (j <= anc[u]) not strictly dominating v
  Vec<i32> diff;
  diff.resize(chain.n + 1);
  for (u32 u = 0; u < n; u++) {
    if (idom[u] < 0 || anc[u] <= 0)
      continue;
    u32 du = (u32)anc[u];
    for (u32 v : f.blocks[u].succs) {
      u32 dv = (u32)anc[v];
      u32 lo = v == chain[dv] ? dv : dv + 1;
      if (lo <= du) {
        diff[lo]++;
        diff[du + 1]--;
      }
    }
  }
  i32 bad = 0;
  u32 best = 0;
  for (u32 j = 0; j < chain.n; j++) {
    bad += diff[j];
    if (j > 0 && !bad)
      best = chain[j];
  }
  return best;
}

void frameNeed(MFunc& f, Target& T, const RegSet& regs, Vec<u8>& need, bool stopOnEntry) {
  need.resize(f.blocks.n);
  need.fill(0);
  static Vec<u32> uses, defs;
  auto has = [&](u32 r) {
    if (regs.has(r))
      return true;
    if (r < NPHYS)
      for (u32 a : T.ri.alias[r])
        if (regs.has(a))
          return true;
    return false;
  };
  for (u32 b = 0; b < f.blocks.n; b++) {
    for (const MInst& m : f.blocks[b].insts) {
      if (m.flags & MF_DBG)
        continue;
      if ((m.flags & (MF_FRAME | MF_INARG)) || T.writesRA(m)) {
        need[b] = 1;
        break;
      }
      bool clob = false;
      uses.clear();
      defs.clear();
      instOperands(T, f, m, uses, defs, clob);
      bool n = clob;
      if (!n)
        for (u32 r : uses)
          if (has(r)) {
            n = true;
            break;
          }
      if (!n)
        for (u32 r : defs)
          if (has(r)) {
            n = true;
            break;
          }
      if (n) {
        need[b] = 1;
        break;
      }
    }
    if (stopOnEntry && !b && need[0])
      return;
  }
}

void patchFrame(MFunc& f, i64 inargOff, u32 keepFlags) {
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_FRAME)
        m.imm += f.slots[m.sym].offset;
      else if (m.flags & MF_INARG)
        m.imm += inargOff;
      m.flags &= keepFlags;
    }
}

void insertFrame(MFunc& f, const Vec<MInst>& pro, const Vec<MInst>& epi, u16 retOp, u16 tailOp, const Vec<u8>& need) {
  Vec<i32> idom;
  Vec<u32> domIn, domOut;
  blockDominators(f, idom);
  blockDomTour(idom, domIn, domOut);
  u32 s = savePoint(f, idom, need, &domIn, &domOut), nb = f.blocks.n;
  MBlock& e = f.blocks[s];
  u32 line = f.line, file = f.file;
  if (s)
    for (MInst& m : e.insts)
      if (!(m.flags & MF_DBG) && m.line) {
        line = m.line;
        file = m.file;
        break;
      }
  for (u32 k = 0; k < pro.n; k++) {
    MInst m = pro[k];
    m.line = line;
    m.file = file;
    e.insts.insert((s ? 0 : 1) + k, m);
  }
  for (u32 b = 0; b < nb; b++) {
    MBlock& mb = f.blocks[b];
    if (!blockDominates(domIn, domOut, s, b))
      continue;
    for (u32 k = 0; k < mb.insts.n; k++) {
      if ((mb.insts[k].op != retOp && mb.insts[k].op != tailOp) || (mb.insts[k].flags & MF_DBG))
        continue;
      if (!epi.n)
        continue;
      u32 rline = mb.insts[k].line, rfile = mb.insts[k].file;
      mb.insts[k].cfi |= CFI_RESTATE;
      for (u32 j = 0; j < epi.n; j++) {
        MInst m = epi[j];
        m.line = rline;
        m.file = rfile;
        if (!j)
          m.cfi |= CFI_REMEMBER;
        mb.insts.insert(k + j, m);
      }
      k += epi.n;
    }
  }
  f.frameAt.clear();
  f.cfiBody.clear();
  f.cfiEntry.clear();
  if (!s)
    return;
  for (u32 b = 0; b < nb; b++)
    f.frameAt.push(idom[b] < 0 ? FA_NONE : b == s                            ? FA_SAVE
                                       : blockDominates(domIn, domOut, s, b) ? FA_IN
                                                                             : FA_OUT);
  // the events from the entry state to the body's and back
  auto events = [](const Vec<MInst>& seq, Vec<CfiEvent>& out) {
    for (const MInst& m : seq) {
      if (m.cfi & CFI_WINDOW)
        out.push(CfiEvent{0, CFI_WINDOW, m.creg, m.coff});
      if (m.cfi & CFI_DEF)
        out.push(CfiEvent{0, CFI_DEF, 0, m.coff});
      if (m.cfi & CFI_REG)
        out.push(CfiEvent{0, CFI_REG, m.creg, m.coff});
      if (m.cfi & CFI_SAVE)
        out.push(CfiEvent{0, CFI_SAVE, m.creg, (m.cfi & CFI_DEF) ? -m.coff : m.coff});
      if (m.cfi & CFI_RESTORE)
        out.push(CfiEvent{0, CFI_RESTORE, m.creg, 0});
    }
  };
  events(pro, f.cfiBody);
  events(epi, f.cfiEntry);
}

void markCfiDef(MInst& m, i64 cfaOffset) {
  m.cfi |= CFI_DEF;
  m.coff = (i32)cfaOffset;
}

void markCfiSave(MInst& m, u32 dwarfReg, i64 cfaOffset) {
  m.cfi |= CFI_SAVE;
  m.creg = (u16)dwarfReg;
  m.coff = (i32)cfaOffset;
}

void markCfiReg(MInst& m, u32 dwarfReg, u32 reg) {
  m.cfi |= CFI_REG;
  m.creg = (u16)dwarfReg;
  m.coff = (i32)reg;
}

void markCfiRestore(MInst& m, u32 dwarfReg) {
  m.cfi |= CFI_RESTORE;
  m.creg = (u16)dwarfReg;
}

MInst cfiDef(const MInst& in, i64 cfaOffset) {
  MInst m = in;
  markCfiDef(m, cfaOffset);
  return m;
}

MInst cfiSave(const MInst& in, u32 dwarfReg, i64 cfaOffset) {
  MInst m = in;
  markCfiSave(m, dwarfReg, cfaOffset);
  return m;
}

MInst cfiReg(const MInst& in, u32 dwarfReg, u32 reg) {
  MInst m = in;
  markCfiReg(m, dwarfReg, reg);
  return m;
}

MInst cfiRestore(const MInst& in, u32 dwarfReg) {
  MInst m = in;
  markCfiRestore(m, dwarfReg);
  return m;
}

void Target::computeFrameNeed(MFunc& f, u32 sp, const Vec<std::pair<u32, i64>>& saved, Vec<u8>& need) {
  RegSet regs;
  regs.set(sp);
  for (auto& s : saved)
    regs.set(s.first);
  frameNeed(f, *this, regs, need);
}

void Target::computeFrameNeedRegs(MFunc& f, u32 sp, const Vec<u32>& saved, const Vec<u32>* saved2, Vec<u8>& need) {
  RegSet regs;
  if (sp != ~0u)
    regs.set(sp);
  for (u32 r : saved)
    regs.set(r);
  if (saved2)
    for (u32 r : *saved2)
      regs.set(r);
  frameNeed(f, *this, regs, need);
}

void Target::markCalleeSavedDefs(MFunc& f, u32 watchReg, bool* watchSeen) {
  Vec<u32> uses, defs;
  bool clob;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts) {
      if (m.flags & MF_DBG)
        continue;
      uses.clear();
      defs.clear();
      operands(m, uses, defs, clob);
      for (u32 r : defs) {
        if (ri.calleeSaved.has(r))
          f.usedRegs.set(r);
        if (watchSeen && r == watchReg)
          *watchSeen = true;
      }
    }
}

void Target::layoutFrame(MFunc& f, const FrameSpec& spec, FrameResult& res) {
  i64 off = spec.baseOff + alignUp(f.outArgs, spec.outAlign);
  auto placeSlots = [&]() {
    for (MSlot& s : f.slots) {
      if (!s.size)
        continue;
      off = alignUp(off, s.align);
      s.offset = off;
      off += s.size;
    }
  };
  auto placeSaved = [&]() {
    for (u32 r = 0; r < spec.nPhys; r++) {
      if (!ri.calleeSaved.has(r) || !f.usedRegs.has(r))
        continue;
      u32 sz = ri.cls[r] == RC_VEC ? spec.vecSize : ri.cls[r] == RC_FP ? spec.fpSize
                                                                       : spec.intSize;
      off = alignUp(off, sz);
      res.saved.push(std::make_pair(r, off));
      off += sz;
    }
  };
  auto placeRA = [&]() {
    if (spec.raSize && f.hasCalls) {
      off = alignUp(off, spec.raSize);
      res.raOff = off;
      off += spec.raSize;
    }
  };
  if (spec.order == FO_SLOTS_SAVED_RA) {
    placeSlots();
    placeSaved();
    placeRA();
  } else if (spec.order == FO_SAVED_RA_SLOTS) {
    placeSaved();
    placeRA();
    placeSlots();
  } else {
    placeRA();
    placeSaved();
    placeSlots();
  }
  bool leaf = spec.leafZero && !f.hasCalls && !f.slots.n && !res.saved.n;
  i64 F = leaf ? 0 : alignUp(off, spec.frameAlign);
  if (F > spec.maxFrame)
    fatal("stack frame of '%s' too large", S(f.name));
  f.frameSize = F;
  res.F = F;
  if (F)
    computeFrameNeed(f, spec.sp, res.saved, res.need);
  if (spec.patch)
    patchFrame(f, F, spec.keepFlags);
}

void Target::emitStandardFrame(MFunc& f, const FrameResult& res, const StdFrameOps& ops) {
  i64 F = res.F;
  if (!F)
    return;
  auto dw = [&](u32 r) { return ops.useDwarfReg ? dwarfReg(r) : r; };
  Vec<MInst> pro, epi;
  markCfiDef(pushI(pro, ops.addi, ops.sp, ops.sp, -F), F);
  if (res.raOff >= 0)
    markCfiSave(pushS(pro, ops.stRa, ops.sp, ops.ra, res.raOff), dw(ops.ra), res.raOff - F);
  for (auto& s : res.saved) {
    bool fp = ri.cls[s.first] == RC_FP;
    markCfiSave(pushS(pro, fp ? ops.stFp : ops.stInt, ops.sp, s.first, s.second), dw(s.first), s.second - F);
  }
  for (auto& s : res.saved) {
    bool fp = ri.cls[s.first] == RC_FP;
    markCfiRestore(pushI(epi, fp ? ops.ldFp : ops.ldInt, s.first, ops.sp, s.second), dw(s.first));
  }
  if (res.raOff >= 0)
    markCfiRestore(pushI(epi, ops.ldRa, ops.ra, ops.sp, res.raOff), dw(ops.ra));
  markCfiDef(pushI(epi, ops.addi, ops.sp, ops.sp, F), 0);
  insertFrame(f, pro, epi, ops.retOp, ops.tailOp, res.need);
}
