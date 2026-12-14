#!/bin/sh
# rivr - test runner: compiles tests/*.rv for each target and optimization
# level and runs them natively or under qemu user mode emulation; also
# linked at a high image base, without target features (generic expansion),
# as objects linked by ld.lld, and in-process with --jit on the host target;
# the modes of every target run as parallel jobs (JOBS)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

cd "$(dirname "$0")/.." || exit 1
RIVR_BIN=${RIVR:-build/rivr}
# a compile that loops ends after RIVR_TIMEOUT seconds and fails its test
RIVR="timeout ${RIVR_TIMEOUT:-300} $RIVR_BIN"
TARGETS=${TARGETS:-"rv64 arm64 x86-64 i386 ppc64 ppc64be ppc ia64 arm alpha mips mipsel mips64 mips64el sparc sparc64 m68k hppa hppa64 sh4 i860 avr bfin"}
# -O2 in every mode; ALL=1 (before releases) adds -O0 in every mode and
# the further levels LEVELS with the programs only (plain mode)
if [ -n "$ALL" ]; then
	OPTS=${OPTS:-"-O0 -O2"}
	LEVELS=${LEVELS-"-O1 -O3"}
fi
OPTS=${OPTS:-"-O2"}
# programs that throw end with SIGABRT: no core files (qemu writes them here)
ulimit -c 0
# a compiler or program that allocates without bound fails at RIVR_MEMLIMIT
# KiB of data (RLIMIT_DATA: qemu's reserved guest space is not counted)
ulimit -d ${RIVR_MEMLIMIT:-2097152}

# every "// KIND: text" line of a test must match one reported diagnostic
# of that kind, in order, and no other diagnostics of that kind may appear
expect_diags() {
	sed -n "s,^// $2: *,,p" $1 > $3.want
	grep -E ": $2: " $3 | sed "s,^.*: $2: ,," > $3.got
	[ $(wc -l < $3.want) = $(wc -l < $3.got) ] || return 1
	while IFS= read -r w <&3 && IFS= read -r g <&4; do
		case "$g" in *"$w"*) ;; *) return 1 ;; esac
	done 3< $3.want 4< $3.got
}

# "// ir: text" must appear in the optimized IR, "// ir-not: text" must not,
# "// ir-count: N text" exactly N times; the same for KIND asm (the -S
# listing) as the third argument
expect_ir() {
	k=${3:-ir}
	sed -n "s,^// $k: *,,p" $1 | while IFS= read -r w; do
		grep -qF -- "$w" $2 || { echo "  missing: $w"; return 1; }
	done || return 1
	sed -n "s,^// $k-not: *,,p" $1 | while IFS= read -r w; do
		! grep -qF -- "$w" $2 || { echo "  present: $w"; return 1; }
	done || return 1
	sed -n "s,^// $k-count: *,,p" $1 | while read -r c w; do
		g=$(grep -cF -- "$w" $2)
		[ "$g" = "$c" ] || { echo "  $g times, expected $c: $w"; return 1; }
	done
}

# a gdb check's output for its FAIL line: the last lines, without gdb's
# auto-load advice
gdb_log() {
	grep -v 'auto-load\|Auto-loading\|^To \|^line to \|^For more \|^	\(info\|set\|add-auto-load\) \|^$' $1 | tail -n 25 | sed 's/^/  /'
}

runner() {
	case $1 in
	rv64) m=riscv64 ;;
	arm64) m=aarch64 ;;
	x86-64) m=x86_64 ;;
	i386) m=i386 ;;
	ppc64) m=ppc64le ;;
	ppc64be) m=ppc64 ;;
	ppc) m=ppc ;;
	ia64) m=ia64 ;;
	arm) m=arm ;;
	alpha) m=alpha ;;
	mips|mipsel|mips64|mips64el) m=$1 ;;
	sparc) m=sparc ;;
	sparc64) m=sparc64 ;;
	m68k) m=m68k ;;
	hppa) m=parisc ;;
	sh4) m=sh4 ;;
	i860) m=i860 ;;
	hppa64) m=parisc64 ;;
	avr) echo "build/avrrun -t 300"; return ;;
	# Windows programs run under Wine, on Windows (MSYS2, Cygwin) by themselves
	x86-64-windows|i386-windows)
		case " $NORUN " in *" $1 "*) echo -; return ;; esac
		case $(uname -s) in MINGW*|MSYS*|CYGWIN*) echo "" ;; *) echo "${WINE:-wine}" ;; esac; return ;;
	bfin) echo "build/bfinrun -t 300"; return ;;
	esac
	# "-": compile only, for targets nothing here runs (and those in NORUN)
	case " $NORUN " in *" $1 "*) echo -; return ;; esac
	# 32-bit ARM machines name their architecture version
	hm=$(uname -m) rm=$REMOTE_M
	case $hm in armv7*|armv8l) hm=arm ;; esac
	case $rm in armv7*|armv8l) rm=arm ;; esac
	# 64-bit SPARC machines run 32-bit SPARC programs (V7, V8 and V8+)
	[ $m = sparc ] && [ "$rm" = sparc64 ] && rm=sparc
	# 64-bit PA-RISC kernels run 32-bit hppa programs
	[ $m = parisc ] && [ "$rm" = parisc64 ] && rm=parisc
	if [ -n "$REMOTE" ] && [ "$rm" = "$m" ]; then echo tests/remote.sh
	elif [ "$hm" = "$m" ]; then echo ""
	elif [ $m = i860 ]; then echo batch
	elif [ $m = ia64 ]; then echo "${QEMU_IA64:-objs/qemu-ia64/build/qemu-ia64}"
	# VIS 2's bshuffle needs a qemu with T2's bshuffle fix (README), else the system's
	elif [ $m = sparc64 ]; then
		q=${QEMU_SPARC64:-objs/qemu-sparc64/build/qemu-sparc64}
		[ -x "$q" ] || command -v "$q" > /dev/null || q=qemu-sparc64
		echo "$q"
	# fipr needs a qemu that takes it with FPSCR.PR 0 (from 11.1), else the system's
	elif [ $m = sh4 ]; then
		q=${QEMU_SH4:-objs/qemu-sh4/build/qemu-sh4}
		[ -x "$q" ] || command -v "$q" > /dev/null || q=qemu-sh4
		echo "$q"
	elif [ $m = parisc ]; then echo qemu-hppa
	# no host runs PA 2.0 wide mode code: hppa64 as ELF32 in narrow mode
	# (tests/narrow.sh), else compile only
	elif [ $m = parisc64 ] && qemu-hppa -cpu help 2>/dev/null | grep -q pa-8700; then echo tests/narrow.sh
	elif [ $m = parisc64 ]; then echo -
	else echo "qemu-$m"; fi
}

# image base above 4 GB (2 GB on 32-bit): the code must not depend on
# low absolute addresses, like JIT code in a high mapping; RISC-V below
# 2^38, the end of user space with Sv39 paging (qemu has no such limit);
# MIPS o32 user space ends at 2 GB, SuperH's at 0x7c000000; hppa64 1 GB,
# tests/narrow.sh gives it 2 GB of address space
high_base() {
	case $1 in ppc|arm|sparc|m68k|hppa|i860|i386|bfin) echo 0xa0000000 ;; rv64) echo 0x2000000000 ;; ia64) echo 0x6000000000000000 ;;
	hppa64) echo 0x40000000 ;;
	mips|mipsel|sh4|i386-windows) echo 0x60000000 ;; *) echo 0x4000000000 ;; esac
}

