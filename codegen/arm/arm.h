// rivr - AArch64 target
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "codegen/target.h"

namespace arm {

// x0..x30, SP and XZR share encoding 31 but are distinct here
enum Reg : u32 {
  X0 = 0,
  X8 = 8,
  X15 = 15,
  X16 = 16,
  X17 = 17,
  X30 = 30,
  SP = 31,
  XZR = 32,
  V0 = 64,
  V30 = 94,
  V31 = 95,  // FP/SIMD registers as their own class
};

// integer operations: aux = 1 for the 32-bit (W register) form
enum Op : u16 {
  // rd, rn, rm
  ADD,
  SUB,
  AND,
  ORR,
  EOR,
  ORN,
  BIC,
  EON,
  MUL,
  SDIV,
  UDIV,
  LSLV,
  LSRV,
  ASRV,
  RORV,
  RORVW,
  UMULH,  // rd, rn, rm: the high word of the unsigned product
  SMULH,  // rd, rn, rm: the high word of the signed product
  // rd, rn, imm (31 is SP)
  ADDI,
  SUBI,
  // rd, rn, imm = N:immr:imms of a logical immediate (logImm); ORRI without
  // rn is from xzr
  ANDI,
  ORRI,
  EORI,
  // rd, rn, imm = immr | imms << 8
  UBFM,
  SBFM,
  BFM,   // rd, rd, rn, imm = immr | imms << 8: bfi, bfxil
  EXTR,  // rd, rn[, rm], imm = lsb | 32-bit << 8, as extr rd, rn, rm/rn
  REV,
  REVW,
  REV16W,  // rd, rn: bytes of 64, 32 and each 16 bits reversed
  RBIT,
  CLZ,     // rd, rn: bits reversed, leading zeros
  CRC32,   // rd, rn, rm; aux: sz (0 B, 1 H, 2 W, 3 X) | (C << 2: 0 IEEE, 1 Castagnoli)
  ADDLSL,  // rd, rn, rm, imm: rd = rn + (rm << imm)
  MADD,
  MSUB,  // rd, rn, rm, ra: rd = ra + rn * rm / ra - rn * rm
  // rd, imm = imm16 | hw << 16; MOVK also reads rd
  MOVZ,
  MOVN,
  MOVK,
  // cmp rn, rm / cmp rn, #imm
  CMP,
  CMPI,
  CSET,  // rd, imm = condition
  CSEL,  // rd, rn, rm, imm = condition: rd = cond ? rn : rm
  // loads: rt, base, imm; stores: base, rt, imm
  LDRB,
  LDRH,
  LDRW,
  LDRX,
  LDRSB,
  LDRSH,
  LDRSW,
  STRB,
  STRH,
  STRW,
  STRX,
  LDRS,
  LDRD,
  STRS,
  STRD,  // FP loads and stores
  LDRQ,
  STRQ,  // 128-bit vector loads and stores
  LDRHF,
  STRHF,  // FP half loads and stores
  LDPW,
  LDPX,
  LDPS,
  LDPD,
  LDPQ,
  STPW,
  STPX,
  STPS,
  STPD,
  STPQ,  // paired loads and stores (rt1, rt2, base / base, rt1, rt2)
  // scalar FP, imm = type field (0 S, 1 D, 3 H); conversions add flags
  FADD,
  FSUB,
  FMUL,
  FDIV,  // rd, rn, rm
  FNEG,  // rd, rn
  FSQRT,
  FABS,   // rd, rn
  FRINT,  // rd, rn; imm = type | opcode << 4 (frintn 8, frintp 9, frintm 10, frintz 11, frinta 12)
  FCSEL,  // rd, rn, rm, imm = type | condition << 4: rd = cond ? rn : rm
  FMADD,  // rd, rn, rm, ra: rd = ra + rn * rm rounded once; imm >> 4: negated product (1), addend (2)
  FCMP,   // rn, rm
  FCVT,   // rd, rn; imm = dst type | src type << 4
  SCVTF,
  UCVTF,  // float from 64-bit int
  FCVTZS,
  FCVTZU,  // 64-bit int from float, truncating
  FMOV_FX,
  FMOV_XF,  // bit moves between register files
  BCC,      // imm = condition, sym = block
  CBNZ,
  CBZ,
  SVC,
  // NEON, 128 bits; imm = lane size (0 B, 1 H, 2 S, 3 D; floats 0 S, 1 D)
  VADD,
  VSUB,
  VMUL,
  VAND,
  VORR,
  VEOR,
  VFADD,
  VFSUB,
  VFMUL,
  VFDIV,  // d, n, m
  VFMAX,
  VFMIN,
  VFADDP,  // d, n, m: pairwise float add (reduction)
  VFCMEQ,
  VFCMGT,
  VFCMGE,  // d, n, m: float lane compares
  VUQADD,
  VABS,
  VSMIN,
  VSMAX,
  VUMIN,
  VUMAX,
  VNOT,
  VNEG,
  VFNEG,  // d, n
  VFABS,
  VFSQRT,
  VFCVTZS,
  VSHL,
  VUSHR,
  VSSHR,  // d, n; imm = count, aux = lane bits
  VSRI,   // d, d, n: shift right and insert
  VDUPR,
  VDUPE,  // d from a general register / element 0 of n
  VZIP1,  // d, n, m: zip1 vd.<T>, vn.<T>, vm.<T> (imm = log2 lane bytes)
  VREV64,
  VEXT,   // d, n, m: ext vd.16b, vn.16b, vm.16b, #imm
  VCMEQ,  // d, n, m: lane masks of equality
  VUMINV,
  VUMAXV,
  VSHRN,    // d, n: imm = shift, aux = narrow bits | round << 6
  VMLA,     // d, d, n, m: d += n * m (imm >> 4: subtract, mls)
  VMULL,    // d, n, m: widening multiply; imm = narrow size | uns << 2 | q << 3
  VMLAL,    // d, d, n, m: widening mla/mls; imm = narrow size | uns << 2 | sub << 3 | q << 4
  VADDL,    // d, n, m: widening add/sub (both narrow); imm = narrow size | uns << 2 | sub << 3 | q << 4
  VADDW,    // d, n, m: widening add/sub (n wide, m narrow); imm = narrow size | uns << 2 | sub << 3 | q << 4
  VUQXTN,   // d, [d,] n: unsigned saturating narrow; imm = narrow size
  VCNT,     // d, n: cnt vd.8b, vn.8b
  VADDV,    // d, n: addv <v>d, vn.<t>; imm = sz | (q << 2)
  VUADDLV,  // d, n: uaddlv <v>d, vn.<t>; imm = sz (0 16b, 1 8h, 2 4s)
  VADDP,    // d, n: addp dd, vn.2d (scalar pairwise)
  VUMOV,    // rd, n: umov wd/xd, vn.<T>[idx]; imm = imm5, aux = Q (0 W, 1 X)
  VPMULL,   // d, n, m: pmull vd.1q, vn.1d, vm.1d (64x64->128)
  VBSL,     // d, d, n, m: bsl vd.16b, vn.16b, vm.16b (d = (n & d) | (m & ~d))
  // SVE, p0 the governing predicate; imm = lane size (0 B .. 3 D)
  WHILELT,  // rem: p0 = lanes below rem
  PTRUE,    // p0 = all lanes
  CNTP,     // d = active lanes of p0
  CNTV,     // d = lanes of a whole vector (cntb, cnth, cntw, cntd)
  ZLD1,
  ZST1,  // like loads and stores, [xn] or [xn, xm, lsl #size]
  ZLDR,
  ZSTR,   // unpredicated scalable spill loads/stores: [xn|sp, #imm, mul vl]
  ADDVL,  // xd|sp, xn|sp, #imm: add imm * VL
  ZADD,
  ZSUB,
  ZAND,
  ZORR,
  ZEOR,
  ZFADD,
  ZFSUB,
  ZFMUL,  // d, n, m
  ZUQADD,
  ZABS,
  ZSMIN,
  ZSMAX,
  ZUMIN,
  ZUMAX,
  ZNOT,
  ZNEG,
  ZFNEG,
  ZFABS,  // d, n under p0
  ZMUL,
  ZFDIV,    // d, d, m under p0, after movprfx d, n
  MOVPRFX,  // d, n
  ZLSL,
  ZLSR,
  ZASR,  // d, n; imm = count, aux = lane bits
  ZDUPR,
  ZDUPE,  // d from a general register / element 0 of n
  // lane masks and first-faulting loads, p1 a scratch predicate
  ZCMPEQ,   // d, n, m: cmpeq p1, then d = p1 lanes all ones
  ZALL,     // [d,] n: cmpeq p1 of n with 0 (EQ when none), d = cset eq
  ZFIRST,   // d, n: active lanes before n's first zero (brkb, cntp)
  ZLOADED,  // d: active lanes the first-faulting loads read (rdffr, cntp)
  ZRDFFR,   // p0 = those lanes (rdffr p0.b, p0/z)
  ZTEST,    // n, m: cmpeq p1 (cmpne with aux 1) of n and m, EQ when no lane is set
  ZFIRSTC,  // d, n, m: active lanes before the first set by that compare
  SETFFR,
  ZLDFF1,  // like ZLD1, [xn, xm, lsl #size] or [xn, xzr]
  ZSRI,
  ZXAR,  // SVE2 d, d, n: shift right and insert; xar after movprfx
  // NEON narrower elements: VLDN rt, base, imm and VSTN base, rt, imm of aux
  // bytes (ldr/str b, h, s, d); VXTL d, n (ushll/sshll #0 of imm = log2
  // source lane bytes, aux 1 signed); VXTN d, n (xtn to imm = log2 lane bytes)
  VLDN,
  VSTN,
  VXTL,
  VXTN,
  VFCVTL,
  VFCVTN,  // d, n: the low 4 halves to singles, singles to the low 4 halves
  VCMGT,
  VCMHI,
  ZCMPGT,  // d, n, m: lanes n > m as masks (SVE through p1, like ZCMPEQ)
  ZCMPHI,  // d, n, m: unsigned lanes n > m as masks (SVE through p1)
  ZRED,    // d, n: uaddv, eorv, orv, andv (aux 0 to 3) of n's lanes under p0
  ZFADDV,  // d, n: the float sum of n's lanes under p0 (any order)
  ZINDEX,  // d, n: lane j is n + j (index zd.T, n, #1)
  // interleaved structures of imm fields in v28.. (z28..), implicit: NEON
  // ld2-4/st2-4 [n] (aux size | Q << 2), structure by structure into lane
  // aux >> 2 with [n] post-incremented (d = n, aux size | lane << 2); SVE
  // ld2b-ld4d/st2b-st4d like ZLD1 (aux size | governing p1 << 2)
  VLDSEG,
  VSTSEG,
  VLDSEGL,
  VSTSEGL,
  ZLDSEG,
  ZSTSEG,
  ZUNPK,   // d, n: uunpklo/sunpklo (aux 1) to lanes of imm = log2 bytes
  ZUZP1,   // d, n: uzp1 d, n, n to lanes of imm = log2 bytes (the even halves)
  VFMLA,   // d, d, n, m: d += n * m, imm >> 4 = 1 negates the product (fmls)
  VFMLAL,  // d, d, n, m: FEAT_FHM f16->f32 widening FMA; imm = q | (sub << 4)
  ZFMLA,   // d, d, n, m under p0: fmla, fmls, fnmla, fnmls by imm >> 4 as FMADD
  ZMLA,    // d, d, n, m under p0: integer mla, mls by imm >> 4
  // TSTI rn, imm (N:immr:imms of logImm) and TST rn, rm: the flags of rn & imm
  TSTI,
  TST,
  CSINC,
  CSINV,
  CSNEG,  // rd, rn, rm, imm = condition: rd = cond ? rn : rm + 1 / ~rm / -rm
  SBC,    // rd, rn, rm: rd = rn - rm - !C
  TBZ,
  TBNZ,   // rn, imm = bit, sym = block
  FMOVI,  // rd, imm = imm8 | type << 8: fmov of a float immediate
  ADRB,
  BRR,       // d = address of block sym / br to n
  PRFM,      // base, imm as the stores' (no update forms); aux = prfop (0 pldl1keep, 16 pstl1keep)
  MOPSCOPY,  // FEAT_MOPS: cpyfp/cpyfm/cpyfe [x9]!, [x10]!, x11!
  MOPSSET,   // FEAT_MOPS: setp/setm/sete [x9]!, x11!, x10
  P_CALLR,
  P_LAF,  // blr n / d = address of function sym
  P_MV,
  P_LA,
  P_ADRP,
  P_J,
  P_CALL,
  P_RET,
  P_ENTRY,
  P_FMV,
  P_TAIL,  // b to function sym: a sibling call (aux as P_CALL's)
  OP_COUNT
};

enum Ext : u32 { EXT_SVE = 1u << 0,
                 EXT_SVE2 = 1u << 1,
                 EXT_FP16 = 1u << 2,
                 EXT_FHM = 1u << 3,
                 EXT_MOPS = 1u << 4 };

enum Cond : u8 { EQ = 0,
                 NE = 1,
                 HS = 2,
                 LO = 3,
                 MI = 4,
                 HI = 8,
                 LS = 9,
                 GE = 10,
                 LT = 11,
                 GT = 12,
                 LE = 13 };
inline u32 ftype(u8 ty) { return ty == IT_F32 ? 0 : ty == IT_F64 ? 1
                                                                 : 3; }
// REL_ADRP: adrp alone; REL_ADRP_ADD: adrp + add :lo12:; REL_LO12 + log2 of
// the access size: a load or store with the low 12 bits scaled (the last kind)
enum RelKind : u16 { REL_CALL26,
                     REL_JUMP26,
                     REL_ADRP,
                     REL_ADRP_ADD,
                     REL_LO12 };

inline MInst mMV(u32 rd, u32 rs) { return mI(P_MV, rd, rs, 0); }

// emits movz/movn/movk for a 64-bit constant through cb(op, imm16, hw)
template <class F>
void liGen(u64 v, F cb) {
  u32 c[sizeof v / sizeof(u16)], zeros = 0, ones = 0;
  for (u32 k = 0; k < countof(c); k++) {
    c[k] = (v >> (16 * k)) & 0xffff;
    zeros += c[k] == 0;
    ones += c[k] == 0xffff;
  }
  bool inv = ones > zeros;
  u32 skip = inv ? 0xffff : 0;
  bool first = true;
  for (u32 k = 0; k < countof(c); k++) {
    if (c[k] == skip)
      continue;
    if (first)
      cb(inv ? MOVN : MOVZ, inv ? ~c[k] & 0xffff : c[k], k);
    else
      cb(MOVK, c[k], k);
    first = false;
  }
  if (first)
    cb(inv ? MOVN : MOVZ, 0, 0);
}

// the float bits of type ty as fmov's 8-bit immediate (VFPExpandImm: sign,
// exponent NOT(b):b..b:cd, fraction efgh, the rest zero), 0x100 | imm8, or 0
inline u32 fpImm8(u64 v, u8 ty) {
  u32 fb = ty == IT_F64 ? 52 : ty == IT_F32 ? 23
                                            : 0,
      rep = ty == IT_F64 ? 8 : 5;
  if (!fb || v & ((1ull << (fb - 4)) - 1))
    return 0;
  u32 top = fb + rep + 3, b = (u32)(v >> (top - 2)) & 1;
  u64 run = (v >> (fb + 2)) & ((1ull << rep) - 1);
  if (((v >> (top - 1)) & 1) == b || run != (b ? (1ull << rep) - 1 : 0))
    return 0;
  return 0x100 | (u32)(v >> top & 1) << 7 | b << 6 | (u32)(v >> (fb - 4) & 0x3f);
}

void li(Vec<MInst>& out, u32 rd, i64 v);
// the N:immr:imms encoding of v as a logical immediate of the 64-bit form
// (w32: of the 32-bit form, from v's low half), -1 if it has none: a
// rotated run of ones in an element of 2 to 64 bits, repeated (LLVM's
// AArch64_AM::processLogicalImmediate)
inline i32 logImm(u64 v, bool w32) {
  if (w32)
    v = (v & 0xffffffffull) | v << 32;
  if (!v || v == ~0ull)
    return -1;
  u32 size = 64;
  while (size > 2) {
    u32 h = size / 2;
    u64 m = (1ull << h) - 1;
    if ((v & m) != (v >> h & m))
      break;
    size = h;
  }
  u64 mask = size == 64 ? ~0ull : (1ull << size) - 1;
  v &= mask;
  auto shifted = [](u64 x) { return x && !(((x | (x - 1)) + 1) & (x | (x - 1))); };
  u32 rot, ones = (u32)__builtin_popcountll(v);
  if (shifted(v)) {
    rot = (u32)__builtin_ctzll(v);
  } else {
    // the ones wrap around: the zeros are the run
    if (!shifted(~v & mask))
      return -1;
    rot = (u32)__builtin_ctzll(~v & mask) + size - ones;
  }
  u32 immr = (size - rot) & (size - 1);
  u32 imms = ((~(size - 1) << 1) | (ones - 1)) & 0x3f;
  u32 n = size == 64;
  return (i32)(n << 12 | immr << 6 | imms);
}

struct ARM : Target {
  bool krnl = false;
  explicit ARM(bool macos = false, bool krnl = false);
  u32 constCost(i64 v) const override {
    Vec<MInst> t;
    li(t, 0, v);
    return t.n;
  }
  u32 immCost(::Op op, i64 v) const override {
    bool imm = op == ::Op::Add ? v > -4096 && v < 4096 : logImm((u64)v, false) >= 0;
    return imm ? 0 : constCost(v);
  }
  void isel(IRModule& m, IRFunc& f, MFunc& mf) override;
  void operands(const MInst& m, Vec<u32>& uses, Vec<u32>& defs, bool& clobber) override;
  void schedInfo(const MInst& m, SchedInfo& s) override;
  u32 flagsRes() override { return RES0; }
  MInst spillLoad(u32 reg, u32 slot, u8 cls) override;
  MInst spillStore(u32 reg, u32 slot, u8 cls) override;
  bool reloadCopy(u32 d, u32 s, MInst& m) override;
  bool fullCopy(const MInst& m) override;
  // NEON's q registers (16 bytes); SVE's scalable slots are marked by size 0, align 16
  u32 spillSize(u8 cls) override { return cls == RC_VEC ? (ext & EXT_SVE ? 0 : 16) : 8; }
  u32 spillAlign(u8 cls) override { return cls == RC_VEC ? 16 : 8; }
  bool vecSpills() override { return true; }
  bool isCopy(const MInst& m, u32& d, u32& s) override;
  bool earlyDef(const MInst& m) override { return (m.aux & 3) && m.op >= STRB && m.op <= STRX; }
  bool remat(const MInst& m) override {
    if ((m.op == MOVZ || m.op == MOVN || m.op == ORRI || m.op == FMOVI || m.op == P_LA || m.op == P_ADRP || m.op == P_LAF) &&
        m.nd == 1 && m.nu == 0)
      return true;
    if (m.op == ADDI && (m.flags & MF_FRAME) && m.nd == 1 && m.nu == 1 && m.r[1] == SP)
      return true;
    if ((m.flags & MF_INARG) && m.nd == 1 && m.nu == 1 && m.r[1] == SP && (m.op == LDRX || m.op == LDRD))
      return true;
    return false;
  }
  u32 rematCost(const MInst& m) override { return m.op == P_LA || m.op == P_LAF ? 2 : 1; }
  // mov and movk chains, addresses, float constants, vector splats and length
  bool invariant(const MInst& m) override {
    return m.op == MOVZ || m.op == MOVN || m.op == MOVK || (m.op == ORRI && !m.nu) || m.op == FMOVI || m.op == P_LA || m.op == P_ADRP || m.op == P_LAF || m.op == FMOV_FX ||
           (m.op == LDRD && (m.aux & 4)) || m.op == VDUPR || m.op == VDUPE || m.op == ZDUPR || m.op == ZDUPE || m.op == CNTV || (m.op == ADDI && (m.flags & MF_FRAME));
  }
  bool enableExt(std::string_view name) override;
  MInst addIndex(u32 d, u32 base, u32 index, u32 shift) override;
  void afterAlloc(MFunc& f) override;
  void finalize(MFunc& f) override;
  void emit(MFunc& f, Obj& o) override;
  void emitStart(Obj& o, u32 mainIdx, u8 mainTy, bool args) override;
  void applyReloc(Obj& o, const Reloc& r, u64 P, u64 S) override;
  void elfRelocs(const Reloc& r, Vec<ElfReloc>& out) override;
  const char* opName(u16 op) override;
  const char* regName(u32 r, char* buf) override;
  u8 symKind(u16 op) override;
  u32 dwarfReg(u32 r) override;
};

}  // namespace arm
