// The Advance's processor (ARM7TDMI) an instruction at a time. Taken from the DS runtime's (port/ds/arm.cpp), with the cycles counted: what
// the translation (rec_gba.cpp) is checked against, and what runs the few instructions it leaves.
#include "gba_exact.h"

namespace gbx {

u8 thumb_class[65536 >> 6], arm_class[4096];

void arm_tables() {
    for (u32 i = 0; i < 1024; i++) {
        const u32 h = i << 6, top = h >> 11;
        u8 k = C_PLAIN;
        if (top == 8 && !(h & 0x400)) {
            const u32 op = (h >> 6) & 15;
            k = op == 2 || op == 3 || op == 4 || op == 7 ? C_SHIFTREG : op == 13 ? C_MUL : C_PLAIN;
        } else if (top == 9) {
            k = C_LOAD;
        } else if (top == 10 || top == 11) {
            k = ((h >> 9) & 7) >= 3 ? C_LOAD : C_STORE;
        } else if (top >= 12 && top <= 19) {
            k = top & 1 ? C_LOAD : C_STORE;
        } else if ((h & 0xf600) == 0xb400 || top == 24 || top == 25) {
            k = top & 1 ? C_LOAD : C_STORE;
        }
        thumb_class[i] = k;
    }
    for (u32 i = 0; i < 4096; i++) {
        const u32 op = i >> 4, low = i & 15;  // bits 27-20 and 7-4
        u8 k = C_PLAIN;
        if (op < 0x20) {
            if (low == 9) k = op < 0x10 ? C_MUL : C_SWAP;
            else if ((low & 9) == 9) k = op & 1 ? C_LOAD : C_STORE;
            else if ((low & 9) == 1 && op != 0x12) k = C_SHIFTREG;
        } else if (op >= 0x40 && op < 0xa0) {
            k = op & 1 ? C_LOAD : C_STORE;
        }
        arm_class[i] = k;
    }
}

static int bank_of(u32 mode) {
    switch (mode & 0x1f) {
    case M_FIQ: return 1;
    case M_IRQ: return 2;
    case M_SVC: return 3;
    case M_ABT: return 4;
    case M_UND: return 5;
    default: return 0;
    }
}

void arm_set_mode(ArmCpu &c, u32 mode) {
    const u32 old = c.cpsr & 0x1f;
    mode &= 0x1f;
    if (old == mode) return;
    const int ob = bank_of(old), nb = bank_of(mode);
    if (ob != nb) {
        c.bank13[ob] = c.r[13], c.bank14[ob] = c.r[14];
        if (ob) c.bankspsr[ob] = c.spsr;
        c.r[13] = c.bank13[nb], c.r[14] = c.bank14[nb];
        c.spsr = nb ? c.bankspsr[nb] : c.cpsr;
        if (ob == 1) {
            for (int i = 0; i < 5; i++) c.fiq8[i] = c.r[8 + i], c.r[8 + i] = c.usr8[i];
        } else if (nb == 1) {
            for (int i = 0; i < 5; i++) c.usr8[i] = c.r[8 + i], c.r[8 + i] = c.fiq8[i];
        }
    }
    c.cpsr = (c.cpsr & ~0x1fu) | mode;
}

void arm_write_cpsr(Gba &g, u32 v) {
    arm_set_mode(g.s.c, v & 0x1f);
    g.s.c.cpsr = v;
    if (gba_irq_due(g)) g.s.c.leave = 1;
}

void arm_msr(Gba &g, u32 v, u32 fields) {
    ArmCpu &c = g.s.c;
    u32 mask = 0;
    for (int i = 0; i < 4; i++)
        if (fields >> i & 1) mask |= 0xffu << (8 * i);
    if (fields & 16) {
        c.spsr = (c.spsr & ~mask) | (v & mask);
        return;
    }
    if ((c.cpsr & 0x1f) == M_USR) mask &= 0xff000000;
    mask &= ~(u32)T_BIT;
    arm_write_cpsr(g, (c.cpsr & ~mask) | (v & mask) | 0x10);
}

// an interrupt: the BIOS's vector (our own code at 0x18, gba_bios.cpp) saves the registers and calls the game's handler
void arm_take_irq(Gba &g) {
    ArmCpu &c = g.s.c;
    const u32 ret = c.r[15] + 4, old = c.cpsr;  // (the handler returns with subs pc, lr, #4)
    arm_set_mode(c, M_IRQ);
    c.spsr = old;
    c.cpsr = (c.cpsr & ~(u32)T_BIT) | I_BIT;
    c.r[14] = ret;
    c.r[15] = 0x18;
    c.halted = 0;
    c.budget -= 3;
}

static inline bool cond_ok(u32 cpsr, u32 cond) {
    const bool n = cpsr >> 31, z = (cpsr >> 30) & 1, cf = (cpsr >> 29) & 1, v = (cpsr >> 28) & 1;
    switch (cond) {
    case 0: return z;
    case 1: return !z;
    case 2: return cf;
    case 3: return !cf;
    case 4: return n;
    case 5: return !n;
    case 6: return v;
    case 7: return !v;
    case 8: return cf && !z;
    case 9: return !cf || z;
    case 10: return n == v;
    case 11: return n != v;
    case 12: return !z && n == v;
    case 13: return z || n != v;
    case 14: return true;
    default: return false;
    }
}

static inline void set_nz(ArmCpu &c, u32 r) { c.cpsr = (c.cpsr & 0x3fffffff) | (r & 0x80000000) | (r ? 0 : 0x40000000); }
static inline void set_c(ArmCpu &c, bool v) { c.cpsr = (c.cpsr & ~0x20000000u) | (v ? 0x20000000u : 0); }
static inline void set_v(ArmCpu &c, bool v) { c.cpsr = (c.cpsr & ~0x10000000u) | (v ? 0x10000000u : 0); }
static inline bool get_c(const ArmCpu &c) { return (c.cpsr >> 29) & 1; }

static inline u32 add_flags(ArmCpu &c, u32 a, u32 b, u32 carry, bool s) {
    const u64 r64 = (u64)a + b + carry;
    const u32 r = (u32)r64;
    if (s) {
        set_nz(c, r);
        set_c(c, r64 >> 32);
        set_v(c, (~(a ^ b) & (a ^ r)) >> 31);
    }
    return r;
}
static inline u32 sub_flags(ArmCpu &c, u32 a, u32 b, u32 carry, bool s) {  // a - b - !carry
    const u64 r64 = (u64)a - b - (carry ? 0 : 1);
    const u32 r = (u32)r64;
    if (s) {
        set_nz(c, r);
        set_c(c, !(r64 >> 32));
        set_v(c, ((a ^ b) & (a ^ r)) >> 31);
    }
    return r;
}


static inline u32 shift_val(ArmCpu &c, u32 x, u32 type, u32 amt, bool imm, bool *carry) {
    // imm: an immediate amount (0 means 32 for lsr/asr, rrx for ror)
    switch (type) {
    case 0:
        if (amt == 0) return x;
        if (amt < 32) { *carry = (x >> (32 - amt)) & 1; return x << amt; }
        *carry = amt == 32 ? (x & 1) : 0;
        return 0;
    case 1:
        if (imm && amt == 0) amt = 32;
        if (amt == 0) return x;
        if (amt < 32) { *carry = (x >> (amt - 1)) & 1; return x >> amt; }
        *carry = amt == 32 ? (x >> 31) : 0;
        return 0;
    case 2:
        if (imm && amt == 0) amt = 32;
        if (amt == 0) return x;
        if (amt < 32) { *carry = (x >> (amt - 1)) & 1; return (u32)((s32)x >> amt); }
        *carry = x >> 31;
        return (u32)((s32)x >> 31);
    default:
        if (imm && amt == 0) {  // rrx
            const bool c0 = x & 1;
            x = (x >> 1) | ((u32)get_c(c) << 31);
            *carry = c0;
            return x;
        }
        if (amt == 0) return x;
        amt &= 31;
        if (amt == 0) { *carry = x >> 31; return x; }
        *carry = (x >> (amt - 1)) & 1;
        return (x >> amt) | (x << (32 - amt));
    }
}


static void undefined(u32 addr, u32 w) {
    static int told;
    if (told++ < 20) log("[cpu] undefined instruction %08x at %08x\n", w, addr);
}

// a branch: bit 0 picks Thumb where the instruction interworks
template <bool X> static inline void jump(Gba &g, u32 to, bool interwork) {
    ArmCpu &c = g.s.c;
    if constexpr (X) g.x.flush = true;
    else c.budget -= g.refill[c.r[15] >> 24 & 15][c.cpsr >> 5 & 1];
    if (interwork) {
        if (to & 1) c.cpsr |= T_BIT;
        else c.cpsr &= ~(u32)T_BIT;
    }
    c.r[15] = to & ((c.cpsr & T_BIT) ? ~1u : ~3u);
}

template <bool X> static void back(Gba &g, u32 to) {
    g.x.busy = true;
    arm_write_cpsr(g, g.s.c.spsr);
    jump<X>(g, to, false);
}

// ---------------------------------------------------------------- ARM
template <bool X> static void arm_dp(Gba &g, u32 w, u32 pc8) {
    ArmCpu &c = g.s.c;
    const u32 op = (w >> 21) & 15, rn = (w >> 16) & 15, rd = (w >> 12) & 15;
    const bool s = (w >> 20) & 1;
    bool carry = get_c(c);
    u32 b;
    u32 a = rn == 15 ? pc8 : c.r[rn];
    if (w & 0x02000000) {
        const u32 rot = ((w >> 8) & 15) * 2;
        b = w & 0xff;
        if (rot) { b = (b >> rot) | (b << (32 - rot)); carry = b >> 31; }
    } else {
        const u32 rm = w & 15, type = (w >> 5) & 3;
        if (w & 0x10) {  // register amount: the pc reads 12 ahead
            if constexpr (X) x_idle(g, 1);
            const u32 amt = c.r[(w >> 8) & 15] & 0xff;
            if (rn == 15) a = pc8 + 4;
            const u32 x = rm == 15 ? pc8 + 4 : c.r[rm];
            b = shift_val(c, x, type, amt, false, &carry);
        } else {
            const u32 x = rm == 15 ? pc8 : c.r[rm];
            b = shift_val(c, x, type, (w >> 7) & 31, true, &carry);
        }
    }
    u32 r = 0;
    bool logical = false, write = true;
    switch (op) {
    case 0: r = a & b, logical = true; break;
    case 1: r = a ^ b, logical = true; break;
    case 2: r = sub_flags(c, a, b, 1, s && rd != 15); break;
    case 3: r = sub_flags(c, b, a, 1, s && rd != 15); break;
    case 4: r = add_flags(c, a, b, 0, s && rd != 15); break;
    case 5: r = add_flags(c, a, b, get_c(c), s && rd != 15); break;
    case 6: r = sub_flags(c, a, b, get_c(c), s && rd != 15); break;
    case 7: r = sub_flags(c, b, a, get_c(c), s && rd != 15); break;
    case 8: r = a & b, logical = true, write = false; break;
    case 9: r = a ^ b, logical = true, write = false; break;
    case 10: sub_flags(c, a, b, 1, true), write = false; break;
    case 11: add_flags(c, a, b, 0, true), write = false; break;
    case 12: r = a | b, logical = true; break;
    case 13: r = b, logical = true; break;
    case 14: r = a & ~b, logical = true; break;
    case 15: r = ~b, logical = true; break;
    }
    if (s && logical && (rd != 15 || !write)) {
        set_nz(c, r);
        set_c(c, carry);
    }
    if (!write) return;
    if (rd == 15) {
        if (s) {  // an exception's return: the CPSR from the SPSR
            back<X>(g, r);
        } else {
            jump<X>(g, r, false);
        }
    } else {
        c.r[rd] = r;
    }
}


template <bool X> static void arm_ldst(Gba &g, u32 w, u32 pc8) {
    ArmCpu &c = g.s.c;
    const bool reg = (w >> 25) & 1, pre = (w >> 24) & 1, up = (w >> 23) & 1, byte = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15;
    u32 off = w & 0xfff;
    if (reg) {
        bool carry = get_c(c);
        off = shift_val(c, c.r[w & 15], (w >> 5) & 3, (w >> 7) & 31, true, &carry);
    }
    const u32 base = rn == 15 ? pc8 : c.r[rn];
    const u32 addr = up ? base + off : base - off;
    const u32 ea = pre ? addr : base;
    if (load) {
        u32 v;
        if (byte) {
            v = rd8<X>(g, ea);
        } else {
            v = rd32<X>(g, ea);
            const u32 rot = (ea & 3) * 8;
            if (rot) v = (v >> rot) | (v << (32 - rot));
        }
        if ((!pre || wb) && rn != rd) c.r[rn] = addr;
        if (rd == 15) jump<X>(g, v, false);
        else c.r[rd] = v;
    } else {
        const u32 v = rd == 15 ? pc8 + 4 : c.r[rd];
        if (byte) wr8<X>(g, ea, (u8)v);
        else wr32<X>(g, ea, v);
        if (!pre || wb) c.r[rn] = addr;
    }
}

template <bool X> static void arm_halfword(Gba &g, u32 w, u32 pc8) {
    ArmCpu &c = g.s.c;
    const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, imm = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15, sh = (w >> 5) & 3;
    const u32 off = imm ? (((w >> 4) & 0xf0) | (w & 15)) : c.r[w & 15];
    const u32 base = rn == 15 ? pc8 : c.r[rn];
    const u32 addr = up ? base + off : base - off;
    const u32 ea = pre ? addr : base;
    const bool writeback = !pre || wb;
    if (load) {
        u32 v = 0;
        if (sh == 1) {
            v = rd16<X>(g, ea);
            if (ea & 1) v = (v >> 8) | (v << 24);
        } else if (sh == 2 || (ea & 1)) {
            v = (u32)(s32)(s8)rd8<X>(g, ea);
        } else {
            v = (u32)(s32)(s16)rd16<X>(g, ea);
        }
        if (writeback && rn != rd) c.r[rn] = addr;
        if (rd == 15) jump<X>(g, v, false);
        else c.r[rd] = v;
    } else if (sh == 1) {
        wr16<X>(g, ea, (u16)(rd == 15 ? pc8 + 4 : c.r[rd]));
        if (writeback) c.r[rn] = addr;
    } else {
        undefined(pc8 - 8, w);
    }
}

template <bool X> static void arm_ldm(Gba &g, u32 w, u32 pc8) {
    ArmCpu &c = g.s.c;
    const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, sbit = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15;
    u32 list = w & 0xffff;
    int n = __builtin_popcount(list);
    const u32 base = c.r[rn];
    if (!list) list = 0x8000, n = 16;  // (none named: the pc, and the base moves by all sixteen)
    u32 a = up ? base : base - 4 * n;
    if (pre == up) a += 4;
    const u32 end = up ? base + 4 * n : base - 4 * n;
    const bool user = sbit && !(load && (list & 0x8000));  // the user mode's registers
    const u32 mode = c.cpsr & 0x1f;
    if (user) g.x.busy = true;
    if (load) {
        if (wb) c.r[rn] = end;
        if (user) arm_set_mode(c, M_USR);
        for (int i = 0; i < 15; i++)
            if (list >> i & 1) c.r[i] = rd32<X>(g, a), a += 4;
        if (user) arm_set_mode(c, mode);
        if (list & 0x8000) {
            const u32 v = rd32<X>(g, a);
            if (sbit) back<X>(g, v);
            else jump<X>(g, v, false);
        }
    } else {
        if (user) arm_set_mode(c, M_USR);
        bool first = true;
        for (int i = 0; i < 16; i++)
            if (list >> i & 1) {
                u32 v = i == 15 ? pc8 + 4 : c.r[i];
                if (i == (int)rn && wb && !first) v = end;
                wr32<X>(g, a, v);
                a += 4;
                first = false;
            }
        if (user) arm_set_mode(c, mode);
        if (wb) c.r[rn] = end;
    }
}

// the cycles a multiplier takes: one for each byte of it that says something
static inline s32 mul_cycles(u32 v, bool sgn) {
    if (sgn && v >> 31) v = ~v;
    return v < 0x100 ? 1 : v < 0x10000 ? 2 : v < 0x1000000 ? 3 : 4;
}
template <bool X> static void arm_mul(Gba &g, u32 w) {
    ArmCpu &c = g.s.c;
    const u32 rd = (w >> 16) & 15, rn = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15;
    const bool s = (w >> 20) & 1;
    const u32 op = (w >> 21) & 15;
    if constexpr (X) x_idle(g, mul_cycles(c.r[rs], op < 4 || (op & 2)) + (op & 1) + (op >= 4));
    switch (op) {
    case 0:
    case 1: {
        u32 r = c.r[rm] * c.r[rs];
        if (op == 1) r += c.r[rn];
        c.r[rd] = r;
        if (s) set_nz(c, r);
        break;
    }
    case 4:
    case 5:
    case 6:
    case 7: {
        u64 r;
        if (op & 2) r = (u64)((s64)(s32)c.r[rm] * (s64)(s32)c.r[rs]);
        else r = (u64)c.r[rm] * c.r[rs];
        if (op & 1) r += ((u64)c.r[rd] << 32) | c.r[rn];
        c.r[rn] = (u32)r, c.r[rd] = (u32)(r >> 32);
        if (s) c.cpsr = (c.cpsr & 0x3fffffff) | ((u32)(r >> 32) & 0x80000000) | (r ? 0 : 0x40000000);
        break;
    }
    }
}


template <bool X> static void arm_exec32(Gba &g, u32 w) {
    ArmCpu &c = g.s.c;
    const u32 addr = c.r[15], pc8 = addr + 8, cond = w >> 28;
    c.r[15] = addr + 4;
    if (cond == 15) return undefined(addr, w);
    if (cond != 14 && !cond_ok(c.cpsr, cond)) return;
    u32 v;
    switch ((w >> 25) & 7) {
    case 0:
        if ((w & 0x0ffffff0) == 0x012fff10) return jump<X>(g, (w & 15) == 15 ? pc8 : c.r[w & 15], true);
        if ((w & 0x0fc000f0) == 0x00000090 || (w & 0x0f8000f0) == 0x00800090) return arm_mul<X>(g, w);
        if ((w & 0x0fb00ff0) == 0x01000090) {  // swp(b)
            const u32 a = c.r[(w >> 16) & 15], rm = c.r[w & 15];
            if (w & 0x00400000) {
                v = rd8<X>(g, a);
                wr8<X>(g, a, (u8)rm);
            } else {
                v = rd32<X>(g, a);
                const u32 rot = (a & 3) * 8;
                if (rot) v = (v >> rot) | (v << (32 - rot));
                wr32<X>(g, a, rm);
            }
            c.r[(w >> 12) & 15] = v;
            return;
        }
        if ((w & 0x90) == 0x90 && (w & 0x60)) return arm_halfword<X>(g, w, pc8);
        if ((w & 0x0fbf0fff) == 0x010f0000) {  // mrs
            c.r[(w >> 12) & 15] = (w & 0x00400000) ? c.spsr : c.cpsr;
            return;
        }
        if ((w & 0x0fb0fff0) == 0x0120f000) {
            v = c.r[w & 15];
            return (void)(g.x.busy = true), arm_msr(g, v, ((w >> 16) & 15) | ((w >> 18) & 16));
        }
        return arm_dp<X>(g, w, pc8);
    case 1:
        if ((w & 0x0fb0f000) == 0x0320f000) {
            const u32 rot = ((w >> 8) & 15) * 2;
            v = w & 0xff;
            if (rot) v = (v >> rot) | (v << (32 - rot));
            return (void)(g.x.busy = true), arm_msr(g, v, ((w >> 16) & 15) | ((w >> 18) & 16));
        }
        return arm_dp<X>(g, w, pc8);
    case 2: return arm_ldst<X>(g, w, pc8);
    case 3:
        if (w & 0x10) return undefined(addr, w);
        return arm_ldst<X>(g, w, pc8);
    case 4: return arm_ldm<X>(g, w, pc8);
    case 5:
        if (w & 0x01000000) c.r[14] = addr + 4;
        return jump<X>(g, pc8 + ((u32)((s32)(w << 8) >> 6)), false);
    case 7:
        if (w & 0x01000000) {
            if (!bios_swi<X>(g, (w >> 16) & 0xff)) c.r[15] = addr;
            if constexpr (X) g.x.loaded = false, g.x.busy = true;
            return;
        }
        return undefined(addr, w);
    default: return undefined(addr, w);
    }
}

// ---------------------------------------------------------------- Thumb
template <bool X> static void thumb_exec(Gba &g, u32 h) {
    ArmCpu &c = g.s.c;
    const u32 addr = c.r[15];
    const u32 pc4 = addr + 4;
    c.r[15] = addr + 2;
    switch (h >> 11) {
    case 0:
    case 1:
    case 2: {  // shift by immediate
        const u32 rd = h & 7, rs = (h >> 3) & 7, amt = (h >> 6) & 31, type = h >> 11;
        bool carry = get_c(c);
        const u32 r = shift_val(c, c.r[rs], type, amt, true, &carry);
        c.r[rd] = r;
        set_nz(c, r);
        set_c(c, carry);
        return;
    }
    case 3: {  // add/sub
        const u32 rd = h & 7, rs = (h >> 3) & 7, rn = (h >> 6) & 7;
        const u32 b = (h & 0x400) ? rn : c.r[rn];
        c.r[rd] = (h & 0x200) ? sub_flags(c, c.r[rs], b, 1, true) : add_flags(c, c.r[rs], b, 0, true);
        return;
    }
    case 4: { const u32 rd = (h >> 8) & 7; c.r[rd] = h & 0xff; set_nz(c, c.r[rd]); return; }
    case 5: sub_flags(c, c.r[(h >> 8) & 7], h & 0xff, 1, true); return;
    case 6: { const u32 rd = (h >> 8) & 7; c.r[rd] = add_flags(c, c.r[rd], h & 0xff, 0, true); return; }
    case 7: { const u32 rd = (h >> 8) & 7; c.r[rd] = sub_flags(c, c.r[rd], h & 0xff, 1, true); return; }
    case 8:
        if (!(h & 0x400)) {  // ALU
            const u32 rd = h & 7, rs = (h >> 3) & 7, op = (h >> 6) & 15;
            const u32 a = c.r[rd], b = c.r[rs];
            bool carry = get_c(c);
            u32 r;
            if constexpr (X) {
                if (op == 13) x_idle(g, mul_cycles(a, true));
                else if (op == 2 || op == 3 || op == 4 || op == 7) x_idle(g, 1);
            }
            switch (op) {
            case 0: r = a & b; c.r[rd] = r; set_nz(c, r); return;
            case 1: r = a ^ b; c.r[rd] = r; set_nz(c, r); return;
            case 2: r = shift_val(c, a, 0, b & 0xff, false, &carry); c.r[rd] = r; set_nz(c, r); set_c(c, carry); return;
            case 3: r = shift_val(c, a, 1, b & 0xff, false, &carry); c.r[rd] = r; set_nz(c, r); set_c(c, carry); return;
            case 4: r = shift_val(c, a, 2, b & 0xff, false, &carry); c.r[rd] = r; set_nz(c, r); set_c(c, carry); return;
            case 5: c.r[rd] = add_flags(c, a, b, get_c(c), true); return;
            case 6: c.r[rd] = sub_flags(c, a, b, get_c(c), true); return;
            case 7: r = shift_val(c, a, 3, b & 0xff, false, &carry); c.r[rd] = r; set_nz(c, r); set_c(c, carry); return;
            case 8: set_nz(c, a & b); return;
            case 9: c.r[rd] = sub_flags(c, 0, b, 1, true); return;
            case 10: sub_flags(c, a, b, 1, true); return;
            case 11: add_flags(c, a, b, 0, true); return;
            case 12: r = a | b; c.r[rd] = r; set_nz(c, r); return;
            case 13: r = a * b; c.r[rd] = r; set_nz(c, r); return;
            case 14: r = a & ~b; c.r[rd] = r; set_nz(c, r); return;
            default: r = ~b; c.r[rd] = r; set_nz(c, r); return;
            }
        } else {  // hi registers, bx
            const u32 op = (h >> 8) & 3, rd = (h & 7) | ((h >> 4) & 8), rs = (h >> 3) & 15;
            const u32 b = rs == 15 ? pc4 : c.r[rs];
            switch (op) {
            case 0:
                if (rd == 15) jump<X>(g, pc4 + b, false);
                else c.r[rd] += b;
                return;
            case 1: sub_flags(c, rd == 15 ? pc4 : c.r[rd], b, 1, true); return;
            case 2:
                if (rd == 15) jump<X>(g, b, false);
                else c.r[rd] = b;
                return;
            default:
                jump<X>(g, b, true);
                return;
            }
        }
    case 9: c.r[(h >> 8) & 7] = rd32<X>(g, (pc4 & ~2u) + (h & 0xff) * 4); return;
    case 10:
    case 11: {  // load/store with register offset
        const u32 rd = h & 7, a = c.r[(h >> 3) & 7] + c.r[(h >> 6) & 7];
        switch ((h >> 9) & 7) {
        case 0: wr32<X>(g, a, c.r[rd]); return;
        case 1: wr16<X>(g, a, (u16)c.r[rd]); return;
        case 2: wr8<X>(g, a, (u8)c.r[rd]); return;
        case 3: c.r[rd] = (u32)(s32)(s8)rd8<X>(g, a); return;
        case 4: { u32 v = rd32<X>(g, a); const u32 rot = (a & 3) * 8; if (rot) v = (v >> rot) | (v << (32 - rot)); c.r[rd] = v; return; }
        case 5: { u32 v = rd16<X>(g, a); if (a & 1) v = (v >> 8) | (v << 24); c.r[rd] = v; return; }
        case 6: c.r[rd] = rd8<X>(g, a); return;
        default:
            if (a & 1) c.r[rd] = (u32)(s32)(s8)rd8<X>(g, a);
            else c.r[rd] = (u32)(s32)(s16)rd16<X>(g, a);
            return;
        }
    }
    case 12: wr32<X>(g, c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 4, c.r[h & 7]); return;
    case 13: { const u32 a = c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 4; u32 v = rd32<X>(g, a); const u32 rot = (a & 3) * 8; if (rot) v = (v >> rot) | (v << (32 - rot)); c.r[h & 7] = v; return; }
    case 14: wr8<X>(g, c.r[(h >> 3) & 7] + ((h >> 6) & 31), (u8)c.r[h & 7]); return;
    case 15: c.r[h & 7] = rd8<X>(g, c.r[(h >> 3) & 7] + ((h >> 6) & 31)); return;
    case 16: wr16<X>(g, c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 2, (u16)c.r[h & 7]); return;
    case 17: { const u32 a = c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 2; u32 v = rd16<X>(g, a); if (a & 1) v = (v >> 8) | (v << 24); c.r[h & 7] = v; return; }
    case 18: wr32<X>(g, c.r[13] + (h & 0xff) * 4, c.r[(h >> 8) & 7]); return;
    case 19: c.r[(h >> 8) & 7] = rd32<X>(g, c.r[13] + (h & 0xff) * 4); return;
    case 20: c.r[(h >> 8) & 7] = (pc4 & ~2u) + (h & 0xff) * 4; return;
    case 21: c.r[(h >> 8) & 7] = c.r[13] + (h & 0xff) * 4; return;
    case 22:
    case 23:
        if ((h & 0xff00) == 0xb000) {
            const u32 off = (h & 0x7f) * 4;
            c.r[13] += (h & 0x80) ? -off : off;
            return;
        }
        if ((h & 0xf600) == 0xb400) {  // push / pop
            const u32 list = h & 0xff;
            const bool extra = (h >> 8) & 1;
            if (!(h & 0x800)) {
                const int n = __builtin_popcount(list) + extra;
                u32 a = c.r[13] - 4 * n;
                c.r[13] = a;
                for (int i = 0; i < 8; i++)
                    if (list >> i & 1) wr32<X>(g, a, c.r[i]), a += 4;
                if (extra) wr32<X>(g, a, c.r[14]);
            } else {
                u32 a = c.r[13];
                for (int i = 0; i < 8; i++)
                    if (list >> i & 1) c.r[i] = rd32<X>(g, a), a += 4;
                if (extra) {
                    const u32 v = rd32<X>(g, a);
                    a += 4;
                    c.r[13] = a;
                    jump<X>(g, v, false);
                    return;
                }
                c.r[13] = a;
            }
            return;
        }
        if ((h & 0xff00) == 0xbe00) return;  // bkpt
        undefined(addr, h);
        return;
    case 24:
    case 25: {  // stmia / ldmia
        const u32 rb = (h >> 8) & 7, list = h & 0xff;
        u32 a = c.r[rb];
        if (!list) {  // (nothing named: the pc, and the base moves by all sixteen)
            if (h & 0x800) c.r[rb] = a + 0x40, jump<X>(g, rd32<X>(g, a), false);
            else wr32<X>(g, a, pc4 + 2), c.r[rb] = a + 0x40;
            return;
        }
        if (!(h & 0x800)) {
            bool first = true;
            const u32 end = a + 4 * __builtin_popcount(list);
            for (int i = 0; i < 8; i++)
                if (list >> i & 1) {
                    wr32<X>(g, a, (i == (int)rb && !first) ? end : c.r[i]);
                    a += 4;
                    first = false;
                }
            c.r[rb] = a;
        } else {
            for (int i = 0; i < 8; i++)
                if (list >> i & 1) c.r[i] = rd32<X>(g, a), a += 4;
            if (!(list >> rb & 1)) c.r[rb] = a;
        }
        return;
    }
    case 26:
    case 27: {
        const u32 cond = (h >> 8) & 15;
        if (cond == 15) {
            if (!bios_swi<X>(g, h & 0xff)) c.r[15] = addr;
            if constexpr (X) g.x.loaded = false, g.x.busy = true;
            return;
        }
        if (cond == 14) return undefined(addr, h);
        if (cond_ok(c.cpsr, cond)) jump<X>(g, pc4 + ((u32)(s32)(s8)(h & 0xff) << 1), false);
        return;
    }
    case 28: jump<X>(g, pc4 + ((u32)((s32)(h << 21) >> 20)), false); return;
    case 29: return undefined(addr, h);
    case 30: c.r[14] = pc4 + ((u32)((s32)(h << 21) >> 9)); return;
    default: {  // bl suffix
        const u32 t = c.r[14] + ((h & 0x7ff) << 1);
        c.r[14] = (addr + 2) | 1;
        jump<X>(g, t, false);
        return;
    }
    }
}


void arm_exec(Gba &g, u32 word, bool thumb) {
    if (thumb) thumb_exec<false>(g, word);
    else arm_exec32<false>(g, word);
}
void arm_return(Gba &g, u32 to) { back<false>(g, to); }

// An instruction in video memory, where nothing is translated: the two after it are already fetched when it is done, and one that writes over
// them only changes what is done the next time. A family of cartridges starts by checking that.
static void step_fetched(Gba &g) {
    ArmCpu &c = g.s.c;
    const bool thumb = c.cpsr & T_BIT;
    const u32 pc = c.r[15], len = thumb ? 2 : 4;
    auto at = [&](u32 a) -> u32 {
        const u8 *p = gba_code(g, a);
        return !p ? 0 : thumb ? ld<u16>(p) : ld<u32>(p);
    };
    const bool kept = pc == g.ahead_pc && gba_now(g) == g.ahead_at;
    const u32 op = kept ? g.ahead_op[0] : at(pc);
    g.ahead_op[0] = kept ? g.ahead_op[1] : at(pc + len), g.ahead_op[1] = at(pc + 2 * len);
    bool jump;  // (one to the very next instruction fetches it again)
    if (thumb) {
        c.budget -= g.cost[6][1][thumb_cost_class((u16)op)], thumb_exec<false>(g, op);
        jump = op == 0xe7ff || (op & 0xf0ff) == 0xd0ff || (op & 0xff00) == 0xbd00 || (op & 0xff80) == 0x4700 || (op & 0xfc87) == 0x4487;
    } else {
        c.budget -= g.cost[6][0][arm_cost_class(op)], arm_exec32<false>(g, op);
        jump = (op & 0x0effffff) == 0x0affffff || (op & 0x0ffffff0) == 0x012fff10 || ((op & 0x0e108000) == 0x08108000) ||
               ((op & 0x0c00f000) == 0x0000f000 && (op & 0x0db0f000) != 0x0120f000) || ((op & 0x0c10f000) == 0x0410f000);
    }
    g.ahead_pc = !jump && (bool)(c.cpsr & T_BIT) == thumb ? pc + len : ~0u, g.ahead_at = gba_now(g);
}

void arm_step(Gba &g) {
    ArmCpu &c = g.s.c;
    const u32 pc = c.r[15];
    if (__builtin_expect(pc >> 24 == 6, 0)) return step_fetched(g);
    const u8 *p = gba_code(g, pc);
    if (__builtin_expect(!p, 0)) {
        static int told;
        if (told++ < 10) log("[cpu] the program went to %08x, where there is no code (lr %08x)\n", pc, c.r[14]);
        c.budget -= 4;
        c.r[15] = pc + ((c.cpsr & T_BIT) ? 2 : 4);
        return;
    }
    if (c.cpsr & T_BIT) {
        const u16 h = ld<u16>(p);
        c.budget -= g.cost[pc >> 24 & 15][1][thumb_cost_class(h)];
        thumb_exec<false>(g, h);
    } else {
        const u32 w = ld<u32>(p);
        c.budget -= g.cost[pc >> 24 & 15][0][arm_cost_class(w)];
        arm_exec32<false>(g, w);
    }
}

// ---------------------------------------------------------------- the exact way
static inline u32 x_fetch(Gba &g, u32 a, bool thumb) {
    GbaExact &x = g.x;
    const u32 r = a >> 24;
    g.s.c.budget -= r - 8 < 6 ? x_rom_fetch(g, a, thumb) : r < 8 ? (thumb ? x.n16[r] : x.n32[r]) : 1;
    x.seq = true;
    const u64 e = g.rdp[a >> k_page];
    const u8 *p = e ? (const u8 *)(e & ~k_tag) + (a & 0x3ff) : gba_code(g, a);
    if (__builtin_expect(!p, 0)) return 0;
    return thumb ? ld<u16>(p) : ld<u32>(p);
}
static void x_refill(Gba &g) {
    GbaExact &x = g.x;
    const bool thumb = g.s.c.cpsr & T_BIT;
    const u32 pc = g.s.c.r[15];
    if (__builtin_expect(!gba_code(g, pc), 0)) {
        static int told;
        if (told++ < 10) log("[cpu] the program went to %08x, where there is no code (lr %08x)\n", pc, g.s.c.r[14]);
    }
    x.flush = false, x.seq = false;
    x.pipe[0] = x_fetch(g, pc, thumb), x.pipe[1] = x_fetch(g, pc + (thumb ? 2 : 4), thumb);
}

bool x_loops = true;

void x_run(Gba &g) {
    GbaExact &x = g.x;
    ArmCpu &c = g.s.c;
    // A loop that waits: come back to where it began with every register as it was, nothing written, and nothing read that time alone changes,
    // it goes round just so until the next event. Those rounds are taken from the time and not done.
    u32 loop[17], age = 99;
    s64 loop_at = 0, loop_deadline = 0;
    loop[15] = ~0u;
    while (c.budget > 0) {
        if (c.leave) {
            c.leave = 0;
            if (c.halted) return;
        }
        if (x.line && gba_now(g) >= x.irq_at && gba_irq_due(g)) {
            const bool thumb = c.cpsr & T_BIT;
            if (x.flush) x_refill(g);
            x_fetch(g, c.r[15] + (thumb ? 4 : 8), thumb);  // (what was to come is dropped)
            arm_take_irq(g), x_refill(g);
            continue;
        }
        if (x.flush) {
            if (c.r[15] == loop[15] || ++age > 40) {
                if (x_loops && !x.busy && !x.line && c.cpsr == loop[16] && !memcmp(c.r, loop, sizeof c.r) && c.r[15] != x.pf_head) {
                    const s64 round = loop_at - c.budget;
                    if (round > 0 && c.deadline == loop_deadline) c.budget -= (c.budget - 1) / round * round;
                }
                memcpy(loop, c.r, sizeof c.r), loop[16] = c.cpsr, loop_at = c.budget, loop_deadline = c.deadline, age = 0, x.busy = false;
            }
            x_refill(g);
        }
        const u32 pc = c.r[15], op = x.pipe[0];
        x.pipe[0] = x.pipe[1];
        x.data_seq = x.loaded = false;
        if (c.cpsr & T_BIT) x.pipe[1] = x_fetch(g, pc + 4, true), thumb_exec<true>(g, op);
        else x.pipe[1] = x_fetch(g, pc + 8, false), arm_exec32<true>(g, op);
        if (x.loaded) x_idle(g, 1);
        if (x.frame) return;
    }
}

}  // namespace gbx