# qemu CPU models of the baselines and of the ext mode: the G3 for 32-bit
# PowerPC (classic FPU without fcfid or VSX), the G4 for AltiVec; the
# Cortex-A8 for ARM (ARMv7-A, VFPv3 without idiv and VFPv4), the Cortex-A15
# for idiv, VFPv4 and NEON; the EV56 for Alpha (BWX without FIX, CIX and MVI), the
# EV67 for them; for n64 the 5Kf (MIPS64r1: qemu's MIPS IV CPU, the
# VR5432, refuses the COP1X madd.fmt and ldxc1 in user mode, as its XX bit
# stays clear), MIPS64r2 for its extension.
# qemu-mips has no MIPS II CPU with an FPU, o32 runs on the 24Kf (MIPS32r2);
# the 68020 for m68k (qemu's model has the 68881 FPU); the PA-7300LC for
# PA-RISC 1.1, where PA 2.0 instructions fault; the SH7750R for SH-4 (not
# the SH-4A of the SH7785); the 486 for i386 (no cmov, MMX or SSE),
# Haswell without TSX for all its extensions (cmov, SSE2, BMI1, BMI2, LZCNT;
# the first Intel CPU with the three; plain Haswell warns of TSX under TCG);
# the e5500 for 64-bit PowerPC
# big endian (no fsqrt, AltiVec or ISA 2.06 conversions; POWER5+ lacks isel),
# POWER7 for little endian (the first qemu runs little endian), POWER10 for
# their extensions (ISA 3.0); the MB86904 without V8's multiply and divide for 32-bit
# SPARC (V7; qemu has no V7 CPU), with them for +v8; the UltraSPARC II
# without VIS 2 (qemu gives its models VIS 2) for sparc64, the T2 with VIS 3
# (qemu has no T4) for its extensions; the PA-8700 for PA-RISC's (fmpyfadd,
# MAX-1 and MAX-2 in narrow mode: qemu runs MAX-1 on PA 2.0 CPUs only)
qemu_cpu() {
	case $1 in ppc) echo g3 ;; ppc64be) echo e5500 ;; ppc64) echo power7 ;; arm) echo cortex-a8 ;; alpha) echo ev56 ;; mips|mipsel) echo 24Kf ;; mips64|mips64el) echo 5Kf ;; m68k) echo m68020 ;; hppa) echo pa-7300lc ;; sh4) echo sh7750r ;; i386) echo 486 ;; sparc) echo Fujitsu-MB86904,-mul,-div,-fsmuld ;; sparc64) echo TI-UltraSparc-II,-vis2 ;; esac
}
qemu_cpu_ext() {
	case $1 in ppc) echo 7400 ;; ppc64|ppc64be) echo power10 ;; arm) echo cortex-a15 ;; alpha) echo ev67 ;; mips64|mips64el) echo MIPS64R2-generic ;; i386) echo Haswell-noTSX ;; sparc) echo Fujitsu-MB86904 ;; sparc64) echo Sun-UltraSparc-T2,+vis3,+fmaf ;; hppa) echo pa-8700 ;; *) qemu_cpu $1 ;; esac
}
# rivr built for the target (make cross) may need more: the host's 32-bit
# libraries (glibc, libstdc++) need more than the 486
qemu_cpu_host() {
	case $1 in i386) echo coreduo ;; sparc64) ;; *) qemu_cpu $1 ;; esac
}
# a runner of a third field in cpu_models and vector_variants (32-bit SPARC
# V8+): $QEMU_SPARC32PLUS, by default qemu 11.1.4 with the bshuffle fix and
# its sparc32plus gdb descriptions where it exists (README), else the system's
runner_named() {
	case $1 in
	qemu-sparc32plus)
		q=${QEMU_SPARC32PLUS:-objs/qemu-sparc32plus/qemu-sparc32plus}
		[ -x "$q" ] || command -v "$q" > /dev/null || q=qemu-sparc32plus
		echo "$q" ;;
	*) echo "$1" ;;
	esac
}

# the CPU models of a target (--cpu, scheduled code with the extensions
# they imply), the qemu CPU that has those (none: the target's) and
# optionally the runner if not the target's; qemu
# has no Pentium Pro, the Pentium II has its cmov; Opteron_G4 is Bulldozer
# (with bmi1=on: qemu 11.1 decodes lzcnt only with BMI1, decode_0FBD, though
# the APM ties it to ABM, which the model has; rivr emits no BMI1 for it);
# no Cell either, the 970 has its AltiVec and fsqrt without isel; without
# ALL one mainstream model per instruction set (x86-64: the Atom, which
# peels vector loops for alignment)
cpu_models() {
	if [ -z "$ALL" ]; then
		case $1 in
		x86-64) echo "atom/" ;;
		i386) echo "i686/pentium2" ;;
		ppc) echo "7400/7400" ;;
		ppc64be) echo "970/970" ;;
		arm64) echo "armv8.2/cortex-a76" ;;
		arm) echo "armv7/cortex-a9" ;;
		sparc) echo "ultrasparc3/Sun-UltraSparc-IIIi/qemu-sparc32plus" ;;
		sparc64) echo "ultrasparc3/Sun-UltraSparc-IIIi" ;;
		bfin) echo "-wa245-wa371-wa426-wa506/" ;;
		esac
		return
	fi
	case $1 in
	x86-64) echo "atom/ bulldozer/ x86-64-v2/ x86-64-v3/ x86-64-v4/" ;;
	i386) echo "i486/ i586/pentium i686/pentium2 k6/athlon atom/n270 bulldozer/Opteron_G4,bmi1=on" ;;
	ppc) echo "603/603 7400/7400" ;;
	ppc64) echo "power4/ e5500/ e6500/ cell/ power8/power8 power10/power10" ;;
	ppc64be) echo "power4/power5+ 970/970 power6/power7 e5500/ e6500/e6500 cell/970 power8/power8 power10/power10" ;;
	mips|mipsel) echo "r4000/ r5000/ mips32/ mips32r2/ r10000/" ;;
	mips64|mips64el) echo "r5000/ r10000/" ;;
	rv64) echo "rva23/" ;;
	arm64) echo "cortex-a53/cortex-a53 cortex-a55/cortex-a55 armv8.2/cortex-a76 armv9/neoverse-n2" ;;
	arm) echo "armv6/arm1176 armv7/cortex-a9 cortex-a7/cortex-a7 cortex-a53/max" ;;
	sparc) echo "ultrasparc/TI-UltraSparc-II,-vis2/qemu-sparc32plus ultrasparc3/Sun-UltraSparc-IIIi/qemu-sparc32plus" ;;
	sparc64) echo "ultrasparc3/Sun-UltraSparc-IIIi" ;;
	alpha) echo "ev6/ev6" ;;
	bfin) echo "-wa245-wa371-wa426-wa506/" ;;
	esac
}

# targets with optional ISA extensions (--cpu +EXT), the vector length
# variants of the vector test name them by their last field
# options the tests' semantics need: Alpha's IEEE infinities, NaN and
# subnormals (its default, as GCC's, traps on them), m68k's subnormal
# double products and quotients rounded once
target_flags() { case $1 in alpha|m68k) echo -mieee ;; esac; }
# targets whose position-independent code (--pic, implied by -shared) differs
has_pic() {
	case $1 in i386|ppc|sparc|sparc64|m68k|sh4|hppa|i860|ia64|mips|mipsel|mips64|mips64el) return 0 ;; *) return 1 ;; esac
}
# the ext mode's extensions: all that qemu runs (sparc64: no CBcond, which
# qemu lacks; niagara4 and +cbcond are only compiled, tests/opt/cbcond.rv;
# sparc: V8 on the MB86904, V8+ in the cpu mode and the vector variants)
ext_all() { case $1 in sparc) echo v8 ;; sparc64) echo vis3,fmaf ;; *) echo all ;; esac; }
has_ext() {
	case $1 in rv64|arm64|ppc|ppc64|ppc64be|x86-64|i386|arm|alpha|mips|mipsel|mips64|mips64el|sparc|sparc64|hppa) return 0 ;; *) return 1 ;; esac
}

# more runs of the vector tests in the ext mode: extensions/qemu CPU, for
# other vector lengths and other vector units
vector_variants() {
	case $1 in
	rv64) echo "all/rv64,v=true,zvbb=true,zicond=true,zfa=true,zicbop=true,zfh=true,zvfh=true,vlen=256 all/rv64,v=true,zvbb=true,zicond=true,zfa=true,zicbop=true,zfh=true,zvfh=true,vlen=1024" ;;
	arm64) echo "all/max,sve-default-vector-length=16 all/max,sve-default-vector-length=256" ;;
	x86-64) echo "avx2/ mmx/ 3dnow/phenom 3dnowext/phenom ssse3/Conroe sse4.1/Penryn avx/SandyBridge" ;;
	# AltiVec without VSX: the 970, POWER7 for little endian
	ppc64be) echo "altivec/970" ;;
	ppc64) echo "altivec/power7" ;;
	# the CPUs that brought the units: Pentium II (MMX, cmov), Athlon (3DNow!
	# and its extensions), Pentium III (SSE), Core Duo (SSE2; qemu has no Pentium 4)
	i386) echo "mmx/pentium2 3dnow/athlon 3dnowext/athlon sse/pentium3 sse2/coreduo ssse3/Conroe sse4.1/Penryn" ;;
	# NEON alone on the baseline's Cortex-A8
	arm) echo "neon/cortex-a8" ;;
	# 32-bit SPARC as V8+ (qemu-sparc32plus, a third field: the runner)
	sparc) echo "vis/TI-UltraSparc-II,-vis2/qemu-sparc32plus vis3/Sun-UltraSparc-T2,+vis3/qemu-sparc32plus" ;;
	# MAX-1 alone (qemu runs it on PA 2.0 CPUs only)
	hppa) echo "max1/pa-8700" ;;
	esac
}

