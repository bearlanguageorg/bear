// rivr - CPU models: the ISA extensions they imply and their machine
// description for the list scheduler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "codegen/cpu.h"

// Costs by OpClass: NONE, ALU, SHIFT, MUL, MUL64, DIV, DIV64, LOAD, FLOAD,
// STORE, BRANCH, FADD, FMUL, FDIV, VALU, VMUL, VFP, MULI, LOADEXT, FSTORE. A documented range
// takes its upper end; {} where the CPU has no such unit.

// Intel486 Programmer's Reference Manual (1992), appendix E, tables 10.1
// and 10.3; FPU operations hold the integer unit for clocks minus their
// concurrent execution; AGI: note 4 of the clock count assumptions
enum { I4_IU = 1,
       I4_FPU = 2 };
static const OpCost i486[OC_COUNT] = {
    {},
    {1, 1, 1, I4_IU},
    {2, 2, 2, I4_IU},
    {42, 42, 42, I4_IU},
    {42, 42, 42, I4_IU},
    {43, 43, 43, I4_IU},
    {43, 43, 43, I4_IU},
    {1, 1, 1, I4_IU},
    {3, 3, 3, I4_IU},
    {1, 1, 1, I4_IU},
    {3, 3, 3, I4_IU},
    {10, 10, 3, I4_FPU},
    {16, 16, 3, I4_FPU},
    {73, 73, 3, I4_FPU},
    {},
    {},
    {},
};

// Pentium (P5, P54C): Agner Fog's instruction tables (Pentium and Pentium
// MMX) and microarchitecture manual, chapter 4: U and V pipes, pairable in
// either (ALU, loads, stores), in U only (shifts by an immediate), in V only
// (jumps); multiply 9 and divide 46 not pairable, holding the issue; x87
// operations not paired (but with fxch) on the FPU, fadd and fmul 3, fmul
// every 2 cycles, fdiv 39 of which integer work overlaps 38, FP work 2; fst
// to memory 2 cycles alone, its value needed a cycle early (chapter 4.5);
// MMX 1, multiplies 3, in either pipe
enum { P5_U = 1,
       P5_V = 2,
       P5_FPU = 4 };
static const OpCost p5[OC_COUNT] = {
    {},
    {1, 1, 1, P5_U | P5_V},
    {1, 1, 1, P5_U},
    {9, 9, 9, P5_U, true},
    {9, 9, 9, P5_U, true},
    {46, 46, 46, P5_U, true},
    {46, 46, 46, P5_U, true},
    {1, 1, 1, P5_U | P5_V},
    {1, 1, 1, P5_FPU, true},
    {1, 1, 1, P5_U | P5_V},
    {1, 1, 1, P5_V},
    {3, 1, 1, P5_FPU, true},
    {3, 2, 1, P5_FPU, true},
    {39, 37, 1, P5_FPU, true},
    {1, 1, 1, P5_U | P5_V},
    {3, 1, 1, P5_U | P5_V},
    {},
    {},
    {},
    {2, 2, 2, P5_FPU, true, 1},
};

// Pentium Pro: Intel Architecture MMX Technology Developer's Guide, table
// 2-2 (P6-family execution units by port); division and branches from Agner
// Fog's instruction tables (Pentium Pro, II and III)
enum { P6_P0 = 1,
       P6_P1 = 2,
       P6_P2 = 4,
       P6_P34 = 8 };
static const OpCost p6[OC_COUNT] = {
    {},
    {1, 1, 1, P6_P0 | P6_P1},
    {1, 1, 1, P6_P0},
    {4, 1, 1, P6_P0},
    {4, 1, 1, P6_P0},
    {39, 37, 1, P6_P0},
    {39, 37, 1, P6_P0},
    {3, 1, 1, P6_P2},
    {3, 1, 1, P6_P2},
    {1, 1, 1, P6_P34},
    {1, 1, 1, P6_P1},
    {3, 1, 1, P6_P0},
    {5, 2, 1, P6_P0},
    {38, 37, 1, P6_P0},
    {1, 1, 1, P6_P0 | P6_P1},
    {3, 1, 1, P6_P0},
    {},
};

// Atom (Bonnell): Agner Fog's instruction tables (Intel Atom) and
// microarchitecture manual, chapter 14: two ports, integer loads of one
// cycle, three after a pointer was written, SSE loads four
enum { AT_P0 = 1,
       AT_P1 = 2 };
static const OpCost atom[OC_COUNT] = {
    {},
    {1, 1, 1, AT_P0 | AT_P1},
    {1, 1, 1, AT_P0},
    {5, 2, 1, AT_P0},
    {13, 11, 1, AT_P0},
    {61, 61, 1, AT_P0},
    {207, 207, 1, AT_P0},
    {1, 1, 1, AT_P0},
    {4, 1, 1, AT_P0},
    {1, 1, 1, AT_P0},
    {1, 1, 1, AT_P1},
    {5, 1, 1, AT_P1},
    {5, 2, 1, AT_P0},
    {60, 60, 1, AT_P0},
    {1, 1, 1, AT_P0 | AT_P1},
    {5, 2, 1, AT_P0},
    {5, 1, 1, AT_P1},
};

// MPC603e RISC Microprocessor User's Manual, chapter 6, tables 6-4 to 6-6:
// one integer execute stage, dispatch of two plus a branch
enum { G2_IU = 1,
       G2_LSU = 2,
       G2_FPU = 4,
       G2_BPU = 8 };
static const OpCost g2[OC_COUNT] = {
    {},
    {1, 1, 1, G2_IU},
    {1, 1, 1, G2_IU},
    {5, 5, 1, G2_IU},
    {5, 5, 1, G2_IU},
    {20, 20, 1, G2_IU},
    {20, 20, 1, G2_IU},
    {2, 1, 1, G2_LSU},
    {2, 1, 1, G2_LSU},
    {2, 1, 1, G2_LSU},
    {1, 1, 1, G2_BPU},
    {3, 1, 1, G2_FPU},
    {4, 2, 1, G2_FPU},
    {33, 33, 1, G2_FPU},
    {},
    {},
    {},
    {3, 2, 1, G2_IU},
};

// MPC7400 RISC Microprocessor User's Manual, chapter 6, tables 6-6 to 6-9:
// IU1 multiplies and divides, the VALU (VSIU, VCIU, VFPU) takes one per cycle
enum { G4_IU1 = 1,
       G4_IU2 = 2,
       G4_LSU = 4,
       G4_FPU = 8,
       G4_BPU = 16,
       G4_VALU = 32 };
static const OpCost g4[OC_COUNT] = {
    {},
    {1, 1, 1, G4_IU1 | G4_IU2},
    {1, 1, 1, G4_IU1 | G4_IU2},
    {5, 5, 1, G4_IU1},
    {5, 5, 1, G4_IU1},
    {19, 19, 1, G4_IU1},
    {19, 19, 1, G4_IU1},
    {2, 1, 1, G4_LSU},
    {2, 1, 1, G4_LSU},
    {2, 1, 1, G4_LSU},
    {1, 1, 1, G4_BPU},
    {3, 1, 1, G4_FPU},
    {3, 1, 1, G4_FPU},
    {31, 31, 1, G4_FPU},
    {1, 1, 1, G4_VALU},
    {3, 1, 1, G4_VALU},
    {4, 1, 1, G4_VALU},
    {3, 2, 1, G4_IU1},
};

// POWER8 Processor User's Manual for the Single-Chip Module v1.3, table
// 10-16: two FX pipes (dividers beside them), two LS and two load pipes, two VSU
enum { P8_FX = 3,
       P8_DIV = 12,
       P8_LS = 48,
       P8_LU = 192,
       P8_VS = 768,
       P8_BR = 1024 };
