#!/bin/bash
# rivr - Dhrystone 2.1: the rivr port against gcc and tcc (where installed),
# RUNS sets a fixed iteration count for each sample;
# RIVR_EXE is a port built already (for another machine), PIN a CPU to run on
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
RIVR=${RIVR:-build/rivr}
ulimit -d ${RIVR_MEMLIMIT:-2097152}
OPT=${BENCH_OPT:--O2}
CC=${CC:-gcc}
D=build/bench
mkdir -p $D
PIN_CMD=${PIN:+taskset -c $PIN}
if [ -n "$RIVR_EXE" ]; then
	cp $RIVR_EXE $D/dhry-rivr || exit 1
else
	$RIVR $OPT lib/sys/$($RIVR --host-target).rv lib/std.rv tests/dhrystone.rv -o $D/dhry-rivr || exit 1
fi
$CC -O2 -w tests/bench/dhrystone.c -o $D/dhry-cc || exit 1
$CC -O2 -fno-inline -w tests/bench/dhrystone.c -o $D/dhry-cc-noinline || exit 1
$CC -O2 -fno-inline -w -DBYTE_STR tests/bench/dhrystone.c -o $D/dhry-cc-bytestr || exit 1
TCC=${TCC:-}
tcc=
[ -n "$TCC" ] && { $TCC -w tests/bench/dhrystone.c -o $D/dhry-tcc || exit 1; tcc=tcc:dhry-tcc; }

$CC -O2 -Wall tests/bench/dhrytime.c -o $D/dhrytime || exit 1
measure() {
	local result n
	result=$($PIN_CMD $D/dhrytime "$1" $D/out) || return 1
	n=${result%% *}
	# Arr_2_Glob[8][7] counts the iterations plus 10.
	cmp -s <(sed "s/^\(Arr_2_Glob\[8\]\[7\]: \)$((n + 10))$/\12010/" $D/out) tests/dhrystone.expect \
		|| { echo "$1: wrong final values" >&2; return 1; }
	echo "$result"
}

ref=0
if [ -z "$RIVR_ONLY" ]; then
	reference=$(measure $D/dhry-cc) || exit 1
	read -r _ ref _ <<< "$reference"
fi
label=$($D/dhrytime --label) || exit 1
printf "%-22s %10s %12s %8s %8s %9s\n" "" "$label" "Dhry/s" "DMIPS" "vs $CC" "spread %"
for p in "rivr $OPT:dhry-rivr" "$CC -O2:dhry-cc" "$CC -O2 -fno-inline:dhry-cc-noinline" \
	"  + byte string loops:dhry-cc-bytestr" $tcc; do
	[ -n "$RIVR_ONLY" ] && [ "${p#*:}" != dhry-rivr ] && continue
	if [ "${p#*:}" = dhry-cc ]; then
		result=$reference
	else
		result=$(measure "$D/${p#*:}") || exit 1
	fi
	awk -v name="${p%%:*}" -v ref="$ref" '{
		d = 1 / $2; printf "%-22s %10.1f %12.0f %8.0f %8s %9.1f\n", name, $1 * $2 * 1e3, d, d / 1757, ref ? sprintf("%.2fx", ref / $2) : "-", $3 }' <<< "$result"
done
rm -f $D/out