# the linker and C compiler of objects: ld.lld and clang, for IA-64 and
# m68k (which they lack) the cross binutils and gcc in $IA64_CROSS and
# $M68K_CROSS, for Alpha $ALPHA_LD and $ALPHA_CC, for 32-bit SPARC (ld.lld
# lacks it) a GNU ld in $SPARC32_LD, for PA-RISC those of $HPPA_CROSS, for
# SuperH (neither has it) $SH4_LD and $SH4_CC, for i860 the port's binutils
# and gcc in $I860_CROSS, for Blackfin (neither has it) GNU ld and gcc in
# $BFIN_LD and $BFIN_CC, its C caller with libgcc's soft floats and run by
# the GNU simulator in $BFIN_SIM (rivr's runner decodes only the
# instructions rivr emits); the obj mode is left out where they are missing,
# and for avr, whose objects with main need the startup stub's layout (not
# yet)
IA64_CROSS=${IA64_CROSS:-/srv/t2/build/ia64-desktop-26.8-desktop-ia64-itanium2-linux/TOOLCHAIN/cross/bin}
M68K_CROSS=${M68K_CROSS:-/srv/t2/build/m68k-desktop-26.9-desktop-m68k-linux/TOOLCHAIN/cross/bin}
HPPA_CROSS=${HPPA_CROSS:-hppa-linux-gnu-} HPPA64_CROSS=${HPPA64_CROSS:-hppa64-linux-gnu-}
ALPHA_LD=${ALPHA_LD:-alpha-linux-gnu-ld} ALPHA_CC=${ALPHA_CC:-alpha-linux-gnu-gcc}
BFIN_LD=${BFIN_LD:-bfin-elf-ld} BFIN_CC=${BFIN_CC:-bfin-elf-gcc} BFIN_SIM=${BFIN_SIM:-bfin-elf-run --environment user}
I860_CROSS=${I860_CROSS:-$HOME/src/i860/objs/install/bin}
obj_ld() {
	case $1 in
	ia64) echo "$IA64_CROSS/ia64-t2-linux-gnu-ld" ;;
	m68k) echo "$M68K_CROSS/m68k-t2-linux-gnu-ld" ;;
	alpha) echo "$ALPHA_LD" ;;
	sparc) echo "$SPARC32_LD" ;;
	hppa) echo "${HPPA_CROSS}ld" ;;
	sh4) echo "$SH4_LD" ;;
	i860) echo "$I860_CROSS/i860-unknown-linux-gnu-ld" ;;
	hppa64) echo "${HPPA64_CROSS}ld -e _start --no-dynamic-linker" ;;
	bfin) echo "$BFIN_LD" ;;
	avr) ;;
	x86-64-windows|i386-windows) [ -n "$WIN_LIBS" ] && echo winld ;;
	*) echo ld.lld ;;
	esac
}
# Windows objects: lld-link with the DLLs' import libraries of $WIN_LIBS/x64
# and /x86 (the Windows SDK's Lib/VERSION/um), called as the ELF linkers
winld() {
	case $TARGET in i386-*) a=x86 ;; *) a=x64 ;; esac
	shift 2
	o=$1
	shift
	lld-link /nologo /subsystem:console /debug:dwarf /libpath:$WIN_LIBS/$a /out:$o "$@"
}
obj_cc() {
	case $1 in
	ia64) echo "$IA64_CROSS/ia64-t2-linux-gnu-gcc" ;;
	m68k) echo "$M68K_CROSS/m68k-t2-linux-gnu-gcc -m68020" ;;
	alpha) echo "$ALPHA_CC" ;;
	hppa) echo "${HPPA_CROSS}gcc" ;;
	sh4) echo "$SH4_CC" ;;
	i860) echo "$I860_CROSS/i860-unknown-linux-gnu-gcc" ;;
	hppa64) echo "${HPPA64_CROSS}gcc" ;;
	bfin) command -v ${BFIN_SIM%% *} > /dev/null && echo "$BFIN_CC" ;;
	x86-64-windows|i386-windows) ;;
	*) echo "clang --target=$(clang_target $1)" ;;
	esac
}
# libraries of the C compiler's code and its runner, where not the target's
obj_libs() { case $1 in bfin) $BFIN_CC -print-libgcc-file-name ;; esac; }
obj_run() { case $1 in bfin) echo "$BFIN_SIM" ;; *) echo "$RUN" ;; esac; }

# the C compiler of programs using rivr shared objects and the target's
# root with its C library and dynamic linker (qemu's -L): the host's cc for
# x86-64 and i386 (-m32) on an x86-64 host, T2's cross toolchains with
# their sysroots in $T2 for the others
T2=${T2:-/srv/t2/build}
shared_root() {
	case $1 in
	arm64) echo $T2/arm64-desktop-26.9-desktop-arm64-linux ;;
	rv64) echo $T2/riscv64-rva23-desktop-26.9-desktop-riscv64-rva23-linux ;;
	arm) echo $T2/armv7-desktop-26.8.15-desktop-arm-gnueabi-armv7-a-linux ;;
	esac
}
shared_cc() {
	case $1 in
	x86-64) [ "$(uname -m)" = x86_64 ] && echo cc ;;
	i386) [ "$(uname -m)" = x86_64 ] && echo "cc -m32" ;;
	arm64) echo "$(shared_root $1)/TOOLCHAIN/cross/bin/aarch64-t2-linux-gnu-gcc" ;;
	rv64) echo "$(shared_root $1)/TOOLCHAIN/cross/bin/riscv64-t2-linux-gnu-gcc" ;;
	arm) echo "$(shared_root $1)/TOOLCHAIN/cross/bin/armv7-t2-linux-gnueabihf-gcc" ;;
	esac
}
# the linker of the link-only check of a shared object where no C library
# is at hand: the objects' linker (GNU ld for sparc, sparc64 too)
shared_ld() {
	case $1 in
	hppa64) echo "${HPPA64_CROSS}ld" ;;
	sparc64) [ -n "$SPARC32_LD" ] && echo "$SPARC32_LD -m elf64_sparc" || echo ld.lld ;;
	*) obj_ld $1 ;;
	esac
}
# non-PIC C code: ld.lld binds sparc64's R_SPARC_WDISP30 calls directly,
# which a protected function in a shared object refuses ("cannot preempt")
shared_cflags() { case $1 in sparc64) [ -n "$SPARC32_LD" ] && echo -fno-pic || echo -fPIC ;; *) echo -fno-pic ;; esac; }
# the relocation type that relocates by the load address: IA-64's
# REL64LSB, hppa's DIR32 without a symbol, MIPS's REL32 likewise, hppa64's
# DIR64 against __text_seg (BFD's convention); no DT_RELCOUNT where the loader takes
# none: hppa64's, and glibc's MIPS one ignores relocations it counts
shared_nocount() { case $1 in hppa64|mips*) return 0 ;; *) return 1 ;; esac; }
shared_relative() { case $1 in ia64) echo R_IA64_REL64LSB ;; hppa) echo R_PARISC_DIR32 ;; hppa64) echo "R_PARISC_DIR64 .* __text_seg" ;; mips*) echo R_MIPS_REL32 ;; *) echo _RELATIVE ;; esac; }

# clang triple of a target, for C code calling rivr objects
clang_target() {
	case $1 in
	rv64) echo riscv64-linux-gnu ;;
	arm64) echo aarch64-linux-gnu ;;
	x86-64) echo x86_64-linux-gnu ;;
	i386) echo "i386-linux-gnu -march=i486" ;;
	ppc64) echo "powerpc64le-linux-gnu -mcpu=pwr7" ;;
	ppc64be) echo "powerpc64-linux-gnu -mabi=elfv2 -mcpu=e5500" ;;
	ppc) echo "powerpc-linux-gnu -mcpu=750" ;;
	arm) echo "armv7a-linux-gnueabihf -marm -mfpu=vfpv3-d16" ;;
	mips|mipsel) echo "$1-linux-gnu -march=mips2 -mno-abicalls -G0" ;;
	mips64|mips64el) echo "$1-linux-gnuabi64 -march=mips4 -mno-abicalls -G0" ;;
	sparc) echo sparc-linux-gnu ;;
	sparc64) echo sparc64-linux-gnu ;;
	esac
}

