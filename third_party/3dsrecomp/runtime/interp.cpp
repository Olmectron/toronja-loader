// An interpreter for the guest's code, one instruction at a time: what runs a function the recompiler never found (core.cpp's
// dispatch_miss), so the game goes on, slowly there, until the next build has it.
//
// Each instruction does what tools/recomp/arm.py and thumb.py lower it to, statement for statement: the same helpers (cpu.h), the
// same order of reads and writes, the same things left undefined. tools/test_interp.py runs random instructions through both and
// compares every register, flag and byte of memory.
#include "cpu.h"

// cpu.h's GADDR is a macro that names its argument more than once on the Switch (a compare and a select). The loads and stores of
// several registers here count as they go (ea + 4 * k++): the count moved twice at each, so every push, pop, ldm and stm skipped
// every other word, and the caller's stack was written over (a jump to 1 in a video decoder, 2026-12-16; on a PC GADDR is the
// address alone, and tests there passed). A function takes it once.
static inline u32 guest_addr_once(u32 a) { return GADDR(a); }
static inline u8 *interp_mem(u8 *m, u32 a) { return m + guest_addr_once(a); }
#undef RD8
#undef RD16
#undef RD32
#undef WR8
#undef WR16
#undef WR32
#define RD8(a) (*(u8 *)interp_mem(M, a))
#define RD16(a) (*(u16_u *)interp_mem(M, a))
#define RD32(a) (*(u32_u *)interp_mem(M, a))
#define WR8(a, v) (*(u8 *)interp_mem(M, a) = (u8)(v))
#define WR16(a, v) (*(u16_u *)interp_mem(M, a) = (u16)(v))
#define WR32(a, v) (*(u32_u *)interp_mem(M, a) = (u32)(v))

#pragma STDC FP_CONTRACT OFF
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off")  // (as the generated code's -ffp-contract=off: a*b+c is two operations on a 3DS)
#endif

extern "C" {
// One instruction at pc (bit 0: Thumb). Returns what kind it was; *next is where the guest goes on (bit 0: Thumb), *aux the
// return address of a call (with its Thumb bit, as lr has it), a supervisor call's number, or an undefined instruction's word.
enum { INTERP_OP, INTERP_JUMP, INTERP_CALL, INTERP_BRANCH, INTERP_SVC, INTERP_UNDEFINED };
int rt_interp_step(CPU *c, u32 pc, u32 *next, u32 *aux);
}

