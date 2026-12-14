// rivr - RISC-V 64 frame layout, branch relaxation and binary encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "riscv.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace riscv {

const OpInfo info[] = {
    {"add", F_R, 0x33, 0, 0},
    {"sub", F_R, 0x33, 0, 0x20},
    {"sll", F_R, 0x33, 1, 0},
    {"slt", F_R, 0x33, 2, 0},
    {"sltu", F_R, 0x33, 3, 0},
    {"xor", F_R, 0x33, 4, 0},
    {"srl", F_R, 0x33, 5, 0},
    {"sra", F_R, 0x33, 5, 0x20},
    {"or", F_R, 0x33, 6, 0},
    {"and", F_R, 0x33, 7, 0},
    {"mul", F_R, 0x33, 0, 1},
    {"mulh", F_R, 0x33, 1, 1},
    {"mulhu", F_R, 0x33, 3, 1},
    {"div", F_R, 0x33, 4, 1},
    {"divu", F_R, 0x33, 5, 1},
    {"rem", F_R, 0x33, 6, 1},
    {"remu", F_R, 0x33, 7, 1},
    {"addi", F_I, 0x13, 0, 0},
    {"slti", F_I, 0x13, 2, 0},
    {"sltiu", F_I, 0x13, 3, 0},
    {"xori", F_I, 0x13, 4, 0},
    {"ori", F_I, 0x13, 6, 0},
    {"andi", F_I, 0x13, 7, 0},
    {"addiw", F_I, 0x1b, 0, 0},
    {"slli", F_SH, 0x13, 1, 0},
    {"srli", F_SH, 0x13, 5, 0},
    {"srai", F_SH, 0x13, 5, 0x10},
    {"lb", F_LD, 0x03, 0, 0},
    {"lh", F_LD, 0x03, 1, 0},
    {"lw", F_LD, 0x03, 2, 0},
    {"ld", F_LD, 0x03, 3, 0},
    {"lbu", F_LD, 0x03, 4, 0},
    {"lhu", F_LD, 0x03, 5, 0},
    {"lwu", F_LD, 0x03, 6, 0},
    {"sb", F_S, 0x23, 0, 0},
    {"sh", F_S, 0x23, 1, 0},
    {"sw", F_S, 0x23, 2, 0},
    {"sd", F_S, 0x23, 3, 0},
    {"beq", F_B, 0x63, 0, 0},
    {"bne", F_B, 0x63, 1, 0},
    {"blt", F_B, 0x63, 4, 0},
    {"bge", F_B, 0x63, 5, 0},
    {"bltu", F_B, 0x63, 6, 0},
    {"bgeu", F_B, 0x63, 7, 0},
    {"lui", F_U, 0x37, 0, 0},
    {"auipc", F_U, 0x17, 0, 0},
    {"jal", F_JAL, 0x6f, 0, 0},
    {"jalr", F_JALR, 0x67, 0, 0},
    {"ecall", F_SYS, 0x73, 0, 0},
    {"prefetch", F_P, 0x13, 6, 0},
    {"flw", F_LD, 0x07, 2, 0},
    {"fld", F_LD, 0x07, 3, 0},
    {"fsw", F_S, 0x27, 2, 0},
    {"fsd", F_S, 0x27, 3, 0},
    {"flh", F_LD, 0x07, 1, 0},
    {"fsh", F_S, 0x27, 1, 0},
    // OP-FP: f3 is the rounding mode or function, f7 the funct5 field
    {"fadd", F_FP, 0x53, 7, 0x00},
    {"fsub", F_FP, 0x53, 7, 0x01},
    {"fmul", F_FP, 0x53, 7, 0x02},
    {"fdiv", F_FP, 0x53, 7, 0x03},
    {"fsgnjn", F_FP, 0x53, 1, 0x04},
    {"fsqrt", F_FP, 0x53, 7, 0x0B},
    {"fsgnjx", F_FP, 0x53, 2, 0x04},
    {"fmadd", F_R4, 0x43, 7, 0},
    {"feq", F_FP, 0x53, 2, 0x14},
    {"flt", F_FP, 0x53, 1, 0x14},
    {"fle", F_FP, 0x53, 0, 0x14},
    {"fcvt.f.f", F_FP, 0x53, 7, 0x08},
    {"fcvt.f.i", F_FP, 0x53, 7, 0x1A},
    {"fcvt.i.f", F_FP, 0x53, 1, 0x18},
    {"fmv.f.x", F_FP, 0x53, 0, 0x1E},
    {"fmv.x.f", F_FP, 0x53, 0, 0x1C},
    {"fli", F_FP, 0x53, 0, 0x1E},
    {"fround", F_FP, 0x53, 0, 0x08},
    {"addw", F_R, 0x3b, 0, 0},
    {"subw", F_R, 0x3b, 0, 0x20},
    {"mulw", F_R, 0x3b, 0, 1},
    {"slliw", F_SH, 0x1b, 1, 0},
    {"srliw", F_SH, 0x1b, 5, 0},
    {"sraiw", F_SH, 0x1b, 5, 0x10},
    {"sllw", F_R, 0x3b, 1, 0},
    {"srlw", F_R, 0x3b, 5, 0},
    {"sraw", F_R, 0x3b, 5, 0x20},
    {"divw", F_R, 0x3b, 4, 1},
    {"divuw", F_R, 0x3b, 5, 1},
    {"remw", F_R, 0x3b, 6, 1},
    {"remuw", F_R, 0x3b, 7, 1},
    {"rol", F_R, 0x33, 1, 0x30},
    {"ror", F_R, 0x33, 5, 0x30},
    {"rori", F_SH, 0x13, 5, 0x18},
    {"rolw", F_R, 0x3b, 1, 0x30},
    {"rorw", F_R, 0x3b, 5, 0x30},
    {"roriw", F_SH, 0x1b, 5, 0x18},
    {"andn", F_R, 0x33, 7, 0x20},
    {"czero.eqz", F_R, 0x33, 5, 0x07},
    {"czero.nez", F_R, 0x33, 7, 0x07},
    {"orn", F_R, 0x33, 6, 0x20},
    {"xnor", F_R, 0x33, 4, 0x20},
    {"rev8", F_R1, 0x13, 5, 0x35, 0x18},
    {"sext.b", F_R1, 0x13, 1, 0x30, 0x04},
    {"sext.h", F_R1, 0x13, 1, 0x30, 0x05},
    {"zext.h", F_R1, 0x3b, 4, 0x04, 0},
    {"clz", F_R1, 0x13, 1, 0x30, 0x00},
    {"clzw", F_R1, 0x1b, 1, 0x30, 0x00},
    {"ctz", F_R1, 0x13, 1, 0x30, 0x01},
    {"ctzw", F_R1, 0x1b, 1, 0x30, 0x01},
    {"cpop", F_R1, 0x13, 1, 0x30, 0x02},
    {"cpopw", F_R1, 0x1b, 1, 0x30, 0x02},
    {"clmul", F_R, 0x33, 1, 0x05},
    {"clmulh", F_R, 0x33, 3, 0x05},
    {"min", F_R, 0x33, 4, 0x05},
    {"minu", F_R, 0x33, 5, 0x05},
    {"max", F_R, 0x33, 6, 0x05},
    {"maxu", F_R, 0x33, 7, 0x05},
    {"add.uw", F_R, 0x3b, 0, 0x04},
    {"sh1add", F_R, 0x33, 2, 0x10},
    {"sh2add", F_R, 0x33, 4, 0x10},
    {"sh3add", F_R, 0x33, 6, 0x10},
    {"sh1add.uw", F_R, 0x3b, 2, 0x10},
    {"sh2add.uw", F_R, 0x3b, 4, 0x10},
    {"sh3add.uw", F_R, 0x3b, 6, 0x10},
    {"slli.uw", F_SH, 0x1b, 1, 0x02},
    // Zbs (Bit-Manipulation ISA-extensions 1.0.0): f7 is funct6 in the immediate forms
    {"bset", F_R, 0x33, 1, 0x14},
    {"bclr", F_R, 0x33, 1, 0x24},
    {"binv", F_R, 0x33, 1, 0x34},
    {"bext", F_R, 0x33, 5, 0x24},
    {"bseti", F_SH, 0x13, 1, 0x0a},
    {"bclri", F_SH, 0x13, 1, 0x12},
    {"binvi", F_SH, 0x13, 1, 0x1a},
    {"bexti", F_SH, 0x13, 5, 0x12},
    // f3: the width of loads and stores, the OP-V category of arithmetic; f7: funct6
    {"vsetvli", F_VSET, 0x57, 7, 0},
    {"vle8.v", F_VL, 0x07, 0, 0},
    {"vle16.v", F_VL, 0x07, 5, 0},
    {"vle32.v", F_VL, 0x07, 6, 0},
    {"vle64.v", F_VL, 0x07, 7, 0},
    {"vse8.v", F_VS, 0x27, 0, 0},
    {"vse16.v", F_VS, 0x27, 5, 0},
    {"vse32.v", F_VS, 0x27, 6, 0},
    {"vse64.v", F_VS, 0x27, 7, 0},
    {"vadd.vv", F_V, 0x57, 0, 0x00},
    {"vsub.vv", F_V, 0x57, 0, 0x02},
    {"vand.vv", F_V, 0x57, 0, 0x09},
    {"vor.vv", F_V, 0x57, 0, 0x0a},
    {"vxor.vv", F_V, 0x57, 0, 0x0b},
    {"vmul.vv", F_V, 0x57, 2, 0x25},
    {"vsaddu.vv", F_V, 0x57, 0, 0x20},
    {"vmin.vv", F_V, 0x57, 0, 0x05},
    {"vmax.vv", F_V, 0x57, 0, 0x07},
    {"vminu.vv", F_V, 0x57, 0, 0x04},
    {"vmaxu.vv", F_V, 0x57, 0, 0x06},
    {"vadd.vx", F_V, 0x57, 4, 0x00},
    {"vsub.vx", F_V, 0x57, 4, 0x02},
    {"vrsub.vx", F_V, 0x57, 4, 0x03},
    {"vand.vx", F_V, 0x57, 4, 0x09},
    {"vor.vx", F_V, 0x57, 4, 0x0a},
    {"vxor.vx", F_V, 0x57, 4, 0x0b},
    {"vmul.vx", F_V, 0x57, 6, 0x25},
    {"vsaddu.vx", F_V, 0x57, 4, 0x20},
    {"vmin.vx", F_V, 0x57, 4, 0x05},
    {"vmax.vx", F_V, 0x57, 4, 0x07},
    {"vminu.vx", F_V, 0x57, 4, 0x04},
    {"vmaxu.vx", F_V, 0x57, 4, 0x06},
    {"vsll.vx", F_V, 0x57, 4, 0x25},
    {"vsrl.vx", F_V, 0x57, 4, 0x28},
    {"vsra.vx", F_V, 0x57, 4, 0x29},
    {"vadd.vi", F_V, 0x57, 3, 0x00},
    {"vand.vi", F_V, 0x57, 3, 0x09},
    {"vor.vi", F_V, 0x57, 3, 0x0a},
    {"vxor.vi", F_V, 0x57, 3, 0x0b},
    {"vsaddu.vi", F_V, 0x57, 3, 0x20},
    {"vrsub.vi", F_V, 0x57, 3, 0x03},
    {"vsll.vi", F_V, 0x57, 3, 0x25},
    {"vsrl.vi", F_V, 0x57, 3, 0x28},
    {"vsra.vi", F_V, 0x57, 3, 0x29},
    {"vror.vi", F_V, 0x57, 3, 0x14},
    {"vfadd.vv", F_V, 0x57, 1, 0x00},
    {"vfsub.vv", F_V, 0x57, 1, 0x02},
    {"vfmul.vv", F_V, 0x57, 1, 0x24},
    {"vfdiv.vv", F_V, 0x57, 1, 0x20},
    {"vfmin.vv", F_V, 0x57, 1, 0x04},
    {"vfmax.vv", F_V, 0x57, 1, 0x06},
    {"vfsgnjn.vv", F_V, 0x57, 1, 0x09},
    {"vfsgnjx.vv", F_V, 0x57, 1, 0x0A},
    {"vfsqrt.v", F_VM, 0x57, 1, 0x13, 0},
    {"vfadd.vf", F_V, 0x57, 5, 0x00},
    {"vfsub.vf", F_V, 0x57, 5, 0x02},
    {"vfrsub.vf", F_V, 0x57, 5, 0x27},
    {"vfmul.vf", F_V, 0x57, 5, 0x24},
    {"vfdiv.vf", F_V, 0x57, 5, 0x20},
    {"vfrdiv.vf", F_V, 0x57, 5, 0x21},
    {"vfmin.vf", F_V, 0x57, 5, 0x04},
    {"vfmax.vf", F_V, 0x57, 5, 0x06},
    {"vfmacc.vv", F_V, 0x57, 1, 0x2C},
    {"vfmacc.vf", F_V, 0x57, 5, 0x2C},
    {"vfwmacc.vv", F_V, 0x57, 1, 0x3C},
    {"vfwmul.vv", F_V, 0x57, 1, 0x38},
    {"vmacc.vv", F_V, 0x57, 2, 0x2D},
    {"vmacc.vx", F_V, 0x57, 6, 0x2D},
    {"vnmsac.vv", F_V, 0x57, 2, 0x2F},
    {"vnmsac.vx", F_V, 0x57, 6, 0x2F},
    {"vwaddu.vv", F_V, 0x57, 2, 0x30},
    {"vwadd.vv", F_V, 0x57, 2, 0x31},
    {"vwsubu.vv", F_V, 0x57, 2, 0x32},
    {"vwsub.vv", F_V, 0x57, 2, 0x33},
    {"vwmulu.vv", F_V, 0x57, 2, 0x38},
    {"vwmulu.vx", F_V, 0x57, 6, 0x38},
    {"vwmul.vv", F_V, 0x57, 2, 0x3B},
    {"vwmul.vx", F_V, 0x57, 6, 0x3B},
    {"vwmaccu.vv", F_V, 0x57, 2, 0x3C},
    {"vwmaccu.vx", F_V, 0x57, 6, 0x3C},
    {"vwmacc.vv", F_V, 0x57, 2, 0x3D},
    {"vwmacc.vx", F_V, 0x57, 6, 0x3D},
    {"vmv.v.x", F_VU, 0x57, 4, 0x17},
    {"vfmv.v.f", F_VU, 0x57, 5, 0x17},
    {"vmv1r.v", F_V, 0x57, 3, 0x27},
    {"vmseq.vv", F_V, 0x57, 0, 0x18},
    {"vmseq.vx", F_V, 0x57, 4, 0x18},
    {"vmseq.vi", F_V, 0x57, 3, 0x18},
    {"vmsne.vi", F_V, 0x57, 3, 0x19},
    {"vmsne.vv", F_V, 0x57, 0, 0x19},
    {"vmsne.vx", F_V, 0x57, 4, 0x19},
    {"vmv.v.i", F_V, 0x57, 3, 0x17},
    {"vmerge.vim", F_V, 0x57, 3, 0x17},
    {"vadd.vi", F_V, 0x57, 3, 0x00},
    {"vcpop.m", F_VM, 0x57, 2, 0x10, 16},
    {"vmsbf.m", F_VM, 0x57, 2, 0x14, 1},
    {"vid.v", F_VM, 0x57, 2, 0x14, 17},
    {"vle8ff.v", F_VL, 0x07, 0, 0, 16},
    {"vle16ff.v", F_VL, 0x07, 5, 0, 16},
    {"vle32ff.v", F_VL, 0x07, 6, 0, 16},
    {"vle64ff.v", F_VL, 0x07, 7, 0, 16},
    {"csrr.vl", F_I, 0x73, 2, 0},
    {"vzext.vf2", F_VM, 0x57, 2, 0x12, 6},
    {"vzext.vf4", F_VM, 0x57, 2, 0x12, 4},
    {"vzext.vf8", F_VM, 0x57, 2, 0x12, 2},
    {"vsext.vf2", F_VM, 0x57, 2, 0x12, 7},
    {"vsext.vf4", F_VM, 0x57, 2, 0x12, 5},
    {"vsext.vf8", F_VM, 0x57, 2, 0x12, 3},
    {"vfwcvt.f.f.v", F_VM, 0x57, 1, 0x12, 12},
    {"vfncvt.f.f.w", F_VM, 0x57, 1, 0x12, 20},
    {"vnsrl.wi", F_V, 0x57, 3, 0x2C},
    {"vnsrl.wx", F_V, 0x57, 4, 0x2C},
    {"vnclipu.wi", F_V, 0x57, 3, 0x2E},
    {"vmslt.vv", F_V, 0x57, 0, 0x1B},
    {"vmslt.vx", F_V, 0x57, 4, 0x1B},
    {"vmsltu.vv", F_V, 0x57, 0, 0x1A},
    {"vmsltu.vx", F_V, 0x57, 4, 0x1A},
    {"vmsle.vv", F_V, 0x57, 0, 0x1D},
    {"vmsle.vx", F_V, 0x57, 4, 0x1D},
    {"vmsle.vi", F_V, 0x57, 3, 0x1D},
    {"vmsleu.vv", F_V, 0x57, 0, 0x1C},
    {"vmsleu.vx", F_V, 0x57, 4, 0x1C},
    {"vmsleu.vi", F_V, 0x57, 3, 0x1C},
    {"vmsgt.vx", F_V, 0x57, 4, 0x1F},
    {"vmsgt.vi", F_V, 0x57, 3, 0x1F},
    {"vmsgtu.vx", F_V, 0x57, 4, 0x1E},
    {"vmsgtu.vi", F_V, 0x57, 3, 0x1E},
    {"vmfeq.vv", F_V, 0x57, 1, 0x18},
    {"vmfeq.vf", F_V, 0x57, 5, 0x18},
    {"vmfne.vv", F_V, 0x57, 1, 0x1C},
    {"vmfne.vf", F_V, 0x57, 5, 0x1C},
    {"vmflt.vv", F_V, 0x57, 1, 0x1B},
    {"vmflt.vf", F_V, 0x57, 5, 0x1B},
    {"vmfle.vv", F_V, 0x57, 1, 0x19},
    {"vmfle.vf", F_V, 0x57, 5, 0x19},
    {"vmfgt.vf", F_V, 0x57, 5, 0x1D},
    {"vmfge.vf", F_V, 0x57, 5, 0x1F},
    {"vfcvt.f.x.v", F_VM, 0x57, 1, 0x12, 3},
    {"vfcvt.f.xu.v", F_VM, 0x57, 1, 0x12, 2},
    {"vfcvt.rtz.x.f.v", F_VM, 0x57, 1, 0x12, 7},
    {"vfcvt.rtz.xu.f.v", F_VM, 0x57, 1, 0x12, 6},
    {"vredsum.vs", F_V, 0x57, 2, 0x00},
    {"vredand.vs", F_V, 0x57, 2, 0x01},
    {"vredor.vs", F_V, 0x57, 2, 0x02},
    {"vredxor.vs", F_V, 0x57, 2, 0x03},
    {"vwredsumu.vs", F_V, 0x57, 0, 0x30},
    {"vmv.s.x", F_VU, 0x57, 6, 0x10},
    {"vmv.x.s", F_VM, 0x57, 2, 0x10, 0},
    {"vfredusum.vs", F_V, 0x57, 1, 0x01},
    {"vfredosum.vs", F_V, 0x57, 1, 0x03},
    {"vfmv.s.f", F_VU, 0x57, 5, 0x10},
    {"vfmv.f.s", F_VM, 0x57, 1, 0x10, 0},
    {"vslide1up.vx", F_V, 0x57, 6, 0x0E},
    {"vfslide1up.vf", F_V, 0x57, 5, 0x0E},
    {"vslidedown.vi", F_V, 0x57, 3, 0x0F},
    {"vlse8.v", F_VLS, 0x07, 0, 0},
    {"vlse16.v", F_VLS, 0x07, 5, 0},
    {"vlse32.v", F_VLS, 0x07, 6, 0},
    {"vlse64.v", F_VLS, 0x07, 7, 0},
    {"vsse8.v", F_VSS, 0x27, 0, 0},
    {"vsse16.v", F_VSS, 0x27, 5, 0},
    {"vsse32.v", F_VSS, 0x27, 6, 0},
    {"vsse64.v", F_VSS, 0x27, 7, 0},
    {"mv", F_P, 0, 0, 0},
    {"la", F_P, 0, 0, 0},
    {"j", F_P, 0, 0, 0},
    {"call", F_P, 0, 0, 0},
    {"ret", F_P, 0, 0, 0},
    {"entry", F_P, 0, 0, 0},
    {"fmv", F_P, 0, 0, 0},
    {"lab", F_P, 0, 0, 0},
    {"jr", F_P, 0, 0, 0},
    {"callr", F_P, 0, 0, 0},
    {"laf", F_P, 0, 0, 0},
    {"tail", F_P, 0, 0, 0},
};
static_assert(countof(info) == OP_COUNT, "a row per operation");

