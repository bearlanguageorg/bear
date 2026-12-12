#!/bin/bash
# rivr - SHA-256 of lib/std/crypto/sha.rv against its portable C reference
# (tests/bench/sha256k.c) by $CC -O2 and, when TCC is set, by $TCC;
# machine), PIN a CPU to run on
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
RIVR=${RIVR:-build/rivr}
ulimit -d ${RIVR_MEMLIMIT:-2097152}
OPT=${BENCH_OPT:--O2}
CC=${CC:-gcc}
TCC=${TCC:-}
D=build/bench
mkdir -p $D
if [ -n "$RIVR_OBJ" ]; then
	cp $RIVR_OBJ $D/sha256-rv.o || exit 1
else
	$RIVR -c $OPT lib/std/crypto/sha.rv -o $D/sha256-rv.o || exit 1
fi
$CC -O2 -DPFX=o2_ -c tests/bench/sha256k.c -o $D/sha256-c.o || exit 1
# tcc without unwind tables and GNU-stack notes (tests/bench/kernels.sh)
t=
if [ -n "$TCC" ]; then
	$TCC -fno-asynchronous-unwind-tables -DPFX=t_ -c tests/bench/sha256k.c -o $D/sha256-tcc.o || exit 1
	t="-DBENCH_TCC -z noexecstack $D/sha256-tcc.o"
fi
$CC -O2 -Wall $t -o $D/sha256 tests/bench/sha256.c $D/sha256-rv.o $D/sha256-c.o || exit 1
${PIN:+taskset -c $PIN} $D/sha256
