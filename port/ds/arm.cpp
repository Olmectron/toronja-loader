// The DS's two processors, an instruction at a time: the ARM946E-S (ARMv5TE) and the ARM7TDMI (ARMv4T), with their modes,
// banked registers and interrupts. What the recompiled code doesn't cover runs here.
#include "ds.h"

namespace ds {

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

void set_mode(Cpu &c, u32 mode) {
    const u32 old = c.cpsr & 0x1f;
    mode &= 0x1f;
    if (old == mode) return;
    const int ob = bank_of(old), nb = bank_of(mode);
    if (ob == 0 && nb != 0) c.left_sp = c.r[13];  // (the recompiled ARM9's: which of the game's threads left the system mode)
    if (ob != nb) {
        c.bank13[ob] = c.r[13], c.bank14[ob] = c.r[14];
        if (ob) c.bankspsr[ob] = c.spsr;
        c.r[13] = c.bank13[nb], c.r[14] = c.bank14[nb];
        c.spsr = nb ? c.bankspsr[nb] : c.cpsr;
        if (ob == 1 || nb == 1) {
            if (ob == 1) {
                for (int i = 0; i < 5; i++) c.fiq8[i] = c.r[8 + i], c.r[8 + i] = c.usr8[i];
            } else {
                for (int i = 0; i < 5; i++) c.usr8[i] = c.r[8 + i], c.r[8 + i] = c.fiq8[i];
            }
        }
    }
    c.cpsr = (c.cpsr & ~0x1fu) | mode;
}

static void write_cpsr(Cpu &c, u32 v) {
    set_mode(c, v & 0x1f);
    c.cpsr = v;
}

void cpu_reset(Cpu &c, bool arm9, Ds *d) {
    u8 **pt = c.pt;
    const u8 **ptx = c.ptx;
    const JitCpu jc = c.jc;
    memset((void *)&c, 0, sizeof c);
    c.pt = pt, c.ptx = ptx, c.jc = jc;
    if (!c.jc.ptw) c.jc.ptw = pt;
    c.arm9 = arm9, c.ds = d;
    c.cpsr = M_SYS | 0xc0;
}

// an interrupt: the BIOS's vector (our own code at 0xFFFF0018 / 0x00000018, bios.cpp) saves the registers and calls the game's
// handler
void take_irq(Cpu &c) {
    const u32 ret = c.r[15] + 4;  // r[15]: the next instruction; the handler returns with subs pc, lr, #4
    const u32 old = c.cpsr;
    set_mode(c, M_IRQ);
    c.spsr = old;
    c.cpsr = (c.cpsr & ~0x20u) | 0x80;  // ARM state, IRQs off
    c.r[14] = ret;
    c.r[15] = c.arm9 ? 0xffff0018 : 0x00000018;
    c.halted = false;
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

static inline void set_nz(Cpu &c, u32 r) { c.cpsr = (c.cpsr & 0x3fffffff) | (r & 0x80000000) | (r ? 0 : 0x40000000); }
static inline void set_c(Cpu &c, bool v) { c.cpsr = (c.cpsr & ~0x20000000u) | (v ? 0x20000000u : 0); }
static inline void set_v(Cpu &c, bool v) { c.cpsr = (c.cpsr & ~0x10000000u) | (v ? 0x10000000u : 0); }
static inline bool get_c(const Cpu &c) { return (c.cpsr >> 29) & 1; }

static inline u32 add_flags(Cpu &c, u32 a, u32 b, u32 carry, bool s) {
    const u64 r64 = (u64)a + b + carry;
    const u32 r = (u32)r64;
    if (s) {
        set_nz(c, r);
        set_c(c, r64 >> 32);
        set_v(c, (~(a ^ b) & (a ^ r)) >> 31);
    }
    return r;
}
static inline u32 sub_flags(Cpu &c, u32 a, u32 b, u32 carry, bool s) {  // a - b - !carry
    const u64 r64 = (u64)a - b - (carry ? 0 : 1);
    const u32 r = (u32)r64;
    if (s) {
        set_nz(c, r);
        set_c(c, !(r64 >> 32));
        set_v(c, ((a ^ b) & (a ^ r)) >> 31);
    }
    return r;
}

// a branch: bit 0 picks Thumb where the instruction interworks
static inline void jump(Cpu &c, u32 to, bool interwork) {
    if (interwork) {
        if (to & 1) c.cpsr |= 0x20, to &= ~1u;
        else c.cpsr &= ~0x20u, to &= ~3u;
    } else {
        to &= (c.cpsr & 0x20) ? ~1u : ~3u;
    }
    c.r[15] = to;
}

void cpu_return(Cpu &c, u32 to) {
    const u32 sp = c.spsr;
    write_cpsr(c, sp);
    jump(c, to, false);
}

static inline u32 shift_val(Cpu &c, u32 x, u32 type, u32 amt, bool imm, bool *carry) {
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

static void undefined(Cpu &c, u32 addr, u32 w) {
    static int told;
    if (told++ < 20) log("[cpu] ARM%d: undefined instruction %08x at %08x\n", c.arm9 ? 9 : 7, w, addr);
}

// ---------------------------------------------------------------- ARM
static void arm_dp(Cpu &c, u32 w, u32 pc8) {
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
            cpu_return(c, r);
        } else {
            c.r[15] = r & ((c.cpsr & 0x20) ? ~1u : ~3u);  // (no interworking: an ARMv4/v5 data-processing write to the pc)
        }
    } else {
        c.r[rd] = r;
    }
}

static void arm_ldst(Cpu &c, u32 w, u32 pc8) {
    const bool reg = (w >> 25) & 1, pre = (w >> 24) & 1, up = (w >> 23) & 1, byte = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15;
    u32 off;
    if (reg) {
        bool carry = get_c(c);
        off = shift_val(c, c.r[w & 15], (w >> 5) & 3, (w >> 7) & 31, true, &carry);
    } else {
        off = w & 0xfff;
    }
    const u32 base = rn == 15 ? pc8 : c.r[rn];
    const u32 addr = up ? base + off : base - off;
    const u32 ea = pre ? addr : base;
    if (load) {
        u32 v;
        if (byte) {
            v = rd8(c, ea);
        } else {
            v = rd32(c, ea);
            const u32 rot = (ea & 3) * 8;
            if (rot) v = (v >> rot) | (v << (32 - rot));
        }
        if ((!pre || wb) && rn != rd) c.r[rn] = addr;
        if (rd == 15) jump(c, v, c.arm9);
        else c.r[rd] = v;
    } else {
        const u32 v = rd == 15 ? pc8 + 4 : c.r[rd];
        if (byte) wr8(c, ea, (u8)v);
        else wr32(c, ea, v);
        if (!pre || wb) c.r[rn] = addr;
    }
}

static void arm_halfword(Cpu &c, u32 w, u32 pc8) {
    const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, imm = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15, sh = (w >> 5) & 3;
    const u32 off = imm ? (((w >> 4) & 0xf0) | (w & 15)) : c.r[w & 15];
    const u32 base = rn == 15 ? pc8 : c.r[rn];
    const u32 addr = up ? base + off : base - off;
    const u32 ea = pre ? addr : base;
    const bool writeback = !pre || wb;
    if (load) {
        u32 v = 0;
        switch (sh) {
        case 1:
            v = rd16(c, ea);
            if (!c.arm9 && (ea & 1)) v = (v >> 8) | (v << 24);
            break;
        case 2: v = (u32)(s32)(s8)rd8(c, ea); break;
        case 3:
            if (!c.arm9 && (ea & 1)) v = (u32)(s32)(s8)rd8(c, ea);
            else v = (u32)(s32)(s16)rd16(c, ea);
            break;
        }
        if (writeback && rn != rd) c.r[rn] = addr;
        if (rd == 15) jump(c, v, false);
        else c.r[rd] = v;
    } else if (sh == 1) {
        wr16(c, ea, (u16)(rd == 15 ? pc8 + 4 : c.r[rd]));
        if (writeback) c.r[rn] = addr;
    } else if (c.arm9) {  // LDRD / STRD
        if (sh == 2) {
            const u32 a = rd32(c, ea), b = rd32(c, ea + 4);
            if (writeback) c.r[rn] = addr;
            c.r[rd & 14] = a, c.r[(rd & 14) + 1] = b;
        } else {
            wr32(c, ea, c.r[rd & 14]);
            wr32(c, ea + 4, c.r[(rd & 14) + 1]);
            if (writeback) c.r[rn] = addr;
        }
    }
}

static void arm_ldm(Cpu &c, u32 w) {
    const bool pre = (w >> 24) & 1, up = (w >> 23) & 1, sbit = (w >> 22) & 1, wb = (w >> 21) & 1, load = (w >> 20) & 1;
    const u32 rn = (w >> 16) & 15;
    u32 list = w & 0xffff;
    int n = __builtin_popcount(list);
    const u32 base = c.r[rn];
    if (!list) {  // an empty list moves r15 and 0x40 bytes (ARMv4); ARMv5 nothing transferred, still 0x40
        list = c.arm9 ? 0 : 0x8000;
        n = 16;
    }
    u32 start = up ? base : base - 4 * n;
    if (pre == up) start += 4;
    const u32 end_base = up ? base + 4 * n : base - 4 * n;
    // user-bank transfer: S with no pc in a load (or a store)
    const bool user_bank = sbit && !(load && (list & 0x8000));
    u32 saved_mode = 0;
    const u32 left_sp = c.left_sp;  // (not a leaving of the system mode: the registers' bank, for a moment)
    if (user_bank) {
        saved_mode = c.cpsr & 0x1f;
        set_mode(c, M_USR);
    }
    u32 a = start;
    if (load) {
        if (wb) c.r[rn] = end_base;
        for (int i = 0; i < 16; i++)
            if (list >> i & 1) {
                const u32 v = rd32(c, a);
                a += 4;
                if (i == 15) {
                    if (sbit) {
                        write_cpsr(c, c.spsr);
                        jump(c, v, false);
                        c.r[15] = v & ((c.cpsr & 0x20) ? ~1u : ~3u);
                    } else {
                        jump(c, v, c.arm9);
                    }
                } else {
                    c.r[i] = v;
                }
            }
        // ARMv5: the base written back if it is the only one, or not the last, in the list; ARMv4: the loaded value wins
        if (wb && (list >> rn & 1)) {
            if (c.arm9) {
                const u32 later = list >> (rn + 1);
                if (later || list == (1u << rn)) c.r[rn] = end_base;  // (the last in a longer list: the loaded value)
            }
        }
    } else {
        bool first = true;
        for (int i = 0; i < 16; i++)
            if (list >> i & 1) {
                u32 v = i == 15 ? c.r[15] + 8 : c.r[i];  // (r[15] here: the instruction's own address + 4)
                if (i == (int)rn && wb && !first && !c.arm9) v = end_base;
                wr32(c, a, v);
                a += 4;
                first = false;
            }
        if (wb) c.r[rn] = end_base;
    }
    if (user_bank) set_mode(c, saved_mode), c.left_sp = left_sp;
}

static void arm_mul(Cpu &c, u32 w) {
    const u32 rd = (w >> 16) & 15, rn = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15;
    const bool s = (w >> 20) & 1;
    const u32 op = (w >> 21) & 15;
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

static inline s32 half(u32 x, bool top) { return top ? (s32)(s16)(x >> 16) : (s32)(s16)x; }
static inline u32 sat(s64 v, bool *q) {
    if (v > 0x7fffffffLL) { *q = true; return 0x7fffffff; }
    if (v < -0x80000000LL) { *q = true; return 0x80000000u; }
    return (u32)(s32)v;
}

static void arm_misc(Cpu &c, u32 w, u32 pc8) {
    // ARMv5E's signed multiplies and saturating arithmetic (only reached on the ARM9)
    const u32 rd = (w >> 16) & 15, rn = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15;
    bool q = false;
    if ((w & 0x0f900ff0) == 0x01000050) {  // qadd qsub qdadd qdsub
        const u32 rdq = (w >> 12) & 15, rnq = (w >> 16) & 15;
        const s32 a = (s32)c.r[rm];
        s32 b = (s32)c.r[rnq];
        const u32 op = (w >> 21) & 3;
        if (op & 2) b = (s32)sat((s64)b * 2, &q);
        c.r[rdq] = sat(op & 1 ? (s64)a - b : (s64)a + b, &q);
    } else {
        const u32 op = (w >> 21) & 3;
        const bool x = (w >> 5) & 1, y = (w >> 6) & 1;
        switch (op) {
        case 0: {  // smlaxy
            const s64 r = (s64)half(c.r[rm], x) * half(c.r[rs], y) + (s32)c.r[rn];
            if (r != (s32)r) q = true;
            c.r[rd] = (u32)r;
            break;
        }
        case 1: {  // smlawy / smulwy
            const s64 p = ((s64)(s32)c.r[rm] * half(c.r[rs], y)) >> 16;
            if (x) {
                c.r[rd] = (u32)p;
            } else {
                const s64 r = p + (s32)c.r[rn];
                if (r != (s32)r) q = true;
                c.r[rd] = (u32)r;
            }
            break;
        }
        case 2: {  // smlalxy
            s64 acc = (s64)(((u64)c.r[rd] << 32) | c.r[rn]);
            acc += (s64)half(c.r[rm], x) * half(c.r[rs], y);
            c.r[rn] = (u32)acc, c.r[rd] = (u32)((u64)acc >> 32);
            break;
        }
        case 3: c.r[rd] = (u32)(half(c.r[rm], x) * half(c.r[rs], y)); break;
        }
    }
    (void)pc8;
    if (q) c.cpsr |= 0x08000000;
}

u32 cpu_cp(Cpu &c, u32 w, u32 value) {  // mcr with the register's value, or mrc, which gives it
    const u32 cp = (w >> 8) & 15;
    if (cp != 15 || !c.arm9) {
        // the ARM7 has no CP15: reads give 0
        return 0;
    }
    const u32 crn = (w >> 16) & 15, crm = w & 15, op2 = (w >> 5) & 7;
    const bool load = (w >> 20) & 1;
    if (load) {
        u32 v = 0;
        if (crn == 0) v = op2 == 1 ? 0x0f0d2112 : op2 == 2 ? 0x00140180 : 0x41059461;
        else if (crn == 1) v = c.cp15_ctrl;
        else if (crn == 9 && crm == 1) v = op2 ? c.itcm_reg : c.dtcm_reg;
        return v;
    }
    const u32 v = value;
    if (crn == 1 && crm == 0) {
        c.cp15_ctrl = (c.cp15_ctrl & ~0x000ff085u) | (v & 0x000ff085u) | 0x78;
        map_memory(*c.ds);
    } else if (crn == 9 && crm == 1) {
        if (op2 == 0) {
            c.dtcm_reg = v;
            c.dtcm_base = v & 0xfffff000;
            c.dtcm_size = 512u << ((v >> 1) & 0x1f);
        } else if (op2 == 1) {
            c.itcm_reg = v;
            c.itcm_size = 512u << ((v >> 1) & 0x1f);
        }
        map_memory(*c.ds);
    } else if (crn == 7 && crm == 0 && op2 == 4) {
        c.halted = true;  // wait for interrupt
    }
    return 0;
}
static void arm_cp(Cpu &c, u32 w) {
    const u32 rd = (w >> 12) & 15, v = cpu_cp(c, w, c.r[rd]);
    if (((w >> 20) & 1) && rd != 15) c.r[rd] = v;
}
void cpu_msr(Cpu &c, u32 v, u32 fields) {  // fields: the instruction's bits 16-19, and 16 for the SPSR
    u32 mask = 0;
    for (int i = 0; i < 4; i++)
        if (fields >> i & 1) mask |= 0xffu << (8 * i);
    if (fields & 16) {
        c.spsr = (c.spsr & ~mask) | (v & mask);
    } else {
        if ((c.cpsr & 0x1f) == M_USR) mask &= 0xff000000;
        write_cpsr(c, (c.cpsr & ~mask) | (v & mask) | 0x10);
    }
}

static void arm_step(Cpu &c, u32 w) {
    const u32 addr = c.r[15];
    const u32 pc8 = addr + 8;
    c.r[15] = addr + 4;
    const u32 cond = w >> 28;
    if (cond == 0xf) {
        if (c.arm9 && (w & 0x0e000000) == 0x0a000000) {  // blx imm
            const u32 off = ((u32)((s32)(w << 8) >> 6)) | ((w >> 23) & 2);
            c.r[14] = addr + 4;
            c.cpsr |= 0x20;
            c.r[15] = pc8 + off;
            return;
        }
        if ((w & 0x0d70f000) == 0x0550f000) return;  // pld
        return undefined(c, addr, w);
    }
    if (!cond_ok(c.cpsr, cond)) return;
    switch ((w >> 25) & 7) {
    case 0:
        if ((w & 0x0ffffff0) == 0x012fff10) {  // bx
            jump(c, c.r[w & 15] + ((w & 15) == 15 ? 4 : 0), true);
            return;
        }
        if ((w & 0x0ffffff0) == 0x012fff30) {  // blx reg
            const u32 t = c.r[w & 15];
            c.r[14] = addr + 4;
            jump(c, t, true);
            return;
        }
        if ((w & 0x0fff0ff0) == 0x016f0f10) {  // clz
            const u32 v = c.r[w & 15];
            c.r[(w >> 12) & 15] = v ? __builtin_clz(v) : 32;
            return;
        }
        if ((w & 0x0fc000f0) == 0x00000090 || (w & 0x0f8000f0) == 0x00800090) return arm_mul(c, w);
        if ((w & 0x0fb00ff0) == 0x01000090) {  // swp(b)
            const u32 a = c.r[(w >> 16) & 15], rm = c.r[w & 15];
            if (w & 0x00400000) {
                const u32 v = rd8(c, a);
                wr8(c, a, (u8)rm);
                c.r[(w >> 12) & 15] = v;
            } else {
                u32 v = rd32(c, a);
                const u32 rot = (a & 3) * 8;
                if (rot) v = (v >> rot) | (v << (32 - rot));
                wr32(c, a, rm);
                c.r[(w >> 12) & 15] = v;
            }
            return;
        }
        if ((w & 0x0e000090) == 0x00000090 && (w & 0x60)) return arm_halfword(c, w, pc8);
        if (c.arm9 && ((w & 0x0f900ff0) == 0x01000050 || (w & 0x0f900090) == 0x01000080)) return arm_misc(c, w, pc8);
        if ((w & 0x0fbf0fff) == 0x010f0000) {  // mrs
            c.r[(w >> 12) & 15] = (w & 0x00400000) ? c.spsr : c.cpsr;
            return;
        }
        if ((w & 0x0fb0fff0) == 0x0120f000) goto msr;
        return arm_dp(c, w, pc8);
    case 1:
        if ((w & 0x0fb0f000) == 0x0320f000) goto msr;
        return arm_dp(c, w, pc8);
    case 2:
        return arm_ldst(c, w, pc8);
    case 3:
        if (w & 0x10) return undefined(c, addr, w);
        return arm_ldst(c, w, pc8);
    case 4:
        c.r[15] = addr + 4;
        return arm_ldm(c, w);
    case 5:
        if (w & 0x01000000) c.r[14] = addr + 4;
        c.r[15] = pc8 + ((u32)((s32)(w << 8) >> 6));
        return;
    case 6:
        return;  // coprocessor loads and stores: none on a DS
    case 7:
        if (w & 0x01000000) {
            const u32 n = (w >> 16) & 0xff;
            if (!bios_swi(c, n)) c.r[15] = addr;
            return;
        }
        if (w & 0x10) return arm_cp(c, w);
        return;
    }
    return;
msr: {
    u32 v;
    if (w & 0x02000000) {
        const u32 rot = ((w >> 8) & 15) * 2;
        v = w & 0xff;
        if (rot) v = (v >> rot) | (v << (32 - rot));
    } else {
        v = c.r[w & 15];
    }
    cpu_msr(c, v, ((w >> 16) & 15) | ((w >> 18) & 16));
}
}

// ---------------------------------------------------------------- Thumb
static void thumb_step(Cpu &c, u32 h) {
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
                if (rd == 15) c.r[15] = (pc4 + b) & ~1u;
                else c.r[rd] += b;
                return;
            case 1: sub_flags(c, rd == 15 ? pc4 : c.r[rd], b, 1, true); return;
            case 2:
                if (rd == 15) c.r[15] = b & ~1u;
                else c.r[rd] = b;
                return;
            default:
                if (h & 0x80) {
                    if (!c.arm9) return;
                    c.r[14] = (addr + 2) | 1;
                }
                jump(c, b, true);
                return;
            }
        }
    case 9: c.r[(h >> 8) & 7] = rd32(c, (pc4 & ~2u) + (h & 0xff) * 4); return;
    case 10:
    case 11: {  // load/store with register offset
        const u32 rd = h & 7, a = c.r[(h >> 3) & 7] + c.r[(h >> 6) & 7];
        switch ((h >> 9) & 7) {
        case 0: wr32(c, a, c.r[rd]); return;
        case 1: wr16(c, a, (u16)c.r[rd]); return;
        case 2: wr8(c, a, (u8)c.r[rd]); return;
        case 3: c.r[rd] = (u32)(s32)(s8)rd8(c, a); return;
        case 4: { u32 v = rd32(c, a); const u32 rot = (a & 3) * 8; if (rot) v = (v >> rot) | (v << (32 - rot)); c.r[rd] = v; return; }
        case 5: { u32 v = rd16(c, a); if (!c.arm9 && (a & 1)) v = (v >> 8) | (v << 24); c.r[rd] = v; return; }
        case 6: c.r[rd] = rd8(c, a); return;
        default:
            if (!c.arm9 && (a & 1)) c.r[rd] = (u32)(s32)(s8)rd8(c, a);
            else c.r[rd] = (u32)(s32)(s16)rd16(c, a);
            return;
        }
    }
    case 12: wr32(c, c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 4, c.r[h & 7]); return;
    case 13: { const u32 a = c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 4; u32 v = rd32(c, a); const u32 rot = (a & 3) * 8; if (rot) v = (v >> rot) | (v << (32 - rot)); c.r[h & 7] = v; return; }
    case 14: wr8(c, c.r[(h >> 3) & 7] + ((h >> 6) & 31), (u8)c.r[h & 7]); return;
    case 15: c.r[h & 7] = rd8(c, c.r[(h >> 3) & 7] + ((h >> 6) & 31)); return;
    case 16: wr16(c, c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 2, (u16)c.r[h & 7]); return;
    case 17: c.r[h & 7] = rd16(c, c.r[(h >> 3) & 7] + ((h >> 6) & 31) * 2); return;
    case 18: wr32(c, c.r[13] + (h & 0xff) * 4, c.r[(h >> 8) & 7]); return;
    case 19: c.r[(h >> 8) & 7] = rd32(c, c.r[13] + (h & 0xff) * 4); return;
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
                    if (list >> i & 1) wr32(c, a, c.r[i]), a += 4;
                if (extra) wr32(c, a, c.r[14]);
            } else {
                u32 a = c.r[13];
                for (int i = 0; i < 8; i++)
                    if (list >> i & 1) c.r[i] = rd32(c, a), a += 4;
                if (extra) {
                    const u32 v = rd32(c, a);
                    a += 4;
                    c.r[13] = a;
                    jump(c, v, c.arm9);
                    return;
                }
                c.r[13] = a;
            }
            return;
        }
        if ((h & 0xff00) == 0xbe00) return;  // bkpt
        undefined(c, addr, h);
        return;
    case 24:
    case 25: {  // stmia / ldmia
        const u32 rb = (h >> 8) & 7, list = h & 0xff;
        u32 a = c.r[rb];
        if (!(h & 0x800)) {
            bool first = true;
            const u32 end = a + 4 * __builtin_popcount(list);
            for (int i = 0; i < 8; i++)
                if (list >> i & 1) {
                    wr32(c, a, (i == (int)rb && !first && !c.arm9) ? end : c.r[i]);
                    a += 4;
                    first = false;
                }
            c.r[rb] = a;
        } else {
            for (int i = 0; i < 8; i++)
                if (list >> i & 1) c.r[i] = rd32(c, a), a += 4;
            if (!(list >> rb & 1)) c.r[rb] = a;
            else if (c.arm9 && ((list >> (rb + 1)) || list == (1u << rb))) {
                // ARMv5: the base in the list, the only one or not the last: written back
                c.r[rb] = a;
            }
        }
        return;
    }
    case 26:
    case 27: {
        const u32 cond = (h >> 8) & 15;
        if (cond == 15) {
            if (!bios_swi(c, h & 0xff)) c.r[15] = addr;
            return;
        }
        if (cond == 14) return undefined(c, addr, h);
        if (cond_ok(c.cpsr, cond)) c.r[15] = pc4 + ((u32)(s32)(s8)(h & 0xff) << 1);
        return;
    }
    case 28: c.r[15] = pc4 + ((u32)((s32)(h << 21) >> 20)); return;
    case 29: {  // blx suffix (ARMv5)
        if (!c.arm9) return undefined(c, addr, h);
        const u32 t = (c.r[14] + ((h & 0x7ff) << 1)) & ~3u;
        c.r[14] = (addr + 2) | 1;
        c.cpsr &= ~0x20u;
        c.r[15] = t;
        return;
    }
    case 30: c.r[14] = pc4 + ((u32)((s32)(h << 21) >> 9)); return;
    default: {  // bl suffix
        const u32 t = c.r[14] + ((h & 0x7ff) << 1);
        c.r[14] = (addr + 2) | 1;
        c.r[15] = t & ~1u;
        return;
    }
    }
}

