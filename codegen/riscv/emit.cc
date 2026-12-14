// rivr - RISC-V 64 frame layout, branch relaxation and binary encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "riscv.h"
#include "codegen/emit.h"
#include "codegen/frame.h"

namespace riscv {

static constexpr char opNames[] =
    "add\0"
    "sub\0"
    "sll\0"
    "slt\0"
    "sltu\0"
    "xor\0"
    "srl\0"
    "sra\0"
    "or\0"
    "and\0"
    "mul\0"
    "mulh\0"
    "mulhu\0"
    "div\0"
    "divu\0"
    "rem\0"
    "remu\0"
    "addi\0"
    "slti\0"
    "sltiu\0"
    "xori\0"
    "ori\0"
    "andi\0"
    "addiw\0"
    "slli\0"
    "srli\0"
    "srai\0"
    "lb\0"
    "lh\0"
    "lw\0"
    "ld\0"
    "lbu\0"
    "lhu\0"
    "lwu\0"
    "sb\0"
    "sh\0"
    "sw\0"
    "sd\0"
    "beq\0"
    "bne\0"
    "blt\0"
    "bge\0"
    "bltu\0"
    "bgeu\0"
    "lui\0"
    "auipc\0"
    "jal\0"
    "jalr\0"
    "ecall\0"
    "prefetch\0"
    "flw\0"
    "fld\0"
    "fsw\0"
    "fsd\0"
    "flh\0"
    "fsh\0"
    "fadd\0"
    "fsub\0"
    "fmul\0"
    "fdiv\0"
    "fsgnjn\0"
    "fsqrt\0"
    "fsgnjx\0"
    "fmadd\0"
    "feq\0"
    "flt\0"
    "fle\0"
    "fcvt.f.f\0"
    "fcvt.f.i\0"
    "fcvt.i.f\0"
    "fmv.f.x\0"
    "fmv.x.f\0"
    "fli\0"
    "fround\0"
    "addw\0"
    "subw\0"
    "mulw\0"
    "slliw\0"
    "srliw\0"
    "sraiw\0"
    "sllw\0"
    "srlw\0"
    "sraw\0"
    "divw\0"
    "divuw\0"
    "remw\0"
    "remuw\0"
    "rol\0"
    "ror\0"
    "rori\0"
    "rolw\0"
    "rorw\0"
    "roriw\0"
    "andn\0"
    "czero.eqz\0"
    "czero.nez\0"
    "orn\0"
    "xnor\0"
    "rev8\0"
    "sext.b\0"
    "sext.h\0"
    "zext.h\0"
    "clz\0"
    "clzw\0"
    "ctz\0"
    "ctzw\0"
    "cpop\0"
    "cpopw\0"
    "clmul\0"
    "clmulh\0"
    "min\0"
    "minu\0"
    "max\0"
    "maxu\0"
    "add.uw\0"
    "sh1add\0"
    "sh2add\0"
    "sh3add\0"
    "sh1add.uw\0"
    "sh2add.uw\0"
    "sh3add.uw\0"
    "slli.uw\0"
    "bset\0"
    "bclr\0"
    "binv\0"
    "bext\0"
    "bseti\0"
    "bclri\0"
    "binvi\0"
    "bexti\0"
    "vsetvli\0"
    "vle8.v\0"
    "vle16.v\0"
    "vle32.v\0"
    "vle64.v\0"
    "vse8.v\0"
    "vse16.v\0"
    "vse32.v\0"
    "vse64.v\0"
    "vadd.vv\0"
    "vsub.vv\0"
    "vand.vv\0"
    "vor.vv\0"
    "vxor.vv\0"
    "vmul.vv\0"
    "vsaddu.vv\0"
    "vmin.vv\0"
    "vmax.vv\0"
    "vminu.vv\0"
    "vmaxu.vv\0"
    "vadd.vx\0"
    "vsub.vx\0"
    "vrsub.vx\0"
    "vand.vx\0"
    "vor.vx\0"
    "vxor.vx\0"
    "vmul.vx\0"
    "vsaddu.vx\0"
    "vmin.vx\0"
    "vmax.vx\0"
    "vminu.vx\0"
    "vmaxu.vx\0"
    "vsll.vx\0"
    "vsrl.vx\0"
    "vsra.vx\0"
    "vadd.vi\0"
    "vand.vi\0"
    "vor.vi\0"
    "vxor.vi\0"
    "vsaddu.vi\0"
    "vrsub.vi\0"
    "vsll.vi\0"
    "vsrl.vi\0"
    "vsra.vi\0"
    "vror.vi\0"
    "vfadd.vv\0"
    "vfsub.vv\0"
    "vfmul.vv\0"
    "vfdiv.vv\0"
    "vfmin.vv\0"
    "vfmax.vv\0"
    "vfsgnjn.vv\0"
    "vfsgnjx.vv\0"
    "vfsqrt.v\0"
    "vfadd.vf\0"
    "vfsub.vf\0"
    "vfrsub.vf\0"
    "vfmul.vf\0"
    "vfdiv.vf\0"
    "vfrdiv.vf\0"
    "vfmin.vf\0"
    "vfmax.vf\0"
    "vfmacc.vv\0"
    "vfmacc.vf\0"
    "vfwmacc.vv\0"
    "vfwmul.vv\0"
    "vmacc.vv\0"
    "vmacc.vx\0"
    "vnmsac.vv\0"
    "vnmsac.vx\0"
    "vwaddu.vv\0"
    "vwadd.vv\0"
    "vwsubu.vv\0"
    "vwsub.vv\0"
    "vwmulu.vv\0"
    "vwmulu.vx\0"
    "vwmul.vv\0"
    "vwmul.vx\0"
    "vwmaccu.vv\0"
    "vwmaccu.vx\0"
    "vwmacc.vv\0"
    "vwmacc.vx\0"
    "vmv.v.x\0"
    "vfmv.v.f\0"
    "vmv1r.v\0"
    "vmseq.vv\0"
    "vmseq.vx\0"
    "vmseq.vi\0"
    "vmsne.vi\0"
    "vmsne.vv\0"
    "vmsne.vx\0"
    "vmv.v.i\0"
    "vmerge.vim\0"
    "vadd.vi\0"
    "vcpop.m\0"
    "vmsbf.m\0"
    "vid.v\0"
    "vle8ff.v\0"
    "vle16ff.v\0"
    "vle32ff.v\0"
    "vle64ff.v\0"
    "csrr.vl\0"
    "vzext.vf2\0"
    "vzext.vf4\0"
    "vzext.vf8\0"
    "vsext.vf2\0"
    "vsext.vf4\0"
    "vsext.vf8\0"
    "vfwcvt.f.f.v\0"
    "vfncvt.f.f.w\0"
    "vnsrl.wi\0"
    "vnsrl.wx\0"
    "vnclipu.wi\0"
    "vmslt.vv\0"
    "vmslt.vx\0"
    "vmsltu.vv\0"
    "vmsltu.vx\0"
    "vmsle.vv\0"
    "vmsle.vx\0"
    "vmsle.vi\0"
    "vmsleu.vv\0"
    "vmsleu.vx\0"
    "vmsleu.vi\0"
    "vmsgt.vx\0"
    "vmsgt.vi\0"
    "vmsgtu.vx\0"
    "vmsgtu.vi\0"
    "vmfeq.vv\0"
    "vmfeq.vf\0"
    "vmfne.vv\0"
    "vmfne.vf\0"
    "vmflt.vv\0"
    "vmflt.vf\0"
    "vmfle.vv\0"
    "vmfle.vf\0"
    "vmfgt.vf\0"
    "vmfge.vf\0"
    "vfcvt.f.x.v\0"
    "vfcvt.f.xu.v\0"
    "vfcvt.rtz.x.f.v\0"
    "vfcvt.rtz.xu.f.v\0"
    "vredsum.vs\0"
    "vredand.vs\0"
    "vredor.vs\0"
    "vredxor.vs\0"
    "vwredsumu.vs\0"
    "vmv.s.x\0"
    "vmv.x.s\0"
    "vfredusum.vs\0"
    "vfredosum.vs\0"
    "vfmv.s.f\0"
    "vfmv.f.s\0"
    "vslide1up.vx\0"
    "vfslide1up.vf\0"
    "vslidedown.vi\0"
    "vlse8.v\0"
    "vlse16.v\0"
    "vlse32.v\0"
    "vlse64.v\0"
    "vsse8.v\0"
    "vsse16.v\0"
    "vsse32.v\0"
    "vsse64.v\0"
    "mv\0"
    "la\0"
    "j\0"
    "call\0"
    "ret\0"
    "entry\0"
    "fmv\0"
    "lab\0"
    "jr\0"
    "callr\0"
    "laf\0"
    "tail\0";
static_assert(countStrs(opNames) == OP_COUNT, "opNames out of sync");

const OpInfo info[] = {
    {F_R, 0x33, 0, 0},
    {F_R, 0x33, 0, 0x20},
    {F_R, 0x33, 1, 0},
    {F_R, 0x33, 2, 0},
    {F_R, 0x33, 3, 0},
    {F_R, 0x33, 4, 0},
    {F_R, 0x33, 5, 0},
    {F_R, 0x33, 5, 0x20},
    {F_R, 0x33, 6, 0},
    {F_R, 0x33, 7, 0},
    {F_R, 0x33, 0, 1},
    {F_R, 0x33, 1, 1},
    {F_R, 0x33, 3, 1},
    {F_R, 0x33, 4, 1},
    {F_R, 0x33, 5, 1},
    {F_R, 0x33, 6, 1},
    {F_R, 0x33, 7, 1},
    {F_I, 0x13, 0, 0},
    {F_I, 0x13, 2, 0},
    {F_I, 0x13, 3, 0},
    {F_I, 0x13, 4, 0},
    {F_I, 0x13, 6, 0},
    {F_I, 0x13, 7, 0},
    {F_I, 0x1b, 0, 0},
    {F_SH, 0x13, 1, 0},
    {F_SH, 0x13, 5, 0},
    {F_SH, 0x13, 5, 0x10},
    {F_LD, 0x03, 0, 0},
    {F_LD, 0x03, 1, 0},
    {F_LD, 0x03, 2, 0},
    {F_LD, 0x03, 3, 0},
    {F_LD, 0x03, 4, 0},
    {F_LD, 0x03, 5, 0},
    {F_LD, 0x03, 6, 0},
    {F_S, 0x23, 0, 0},
    {F_S, 0x23, 1, 0},
    {F_S, 0x23, 2, 0},
    {F_S, 0x23, 3, 0},
    {F_B, 0x63, 0, 0},
    {F_B, 0x63, 1, 0},
    {F_B, 0x63, 4, 0},
    {F_B, 0x63, 5, 0},
    {F_B, 0x63, 6, 0},
    {F_B, 0x63, 7, 0},
    {F_U, 0x37, 0, 0},
    {F_U, 0x17, 0, 0},
    {F_JAL, 0x6f, 0, 0},
    {F_JALR, 0x67, 0, 0},
    {F_SYS, 0x73, 0, 0},
    {F_P, 0x13, 6, 0},
    {F_LD, 0x07, 2, 0},
    {F_LD, 0x07, 3, 0},
    {F_S, 0x27, 2, 0},
    {F_S, 0x27, 3, 0},
    {F_LD, 0x07, 1, 0},
    {F_S, 0x27, 1, 0},
    // OP-FP: f3 is the rounding mode or function, f7 the funct5 field
    {F_FP, 0x53, 7, 0x00},
    {F_FP, 0x53, 7, 0x01},
    {F_FP, 0x53, 7, 0x02},
    {F_FP, 0x53, 7, 0x03},
    {F_FP, 0x53, 1, 0x04},
    {F_FP, 0x53, 7, 0x0B},
    {F_FP, 0x53, 2, 0x04},
    {F_R4, 0x43, 7, 0},
    {F_FP, 0x53, 2, 0x14},
    {F_FP, 0x53, 1, 0x14},
    {F_FP, 0x53, 0, 0x14},
    {F_FP, 0x53, 7, 0x08},
    {F_FP, 0x53, 7, 0x1A},
    {F_FP, 0x53, 1, 0x18},
    {F_FP, 0x53, 0, 0x1E},
    {F_FP, 0x53, 0, 0x1C},
    {F_FP, 0x53, 0, 0x1E},
    {F_FP, 0x53, 0, 0x08},
    {F_R, 0x3b, 0, 0},
    {F_R, 0x3b, 0, 0x20},
    {F_R, 0x3b, 0, 1},
    {F_SH, 0x1b, 1, 0},
    {F_SH, 0x1b, 5, 0},
    {F_SH, 0x1b, 5, 0x10},
    {F_R, 0x3b, 1, 0},
    {F_R, 0x3b, 5, 0},
    {F_R, 0x3b, 5, 0x20},
    {F_R, 0x3b, 4, 1},
    {F_R, 0x3b, 5, 1},
    {F_R, 0x3b, 6, 1},
    {F_R, 0x3b, 7, 1},
    {F_R, 0x33, 1, 0x30},
    {F_R, 0x33, 5, 0x30},
    {F_SH, 0x13, 5, 0x18},
    {F_R, 0x3b, 1, 0x30},
    {F_R, 0x3b, 5, 0x30},
    {F_SH, 0x1b, 5, 0x18},
    {F_R, 0x33, 7, 0x20},
    {F_R, 0x33, 5, 0x07},
    {F_R, 0x33, 7, 0x07},
    {F_R, 0x33, 6, 0x20},
    {F_R, 0x33, 4, 0x20},
    {F_R1, 0x13, 5, 0x35, 0x18},
    {F_R1, 0x13, 1, 0x30, 0x04},
    {F_R1, 0x13, 1, 0x30, 0x05},
    {F_R1, 0x3b, 4, 0x04, 0},
    {F_R1, 0x13, 1, 0x30, 0x00},
    {F_R1, 0x1b, 1, 0x30, 0x00},
    {F_R1, 0x13, 1, 0x30, 0x01},
    {F_R1, 0x1b, 1, 0x30, 0x01},
    {F_R1, 0x13, 1, 0x30, 0x02},
    {F_R1, 0x1b, 1, 0x30, 0x02},
    {F_R, 0x33, 1, 0x05},
    {F_R, 0x33, 3, 0x05},
    {F_R, 0x33, 4, 0x05},
    {F_R, 0x33, 5, 0x05},
    {F_R, 0x33, 6, 0x05},
    {F_R, 0x33, 7, 0x05},
    {F_R, 0x3b, 0, 0x04},
    {F_R, 0x33, 2, 0x10},
    {F_R, 0x33, 4, 0x10},
    {F_R, 0x33, 6, 0x10},
    {F_R, 0x3b, 2, 0x10},
    {F_R, 0x3b, 4, 0x10},
    {F_R, 0x3b, 6, 0x10},
    {F_SH, 0x1b, 1, 0x02},
    // Zbs (Bit-Manipulation ISA-extensions 1.0.0): f7 is funct6 in the immediate forms
    {F_R, 0x33, 1, 0x14},
    {F_R, 0x33, 1, 0x24},
    {F_R, 0x33, 1, 0x34},
    {F_R, 0x33, 5, 0x24},
    {F_SH, 0x13, 1, 0x0a},
    {F_SH, 0x13, 1, 0x12},
    {F_SH, 0x13, 1, 0x1a},
    {F_SH, 0x13, 5, 0x12},
    // f3: the width of loads and stores, the OP-V category of arithmetic; f7: funct6
    {F_VSET, 0x57, 7, 0},
    {F_VL, 0x07, 0, 0},
    {F_VL, 0x07, 5, 0},
    {F_VL, 0x07, 6, 0},
    {F_VL, 0x07, 7, 0},
    {F_VS, 0x27, 0, 0},
    {F_VS, 0x27, 5, 0},
    {F_VS, 0x27, 6, 0},
    {F_VS, 0x27, 7, 0},
    {F_V, 0x57, 0, 0x00},
    {F_V, 0x57, 0, 0x02},
    {F_V, 0x57, 0, 0x09},
    {F_V, 0x57, 0, 0x0a},
    {F_V, 0x57, 0, 0x0b},
    {F_V, 0x57, 2, 0x25},
    {F_V, 0x57, 0, 0x20},
    {F_V, 0x57, 0, 0x05},
    {F_V, 0x57, 0, 0x07},
    {F_V, 0x57, 0, 0x04},
    {F_V, 0x57, 0, 0x06},
    {F_V, 0x57, 4, 0x00},
    {F_V, 0x57, 4, 0x02},
    {F_V, 0x57, 4, 0x03},
    {F_V, 0x57, 4, 0x09},
    {F_V, 0x57, 4, 0x0a},
    {F_V, 0x57, 4, 0x0b},
    {F_V, 0x57, 6, 0x25},
    {F_V, 0x57, 4, 0x20},
    {F_V, 0x57, 4, 0x05},
    {F_V, 0x57, 4, 0x07},
    {F_V, 0x57, 4, 0x04},
    {F_V, 0x57, 4, 0x06},
    {F_V, 0x57, 4, 0x25},
    {F_V, 0x57, 4, 0x28},
    {F_V, 0x57, 4, 0x29},
    {F_V, 0x57, 3, 0x00},
    {F_V, 0x57, 3, 0x09},
    {F_V, 0x57, 3, 0x0a},
    {F_V, 0x57, 3, 0x0b},
    {F_V, 0x57, 3, 0x20},
    {F_V, 0x57, 3, 0x03},
    {F_V, 0x57, 3, 0x25},
    {F_V, 0x57, 3, 0x28},
    {F_V, 0x57, 3, 0x29},
    {F_V, 0x57, 3, 0x14},
    {F_V, 0x57, 1, 0x00},
    {F_V, 0x57, 1, 0x02},
    {F_V, 0x57, 1, 0x24},
    {F_V, 0x57, 1, 0x20},
    {F_V, 0x57, 1, 0x04},
    {F_V, 0x57, 1, 0x06},
    {F_V, 0x57, 1, 0x09},
    {F_V, 0x57, 1, 0x0A},
    {F_VM, 0x57, 1, 0x13, 0},
    {F_V, 0x57, 5, 0x00},
    {F_V, 0x57, 5, 0x02},
    {F_V, 0x57, 5, 0x27},
    {F_V, 0x57, 5, 0x24},
    {F_V, 0x57, 5, 0x20},
    {F_V, 0x57, 5, 0x21},
    {F_V, 0x57, 5, 0x04},
    {F_V, 0x57, 5, 0x06},
    {F_V, 0x57, 1, 0x2C},
    {F_V, 0x57, 5, 0x2C},
    {F_V, 0x57, 1, 0x3C},
    {F_V, 0x57, 1, 0x38},
    {F_V, 0x57, 2, 0x2D},
    {F_V, 0x57, 6, 0x2D},
    {F_V, 0x57, 2, 0x2F},
    {F_V, 0x57, 6, 0x2F},
    {F_V, 0x57, 2, 0x30},
    {F_V, 0x57, 2, 0x31},
    {F_V, 0x57, 2, 0x32},
    {F_V, 0x57, 2, 0x33},
    {F_V, 0x57, 2, 0x38},
    {F_V, 0x57, 6, 0x38},
    {F_V, 0x57, 2, 0x3B},
    {F_V, 0x57, 6, 0x3B},
    {F_V, 0x57, 2, 0x3C},
    {F_V, 0x57, 6, 0x3C},
    {F_V, 0x57, 2, 0x3D},
    {F_V, 0x57, 6, 0x3D},
    {F_VU, 0x57, 4, 0x17},
    {F_VU, 0x57, 5, 0x17},
    {F_V, 0x57, 3, 0x27},
    {F_V, 0x57, 0, 0x18},
    {F_V, 0x57, 4, 0x18},
    {F_V, 0x57, 3, 0x18},
    {F_V, 0x57, 3, 0x19},
    {F_V, 0x57, 0, 0x19},
    {F_V, 0x57, 4, 0x19},
    {F_V, 0x57, 3, 0x17},
    {F_V, 0x57, 3, 0x17},
    {F_V, 0x57, 3, 0x00},
    {F_VM, 0x57, 2, 0x10, 16},
    {F_VM, 0x57, 2, 0x14, 1},
    {F_VM, 0x57, 2, 0x14, 17},
    {F_VL, 0x07, 0, 0, 16},
    {F_VL, 0x07, 5, 0, 16},
    {F_VL, 0x07, 6, 0, 16},
    {F_VL, 0x07, 7, 0, 16},
    {F_I, 0x73, 2, 0},
    {F_VM, 0x57, 2, 0x12, 6},
    {F_VM, 0x57, 2, 0x12, 4},
    {F_VM, 0x57, 2, 0x12, 2},
    {F_VM, 0x57, 2, 0x12, 7},
    {F_VM, 0x57, 2, 0x12, 5},
    {F_VM, 0x57, 2, 0x12, 3},
    {F_VM, 0x57, 1, 0x12, 12},
    {F_VM, 0x57, 1, 0x12, 20},
    {F_V, 0x57, 3, 0x2C},
    {F_V, 0x57, 4, 0x2C},
    {F_V, 0x57, 3, 0x2E},
    {F_V, 0x57, 0, 0x1B},
    {F_V, 0x57, 4, 0x1B},
    {F_V, 0x57, 0, 0x1A},
    {F_V, 0x57, 4, 0x1A},
    {F_V, 0x57, 0, 0x1D},
    {F_V, 0x57, 4, 0x1D},
    {F_V, 0x57, 3, 0x1D},
    {F_V, 0x57, 0, 0x1C},
    {F_V, 0x57, 4, 0x1C},
    {F_V, 0x57, 3, 0x1C},
    {F_V, 0x57, 4, 0x1F},
    {F_V, 0x57, 3, 0x1F},
    {F_V, 0x57, 4, 0x1E},
    {F_V, 0x57, 3, 0x1E},
    {F_V, 0x57, 1, 0x18},
    {F_V, 0x57, 5, 0x18},
    {F_V, 0x57, 1, 0x1C},
    {F_V, 0x57, 5, 0x1C},
    {F_V, 0x57, 1, 0x1B},
    {F_V, 0x57, 5, 0x1B},
    {F_V, 0x57, 1, 0x19},
    {F_V, 0x57, 5, 0x19},
    {F_V, 0x57, 5, 0x1D},
    {F_V, 0x57, 5, 0x1F},
    {F_VM, 0x57, 1, 0x12, 3},
    {F_VM, 0x57, 1, 0x12, 2},
    {F_VM, 0x57, 1, 0x12, 7},
    {F_VM, 0x57, 1, 0x12, 6},
    {F_V, 0x57, 2, 0x00},
    {F_V, 0x57, 2, 0x01},
    {F_V, 0x57, 2, 0x02},
    {F_V, 0x57, 2, 0x03},
    {F_V, 0x57, 0, 0x30},
    {F_VU, 0x57, 6, 0x10},
    {F_VM, 0x57, 2, 0x10, 0},
    {F_V, 0x57, 1, 0x01},
    {F_V, 0x57, 1, 0x03},
    {F_VU, 0x57, 5, 0x10},
    {F_VM, 0x57, 1, 0x10, 0},
    {F_V, 0x57, 6, 0x0E},
    {F_V, 0x57, 5, 0x0E},
    {F_V, 0x57, 3, 0x0F},
    {F_VLS, 0x07, 0, 0},
    {F_VLS, 0x07, 5, 0},
    {F_VLS, 0x07, 6, 0},
    {F_VLS, 0x07, 7, 0},
    {F_VSS, 0x27, 0, 0},
    {F_VSS, 0x27, 5, 0},
    {F_VSS, 0x27, 6, 0},
    {F_VSS, 0x27, 7, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
    {F_P, 0, 0, 0},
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
        fatal("internal: large immediate for '%s'", nthStr(opNames, m.op));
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

const char* RISCV::opName(u16 op) { return nthStr(opNames, op); }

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