# compile, run and compare one program; returns non-zero on failure.
# MODE is empty, "base" for a high image base, "soft" without target
# features, "ext" with all optional ISA extensions, "pic" position-independent
# code (i386), "obj" for an object linked by ld.lld or "jit" for in-process
run_test() {
	# every mode builds and runs its own executable
	t=$1 n=$2${MODE:+-$MODE} what="$TARGET $OPT${MODE:+ $MODE}"
	exe=$OUT/$n out=$OUT/$n
	[ "$MODE" = obj ] && out=$exe.o
	# "// flags-TARGET: options" only for that target (i386's -mieee), also
	# on another system (i386-windows: flags-i386)
	arch=${TARGET%-windows}
	flags="$(sed -n 's,^// flags: *,,p' $t) $(sed -n "s,^// flags-$arch: *,,p" $t) $(target_flags $TARGET) -I ."
	[ $arch = $TARGET ] || flags="$(sed -n "s,^// flags-$TARGET: *,,p" $t) $flags"
	srcs="lib/sys/$TARGET.rv lib/std.rv $t"
	# "// args: words" are the program's arguments (a batch runner passes none)
	args=$(sed -n 's,^// args: *,,p' $t)
	# "// driver: SCRIPT" runs the program (the words in PROG) on its own
	# cases and inputs (in DIR, its argument), its output the program's
	drv=$(sed -n 's,^// driver: *,,p' $t)
	if [ "$MODE" = jit ] && [ -n "$drv" ]; then
		PROG="${JITRIVR:-$RIVR} --jit --target $TARGET $OPT $flags $srcs --" sh $drv $OUT/$n.d > $OUT/$n.out 2> $OUT/$n.err
		code=$?
	elif [ "$MODE" = jit ]; then
		${JITRIVR:-$RIVR} --jit --target $TARGET $OPT $flags $srcs ${args:+-- $args} > $OUT/$n.out 2> $OUT/$n.err
		code=$?
	else
		[ "$MODE" = base ] && flags="$flags --image-base $(high_base $TARGET)"
		[ "$MODE" = soft ] && flags="$flags --no-feature all"
		[ "$MODE" = pic ] && flags="$flags --pic"
		case $MODE in cpu-*) flags="$flags --cpu ${MODE#cpu-}" ;; esac
		[ "$MODE" = ext ] && flags="$flags --cpu +$(echo ${EXTS:-$(ext_all $TARGET)} | tr , +)"
		[ "$MODE" = obj ] && flags="$flags -c"
		if ! $RIVR --target $TARGET $OPT $flags $srcs -o $out 2> $OUT/$n.cerr; then
			echo "FAIL $what $n (compile)"; sed 's/^/  /' $OUT/$n.cerr; return 1
		fi
		if [ -s $OUT/$n.cerr ]; then
			echo "FAIL $what $n (unexpected diagnostics)"; sed 's/^/  /' $OUT/$n.cerr; return 1
		fi
		# -g never changes the code
		if { [ -z "$MODE" ] || [ "${MODE#cpu-}" != "$MODE" ]; } && command -v llvm-objcopy > /dev/null; then
			$RIVR --target $TARGET $OPT -g $flags $srcs -o $OUT/$n.g 2> /dev/null &&
				llvm-objcopy -O binary -j .text $out $OUT/$n.text && llvm-objcopy -O binary -j .text $OUT/$n.g $OUT/$n.g.text
			if ! cmp -s $OUT/$n.text $OUT/$n.g.text; then echo "FAIL $what $n (-g changes the code)"; return 1; fi
			rm -f $OUT/$n.g $OUT/$n.text $OUT/$n.g.text
		fi
		if [ "$MODE" = obj ] && ! $(obj_ld $TARGET) -static -o $exe $exe.o 2> $OUT/$n.lerr; then
			echo "FAIL $what $n (link)"; sed 's/^/  /' $OUT/$n.lerr | head -5; return 1
		fi
		# "// obj-reloc: TARGET TYPE..." are among the object's relocations
		[ "$MODE" = obj ] && for r in $(sed -n "s,^// obj-reloc: *$TARGET ,,p" $t); do
			llvm-readelf -r $out | grep -q " $r " || { echo "FAIL $what $n (no $r)"; return 1; }
		done
		[ "$RUN" = - ] && return 0
		[ "$RUN" = tests/narrow.sh ] && grep -q "^// narrow: compile only" $t && return 0
		# a driver's cases need the runner here: compile only on batch and remote runners
		if [ -n "$drv" ]; then
			case $RUN in batch|tests/remote.sh|build/avrrun*) return 0 ;; esac
			PROG="$RUN $exe" sh $drv $OUT/$n.d > $OUT/$n.out 2> $OUT/$n.err
			code=$?
			check_test $t $n $code
			return
		fi
		# a batch runner runs the programs later, check_test compares them
		if [ "$RUN" = batch ]; then pending="$pending $t:$n"; return 3; fi
		$RUN $exe $args > $OUT/$n.out 2> $OUT/$n.err
		code=$?
	fi
	check_test $t $n $code
}

# the exit code and output of program n of test t
check_test() {
	t=$1 n=$2 code=$3 what="$TARGET $OPT${MODE:+ $MODE}"
	want=$(sed -n 's,^// exit: *\([0-9]*\).*,\1,p' $t)
	[ -z "$want" ] && want=0
	if [ "$code" != "$want" ]; then
		echo "FAIL $what $n (exit $code, expected $want)"; sed 's/^/  /' $OUT/$n.err | head -5; return 1
	fi
	exp=${t%.rv}.expect
	# a target of its own C layout (m68k) has its own output, also a mode
	# of it (i386's x87 excess precision, not with SSE2 floats in ext)
	for a in ${TARGET%-windows} $TARGET; do
		[ -f ${t%.rv}.$a.expect ] && exp=${t%.rv}.$a.expect
		[ -n "$MODE" ] && [ -f ${t%.rv}.$a-$MODE.expect ] && exp=${t%.rv}.$a-$MODE.expect
	done
	if [ -f $exp ] && ! cmp -s $OUT/$n.out $exp; then
		echo "FAIL $what $n (output)"; diff $exp $OUT/$n.out | head -20 | sed 's/^/  /'
		return 1
	fi
	# "// stderr: text" lines are in its stderr in this order
	sed -n "s,^// stderr: *,,p" $t > $OUT/$n.want
	if [ -s $OUT/$n.want ] && [ -f $OUT/$n.err ] &&
		! awk 'NR == FNR { w[n++] = $0; next } k < n && index($0, w[k]) { k++ } END { exit k < n }' $OUT/$n.want $OUT/$n.err; then
		echo "FAIL $what $n (stderr)"; sed 's/^/  /' $OUT/$n.err | head -10
		return 1
	fi
	return 0
}

# "// xfail: TARGET -ON" names a target and level where test t is known to fail
xfail() {
	case " $(sed -n 's,^// xfail: *,,p' $1 | tr '\n' ' ') " in *" $TARGET $OPT "*) return 0 ;; esac
	return 1
}

# counts "$@", run_test or check_test of the test $2. Where it is known to
# fail, the failure is reported and not counted, and a pass is a failure:
# the xfail line goes when it is no longer true
tally() {
	if xfail $2; then
		"$@" > /dev/null
		case $? in
		0) echo "FAIL $what $3 (passes, its xfail line expects a failure)"; fail=$((fail+1)) ;;
		3) ;;
		*) echo "XFAIL $what $3" ;;
		esac
		return
	fi
	"$@"
	case $? in 0) pass=$((pass+1)) ;; 3) ;; *) fail=$((fail+1)) ;; esac
}