static inline u32 fetch32(Cpu &c, u32 a) {
    const u8 *p = c.ptx[a >> 12];
    if (p) {
        u32 v;
        memcpy(&v, p + (a & 0xfff), 4);
        return v;
    }
    return rd32(c, a);
}
static inline u16 fetch16(Cpu &c, u32 a) {
    const u8 *p = c.ptx[a >> 12];
    if (p) {
        u16 v;
        memcpy(&v, p + (a & 0xfff), 2);
        return v;
    }
    return rd16(c, a);
}

#ifdef DS_HIST
}
#include <map>
namespace ds {
std::map<u32, u64> pc_hist[2];
#endif
#ifndef DS_LIBRARY
u64 sp_hist[0x10000];  // (where the stack was at each call: the PC runner shows it)
#endif
void cpu_step(Cpu &c) {
    c.last_pc = c.r[15];
    if (c.cpsr & 0x20) thumb_step(c, fetch16(c, c.r[15]));
    else arm_step(c, fetch32(c, c.r[15]));
    c.steps++;
}
void cpu_exec_arm(Cpu &c, u32 w) { arm_step(c, w); }
void cpu_exec_thumb(Cpu &c, u32 h) { thumb_step(c, h); }
void cpu_run(Cpu &c) {
#ifdef DS_JIT
    if (c.jc.on) return jit_run(c);
#endif
    if (c.idle) {
        c.cycles += c.budget;
        c.budget = 0;
        return;
    }
    while (c.budget > 0) {
        if (c.halted) {
            if (irq_pending(c)) c.halted = false;
            else {
                c.cycles += c.budget;
                c.budget = 0;
                return;
            }
        }
        if (c.ime && irq_pending(c) && !(c.cpsr & 0x80)) take_irq(c);
        // a run of instructions between interrupt checks
        for (int n = 0; n < 16; n++) {
            const u32 pc = c.r[15];
            c.last_pc = pc;
#ifdef DS_HIST
            pc_hist[c.arm9 ? 0 : 1][pc]++;
#endif
            const bool was_thumb = c.cpsr & 0x20;
            if (was_thumb) thumb_step(c, fetch16(c, pc));
            else arm_step(c, fetch32(c, pc));
            c.steps++;
            if (__builtin_expect(c.trace_calls != nullptr, 0)) {
                // a call: lr now holds the address after it, and the program went elsewhere
                const u32 next = pc + (was_thumb ? 2 : 4);
#ifndef DS_LIBRARY
                if ((c.cpsr & 0x1f) == 0x1f) sp_hist[(c.r[13] >> 12) & 0xffff]++;
#endif
                if (c.r[15] != next && c.r[14] == (next | (was_thumb ? 1u : 0u)))
                    c.trace_calls->push_back(c.r[15] | ((c.cpsr & 0x20) ? 1u : 0u));
            }
            if (c.halted || c.budget <= 0) break;  // (no budget left: a BIOS call that waits, or a DMA, took its time)
            // A short jump back: a loop that came round to the same place with the same registers and wrote nothing will do so
            // again until an interrupt, a DMA or the other processor changes what it reads. It sleeps until an interrupt is raised
            // or the line's next event (hblank or the line's start, under 1600 cycles away), when it looks again.
            if (c.r[15] < pc && pc - c.r[15] <= 32) {
                u32 h = c.cpsr;
                for (int i = 0; i < 15; i++) h = h * 0x9e3779b1u + c.r[i];
                if (c.idle_pc == c.r[15] && c.idle_hash == h && c.idle_writes == c.writes) {
                    c.idle_pc = 0;
                    c.idle = true;
                    c.cycles += c.budget;
                    c.budget = 0;
                    return;
                }
                c.idle_pc = c.r[15], c.idle_hash = h, c.idle_writes = c.writes;
            }
        }
        const s64 cost = c.arm9 ? 16 : 32;
        c.budget -= cost;
        c.cycles += cost;
    }
}

}  // namespace ds
