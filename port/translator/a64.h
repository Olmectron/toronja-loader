// The translator: AArch64 instructions as the words they are (the few that a64.py's assembly uses, each encoded as GNU as does it).
#pragma once
#include <cstdint>

namespace translator::a64 {

using u32 = uint32_t;

constexpr u32 ZR = 31, SP = 31;
constexpr u32 X = 1u << 31;  // or'ed into an instruction's word: the 64-bit form

enum Cond : u32 { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE };
enum Shift : u32 { LSL, LSR, ASR, ROR };
enum Ext : u32 { UXTB, UXTH, UXTW, UXTX, SXTB, SXTH, SXTW };

// a 32-bit logical immediate (immr << 16 | imms << 10), or ~0 when v isn't one
constexpr u32 bitmask(u32 v) {
    if (!v || !~v) return ~0u;
    for (u32 e = 2; e <= 32; e *= 2) {
        const u32 m = e == 32 ? ~0u : (1u << e) - 1, p = v & m;
        bool same = true;
        for (u32 k = 0; k < 32; k += e) same = same && (v >> k & m) == p;
        if (!same) continue;
        for (u32 r = 0; r < e; r++) {
            const u32 q = r ? ((p << r | p >> (e - r)) & m) : p;  // (p rotated left r: ones from bit 0 up, it was rotated right r)
            if (q && !(q & (q + 1))) {
                u32 ones = 0;
                for (u32 t = q; t; t >>= 1) ones++;
                return r << 16 | (((~(e * 2 - 1) & 0x3F) | (ones - 1)) & 0x3F) << 10;
            }
        }
        return ~0u;
    }
    return ~0u;
}

constexpr u32 rrr(u32 op, u32 d, u32 n, u32 m) { return op | m << 16 | n << 5 | d; }
constexpr u32 rr(u32 op, u32 d, u32 n) { return op | n << 5 | d; }

constexpr u32 movz(u32 d, u32 v, u32 hw = 0) { return 0x52800000 | hw << 21 | v << 5 | d; }
constexpr u32 movn(u32 d, u32 v, u32 hw = 0) { return 0x12800000 | hw << 21 | v << 5 | d; }
constexpr u32 movk(u32 d, u32 v, u32 hw = 0) { return 0x72800000 | hw << 21 | v << 5 | d; }

// data processing: with a shifted register...
enum Dp : u32 {
    AND = 0x0A000000, BIC = 0x0A200000, ORR = 0x2A000000, ORN = 0x2A200000, EOR = 0x4A000000, ANDS = 0x6A000000, BICS = 0x6A200000,
    ADD = 0x0B000000, ADDS = 0x2B000000, SUB = 0x4B000000, SUBS = 0x6B000000,
    ADC = 0x1A000000, ADCS = 0x3A000000, SBC = 0x5A000000, SBCS = 0x7A000000,
    LSLV = 0x1AC02000, LSRV = 0x1AC02400, ASRV = 0x1AC02800, RORV = 0x1AC02C00,
};
constexpr u32 dp(u32 op, u32 d, u32 n, u32 m, u32 shift = LSL, u32 by = 0) { return op | shift << 22 | m << 16 | by << 10 | n << 5 | d; }
constexpr u32 mov(u32 d, u32 m) { return dp(ORR, d, ZR, m); }
// ... with a constant (ADD, SUB and their S forms: 12 bits, also 12 bits up)
constexpr bool add_imm_ok(u32 v) { return v < 4096 || (!(v & 0xFFF) && v >> 12 < 4096); }
constexpr u32 add_imm(u32 op, u32 d, u32 n, u32 v) {
    return op + 0x06000000 | (v < 4096 ? v << 10 : 1u << 22 | (v >> 12) << 10) | n << 5 | d;
}
constexpr u32 logic_imm(u32 op, u32 d, u32 n, u32 v) { return (op & 0x60000000) | 0x12000000 | bitmask(v) | n << 5 | d; }  // AND ORR EOR ANDS
// ... with an extended register
constexpr u32 add_ext(u32 op, u32 d, u32 n, u32 m, u32 ext) { return op | 1 << 21 | m << 16 | ext << 13 | n << 5 | d; }

constexpr u32 bfm(u32 op, u32 d, u32 n, u32 immr, u32 imms) { return op | immr << 16 | imms << 10 | n << 5 | d; }
constexpr u32 ubfx(u32 d, u32 n, u32 lsb, u32 w) { return bfm(0x53000000, d, n, lsb, lsb + w - 1); }
constexpr u32 sbfx(u32 d, u32 n, u32 lsb, u32 w) { return bfm(0x13000000, d, n, lsb, lsb + w - 1); }
constexpr u32 bfxil(u32 d, u32 n, u32 lsb, u32 w) { return bfm(0x33000000, d, n, lsb, lsb + w - 1); }
constexpr u32 bfi(u32 d, u32 n, u32 lsb, u32 w) { return bfm(0x33000000, d, n, (32 - lsb) & 31, w - 1); }
constexpr u32 extr(u32 d, u32 n, u32 m, u32 lsb) { return 0x13800000 | m << 16 | lsb << 10 | n << 5 | d; }
constexpr u32 shift_imm(u32 t, u32 d, u32 n, u32 by) {
    return t == LSL ? bfm(0x53000000, d, n, (32 - by) & 31, 31 - by) : t == LSR ? bfm(0x53000000, d, n, by, 31) : t == ASR ? bfm(0x13000000, d, n, by, 31) : extr(d, n, n, by);
}
constexpr u32 lslx(u32 d, u32 n, u32 by) { return bfm(0xD3400000, d, n, (64 - by) & 63, 63 - by); }
constexpr u32 lsrx(u32 d, u32 n, u32 by) { return bfm(0xD3400000, d, n, by, 63); }
constexpr u32 asrx(u32 d, u32 n, u32 by) { return bfm(0x93400000, d, n, by, 63); }
constexpr u32 sxtw(u32 d, u32 n) { return bfm(0x93400000, d, n, 0, 31); }
constexpr u32 uxth(u32 d, u32 n) { return ubfx(d, n, 0, 16); }
constexpr u32 sxth(u32 d, u32 n) { return sbfx(d, n, 0, 16); }
constexpr u32 sxtb(u32 d, u32 n) { return sbfx(d, n, 0, 8); }

constexpr u32 csel(u32 d, u32 n, u32 m, u32 c) { return 0x1A800000 | m << 16 | c << 12 | n << 5 | d; }
constexpr u32 cset(u32 d, u32 c) { return 0x1A800400 | ZR << 16 | (c ^ 1) << 12 | ZR << 5 | d; }
constexpr u32 madd(u32 d, u32 n, u32 m, u32 a) { return 0x1B000000 | m << 16 | a << 10 | n << 5 | d; }
constexpr u32 mull(bool sgn, u32 d, u32 n, u32 m, u32 a = ZR) { return (sgn ? 0x9B200000 : 0x9BA00000) | m << 16 | a << 10 | n << 5 | d; }
constexpr u32 CLZ = 0x5AC01000, REV = 0x5AC00800, REV16 = 0x5AC00400;
constexpr u32 mrs_nzcv(u32 t) { return 0xD53B4200 | t; }
constexpr u32 msr_nzcv(u32 t) { return 0xD51B4200 | t; }

// memory
enum Mem : u32 {  // the register-offset form's size, direction and register file
    STRB = 0x38200800, LDRB = 0x38600800, LDRSB = 0x38E00800, STRH = 0x78200800, LDRH = 0x78600800, LDRSH = 0x78E00800,
    STR = 0xB8200800, LDR = 0xB8600800, STRS = 0xBC200800, LDRS = 0xBC600800,
};
constexpr u32 mem_w(u32 op, u32 t, u32 n, u32 m) { return op | m << 16 | 2 << 13 | n << 5 | t; }  // [xn, wm, uxtw]
constexpr u32 mem_x(u32 op, u32 t, u32 n, u32 m) { return op | m << 16 | 3 << 13 | n << 5 | t; }  // [xn, xm]
constexpr u32 mem_at(u32 op, u32 t, u32 n, u32 off) { return (op & 0xFFC00000) | 1 << 24 | off / 4 << 10 | n << 5 | t; }  // STR LDR STRS LDRS: [xn, #off]
constexpr u32 ldrx(u32 t, u32 n, u32 off) { return 0xF9400000 | off / 8 << 10 | n << 5 | t; }
constexpr u32 strx(u32 t, u32 n, u32 off) { return 0xF9000000 | off / 8 << 10 | n << 5 | t; }
constexpr u32 pair(u32 op, u32 t, u32 t2, u32 n, u32 off) {  // STR LDR STRS LDRS: ldp, stp
    return (op & 1u << 26 ? 0x2D000000 : 0x29000000) | (op & 1 << 22) | off / 4 << 15 | t2 << 10 | n << 5 | t;
}
constexpr u32 pair8(bool d, bool load, u32 t, u32 t2, u32 n, u32 off) {  // x or d registers
    return (d ? 0x6D000000 : 0xA9000000) | (u32)load << 22 | off / 8 << 15 | t2 << 10 | n << 5 | t;
}

// branches (their distances are put in later)
constexpr u32 BR = 0xD61F0000, RET = 0xD65F03C0, B_ = 0x14000000, BL = 0x94000000, BCOND = 0x54000000, CBZ = 0x34000000, CBNZ = 0x35000000,
              ADR = 0x10000000, ADRP = 0x90000000, NOP = 0xD503201F;

// floating point: s registers, or d ones with D
constexpr u32 D = 1 << 22;
enum Fp : u32 {
    FMUL = 0x1E200800, FDIV = 0x1E201800, FADD = 0x1E202800, FSUB = 0x1E203800, FNMUL = 0x1E208800,
    FMOV = 0x1E204000, FABS = 0x1E20C000, FNEG = 0x1E214000, FSQRT = 0x1E21C000, FCMP = 0x1E202000, FCMPZ = 0x1E202008,
    FCVT_SD = 0x1E624000, FCVT_DS = 0x1E22C000, SCVTF = 0x1E220000, UCVTF = 0x1E230000,
    FCVTNS = 0x1E200000, FCVTPS = 0x1E280000, FCVTMS = 0x1E300000, FCVTZS = 0x1E380000,  // (+ 0x10000: to unsigned)
    FMOV_WS = 0x1E260000, FMOV_SW = 0x1E270000,  // a w register from an s one, an s one from a w one
};
constexpr u32 ins_s(u32 d, u32 i, u32 n, u32 j) { return 0x6E000400 | (i << 3 | 4) << 16 | j << 2 << 11 | n << 5 | d; }  // mov vd.s[i], vn.s[j]
constexpr u32 dup_s1(u32 d, u32 n) { return 0x5E0C0400 | n << 5 | d; }                                                // mov sd, vn.s[1]

// vectors of 64 bits: eight bytes, or four halves with H4
constexpr u32 H4 = 1 << 22;
enum Vec : u32 {
    VADD = 0x0E208400, VSUB = 0x2E208400, SQADD = 0x0E200C00, SQSUB = 0x0E202C00, UQADD = 0x2E200C00, UQSUB = 0x2E202C00,
    SHADD = 0x0E200400, SHSUB = 0x0E202400, UHADD = 0x2E200400, UHSUB = 0x2E202400, CMHS = 0x2E203C00, CMGEZ = 0x2E208800, CMLTZ = 0x0E20A800,
    UABD = 0x2E207400, UADDLV = 0x2E303800, REV32 = 0x2E200800,
};

}  // namespace translator::a64