# all run tests in one MODE; a batch runner runs the compiled ones at once;
# a target with a list (tests/TARGET.tests) runs only the programs named there;
# the other modes than plain run the programs naming them in "// modes:"
# (all programs with ALL_MODES=1 or ALL=1)
run_all() {
	pending=
	for t in tests/*.rv tests/opt/*.rv; do
		[ -e "$t" ] || continue
		n=$(basename $t .rv)
		case $t in tests/opt/*) n=opt-$n ;; esac
		[ -f tests/$TARGET.tests ] && ! grep -qx "$n" tests/$TARGET.tests && continue
		only=$(sed -n 's,^// only: *,,p' $t)
		[ -n "$only" ] && case " $only " in *" $TARGET "*) ;; *) continue ;; esac
		# "// not-on: TARGET ..." leaves it out there
		case " $(sed -n 's,^// not-on: *,,p' $t) " in *" $TARGET "*) continue ;; esac
		[ -n "$MODE" ] && [ -z "$ALL_MODES$ALL" ] && ! sed -n 's,^// modes: *,,p' $t | grep -qw "${MODE%%-*}" && continue
		# "// not-modes: MODE ..." leaves it out of those, also with ALL_MODES
		[ -n "$MODE" ] && sed -n 's,^// not-modes: *,,p' $t | grep -qw "${MODE%%-*}" && continue
		tally run_test $t $n
	done
	[ -n "$pending" ] && run_batch
}

# the pending programs in one boot of the target system (tests/i860/batch.sh,
# Linux/i860 in MAME); skipped (exit 77) where MAME or the kernel is missing
run_batch() {
	names=
	for p in $pending; do names="$names ${p#*:}"; done
	I860_LOG=$OUT/i860$MODE tests/$TARGET/batch.sh $OUT $names > $OUT/batch$MODE.log 2>&1
	rc=$?
	if [ $rc = 77 ]; then echo "$TARGET $OPT${MODE:+ $MODE}: skipped, $(tail -1 $OUT/batch$MODE.log)"; skipped=1; return; fi
	[ $rc = 0 ] || { echo "FAIL $TARGET $OPT${MODE:+ $MODE} batch"; tail -5 $OUT/batch$MODE.log | sed 's/^/  /'; }
	for p in $pending; do
		code=missing
		[ -f $OUT/${p#*:}.code ] && code=$(cat $OUT/${p#*:}.code)
		tally check_test ${p%%:*} ${p#*:} $code
	done
}

# a summary line, counted in the totals
summary() {
	echo "$1: $pass passed, $fail failed"
	total_pass=$((total_pass+pass)) total_fail=$((total_fail+fail))
}

# the parts of a target's run at one level, each a job of its own: plain
# (with the error, warning and debug tests), base, soft, pic, cpu, ext,
# obj, shared, jit; level: the programs at a further level
part_plain() {
	pass=0 fail=0
	MODE=
	run_all

	# a program without throw has no frame table and no unwinder
	if [ -f $OUT/hello ] && command -v llvm-readelf > /dev/null; then
		if ! llvm-readelf -s $OUT/hello | grep -q "__rv_eh_frame\|__rv_throw"; then pass=$((pass+1)); else
			echo "FAIL $TARGET $OPT hello (a frame table without throw)"; fail=$((fail+1))
		fi
	fi

	for t in tests/err/*.rv; do
		[ -e "$t" ] || continue
		n=err-$(basename $t .rv)
		# "// not-on: TARGET ..." leaves it out there
		case " $(sed -n 's,^// not-on: *,,p' $t) " in *" $TARGET "*) continue ;; esac
		flags=$(sed -n 's,^// flags: *,,p' $t)
		# "// runtime" compiles it with the runtime (lib/std.rv)
		rt=
		grep -q "^// runtime$" $t && rt="lib/sys/$TARGET.rv lib/std.rv"
		if $RIVR --target $TARGET $OPT $flags $rt $t -o $OUT/$n 2> $OUT/$n.cerr; then
			echo "FAIL $TARGET $OPT $n (compiled, expected error)"; fail=$((fail+1)); continue
		fi
		if ! expect_diags $t error $OUT/$n.cerr; then
			echo "FAIL $TARGET $OPT $n (diagnostics)"; sed 's/^/  /' $OUT/$n.cerr; fail=$((fail+1)); continue
		fi
		pass=$((pass+1))
	done

	for t in tests/warn/*.rv; do
		[ -e "$t" ] || continue
		n=warn-$(basename $t .rv)
		flags=$(sed -n 's,^// flags: *,,p' $t)
		if ! $RIVR --target $TARGET $OPT $flags $t -o $OUT/$n 2> $OUT/$n.cerr; then
			echo "FAIL $TARGET $OPT $n (compile)"; sed 's/^/  /' $OUT/$n.cerr; fail=$((fail+1)); continue
		fi
		if ! expect_diags $t warning $OUT/$n.cerr; then
			echo "FAIL $TARGET $OPT $n (diagnostics)"; sed 's/^/  /' $OUT/$n.cerr; fail=$((fail+1)); continue
		fi
		pass=$((pass+1))
	done

	# debug info: valid DWARF everywhere, the same code as without -g,
	# a source level backtrace with variables natively
	if [ -x $OUT/debug ] && command -v llvm-dwarfdump > /dev/null; then
		if llvm-dwarfdump --verify $OUT/debug > $OUT/debug.verify 2>&1; then pass=$((pass+1)); else
			echo "FAIL $TARGET $OPT debug (dwarf)"; tail -5 $OUT/debug.verify | sed 's/^/  /'; fail=$((fail+1))
		fi
	fi
	if [ -x $OUT/debug ] && command -v llvm-objcopy > /dev/null; then
		$RIVR --target $TARGET $OPT lib/sys/$TARGET.rv lib/std.rv tests/debug.rv -o $OUT/nodebug
		llvm-objcopy -O binary -j .text $OUT/debug $OUT/debug.text
		llvm-objcopy -O binary -j .text $OUT/nodebug $OUT/nodebug.text
		if cmp -s $OUT/debug.text $OUT/nodebug.text; then pass=$((pass+1)); else
			echo "FAIL $TARGET $OPT debug (-g changes the code)"; fail=$((fail+1))
		fi
	fi
	if [ -x $OUT/debug ] && [ -z "$RUN" ] && command -v gdb > /dev/null; then
		timeout ${RIVR_TIMEOUT:-300} gdb -batch -ex "break debug.rv:5" -ex run -ex bt -ex "info locals" -ex "ptype y" -ex "print STEP" $OUT/debug > $OUT/debug.gdb 2>&1
		# outer's x was in a caller saved register, it must not show inner's value
		if grep -q "#0  inner (x=3) .*debug.rv:5" $OUT/debug.gdb && grep -q "#1 .* outer .*debug.rv:9" $OUT/debug.gdb \
			&& grep -q "#2 .* main .*debug.rv:13" $OUT/debug.gdb && ! grep -q "outer (x=[^3<]" $OUT/debug.gdb \
			&& grep -q "^y = 9$" $OUT/debug.gdb && grep -q "^type = i64$" $OUT/debug.gdb && grep -q '^\$1 = 2$' $OUT/debug.gdb; then
			pass=$((pass+1))
		else
			echo "FAIL $TARGET $OPT debug (gdb)"; gdb_log $OUT/debug.gdb; fail=$((fail+1))
		fi
	fi
	summary "$TARGET $OPT$how"
}

# (avr's code starts at the reset vector)
part_base() {
	[ $TARGET = avr ] && return
	pass=0 fail=0
	MODE=base
	run_all
	summary "$TARGET $OPT base $(high_base $TARGET)$how"
}

# every target feature replaced by the generic expansion
part_soft() {
	pass=0 fail=0
	MODE=soft
	run_all
	summary "$TARGET $OPT soft$how"
}

# position-independent code where it is a mode of its own (--pic)
part_pic() {
	has_pic $TARGET || return
	pass=0 fail=0
	MODE=pic
	run_all
	summary "$TARGET $OPT pic$how"
}

# scheduled for the CPU models (-O0 schedules nothing)
part_cpu() {
	[ "$OPT" = -O0 ] && return
	for var in $(cpu_models $TARGET); do
		pass=0 fail=0
		MODE=cpu-${var%%/*} cpu=${var#*/} run0=$RUN
		case $cpu in */*) [ "$RUN" = tests/remote.sh ] || RUN=$(runner_named ${cpu#*/}); cpu=${cpu%%/*} ;; esac
		[ -n "$cpu" ] && export QEMU_CPU=$cpu
		run_all
		cpu=$(qemu_cpu $TARGET)
		if [ -n "$cpu" ]; then export QEMU_CPU=$cpu; else unset QEMU_CPU; fi
		summary "$TARGET $OPT cpu ${MODE#cpu-}$how"
		RUN=$run0
	done
}

# with all optional ISA extensions (qemu's default CPUs have them)
part_ext() {
	has_ext $TARGET || return
	[ -n "$REMOTE_NOEXT" ] && [ "$RUN" = tests/remote.sh ] && return
	pass=0 fail=0
	MODE=ext
	cpu=$(qemu_cpu_ext $TARGET)
	[ -n "$cpu" ] && export QEMU_CPU=$cpu
	run_all
	cpu=$(qemu_cpu $TARGET)
	if [ -n "$cpu" ]; then export QEMU_CPU=$cpu; else unset QEMU_CPU; fi
	k=0 exts0=$EXTS
	# the CPU models need qemu
	[ "$RUN" = tests/remote.sh ] || for var in $(vector_variants $TARGET); do
		k=$((k+1))
		EXTS=${var%%/*} cpu=${var#*/} run0=$RUN
		case $cpu in */*) RUN=$(runner_named ${cpu#*/}); cpu=${cpu%%/*} ;; esac
		# a CPU model needs qemu, also for the host
		if [ -n "$cpu" ]; then export QEMU_CPU=$cpu; [ -z "$RUN" ] && RUN=qemu-$(uname -m); fi
		# opt/neon: an f32 scalar live across the vector loop (i386: MMX and x87);
		# realign: AltiVec without VSX in both byte orders; vec16: halfword lanes;
		# opt/vfloat: float compares, min, max, conversions and sums in lanes;
		# opt/vapprox: -ffast-math estimates of division and square root;
		# vecspill: vector values spilled to the stack; opt/vperm: structures
		# permuted (pshufb, vperm); opt/emms: emms after MMX code
		for vt in vector vec16 vsearch utf8 realign vecspill opt/neon opt/vfloat opt/vapprox opt/vperm opt/emms opt/avx1vec; do
			tally run_test tests/$vt.rv ${vt#opt/}-$k
		done
		[ -n "$cpu" ] && unset QEMU_CPU
		RUN=$run0 EXTS=$exts0
	done
	summary "$TARGET $OPT ext"
}

# relocatable objects: the programs through ld.lld, C calling a rivr
# library on every target, gcc and libc natively, and debug info
part_obj() {
	old=$(obj_ld $TARGET)
	[ -n "$old" ] && command -v ${old%% *} > /dev/null || return
	pass=0 fail=0
	MODE=obj
	run_all
	# the host's C compiler and gdb are not for Windows objects
	host=$RUN
	case $TARGET in *-windows) host=- ;; esac
	occ=$(obj_cc $TARGET)
	if [ -n "$occ" ] && command -v ${occ%% *} > /dev/null; then
		if $occ -O2 -ffreestanding -fno-pic -fno-stack-protector \
				-c tests/obj/check.c -o $OUT/check.o 2> $OUT/check.cerr \
			&& $RIVR -c --target $TARGET $OPT tests/obj/lib.rv -o $OUT/lib.o 2>> $OUT/check.cerr \
			&& $(obj_ld $TARGET) -static -o $OUT/check $OUT/check.o $OUT/lib.o $(obj_libs $TARGET) 2>> $OUT/check.cerr; then
			if [ "$RUN" = batch ]; then
				tests/$TARGET/batch.sh $OUT check > $OUT/batch-check.log 2>&1
				code=$(cat $OUT/check.code 2> /dev/null || echo missing)
			elif [ "$RUN" = - ]; then
				code=0
			else
				$(obj_run $TARGET) $OUT/check
				code=$?
			fi
			if [ $code = 0 ]; then pass=$((pass+1)); else
				echo "FAIL $TARGET $OPT obj C ABI check $code"; fail=$((fail+1))
			fi
		else
			echo "FAIL $TARGET $OPT obj C ABI (build)"; sed 's/^/  /' $OUT/check.cerr | head -5; fail=$((fail+1))
		fi
	fi
	if [ -z "$host" ] && command -v cc > /dev/null; then
		$RIVR -c --target $TARGET $OPT tests/obj/lib.rv -o $OUT/libc.o \
			&& cc -o $OUT/cmain tests/obj/main.c $OUT/libc.o && $OUT/cmain > $OUT/cmain.out
		if cmp -s $OUT/cmain.out tests/obj/main.expect; then pass=$((pass+1)); else
			echo "FAIL $TARGET $OPT obj C with libc"; diff tests/obj/main.expect $OUT/cmain.out | sed 's/^/  /'; fail=$((fail+1))
		fi
	fi
	$RIVR -c -g --target $TARGET $OPT lib/sys/$TARGET.rv lib/std.rv tests/debug.rv -o $OUT/debug-obj.o \
		&& $(obj_ld $TARGET) -static -o $OUT/debug-obj $OUT/debug-obj.o
	if llvm-dwarfdump --verify $OUT/debug-obj > $OUT/debug-obj.verify 2>&1; then pass=$((pass+1)); else
		echo "FAIL $TARGET $OPT obj debug (dwarf)"; tail -5 $OUT/debug-obj.verify | sed 's/^/  /'; fail=$((fail+1))
	fi
	if [ -z "$host" ] && command -v gdb > /dev/null && command -v ld > /dev/null; then
		ld -static -o $OUT/debug-bfd $OUT/debug-obj.o
		timeout ${RIVR_TIMEOUT:-300} gdb -batch -ex "break debug.rv:5" -ex run -ex bt -ex "info locals" $OUT/debug-bfd > $OUT/debug-obj.gdb 2>&1
		if grep -q "#0  inner (x=3) .*debug.rv:5" $OUT/debug-obj.gdb && grep -q "#2 .* main () .*debug.rv:13" $OUT/debug-obj.gdb \
			&& grep -q "^y = 9$" $OUT/debug-obj.gdb; then pass=$((pass+1)); else
			echo "FAIL $TARGET $OPT obj debug (gdb)"; gdb_log $OUT/debug-obj.gdb; fail=$((fail+1))
		fi
	fi
	summary "$TARGET $OPT obj$how"
}

# shared objects: C programs linked with a rivr library (as PIE too)
# and loading it by dlopen, natively or under qemu with the target's
# C library, else linked by ld.lld only; no text relocations, the
# same code with -g, valid DWARF, gdb in the library on the host
part_shared() {
	# Windows: a DLL, which a rivr program loads by its path
	case $TARGET in *-windows)
		pass=0 fail=0
		if $RIVR --target $TARGET $OPT -shared tests/shared/lib.rv -o $OUT/shared.dll 2> $OUT/shared.cerr \
			&& $RIVR --target $TARGET $OPT lib/sys/$TARGET.rv lib/std.rv tests/shared/win.rv -o $OUT/shared-win 2>> $OUT/shared.cerr; then
			[ "$RUN" = - ] || $RUN $OUT/shared-win $OUT/shared.dll > $OUT/shared-win.out 2> $OUT/shared-win.err
			if [ "$RUN" = - ] || cmp -s $OUT/shared-win.out tests/shared/win.expect; then pass=$((pass+1)); else
				echo "FAIL $TARGET $OPT shared DLL"; diff tests/shared/win.expect $OUT/shared-win.out | head -5 | sed 's/^/  /'; fail=$((fail+1))
			fi
		else
			echo "FAIL $TARGET $OPT shared (compile)"; sed 's/^/  /' $OUT/shared.cerr; fail=$((fail+1))
		fi
		summary "$TARGET $OPT shared"
		return ;;
	esac
	if ! $RIVR --target $TARGET $OPT -shared tests/shared/lib.rv -o $OUT/libshared.so 2> $OUT/shared.cerr; then
		if grep -q "freestanding, its ABI has no dynamic loader\|no position-independent code yet" $OUT/shared.cerr; then
			echo "$TARGET $OPT shared: not supported"
		else
			echo "FAIL $TARGET $OPT shared (compile)"; sed 's/^/  /' $OUT/shared.cerr; total_fail=$((total_fail+1))
		fi
		return
	fi
	pass=0 fail=0 lonly=
	if [ -s $OUT/shared.cerr ]; then
		echo "FAIL $TARGET $OPT shared (unexpected diagnostics)"; sed 's/^/  /' $OUT/shared.cerr; fail=$((fail+1))
	fi
	# readelf of binutils knows every target's relocations (llvm-readelf not all)
	re=readelf; command -v $re > /dev/null || re=llvm-readelf
	$re -W -h -l -d -r --dyn-syms $OUT/libshared.so > $OUT/shared.dyn 2>&1
	if grep -q "DYN (Shared object" $OUT/shared.dyn && ! grep -q "TEXTREL\|[Ww]arning\|[Ee]rror" $OUT/shared.dyn \
		&& { grep -q "REL[A]*COUNT" $OUT/shared.dyn || shared_nocount $TARGET; } && grep -q "$(shared_relative $TARGET)" $OUT/shared.dyn; then pass=$((pass+1)); else
		echo "FAIL $TARGET $OPT shared (dynamic section, relocations)"; grep "Type:\|TEXTREL\|COUNT" $OUT/shared.dyn | sed 's/^/  /'; fail=$((fail+1))
	fi
	mkdir -p $OUT/g
	$RIVR --target $TARGET $OPT -g -shared tests/shared/lib.rv -o $OUT/g/libshared.so
	llvm-objcopy -O binary -j .text $OUT/libshared.so $OUT/shared.text
	llvm-objcopy -O binary -j .text $OUT/g/libshared.so $OUT/shared-g.text
	if cmp -s $OUT/shared.text $OUT/shared-g.text && llvm-dwarfdump --verify $OUT/g/libshared.so > $OUT/shared.verify 2>&1; then
		pass=$((pass+1))
	else
		echo "FAIL $TARGET $OPT shared (-g: code or DWARF)"; tail -3 $OUT/shared.verify | sed 's/^/  /'; fail=$((fail+1))
	fi
	scc=$(shared_cc $TARGET) root=$(shared_root $TARGET) srun=
	[ -n "$root" ] && srun="$RUN -L $root"
	case $RUN in tests/*|-|batch) scc= ;; esac
	if [ -n "$scc" ] && command -v ${scc%% *} > /dev/null && { [ -z "$root" ] || [ -d "$root" ]; }; then
		for v in main pie dl; do
			case $v in
			main) $scc -O2 -o $OUT/shared-$v tests/shared/main.c -L$OUT -lshared -Wl,-rpath,$PWD/$OUT ;;
			pie) $scc -O2 -fPIE -pie -o $OUT/shared-$v tests/shared/main.c -L$OUT -lshared -Wl,-rpath,$PWD/$OUT ;;
			dl) $scc -O2 -DDL -o $OUT/shared-$v tests/shared/main.c -ldl ;;
			esac > $OUT/shared-$v.lerr 2>&1
			if ! [ -x $OUT/shared-$v ]; then
				echo "FAIL $TARGET $OPT shared C $v (build)"; head -5 $OUT/shared-$v.lerr | sed 's/^/  /'; fail=$((fail+1)); continue
			fi
			$srun $OUT/shared-$v $PWD/$OUT/libshared.so > $OUT/shared-$v.out 2> $OUT/shared-$v.err
			if cmp -s $OUT/shared-$v.out tests/shared/main.expect; then pass=$((pass+1)); else
				echo "FAIL $TARGET $OPT shared C $v"; diff tests/shared/main.expect $OUT/shared-$v.out | head -5 | sed 's/^/  /'; fail=$((fail+1))
			fi
		done
	elif sld=$(shared_ld $TARGET) && [ -n "$sld" ] && command -v ${sld%% *} > /dev/null \
		&& scc=$(obj_cc $TARGET) && [ -n "$scc" ] && command -v ${scc%% *} > /dev/null; then
		lonly=" (linked only)" scc=
		if $(obj_cc $TARGET) -O2 -ffreestanding $(shared_cflags $TARGET) -c tests/shared/link.c -o $OUT/shared-link.o 2> $OUT/shared-link.err \
			&& $sld -e use -o $OUT/shared-link $OUT/shared-link.o $OUT/libshared.so 2>> $OUT/shared-link.err; then
			pass=$((pass+1))
		else
			echo "FAIL $TARGET $OPT shared (link)"; head -5 $OUT/shared-link.err | sed 's/^/  /'; fail=$((fail+1))
		fi
	fi
	if [ -z "$RUN" ] && [ -n "$scc" ] && command -v gdb > /dev/null; then
		$scc -g -o $OUT/g/shared-main tests/shared/main.c -L$OUT/g -lshared -Wl,-rpath,$PWD/$OUT/g
		timeout ${RIVR_TIMEOUT:-300} gdb -batch -ex "set breakpoint pending on" -ex "break lib.rv:34" -ex run -ex bt -ex "print counter" \
			$OUT/g/shared-main > $OUT/shared.gdb 2>&1
		if grep -q "#0  bump (v=5) .*lib.rv:34" $OUT/shared.gdb && grep -q "#1 .* main .*main.c" $OUT/shared.gdb \
			&& grep -q "^\$1 = 37$" $OUT/shared.gdb; then pass=$((pass+1)); else
			echo "FAIL $TARGET $OPT shared debug (gdb)"; gdb_log $OUT/shared.gdb; fail=$((fail+1))
		fi
	fi
	summary "$TARGET $OPT shared$lonly"
}

# the JIT runs on the host; the JIT of another target: rivr built for it
# (make cross), in qemu
part_jit() {
	pass=0 fail=0
	MODE=jit
	if [ -z "$RUN" ] && [ "$($RIVR --host-target)" = "$TARGET" ]; then
		run_all
		if command -v gdb > /dev/null; then
			# gdb's JIT events logged: a failure shows whether it saw the registration
			timeout ${RIVR_TIMEOUT:-300} gdb -batch -ex "set debug jit on" -ex "set breakpoint pending on" -ex "break debug.rv:5" \
				-ex run -ex bt -ex "info locals" --args $RIVR_BIN --jit -g --target $TARGET $OPT lib/sys/$TARGET.rv lib/std.rv \
				tests/debug.rv > $OUT/jit-debug.gdb 2>&1
			if grep -q "#0  inner (x=3) .*debug.rv:5" $OUT/jit-debug.gdb && grep -q "#2 .* main () .*debug.rv:13" $OUT/jit-debug.gdb \
				&& grep -q "^y = 9$" $OUT/jit-debug.gdb; then pass=$((pass+1)); else
				echo "FAIL $TARGET $OPT jit debug (gdb)"; gdb_log $OUT/jit-debug.gdb; fail=$((fail+1))
			fi
		fi
		summary "$TARGET $OPT jit"
	elif [ -n "$RUN" ] && [ "$RUN" != tests/remote.sh ] && [ -x objs/cross/$TARGET/rivr ]; then
		cpu=$(qemu_cpu_host $TARGET)
		JITRIVR="timeout ${RIVR_TIMEOUT:-300} $RUN ${cpu:+-cpu $cpu} objs/cross/$TARGET/rivr"
		run_all
		JITRIVR=
		summary "$TARGET $OPT jit (qemu)"
	fi
}

part_level() {
	pass=0 fail=0
	MODE=
	run_all
	summary "$TARGET $OPT$how"
}

# the optimized IR of tests/opt is target independent for 64-bit words (rv64,
# or the target of "// ir-target: T" for a target feature, with the options
# of "// ir-flags:"); "// asm:" lines check that target's -S listing
part_ir() {
	OUT=tmp/tests/ir
	pass=0 fail=0
	# Inlining multi-word results into a root must leave the same IR for both builds.
	if $RIVR --target x86-64 -O2 -c tests/struct_expr.rv -o $OUT/plain.o &&
		$RIVR --target x86-64 -O2 -c --verify-ir tests/struct_expr.rv -o $OUT/verified.o &&
		cmp -s $OUT/plain.o $OUT/verified.o; then
		pass=$((pass+1))
	else
		echo "FAIL ir struct_expr (--verify-ir failed or changed the object)"; fail=$((fail+1))
	fi
	for t in tests/opt/*.rv; do
		[ -e "$t" ] || continue
		n=$(basename $t .rv)
		it=$(sed -n 's,^// ir-target: *,,p' $t)
		it=${it:-rv64}
		$RIVR --target $it -O2 $(sed -n 's,^// ir-flags: *,,p' $t) --dump-ir lib/sys/$it.rv lib/std.rv $t > $OUT/$n.ir 2> $OUT/$n.cerr
		# only the test's own functions, the runtime is not checked
		own='BEGIN { while ((getline l < src) > 0) if (l ~ /^(pub )?fn /) { sub(/^(pub )?fn ([a-z0-9_*\[\]; ]+ )?/, "", l); sub(/\(.*/, "", l); keep[l] = 1 } }'
		awk -v src="$t" "$own"'
			/^fn / { name = $2; sub(/\(.*/, "", name); on = (name in keep) } on' $OUT/$n.ir > $OUT/$n.own
		: > $OUT/$n.asm
		if grep -q "^// asm" $t; then
			$RIVR --target $it -O2 $(sed -n 's,^// ir-flags: *,,p' $t) -c -S lib/sys/$it.rv lib/std.rv $t -o $OUT/$n.o 2>> $OUT/$n.cerr |
				awk -v src="$t" "$own"'
				/^[^\t.#]/ { name = $1; sub(/:.*/, "", name); on = (name in keep) } on' > $OUT/$n.asm
		fi
		if expect_ir $t $OUT/$n.own > $OUT/$n.why && expect_ir $t $OUT/$n.asm asm >> $OUT/$n.why; then pass=$((pass+1)); else
			echo "FAIL ir $n"; sed 's/^/  /' $OUT/$n.why; fail=$((fail+1))
		fi
	done
	summary "ir -O2"
}

# the list scheduler (tests/sched): function k's instructions (-S) in the
# order of "// plain: a b ..." without --cpu, of "// order:" for the model
# of "// sched: TARGET CPU", whose cycle estimate is "// cycles: B -> A"
in_order() {
	awk -v seq="$2" '/^k:/ { f = 1; next } /^[^\t.]/ { f = 0 } f { n++; if (!($1 in at)) at[$1] = n }
		END { k = split(seq, s, " "); for (i = 1; i <= k; i++) if (!(s[i] in at) || (i > 1 && at[s[i]] <= at[s[i-1]])) exit 1 }' $1
}
part_sched() {
	OUT=tmp/tests/sched
	pass=0 fail=0
	for t in tests/sched/*.rv; do
		[ -e "$t" ] || continue
		n=$(basename $t .rv)
		set -- $(sed -n 's,^// sched: *,,p' $t)
		if $RIVR --target $1 -O2 -c -S $t -o $OUT/$n.o > $OUT/$n.plain && in_order $OUT/$n.plain "$(sed -n 's,^// plain: *,,p' $t)" &&
			$RIVR --target $1 -O2 -c -S --cpu $2 --sched-stats $t -o $OUT/$n.o > $OUT/$n.s 2> $OUT/$n.stats &&
			in_order $OUT/$n.s "$(sed -n 's,^// order: *,,p' $t)" && grep -qx "k: $(sed -n 's,^// cycles: *,,p' $t) cycles" $OUT/$n.stats; then
			pass=$((pass+1))
		else
			echo "FAIL sched $n"; grep -h "^k:" $OUT/$n.stats 2> /dev/null | sed 's/^/  /'; fail=$((fail+1))
		fi
	done
	summary "sched"
}

# the sources in the layout of STYLE.md (rivr --format); the tests/err
# files with syntax errors are left out (they cannot be formatted);
# tests/format.in formatted is tests/format.expect, which stays as it is
part_format() {
	OUT=tmp/tests/format
	$RIVR --format --check $(find lib tests -name "*.rv" | sort) > $OUT/differ 2> $OUT/err
	# alone as in the set: generics of other files decide no file's layout
	for f in tests/int64.rv tests/memop.rv tests/genericmod.rv; do
		$RIVR --format --check $f >> $OUT/differ 2>> $OUT/err
	done
	$RIVR --format tests/format.in > $OUT/format.out 2>> $OUT/err && cmp -s $OUT/format.out tests/format.expect ||
		echo tests/format.in >> $OUT/differ
	$RIVR --format --check tests/format.expect >> $OUT/differ 2>> $OUT/err
	if [ -s $OUT/differ ] || grep ": error: " $OUT/err | grep -qv "^tests/err/"; then
		echo "FAIL format"; sed 's/^/  /' $OUT/differ; grep ": error: " $OUT/err | grep -v "^tests/err/" | sed 's/^/  /'
		total_fail=$((total_fail+1))
	else
		echo "format: $(find lib tests -name "*.rv" | wc -l) files checked"
	fi
}

# one job: TARGET/STEP+STEP..., a step OPT:PART; the target "-" for the
# target-independent parts
run_job() {
	TARGET=${1%%/*}
	steps=$(printf "%s\n" "${1#*/}" | tr + ' ')
	if [ "$TARGET" != - ]; then
		RUN=$(runner $TARGET)
		case $RUN in -) how=" (compile only)" ;; tests/narrow.sh) how=" (narrow mode)" ;; *) how= ;; esac
	fi
	for s in $steps; do
		OPT=${s%%:*} OUT=tmp/tests/$TARGET$OPT
		cpu=$(qemu_cpu $TARGET)
		if [ -n "$cpu" ]; then export QEMU_CPU=$cpu; else unset QEMU_CPU; fi
		part_${s#*:}
	done
}