static const OpCost p8[OC_COUNT] = {
    {},
    {2, 1, 1, P8_FX},
    {2, 1, 1, P8_FX},
    {5, 1, 1, P8_FX},
    {5, 1, 1, P8_FX},
    {15, 15, 1, P8_DIV},
    {23, 23, 1, P8_DIV},
    {3, 1, 1, P8_LS | P8_LU},
    {5, 1, 1, P8_LU},
    {1, 1, 1, P8_LS},
    {1, 1, 1, P8_BR},
    {6, 1, 1, P8_VS},
    {6, 1, 1, P8_VS},
    {32, 26, 1, P8_VS},
    {2, 1, 1, P8_VS},
    {7, 1, 1, P8_VS},
    {6, 1, 1, P8_VS},
};

// POWER10, approximated until its User's Manual: four 128-bit execution
// slices per thread domain taking branches too, two loads and two stores per
// cycle, loads 4 (Hot Chips 32, 2020; REDP-5675 2.2); the rest POWER9's
// (POWER9 User's Manual v2.1, table 25-4 and A-1): ALU and shifts 2,
// multiply 5, divide 12-16 and 12-24 every 8 on a divider per two slices,
// vector loads 5, branches 2, FP 5-7, fdiv 27-33 every 7-8, VMX simple 2,
// multiplies 7, VSX float 5-7
enum { P10_SL = 15,
       P10_DIV = 48,
       P10_LD = 192,
       P10_ST = 768 };
static const OpCost p10[OC_COUNT] = {
    {},
    {2, 1, 1, P10_SL},
    {2, 1, 1, P10_SL},
    {5, 1, 1, P10_SL},
    {5, 1, 1, P10_SL},
    {16, 8, 1, P10_DIV},
    {24, 8, 1, P10_DIV},
    {4, 1, 1, P10_LD},
    {5, 1, 1, P10_LD},
    {1, 1, 1, P10_ST},
    {2, 1, 1, P10_SL},
    {7, 1, 1, P10_SL},
    {7, 1, 1, P10_SL},
    {33, 8, 1, P10_SL},
    {2, 1, 1, P10_SL},
    {7, 1, 1, P10_SL},
    {7, 1, 1, P10_SL},
};

// POWER4: Tendler et al., "POWER4 System Microarchitecture", IBM J. Res.
// Dev. 46(1), 2002, and the POWER4 Redbook (SG24-7041) 2.3.8, 2.3.9, 3.1.7:
// two FX, LS and FP units, groups of five, multiplies unpipelined on both FX
// units, divides on FX2, FP six cycles pipelined, fdiv and fsqrt unpipelined
// (two fdiv in parallel average 15 cycles); dependent FX ops every other
// cycle, load-use penalties 2 and 4 (FP) beyond it (970FX User's Manual
// 1.2.1.1, 6.1); multiply, divide and branch latencies: no public source
enum { P4_FX1 = 1,
       P4_FX2 = 2,
       P4_LS = 12,
       P4_FP = 48,
       P4_BR = 64 };
static const OpCost p4[OC_COUNT] = {
    {},
    {2, 1, 1, P4_FX1 | P4_FX2},
    {2, 1, 1, P4_FX1 | P4_FX2},
    {5, 4, 1, P4_FX1 | P4_FX2},
    {7, 6, 1, P4_FX1 | P4_FX2},
    {36, 35, 1, P4_FX2},
    {68, 67, 1, P4_FX2},
    {4, 1, 1, P4_LS},
    {6, 1, 1, P4_LS},
    {1, 1, 1, P4_LS},
    {2, 1, 1, P4_BR},
    {6, 1, 1, P4_FP},
    {6, 1, 1, P4_FP},
    {33, 28, 1, P4_FP},
    {},
    {},
    {},
};

// 970 (G5): the POWER4 core with a VMX unit; its simple, complex and float
// ops take 19, 22 and 25 stages (970FX User's Manual 1.2.1.1): 2, 5 and 8,
// the simple one's 2 itself without public source
enum { G5_VX = 128 };
static const OpCost g5[OC_COUNT] = {
    {},
    {2, 1, 1, P4_FX1 | P4_FX2},
    {2, 1, 1, P4_FX1 | P4_FX2},
    {5, 4, 1, P4_FX1 | P4_FX2},
    {7, 6, 1, P4_FX1 | P4_FX2},
    {36, 35, 1, P4_FX2},
    {68, 67, 1, P4_FX2},
    {4, 1, 1, P4_LS},
    {6, 1, 1, P4_LS},
    {1, 1, 1, P4_LS},
    {2, 1, 1, P4_BR},
    {6, 1, 1, P4_FP},
    {6, 1, 1, P4_FP},
    {33, 28, 1, P4_FP},
    {2, 1, 1, G5_VX},
    {5, 1, 1, G5_VX},
    {8, 1, 1, G5_VX},
};

// POWER6: in order, two FX, LS and FP units and a branch unit: FX 1, loads 2
// (floats 1), multiply 16 and divide 44 and 56 unpipelined, holding both FX
// units, FP 6, divide 32; VMX on the FP units, simple 3, complex and float 7.
// No public source checked (Le et al., IBM J. Res. Dev. 51(6), 2007, is not
// freely available)
enum { P6_FX = 3,
       P6_LS = 12,
       P6_FP = 48,
       P6_BR = 64 };
static const OpCost p6s[OC_COUNT] = {
    {},
    {1, 1, 1, P6_FX},
    {1, 1, 1, P6_FX},
    {16, 16, 1, P6_FX},
    {16, 16, 1, P6_FX},
    {44, 44, 1, P6_FX},
    {56, 56, 1, P6_FX},
    {2, 1, 1, P6_LS},
    {1, 1, 1, P6_LS},
    {1, 1, 1, P6_LS},
    {2, 1, 1, P6_BR},
    {6, 1, 1, P6_FP},
    {6, 1, 1, P6_FP},
    {32, 1, 1, P6_FP},
    {3, 1, 1, P6_FP},
    {7, 1, 1, P6_FP},
    {7, 1, 1, P6_FP},
};

// e5500: its manual (e5500RM) needs an NXP account and was not read; the
// E6500RM (rev. 0) lists no change of the execution units from the e5500 but
// mfocrf (table 1-3), so its table 10-4, upper ends: two simple units, the
// complex one multiplies and divides, one LSU, FPU and branch unit, two per cycle
enum { E55_SFX = 3,
       E55_CFX = 4,
       E55_LSU = 8,
       E55_FPU = 16,
       E55_BU = 32 };
static const OpCost e55[OC_COUNT] = {
    {},
    {1, 1, 1, E55_SFX},
    {2, 2, 1, E55_SFX},
    {4, 1, 1, E55_CFX},
    {7, 4, 1, E55_CFX},
    {16, 16, 1, E55_CFX},
    {26, 26, 1, E55_CFX},
    {3, 1, 1, E55_LSU},
    {4, 1, 1, E55_LSU},
    {3, 1, 1, E55_LSU},
    {1, 1, 1, E55_BU},
    {7, 1, 1, E55_FPU},
    {7, 1, 1, E55_FPU},
    {35, 31, 1, E55_FPU},
    {},
    {},
    {},
};

