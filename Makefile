# rivr - minimal compiler and code generator
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

CXX ?= g++
CXXFLAGS ?= -O2 -g
CXXFLAGS += -I. -Icomp -std=c++17 -Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-asynchronous-unwind-tables

ALL_BACKENDS := alpha arm arm32 avr bfin hppa i860 ia64 m68k mips ppc riscv sh sparc x86
BACKENDS ?= $(ALL_BACKENDS)
CXXFLAGS += $(addprefix -DRIVR_BACKEND_,$(shell echo $(BACKENDS) | tr a-z A-Z))

SRC := $(shell find comp front -name "*.cc" | sort) \
       $(sort $(wildcard codegen/*.cc)) \
       $(sort $(foreach b,$(BACKENDS),$(wildcard codegen/$(b)/*.cc)))
# the build tree: build, or objs/cross/T for other hosts
BUILD ?= build
OBJ := $(SRC:%.cc=$(BUILD)/%.o)

all: $(BUILD)/rivr

$(BUILD)/rivr: $(OBJ)
	$(CXX) $(LDFLAGS) -o $@ $^

$(BUILD)/%.o: %.cc
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c -o $@ $<

# -O2 in every mode; test-all also -O0, -O1 and -O3 (before releases)
test: build/rivr
	tests/run.sh

test-all: build/rivr
	ALL=1 tests/run.sh

# the Unix tool ports (cut, sort, tr) against GNU's output, on the host
test-tools: build/rivr
	tests/tools/run.sh

# the math library's errors in ulps against the host's libm (TARGET=i386: x87)
ulp: build/rivr
	tests/libm/ulp.sh

# SHA-256 of lib/std/crypto/sha.rv against C (cc -O2, tcc), Dhrystone
# and the kernel suites against gcc and tcc (where installed) on the host
BENCH_OPT ?= -O2
# REMOTE=user@host runs them on that machine (PIN=cpu for one core)
bench: build/rivr
ifdef REMOTE
	RIVR=build/rivr BENCH_OPT="$(BENCH_OPT)" REMOTE=$(REMOTE) PIN=$(PIN) tests/bench/remote.sh
else
	@mkdir -p build/bench
	RIVR=build/rivr BENCH_OPT="$(BENCH_OPT)" tests/bench/sha256.sh
	RIVR=build/rivr BENCH_OPT="$(BENCH_OPT)" tests/bench/dhrystone.sh
	RIVR=build/rivr BENCH_OPT="$(BENCH_OPT)" tests/bench/kernels.sh
endif

bench-deflate: build/rivr
	@mkdir -p build/bench
	RIVR=build/rivr BENCH_OPT="$(BENCH_OPT)" tests/bench/deflate.sh

# rivr built statically for other hosts: tests/run.sh runs their JIT under
# qemu (objs/cross/T/rivr --jit); T2's cross toolchains by default
T2 ?= /srv/t2/build
CROSS_arm64 ?= $(T2)/arm64-desktop-26.9-desktop-arm64-linux/TOOLCHAIN/cross/bin/aarch64-t2-linux-gnu-g++
CROSS_rv64 ?= $(T2)/riscv64-rva23-desktop-26.9-desktop-riscv64-rva23-linux/TOOLCHAIN/cross/bin/riscv64-t2-linux-gnu-g++
CROSS_ppc64be ?= $(T2)/ppc64-desktop-26.9-desktop-powerpc64-power4-linux/TOOLCHAIN/cross/bin/powerpc64-t2-linux-gnu-g++
CROSS_ppc ?= $(CROSS_ppc64be) -m32 -mcpu=750
CROSS_ia64 ?= $(T2)/ia64-desktop-26.8-desktop-ia64-itanium2-linux/TOOLCHAIN/cross/bin/ia64-t2-linux-gnu-g++
CROSS_mips64 ?= $(T2)/mips64-desktop-26.10-desktop-mips64-EB-r5000-linux/TOOLCHAIN/cross/bin/mips64-t2-linux-gnuabi64-g++
# (ppc is left out: T2's 32-bit libstdc++ needs POWER4 instructions, fcfid,
# which no qemu-ppc CPU has; ppc64 has no little-endian toolchain)
CROSS_arm ?= $(T2)/armv7-desktop-26.8.15-desktop-arm-gnueabi-armv7-a-linux/TOOLCHAIN/cross/bin/armv7-t2-linux-gnueabihf-g++ -marm
# i386: the host compiler in 32-bit mode
CROSS_i386 ?= $(CXX) -m32
CROSS_TARGETS ?= arm64 rv64 ppc64be ia64 arm mips64 i386
cross:
	$(foreach t,$(CROSS_TARGETS),$(MAKE) BUILD=objs/cross/$(t) CXX="$(CROSS_$(t))" LDFLAGS=-static objs/cross/$(t)/rivr &&) true

clean:
	rm -rf build tmp

.PHONY: all test test-all test-tools ulp bench bench-deflate cross clean

-include $(OBJ:.o=.d)