# a job of a parallel run
if [ -n "$RIVR_JOB" ]; then
	total_pass=0 total_fail=0
	run_job $RIVR_JOB
	echo "$total_pass $total_fail" > $RIVR_RES
	exit
fi

# REMOTE=user@host runs its target's programs on that machine instead of qemu
# or the host (EXTS: the extensions it has for the ext mode)
[ -n "$REMOTE" ] && { REMOTE_M=$(tests/remote.sh -m) || exit 1; export REMOTE REMOTE_M; }
# a remote CPU's extensions for the ext mode unless EXTS names them: Alpha's
# by its model (the AMASK bits: MVI from the 21164PC, FIX and MVI on the
# 21264, its HRM table 2-15, CIX from the 21264A; none: no ext mode there)
if [ -n "$REMOTE" ] && [ -z "${EXTS+x}" ] && [ "$REMOTE_M" = alpha ]; then
	case $(tests/remote.sh -c) in PCA56 | PCA57) EXTS=mvi ;; EV6) EXTS=fix,mvi ;; EV67 | EV68* | EV69 | EV7*) EXTS=fix,cix,mvi ;; *) REMOTE_NOEXT=1 ;; esac
	export EXTS REMOTE_NOEXT
fi

# the freestanding avr programs run through tests/avrrun.cc (the exit code
# from USART1)
case " $TARGETS " in *" avr "*)
	[ build/avrrun -nt tests/avrrun.cc ] || ${CXX:-g++} -O2 -Wall -o build/avrrun tests/avrrun.cc || exit 1 ;;