// e6500: the E6500RM (rev. 0) table 10-4, the e5500's units and an AltiVec
// unit (simple 1, complex 4, float 6); mulld 4-7 every 2-4 (10.4.2.2; 5
// every 2 here), fdiv 35 every 31 (35 here)
enum { E65_VEC = 64 };
static const OpCost e65[OC_COUNT] = {
    {},
    {1, 1, 1, E55_SFX},
    {2, 2, 1, E55_SFX},
    {4, 1, 1, E55_CFX},
    {5, 2, 1, E55_CFX},
    {16, 16, 1, E55_CFX},
    {26, 26, 1, E55_CFX},
    {3, 1, 1, E55_LSU},
    {4, 1, 1, E55_LSU},
    {3, 1, 1, E55_LSU},
    {1, 1, 1, E55_BU},
    {7, 1, 1, E55_FPU},
    {7, 1, 1, E55_FPU},
    {35, 35, 1, E55_FPU},
    {1, 1, 1, E65_VEC},
    {4, 1, 1, E65_VEC},
    {6, 1, 1, E65_VEC},
};

// Cell BE PPE: the Cell BE Programming Handbook (v1.11, 2008), tables A-1
// and A-8, A.5; one thread; in-order, two per cycle; FXU multiply and divide
// unpipelined, stalling issue (mulli 6, mullw 9, mulld 15; divw 10-38, divd
// 10-70: 32 and 64 here); fdiv 74 holds only the FPU; FP 10, 1 per cycle; a
// load's result as an address 5 cycles; VMX simple 4, complex 9 (10 here), float 12
enum { CE_FXU = 1,
       CE_LSU = 2,
       CE_BRU = 4,
       CE_VSU1 = 8,
       CE_VSU2 = 16 };
static const OpCost cell[OC_COUNT] = {
    {},
    {2, 1, 1, CE_FXU},
    {2, 1, 1, CE_FXU},
    {9, 9, 9, CE_FXU},
    {15, 15, 15, CE_FXU},
    {32, 32, 32, CE_FXU},
    {64, 64, 64, CE_FXU},
    {2, 1, 1, CE_LSU},
    {2, 1, 1, CE_LSU},
    {1, 1, 1, CE_LSU},
    {1, 1, 1, CE_BRU},
    {10, 1, 1, CE_VSU1},
    {10, 1, 1, CE_VSU1},
    {74, 74, 1, CE_VSU1},
    {4, 1, 1, CE_VSU1 | CE_VSU2},
    {10, 1, 1, CE_VSU1},
    {12, 1, 1, CE_VSU1},
    {6, 6, 6, CE_FXU},
};

// MIPS R4000 Microprocessor User's Manual, 2nd ed. (Heinrich, 1994):
// section 3.3 (two-cycle load delay), tables 2-2 (multiply and divide:
// total and overlapped cycles) and 6-16 (FPU latency and repeat rate)
enum { R4_IU = 1,
       R4_MD = 2,
       R4_FA = 4,
       R4_FM = 8,
       R4_FD = 16 };
static const OpCost r4k[OC_COUNT] = {
    {},
    {1, 1, 1, R4_IU},
    {1, 1, 1, R4_IU},
    {12, 12, 2, R4_MD},
    {20, 20, 2, R4_MD},
    {75, 75, 75, R4_MD},
    {139, 139, 139, R4_MD},
    {3, 1, 1, R4_IU},
    {3, 1, 1, R4_IU},
    {1, 1, 1, R4_IU},
    {1, 1, 1, R4_IU},
    {4, 3, 1, R4_FA},
    {8, 4, 1, R4_FM},
    {36, 35, 1, R4_FD},
    {},
    {},
    {},
};

// MIPS R5000 Microprocessor User's Manual (1996), chapter 1, tables 1-1 and
// 1-2: dual-issue in-order (one integer, one FP), 1-cycle load delay, 5/9
// cycle mult/dmult, pipelined FPU (fadd 4, fmuld 5 every 2, fdivd 36)
enum { R5_IU = 1,
       R5_MD = 2,
       R5_FP = 4 };
static const OpCost r5k[OC_COUNT] = {
    {},
    {1, 1, 1, R5_IU},
    {1, 1, 1, R5_IU},
    {5, 5, 1, R5_MD},
    {9, 9, 1, R5_MD},
    {36, 36, 1, R5_MD},
    {68, 68, 1, R5_MD},
    {2, 1, 1, R5_IU},
    {2, 1, 1, R5_IU},
    {1, 1, 1, R5_IU},
    {1, 1, 1, R5_IU},
    {4, 1, 1, R5_FP},
    {5, 2, 1, R5_FP},
    {36, 35, 1, R5_FP},
    {},
    {},
    {},
};

// MIPS32 24K/24Kf Processor Core Family Software User's Manual (MD00355),
// tables 11-1 and 11-2 (fast MDU): single-issue in-order 8-stage pipeline,
// 2-cycle load-use, pipelined 3-register mul (5 cycles, repeat 2), 24Kf FPU
enum { M32_IU = 1,
       M32_MD = 2,
       M32_FP = 4 };
static const OpCost m32[OC_COUNT] = {
    {},
    {1, 1, 1, M32_IU},
    {1, 1, 1, M32_IU},
    {5, 2, 1, M32_MD},
    {10, 4, 1, M32_MD},
    {35, 35, 1, M32_MD},
    {},
    {2, 1, 1, M32_IU},
    {2, 1, 1, M32_IU},
    {1, 1, 1, M32_IU},
    {1, 1, 1, M32_IU},
    {4, 1, 1, M32_FP},
    {5, 2, 1, M32_FP},
    {32, 31, 1, M32_FP},
    {},
    {},
    {},
};

// MIPS R10000 Microprocessor User's Manual v1.1, table 1-2 (latency and
// repeat rate of user instructions)
enum { R10_ALU1 = 1,
       R10_ALU2 = 2,
       R10_LS = 4,
       R10_FA = 8,
       R10_FM = 16 };
static const OpCost r10k[OC_COUNT] = {
    {},
    {1, 1, 1, R10_ALU1 | R10_ALU2},
    {1, 1, 1, R10_ALU1},
    {6, 6, 1, R10_ALU2},
    {10, 10, 1, R10_ALU2},
    {35, 35, 1, R10_ALU2},
    {67, 67, 1, R10_ALU2},
    {2, 1, 1, R10_LS},
    {3, 1, 1, R10_LS},
    {1, 1, 1, R10_LS},
    {1, 1, 1, R10_ALU1},
    {2, 1, 1, R10_FA},
    {2, 1, 1, R10_FM},
    {19, 21, 1, R10_FM},
    {},
    {},
    {},
};

// AMD Bulldozer family (Family 15h) with the Bulldozer's values: Agner
// Fog's instruction tables (AMD Bulldozer, FX-6100) and microarchitecture
// manual, chapter 21;
// two ALUs (EX1 multiplies and jumps, EX0 divides), two AGLUs, one store
// per cycle, FP pipes P0/P1 (float, vector multiply) and P2/P3 (vector integer)
enum { BD_EX0 = 1,
       BD_EX1 = 2,
       BD_AG = 12,
       BD_ST = 16,
       BD_P0 = 32,
       BD_P1 = 64,
       BD_P23 = 384 };
static const OpCost bd[OC_COUNT] = {
    {},
    {1, 1, 1, BD_EX0 | BD_EX1},
    {1, 1, 1, BD_EX0 | BD_EX1},
    {4, 2, 1, BD_EX1},
    {6, 4, 1, BD_EX1},
    {48, 43, 1, BD_EX0},
    {79, 75, 1, BD_EX0},
    {4, 1, 1, BD_AG},
    {6, 1, 1, BD_AG},
    {1, 1, 1, BD_ST},
    {1, 2, 1, BD_EX1},
    {6, 1, 1, BD_P0 | BD_P1},
    {6, 1, 1, BD_P0 | BD_P1},
    {27, 22, 1, BD_P0 | BD_P1},
    {2, 1, 1, BD_P23},
    {5, 2, 1, BD_P0},
    {6, 1, 1, BD_P0 | BD_P1},
};

