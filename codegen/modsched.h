// rivr - modulo scheduling core shared by the software pipeliners
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "comp/util.h"

// Iterative modulo scheduling (Rau, "Iterative Modulo Scheduling", MICRO
// 1994) of n nodes at initiation interval II: the earliest times are the
// longest paths over the dependences (fields from, to, lat, dist) with
// weights lat - II * dist; in order of them each node takes the first time
// from its earliest one, within the bounds its scheduled neighbours set,
// whose row (time mod II) the target's resources allow: fits(row, node)
// asks, take(row, node) books it. False for a recurrence beyond II or a
// node without a time; else t holds the times.
struct ModDep {
  u32 from, to;
  i32 lat;
  u32 dist;
};

bool moduloScheduleRaw(u32 n, const void* deps, u32 ndeps, size_t stride, u32 II,
                       bool (*fits)(u32, u32, void*), void (*take)(u32, u32, void*),
                       void* ctx, Vec<i64>& t);

template <class Dep, class Fits, class Take>
bool moduloSchedule(u32 n, const Vec<Dep>& deps, u32 II, Fits fits, Take take, Vec<i64>& t) {
  static_assert(offsetof(Dep, from) == offsetof(ModDep, from) && offsetof(Dep, to) == offsetof(ModDep, to) &&
                    offsetof(Dep, lat) == offsetof(ModDep, lat) && offsetof(Dep, dist) == offsetof(ModDep, dist),
                "Dep layout must match ModDep prefix");
  struct Ctx {
    Fits& fits;
    Take& take;
  } ctx{fits, take};
  return moduloScheduleRaw(
      n, deps.p, deps.n, sizeof(Dep), II,
      [](u32 r, u32 u, void* p) -> bool { return ((Ctx*)p)->fits(r, u); },
      [](u32 r, u32 u, void* p) { ((Ctx*)p)->take(r, u); }, &ctx, t);
}