esac
case " $TARGETS " in *" bfin "*)
	[ build/bfinrun -nt tests/bfinrun.cc ] || ${CXX:-g++} -O2 -std=c++17 -Wall -o build/bfinrun tests/bfinrun.cc || exit 1 ;;
esac

# the jobs in the order of the sequential run; a remote target's in one job,
# its machine runs one program at a time
jobs=
for TARGET in $TARGETS; do
	steps=
	for OPT in $OPTS; do
		rm -rf tmp/tests/$TARGET$OPT
		mkdir -p tmp/tests/$TARGET$OPT
		for p in plain base soft pic cpu ext obj shared jit; do steps="$steps${steps:++}$OPT:$p"; done
	done
	for OPT in $LEVELS; do
		rm -rf tmp/tests/$TARGET$OPT
		mkdir -p tmp/tests/$TARGET$OPT
		steps="$steps${steps:++}$OPT:level"
	done
	if [ "$(runner $TARGET)" = tests/remote.sh ]; then
		jobs="$jobs $TARGET/$steps"
	else
		for s in $(printf "%s\n" "$steps" | tr + ' '); do jobs="$jobs $TARGET/$s"; done
	fi
done
for p in ir sched format; do
	rm -rf tmp/tests/$p
	mkdir -p tmp/tests/$p
	jobs="$jobs -/:$p"