// x86-64-v2, v3 and v4: one table for the out-of-order x86-64 cores from
// Haswell to Zen 4, the upper ends of Agner Fog's instruction tables
// (Haswell, Skylake-X, Zen 1 to 4) and microarchitecture manual (tables
// 10.1, 10.2, 11.1, 11.2: ports, L1 latency 4): four ALUs, shifts and
// branches on two, one multiplier (imul 3), idiv 30 every 30 (64 bits 103
// every 81), two loads, one store; addsd 4, mulsd and fma 5, divsd 20
// every 14, pmulld 10 every 2
enum { X64_P0 = 1,
       X64_P1 = 2,
       X64_P5 = 4,
       X64_P6 = 8,
       X64_LD = 48,
       X64_ST = 64 };
static const OpCost x64g[OC_COUNT] = {
    {},
    {1, 1, 1, X64_P0 | X64_P1 | X64_P5 | X64_P6},
    {1, 1, 1, X64_P0 | X64_P6},
    {3, 1, 1, X64_P1},
    {3, 1, 1, X64_P1},
    {30, 30, 1, X64_P0},
    {103, 81, 1, X64_P0},
    {4, 1, 1, X64_LD},
    {4, 1, 1, X64_LD},
    {1, 1, 1, X64_ST},
    {1, 1, 1, X64_P0 | X64_P6},
    {4, 1, 1, X64_P0 | X64_P1},
    {5, 1, 1, X64_P0 | X64_P1},
    {20, 14, 1, X64_P0},
    {1, 1, 1, X64_P0 | X64_P1 | X64_P5},
    {10, 2, 1, X64_P0},
    {5, 1, 1, X64_P0 | X64_P1},
};

// ARMv6, the ARM1136JF-S / ARM1176JZF-S: ARM1176JZF-S TRM (ARM DDI 0301H)
// chapter 16, cycle timings and interlock behavior: single-issue in-order,
// ALU 1, shifted operand 2, mul 3, umull 4 over 2, loads 3, stores 1; VFP11
// add 4, double multiply 5 over 2, double divide 29 over 28
enum { A11_IU = 1,
       A11_LS = 2,
       A11_VFP = 4 };
static const OpCost a11[OC_COUNT] = {
    {},
    {1, 1, 1, A11_IU},
    {2, 1, 1, A11_IU},
    {3, 1, 1, A11_IU},
    {4, 2, 1, A11_IU},
    {},
    {},
    {3, 1, 1, A11_LS},
    {3, 1, 1, A11_LS},
    {1, 1, 1, A11_LS},
    {1, 1, 1, A11_IU},
    {4, 1, 1, A11_VFP},
    {5, 2, 1, A11_VFP},
    {29, 28, 1, A11_VFP},
    {},
    {},
    {},
};

// Cortex-A7, partial dual issue (Arm DEN0013D, table 2-3). Scalar f32
// and Q-register costs: hardwarebug.org/2014/05/15/cortex-a7-instruction-cycle-timings/
enum { A7_ALU = 3,
       A7_MAIN = 1,
       A7_LS = 4,
       A7_FP = 8 };
static const OpCost a7[OC_COUNT] = {
    {},
    {1, 1, 1, A7_ALU},
    {2, 1, 1, A7_MAIN},
    {3, 1, 1, A7_MAIN},
    {3, 1, 1, A7_MAIN},
    {22, 20, 1, A7_MAIN},
    {},
    {3, 1, 1, A7_LS},
    {3, 1, 1, A7_LS},
    {2, 1, 1, A7_LS},
    {1, 1, 1, A7_ALU},
    {4, 1, 1, A7_FP},
    {4, 1, 1, A7_FP},
    {18, 15, 1, A7_FP},
    {4, 2, 1, A7_FP},
    {4, 4, 1, A7_FP},
    {4, 4, 1, A7_FP},
    {},
    {},
    {},
    {8, 1, 1, A7_FP},
};

// ARMv7-A, the Cortex-A9: Cortex-A9 FPU TRM (ARM DDI 0408I) table 2-1 and
// NEON MPE TRM (DDI 0409G) tables 3-2 to 3-8 (issue cycles, result cycle);
// the integer core by the Cortex-A9 TRM (r4p1, ARM 100511) appendix B: ALU
// 1, a shifted operand 2, mul 4 issuing over 2, smull 5 over 3, loads 3 and
// 4 (bytes, halfwords); the pipes (two ALUs, the multiplier in P0's slot,
// loads, stores, VFP and NEON issue as one unit): no public source;
// vmul.f64 issues over 2 cycles, vdiv.f64 over 20
enum { A9_P0 = 1,
       A9_P1 = 2,
       A9_LS = 4,
       A9_BR = 8 };
static const OpCost a9[OC_COUNT] = {
    {},
    {1, 1, 1, A9_P0 | A9_P1},
    {2, 1, 1, A9_P0 | A9_P1},
    {4, 2, 1, A9_P0},
    {5, 3, 1, A9_P0},
    {},
    {},
    {4, 1, 1, A9_LS},
    {4, 1, 1, A9_LS},
    {1, 1, 1, A9_LS},
    {1, 1, 1, A9_BR},
    {4, 1, 1, A9_LS},
    {6, 2, 1, A9_LS},
    {25, 20, 1, A9_LS},
    {4, 1, 1, A9_LS},
    {7, 2, 1, A9_LS},
    {6, 2, 1, A9_LS},
};

// UltraSPARC III (IIIi, IV): the UltraSPARC IIIi Processor User's Manual
// (Sun, 2003), 3.1.2 and table 4-5: groups of four, two ALUs, the MS pipe
// for loads, stores, multiplies and divides, a branch pipe, FP add and FP
// multiply pipes; lduw and ldx deliver after 2 cycles, other loads after 3
// (FP loads 2 here); mulx 6-9 blocking dispatch 5-8 (7 and 5 here), udiv 40,
// udivx 71, blocking one less; fdivd 20; VIS FGA 3, FGM 4
enum { U3_A0 = 1,
       U3_A1 = 2,
       U3_MS = 4,
       U3_BR = 8,
       U3_FPA = 16,
       U3_FPM = 32 };
static const OpCost us3[OC_COUNT] = {
    {},
    {1, 1, 1, U3_A0 | U3_A1},
    {1, 1, 1, U3_A0 | U3_A1},
    {7, 1, 5, U3_MS},
    {7, 1, 5, U3_MS},
    {40, 1, 38, U3_MS},
    {72, 1, 70, U3_MS},
    {2, 1, 1, U3_MS},
    {2, 1, 1, U3_MS},
    {1, 1, 1, U3_MS},
    {1, 1, 1, U3_BR},
    {4, 1, 1, U3_FPA},
    {4, 1, 1, U3_FPM},
    {20, 18, 1, U3_FPM},
    {3, 1, 1, U3_FPA},
    {4, 1, 1, U3_FPM},
    {},
    {},
    {3, 1, 1, U3_MS},
};

// SPARC T4: the SPARC T4 Supplement (Oracle, draft D0.4, 2012) A.3, table
// A-1, and Oracle's T4 white paper (2012): two per cycle and thread, out of
// order; integer on two slots, multiply 12, divide (sdivx 26-44, sdiv 41-60;
// 35 here), FP and VIS 11, fdivd 37 in the second; loads 5 and stores in the
// load-store unit
enum { N4_S0 = 1,
       N4_S1 = 2,
       N4_LS = 4 };
static const OpCost n4[OC_COUNT] = {
    {},
    {1, 1, 1, N4_S0 | N4_S1},
    {1, 1, 1, N4_S0 | N4_S1},
    {12, 1, 1, N4_S1},
    {12, 1, 1, N4_S1},
    {35, 1, 1, N4_S1},
    {35, 1, 1, N4_S1},
    {5, 1, 1, N4_LS},
    {5, 1, 1, N4_LS},
    {1, 1, 1, N4_LS},
    {1, 1, 1, N4_S1},
    {11, 1, 1, N4_S1},
    {11, 1, 1, N4_S1},
    {37, 1, 1, N4_S1},
    {11, 1, 1, N4_S1},
    {11, 1, 1, N4_S1},
    {},
};

