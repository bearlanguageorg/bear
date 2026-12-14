#!/bin/bash
# rivr - make bench on $REMOTE (user@host): rivr's code is built here for
# that machine's target, the C side and the runs happen there (on CPU
# $PIN when set, taskset), C by $CC (default gcc) and tcc where installed;
# RIVR_ONLY=1 times rivr's builds only (the C rows of an earlier run stand)
# REMOTE_LOCK=FILE (on that machine) runs the benchmarks under flock;
# NATIVE the C side's flags of its -O3 rows (tests/bench/kernels.sh)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
RIVR=${RIVR:-build/rivr}
ulimit -d ${RIVR_MEMLIMIT:-2097152}
OPT=${BENCH_OPT:--O2}
CC=${CC:-gcc}
CXX=${CXX:-g++}
case $(tests/remote.sh -m) in
aarch64) T=arm64 ;; x86_64) T=x86-64 ;; i?86) T=i386 ;; riscv64) T=rv64 ;; ppc64le) T=ppc64 ;; ppc64) T=ppc64be ;; ppc) T=ppc ;; ia64) T=ia64 ;; armv7*|armv8l) T=arm ;;
mips64) T=mips64; [ "$(tests/remote.sh -e)" = le ] && T=mips64el ;;
mips) T=mips; [ "$(tests/remote.sh -e)" = le ] && T=mipsel ;;
sparc64) T=sparc64 ;; sparc) T=sparc ;; alpha) T=alpha ;;
# 64-bit PA-RISC kernels run 32-bit hppa programs (no wide user space yet)
parisc|parisc64) T=hppa ;;
*) echo "remote.sh: unknown machine of $REMOTE" >&2; exit 1 ;;
esac
# TARGET: another target the machine runs (sparc on sparc64), C by $CC -m32
if [ -n "$TARGET" ] && [ "$TARGET" != "$T" ]; then
	T=$TARGET CC="$CC -m32" CXX="$CXX -m32"
fi
# one build directory per machine: benches on several hosts at once
D=build/bench/remote/${REMOTE#*@}
rm -rf $D
mkdir -p $D/tests/bench
$RIVR --target $T -c $OPT lib/std/crypto/sha.rv -o $D/sha256-rv.o || exit 1
$RIVR --target $T $OPT lib/sys/$T.rv lib/std.rv tests/dhrystone.rv -o $D/dhry-rivr || exit 1
case $T in
x86-64) if [ "${EXTS+set}" != set ]; then
	f=" $(tests/remote.sh -c) " EXTS=
	case $f in *" avx2 "*) EXTS="$EXTS avx2" ;; *" avx "*) EXTS="$EXTS sse4.2 avx"; case $f in *" f16c "*) EXTS="$EXTS avx+f16c" ;; esac ;; *" sse4_2 "*) EXTS="$EXTS sse4.2" ;; esac
	case $f in *" avx512f "*) case $f in *" avx512bw "*) case $f in *" avx512vl "*) EXTS="$EXTS avx512" ;; esac ;; esac ;; esac
	EXTS=${EXTS# }
fi ;;
arm64) EXTS=${EXTS-sve sve2} ;; rv64) EXTS=${EXTS-v} ;; arm) EXTS=${EXTS-neon} ;; mips64*) EXTS=${EXTS-pref} ;; sparc) EXTS=${EXTS-v8$([ "$(tests/remote.sh -m)" = sparc64 ] && echo " v8plus vis2")} ;; sparc64) EXTS=${EXTS-$(tests/remote.sh -c | tr , "\n" | grep -x -E "vis[23]" | tail -1)} ;; *) EXTS=${EXTS-} ;;
esac
SUITES=${SUITES:-utf8 adler32 image linpack scimark coremark richards nn16}
# rivr-vec only where the vector unit of the baseline changes the code; on a
# CPU without one (none in EXTS either) no unvectorized or reassociated C rows
VEC=1 SCALAR=
tests/bench/novec.sh "$RIVR --target $T $OPT" "" && VEC=
[ -z "$VEC" ] && tests/bench/novec.sh "$RIVR --target $T $OPT" "$EXTS" && SCALAR=1
for S in $SUITES; do
	mkdir -p $D/kernels/$S
	src="$(sed -n 's,^// needs: *,,p' lib/$S.rv) lib/$S.rv"
	$RIVR --target $T $OPT --no-feature vec -c $src -o $D/kernels/$S/rivr-scalar.o || exit 1
	[ -z "$VEC" ] || $RIVR --target $T $OPT -c $src -o $D/kernels/$S/rivr-vec.o || exit 1
	for e in $EXTS; do $RIVR --target $T $OPT --cpu +$e -c $src -o $D/kernels/$S/rivr-$e.o || exit 1; done
	tests/bench/libsyms.sh $S $D/kernels/$S/rivr-*.o || exit 1
	cp tests/bench/$S.c $D/tests/bench/
	for x in tests/bench/${S}k.c tests/bench/${S}k.h tests/bench/${S}k.cpp; do [ -f $x ] && cp $x $D/tests/bench/; done
	[ -d tests/bench/$S ] && cp -r tests/bench/$S $D/tests/bench/