namespace {

struct Step {
    CPU *c;
    u32 addr;      // the instruction's, without the Thumb bit
    bool jump;     // it wrote the pc
    u32 tpc;
    bool undefined;
};

inline bool cond_holds(const CPU *c, u32 cond) {
    switch (cond) {
    case 0: return c->zf;
    case 1: return !c->zf;
    case 2: return c->cf;
    case 3: return !c->cf;
    case 4: return c->nf;
    case 5: return !c->nf;
    case 6: return c->vf;
    case 7: return !c->vf;
    case 8: return c->cf && !c->zf;
    case 9: return !c->cf || c->zf;
    case 10: return c->nf == c->vf;
    case 11: return c->nf != c->vf;
    case 12: return !c->zf && c->nf == c->vf;
    case 13: return c->zf || c->nf != c->vf;
    default: return true;
    }
}

inline u32 sx(u32 v, int bits) {
    const u32 m = 1u << (bits - 1);
    return (v ^ m) - m;
}

// ---------------------------------------------------------------- ARM
// (arm.py's R and W: r15 reads as the instruction's address + 8, and a write to it is a jump)
inline u32 R(const Step &s, u32 n, u32 pc_extra = 0) { return n == 15 ? (s.addr & ~3u) + 8 + pc_extra : s.c->r[n]; }
inline void W(Step &s, u32 n, u32 v) {
    if (n == 15) s.jump = true, s.tpc = v;
    else s.c->r[n] = v;
}

// arm.py's shift_imm: the value, and the carry out if there is one (has_c)
inline u32 shift_imm(const CPU *c, u32 x, u32 t, u32 n, u32 *co, bool *has_c) {
    *has_c = true;
    if (t == 0) {
        if (n == 0) {
            *has_c = false;
            return x;
        }
        *co = (x >> (32 - n)) & 1;
        return x << n;
    }
    if (t == 1) {
        if (n == 0) {
            *co = x >> 31;
            return 0;
        }
        *co = (x >> (n - 1)) & 1;
        return x >> n;
    }
    if (t == 2) {
        if (n == 0) {
            *co = x >> 31;
            return (u32)((s32)x >> 31);
        }
        *co = (x >> (n - 1)) & 1;
        return (u32)((s32)x >> n);
    }
    if (n == 0) {
        *co = x & 1;
        return (c->cf << 31) | (x >> 1);
    }
    *co = (x >> (n - 1)) & 1;
    return ror32(x, n);
}

// arm.py's dp_core: res from a and b, the flags when S; carry: the shifter's, for the logical operations (has_carry)
inline u32 dp_core(CPU *c, u32 op, bool S, u32 a, u32 b, bool has_carry, u32 carry) {
    u32 res = 0;
    u64 t;
    switch (op) {
    case 0: case 8: res = a & b; break;
    case 1: case 9: res = a ^ b; break;
    case 2: case 10:
        res = a - b;
        if (S) c->nf = res >> 31, c->zf = res == 0, c->cf = a >= b, c->vf = ((a ^ b) & (a ^ res)) >> 31;
        break;
    case 3:
        res = b - a;
        if (S) c->nf = res >> 31, c->zf = res == 0, c->cf = b >= a, c->vf = ((b ^ a) & (b ^ res)) >> 31;
        break;
    case 4: case 11:
        res = a + b;
        if (S) c->nf = res >> 31, c->zf = res == 0, c->cf = res < a, c->vf = ((a ^ res) & (b ^ res)) >> 31;
        break;
    case 5:
        t = (u64)a + b + c->cf, res = (u32)t;
        if (S) c->nf = res >> 31, c->zf = res == 0, c->cf = (u32)(t >> 32), c->vf = ((a ^ res) & (b ^ res)) >> 31;
        break;
    case 6:
        t = (u64)a + (u32)~b + c->cf, res = (u32)t;
        if (S) c->nf = res >> 31, c->zf = res == 0, c->cf = (u32)(t >> 32), c->vf = ((a ^ b) & (a ^ res)) >> 31;
        break;
    case 7:
        t = (u64)b + (u32)~a + c->cf, res = (u32)t;
        if (S) c->nf = res >> 31, c->zf = res == 0, c->cf = (u32)(t >> 32), c->vf = ((b ^ a) & (b ^ res)) >> 31;
        break;
    case 12: res = a | b; break;
    case 13: res = b; break;
    case 14: res = a & ~b; break;
    default: res = ~b; break;
    }
    const bool logical = op == 0 || op == 1 || op == 8 || op == 9 || op >= 12;
    if (S && logical) {
        c->nf = res >> 31, c->zf = res == 0;
        if (has_carry) c->cf = carry;
    }
    return res;
}

inline bool dp_logical(u32 op) { return op == 0 || op == 1 || op == 8 || op == 9 || op >= 12; }

void arm_dp(Step &s, u32 w) {
    CPU *c = s.c;
    const u32 op = (w >> 21) & 15, rn = (w >> 16) & 15, rd = (w >> 12) & 15;
    bool S = (w >> 20) & 1;
    if (rd == 15 && !(op >= 8 && op <= 11)) S = false;
    const bool need_c = S && dp_logical(op);
    const bool imm = (w >> 25) & 1, by_reg = !imm && ((w >> 4) & 1);
    u32 b, carry = 0;
    bool has_carry = false;
    if (imm) {
        const u32 rot = ((w >> 8) & 15) * 2;
        b = ror32(w & 0xff, rot);
        if (need_c && rot) has_carry = true, carry = b >> 31;
    } else {
        const u32 rm = w & 15, t = (w >> 5) & 3;
        if (!by_reg) {
            bool has;
            u32 co = 0;
            b = shift_imm(c, R(s, rm), t, (w >> 7) & 31, &co, &has);
            if (need_c && has) has_carry = true, carry = co;
        } else {
            const u32 x = R(s, rm, 4), amount = R(s, (w >> 8) & 15, 4) & 0xff;
            if (need_c) {
                u32 sco = c->cf;
                b = t == 0 ? lsl_rc(x, amount, &sco) : t == 1 ? lsr_rc(x, amount, &sco) : t == 2 ? asr_rc(x, amount, &sco) : ror_rc(x, amount, &sco);
                has_carry = true, carry = sco;
            } else {
                b = t == 0 ? lsl_r(x, amount) : t == 1 ? lsr_r(x, amount) : t == 2 ? asr_r(x, amount) : ror_r(x, amount);
            }
        }
    }
    const u32 a = op == 13 || op == 15 ? 0 : R(s, rn, by_reg ? 4 : 0);
    const u32 res = dp_core(c, op, S, a, b, has_carry, carry);
    if (!(op >= 8 && op <= 11)) W(s, rd, res);
}

void arm_ldst(Step &s, u32 w) {
    CPU *c = s.c;
    u8 *const M = MEMBASE;
    const bool I = (w >> 25) & 1, P = (w >> 24) & 1, U = (w >> 23) & 1, B = (w >> 22) & 1, Wb = (w >> 21) & 1, L = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15;
    u32 off;
    if (I) {
        bool has;
        u32 co;
        off = shift_imm(c, R(s, w & 15), (w >> 5) & 3, (w >> 7) & 31, &co, &has);
    } else {
        off = w & 0xfff;
    }
    const u32 base = R(s, rn), moved = U ? base + off : base - off;
    const u32 ea = P ? moved : base;
    const bool wb = !P || Wb;
    if (L) {
        const u32 v = B ? RD8(ea) : RD32(ea);
        if (wb) W(s, rn, moved);
        W(s, rd, v);
    } else {
        const u32 v = R(s, rd);
        if (B) WR8(ea, v);
        else WR32(ea, v);
        if (wb) W(s, rn, moved);
    }
}

void arm_extra_ldst(Step &s, u32 w) {
    u8 *const M = MEMBASE;
    const bool P = (w >> 24) & 1, U = (w >> 23) & 1, Iimm = (w >> 22) & 1, Wb = (w >> 21) & 1, L = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15, sh = (w >> 5) & 3;
    const u32 off = Iimm ? ((w >> 4) & 0xf0) | (w & 15) : R(s, w & 15);
    const u32 base = R(s, rn), moved = U ? base + off : base - off;
    const u32 ea = P ? moved : base;
    const bool wb = !P || Wb;
    if (sh == 1) {
        if (L) {
            const u32 v = RD16(ea);
            if (wb) W(s, rn, moved);
            W(s, rd, v);
        } else {
            WR16(ea, R(s, rd));
            if (wb) W(s, rn, moved);
        }
    } else if (sh == 2 && L) {
        const u32 v = (u32)(s32)(s8)RD8(ea);
        if (wb) W(s, rn, moved);
        W(s, rd, v);
    } else if (sh == 3 && L) {
        const u32 v = (u32)(s32)(s16)RD16(ea);
        if (wb) W(s, rn, moved);
        W(s, rd, v);
    } else if (sh == 2) {  // LDRD
        const u32 v0 = RD32(ea), v1 = RD32(ea + 4);
        if (wb) W(s, rn, moved);
        W(s, rd, v0);
        W(s, (rd + 1) & 15, v1);
    } else {  // STRD
        WR32(ea, R(s, rd));
        WR32(ea + 4, R(s, (rd + 1) & 15));
        if (wb) W(s, rn, moved);
    }
}

void arm_ldm(Step &s, u32 w) {
    u8 *const M = MEMBASE;
    const bool P = (w >> 24) & 1, U = (w >> 23) & 1, Wb = (w >> 21) & 1, L = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, list = w & 0xffff;
    const u32 n = (u32)__builtin_popcount(list);
    if (!n) {
        s.undefined = true;
        return;
    }
    const u32 base = R(s, rn);
    const u32 ea = U ? base + (P ? 4 : 0) : base - (4 * n - (P ? 0 : 4));
    const u32 moved = U ? base + 4 * n : base - 4 * n;
    u32 k = 0;
    if (L) {
        if (Wb && !((list >> rn) & 1)) W(s, rn, moved);
        for (u32 r = 0; r < 16; r++)
            if ((list >> r) & 1) W(s, r, RD32(ea + 4 * k++));
    } else {
        for (u32 r = 0; r < 16; r++)
            if ((list >> r) & 1) WR32(ea + 4 * k++, R(s, r));
        if (Wb) W(s, rn, moved);
    }
}

void arm_mul(Step &s, u32 w) {
    CPU *c = s.c;
    const u32 op = (w >> 21) & 7, rd = (w >> 16) & 15, rn = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15;
    const bool S = (w >> 20) & 1;
    const u32 m = R(s, rm), sv = R(s, rs), n = R(s, rn);
    if (op == 0 || op == 1) {
        const u32 res = op ? m * sv + n : m * sv;
        if (S) c->nf = res >> 31, c->zf = res == 0;
        W(s, rd, res);
    } else if (op == 2) {  // UMAAL
        const u64 res = (u64)m * sv + n + R(s, rd);
        W(s, rn, (u32)res);
        W(s, rd, (u32)(res >> 32));
    } else if (op >= 4) {
        const u32 lo = rn, hi = rd;
        u64 res = op & 2 ? (u64)((s64)(s32)m * (s32)sv) : (u64)m * sv;
        if (op & 1) res += ((u64)R(s, hi) << 32) | R(s, lo);
        if (S) c->nf = (u32)(res >> 63), c->zf = res == 0;
        W(s, lo, (u32)res);
        W(s, hi, (u32)(res >> 32));
    } else {
        s.undefined = true;
    }
}

inline s32 half(u32 x, bool top) { return top ? (s32)(s16)(x >> 16) : (s32)(s16)x; }

void arm_msr(Step &s, u32 w, u32 v) {
    CPU *c = s.c;
    const u32 mask = (w >> 16) & 15;
    if ((w >> 22) & 1) return;  // (the SPSR: not in user mode)
    if (mask & 8) c->nf = v >> 31, c->zf = (v >> 30) & 1, c->cf = (v >> 29) & 1, c->vf = (v >> 28) & 1, c->qf = (v >> 27) & 1;
    if (mask & 4) c->ge = (v >> 16) & 15;
}

// returns the kind when the instruction is a call (INTERP_CALL, *link set), else INTERP_OP
int arm_misc(Step &s, u32 w, u32 *link) {
    CPU *c = s.c;
    const u32 op = (w >> 21) & 3, op2 = (w >> 4) & 15, rd = (w >> 12) & 15, rn = (w >> 16) & 15, rm = w & 15;
    if (op2 == 0) {
        if (!(op & 1)) {  // MRS
            if ((w >> 22) & 1) W(s, rd, 0x10u);
            else W(s, rd, (c->nf << 31) | (c->zf << 30) | (c->cf << 29) | (c->vf << 28) | (c->qf << 27) | (c->ge << 16) | 0x10u);
        } else {
            arm_msr(s, w, R(s, rm));
        }
        return INTERP_OP;
    }
    if ((op2 == 1 || op2 == 2) && op == 1) {  // BX, BXJ
        s.jump = true, s.tpc = R(s, rm);
        return INTERP_OP;
    }
    if (op2 == 1 && op == 3) {
        const u32 v = R(s, rm);
        W(s, rd, v ? (u32)__builtin_clz(v) : 32u);
        return INTERP_OP;
    }
    if (op2 == 3 && op == 1) {  // BLX register
        s.jump = true, s.tpc = R(s, rm);
        c->r[14] = s.addr + 4;
        *link = s.addr + 4;
        return INTERP_CALL;
    }
    if (op2 == 5) {
        const u32 a = R(s, rm), b = R(s, rn);
        W(s, rd, op == 0 ? qadd(a, b, &c->qf) : op == 1 ? qsub(a, b, &c->qf) : op == 2 ? qdadd(a, b, &c->qf) : qdsub(a, b, &c->qf));
        return INTERP_OP;
    }
    if ((op2 & 9) == 8) {  // SMLAxy and the like
        const bool x = (w >> 5) & 1, y = (w >> 6) & 1;
        const u32 rd_ = rn, ra = rd, rs = (w >> 8) & 15;
        if (op == 0) {
            W(s, rd_, smlaxy(half(R(s, rm), x), half(R(s, rs), y), R(s, ra), &c->qf));
        } else if (op == 1) {
            const u32 prod = (u32)(((s64)(s32)R(s, rm) * half(R(s, rs), y)) >> 16);
            if (!x) W(s, rd_, smlaxy_add(prod, R(s, ra), &c->qf));
            else W(s, rd_, prod);
        } else if (op == 2) {
            const u32 lo = ra, hi = rd_;
            u64 acc = ((u64)R(s, hi) << 32) | R(s, lo);
            acc += (u64)(s64)(half(R(s, rm), x) * half(R(s, rs), y));
            W(s, lo, (u32)acc);
            W(s, hi, (u32)(acc >> 32));
        } else {
            W(s, rd_, (u32)(half(R(s, rm), x) * half(R(s, rs), y)));
        }
        return INTERP_OP;
    }
    s.undefined = true;  // (BKPT among them)
    return INTERP_OP;
}

void arm_sync(Step &s, u32 w) {
    u8 *const M = MEMBASE;
    const u32 op = (w >> 20) & 0x1f, rn = (w >> 16) & 15, rd = (w >> 12) & 15, rm = w & 15;
    if (op == 0x10 || op == 0x14) {  // SWP, SWPB
        const u32 ea = R(s, rn);
        if (op == 0x14) {
            const u32 v = RD8(ea);
            WR8(ea, R(s, rm));
            W(s, rd, v);
        } else {
            const u32 v = RD32(ea);
            WR32(ea, R(s, rm));
            W(s, rd, v);
        }
        return;
    }
    // (one guest thread runs at a time and they change only at supervisor calls: an exclusive store always succeeds)
    const u32 ea = R(s, rn);
    switch (op) {
    case 0x18: WR32(ea, R(s, rm)); W(s, rd, 0); break;
    case 0x19: W(s, rd, RD32(ea)); break;
    case 0x1a: WR32(ea, R(s, rm)); WR32(ea + 4, R(s, (rm + 1) & 15)); W(s, rd, 0); break;
    case 0x1b: {
        const u32 v0 = RD32(ea), v1 = RD32(ea + 4);
        W(s, rd, v0);
        W(s, (rd + 1) & 15, v1);
        break;
    }
    case 0x1c: WR8(ea, R(s, rm)); W(s, rd, 0); break;
    case 0x1d: W(s, rd, RD8(ea)); break;
    case 0x1e: WR16(ea, R(s, rm)); W(s, rd, 0); break;
    case 0x1f: W(s, rd, RD16(ea)); break;
    default: s.undefined = true;
    }
}

typedef u32 (*PasFn)(u32, u32, u32 *, u32 *);
#define PAS_ROW(p) {pas_##p##add16, pas_##p##asx, pas_##p##sax, pas_##p##sub16, pas_##p##add8, nullptr, nullptr, pas_##p##sub8}
const PasFn pas_table[8][8] = {{}, PAS_ROW(s), PAS_ROW(q), PAS_ROW(sh), {}, PAS_ROW(u), PAS_ROW(uq), PAS_ROW(uh)};

void arm_media(Step &s, u32 w) {
    CPU *c = s.c;
    const u32 op1 = (w >> 20) & 0xff, op2 = (w >> 5) & 7, rn = (w >> 16) & 15, rd = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15;
    if (op1 >= 0x61 && op1 <= 0x67 && pas_table[op1 & 7][op2]) {
        W(s, rd, pas_table[op1 & 7][op2](R(s, rn), R(s, rm), &c->ge, &c->qf));
        return;
    }
    bool has;
    u32 co;
    if (op1 == 0x68 && !(op2 & 1)) {  // PKH
        const u32 sh = (w >> 7) & 31;
        if ((w >> 6) & 1) W(s, rd, (R(s, rn) & 0xffff0000u) | (shift_imm(c, R(s, rm), 2, sh, &co, &has) & 0xffffu));
        else W(s, rd, (R(s, rn) & 0xffffu) | (shift_imm(c, R(s, rm), 0, sh, &co, &has) & 0xffff0000u));
        return;
    }
    if ((op1 == 0x68 || op1 == 0x6a || op1 == 0x6b || op1 == 0x6c || op1 == 0x6e || op1 == 0x6f) && op2 == 3) {
        const u32 rot = ((w >> 10) & 3) * 8;
        const u32 v = rot ? ror32(R(s, rm), rot) : R(s, rm);
        const u32 e = op1 == 0x68 ? sxtb16(v) : op1 == 0x6a ? sxtb(v) : op1 == 0x6b ? sxth(v) : op1 == 0x6c ? uxtb16(v) : op1 == 0x6e ? uxtb(v) : uxth(v);
        if (rn == 15) W(s, rd, e);
        else if (op1 == 0x68 || op1 == 0x6c) W(s, rd, add16x(R(s, rn), e));
        else W(s, rd, R(s, rn) + e);
        return;
    }
    if (op1 == 0x68 && op2 == 5) {
        W(s, rd, sel(R(s, rn), R(s, rm), c->ge));
        return;
    }
    if ((op1 == 0x6a || op1 == 0x6b || op1 == 0x6e || op1 == 0x6f) && !(op2 & 1)) {  // SSAT, USAT
        const u32 sat = (w >> 16) & 31, sh = (w >> 7) & 31;
        const bool asr = (w >> 6) & 1;
        u32 v = shift_imm(c, R(s, rm), asr ? 2 : 0, sh, &co, &has);
        if (asr && sh == 0) v = (u32)((s32)R(s, rm) >> 31);
        if (op1 & 4) W(s, rd, usat(v, (int)sat, &c->qf));
        else W(s, rd, ssat(v, (int)sat + 1, &c->qf));
        return;
    }
    if ((op1 == 0x6a || op1 == 0x6e) && op2 == 1) {
        const u32 sat = (w >> 16) & 15;
        if (op1 == 0x6e) W(s, rd, usat16(R(s, rm), (int)sat, &c->qf));
        else W(s, rd, ssat16(R(s, rm), (int)sat + 1, &c->qf));
        return;
    }
    if (op1 == 0x6b && op2 == 1) {
        W(s, rd, __builtin_bswap32(R(s, rm)));
        return;
    }
    if (op1 == 0x6b && op2 == 5) {
        W(s, rd, rev16(R(s, rm)));
        return;
    }
    if (op1 == 0x6f && op2 == 5) {
        W(s, rd, (u32)(s32)(s16)__builtin_bswap16((u16)R(s, rm)));
        return;
    }
    // signed multiplies: Rd = 19-16, Ra = 15-12, Rm = 11-8, Rn = 3-0
    const u32 rd_ = rn, ra = rd, rm_ = rs, rn_ = rm;
    if ((op1 == 0x70 || op1 == 0x74) && op2 <= 3) {
        const bool X = op2 & 1, sub = op2 & 2;
        const u32 n = R(s, rn_), m = X ? ror32(R(s, rm_), 16) : R(s, rm_);
        const s64 p1 = (s64)((s32)(s16)n * (s32)(s16)m), p2 = (s64)((s32)(s16)(n >> 16) * (s32)(s16)(m >> 16));
        if (op1 == 0x70) {
            const s64 acc = ra == 15 ? 0 : (s64)(s32)R(s, ra);
            const s64 res = (sub ? p1 - p2 : p1 + p2) + acc;
            if (res != (s64)(s32)res) c->qf = 1;
            W(s, rd_, (u32)res);
        } else {
            const u32 lo = ra, hi = rd_;
            s64 acc = (s64)(((u64)R(s, hi) << 32) | R(s, lo));
            acc += sub ? p1 - p2 : p1 + p2;
            W(s, lo, (u32)acc);
            W(s, hi, (u32)((u64)acc >> 32));
        }
        return;
    }
    if (op1 == 0x75 && (op2 == 0 || op2 == 1 || op2 == 6 || op2 == 7)) {
        const s64 rnd = op2 & 1 ? 0x80000000ll : 0;
        const s64 prod = (s64)(s32)R(s, rn_) * (s32)R(s, rm_);
        u32 e;
        if (op2 >= 6) e = (u32)((((s64)R(s, ra) << 32) - prod + rnd) >> 32);
        else if (ra == 15) e = (u32)((prod + rnd) >> 32);
        else e = (u32)((((s64)R(s, ra) << 32) + prod + rnd) >> 32);
        W(s, rd_, e);
        return;
    }
    if (op1 == 0x78 && op2 == 0) {
        u32 e = usad8(R(s, rn_), R(s, rm_));
        if (ra != 15) e += R(s, ra);
        W(s, rd_, e);
        return;
    }
    s.undefined = true;
}

// ---------------------------------------------------------------- VFP
inline u32 sreg(u32 v, u32 b) { return (v << 1) | b; }
inline double dget(const CPU *c, u32 n) { return D2F(c->s[2 * n], c->s[2 * n + 1]); }
inline void dset(CPU *c, u32 n, double v) { DSET(c->s[2 * n], c->s[2 * n + 1], v); }

void vfp_dp(Step &s, u32 w) {
    CPU *c = s.c;
    const bool dbl = (w >> 8) & 1;
    const u32 opc1 = (w >> 20) & 0xb, op = (w >> 6) & 1;
    const u32 Vd = (w >> 12) & 15, Vn = (w >> 16) & 15, Vm = w & 15, Db = (w >> 22) & 1, Nb = (w >> 7) & 1, Mb = (w >> 5) & 1;
    u32 d, n, m;
    if (dbl) {
        // in conversions with a single-precision operand, D (the destination) or M (the source) is part of an S number
        const bool cvt = opc1 == 0xb && ((w >> 6) & 1);
        const bool s_dst = cvt && (Vn == 7 || Vn == 12 || Vn == 13), s_src = cvt && Vn == 8;
        if ((Db && !s_dst) || (Mb && !s_src) || (Nb && opc1 != 0xb)) {
            s.undefined = true;
            return;
        }
        d = Vd, n = Vn, m = Vm;
    } else {
        d = sreg(Vd, Db), n = sreg(Vn, Nb), m = sreg(Vm, Mb);
    }
    // VFP short vectors (the recompiler's arm.vec_cases): with FPSCR's LEN set and a destination past the first bank (s0-s7,
    // d0-d3), an arithmetic instruction works on LEN + 1 registers, STRIDE apart inside their bank; a second operand in the first
    // bank is the same for each
    const u32 bank = dbl ? 4 : 8;
    u32 len = 1, stride = 1;
    if (d >= bank && (c->fpscr & 0x370000u)) len = ((c->fpscr >> 16) & 7) + 1, stride = ((c->fpscr >> 20) & 3) == 3 ? 2 : 1;
    const auto next = [&](u32 r) { return (r & ~(bank - 1)) | ((r + stride) & (bank - 1)); };
    if (opc1 != 0xb) {
        if (opc1 > 3 && !(opc1 == 8 && !op)) {
            s.undefined = true;
            return;
        }
        for (u32 k = 0; k < len; k++, d = next(d), n = next(n), m = m >= bank ? next(m) : m)
        if (dbl) {
            const double a = dget(c, n), b = dget(c, m), dd = dget(c, d);
            double t;
            if (opc1 == 0) t = op ? dd - (double)(a * b) : dd + (double)(a * b);
            else if (opc1 == 1) t = op ? -dd - (double)(a * b) : -dd + (double)(a * b);
            else if (opc1 == 2) t = op ? -(double)(a * b) : a * b;
            else if (opc1 == 3) t = op ? a - b : a + b;
            else t = a / b;
            dset(c, d, t);
        } else {
            const float a = c->s[n], b = c->s[m], dd = c->s[d];
            float t;
            if (opc1 == 0) t = op ? dd - (float)(a * b) : dd + (float)(a * b);
            else if (opc1 == 1) t = op ? -dd - (float)(a * b) : -dd + (float)(a * b);
            else if (opc1 == 2) t = op ? -(float)(a * b) : a * b;
            else if (opc1 == 3) t = op ? a - b : a + b;
            else t = a / b;
            c->s[d] = t;
        }
        return;
    }
    const u32 opc2 = Vn, opc3 = (w >> 6) & 3;
    if (!(opc3 & 1)) {  // (VMOV immediate: VFPv3)
        s.undefined = true;
        return;
    }
    if (opc2 == 0 || opc2 == 1) {
        for (u32 k = 0; k < len; k++, d = next(d), m = m >= bank ? next(m) : m)
        if (dbl) {
            const double v = dget(c, m);
            dset(c, d, opc2 == 0 ? (opc3 == 1 ? v : fabs(v)) : (opc3 == 1 ? -v : sqrt(v)));
        } else {
            const float v = c->s[m];
            c->s[d] = opc2 == 0 ? (opc3 == 1 ? v : fabsf(v)) : (opc3 == 1 ? -v : sqrtf(v));
        }
        return;
    }
    if (opc2 == 4 || opc2 == 5) {
        if (dbl) c->fpscr = (c->fpscr & 0x0fffffffu) | vfp_cmpd(dget(c, d), opc2 == 5 ? 0.0 : dget(c, m));
        else c->fpscr = (c->fpscr & 0x0fffffffu) | vfp_cmpf(c->s[d], opc2 == 5 ? 0.0 : c->s[m]);
        return;
    }
    if (opc2 == 7 && opc3 == 3) {
        if (dbl) c->s[sreg(Vd, Db)] = (float)dget(c, Vm);
        else dset(c, Vd, (double)c->s[sreg(Vm, Mb)]);
        return;
    }
    if (opc2 == 8) {  // an integer to a float; the source is always a single register
        const u32 bits = F2U(c->s[sreg(Vm, Mb)]);
        const bool sgn = (w >> 7) & 1;
        if (dbl) dset(c, Vd, sgn ? (double)(s32)bits : (double)(u32)bits);
        else c->s[sreg(Vd, Db)] = sgn ? (float)(s32)bits : (float)(u32)bits;
        return;
    }
    if (opc2 == 12 || opc2 == 13) {
        const bool sgn = opc2 & 1, rz = (w >> 7) & 1;
        u32 v;
        if (dbl) {
            const double x = dget(c, Vm);
            v = sgn ? (rz ? vcvt_sz_d(x) : vcvt_sr_d(x, c->fpscr)) : (rz ? vcvt_uz_d(x) : vcvt_ur_d(x, c->fpscr));
        } else {
            const float x = c->s[sreg(Vm, Mb)];
            v = sgn ? (rz ? vcvt_sz_f(x) : vcvt_sr_f(x, c->fpscr)) : (rz ? vcvt_uz_f(x) : vcvt_ur_f(x, c->fpscr));
        }
        c->s[sreg(Vd, Db)] = U2F(v);
        return;
    }
    s.undefined = true;
}

void vfp_xfer(Step &s, u32 w) {
    CPU *c = s.c;
    const bool L = (w >> 20) & 1;
    const u32 opc1 = (w >> 21) & 7, rt = (w >> 12) & 15, cp = (w >> 8) & 15, Vn = (w >> 16) & 15, N = (w >> 7) & 1;
    if (cp == 10 && opc1 == 0) {
        const u32 sn = sreg(Vn, N);
        if (L) {
            if (rt != 15) W(s, rt, F2U(c->s[sn]));
        } else {
            c->s[sn] = U2F(R(s, rt));
        }
        return;
    }
    if (cp == 10 && opc1 == 7) {
        if (L) {
            if (Vn == 1) {
                if (rt == 15) c->nf = c->fpscr >> 31, c->zf = (c->fpscr >> 30) & 1, c->cf = (c->fpscr >> 29) & 1, c->vf = (c->fpscr >> 28) & 1;
                else W(s, rt, c->fpscr);
            } else if (Vn == 0) {
                W(s, rt, 0x410120b4u);  // the ARM11 VFP's FPSID
            } else if (Vn == 8) {
                W(s, rt, 0x40000000u);  // FPEXC.EN
            } else {
                W(s, rt, 0u);
            }
        } else if (Vn == 1) {
            c->fpscr = R(s, rt);
        }
        return;
    }
    if (cp == 11 && (opc1 == 0 || opc1 == 1)) {
        const u32 sn = 2 * Vn + (opc1 & 1);
        if (L) W(s, rt, F2U(c->s[sn]));
        else c->s[sn] = U2F(R(s, rt));
        return;
    }
    s.undefined = true;
}

void vfp_ldst(Step &s, u32 w) {
    CPU *c = s.c;
    u8 *const M = MEMBASE;
    const bool P = (w >> 24) & 1, U = (w >> 23) & 1, Wb = (w >> 21) & 1, L = (w >> 20) & 1, dbl = (w >> 8) & 1;
    const u32 Db = (w >> 22) & 1, rn = (w >> 16) & 15, Vd = (w >> 12) & 15, imm8 = w & 0xff;
    const u32 first = dbl ? Vd : sreg(Vd, Db);
    if (P && !Wb) {  // VLDR, VSTR
        const u32 base = R(s, rn), ea = U ? base + imm8 * 4 : base - imm8 * 4;
        if (dbl) {
            if (L) c->s[2 * first] = U2F(RD32(ea)), c->s[2 * first + 1] = U2F(RD32(ea + 4));
            else WR32(ea, F2U(c->s[2 * first])), WR32(ea + 4, F2U(c->s[2 * first + 1]));
        } else {
            if (L) c->s[first] = U2F(RD32(ea));
            else WR32(ea, F2U(c->s[first]));
        }
        return;
    }
    // VLDM, VSTM: the single registers in order (a double is two)
    const u32 start_reg = dbl ? 2 * first : first, count = dbl ? (imm8 / 2) * 2 : imm8;
    if (!count || start_reg + count > 32) {
        s.undefined = true;
        return;
    }
    const u32 nbytes = imm8 * 4, base = R(s, rn);
    u32 ea, moved;
    if (P && !U) ea = moved = base - nbytes;
    else if (!P && U) ea = base, moved = base + nbytes;
    else {
        s.undefined = true;
        return;
    }
    for (u32 k = 0; k < count; k++) {
        if (L) c->s[start_reg + k] = U2F(RD32(ea + 4 * k));
        else WR32(ea + 4 * k, F2U(c->s[start_reg + k]));
    }
    if (Wb) W(s, rn, moved);
}

void vfp_xfer64(Step &s, u32 w) {
    CPU *c = s.c;
    const bool L = (w >> 20) & 1;
    const u32 rt2 = (w >> 16) & 15, rt = (w >> 12) & 15, cp = (w >> 8) & 15, Mb = (w >> 5) & 1, Vm = w & 15;
    const u32 a = cp == 11 ? 2 * Vm : sreg(Vm, Mb), b = a + 1;
    if (b > 31) {
        s.undefined = true;
        return;
    }
    if (L) {
        const u32 t0 = F2U(c->s[a]), t1 = F2U(c->s[b]);
        W(s, rt, t0);
        W(s, rt2, t1);
    } else {
        c->s[a] = U2F(R(s, rt));
        c->s[b] = U2F(R(s, rt2));
    }
}

void arm_cp15(Step &s, u32 w) {
    const bool L = (w >> 20) & 1;
    const u32 opc1 = (w >> 21) & 7, crn = (w >> 16) & 15, rt = (w >> 12) & 15, opc2 = (w >> 5) & 7, crm = w & 15;
    if (L && crn == 13 && crm == 0 && opc2 == 3 && opc1 == 0) W(s, rt, s.c->tls);
    else if (!L && crn == 7) {}  // (cache maintenance and barriers)
    else if (L && crn == 0) W(s, rt, 0x410fb025u);  // the CPU's id: core 0
    else s.undefined = true;
}

// One ARM instruction whose condition holds. kind: what it was, beyond what s says (jump, undefined)
int arm_exec(Step &s, u32 w, u32 *next, u32 *aux) {
    CPU *c = s.c;
    const u32 addr = s.addr;
    if ((w >> 28) == 15) {
        if (((w >> 25) & 7) == 5) {  // BLX immediate: to Thumb
            const u32 off = (sx(w & 0xffffff, 24) << 2) | (((w >> 24) & 1) << 1);
            c->r[14] = addr + 4;
            *next = (addr + 8 + off) | 1;
            *aux = addr + 4;
            return INTERP_CALL;
        }
        if ((w & 0x0d700000) == 0x05500000 || w == 0xf57ff01f || (w & 0xfffffff0) == 0xf57ff040 || (w & 0xfffffff0) == 0xf57ff050 ||
            (w & 0xfffffff0) == 0xf57ff060 || (w & 0xfff10020) == 0xf1000000 || (w & 0xfffffdff) == 0xf1010000)
            return INTERP_OP;  // PLD, CLREX, the barriers, CPS, SETEND
        s.undefined = true;
        return INTERP_OP;
    }
    const u32 t = (w >> 25) & 7;
    const bool misc_space = ((w >> 23) & 3) == 2 && !((w >> 20) & 1);
    switch (t) {
    case 0:
        if ((w & 0x90) == 0x90) {
            if (((w >> 5) & 3) == 0) {
                if ((w >> 24) & 1) arm_sync(s, w);
                else arm_mul(s, w);
            } else {
                arm_extra_ldst(s, w);
            }
        } else if (misc_space) {
            const int k = arm_misc(s, w, aux);
            if (k == INTERP_CALL) {
                *next = s.tpc;
                return INTERP_CALL;
            }
        } else {
            arm_dp(s, w);
        }
        break;
    case 1:
        if (misc_space) {
            if ((w >> 21) & 1) {
                if (((w >> 16) & 15) == 0 && !((w >> 22) & 1)) {}  // a hint
                else arm_msr(s, w, ror32(w & 0xff, ((w >> 8) & 15) * 2));
            } else {
                s.undefined = true;  // (MOVW, MOVT: not ARMv6)
            }
        } else {
            arm_dp(s, w);
        }
        break;
    case 2: arm_ldst(s, w); break;
    case 3:
        if ((w >> 4) & 1) arm_media(s, w);
        else arm_ldst(s, w);
        break;
    case 4: arm_ldm(s, w); break;
    case 5:
        *next = addr + 8 + (sx(w & 0xffffff, 24) << 2);
        if ((w >> 24) & 1) {
            c->r[14] = addr + 4;
            *aux = addr + 4;
            return INTERP_CALL;
        }
        return INTERP_BRANCH;
    case 6: {
        const u32 cp = (w >> 8) & 15;
        if (cp == 10 || cp == 11) {
            if (((w >> 21) & 0x7f) == 0x62) vfp_xfer64(s, w);
            else vfp_ldst(s, w);
        } else {
            s.undefined = true;
        }
        break;
    }
    default:
        if ((w >> 24) & 1) {
            *aux = w & 0xffffff;
            return INTERP_SVC;
        } else {
            const u32 cp = (w >> 8) & 15;
            if (cp == 10 || cp == 11) {
                if ((w >> 4) & 1) vfp_xfer(s, w);
                else vfp_dp(s, w);
            } else if (cp == 15 && ((w >> 4) & 1)) {
                arm_cp15(s, w);
            } else {
                s.undefined = true;
            }
        }
    }
    return INTERP_OP;
}

// ---------------------------------------------------------------- Thumb
// One Thumb instruction (hw2: the halfword after it, for the BL pair). *size: 2, or 4 for the pair
int thumb_exec(Step &s, u32 hw, u32 hw2, u32 *next, u32 *aux, u32 *size) {
    CPU *c = s.c;
    u8 *const M = MEMBASE;
    u32 *const r = c->r;
    const u32 addr = s.addr, pcval = addr + 4, top = hw >> 13;
    bool has;
    u32 co = 0;
    if (top == 0) {
        const u32 op = (hw >> 11) & 3, rd = hw & 7, rm = (hw >> 3) & 7;
        if (op < 3) {
            const u32 res = shift_imm(c, r[rm], op, (hw >> 6) & 31, &co, &has);
            if (has) c->cf = co;
            c->nf = res >> 31, c->zf = res == 0;
            r[rd] = res;
            return INTERP_OP;
        }
        const u32 rn = (hw >> 6) & 7;
        r[rd] = dp_core(c, (hw >> 9) & 1 ? 2 : 4, true, r[rm], (hw >> 10) & 1 ? rn : r[rn], false, 0);
        return INTERP_OP;
    }
    if (top == 1) {
        const u32 op = (hw >> 11) & 3, rd = (hw >> 8) & 7, imm = hw & 0xff;
        if (op == 0) {
            c->nf = 0, c->zf = imm == 0;
            r[rd] = imm;
        } else {
            const u32 res = dp_core(c, op == 1 ? 10 : op == 2 ? 4 : 2, true, r[rd], imm, false, 0);
            if (op != 1) r[rd] = res;
        }
        return INTERP_OP;
    }
    if (hw >> 10 == 0x10) {
        const u32 op = (hw >> 6) & 15, rm = (hw >> 3) & 7, rd = hw & 7;
        const u32 a = r[rd], b = r[rm];
        if (op == 2 || op == 3 || op == 4 || op == 7) {
            u32 sco = c->cf;
            const u32 res = op == 2 ? lsl_rc(a, b & 0xff, &sco) : op == 3 ? lsr_rc(a, b & 0xff, &sco) : op == 4 ? asr_rc(a, b & 0xff, &sco) : ror_rc(a, b & 0xff, &sco);
            c->cf = sco;
            c->nf = res >> 31, c->zf = res == 0;
            r[rd] = res;
        } else if (op == 9) {  // NEG
            r[rd] = dp_core(c, 3, true, b, 0, false, 0);
        } else if (op == 13) {
            const u32 res = a * b;
            c->nf = res >> 31, c->zf = res == 0;
            r[rd] = res;
        } else {
            const u32 res = dp_core(c, op, true, a, b, false, 0);
            if (!(op >= 8 && op <= 11)) r[rd] = res;
        }
        return INTERP_OP;
    }
    if (hw >> 10 == 0x11) {
        const u32 op = (hw >> 8) & 3, rd = ((hw >> 4) & 8) | (hw & 7), rm = (hw >> 3) & 15;
        const u32 src = rm == 15 ? pcval : r[rm];
        if (op == 0) {
            if (rd == 15) s.jump = true, s.tpc = (pcval + src) | 1;
            else r[rd] = r[rd] + src;
        } else if (op == 1) {
            dp_core(c, 10, true, rd == 15 ? pcval : r[rd], src, false, 0);
        } else if (op == 2) {
            if (rd == 15) s.jump = true, s.tpc = src | 1;
            else r[rd] = src;
        } else if ((hw >> 7) & 1) {  // BLX register
            r[14] = (addr + 2) | 1;
            *next = src;
            *aux = (addr + 2) | 1;
            return INTERP_CALL;
        } else {
            s.jump = true, s.tpc = src;
        }
        return INTERP_OP;
    }
    if (hw >> 11 == 9) {
        r[(hw >> 8) & 7] = RD32((pcval & ~3u) + (hw & 0xff) * 4);
        return INTERP_OP;
    }
    if (hw >> 12 == 5) {
        const u32 op = (hw >> 9) & 7, rd = hw & 7;
        const u32 ea = r[(hw >> 3) & 7] + r[(hw >> 6) & 7];
        switch (op) {
        case 0: WR32(ea, r[rd]); break;
        case 1: WR16(ea, r[rd]); break;
        case 2: WR8(ea, r[rd]); break;
        case 3: r[rd] = (u32)(s32)(s8)RD8(ea); break;
        case 4: r[rd] = RD32(ea); break;
        case 5: r[rd] = RD16(ea); break;
        case 6: r[rd] = RD8(ea); break;
        default: r[rd] = (u32)(s32)(s16)RD16(ea); break;
        }
        return INTERP_OP;
    }
    if (top == 3) {
        const bool B = (hw >> 12) & 1, L = (hw >> 11) & 1;
        const u32 imm = (hw >> 6) & 31, rn = (hw >> 3) & 7, rd = hw & 7;
        const u32 ea = r[rn] + (B ? imm : imm * 4);
        if (L) r[rd] = B ? RD8(ea) : RD32(ea);
        else if (B) WR8(ea, r[rd]);
        else WR32(ea, r[rd]);
        return INTERP_OP;
    }
    if (hw >> 12 == 8) {
        const u32 ea = r[(hw >> 3) & 7] + ((hw >> 6) & 31) * 2, rd = hw & 7;
        if ((hw >> 11) & 1) r[rd] = RD16(ea);
        else WR16(ea, r[rd]);
        return INTERP_OP;
    }
    if (hw >> 12 == 9) {
        const u32 ea = r[13] + (hw & 0xff) * 4, rd = (hw >> 8) & 7;
        if ((hw >> 11) & 1) r[rd] = RD32(ea);
        else WR32(ea, r[rd]);
        return INTERP_OP;
    }
    if (hw >> 12 == 10) {
        const u32 rd = (hw >> 8) & 7, off = (hw & 0xff) * 4;
        r[rd] = (hw >> 11) & 1 ? r[13] + off : (pcval & ~3u) + off;
        return INTERP_OP;
    }
    if (hw >> 12 == 11) {
        const u32 sub = (hw >> 8) & 15;
        if (sub == 0) {
            const u32 off = (hw & 0x7f) * 4;
            r[13] = (hw >> 7) & 1 ? r[13] - off : r[13] + off;
            return INTERP_OP;
        }
        if (sub == 2) {
            const u32 v = r[(hw >> 3) & 7], k = (hw >> 6) & 3;
            r[hw & 7] = k == 0 ? sxth(v) : k == 1 ? sxtb(v) : k == 2 ? uxth(v) : uxtb(v);
            return INTERP_OP;
        }
        if (sub == 0xa) {
            const u32 v = r[(hw >> 3) & 7], k = (hw >> 6) & 3;
            if (k == 0) r[hw & 7] = __builtin_bswap32(v);
            else if (k == 1) r[hw & 7] = rev16(v);
            else if (k == 3) r[hw & 7] = (u32)(s32)(s16)__builtin_bswap16((u16)v);
            else s.undefined = true;
            return INTERP_OP;
        }
        if (((hw >> 9) & 3) == 2) {
            const u32 low = hw & 0xff, extra = (hw >> 8) & 1;
            const u32 n = (u32)__builtin_popcount(low) + extra;
            u32 k = 0;
            if ((hw >> 11) & 1) {  // POP
                const u32 ea = r[13];
                for (u32 g = 0; g < 8; g++)
                    if ((low >> g) & 1) r[g] = RD32(ea + 4 * k++);
                if (extra) s.jump = true, s.tpc = RD32(ea + 4 * k++);
                r[13] = ea + 4 * n;
            } else {  // PUSH
                const u32 ea = r[13] - 4 * n;
                for (u32 g = 0; g < 8; g++)
                    if ((low >> g) & 1) WR32(ea + 4 * k++, r[g]);
                if (extra) WR32(ea + 4 * k++, r[14]);
                r[13] = ea;
            }
            return INTERP_OP;
        }
        if ((hw & 0xffe8) == 0xb660 || (hw & 0xfff7) == 0xb650) return INTERP_OP;  // CPS, SETEND
        s.undefined = true;  // (BKPT among them)
        return INTERP_OP;
    }
    if (hw >> 12 == 12) {
        const bool L = (hw >> 11) & 1;
        const u32 rn = (hw >> 8) & 7, list = hw & 0xff;
        if (!list) {
            s.undefined = true;
            return INTERP_OP;
        }
        const u32 ea = r[rn], n = (u32)__builtin_popcount(list);
        u32 k = 0;
        for (u32 g = 0; g < 8; g++)
            if ((list >> g) & 1) {
                if (L) r[g] = RD32(ea + 4 * k++);
                else WR32(ea + 4 * k++, r[g]);
            }
        if (!L || !((list >> rn) & 1)) r[rn] = ea + 4 * n;
        return INTERP_OP;
    }
    if (hw >> 12 == 13) {
        const u32 cond = (hw >> 8) & 15;
        if (cond == 15) {
            *aux = hw & 0xff;
            return INTERP_SVC;
        }
        if (cond == 14) {
            s.undefined = true;
            return INTERP_OP;
        }
        if (!cond_holds(c, cond)) return INTERP_OP;
        *next = (addr + 4 + (sx(hw & 0xff, 8) << 1)) | 1;
        return INTERP_BRANCH;
    }
    if (hw >> 11 == 28) {
        *next = (addr + 4 + (sx(hw & 0x7ff, 11) << 1)) | 1;
        return INTERP_BRANCH;
    }
    if (hw >> 11 == 30 && (hw2 >> 11 == 31 || hw2 >> 11 == 29)) {
        const u32 to = addr + 4 + (sx(hw & 0x7ff, 11) << 12) + ((hw2 & 0x7ff) << 1);
        *size = 4;
        r[14] = (addr + 4) | 1;
        *aux = (addr + 4) | 1;
        *next = hw2 >> 11 == 31 ? to | 1 : to & 0xfffffffcu;  // BL stays in Thumb, BLX goes to ARM
        return INTERP_CALL;
    }
    s.undefined = true;
    return INTERP_OP;
}

}  // namespace

extern "C" int rt_interp_step(CPU *c, u32 pc, u32 *next, u32 *aux) {
    u8 *const M = MEMBASE;
    Step s{c, pc & ~1u, false, 0, false};
    int kind;
    u32 word, size;
    if (pc & 1) {
        word = RD16(s.addr);
        size = 2;
        *next = (s.addr + 2) | 1;
        kind = thumb_exec(s, word, RD16(s.addr + 2), next, aux, &size);
        if (kind == INTERP_OP && !s.jump) *next = (s.addr + size) | 1;
    } else {
        word = RD32(s.addr);
        *next = s.addr + 4;
        // (a condition that doesn't hold: nothing happens, whatever the instruction)
        kind = (word >> 28) < 14 && !cond_holds(c, word >> 28) ? INTERP_OP : arm_exec(s, word, next, aux);
        if (kind == INTERP_OP && !s.jump) *next = s.addr + 4;
    }
    if (s.undefined) {
        *aux = word;
        return INTERP_UNDEFINED;
    }
    if (kind == INTERP_OP && s.jump) {
        *next = s.tpc;
        return INTERP_JUMP;
    }
    return kind;
}