// Alpha 21164 (EV5, EV56): its Hardware Reference Manual (EC-QAEQD-TE,
// 1996), 2.2 and tables 2-8, 2-9: four-issue in order to two integer pipes
// and two FP pipes (E0, E1, FA, FM), integer pipeline of seven stages, FP of
// nine; shifts, byte operations, stores and multiplies on E0, branches on
// E1, loads 2 cycles; the multiplier not pipelined (mull 8 cycles holding it
// 4, mulq 12 and umulh 14 holding it 8; 12 here), the divider neither (divt
// 22 to 60; 22 here); FP add and multiply 4
enum { EV5_E0 = 1,
       EV5_E1 = 2,
       EV5_FA = 4,
       EV5_FM = 8,
       EV5_IMUL = 16,
       EV5_FDIV = 32 };
static const OpCost ev5[OC_COUNT] = {
    {},
    {1, 1, 1, EV5_E0 | EV5_E1},
    {1, 1, 1, EV5_E0},
    {8, 4, 1, EV5_IMUL},
    {12, 8, 1, EV5_IMUL},
    {},
    {},
    {2, 1, 1, EV5_E0 | EV5_E1},
    {2, 1, 1, EV5_E0 | EV5_E1},
    {1, 1, 1, EV5_E0},
    {1, 1, 1, EV5_E1},
    {4, 1, 1, EV5_FA},
    {4, 1, 1, EV5_FM},
    {22, 22, 1, EV5_FDIV},
    {2, 1, 1, EV5_E0},
    {},
    {},
};

// Alpha 21264 (EV6), out of order: its Hardware Reference Manual (Compaq
// DS-0027C-TE, 2002), 2.3: four integer pipes in two clusters, U0 and U1
// (shifts and byte operations, conditional branches; U1 the pipelined
// multiplier, 7 cycles) and L0 and L1 (loads and stores), adds and logic on
// all four, loads 3 (FP 4); FP add and multiply 4 on FA and FM, divt 15
// holding FA 12 cycles; the extra cycle between the clusters is not modeled
enum { EV6_U0 = 1,
       EV6_U1 = 2,
       EV6_L = 12,
       EV6_FA = 16,
       EV6_FM = 32 };
static const OpCost ev6[OC_COUNT] = {
    {},
    {1, 1, 1, EV6_U0 | EV6_U1 | EV6_L},
    {1, 1, 1, EV6_U0 | EV6_U1},
    {7, 1, 1, EV6_U1},
    {7, 1, 1, EV6_U1},
    {},
    {},
    {3, 1, 1, EV6_L},
    {4, 1, 1, EV6_L},
    {1, 1, 1, EV6_L},
    {1, 1, 1, EV6_U0 | EV6_U1},
    {4, 1, 1, EV6_FA},
    {4, 1, 1, EV6_FM},
    {15, 12, 1, EV6_FA},
    {3, 1, 1, EV6_U0},
    {},
    {},
};

// RISC-V generic: an in-order dual-issue core, the U74 (SiFive U74 Core
// Complex Manual 21G3.02.00, 3.3 and table 6, appendix D tables 179-180): a
// pair issues together with at most one memory access, branch, FP operation
// and multiply or divide; ALU 1 (an address one cycle later, agi: not in the
// manual, unmeasured); loads 3 (no delay to most ALU users: not folded), FP
// loads 2; mul 3 pipelined; div 6-68 by the operands, one bit a cycle (its
// unit busy throughout); FP add, multiply and fma 5/7 SF/DF, divide and
// square root 9-58 repeating every 8-58, conversions and compares 4, moves 2
enum { U7_X0 = 1,
       U7_X1 = 2,
       U7_MEM = 4,
       U7_BR = 8,
       U7_MD = 16,
       U7_FP = 32,
       U7_IDIV = 64,
       U7_FDIV = 128 };
static const OpCost rvio[OC_COUNT] = {
    {},
    {1, 1, 1, U7_X0 | U7_X1},
    {1, 1, 1, U7_X0 | U7_X1},
    {3, 1, 1, U7_MD},
    {3, 1, 1, U7_MD},
    {68, 68, 1, U7_IDIV},
    {68, 68, 1, U7_IDIV},
    {3, 1, 1, U7_MEM},
    {2, 1, 1, U7_MEM},
    {1, 1, 1, U7_MEM},
    {1, 1, 1, U7_BR},
    {7, 1, 1, U7_FP},
    {7, 1, 1, U7_FP},
    {58, 58, 1, U7_FDIV},
    {},
    {},
    {},
};

// RISC-V rva23: an out-of-order core whose vector unit issues in order, the
// SpacemiT X100 (K3), measured there (tests/bench/rvlat.cc; no public timing
// manual): four a cycle, three ALUs 1; mulw 2, mul 3, one a cycle; div 4 every
// 3 cycles; two loads a cycle, 3; FP add 3, multiply 4, fma 5, two a cycle;
// fdiv.d 19 every 18 (fdiv.s 11); one vector operation a cycle, vector loads
// (OC_FLOAD) and stores among them; scalar FP loads use K3_LSU (OC_LOAD);
// vector ALU 3, multiply 3-4, reductions 5, float 4-5; vector registers not renamed
enum { K3_ALU = 7,
       K3_MUL = 8,
       K3_DIV = 16,
       K3_LSU = 96,
       K3_FPU = 384,
       K3_FDIV = 512,
       K3_VEC = 1024 };
static const OpCost rvooo[OC_COUNT] = {
    {},
    {1, 1, 1, K3_ALU},
    {1, 1, 1, K3_ALU},
    {2, 1, 1, K3_MUL},
    {3, 1, 1, K3_MUL},
    {4, 3, 1, K3_DIV},
    {4, 3, 1, K3_DIV},
    {3, 1, 1, K3_LSU},
    {3, 1, 1, K3_VEC},
    {1, 1, 1, K3_LSU},
    {1, 1, 1, K3_ALU},
    {3, 1, 1, K3_FPU},
    {5, 1, 1, K3_FPU},
    {19, 18, 1, K3_FDIV},
    {3, 1, 1, K3_VEC},
    {5, 1, 1, K3_VEC},
    {5, 1, 1, K3_VEC},
};

// Cortex-A53 (Arm DDI 0500), dual issue in order. Raspberry Pi 3 timings
// (ocxtal/insn_bench_aarch64) and Pine A64+: FP load to fcvt 5, fcvt 4,
// fmadd through the forwarded accumulator 4. One load/store per cycle.
enum { A53_ALU = 3,
       A53_M = 4,
       A53_L = 8,
       A53_FP = 48,
       A53_V = 16 };
static const OpCost a53[OC_COUNT] = {
    {},
    {1, 1, 1, A53_ALU},
    {2, 1, 1, A53_ALU},
    {3, 1, 1, A53_M},
    {4, 2, 1, A53_M},
    {3, 3, 1, A53_M},
    {3, 3, 1, A53_M},
    {3, 1, 1, A53_L},
    {5, 1, 1, A53_L},
    {1, 1, 1, A53_L},
    {1, 1, 1, A53_ALU},
    {4, 1, 1, A53_FP},
    {4, 1, 1, A53_FP},
    {22, 19, 1, A53_V},
    {2, 1, 1, A53_V},
    {4, 1, 1, A53_V},
    {4, 1, 1, A53_V},
};

