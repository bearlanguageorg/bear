#!/bin/bash
# rivr - kernel suites (lib/SUITE.rv: utf8 adler32 image linpack scimark coremark richards nn16, or those
# named) against the same loops in C (tests/bench/SUITEk.c, or C++ in SUITEk.cpp, at -O2 without
# vectorization, -O2 and -O3 -march=native, or the ISA the compiler and
# /proc/cpuinfo agree on): rivr scalar, with its
# baseline vector unit and each extension of EXTS (default: x86-64 avx2
# avx512, arm64 sve sve2, rv64 v) and the C side by $TCC (default tcc where
# installed); on the host or, with RIVR_OBJ_DIR,
# from objects built already (RIVR_OBJ_DIR/SUITE/rivr-*.o, tests/bench/remote.sh)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
RIVR=${RIVR:-build/rivr}
ulimit -d ${RIVR_MEMLIMIT:-2097152}
OPT=${BENCH_OPT:--O2}
CC=${CC:-gcc}
CXX=${CXX:-g++}
SUITES=${*:-utf8 adler32 image linpack scimark coremark richards nn16}
D=build/bench/kernels
# -march=native (-mcpu=native for gcc on PowerPC and SPARC), or where the
# compiler lacks it (gcc for RISC-V) the ISA of
# /proc/cpuinfo with each extension the compiler accepts
ccok() { echo 'int x;' | $CC "$1" -c -x c - -o /dev/null > /dev/null 2>&1; }
native() {
	ccok -march=native && { echo -march=native; return; }
	isa=$(sed -n 's/^isa[[:space:]]*: *//p' /proc/cpuinfo 2>/dev/null | head -1)
	[ -z "$isa" ] && { ccok -mcpu=native && echo -mcpu=native; return; }
	m=${isa%%_*}
	[ -n "$m" ] && ! ccok -march=$m && m=${m%h}
	[ -n "$m" ] && ccok -march=$m || return
	for e in $(echo ${isa#*_} | tr _ ' '); do ccok -march=${m}_$e && m=${m}_$e; done
	echo -march=$m
}
NATIVE=${NATIVE-$(native)}
PIN_CMD=${PIN:+taskset -c $PIN}
TCC=${TCC:-}
# rivr-vec only where the vector unit of the baseline changes the code; on a
# CPU without one (none in EXTS either) no unvectorized or reassociated C rows
VEC=1
if [ -z "$RIVR_OBJ_DIR" ]; then
	T=$($RIVR --host-target)
	case $T in x86-64) X=${EXTS-avx2 avx512} ;; arm64) X=${EXTS-sve sve2} ;; rv64) X=${EXTS-v} ;; *) X=${EXTS-} ;; esac
	tests/bench/novec.sh "$RIVR $OPT" "" && VEC=
	[ -z "$VEC" ] && tests/bench/novec.sh "$RIVR $OPT" "$X" && BENCH_SCALAR=1
fi
for S in $SUITES; do
	mkdir -p $D/$S
	if [ -z "$RIVR_OBJ_DIR" ]; then
		# a suite's rivr sources: its flags line (libraries it needs) and itself
		src="$(sed -n 's,^// needs: *,,p' lib/$S.rv) lib/$S.rv"
		rm -f $D/$S/rivr-*.o
		$RIVR $OPT --no-feature vec -c $src -o $D/$S/rivr-scalar.o || exit 1
		[ -z "$VEC" ] || $RIVR $OPT -c $src -o $D/$S/rivr-vec.o || exit 1
		for e in $X; do $RIVR $OPT --cpu +$e -c $src -o $D/$S/rivr-$e.o || exit 1; done
		tests/bench/libsyms.sh $S $D/$S/rivr-*.o || exit 1
		objs=$D/$S
	else
		objs=$RIVR_OBJ_DIR/$S
	fi
	# a suite's C side: tests/bench/SUITEk.c, or the files of tests/bench/SUITE
	# with the names of tests/bench/SUITEk.h (an archive)
	cbuild() {
		local CC=${3:-$CC}
		if [ -d tests/bench/$S ]; then
			rm -f $D/$S/c-$2.o
			for c in tests/bench/$S/*.c; do
				$CC $1 -std=gnu11 -w -DPFX=$2_ -Itests/bench/$S -include tests/bench/${S}k.h -c $c -o $D/$S/$2-$(basename $c .c).o || return 1
			done
			ar rcs $D/$S/c-$2.o $D/$S/$2-*.o
		elif [ -f tests/bench/${S}k.cpp ]; then
			# C++ without its runtime: no exceptions, no RTTI
			$CXX $1 -fno-exceptions -fno-rtti -DPFX=$2_ -c tests/bench/${S}k.cpp -o $D/$S/c-$2.o
		else
			$CC $1 -DPFX=$2_ -c tests/bench/${S}k.c -o $D/$S/c-$2.o
		fi
	}
	# nn16's C side needs _Float16 (gcc 12 on x86-64, AArch64, RISC-V): without it rivr's rows only
	cobjs="$D/$S/c-o2.o $D/$S/c-o3.o" noc=
	[ -n "$BENCH_SCALAR" ] && noc=-DBENCH_SCALAR || cobjs="$D/$S/c-s.o $cobjs $D/$S/c-o3f.o"
	if [ $S = nn16 ] && ! echo '_Float16 x;' | $CC -c -x c - -o /dev/null > /dev/null 2>&1; then
		cobjs= noc=-DBENCH_NOC
	else
		[ -n "$BENCH_SCALAR" ] || cbuild "-O2 -fno-tree-vectorize -fno-tree-slp-vectorize" s || exit 1
		cbuild -O2 o2 || exit 1
		cbuild "-O3 $NATIVE" o3 || exit 1
		# reassociated float sums, as rivr -O3 (GCC needs signed zeros and traps off for them)
		[ -n "$BENCH_SCALAR" ] || cbuild "-O3 $NATIVE -fassociative-math -fno-signed-zeros -fno-trapping-math" o3f || exit 1
	fi
	# tcc, where installed, for the C suites; without unwind tables (0.9.27-32b5977
	# put the FDE offsets into .eh_frame, not the RELA addends, until T2's
	# eh-frame-rela.patch) and GNU-stack notes
	tcc= tobj=
	if [ -n "$TCC" ] && [ ! -f tests/bench/${S}k.cpp ] && [ -n "$cobjs" ] &&
		{ [ $S != nn16 ] || echo '_Float16 x;' | $TCC -c - -o /dev/null > /dev/null 2>&1; }; then
		cbuild -fno-asynchronous-unwind-tables t $TCC || exit 1
		tcc="-DBENCH_TCC -z noexecstack" tobj=$D/$S/c-t.o
	fi
	libs=
	[ $S = adler32 ] && libs=-lz
	[ $S = linpack ] || [ $S = scimark ] || [ $S = nn16 ] && libs=-lm
	# RIVR_ONLY: rivr's builds only, the C rows of an earlier run stand
	first=c
	[ -n "$RIVR_ONLY" ] && first=
	for o in $objs/rivr-*.o; do
		n=$(basename $o .o)
		$CC -O2 -Itests/bench $tcc $noc -o $D/$S/$n tests/bench/$S.c $o $cobjs $tobj $libs || exit 1
		$PIN_CMD $D/$S/$n "${n/-/ $OPT }" $first || exit 1
		first=
	done
done
