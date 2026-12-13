// rivr - machine CFG, dominators, natural loops and backward liveness
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/mir.h"

struct Target;

// the predecessors of each block
void blockPreds(const MFunc& f, Vec<Vec<u32>>& preds);

// immediate dominators; place: the blocks' places in reverse postorder (-1: unreachable)
void blockDominators(const MFunc& f, Vec<i32>& idom, Vec<i32>* place = nullptr);

bool blockDominates(const Vec<i32>& idom, u32 a, u32 b);

// Euler tour of the dominator tree for O(1) dominance queries
void blockDomTour(const Vec<i32>& idom, Vec<u32>& domIn, Vec<u32>& domOut);

inline bool blockDominates(const Vec<u32>& domIn, const Vec<u32>& domOut, u32 a, u32 b) {
  u32 ia = domIn[a], ib = domIn[b];
  return ia && ia <= ib && ib <= domOut[a];
}

// fast DFS cycle check: false guarantees no natural loops
bool hasBackEdge(const MFunc& f);

// natural loops: per header the blocks reaching a back edge to it (from a
// block it dominates; Muchnick 1997, 7.4), the header first
void naturalLoops(const Vec<i32>& idom, const Vec<Vec<u32>>& preds, Vec<Vec<u32>>& loops);
void naturalLoops(const MFunc& f, const Vec<i32>& idom, Vec<Vec<u32>>& loops,
                  const Vec<u32>* domIn = nullptr, const Vec<u32>* domOut = nullptr);

// loop nesting depth of each block, from the natural loops of retreating edges
void loopDepth(const MFunc& f, Vec<u32>& depth);

// backward bitset liveness fixpoint over per-block gen/kill (W 64-bit words per block)
void solveLiveness(const MFunc& f, u32 W, const Vec<u64>& gen, const Vec<u64>& kill, Vec<u64>& liveIn, Vec<u64>* liveOut = nullptr);

// vreg liveness across f's blocks (one pass for gen/kill, then solveLiveness)
void vregLiveness(MFunc& f, Target& T, Vec<u64>& liveIn, Vec<u64>* liveOut = nullptr);