// Cortex-A55, Arm ARM-EPM-128372 issue 4, sections 3 and 4. Separate
// 64-bit load and 128-bit store paths, dual scalar FP or one Q operation.
enum { A55_ALU = 3,
       A55_M = 4,
       A55_L = 8,
       A55_S = 16,
       A55_FP = 96,
       A55_V = 32 };
static const OpCost a55[OC_COUNT] = {
    {},
    {1, 1, 1, A55_ALU},
    {2, 1, 1, A55_ALU},
    {3, 1, 1, A55_M},
    {5, 3, 1, A55_M},
    {12, 12, 1, A55_M, true},
    {20, 20, 1, A55_M, true},
    {3, 1, 1, A55_L},
    {3, 1, 1, A55_L},
    {1, 1, 1, A55_S},
    {1, 1, 1, A55_ALU},
    {4, 1, 1, A55_FP},
    {4, 1, 1, A55_FP},
    {22, 19, 1, A55_V},
    {2, 1, 1, A55_V},
    {4, 1, 1, A55_V},
    {4, 1, 1, A55_V},
};

// AArch64 out of order, one table for the architecture levels: Arm's
// Neoverse N1 Software Optimization Guide (PJDOC-466751330-9707 issue 4.0,
// the Cortex-A76's core), section 3; the N2's (PJDOC-466751330-18256 issue
// 5.0, the Cortex-A710's) differs in multiplies (2, umulh 3, two pipes);
// two single-cycle integer pipes and a multi-cycle one (multiply, divide,
// an add with lsl > 4, bfi), two load-store and two FP/ASIMD pipes (V0
// divides); madd W 2, X 4 every 3, umulh 5 every 4, divide 5-12/5-20 not
// pipelined; loads 4, FP and vector 5-6; fmul 3, fmadd 4 (its addend 2,
// late forwarded), fdiv 7-15 every 7; ASIMD Q-form mul 5 every 2 on V0
enum { A64_B = 1,
       A64_S = 6,
       A64_M = 8,
       A64_L = 48,
       A64_V0 = 64,
       A64_V = 192 };
static const OpCost a64[OC_COUNT] = {
    {},
    {1, 1, 1, A64_S | A64_M},
    {2, 1, 1, A64_M},
    {2, 1, 1, A64_M},
    {5, 4, 1, A64_M},
    {12, 12, 1, A64_M},
    {20, 20, 1, A64_M},
    {4, 1, 1, A64_L},
    {6, 1, 1, A64_L},
    {1, 1, 1, A64_L},
    {1, 1, 1, A64_B},
    {2, 1, 1, A64_V},
    {4, 1, 1, A64_V},
    {15, 7, 1, A64_V0},
    {2, 1, 1, A64_V},
    {5, 2, 1, A64_V0},
    {4, 1, 1, A64_V},
};

// PA-8000 (PA-8000..PA-8900): Kumar, "The HP PA-8000 RISC CPU", IEEE Micro
// 17(2), 1997; Hunt, "Advanced Performance Features of the 64-bit PA-8000",
// Compcon 1995: four-wide out of order, two ALUs, two shift/merge units, two
// address units (loads 3 cycles), two pipelined FMAC units (3 cycles) and two
// FP divide/sqrt units (17 single, 31 double); integer multiplies go through
// the stack scratch slot and xmpyu
enum { PA8_ALU = 3,
       PA8_SH = 12,
       PA8_LS = 48,
       PA8_FMAC = 192,
       PA8_FDIV = 768 };
static const OpCost pa8k[OC_COUNT] = {
    {},
    {1, 1, 1, PA8_ALU},
    {1, 1, 1, PA8_SH},
    {16, 12, 1, PA8_LS},
    {24, 16, 1, PA8_LS},
    {70, 70, 1, PA8_ALU},
    {120, 120, 1, PA8_ALU},
    {3, 1, 1, PA8_LS},
    {3, 1, 1, PA8_LS},
    {1, 1, 1, PA8_LS},
    {1, 1, 1, PA8_ALU},
    {3, 1, 1, PA8_FMAC},
    {3, 1, 1, PA8_FMAC},
    {31, 31, 1, PA8_FDIV},
    {1, 1, 1, PA8_ALU},
    {},
    {},
};

// Intel i860XR (1989, 240329-002), chapters 4, 5 and appendix A: single-issue
// in-order core (dual-instruction loops are paired in emit.cc); integer ALU
// and shifts 1, loads and FP loads 2, stores 1; scalar fadd/fsub 3, fmul and
// fmlow 3 (non-pipelined, holding the FP unit); graphics unit fiadd/fisub 1
enum { I86_CORE = 1,
       I86_FA = 2,
       I86_FM = 4 };
static const OpCost i860c[OC_COUNT] = {
    {},
    {1, 1, 1, I86_CORE},
    {1, 1, 1, I86_CORE},
    {3, 3, 1, I86_FM},
    {3, 3, 1, I86_FM},
    {},
    {},
    {2, 1, 1, I86_CORE},
    {2, 1, 1, I86_CORE},
    {1, 1, 1, I86_CORE},
    {1, 1, 1, I86_CORE},
    {3, 3, 1, I86_FA},
    {3, 3, 1, I86_FM},
    {},
    {1, 1, 1, I86_FA},
    {},
    {3, 3, 1, I86_FA},
    {},
    {},
    {1, 1, 1, I86_CORE},
};

