// rivr - x86 targets: x86-64 and 32-bit i386 share the backend
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace x86 {

enum Reg : u32 {
  RAX = 0,
  RCX = 1,
  RDX = 2,
  RBX = 3,
  RSP = 4,
  RBP = 5,
  RSI = 6,
  RDI = 7,
  R8 = 8,
  R9 = 9,
  R10 = 10,
  R11 = 11,
  R12 = 12,
  R13 = 13,
  R14 = 14,
  R15 = 15,
  XMM0 = 64,
  XMM14 = 78,
  XMM15 = 79,   // SSE registers as their own class
  MM0 = 80,     // MMX mm0..mm7, vectors with the MMX unit
  FP0 = 88,     // i386: x87 FP0..FP6, virtual until the stackifier (x87.cc)
  ZMM16 = 112,  // AVX-512 zmm16..zmm31, vectors with that unit
};
const u32 NFP = 7, X87_DEPTH = 8;  // virtual x87 registers, slots of the x87 stack
const u32 NMM = 8;                 // MMX registers
const u32 NOP_MAX = 9;             // bytes of the longest nop the SDM recommends
const u32 NOP32_MAX = 7;           // i386: of the longest lea nop
inline bool isX87(u32 r) { return r >= FP0 && r < FP0 + NFP; }
inline bool isMM(u32 r) { return r >= MM0 && r < MM0 + NMM; }

// vector operations: aux bits X_W (REX.W, EVEX.W), X_VEX (VEX.256, three
// operands d, a, b without the two-address copy; VEX.128 with X_V128),
// X_MMX (mm registers, no prefix), X_EVEX (EVEX.512, three operands),
// X_MASK (under k1, zeroing for loads), X_MEM (the source r[2] the base of a
// memory operand at imm: a spill slot, X86::foldSpill); the log2 lane bytes at X_LANE
enum : u32 { X_W = 1u << 0,
             X_VEX = 1u << 1,
             X_MMX = 1u << 2,
             X_EVEX = 1u << 3,
             X_MASK = 1u << 4,
             X_V128 = 1u << 5,
             X_ALIGN = 1u << 6,
             X_MEM = 1u << 7,
             X_LANE = 8,
             X_FLT = 1u << 10,
             X_BLK = 12,
             X_FMA = 16,
             X_FMA213 = 1u << 18,
             X_V256 = 1u << 19,
             X_KREG = 20,
             X_KMASK = 1u << 22 };
// SSSE3, SSE4.1 and AVX are levels: each includes the ones before, AVX2 all
enum Ext : u32 { EXT_AVX2 = 1u << 0,
                 EXT_MMX = 1u << 1,
                 EXT_3DNOW = 1u << 2,
                 EXT_AVX512 = 1u << 3,
                 EXT_SSSE3 = 1u << 4,
                 EXT_SSE41 = 1u << 5,
                 EXT_AVX = 1u << 6 };
// AMD's extended 3DNow! (K6-2+, K6-III+, Athlon; with EXT_3DNOW)
const u32 EXT_3DNOWEXT = 1u << 14;
// 3DNow!'s f32 lanes (AMD 21928): pi2fd truncates, so it converts integers
// of 25 signed bits (at most 2^24 in magnitude) exactly
const u32 VC_3DNOW = VC_FADD | VC_FMUL | VC_FMIN | VC_CMP | VC_LT | VC_LOGIC | VC_RED | VC_CVT | VC_FAPPROX;
const u8 CVT_3DNOW = 25;
// i386: scalar floats in SSE registers (SSE f32, SSE2 also f64), P6 cmov
enum Ext32 : u32 { EXT_SSE = 1u << 7,
                   EXT_SSE2 = 1u << 8,
                   EXT_CMOV = 1u << 9 };
// i386: SSE3's fisttp, truncating x87 stores to integers (Prescott; with SSE2)
const u32 EXT_SSE3 = 1u << 15;
// F16C half precision conversions (with AVX: Ivy Bridge, Bulldozer)
const u32 EXT_F16C = 1u << 10;
// scalar extensions beside the vector units: BMI1, BMI2, LZCNT (ABM), POPCNT, MOVBE, ERMS, FSRM
const u32 EXT_BMI = 1u << 11, EXT_BMI2 = 1u << 12, EXT_LZCNT = 1u << 13, EXT_POPCNT = 1u << 17, EXT_MOVBE = 1u << 19;
const u32 EXT_ERMS = 1u << 20, EXT_FSRM = 1u << 21;
const u32 EXT_SCALAR = EXT_BMI | EXT_BMI2 | EXT_LZCNT | EXT_POPCNT | EXT_MOVBE | EXT_ERMS | EXT_FSRM;
const u32 EXT_SSE42 = 1u << 16;
const u32 EXT_PCLMUL = 1u << 18;

// two-address operations have r[0] = def and r[1] = use of the same vreg
enum Op : u16 {
  // integer operations: aux = 1 for the 32-bit form
  ADD,
  SUB,
  AND,
  OR,
  XOR,
  IMUL,  // d, d, b
  ADDI,
  SUBI,
  ANDI,
  ORI,
  XORI,   // d, d, imm
  IMUL3,  // d, a, imm
  NEG,
  NOT,
  BSWAP,  // d, d
  SHL,
  SHR,
  SAR,
  ROL,
  ROR,  // d, d by cl; rotates: aux = 1 for 32 bits
  SHLI,
  SHRI,
  SARI,
  ROLI,
  RORI,   // d, d, imm
  SHRDI,  // d, d, s, imm: shrd r/m, r, imm8
  CMP,
  CMPI,
  TEST,  // a, b / a, imm / a
  SETCC,
  MOVZX8R,  // d, imm = cc / d, d
  MOVSX8R,
  MOVSX16R,
  MOVSXDR,
  MOVZX16R,
  MOV32R,
  CQO,
  IDIV,
  DIV,
  MULW,   // mulw: rdx:rax = rax * s
  IMULW,  // imulw: rdx:rax = rax * s (signed)
  MOVRI,  // d, imm
  LD8U,
  LD8S,
  LD16U,
  LD16S,
  LD32U,
  LD32S,
  LD64,  // d, base, disp
  ST8,
  ST16,
  ST32,
  ST64,  // base, val, disp; MF_DATA: val, disp
  STI8,
  STI16,
  STI32,
  STI64,  // base, disp, aux = immediate (sign extended to 64 bits)
  LEA,    // d, base, disp
  JCC,    // imm = cc, sym = block
  // scalar SSE, aux = precision (0 single F3, 1 double F2); two-address like ALU ops
  FADD,
  FSUB,
  FMUL,
  FDIV,  // d, d, b
  FAND,
  FANDN,
  FOR,
  FXOR,   // d, d, b (packed bit operations)
  FZERO,  // d: xorps/vxorps d, d without reading d (breaks partial-reg false deps)
  FMIN,
  FMAX,    // d, d, b: d < b ? d : b, d > b ? d : b (minsd, maxsd)
  FSQRT,   // d, s
  ROUNDS,  // SSE4.1 roundsd/roundss d, s; imm = the rounding control byte
  CMPS,    // scalar cmpss/cmpsd d, [d,] b, imm8; aux = precision (0 single F3, 1 double F2)
  VFMADD,  // FMA3 d, d, a, b: d = a * b + d (vfmadd231)
  UCOMI,   // a, b
  CVTSI2F,
  CVTTF2SI,  // d, s with a 64-bit integer side
  CVTF2F,    // d, s; imm = source precision
  MOVQ_FX,
  MOVQ_XF,  // bit moves between register files
  LDF,
  STF,      // movss/movsd load and store
  MOVQ_ST,  // movq m64, xmm (integer-domain 8-byte store)
  SYSCALL,
  WINCALL,   // call of the imported function sym (Windows), aux as P_CALL's
  WINPROBE,  // Windows stack probe loop for frames > 4 pages; imm = frame bytes
  // SSE2 vectors: two-address d, d, s (sseOps table order)
  PADDB,
  PADDW,
  PADDD,
  PADDQ,
  PADDUSB,
  PADDUSW,
  PMINUB,
  PMAXUB,
  PMINSW,
  PMAXSW,
  PSUBB,
  PSUBW,
  PSUBD,
  PSUBQ,
  PAND,
  POR,
  PXOR,
  PMULLW,
  PCMPEQD,
  ADDPS,
  SUBPS,
  MULPS,
  DIVPS,
  MINPS,
  MAXPS,
  ADDPD,
  SUBPD,
  MULPD,
  DIVPD,
  MINPD,
  MAXPD,
  PUNPCKLBW,
  PUNPCKLWD,
  PUNPCKLQDQ,
  PUNPCKLDQ,
  PUNPCKHBW,
  PFADD,
  PFSUB,
  PFMUL,
  PFMIN,
  PFMAX,
  PFCMPEQ,
  PFCMPGE,
  PFCMPGT,
  PFACC,  // 3DNow!, d, d, s
  PSLLW,
  PSRLW,
  PSRAW,
  PSLLD,
  PSRLD,
  PSRAD,
  PSLLQ,
  PSRLQ,  // d, d, imm
  MOVDQU_LD,
  MOVDQU_ST,  // like the integer loads and stores
  MOVDQA,
  PSHUFD,   // d, s / d, s, imm
  MOVQ_XG,  // xmm d from general s, aux = 1 for 64 bits
  VZERO,
  VONES,  // d: pxor d, d and pcmpeqd d, d without reading d
  PMULLD,
  VPBROADCAST,  // AVX2: d, a, b / d, s; imm = lane bytes, 16 for vbroadcastss, 17 sd
  VZEROUPPER,
  EMMS,
  FEMMS,  // after vector code
  PI2FD,
  PF2ID,
  PFRCP,
  PFRSQRT,  // 3DNow!: d, s (the estimates of s's low lane in both)
  PSWAPD,   // 3dnowext: d, s
  PFRCPIT1,
  PFRSQIT1,
  PFRCPIT2,  // 3DNow!: d, d, s
  VPROLI,    // AVX-512 rotate left: d, a, imm
  PCMPEQB,
  PCMPEQW,    // like PCMPEQD
  PMOVMSKB,   // general d from the byte sign bits of s
  PANDN,      // d, d, s: ~d & s
  VPTERNLOG,  // AVX-512: d, d, b, c; imm = truth table (d=0xF0, b=0xCC, c=0xAA)
  BLENDVPS,   // SSE4.1 (d, d, s, <xmm0>) / VEX (d, a, b, m)
  BLENDVPD,
  PBLENDVB,
  BSF,           // d, s: index of the lowest set bit of 64 (s nonzero)
  BSR,           // d, s: index of the highest set bit (s nonzero), aux = 1 for 32 bits
  VPBROADCASTG,  // AVX-512: d from general s
  CMOVCC,        // d, d, s; imm = condition
  BZHI,          // d, s, n: s with the bits from n up cleared
  KMOVK1,        // k1 from general s
  PSHUFB,
  PCMPEQQ,  // SSSE3, SSE4.1: like PCMPEQD
  PTEST,    // SSE4.1 a, b: ZF when a & b is zero
  // narrower integers in lanes, msize = the opcode byte: PMOVX d, base, disp
  // (SSE4.1 pmovzx and pmovsx), VPMOVT base, val, disp (AVX-512 truncating
  // vpmov); PACKSSDW, PACKSSWB, PCMPGTD d, d, s; SHUFPS d, d, s, imm;
  // VEXTRACTI128 d, s (the upper 128 bits, AVX2);
  // 128-bit blocks (AVX2, AVX-512 vbroadcasti32x4, vinserti32x4 and
  // vextracti32x4), the block at X_BLK: VBCASTI128 d, base, disp (every
  // block), VINSERTI128 d, a, base, disp, VEXTRACTM base, s, disp;
  // PSHUFBM d, a, mem (a global's control)
  // F16C: VCVTPH2PS d, s / d, base, disp (halves to singles, msize 1),
  // VCVTPS2PH d, s / base, val, disp (msize 1; rounded by MXCSR.RC);
  // VPINSRW d, z, base, disp / VPEXTRW base, s, disp (16-bit lane 0 mem ops)
  PMOVX,
  PMOVXR,  // reg-to-reg vpmovzx*/vpmovsx*, msize = opcode byte
  VPMOVT,
  PACKSSDW,
  PACKSSWB,
  PACKUSDW,
  PACKUSWB,
  PCMPGTD,
  SHUFPS,
  VSHUFF32X4,
  VSHUFI32X4,
  VPERM2I128,
  VEXTRACTI128,
  VEXTRACTI64X4,
  VBCASTI128,
  VINSERTI128,
  VEXTRACTM,
  PSHUFBM,
  VCVTPH2PS,
  VCVTPS2PH,
  VPINSRW,
  VPEXTRW,
  PEXTRW,  // general d from 16-bit lane imm of s
  PCMPGTB,
  PCMPGTW,
  PCMPGTQ,    // like PCMPGTD (PCMPGTQ: AVX2)
  PMULUDQ,    // like PCMPGTD: the even dwords' 64-bit unsigned products
  PMADDWD,    // SSE2 66 0F F5: signed i16 pairs multiplied and added to i32 lanes
  PMADDUBSW,  // SSSE3/AVX2/AVX-512BW 66 0F 38 04: u8*i8 pairs summed into i16 lanes
  PHADDW,     // SSSE3/AVX2 66 0F 38 01: horizontal i16 pair sums
  VPERMQ,     // AVX2 66 0F 3A W1 00 ib: permute 64-bit lanes across 256-bit vector
  VPMOVWB,    // AVX-512BW F3 0F 38 30: truncate 32x i16 in zmm to 32x i8 in ymm
  VPMOVDW,    // AVX-512F F3 0F 38 33: truncate 16x i32 in zmm to 16x i16 in ymm
  VPMOVQD,    // AVX-512F F3 0F 38 35: truncate 8x i64 in zmm to 8x i32 in ymm
  PSADBW,     // SSE2/AVX2/AVX-512BW 66 0F F6: unsigned byte sum of abs diffs into u64 lanes
  // SSSE3/SSE4.1/AVX2/AVX-512 map 2 (0F 38): abs (unary) and min/max (binary, W1 for 64-bit)
  PABSB,
  PABSW,
  PABSD,
  PABSQ,
  CVTTPS2DQ,
  SQRTPS,
  SQRTPD,
  PMINSB,
  PMINSD,
  PMINUW,
  PMINUD,
  PMAXSB,
  PMAXSD,
  PMAXUW,
  PMAXUD,
  KCMPGT,   // AVX-512 a, b/[mem]: k2 = lanes a > b; imm (or X_LANE if X_MEM) = log2 lane bytes
  KCMPLT,   // AVX-512 a, b/[mem]: k2 = lanes a < b (vpcmp* imm8=1)
  KCMPUGT,  // AVX-512 a, b/[mem]: k2 = lanes a >u b (vpcmpu* imm8=6)
  KCMPULT,  // AVX-512 a, b/[mem]: k2 = lanes a <u b (vpcmpu* imm8=1)
  // AVX-512 lane masks through k2; imm (or X_LANE if X_MEM) = log2 lane bytes
  KCMPEQ,  // a, b/[mem]: k2 = lanes equal (vpcmpeq*)
  CMPPS,   // SSE/AVX: d, a, b, imm = cc (0 eq, 1 lt, 2 le)
  CMPPD,
  KCMPF,    // AVX-512 a, b: k2 = float lanes cmp (imm = cc, aux = X_W for f64)
  VPMOVM2,  // d = k2 lanes all ones (vpmovm2*)
  VPMOVB2M,
  VPTESTMB,  // a: k2 = byte sign bits / nonzero bytes
  KORTESTQ,  // k2: ZF when zero, CF when all ones; imm = log2 lane bytes
  KMOVQG,    // general d = k2
  LEAB,
  JMPR,  // d = address of block sym (RIP relative) / jmp to s
  JMPT,  // i386: jmp to entry s of the table of absolute addresses at block sym
  // memory operands (ISel::memSource), the base and index after the
  // registers as in the loads; aux = 1 for 32 bits, the precision
  ADDM,
  SUBM,
  ANDM,
  ORM,
  XORM,
  IMULM,  // d, d, mem
  FADDM,
  FSUBM,
  FMULM,
  FDIVM,
  FMINM,
  FMAXM,    // d, d, mem
  CMOVCCM,  // d, d, mem; aux = (cc << 1) | (w32 ? 1 : 0)
  CMPM,
  UCOMIM,     // a, mem: cmp a, [m] / ucomis a, [m]
  FSQRTM,     // d, mem
  CVTSI2FM,   // d, mem; aux = p | (i32 ? 2 : 0)
  CVTF2FM,    // d, mem; aux = source precision
  CVTTF2SIM,  // d, mem; aux = source precision
  // as the stores (mem, value; MF_DATA: value), msize bytes: cmp [m], b /
  // cmp [m], aux; read-modify-write (ISel::memUpdate) [m] op= b / aux
  CMPMR,
  CMPMI,
  ADDMR,
  SUBMR,
  ANDMR,
  ORMR,
  XORMR,
  ADDMI,
  SUBMI,
  ANDMI,
  ORMI,
  XORMI,
  ADCI,
  SBBI,   // d, d, imm plus or minus the carry flag
  SBBR,   // d = -CF (sbb d, d), aux = 1 for 32 bits
  TESTI,  // a, imm: the flags of a & imm
  SBB,    // d, d, b: d - b - CF
  ADC,    // d, d, b: d + b + CF
  // the 386 bit instructions on registers, the bit number modulo the operand
  // width: BT a, n / BTI a, imm (CF = the bit), BTS, BTR, BTC d, d, n and
  // BTSI, BTRI, BTCI d, d, imm (set, clear, invert it); aux = 1 for 32 bits
  BT,
  BTI,
  BTS,
  BTR,
  BTC,
  BTSI,
  BTRI,
  BTCI,
  // BMI1, BMI2 (VEX.LZ: three operands, no two-address copy) and LZCNT; aux
  // = 1 for 32 bits: ANDN d, a, b (~a & b); BLSR, BLSMSK, BLSI d, s (s & (s -
  // 1), s ^ (s - 1), s & -s); SHLX, SHRX, SARX d, s, n; RORX d, s, imm; LZCNT
  // d, s (BZHI above)
  ANDN,
  BLSR,
  BLSMSK,
  BLSI,
  SHLX,
  SHRX,
  SARX,
  RORX,
  LZCNT,
  TZCNT,      // BMI1: d, s; aux = 1 for 32 bits
  POPCNT,     // SSE4.2/POPCNT: d, s; aux = 1 for 32 bits
  PCLMULQDQ,  // PCLMULQDQ: d, d, s, imm8
  CRC32,      // SSE4.2: d, d, s; aux = byte width (1, 2, 4, 8)
  INC,
  DEC,  // d, d: d + 1, d - 1 (CF kept), aux = 1 for 32 bits
  // base, disp; MF_DATA: disp: aux the ModRM reg field, 8 + it for 0F 0D
  // (3DNow! prefetch /0, prefetchw /1) instead of 0F 18 (SSE prefetcht0 /1)
  PREFETCH,
  MOVBE_LD,
  MOVBE_ST,  // d, mem / mem, val (msize = 2, 4, 8); MF_DATA: val
  // string operations (DF == 0 by ABI): word form is qword on x86-64, dword on i386
  REPMOVSB,
  REPMOVSW,
  REPSTOSB,
  REPSTOSW,
  P_MV,
  P_LA,
  P_J,
  P_CALL,
  P_RET,
  P_ENTRY,
  P_FMV,
  P_CALLR,
  P_LAF,   // call *s / d = address of function sym
  P_TAIL,  // jmp to function sym: a sibling call (aux as P_CALL's)
  OP_COUNT
};

// i386 operations. x87 ones on virtual registers until the stackifier
// (x87.cc): XLD d, mem as the loads and XST mem, s as the stores, aux the
// memory type (XK_*), XK_POOL a constant; XOP d, a, b (aux XA_*); XOPM d,
// a, mem: d = a op mem (aux XA_* | XA_REV for mem op a | XK_* << 4, the
// address after the registers as in ADDM); XUN d, a
// (aux XU_*); XCONST d (imm 0 fldz, 1 fld1); XCMP a, b: flags of a - b as
// ucomis sets them (aux 1 fucomi), or the status word in ax (aux 0: fnstsw
// ax, which writes eax; AHOP tests its condition codes, aux 0 test ah, 1
// and ah, 2 cmp ah with imm, as GCC does without sahf);
// XLDCW, XSTCW mem: the control word. The stackifier emits XSTK (aux: the
// opcode bytes, the second plus st(imm); one byte below 0x100), XMEM (the
// address as the stores' base; aux: opcode | /digit << 8) and FNSTSW.
enum Op32 : u16 {
  XLD = OP_COUNT,
  XST,
  XOP,
  XUN,
  XCMP,
  XCONST,
  P_XMV,
  XLDCW,
  XSTCW,
  XSTK,
  XMEM,
  FNSTSW,
  AHOP,
  XOPM,
  INT80,  // aux = argument count
  // position-independent code: d = the PC base, by a call of the thunk
  // __x86.get_pc_thunk.<d>, one per function (isel.cc placePcBase)
  PCBASE,
  PUSH,
  POP,
  OP32_END
};
enum XKind : u32 { XK_F32,
                   XK_F64,
                   XK_I16,
                   XK_I32,
                   XK_I64,
                   XK_F80,
                   XK_POOL = 8,
                   XK_TRUNC = 16 };  // XST of an integer by fisttp (SSE3)
enum XArith : u32 { XA_ADD,
                    XA_MUL,
                    XA_SUB,
                    XA_DIV,
                    XA_REV = 8 };
enum XUnary : u32 { XU_CHS,
                    XU_ABS,
                    XU_SQRT };

// read-modify-write: the r/m opcode (8-bit form one below), the 0x81/0x83 /digit
inline constexpr RmwForm rmwForms[] = {
    {::Op::Add, true, ADDMR, ADDMI, 0x01, 0},
    {::Op::Sub, false, SUBMR, SUBMI, 0x29, 5},
    {::Op::And, true, ANDMR, ANDMI, 0x21, 4},
    {::Op::Or, true, ORMR, ORMI, 0x09, 1},
    {::Op::Xor, true, XORMR, XORMI, 0x31, 6},
};

enum Cond : u8 { CB = 2,
                 CAE = 3,
                 CE = 4,
                 CNE = 5,
                 CBE = 6,
                 CA = 7,
                 CS = 8,
                 CNS = 9,
                 CP = 10,
                 CNP = 11,
                 CL = 12,
                 CGE = 13,
                 CLE = 14,
                 CG = 15 };
inline u32 fprec(u8 ty) { return ty == IT_F64 ? 1 : 0; }  // f16 needs AVX512-FP16, f128 a library
enum RelKind : u16 { REL_PC32,
                     REL_CALL32,
                     REL_ABS32 };

inline constexpr u32 argRegs[] = {RDI, RSI, RDX, RCX, R8, R9};
// the registers of integer results 0-6 (several results)
inline constexpr u32 retRegs[] = {RAX, RDX, RDI, RSI, RCX, R8, R9};
// system call arguments: syscall's, i386's int 0x80
inline constexpr u32 sysRegs[] = {RDI, RSI, RDX, R10, R8, R9}, sysRegs32[] = {RBX, RCX, RDX, RSI, RDI, RBP};
// Microsoft x64: the argument registers (xmm0-xmm3 at the same positions),
// those of integer results 0-4
inline constexpr u32 winRegs[] = {RCX, RDX, R8, R9}, winRetRegs[] = {RAX, RDX, RCX, R8, R9};
inline u32 argRegOf(bool win, u32 k) { return win ? winRegs[k] : argRegs[k]; }
inline u32 retRegOf(bool win, u32 k) { return win ? winRetRegs[k] : retRegs[k]; }

inline MInst m2(u16 op, u32 d, u32 b) { return mR(op, d, d, b); }
inline MInst m2i(u16 op, u32 d, i64 imm) { return mI(op, d, d, imm); }
inline MInst mRR(u16 op, u32 d, u32 s) { return mI(op, d, s, 0); }
inline MInst mRRi(u16 op, u32 d, u32 s, i64 imm) { return mI(op, d, s, imm); }
inline MInst mLd(u16 op, u32 d, u32 base, i64 disp) { return mI(op, d, base, disp); }
inline MInst mSt(u16 op, u32 base, u32 val, i64 disp) { return mS(op, base, val, disp); }
inline MInst mRI(u32 d, i64 imm) {
  MInst m;
  m.op = MOVRI;
  m.nd = 1;
  m.r[0] = d;
  m.imm = imm;
  return m;
}
inline MInst mMV(u32 d, u32 s) { return mRR(P_MV, d, s); }

struct X86 : Target {
  u32 immCost(::Op op, i64 v) const override { return v >= INT32_MIN && v <= INT32_MAX ? 0 : 1; }
  bool m32 = false;   // i386: 32-bit mode, x87 floats (i386.cc, x87.cc)
  bool krnl = false;  // krnl microkernel: int $0x80 IoRing ABI, baseAddr 0x1000000000
  explicit X86(bool i386 = false, bool macos = false, bool krnl = false, bool windows = false);
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  u32 flagsRes() override { return RES0; }
  bool addImm(const MInst& m, u32& r, i64& k) override;
  bool dispFits(const MInst& m, i64 d) override;
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool reloadCopy(u32 d, u32 s, MInst& m) override;
  bool fullCopy(const MInst& m) override;
  bool foldSpill(const MFunc& f, MInst& m, u32 j, u32 slot) override;
  // x87 values spill as 80 bits: intermediates may lie outside the double
  // range; vectors whole, aligned as the ABI's stack (16 bytes) at most,
  // through unaligned moves
  u32 spillSize(u8 cls) override { return cls == RC_VEC ? vec.maxBytes() : m32 && cls == RC_INT ? 4
                                                                       : m32 && cls == RC_X87   ? 16
                                                                                                : 8; }
  u32 spillAlign(u8 cls) override { return spillSize(cls) < 16 ? spillSize(cls) : 16; }
  bool vecSpills() override { return true; }
  // the aux bits of a whole vector move of the unit
  u32 vecAux() const;
  // vector operations d = a op s whose s may be a memory operand (X_MEM)
  static bool vecFold(u16 op) { return (op >= PADDB && op <= PUNPCKHBW) || (op >= PFADD && op <= PFACC) || (op >= PMINSB && op <= PMAXUD) || op == PMADDWD; }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool remat(const MInst& m) override {
    if (m.nd == 1 && !m.nu &&
        ((m.op == MOVDQU_LD && (m.flags & MF_DATA) && !(m.aux & X_MASK)) || m.op == VZERO || m.op == VONES ||
         m.op == FZERO || m.op == P_LA || m.op == P_LAF || (m.op == LDF && (m.aux & XK_POOL))))
      return true;
    if (m.op == LEA && (m.flags & MF_FRAME) && m.nd == 1 && m.nu == 1 && m.r[1] == RSP)
      return true;
    if ((m.flags & MF_INARG) && m.nd == 1 && m.nu == 1 && m.r[1] == RSP &&
        (m.op == LD64 || m.op == LD32U || m.op == LD32S || m.op == LDF || (m32 && m.op == XLD)))
      return true;
    if (m32 && m.nd == 1 && !m.nu && ((m.op == XLD && (m.aux & XK_POOL)) || m.op == XCONST))
      return true;
    return m.op == MOVRI && m.nd == 1 && m.nu == 0;
  }
  // immediates, addresses, float constants from integer registers or the
  // pool; x87 arithmetic of registers (a product's operand scaled by 2^-15360)
  bool invariant(const MInst& m) override {
    switch (m.op) {
    case MOVRI:
    case MOVQ_FX:
    case MOVQ_XG:
    case FZERO:
    case VZERO:
    case VONES:
    case PSHUFD:
    case PSLLW:
    case PSRLW:
    case PSRAW:
    case PSLLD:
    case PSRLD:
    case PSRAD:
    case PSLLQ:
    case PSRLQ:
    case VPBROADCAST:
    case VPBROADCASTG:
    case P_LA:
    case P_LAF: return true;
    case LEA: return (m.flags & MF_FRAME) || m.index;
    case LDF: return m.aux & XK_POOL;
    case MOVDQU_LD: return (m.flags & MF_DATA) && !(m.aux & X_MASK);
    default: return m32 && (m.op == XCONST || m.op == XOP || m.op == XUN || (m.op == XLD && (m.aux & XK_POOL)));
    }
  }
  MInst addIndex(u32 d, u32 base, u32 index, u32 shift) override;
  bool enableExt(std::string_view name) override;
  bool enableExt64(std::string_view name);
  bool prefetch = false;  // --cpu +prefetch
  void afterAlloc(MFunc& f) override;
  void finalize(MFunc& f) override;
  u8 flagsRW(const MInst& m);
  void optCompare(MFunc& f, const Vec<u8>& in);
  bool fromAlu(const MBlock& b, u32 k, u32 r);
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  u16 coffReloc(const Reloc& r, i64& addend) override;
  static void importArgs(Obj& o, u32 k, i32 bytes);
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override;
  // emms or femms between MMX code and x87 code, calls and returns (x87.cc)
  void placeEmms(MFunc& f);
  // i386
  void init32();
  void operands32(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber);
  bool enableExt32(std::string_view name);
  // -mieee: x87 results rounded to their type at each operation (else
  // they keep the 80-bit registers' range and precision until stored)
  bool ieee = false;
  bool machineOption(std::string_view name) override;
  void emitStart32(Obj& o, u32 mainIdx, u8 mainTy, bool args);
  // PE start code: the runtime function of main's arguments, the import of ExitProcess
  u32 peArgsFn(const Obj& o);
  u32 peExit(Obj& o);
  void finishText(Obj& o) override;
  u32 pcThunk(Obj& o, u32 r);
  void stackify(MFunc& f);
  // read-only constants of the module (floats, control words): size bytes
  // of bits, an 80-bit one's sign and exponent in top
  Vec<u32> pool;
  u32 poolEntry(IRModule& M, u64 bits, u32 size, u16 top = 0);
  u32 vecPoolEntry(IRModule& M, const u8* d, u32 size);
};

// i386 results: eax, edx (a pair's high word), ecx; P_RET and P_CALL aux
// bits 0-2 for them, bit 3 for st(0); P_RET imm: argument bytes it pops
inline constexpr u32 retRegs32[] = {RAX, RDX, RCX};
const u32 RET_X87 = 8;

}  // namespace x86