done
cp tests/bench/sha256.c tests/bench/sha256k.c tests/bench/sha256.sh tests/bench/dhrystone.c tests/bench/dhrystone.sh tests/bench/kernels.sh tests/bench/bench.h tests/bench/dhrytime.c tests/bench/timing.h $D/tests/bench/
cp tests/dhrystone.expect $D/tests/
echo "$T on $REMOTE${PIN:+, CPU $PIN}"
for value in "$BENCH_MS" "$BENCH_RUNS" "$RUNS"; do
	[[ $value =~ ^[a-z0-9]*$ ]] || { echo "invalid benchmark option: $value" >&2; exit 1; }
done
tar cf - -C $D . | ssh -o BatchMode=yes "$REMOTE" "${REMOTE_LOCK:+exec 9> $REMOTE_LOCK && flock 9 &&} d=\$(mktemp -d ~/.rivr-XXXXXX) || exit 1; cd \$d && tar xf - &&
	export BENCH_MS='$BENCH_MS' BENCH_RUNS='$BENCH_RUNS' RUNS='$RUNS'
	run_all() {
		if [ -n '$PIN' ]; then
			CC='$CC' RIVR_OBJ=sha256-rv.o PIN='$PIN' tests/bench/sha256.sh &&
			CC='$CC' RIVR_EXE=dhry-rivr BENCH_OPT='$OPT' PIN='$PIN' RIVR_ONLY='$RIVR_ONLY' tests/bench/dhrystone.sh &&
			CC='$CC' CXX='$CXX' ${NATIVE+NATIVE='$NATIVE'} BENCH_SCALAR='$SCALAR' RIVR_OBJ_DIR=kernels BENCH_OPT='$OPT' PIN='$PIN' RIVR_ONLY='$RIVR_ONLY' tests/bench/kernels.sh $SUITES
			return \$?
		fi
		# One main thread per physical core (skip SMT siblings)
		cores=(\$(for f in /sys/devices/system/cpu/cpu[0-9]*/topology/thread_siblings_list; do [ -r \"\$f\" ] && cut -d, -f1 \"\$f\" | cut -d- -f1; done | sort -nu))
		[ \${#cores[@]} -eq 0 ] && cores=(0)
		cmds=(
			\"CC='$CC' RIVR_OBJ=sha256-rv.o tests/bench/sha256.sh\"
			\"CC='$CC' RIVR_EXE=dhry-rivr BENCH_OPT='$OPT' RIVR_ONLY='$RIVR_ONLY' tests/bench/dhrystone.sh\"
		)
		for s in $SUITES; do
			cmds+=(\"CC='$CC' CXX='$CXX' ${NATIVE+NATIVE='$NATIVE'} BENCH_SCALAR='$SCALAR' RIVR_OBJ_DIR=kernels BENCH_OPT='$OPT' RIVR_ONLY='$RIVR_ONLY' tests/bench/kernels.sh \$s\")
		done
		nc=\${#cores[@]} pids=() slot=() rc=0
		for ((i=0; i<\${#cmds[@]}; i++)); do
			while [ \${#pids[@]} -ge \$nc ]; do
				for ((k=0; k<\${#pids[@]}; k++)); do
					if ! kill -0 \${pids[\$k]} 2>/dev/null; then
						wait \${pids[\$k]} || rc=1
						c=\${slot[\$k]}
						unset 'pids[\$k]' 'slot[\$k]'
						pids=(\"\${pids[@]}\") slot=(\"\${slot[@]}\")
						break 2
					fi
				done
				sleep 0.2
			done
			[ -z \"\$c\" ] && c=\${cores[\${#pids[@]}]}
			taskset -c \$c bash -c \"PIN=\$c \${cmds[\$i]}\" > \$d/out.\$i 2>&1 &
			pids+=(\$!) slot+=(\$c) c=
		done
		for p in \"\${pids[@]}\"; do wait \$p || rc=1; done
		for ((i=0; i<\${#cmds[@]}; i++)); do cat \$d/out.\$i; done
		return \$rc
	}
	run_all; r=\$?; cd; rm -rf \$d; exit \$r"