// Loop alignment only where the model's documentation gives it: the
// Pentium Pro's loop entries at 16 bytes when less than 8 bytes away
// (Intel Architecture Optimization Manual, 242816-003, 1997, section 3.4.1);
// Bulldozer's hot loops at 32 bytes, its fetch block (AMD Software
// Optimization Guide for Family 15h, 47414 rev. 3.08, sections 1.6.4, 7.1.1);
// the Atom's (Bonnell) at 16 bytes: a loop takes 2 cycles without a 16-byte
// boundary inside, 3-4 with one (Agner Fog, microarchitecture, 14.8); the
// i486's at 16, its fetch line (the Intel486 Programmer's Reference Manual,
// 1992, G.3, asks 16 only for call targets, 4 for jump targets), not
// measured. The Cell PPE dispatches pairs only from 8-byte aligned addresses
// (Cell BE Programming Handbook A.6.1); its record forms and sign-extending
// loads are microcoded (tables A-3, A-4: andi. 11 cycles; measured about 13,
// not pipelined): slowRecord, slowSextLoad. The R10000 fetches four
// instructions a cycle at any alignment but not across a 16-word cache
// block (R10000 Microprocessor User's Manual 1.1, 1.6, stage 1): fetch 16,
// fetchBlock 64; measured on the R12000 (loops across a block 0.77x).
// The Atom's unaligned 16-byte moves are slow even on aligned data (Agner
// Fog's instruction tables, Atom: movdqu/movups; Intel's optimization manual
// 248966, its Atom chapter), measured on the Z550: a daxpy vector loop 18.2
// cycles per element with movdqu, 10.6 with movapd, 13.6 scalar: vecAlign 16.
// A word from vector lanes ends in bsf, 16 cycles on the Atom (Agner Fog's
// tables): vecXfer 16. On the Z550 prefetcht0 silences the hardware
// prefetchers; 256 bytes ahead leaves fewer bus requests outstanding (utf8
// count -27%), 512 recovers them (+27%; kernels +1.9% overall): ahead 512,
// prefetch. The Cortex-A9's NEON results reach the integer core
// 11 cycles late (NEON MPE TRM, DDI 0409G, table 3-10): vecXfer 11.
// The e5500's and e6500's L1 lines are 64 bytes (E6500RM 1.1 and table
// 1-2): line 64.
// The UltraSPARC III prefetches without MMU miss traps (JPS1 Commonality
// 1.0.4, A.49, fcn 0-4): prefetch for ultrasparc3.
// From the 21164 on, loads to $31 and $f31 are prefetches (Alpha
// Architecture Handbook v4, table A-1): prefetch for ev5.
// ev6: the 21264's AMASK (its manual, table 2-15: BWX, FIX, MVI, no CIX),
// prefetches (2.6) and 64-byte Dcache blocks (2.1.5.2): line 64.
// On the i486 bt takes 3 clocks, bts, btr and btc 6, against 1 for or and 2
// for shl with an immediate (Intel486 Programmer's Reference Manual, 1992,
// chapter 26): slowBitOps. The Pentium Pro's register forms are single
// micro-ops as or and shl (Agner Fog's instruction tables), its slowBitOps
// without a source. On the Pentium bt takes 4
// clocks, bts, btr and btc 7-14, none pairable, against 1 for a shift or
// logic operation (Agner Fog's instruction tables): slowBitOps.
// inc and dec take a clock as add on the i486 (chapter 26) and pair in either
// of the Pentium's pipes as add (Agner Fog, microarchitecture, chapter 4), one byte
// against three: incDec; elsewhere add, which writes all flags (Intel's
// optimization manual 248966, 3.5.1.1: inc and dec depend on older flags).
// The Atom's lea runs in the address stage, which waits on ALU and load
// results: rewriting every lea d, [d + x] as add cost UTF-8 lead 27%, thresh
// 23%, SciMark LU 11% there, only those fed by such results gain (Adler-32
// 47%; measured on the Z550): leaAgu.
// i586 is the Pentium: no cmov, MMX only by +mmx; i686 is the Pentium Pro:
// cmov, no MMX (that came with the Pentium II);
// k6 is the K6: out of order, two x86 instructions decoded per clock (AMD
// 21924C), MMX, no cmov (K6-2, K6-III: +3dnow); the Pentium Pro's costs, unmeasured
// Atom (Bonnell) has MMX to SSSE3 and MOVBE (no LZCNT, BMI1 or BMI2: the Z550's CPUID);
// Bulldozer to AVX, no AVX2 and no 3DNow! (Agner Fog, microarchitecture,
// 21.9), LZCNT without BMI1 and BMI2 (AMD's Family 15h guide, 47414 rev.
// 3.08, 2.1: BMI from models 10h, the Piledriver; 9.7: LZCNT), and software
// prefetching at -O3 (47414 6.5); the 7400
// AltiVec; RVA23U64 makes C, B (Zba, Zbb, Zbs), Zicbop, Zicclsm, Zfa, V and
// Zvbb mandatory (RVA23 Profiles 1.0).
// x86-64-v2, v3 and v4 are the System V x86-64 psABI's microarchitecture
// levels as far as rivr has their extensions: v2 SSE4.1 and SSSE3, v3 AVX2
// (with FMA), F16C, BMI1, BMI2, LZCNT, MOVBE, v4 AVX-512 (F, BW, DQ) and those;
// no prefetching and no loop alignment, as plain x86-64.
// POWER4 has fsqrt (POWER4 Redbook 2.3.9; 970FX User's Manual 2.2.1.2), no
// AltiVec or isel; the e5500 isel, no fsqrt or ISA 2.06 conversions (table
// 3-1 of the e500mc manual, its 32-bit predecessor; its ldbrx unknown: the
// e5500RM not read), the e6500 those and AltiVec (E6500RM table 3-1), and
// ldbrx (table 3-12; not implied here); the Cell PPE fsqrt and AltiVec, as
// the 970, ldbrx only microcoded (Cell BE Programming Handbook A.2, table
// A-4); POWER6 fsqrt and its VMX unit (GCC's -mcpu=power6 leaves AltiVec off: no win there); POWER8 ISA 2.07
// frin, friz, frip, frim (FPRND, ISA 2.02) only POWER6 and POWER8 of these
// (not in the 970FX manual's ISA 2.01 or the Cell Handbook's table A-1;
// unsupported in the E6500RM's table 3-1). POWER10 implements
// Power ISA 3.1 (Hot Chips 32), whose AIX and Linux subsets require all of
// these and VMX/VSX (ISA 3.1B, preface); its decode takes 8 (Thompto et al., ISCA 2021, II.B)
// armv8.2 (the Cortex-A76 class) has FP16 arithmetic (the N1 guide's
// H-form FP operations), armv9 (the Cortex-A710 class) SVE and SVE2 (the
// N2 guide, section 2) and FP16; both 4 wide (the N1's dispatch of four
// macro-ops, 4.1), no software prefetching (no source gives its benefit),
// the target's 32-byte loop placement (the guides' 4.9: branch targets at
// 32 bytes; measured on the Cortex-A720); fmaAcc: an fmadd's late
// forwarded addend (both guides: 4 (2))
static const CpuModel models[] = {
    {"i486", "i386 i386-krnl i386-windows", "", false, 1, 1, false, i486, 16, 15, 0, false, false, 0, 0, 0, 0, 0, true, 0, false, 0, 0, 0, 0, true},
    {"i586", "i386 i386-krnl i386-windows", "", false, 2, 1, false, p5, 0, 0, 0, false, false, 0, 0, 0, 0, 0, true, 0, false, 0, 0, 0, 0, true},
    {"i686", "i386 i386-krnl i386-windows", "cmov", true, 3, 0, false, p6, 16, 7, 0, false, false, 0, 0, 0, 0, 0, true},
    {"k6", "i386 i386-krnl i386-windows", "mmx", true, 2, 0, false, p6, 16, 7, 0, false, false, 0, 0, 0, 0, 0, true},
    {"atom", "i386 i386-krnl i386-windows", "cmov,sse2,sse3,ssse3,movbe,prefetch", false, 2, 2, true, atom, 16, 15, 16, false, false, 16, 0, 0, 0, 512, false, 0, false, 0, 0, 0, 0, false, true},
    {"atom", "x86-64 x86-64-macos x86-64-krnl x86-64-windows", "ssse3,movbe,prefetch", false, 2, 2, true, atom, 16, 15, 16, false, false, 16, 0, 0, 0, 512, false, 0, false, 0, 0, 0, 0, false, true},
    {"bulldozer", "i386 i386-krnl i386-windows", "cmov,sse2,sse3,lzcnt,prefetch", true, 4, 0, true, bd, 32, 31, 0, false, false, 0},
    {"bulldozer", "x86-64 x86-64-macos x86-64-krnl x86-64-windows", "avx,f16c,lzcnt,prefetch", true, 4, 0, true, bd, 32, 31, 0, false, false, 0, 0, 0, 0, 0, false, 0, 0, 0, 0, 0, 0, false, false, 0, 0, true},
    {"x86-64-v2", "x86-64 x86-64-macos x86-64-krnl x86-64-windows", "sse4.2", true, 4, 0, true, x64g, 0, 0, 0, false, false, 0},
    {"x86-64-v3", "x86-64 x86-64-macos x86-64-krnl x86-64-windows", "avx2,f16c,bmi,bmi2,lzcnt,movbe,pclmul,erms", true, 4, 0, true, x64g, 0, 0, 0, false, false, 0},
    {"x86-64-v4", "x86-64 x86-64-macos x86-64-krnl x86-64-windows", "avx512,bmi,bmi2,lzcnt,movbe,pclmul,erms,fsrm", true, 4, 0, true, x64g, 0, 0, 0, false, false, 0},
    {"603", "ppc ppc-krnl", "", false, 2, 0, false, g2, 0, 0, 0, false, false, 0},
    {"7400", "ppc ppc-krnl", "altivec", false, 2, 0, false, g4, 0, 0, 0, false, false, 0},
    // POWER4 and 970 fetch aligned 8-word blocks (970FX User's Manual 1.7, 6.1 and
    // 6.2; SG24-7041 2.3.2); out of order from dispatch groups of four and a
    // branch, slots 1 and 2 feeding the second FX, LS and FP queue, a flush
    // (about 20 cycles) where a load reads an older store's bytes in its group
    // or fewer than four instructions after it (970FX User's Manual 6.1, 6.2)
    {"power4", "ppc64 ppc64be", "fsqrt", true, 5, 0, false, p4, 0, 0, 0, false, false, 0, 32, 32, 0, 0, false, 0, false, 5, 6, 4, 20},
    {"970", "ppc64 ppc64be ppc64-krnl", "fsqrt,altivec", true, 5, 0, false, g5, 0, 0, 0, false, false, 0, 32, 32, 0, 0, false, 0, false, 5, 6, 4, 20},
    {"power6", "ppc64 ppc64be", "fsqrt,altivec,fprnd", false, 5, 0, false, p6s, 0, 0, 0, false, false, 0},
    {"e5500", "ppc64 ppc64be", "isel", true, 2, 0, false, e55, 0, 0, 0, false, false, 0, 0, 0, 64},
    {"e6500", "ppc64 ppc64be", "isel,altivec", true, 2, 0, false, e65, 0, 0, 0, false, false, 0, 0, 0, 64},
    {"cell", "ppc64 ppc64be", "fsqrt,altivec", false, 2, 3, false, cell, 8, 4, 0, true, true, 0},
    {"power8", "ppc64 ppc64be", "fsqrt,isel,fpcvt,ldbrx,vsx,fprnd", true, 8, 0, true, p8, 0, 0, 0, false, false, 0},
    {"power10", "ppc64 ppc64be", "fsqrt,isel,fpcvt,ldbrx,vsx,fprnd,isa3", true, 8, 0, false, p10, 0, 0, 0, false, false, 0},
    {"r4000", "mips mipsel", "", false, 1, 0, false, r4k, 0, 0, 0, false, false, 0},
    {"r5000", "mips mipsel mips64 mips64el mips64-krnl", "", false, 2, 0, false, r5k, 0, 0, 0, false, false, 0},
    {"mips32", "mips mipsel", "r1,pref", false, 1, 0, false, m32, 0, 0, 0, false, false, 0},
    {"mips32r2", "mips mipsel", "r2,pref", false, 1, 0, false, m32, 0, 0, 0, false, false, 0},
    {"r10000", "mips mipsel", "", true, 4, 0, false, r10k, 0, 0, 0, false, false, 0, 16, 64},
    {"r10000", "mips64 mips64el mips64-krnl", "pref", true, 4, 0, false, r10k, 0, 0, 0, false, false, 0, 16, 64},
    {"armv6", "arm", "v6", false, 1, 0, false, a11, 0, 0, 0, false, false, 0},
    {"cortex-a7", "arm", "idiv,vfpv4,neon", false, 2, 0, false, a7, 0, 0, 0, false, false, 0, 0, 0, 0, 0, false, 5},
    {"cortex-a53", "arm", "idiv,vfpv4,neon", false, 2, 0, false, a53, 0, 0, 0, false, false, 0},
    {"armv7", "arm", "", true, 2, 0, false, a9, 0, 0, 0, false, false, 11, 0, 0, 0, 0, false, 0, 3},
    // 32-bit sparc runs these as V8+ (their VIS implies it); the UltraSPARC
    // I takes the III's costs (no table of its own)
    {"ultrasparc", "sparc sparc64 sparc64-krnl", "vis", false, 4, 0, false, us3, 0, 0, 0, false, false, 0},
    {"ultrasparc3", "sparc sparc64 sparc64-krnl", "vis2,prefetch", false, 4, 0, false, us3, 0, 0, 0, false, false, 0},
    {"niagara4", "sparc sparc64", "vis3,fmaf,cbcond,prefetch", true, 2, 0, false, n4, 0, 0, 0, false, false, 0, 16, 32},
    {"ev5", "alpha", "prefetch", false, 4, 0, false, ev5, 0, 0, 0, false, false, 0},
    {"ev6", "alpha", "fix,mvi,prefetch", true, 4, 0, false, ev6, 0, 0, 0, false, false, 0, 0, 0, 64},
    {"generic", "rv64 rv64-krnl", "", false, 2, 1, false, rvio, 8, 6, 0, false, false, 0},
    {"rva22", "rv64 rv64-krnl", "c,zba,zbb,zbs,zicbop,zicclsm,zfhmin", true, 4, 0, false, rvooo, 0, 0, 0, false, false, 0, 0, 0, 0, 0, false, 0, 1},
    {"rva23", "rv64 rv64-krnl", "c,zba,zbb,zbs,zicond,zicbop,zicclsm,zfa,zfhmin,v,zvbb,zvfhmin", true, 4, 0, false, rvooo, 0, 0, 0, false, false, 0, 0, 0, 0, 0, false, 0, 1},
    {"cortex-a53", "arm64 arm64-krnl", "", false, 2, 0, false, a53, 0, 0, 0, false, false, 0},
    {"cortex-a55", "arm64 arm64-krnl", "fp16,crc", false, 2, 0, false, a55, 0, 0, 0, false, false, 0, 0, 0, 0, 0, false, 0, 0, 0, 0, 0, 0, false, false, 8, 16},
    {"armv8.2", "arm64 arm64-macos arm64-krnl", "fp16,crc", true, 4, 0, false, a64, 0, 0, 0, false, false, 0, 16, 32, 0, 0, false, 2},
    {"armv9", "arm64 arm64-macos arm64-krnl", "fp16,crc,sve2", true, 4, 0, false, a64, 0, 0, 0, false, false, 0, 16, 32, 0, 0, false, 2},
    {"pa8000", "hppa hppa64", "fma,max2,prefetch", true, 4, 0, false, pa8k, 0, 0, 0, false, false, 0, 0, 0, 64},
    {"i860", "i860", "", false, 1, 0, false, i860c, 0, 0, 0, false, false, 0},
};