done
total_pass=0 total_fail=0

# JOBS jobs at once (default: all), each target's lines printed together
# when its last job ends; JOBS=1 runs them one after another as they print
set -- $jobs
JOBS=${JOBS:-$#}
if [ "$JOBS" -le 1 ]; then
	for j; do run_job $j; done
else
	D=tmp/tests/jobs
	rm -rf $D
	mkdir -p $D
	# the jobs report their end by their number on a FIFO
	mkfifo $D/done && exec 3<> $D/done || exit 1
	# a job is this script in a session of its own (no terminal), its wrapper
	# ends it with all its processes and reports its end
	trap 'k=0; while [ $k -lt $started ]; do k=$((k+1)); eval p=\$pid$k; [ -n "$p" ] && kill $p; done 2> /dev/null; wait; exit 130' INT TERM HUP
	started=0 running=0 ended=0
	while [ $ended -lt $# ]; do
		while [ $running -lt $JOBS ] && [ $started -lt $# ]; do
			started=$((started+1))
			eval j=\${$started}
			( trap 'kill -TERM -$! 2> /dev/null; exit 1' INT TERM HUP
				RIVR_JOB=$j RIVR_RES=$D/$started.res setsid -w tests/${0##*/} > $D/$started.log 2>&1 < /dev/null 3>&- &
				wait $!; echo $started >&3 ) &
			eval pid$started=$!
			running=$((running+1))
		done
		read -r k <&3
		eval pid$k=
		running=$((running-1)) ended=$((ended+1))
		# a target's lines when all its jobs ended, in their order
		eval j=\${$k}
		g=${j%%/*} all=
		i=0
		for j; do
			i=$((i+1))
			[ "${j%%/*}" = "$g" ] || continue
			[ $i -le $started ] && eval "[ -z \"\$pid$i\" ]" || { all=; break; }
			all="$all $i"
		done
		for i in $all; do
			cat $D/$i.log
			if [ -f $D/$i.res ]; then
				read -r p f < $D/$i.res
				total_pass=$((total_pass+p)) total_fail=$((total_fail+f))
			else
				eval j=\${$i}
				echo "FAIL job $j (aborted)"; total_fail=$((total_fail+1))
			fi
		done
	done
	exec 3<&-
	rm -rf $D
fi
echo "total: $total_pass passed, $total_fail failed"
[ $total_fail = 0 ]