static const char* fpNames[] = {
    "ft0",
    "ft1",
    "ft2",
    "ft3",
    "ft4",
    "ft5",
    "ft6",
    "ft7",
    "fs0",
    "fs1",
    "fa0",
    "fa1",
    "fa2",
    "fa3",
    "fa4",
    "fa5",
    "fa6",
    "fa7",
    "fs2",
    "fs3",
    "fs4",
    "fs5",
    "fs6",
    "fs7",
    "fs8",
    "fs9",
    "fs10",
    "fs11",
    "ft8",
    "ft9",
    "ft10",
    "ft11",
};

static const char* abiNames[] = {
    "zero",
    "ra",
    "sp",
    "gp",
    "tp",
    "t0",
    "t1",
    "t2",
    "s0",
    "s1",
    "a0",
    "a1",
    "a2",
    "a3",
    "a4",
    "a5",
    "a6",
    "a7",
    "s2",
    "s3",
    "s4",
    "s5",
    "s6",
    "s7",
    "s8",
    "s9",
    "s10",
    "s11",
    "t3",
    "t4",
    "t5",
    "t6",
};

bool RISCV::enableExt(std::string_view name) {
  static const ExtEntry exts[] = {
      {"zba", EXT_ZBA, 0},
      {"zbb", EXT_ZBB, FT_ROT32 | FT_ROT64 | FT_BSWAP | FT_CLZ | FT_CTZ | FT_POPCNT | FT_MINMAX | FT_ABS},
      {"zbc", EXT_ZBC, FT_CLMUL},
      {"zbs", EXT_ZBS, 0},
      {"zicond", EXT_ZICOND, FT_SELECT},
      {"zicbop", EXT_ZICBOP, FT_PREFETCH},
      {"zfa", EXT_ZFA, FT_FROUND},
      {"zfhmin", 0, FT_F16CVT},
      {"zfh", 0, FT_F16CVT | FT_F16},
      {"zicclsm", 0, FT_MISALIGNED},
      {"zvfhmin", EXT_ZVFHMIN, 0},
      {"zvfh", EXT_ZVFHMIN | EXT_ZVFH, FT_F16CVT},
  };
  bool all = name == "all", hit = enableExtTable(name, exts, countof(exts));
  if (ext & EXT_ZBA)
    shAdd = 0xe;
  // scalable vectors: integer lanes of 8 to 64 bits, f32 and f64; lane
  // compares into v0 and fault-only-first loads for search loops
  if (all || name == "v" || name == "zvbb" || name == "xtheadvector") {
    hit = true;
    if (name == "xtheadvector") {
      ext = (ext & ~(EXT_ZVBB | EXT_ZVFHMIN | EXT_ZVFH)) | EXT_XTHEADVECTOR;
      vec.caps[6] = 0;
    } else {
      ext &= ~EXT_XTHEADVECTOR;
    }
    ext |= EXT_V;
    features |= FT_VEC;
    vec.partial = true;
    vec.ff = true;
    vec.slp = !(ext & EXT_XTHEADVECTOR);
    vec.regs = 31;
    vec.seg = 8;  // strided vlse and vsse per field
    vec.segUsed = true;
    // a word from the lanes (vcpop.m, csrr vl): measured on the SpacemiT
    // X100, UTF-8 validation of mixed text best from 18 scalar steps on
    vec.xfer = 32;
    for (u32 k = 0; k < 4; k++)
      vec.caps[k] = VC_INT | VC_MUL | VC_CMP | VC_LT | VC_LTU | VC_USAT | VC_SMIN | VC_UMIN | VC_RED | VC_IOTA | (k ? (u32)VC_WIDEN : 0u);
    vec.caps[4] = vec.caps[5] = VC_FLOAT | VC_FSQRT | VC_FMA | VC_RED | VC_FMIN | VC_LOGIC | VC_CMP | VC_LT |
                                (ext & EXT_XTHEADVECTOR ? 0u : (u32)(VC_CVT | VC_OREDF));
  }
  // vector rotates
  if (all || name == "zvbb") {
    ext |= EXT_ZVBB;
    for (u32 k = 0; k < 4; k++)
      vec.caps[k] |= VC_ROT;
  }
  if ((ext & EXT_V) && !(ext & EXT_XTHEADVECTOR) && (ext & EXT_ZVFHMIN))
    vec.caps[4] |= VC_HALF;
  if ((ext & EXT_V) && !(ext & EXT_XTHEADVECTOR) && (ext & EXT_ZVFH))
    vec.caps[6] = VC_FLOAT | VC_FSQRT | VC_FMA | VC_RED | VC_FMIN | VC_LOGIC | VC_CMP | VC_LT;
  // compressed instructions: the emitter shortens what has a 16-bit form
  if (all || name == "c") {
    hit = true;
    ext |= EXT_C;
    elfFlags |= 1;  // EF_RISCV_RVC
    // most 16-bit forms reach x8..x15 and f8..f15 only: a0..a5, fa0..fa5 first
    static const u32 corder[] = {15, 14, 13, 12, 11, 10, 28, 29, 30, 31, 17, 16,
                                 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 8};
    static const u32 cforder[] = {15, 14, 13, 12, 11, 10, 0, 1, 2, 3, 4, 5, 6, 7, 28, 29, 17, 16,
                                  8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
    ri.order[RC_INT].clear();
    for (u32 r : corder)
      ri.order[RC_INT].push(r);
    ri.order[RC_FP].clear();
    for (u32 r : cforder)
      ri.order[RC_FP].push(F0 + r);
    for (u32 r = 8; r < 16; r++) {
      ri.spread.set(r);
      ri.spread.set(F0 + r);
    }
  }
  return hit;
}

RISCV::RISCV(bool krnl) {
  this->krnl = krnl;
  name = krnl ? "rv64-krnl" : "rv64";
  dwarfSP = SP;
  dwarfRA = RA;
  elfMachine = 243;  // EM_RISCV
  abiExt = ABI_EXT_SEXT32;
  cc = CC_LP64D;
  features = FT_MUL | FT_DIV | FT_REM | FT_FSQRT | FT_FMA | FT_FMOVE | FT_FDIV | FT_MULHS;  // RV64G (C: baseExts); Zbb adds rotates and byte reversal
  features |= FT_DIV32;                                                                     // divw, divuw, remw, remuw
  addr.dispLo = -2048;
  addr.dispHi = 2047;
  elfAbs32 = 1;     // R_RISCV_32
  elfAbsWord = 2;   // R_RISCV_64
  elfRelative = 3;  // R_RISCV_RELATIVE
  elfFlags = 4;     // EF_RISCV_FLOAT_ABI_DOUBLE: LP64D
  pageSize = 4096;
  prefetchAhead = 256;  // Zicbop: four 64-byte blocks ahead
  prefetchLine = 64;
  baseAddr = krnl ? 0x1000000000ull : 0x10000;
  schedModel = "generic";
  baseExts = "c";  // RV64GC
  static constexpr u8 order[] = {28, 29, 30, 31, 17, 16, 15, 14, 13, 12, 11, 10,
                                 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 8};
  initRegs(RC_INT, order, countof(order), 0, T0, T1, 3);
  for (u32 r : {5, 6, 7, 10, 11, 12, 13, 14, 15, 16, 17, 28, 29, 30, 31})
    ri.callerSaved.set(r);
  for (u32 r : {8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27})
    ri.calleeSaved.set(r);
  // f0..f31: temporaries, then arguments, then callee saved fs0..fs11
  static constexpr u8 forder[] = {0, 1, 2, 3, 4, 5, 6, 7, 28, 29, 17, 16, 15, 14, 13, 12, 11, 10,
                                  8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
  initRegs(RC_FP, forder, countof(forder), F0, FT10, FT11, 3);
  for (u32 r = 0; r < 32; r++) {
    ri.cls[F0 + r] = RC_FP;
    if (r == 8 || r == 9 || (r >= 18 && r <= 27))
      ri.calleeSaved.set(F0 + r);
    else
      ri.callerSaved.set(F0 + r);
  }
  // vectors: v0 stays free for masks, all are caller saved
  for (u32 r = 0; r < 32; r++) {
    ri.cls[V0 + r] = RC_VEC;
    ri.callerSaved.set(V0 + r);
    if (r) {
      ri.allocatable.set(V0 + r);
      ri.order[RC_VEC].push(V0 + r);
    }
  }
}

void RISCV::operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) {
  for (u32 j = 0; j < m.nd; j++)
    if (m.r[j] != ZERO)
      defs.push(m.r[j]);
  for (u32 j = m.nd; j < (u32)m.nd + m.nu; j++)
    uses.push(m.r[j]);
  // aux: bits 0-7 for a0-a7, bits 8-15 for fa0-fa7
  static constexpr u8 regs[] = {A0, A0 + 1, A0 + 2, A0 + 3, A0 + 4, A0 + 5, A0 + 6, A0 + 7,
                                FA0, FA0 + 1, FA0 + 2, FA0 + 3, FA0 + 4, FA0 + 5, FA0 + 6, FA0 + 7};
  static constexpr CallOps co = {P_ENTRY, P_CALL, P_CALLR, P_TAIL, P_RET, countof(regs), regs, 0xffffu};
  if (stdOperands(m, co, uses, defs, clobber, false))
    return;
  if (m.op == ECALL) {
    for (u32 k = 0; k < m.aux; k++)
      uses.push(A0 + k);
    uses.push(A7);
    defs.push(A0);
  }
}

// vl and vtype as the scheduler's implicit resource: vsetvli (x0, x0 keeps
// vl) and fault-only-first loads set it, vector operations read it; vmerge
// reads v0; branches, jumps, calls and ecall are barriers
void RISCV::schedInfo(const MInst& m, SchedInfo& s) {
  const u32 VL = RES0;
  static constexpr SchedTable<OP_COUNT> tbl = {
      {LB, scLd(OC_LOAD, 1)},
      {LBU, scLd(OC_LOAD, 1)},
      {LH, scLd(OC_LOAD, 2)},
      {LHU, scLd(OC_LOAD, 2)},
      {LW, scLd(OC_LOAD, 3)},
      {LWU, scLd(OC_LOAD, 3)},
      {LD, scLd(OC_LOAD, 4)},
      {FLH, scLd(OC_LOAD, 2)},
      {FLW, scLd(OC_LOAD, 3)},
      {FLD, scLd(OC_LOAD, 4)},
      {SB, scSt(OC_STORE, 1)},
      {SH, scSt(OC_STORE, 2)},
      {FSH, scSt(OC_STORE, 2)},
      {SW, scSt(OC_STORE, 3)},
      {FSW, scSt(OC_STORE, 3)},
      {SD, scSt(OC_STORE, 4)},
      {FSD, scSt(OC_STORE, 4)},
      {SLL, scOp(OC_SHIFT)},
      {SRL, scOp(OC_SHIFT)},
      {SRA, scOp(OC_SHIFT)},
      {SLLI, scOp(OC_SHIFT)},
      {SRLI, scOp(OC_SHIFT)},
      {SRAI, scOp(OC_SHIFT)},
      {SLLIW, scOp(OC_SHIFT)},
      {SRLIW, scOp(OC_SHIFT)},
      {SRAIW, scOp(OC_SHIFT)},
      {SLLW, scOp(OC_SHIFT)},
      {SRLW, scOp(OC_SHIFT)},
      {SRAW, scOp(OC_SHIFT)},
      {SLLIUW, scOp(OC_SHIFT)},
      {ADD, scOp(OC_ALU)},
      {SUB, scOp(OC_ALU)},
      {SLT, scOp(OC_ALU)},
      {SLTU, scOp(OC_ALU)},
      {XOR, scOp(OC_ALU)},
      {OR, scOp(OC_ALU)},
      {AND, scOp(OC_ALU)},
      {ADDI, scOp(OC_ALU)},
      {SLTI, scOp(OC_ALU)},
      {SLTIU, scOp(OC_ALU)},
      {XORI, scOp(OC_ALU)},
      {ORI, scOp(OC_ALU)},
      {ANDI, scOp(OC_ALU)},
      {ADDIW, scOp(OC_ALU)},
      {ADDW, scOp(OC_ALU)},
      {SUBW, scOp(OC_ALU)},
      {LUI, scOp(OC_ALU)},
      {AUIPC, scOp(OC_ALU)},
      {P_MV, scOp(OC_ALU)},
      {P_LA, scOp(OC_ALU)},
      {P_LAF, scOp(OC_ALU)},
      {P_LAB, scOp(OC_ALU)},
      {MULW, scOp(OC_MUL)},
      {MUL, scOp(OC_MUL64)},
      {MULH, scOp(OC_MUL64)},
      {MULHU, scOp(OC_MUL64)},
      {CLMUL, scOp(OC_MUL64)},
      {CLMULH, scOp(OC_MUL64)},
      {DIVW, scOp(OC_DIV)},
      {DIVUW, scOp(OC_DIV)},
      {REMW, scOp(OC_DIV)},
      {REMUW, scOp(OC_DIV)},
      {DIV, scOp(OC_DIV64)},
      {DIVU, scOp(OC_DIV64)},
      {REM, scOp(OC_DIV64)},
      {REMU, scOp(OC_DIV64)},
      {FMUL, scOp(OC_FMUL)},
      {FMADD, scOp(OC_FMUL)},
      {FDIV, scOp(OC_FDIV)},
      {FSQRT, scOp(OC_FDIV)},
      {VFDIV_VV, scOp(OC_FDIV)},
      {VFDIV_VF, scOp(OC_FDIV)},
      {VFRDIV_VF, scOp(OC_FDIV)},
      {VFSQRT_V, scOp(OC_FDIV)},
      {P_FMV, scOp(OC_FADD)},
      {VSETVLI, scOp(OC_ALU, 0, 1)},
      {VLE8FF, scLd(OC_FLOAD, 0, 0, 1)},
      {VLE16FF, scLd(OC_FLOAD, 0, 0, 1)},
      {VLE32FF, scLd(OC_FLOAD, 0, 0, 1)},
      {VLE64FF, scLd(OC_FLOAD, 0, 0, 1)},
      {VLE8, scLd(OC_FLOAD, 0)},
      {VLE16, scLd(OC_FLOAD, 0)},
      {VLE32, scLd(OC_FLOAD, 0)},
      {VLE64, scLd(OC_FLOAD, 0)},
      {VLSE8, scLd(OC_FLOAD, 0)},
      {VLSE16, scLd(OC_FLOAD, 0)},
      {VLSE32, scLd(OC_FLOAD, 0)},
      {VLSE64, scLd(OC_FLOAD, 0)},
      {VSE8, scSt(OC_VALU, 0)},
      {VSE16, scSt(OC_VALU, 0)},
      {VSE32, scSt(OC_VALU, 0)},
      {VSE64, scSt(OC_VALU, 0)},
      {VSSE8, scSt(OC_VALU, 0)},
      {VSSE16, scSt(OC_VALU, 0)},
      {VSSE32, scSt(OC_VALU, 0)},
      {VSSE64, scSt(OC_VALU, 0)},
      {VMUL_VV, scOp(OC_VMUL)},
      {VMUL_VX, scOp(OC_VMUL)},
      {VMACC_VV, scOp(OC_VMUL)},
      {VMACC_VX, scOp(OC_VMUL)},
      {VNMSAC_VV, scOp(OC_VMUL)},
      {VNMSAC_VX, scOp(OC_VMUL)},
      {VWMULU_VV, scOp(OC_VMUL)},
      {VWMULU_VX, scOp(OC_VMUL)},
      {VWMUL_VV, scOp(OC_VMUL)},
      {VWMUL_VX, scOp(OC_VMUL)},
      {VWMACCU_VV, scOp(OC_VMUL)},
      {VWMACCU_VX, scOp(OC_VMUL)},
      {VWMACC_VV, scOp(OC_VMUL)},
      {VWMACC_VX, scOp(OC_VMUL)},
      {VREDSUM_VS, scOp(OC_VMUL)},
      {VREDAND_VS, scOp(OC_VMUL)},
      {VREDOR_VS, scOp(OC_VMUL)},
      {VREDXOR_VS, scOp(OC_VMUL)},
      {VWREDSUMU_VS, scOp(OC_VMUL)},
      {VFREDUSUM_VS, scOp(OC_VMUL)},
      {VFREDOSUM_VS, scOp(OC_VMUL)},
      {VCPOP_M, scOp(OC_VMUL)},
      {VMV_X_S, scOp(OC_VMUL)},
      {VFADD_VV, scOp(OC_VFP)},
      {VFSUB_VV, scOp(OC_VFP)},
      {VFMUL_VV, scOp(OC_VFP)},
      {VFMIN_VV, scOp(OC_VFP)},
      {VFMAX_VV, scOp(OC_VFP)},
      {VFSGNJN_VV, scOp(OC_VFP)},
      {VFSGNJX_VV, scOp(OC_VFP)},
      {VFADD_VF, scOp(OC_VFP)},
      {VFSUB_VF, scOp(OC_VFP)},
      {VFRSUB_VF, scOp(OC_VFP)},
      {VFMUL_VF, scOp(OC_VFP)},
      {VFMIN_VF, scOp(OC_VFP)},
      {VFMAX_VF, scOp(OC_VFP)},
      {VFMACC_VV, scOp(OC_VFP)},
      {VFMACC_VF, scOp(OC_VFP)},
      {VFWMACC_VV, scOp(OC_VFP)},
      {VFWMUL_VV, scOp(OC_VFP)},
      {VFMV_V_F, scOp(OC_VFP)},
      {VFMV_S_F, scOp(OC_VFP)},
      {VFWCVT_F_F, scOp(OC_VFP)},
      {VFNCVT_F_F, scOp(OC_VFP)},
      {VFCVT_F_X, scOp(OC_VFP)},
      {VFCVT_F_XU, scOp(OC_VFP)},
      {VFCVT_RTZ_X_F, scOp(OC_VFP)},
      {VFCVT_RTZ_XU_F, scOp(OC_VFP)},
      {VMFEQ_VV, scOp(OC_VFP)},
      {VMFEQ_VF, scOp(OC_VFP)},
      {VMFNE_VV, scOp(OC_VFP)},
      {VMFNE_VF, scOp(OC_VFP)},
      {VMFLT_VV, scOp(OC_VFP)},
      {VMFLT_VF, scOp(OC_VFP)},
      {VMFLE_VV, scOp(OC_VFP)},
      {VMFLE_VF, scOp(OC_VFP)},
      {VMFGT_VF, scOp(OC_VFP)},
      {VMFGE_VF, scOp(OC_VFP)},
      {VFSLIDE1UP_VF, scOp(OC_VFP)},
      {VFMV_F_S, scOp(OC_VFP)},
  };
  if (m.op >= VSETVLI && m.op <= VSSE64 && (m.op != VMV1R_V || (ext & EXT_XTHEADVECTOR)))
    s.uses.push(VL);
  if (applySched(m, s, tbl.e, OP_COUNT))
    return;
  if (m.op == PREFETCH) {
    s.cls = OC_LOAD;
    s.addr = 1;
  } else if (m.op == VMERGE_VIM || m.op == VADD_VIM) {
    s.cls = OC_VALU;
    s.uses.push(V0);
  } else if (m.op >= ROL && m.op <= RORIW)
    s.cls = OC_SHIFT;
  else if (m.op >= ANDN && m.op <= BEXTI)
    s.cls = OC_ALU;
  else if (m.op >= FADD && m.op <= FROUND)
    s.cls = OC_FADD;
  else if (m.op >= VADD_VV && m.op <= VSSE64)
    s.cls = OC_VALU;
}

MInst RISCV::spillLoad(u32 reg, u32 slot, u8 cls) {
  MInst m = mI(cls == RC_FP ? FLD : LD, reg, SP, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

MInst RISCV::spillStore(u32 reg, u32 slot, u8 cls) {
  MInst m = mS(cls == RC_FP ? FSD : SD, SP, reg, 0);
  m.flags = MF_FRAME;
  m.sym = slot;
  return m;
}

bool RISCV::reloadCopy(u32 d, u32 s, MInst& m) {
  if (ri.cls[d] != ri.cls[s] || ri.cls[d] == RC_VEC)
    return false;
  if (m.op != LD && m.op != FLD)
    return false;
  m = mMV(d, s);
  if (ri.cls[d] == RC_FP)
    m.op = P_FMV;
  return true;
}

bool RISCV::fullCopy(const MInst& m) {
  return m.op == P_FMV || m.op == VMV1R_V;
}

bool RISCV::isCopy(const MInst& m, u32& d, u32& s) {
  // vmv<n>r.v: whole register groups
  if (m.op != P_MV && m.op != P_FMV && m.op != VMV1R_V)
    return false;
  d = m.r[0];
  s = m.r[1];
  return true;
}

// eliminate redundant intra-block vsetvlis and dead vsetvli x0, x0, vtype
void RISCV::afterAlloc(MFunc& f) {
  bool any = false;
  for (MBlock& b : f.blocks)
    for (MInst& m : b.insts)
      if (!(m.flags & MF_DBG) && m.op == VSETVLI) {
        any = true;
        break;
      }
  if (!any)
    return;

  bool xth = ext & EXT_XTHEADVECTOR;
  // RVV 1.0 unit-stride and strided loads/stores encode EEW and depend only on
  // LMUL/SEW, which vsetvli zero, zero preserves; XTheadVector reads vtype.vsew
  auto readsVtype = [xth](u16 op) {
    if (op == OP_ASM)
      return true;
    if (op < VLE8 || op > VSSE64 || op == CSRR_VL)
      return false;
    if (!xth && (op == VMV1R_V || (op >= VLE8 && op <= VSE64) || (op >= VLSE8 && op <= VSSE64)))
      return false;
    return true;
  };
  auto killsVtype = [](u16 op) { return op == VSETVLI || op == P_CALL || op == P_CALLR || op == P_TAIL || op == P_RET || op == ECALL || op == OP_ASM; };

  // backward cross-block: drop vsetvli zero, zero, vtype when vtype is dead
  u32 nb = f.blocks.n;
  Vec<u8> use, kill, in, out;
  use.resize(nb);
  kill.resize(nb);
  in.resize(nb);
  out.resize(nb);
  use.fill(0);
  kill.fill(0);
  in.fill(0);
  out.fill(0);
  for (u32 bi = 0; bi < nb; bi++) {
    for (MInst& m : f.blocks[bi].insts) {
      if (m.flags & MF_DBG)
        continue;
      if (readsVtype(m.op)) {
        if (!kill[bi])
          use[bi] = 1;
      } else if (killsVtype(m.op)) {
        kill[bi] = 1;
      }
    }
  }
  for (bool ch = true; ch;) {
    ch = false;
    for (u32 bi = nb; bi-- > 0;) {
      u8 o = 0;
      for (u32 s : f.blocks[bi].succs)
        o |= in[s];
      u8 i = use[bi] | (o & (u8)!kill[bi]);
      if (o != out[bi] || i != in[bi]) {
        out[bi] = o;
        in[bi] = i;
        ch = true;
      }
    }
  }
  for (u32 bi = 0; bi < nb; bi++) {
    Vec<MInst>& is = f.blocks[bi].insts;
    u8 live = out[bi];
    Vec<u8> drop;
    drop.resize(is.n);
    drop.fill(0);
    for (u32 j = is.n; j-- > 0;) {
      MInst& m = is[j];
      if (m.flags & MF_DBG)
        continue;
      if (m.op == VSETVLI) {
        if (m.r[0] == ZERO && m.r[1] == ZERO && !live)
          drop[j] = 1;
        live = 0;
      } else if (readsVtype(m.op)) {
        live = 1;
      } else if (killsVtype(m.op)) {
        live = 0;
      }
    }
    u32 k = 0;
    for (u32 j = 0; j < is.n; j++)
      if (!drop[j])
        is[k++] = is[j];
    is.resize(k);
  }

  // ratio-preserving backward vtype fusion into vsetvli when no readsVtype intervenes
  if (!xth) {
    auto ratio = [](i64 v) {
      i32 lmul = (i32)(v & 7);
      if (lmul >= 4)
        lmul -= 8;
      return (i32)((v >> 3) & 7) - lmul;
    };
    for (MBlock& b : f.blocks) {
      Vec<MInst>& is = b.insts;
      u32 last = ~0u;
      bool hasLoad = false;
      Vec<u8> drop;
      drop.resize(is.n);
      drop.fill(0);
      for (u32 j = 0; j < is.n; j++) {
        MInst& m = is[j];
        if (m.flags & MF_DBG)
          continue;
        if (m.op == VSETVLI) {
          if (m.r[0] == ZERO && m.r[1] == ZERO && last != ~0u &&
              ratio(is[last].imm) == ratio(m.imm) && (!hasLoad || (is[last].imm >> 6) == (m.imm >> 6))) {
            is[last].imm = m.imm;
            drop[j] = 1;
          } else {
            last = j;
            hasLoad = false;
          }
        } else if (readsVtype(m.op) || killsVtype(m.op)) {
          last = ~0u;
        } else if ((m.op >= VLE8 && m.op <= VLE64) || (m.op >= VLSE8 && m.op <= VLSE64)) {
          hasLoad = true;
        }
      }
      u32 k = 0;
      for (u32 j = 0; j < is.n; j++)
        if (!drop[j])
          is[k++] = is[j];
      is.resize(k);
    }
  }

  // forward cross-block: drop vsetvli when vtype (and vl = VLMAX) already match
  Vec<u8> vSt, vMax;
  Vec<i64> vTyp;
  vSt.resize(nb);
  vMax.resize(nb);
  vTyp.resize(nb);
  vSt.fill(0);
  vMax.fill(0);
  vTyp.fill(0);
  if (nb)
    vSt[0] = 2;
  for (bool ch = true; ch;) {
    ch = false;
    for (u32 bi = 0; bi < nb; bi++) {
      if (!vSt[bi])
        continue;
      u8 st = vSt[bi], vm = vMax[bi];
      i64 vt = vTyp[bi];
      for (MInst& m : f.blocks[bi].insts) {
        if (m.flags & MF_DBG)
          continue;
        if (m.op == VSETVLI) {
          if (m.r[0] == ZERO && m.r[1] == ZERO) {
            vm = (st == 1 && vt == m.imm) ? vm : 0;
            st = 1;
            vt = m.imm;
          } else {
            st = 1;
            vt = m.imm;
            vm = m.r[1] == ZERO;
          }
        } else if (m.op == P_CALL || m.op == P_CALLR || m.op == P_TAIL || m.op == ECALL || m.op == OP_ASM) {
          st = 2;
          vm = 0;
        } else if (m.op >= VLE8FF && m.op <= VLE64FF) {
          vm = 0;
        }
      }
      for (u32 s : f.blocks[bi].succs) {
        if (!vSt[s]) {
          vSt[s] = st;
          vTyp[s] = vt;
          vMax[s] = vm;
          ch = true;
        } else if (vSt[s] == 1) {
          if (st == 2 || vt != vTyp[s]) {
            vSt[s] = 2;
            vMax[s] = 0;
            ch = true;
          } else if (vMax[s] && !vm) {
            vMax[s] = 0;
            ch = true;
          }
        }
      }
    }
  }
  for (u32 bi = 0; bi < nb; bi++) {
    MBlock& b = f.blocks[bi];
    bool known = vSt[bi] == 1, vlmax = known && vMax[bi];
    i64 cur = vTyp[bi];
    u32 k = 0;
    for (u32 j = 0; j < b.insts.n; j++) {
      MInst& m = b.insts[j];
      if (m.flags & MF_DBG) {
        b.insts[k++] = m;
        continue;
      }
      if (m.op == VSETVLI) {
        if (m.r[0] == ZERO && m.r[1] == ZERO) {
          if (known && cur == m.imm)
            continue;
          vlmax = (known && cur == m.imm) ? vlmax : false;
          known = true;
          cur = m.imm;
        } else if (m.r[0] == T1 && m.r[1] == ZERO) {
          if (known && cur == m.imm && vlmax)
            continue;
          known = true;
          cur = m.imm;
          vlmax = true;
        } else {
          known = true;
          cur = m.imm;
          vlmax = m.r[1] == ZERO;
        }
      } else if (m.op == P_CALL || m.op == P_CALLR || m.op == P_TAIL || m.op == ECALL || m.op == OP_ASM) {
        known = vlmax = false;
      } else if (m.op >= VLE8FF && m.op <= VLE64FF) {
        vlmax = false;
      }
      b.insts[k++] = m;
    }
    b.insts.resize(k);
  }
}

void RISCV::finalize(MFunc& f) {
  FrameSpec spec;
  spec.sp = SP;
  spec.nPhys = NPHYS;
  spec.maxFrame = INT32_MAX - 0x1000;
  spec.order = FO_SAVED_RA_SLOTS;
  FrameResult fr;
  layoutFrame(f, spec, fr);
  emitStandardFrame(f, fr, StdFrameOps{ADDI, SD, LD, FSD, FLD, SD, LD, P_RET, P_TAIL, SP, RA, true});
}

// x0..x31 are 0..31, f0..f31 are 32..63
// v0..v31 are DWARF 96..127
u32 RISCV::dwarfReg(u32 r) { return r >= V0 ? r : r >= F0 ? 32 + r - F0
                                                          : r; }

// --- encoding ---

// register numbers are masked to their 5-bit field, f0..f31 live at 64..95
static u32 encR(const OpInfo& o, u32 rd, u32 rs1, u32 rs2) {
  rd &= 31;
  rs1 &= 31;
  rs2 &= 31;
  return (u32)o.f7 << 25 | rs2 << 20 | rs1 << 15 | (u32)o.f3 << 12 | rd << 7 | o.opc;
}
static u32 encI(u32 opc, u32 f3, u32 rd, u32 rs1, i64 imm) {
  rd &= 31;
  rs1 &= 31;
  return ((u32)imm & 0xfff) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | opc;
}
static u32 encS(u32 opc, u32 f3, u32 rs1, u32 rs2, i64 imm) {
  u32 i = (u32)imm;
  rs1 &= 31;
  rs2 &= 31;
  return ((i >> 5) & 0x7f) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | (i & 0x1f) << 7 | opc;
}
static u32 encB(u32 f3, u32 rs1, u32 rs2, i64 imm) {
  u32 i = (u32)imm;
  return ((i >> 12) & 1) << 31 | ((i >> 5) & 0x3f) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 |
         ((i >> 1) & 0xf) << 8 | ((i >> 11) & 1) << 7 | 0x63;
}
static u32 encU(u32 opc, u32 rd, i64 imm20) { return ((u32)imm20 & 0xfffff) << 12 | rd << 7 | opc; }
static u32 encJ(u32 rd, i64 imm) {
  u32 i = (u32)imm;
  return ((i >> 20) & 1) << 31 | ((i >> 1) & 0x3ff) << 21 | ((i >> 11) & 1) << 20 | ((i >> 12) & 0xff) << 12 |
         rd << 7 | 0x6f;
}
static void hiLo(i64 v, i64& hi, i64& lo) {
  hi = (v + 0x800) >> 12;
  lo = v - (hi << 12);
}
static bool fitsJ(i64 d) { return d >= -(1 << 20) && d < (1 << 20); }
static bool fitsB(i64 d) { return d >= -4096 && d < 4096; }

// --- C: the 16-bit form of a 32-bit instruction, 0 if it has none (as
// GNU as compresses; RISC-V unprivileged ISA, chapter "C" Standard
// Extension for Compressed Instructions) ---
static bool rvc(u32 r) { return r >= 8 && r < 16; }
static bool fits6(i64 v) { return v >= -32 && v < 32; }
static u32 bit(i64 v, u32 b) { return (u32)(v >> b) & 1; }
static u32 bits(i64 v, u32 hi, u32 lo) { return (u32)(v >> lo) & ((1u << (hi - lo + 1)) - 1); }
static u32 ci(u32 f3, i64 imm, u32 rd, u32 op) { return f3 << 13 | bit(imm, 5) << 12 | rd << 7 | bits(imm, 4, 0) << 2 | op; }
static u32 cbeqz(bool ne, u32 rs1, i64 off) {
  return (ne ? 7u : 6u) << 13 | bit(off, 8) << 12 | bits(off, 4, 3) << 10 | (rs1 - 8) << 7 | bits(off, 7, 6) << 5 |
         bits(off, 2, 1) << 3 | bit(off, 5) << 2 | 1;
}
static u32 cj(i64 off) {
  return 5u << 13 | bit(off, 11) << 12 | bit(off, 4) << 11 | bits(off, 9, 8) << 9 | bit(off, 10) << 8 | bit(off, 6) << 7 |
         bit(off, 7) << 6 | bits(off, 3, 1) << 3 | bit(off, 5) << 2 | 1;
}
static bool fitsCB(i64 d) { return d >= -256 && d < 256; }
static bool fitsCJ(i64 d) { return d >= -2048 && d < 2048; }
static u32 compress(u32 w) {
  u32 op = w & 0x7f, rd = (w >> 7) & 31, f3 = (w >> 12) & 7, rs1 = (w >> 15) & 31, rs2 = (w >> 20) & 31, f7 = w >> 25;
  i64 immI = (i32)w >> 20, immS = (i64)((i32)w >> 25) << 5 | ((w >> 7) & 31);
  // CA: rd' op= rs2'
  auto ca = [&](u32 hi6, u32 f2, u32 d, u32 s) { return hi6 << 10 | (d - 8) << 7 | f2 << 5 | (s - 8) << 2 | 1; };
  switch (op) {
  case 0x13:  // OP-IMM
    if (f3 == 0) {
      if (rd && !rs1 && fits6(immI))
        return ci(2, immI, rd, 1);  // c.li
      if (rd && rs1 && !immI)
        return 8u << 12 | rd << 7 | rs1 << 2 | 2;                                     // c.mv
      if (rd == 2 && rs1 == 2 && immI && !(immI & 15) && immI >= -512 && immI < 512)  // c.addi16sp
        return 3u << 13 | bit(immI, 9) << 12 | 2u << 7 | bit(immI, 4) << 6 | bit(immI, 6) << 5 | bits(immI, 8, 7) << 3 |
               bit(immI, 5) << 2 | 1;
      if (rd && rd == rs1 && immI && fits6(immI))
        return ci(0, immI, rd, 1);                                        // c.addi
      if (rs1 == 2 && rvc(rd) && immI > 0 && immI < 1024 && !(immI & 3))  // c.addi4spn
        return bits(immI, 5, 4) << 11 | bits(immI, 9, 6) << 7 | bit(immI, 2) << 6 | bit(immI, 3) << 5 | (rd - 8) << 2;
      return 0;
    }
    if (f3 == 1 && !(immI >> 6) && rd && rd == rs1 && (immI & 63))
      return ci(0, immI & 63, rd, 2);                                                                 // c.slli
    if (f3 == 5 && rd == rs1 && rvc(rd) && (immI & 63) && ((immI >> 6) == 0 || (immI >> 6) == 0x10))  // c.srli, c.srai
      return 4u << 13 | bit(immI, 5) << 12 | ((immI >> 6) ? 1u : 0u) << 10 | (rd - 8) << 7 | bits(immI, 4, 0) << 2 | 1;
    if (f3 == 7 && rd == rs1 && rvc(rd) && fits6(immI))  // c.andi
      return 4u << 13 | bit(immI, 5) << 12 | 2u << 10 | (rd - 8) << 7 | bits(immI, 4, 0) << 2 | 1;
    return 0;
  case 0x1b:  // ADDIW
    if (f3 == 0 && rd && rd == rs1 && fits6(immI))
      return ci(1, immI, rd, 1);  // c.addiw
    return 0;
  case 0x33:  // OP
    if (f7 == 0 && f3 == 0 && rd) {
      if (!rs1 && rs2)
        return 8u << 12 | rd << 7 | rs2 << 2 | 2;  // c.mv
      if (rd == rs1 && rs2)
        return 9u << 12 | rd << 7 | rs2 << 2 | 2;  // c.add
      if (rd == rs2 && rs1)
        return 9u << 12 | rd << 7 | rs1 << 2 | 2;
      return 0;
    }
    if (!rvc(rd) || !rvc(rs1) || !rvc(rs2))
      return 0;
    if (f7 == 0x20 && f3 == 0 && rd == rs1)
      return ca(0x23, 0, rd, rs2);                                               // c.sub
    if (f7 == 0 && (f3 == 4 || f3 == 6 || f3 == 7) && (rd == rs1 || rd == rs2))  // c.xor, c.or, c.and
      return ca(0x23, f3 == 4 ? 1 : f3 == 6 ? 2
                                            : 3,
                rd, rd == rs1 ? rs2 : rs1);
    return 0;
  case 0x3b:  // OP-32
    if (f3 || !rvc(rd) || !rvc(rs1) || !rvc(rs2))
      return 0;
    if (f7 == 0x20 && rd == rs1)
      return ca(0x27, 0, rd, rs2);  // c.subw
    if (f7 == 0 && (rd == rs1 || rd == rs2))
      return ca(0x27, 1, rd, rd == rs1 ? rs2 : rs1);  // c.addw
    return 0;
  case 0x37: {  // LUI
    i64 v = (i32)(w & 0xfffff000) >> 12;
    if (rd && rd != 2 && v && fits6(v))
      return ci(3, v, rd, 1);  // c.lui
    return 0;
  }
  case 0x03:
  case 0x07: {  // LOAD: lw, ld; LOAD-FP: fld
    bool fp = op == 0x07;
    if ((fp && f3 != 3) || (!fp && f3 != 2 && f3 != 3))
      return 0;
    bool d = f3 == 3;
    u32 c3 = fp ? 1 : d ? 3
                        : 2;
    if (rs1 == 2 && (rd || fp) && immI >= 0) {
      if (d && !(immI & 7) && immI < 512)
        return c3 << 13 | bit(immI, 5) << 12 | rd << 7 | bits(immI, 4, 3) << 5 | bits(immI, 8, 6) << 2 | 2;
      if (!d && !(immI & 3) && immI < 256)
        return c3 << 13 | bit(immI, 5) << 12 | rd << 7 | bits(immI, 4, 2) << 4 | bits(immI, 7, 6) << 2 | 2;
      return 0;
    }
    if (rvc(rd) && rvc(rs1) && immI >= 0) {
      if (d && !(immI & 7) && immI < 256)
        return c3 << 13 | bits(immI, 5, 3) << 10 | (rs1 - 8) << 7 | bits(immI, 7, 6) << 5 | (rd - 8) << 2;
      if (!d && !(immI & 3) && immI < 128)
        return c3 << 13 | bits(immI, 5, 3) << 10 | (rs1 - 8) << 7 | bit(immI, 2) << 6 | bit(immI, 6) << 5 | (rd - 8) << 2;
    }
    return 0;
  }
  case 0x23:
  case 0x27: {  // STORE: sw, sd; STORE-FP: fsd
    bool fp = op == 0x27;
    if ((fp && f3 != 3) || (!fp && f3 != 2 && f3 != 3))
      return 0;
    bool d = f3 == 3;
    u32 c3 = fp ? 5 : d ? 7
                        : 6;
    if (rs1 == 2 && immS >= 0) {
      if (d && !(immS & 7) && immS < 512)
        return c3 << 13 | bits(immS, 5, 3) << 10 | bits(immS, 8, 6) << 7 | rs2 << 2 | 2;
      if (!d && !(immS & 3) && immS < 256)
        return c3 << 13 | bits(immS, 5, 2) << 9 | bits(immS, 7, 6) << 7 | rs2 << 2 | 2;
      return 0;
    }
    if (rvc(rs2) && rvc(rs1) && immS >= 0) {
      if (d && !(immS & 7) && immS < 256)
        return c3 << 13 | bits(immS, 5, 3) << 10 | (rs1 - 8) << 7 | bits(immS, 7, 6) << 5 | (rs2 - 8) << 2;
      if (!d && !(immS & 3) && immS < 128)
        return c3 << 13 | bits(immS, 5, 3) << 10 | (rs1 - 8) << 7 | bit(immS, 2) << 6 | bit(immS, 6) << 5 | (rs2 - 8) << 2;
    }
    return 0;
  }
  case 0x67:  // JALR without offset: c.jr, c.jalr
    if (f3 == 0 && !immI && rs1 && (rd == 0 || rd == 1))
      return (rd ? 9u : 8u) << 12 | rs1 << 7 | 2;
    return 0;
  default: return 0;
  }
}

namespace {
struct RvEmitter : Emitter {
  RvEmitter(MFunc& fn, Obj& ob, bool compressed, bool xthead_, bool pic_, bool obj_, bool smallText_)
      : Emitter(fn, ob), c(compressed), xthead(xthead_), pic(pic_), obj(obj_), smallText(smallText_) {}
  bool c;          // C: 16-bit forms where they exist
  bool xthead;     // XTheadVector (RVV 0.7.1) encodings
  bool pic;        // -fPIC / shared library: exported calls go through PLT
  bool obj;        // -c relocatable object: exported calls may exceed +-1 MiB or be interposed
  bool smallText;  // module text guaranteed within +-1 MiB for 4-byte jal
  bool jalCall(u32 sym, i64 here) const {
    if (!o.ir || sym >= o.ir->funcs.n)
      return false;
    if ((pic || obj) && o.ir->funcs[sym]->exported)
      return false;
    if (smallText)
      return true;
    return o.funcs[sym].size && fitsJ((i64)o.funcs[sym].off - ((i64)base + here));
  }
  u32 codeAlign() override { return c ? 2 : 4; }
  // a short loop in one 32-byte line: SciMark's LU update loop took 1.25x
  // the time where its 28 bytes crossed one (SpacemiT X100)
  u32 loopLine() override { return 32; }
  // addi x0, x0, 0; c.nop for an odd half word
  void nops(u32 bytes) override {
    for (; bytes >= 4; bytes -= 4)
      b32(0x00000013);
    if (bytes)
      b16(0x0001);
  }
  // a branch on a register x8..x15 against zero: c.beqz, c.bnez
  bool cbz(const MInst& m, u32& r) {
    if (!c || (m.op != BEQ && m.op != BNE))
      return false;
    u32 a = m.r[0] & 31, b = m.r[1] & 31;
    r = b == ZERO ? a : a == ZERO ? b
                                  : 0;
    return rvc(r);
  }

  bool isJump(const MInst& m) override { return m.op == P_J; }
  bool isCondBr(const MInst& m) override { return info[m.op].fmt == F_B; }
  void invert(MInst& m) override {
    static const u16 inv[] = {BNE, BEQ, BGE, BLT, BGEU, BLTU};
    m.op = inv[m.op - BEQ];
  }
  // jumps: 0 c.j (or jal), 1 jal, 2 auipc and jalr; branches: 0 c.beqz
  // or c.bnez (or the branch), 1 the branch, 2 the inverted one over a
  // jal, 3 over auipc and jalr
  u8 relax(const MInst& m, i64 d) override {
    if (m.op == P_J)
      return c && fitsCJ(d) ? 0 : fitsJ(d) ? (c ? 1 : 0)
                                           : 2;
    u32 r;
    bool z = cbz(m, r);
    if (fitsB(d))
      return z && !fitsCB(d) ? 1 : 0;
    return fitsJ(d - 4) ? 2 : 3;
  }
  // the 16-bit form of a single 32-bit instruction without relocation
  void encode(const MInst& m, u8 st, i64 here) override {
    u32 at = buf->n, nr = rel->n;
    encode32(m, st, here);
    if (!c || rel->n != nr || buf->n - at != 4 || info[m.op].fmt == F_B || m.op == P_J)
      return;
    u32 h = compress((u32)getN(&(*buf)[at], 4, false));
    if (!h)
      return;
    buf->resize(at);
    b16(h);
  }

  // offsets beyond 12 bits go through t2
  void bigImm(const MInst& m) {
    i64 hi, lo;
    hiLo(m.imm, hi, lo);
    const OpInfo& in = info[m.op];
    b32(encU(0x37, T2, hi));
    if (in.fmt == F_I) {
      if (m.op != ADDI)
        fatal("internal: large immediate for '%s'", in.name);
      b32(encI(0x13, 0, T2, T2, lo));
      b32(encR(info[ADD], m.r[0], m.r[1], T2));
    } else if (in.fmt == F_LD) {
      b32(encR(info[ADD], T2, T2, m.r[1]));
      b32(encI(in.opc, in.f3, m.r[0], T2, lo));
    } else {
      b32(encR(info[ADD], T2, T2, m.r[0]));
      b32(encS(in.opc, in.f3, T2, m.r[1], lo));
    }
  }

  void encode32(const MInst& m, u8 st, i64 here) {
    const OpInfo& in = info[m.op];
    switch (in.fmt) {
    case F_R: b32(encR(in, m.r[0], m.r[1], m.r[2])); break;
    case F_R1: b32(encR(in, m.r[0], m.r[1], in.rs2)); break;
    case F_VSET: b32((u32)(m.imm & 0x7ff) << 20 | (m.r[1] & 31) << 15 | 7u << 12 | (m.r[0] & 31) << 7 | 0x57); break;
    // unit stride, unmasked (XTheadVector: bit 28 signs narrower loads)
    case F_VL: b32((m.imm ? 1u << 28 : 0u) | 1u << 25 | (u32)in.rs2 << 20 | (m.r[1] & 31) << 15 | (u32)in.f3 << 12 | (m.r[0] & 31) << 7 | in.opc); break;
    case F_VS: b32(1u << 25 | (m.r[0] & 31) << 15 | (u32)in.f3 << 12 | (m.r[1] & 31) << 7 | in.opc); break;
    // mop 2: strided by rs2 (XTheadVector: bit 28 signs narrower loads)
    case F_VLS: b32((m.imm ? 1u << 28 : 0u) | 1u << 27 | 1u << 25 | (m.r[2] & 31) << 20 | (m.r[1] & 31) << 15 | (u32)in.f3 << 12 | (m.r[0] & 31) << 7 | in.opc); break;
    case F_VSS: b32(1u << 27 | 1u << 25 | (m.r[2] & 31) << 20 | (m.r[0] & 31) << 15 | (u32)in.f3 << 12 | (m.r[1] & 31) << 7 | in.opc); break;
    case F_V: {
      // XTheadVector has no vmv<n>r.v: emit th.vmv.v.v vd, vs1
      if (xthead && m.op == VMV1R_V) {
        b32(0x17u << 26 | 1u << 25 | (m.r[1] & 31) << 15 | (m.r[0] & 31) << 7 | 0x57);
        break;
      }
      // vi forms take a 5-bit immediate, vror.vi bit 5 of its count in bit 26
      u32 src = in.f3 == 3 ? (u32)(m.imm & 31) : (m.r[2] & 31);
      u32 hi = m.op == VROR_VI ? (u32)((m.imm >> 5) & 1) << 26 : 0;
      // vmerge / masked vadd select by v0 (vm 0); vmv.v.i has no vs2
      u32 vm = m.op == VMERGE_VIM || m.op == VADD_VIM ? 0 : 1u << 25, vs2 = m.op == VMV_V_I ? 0 : m.r[1] & 31, f6 = in.f7;
      // vfmacc, vfnmsac, vfmsac, vfnmacc (and widening vfwmacc..vfwnmacc)
      if (m.op == VFMACC_VV || m.op == VFMACC_VF || m.op == VFWMACC_VV) {
        static const u32 form[] = {0, 3, 2, 1};
        vs2 = m.r[3] & 31;
        f6 += form[m.imm & 3];
      } else if (m.op == VMACC_VV || m.op == VMACC_VX || m.op == VNMSAC_VV || m.op == VNMSAC_VX ||
                 m.op == VWMACCU_VV || m.op == VWMACCU_VX || m.op == VWMACC_VV || m.op == VWMACC_VX) {
        vs2 = m.r[3] & 31;
      }
      b32(f6 << 26 | hi | vm | vs2 << 20 | src << 15 | (u32)in.f3 << 12 | (m.r[0] & 31) << 7 | 0x57);
      break;
    }
    case F_VM: {
      u32 f6 = in.f7, rs1 = in.rs2;
      if (xthead) {
        if (m.op == VCPOP_M) {
          f6 = 0x14;
          rs1 = 0;
        } else if (m.op == VMSBF_M || m.op == VID_V) {
          f6 = 0x16;
        } else if (m.op == VMV_X_S || m.op == VFMV_F_S) {
          f6 = 0x0C;
        }
      }
      b32(f6 << 26 | 1u << 25 | (m.r[1] & 31) << 20 | rs1 << 15 | (u32)in.f3 << 12 | (m.r[0] & 31) << 7 | 0x57);
      break;
    }
    case F_VU: {
      u32 f6 = xthead && m.op == VMV_S_X ? 0x0Du : (u32)in.f7;
      b32(f6 << 26 | 1u << 25 | (m.r[1] & 31) << 15 | (u32)in.f3 << 12 | (m.r[0] & 31) << 7 | 0x57);
      break;
    }
    case F_I:
    case F_LD:
      // auipc of the global (into an integer destination, else t2), the access at its low part
      if (m.flags & MF_DATA) {
        u32 t = in.fmt == F_LD && m.r[0] < F0 ? m.r[0] : T2;
        reloc(REL_PCREL_LD, RS_DATA, m.sym, m.imm);
        b32(encU(0x17, t, 0));
        b32(encI(in.opc, in.f3, m.r[0], t, 0));
        break;
      }
      if (!fits12(m.imm)) {
        bigImm(m);
        break;
      }
      b32(encI(in.opc, in.f3, m.r[0], m.r[1], m.imm));
      break;
    case F_SH: b32(encI(in.opc, in.f3, m.r[0], m.r[1], ((i64)in.f7 << 6) | (m.imm & 63))); break;
    case F_S:
      if (m.flags & MF_DATA) {
        reloc(REL_PCREL_ST, RS_DATA, m.sym, m.imm);
        b32(encU(0x17, T2, 0));
        b32(encS(in.opc, in.f3, T2, m.r[1], 0));
        break;
      }
      if (!fits12(m.imm)) {
        bigImm(m);
        break;
      }
      b32(encS(in.opc, in.f3, m.r[0], m.r[1], m.imm));
      break;
    case F_B: {
      i64 d = dest(m) - here;
      u32 r;
      if (st == 0 && cbz(m, r)) {
        b16(cbeqz(m.op == BNE, r, d));
        break;
      }
      if (st <= 1) {
        b32(encB(in.f3, m.r[0], m.r[1], d));
        break;
      }
      // inverted condition skips the long jump
      if (st == 2) {
        b32(encB(in.f3 ^ 1, m.r[0], m.r[1], 8));
        b32(encJ(ZERO, d - 4));
      } else {
        i64 hi, lo;
        hiLo(d - 4, hi, lo);
        b32(encB(in.f3 ^ 1, m.r[0], m.r[1], 12));
        b32(encU(0x17, T2, hi));
        b32(encI(0x67, 0, ZERO, T2, lo));
      }
      break;
    }
    case F_U: b32(encU(in.opc, m.r[0], m.imm)); break;
    case F_JAL: b32(encJ(m.r[0], m.imm)); break;
    case F_JALR: b32(encI(0x67, 0, m.r[0], m.r[1], m.imm)); break;
    case F_SYS: b32(0x00000073); break;
    // rd, rs1, rs2, rs3 with the dynamic rounding mode; fmsub, fnmsub, fnmadd
    case F_R4: {
      static const u32 form[] = {0, 2, 1, 3};
      b32((in.opc | form[m.imm >> 4 & 3] << 2) | (m.r[0] & 31) << 7 | 7u << 12 | (m.r[1] & 31) << 15 | (m.r[2] & 31) << 20 |
          ((u32)m.imm & 3) << 25 | (m.r[3] & 31) << 27);
      break;
    }
    case F_FP: {
      u32 fmt = (u32)m.imm & 3, rs2 = 0;
      switch (m.op) {
      case FCVT_FF: rs2 = (u32)(m.imm >> 4) & 3; break;
      case FCVT_FI:
      case FCVT_IF: rs2 = 2 | ((u32)(m.imm >> 4) & 1); break;  // 64-bit integer side
      case FMV_FX:
      case FMV_XF: break;
      case FLI: rs2 = 1; break;
      case FROUND: rs2 = 4; break;
      default: rs2 = m.r[2];
      }
      // fli: the table index in the rs1 field
      u32 rs1 = m.op == FLI ? (u32)(m.imm >> 8) : m.r[1], rm = m.op == FROUND ? (u32)(m.imm >> 4) & 7 : in.f3;
      b32(0x53 | (m.r[0] & 31) << 7 | rm << 12 | (rs1 & 31) << 15 | (rs2 & 31) << 20 |
          ((u32)in.f7 << 2 | fmt) << 25);
      break;
    }
    case F_P:
      switch (m.op) {
      case P_MV: b32(encI(0x13, 0, m.r[0], m.r[1], 0)); break;
      case P_ENTRY: break;
      // ORI with rd x0 (RISC-V CMO 1.0, Zicbop): offset imm[11:5], imm[4:0] 1 (.r) or 3 (.w)
      case PREFETCH: b32(encI(0x13, 6, ZERO, m.r[0], m.imm)); break;
      case P_FMV:  // fsgnj.d copies all 64 bits, NaN boxed singles included
        b32(0x53 | (m.r[0] & 31) << 7 | (m.r[1] & 31) << 15 | (m.r[1] & 31) << 20 | (0x04u << 2 | FMT_D) << 25);
        break;
      case P_RET: b32(encI(0x67, 0, ZERO, RA, 0)); break;
      case P_JR: b32(encI(0x67, 0, ZERO, m.r[0], 0)); break;
      case P_LAB: {
        i64 hi, lo;
        hiLo(dest(m) - here, hi, lo);
        b32(encU(0x17, m.r[0], hi));
        b32(encI(0x13, 0, m.r[0], m.r[0], lo));
        break;
      }
      case P_J: {
        i64 d = dest(m) - here;
        if (st == 0 && c) {
          b16(cj(d));
          break;
        }
        if (st <= 1) {
          b32(encJ(ZERO, d));
          break;
        }
        i64 hi, lo;
        hiLo(d, hi, lo);
        b32(encU(0x17, T2, hi));
        b32(encI(0x67, 0, ZERO, T2, lo));
        break;
      }
      case P_CALLR: b32(encI(0x67, 0, RA, m.r[0], 0)); break;
      case P_CALL:
        if (jalCall(m.sym, here)) {
          reloc(REL_JAL, RS_FUNC, m.sym);
          b32(encJ(RA, 0));
          break;
        }
        reloc(REL_CALL_PAIR, RS_FUNC, m.sym);
        b32(encU(0x17, RA, 0));
        b32(encI(0x67, 0, RA, RA, 0));
        break;
      // the tail pseudo instruction's t1 (RISC-V assembly manual)
      case P_TAIL:
        if (jalCall(m.sym, here)) {
          reloc(REL_JAL, RS_FUNC, m.sym);
          b32(encJ(ZERO, 0));
          break;
        }
        reloc(REL_CALL_PAIR, RS_FUNC, m.sym);
        b32(encU(0x17, T1, 0));
        b32(encI(0x67, 0, ZERO, T1, 0));
        break;
      case P_LA:
      case P_LAF:
        reloc(REL_PCREL_PAIR, m.op == P_LAF ? RS_FUNC : RS_DATA, m.sym);
        b32(encU(0x17, m.r[0], 0));
        b32(encI(0x13, 0, m.r[0], m.r[0], 0));
        break;
      }
      break;
    }
  }
};
}  // namespace

void RISCV::emit(MFunc& f, Obj& o) {
  u64 est = o.text.n;
  if (o.ir)
    for (IRFunc* fn : o.ir->funcs)
      for (Block* b : fn->blocks)
        for (Inst* i : b->insts)
          if (!i->dead && i->op != ::Op::DbgValue)
            est += 16;
  RvEmitter e(f, o, ext & EXT_C, ext & EXT_XTHEADVECTOR, pic, object, est < (1u << 19));
  e.run();
}

void RISCV::emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) {
  bool mainRet = mainTy != IT_VOID;
  o.startOff = o.text.n;
  if (krnl) {
    if (args) {
      put32(o.text, encI(0x03, 3, A0, SP, 0));      // ld a0, 0(sp): argc
      put32(o.text, encI(0x13, 0, A0 + 1, SP, 8));  // addi a1, sp, 8: argv
    }
    o.relocs.push(Reloc{o.text.n, REL_PCREL_PAIR, RS_FUNC, mainIdx, 0});
    put32(o.text, encU(0x17, RA, 0));
    put32(o.text, encI(0x67, 0, RA, RA, 0));
    put32(o.text, encI(0x13, 0, S0, mainRet ? A0 : ZERO, 0));  // s0 = exit code
    // Allocate & zero 64-byte aligned 1344-byte abi::IoRing on sp, submit kExit (opcode=5)
    put32(o.text, encI(0x13, 7, SP, SP, -64));    // andi sp, sp, -64
    put32(o.text, encI(0x13, 0, SP, SP, -1344));  // addi sp, sp, -1344
    put32(o.text, encI(0x13, 0, T0, SP, 0));      // mv t0, sp
    put32(o.text, encI(0x13, 0, T1, SP, 1344));   // addi t1, sp, 1344
    put32(o.text, encS(0x23, 3, T0, ZERO, 0));    // sd zero, 0(t0)
    put32(o.text, encI(0x13, 0, T0, T0, 8));      // addi t0, t0, 8
    put32(o.text, encB(1, T0, T1, -8));           // bne t0, t1, -8
    put32(o.text, encI(0x13, 0, T0, ZERO, 1));
    put32(o.text, encS(0x23, 2, SP, T0, 4));  // sq_tail = 1
    put32(o.text, encI(0x13, 0, T0, ZERO, 16));
    put32(o.text, encS(0x23, 2, SP, T0, 16));  // capacity = 16
    put32(o.text, encI(0x13, 0, T0, ZERO, 15));
    put32(o.text, encS(0x23, 2, SP, T0, 20));  // mask = 15
    put32(o.text, encI(0x13, 0, T0, ZERO, 5));
    put32(o.text, encS(0x23, 0, SP, T0, 64));       // sq[0].opcode = kExit (5)
    put32(o.text, encS(0x23, 2, SP, S0, 92));       // sq[0].op_flags = exit_code
    put32(o.text, encI(0x13, 0, A0, SP, 0));        // a0 = ring
    put32(o.text, encI(0x13, 0, A0 + 1, ZERO, 0));  // a1 = 0
    put32(o.text, encI(0x13, 0, A7, ZERO, 1));      // a7 = kRingEnter (1)
    put32(o.text, 0x00000073u);                     // ecall
    put32(o.text, 0x0000006Fu);                     // j .
    o.startSize = o.text.n - o.startOff;
    return;
  }
  if (args) {
    put32(o.text, encI(0x03, 3, A0, SP, 0));      // ld a0, 0(sp): argc
    put32(o.text, encI(0x13, 0, A0 + 1, SP, 8));  // addi a1, sp, 8: argv
  }
  o.relocs.push(Reloc{o.text.n, REL_PCREL_PAIR, RS_FUNC, mainIdx, 0});
  put32(o.text, encU(0x17, RA, 0));
  put32(o.text, encI(0x67, 0, RA, RA, 0));
  if (!mainRet)
    put32(o.text, encI(0x13, 0, A0, ZERO, 0));
  put32(o.text, encI(0x13, 0, A7, ZERO, 93));  // exit
  put32(o.text, 0x00000073);
  o.startSize = o.text.n - o.startOff;
}

void RISCV::applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) {
  i64 d = (i64)(S - P);
  if (r.kind == REL_JAL) {
    if (!fitsJ(d))
      fatal("relocation out of range");
    u32 w = (u32)getN(&o.text[r.off], 4, bigEndian);
    setN(&o.text[r.off], encJ((w >> 7) & 31, d), 4, bigEndian);
    return;
  }
  if (d < INT32_MIN || d > INT32_MAX - 0x800)
    fatal("relocation out of range");
  i64 hi, lo;
  hiLo(d, hi, lo);
  u32 a, b;
  a = (u32)getN(&o.text[r.off], 4, bigEndian);
  b = (u32)getN(&o.text[r.off + 4], 4, bigEndian);
  a = (a & 0xfff) | ((u32)hi & 0xfffff) << 12;
  if (r.kind == REL_PCREL_ST)
    b = (b & 0x01fff07f) | ((u32)lo & 0x1f) << 7 | ((u32)lo & 0xfe0) << 20;
  else
    b = (b & 0xfffff) | ((u32)lo & 0xfff) << 20;
  setN(&o.text[r.off], a, 4, bigEndian);
  setN(&o.text[r.off + 4], b, 4, bigEndian);
}

const char* RISCV::opName(u16 op) { return info[op].name; }

const char* RISCV::regName(u32 r, char* buf) {
  if (r < countof(abiNames))
    return abiNames[r];
  if (r >= F0 && r < F0 + countof(fpNames))
    return fpNames[r - F0];
  if (r >= V0 && r < V0 + 32) {
    snprintf(buf, REG_NAME_SIZE, "v%u", r - V0);
    return buf;
  }
  snprintf(buf, REG_NAME_SIZE, "v%u", r - VREG0);
  return buf;
}

u8 RISCV::symKind(u16 op) {
  if (op == P_J || op == P_LAB || info[op].fmt == F_B)
    return SYM_BLOCK;
  if (op == P_CALL || op == P_LAF || op == P_TAIL)
    return SYM_FUNC;
  if (op == P_LA)
    return SYM_DATA;
  return SYM_NONE;
}

}  // namespace riscv

Target* targetRV64() { return new riscv::RISCV(false); }
Target* targetRV64Krnl() { return new riscv::RISCV(true); }

// auipc+jalr calls are one R_RISCV_CALL_PLT; data pairs refer to the auipc
void riscv::RISCV::elfRelocs(const Reloc& r, Vec<ElfReloc>& out) {
  if (r.kind == REL_JAL) {
    out.push(ElfReloc{r.off, 17, 0, false});  // R_RISCV_JAL
    return;
  }
  if (r.kind == REL_CALL_PAIR) {
    out.push(ElfReloc{r.off, 19, 0, false});
    return;
  }  // R_RISCV_CALL
  out.push(ElfReloc{r.off, 23, 0, false});                                     // R_RISCV_PCREL_HI20
  out.push(ElfReloc{r.off + 4, r.kind == REL_PCREL_ST ? 25u : 24u, 0, true});  // R_RISCV_PCREL_LO12_S, _I
}