static bool inList(std::string_view list, std::string_view w) {
  while (!list.empty()) {
    size_t s = list.find(' ');
    if (list.substr(0, s) == w)
      return true;
    list = s == std::string_view::npos ? std::string_view() : list.substr(s + 1);
  }
  return false;
}

const CpuModel* cpuModel(std::string_view name, std::string_view target, StrBuf& why) {
  StrBuf fits;
  for (const CpuModel& c : models) {
    if (name != c.name)
      continue;
    if (inList(c.targets, target))
      return &c;
    if (!fits.empty())
      fits.put(' ');
    fits.put(c.targets);
  }
  why.clear();
  if (fits.empty())
    why.put("unknown CPU '").put(name).put('\'');
  else
    why.put("CPU '").put(name).put("' does not fit target '").put(target).put("' (only ").put(fits.sv()).put(')');
  return nullptr;
}

// d signed digits take d shifts and d - 1 adds, a chain d deep: the most
// digits whose chain is shorter than the multiplier's latency and, as
// independent products overlap, takes fewer ALU cycles than its occupancy
// (or the cycles it holds the issue stage)
u8 CpuModel::mulDigits(u8 c, u8 step) const {
  if (!cost)
    return 0;
  // the word multiply: 64-bit targets multiply 32-bit values with it too
  const OpCost &a = of(step), &m = of(c);
  u32 units = (u32)__builtin_popcount(a.units), mu = (u32)__builtin_popcount(m.units);
  u32 mocc = m.occ > m.iss ? m.occ : m.iss;
  if (units > width)
    units = width;
  u8 best = 0;
  for (u32 d = 1; d <= 4; d++)
    if (d * a.lat < m.lat && (2 * d - 1) * a.occ * mu < units * mocc)
      best = (u8)d;
  return best;
}
