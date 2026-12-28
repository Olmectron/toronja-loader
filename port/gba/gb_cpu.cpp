// The Game Boy's processor (SM83) an instruction at a time: what the translation (rec_gb.cpp) is checked against, and what runs code in memory.
#include "gb.h"

namespace gbx {

// (d3, db, dd, e3, e4, eb, ec, ed, f4, fc and fd aren't instructions: the processor stops there)
const u8 gb_length[256] = {
    1, 3, 1, 1, 1, 1, 2, 1, 3, 1, 1, 1, 1, 1, 2, 1, 2, 3, 1, 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 1, 2, 1, 2, 3, 1, 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 1, 2, 1,
    2, 3, 1, 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 3, 3, 3, 1, 2, 1, 1, 1, 3, 2, 3, 3, 2, 1, 1, 1, 3, 1, 3, 1, 2, 1, 1, 1, 3, 1, 3, 1, 2, 1, 2, 1, 1, 1, 1, 1, 2, 1, 2, 1, 3, 1, 1, 1, 2, 1,
    2, 1, 1, 1, 1, 1, 2, 1, 2, 1, 3, 1, 1, 1, 2, 1};

namespace {
struct Step {
    Gb &g;
    GbCpu &c;
    explicit Step(Gb &g_) : g(g_), c(g_.s.c) {}

    u32 rd(u32 a) { return c.budget--, gb_rd(g, a & 0xffff); }
    void wr(u32 a, u32 v) { c.budget--, gb_wr(g, a & 0xffff, v & 0xff); }
    u32 fetch() {
        const u32 v = rd(c.pc);
        c.pc = (c.pc + 1) & 0xffff;
        return v;
    }
    u32 fetch16() {
        const u32 l = fetch();
        return l | fetch() << 8;
    }
    u32 get(u32 r) {  // B C D E H L (HL) A
        switch (r) {
        case 0: return c.bc >> 8;
        case 1: return c.bc & 255;
        case 2: return c.de >> 8;
        case 3: return c.de & 255;
        case 4: return c.hl >> 8;
        case 5: return c.hl & 255;
        case 6: return rd(c.hl);
        default: return c.a;
        }
    }
    void put(u32 r, u32 v) {
        v &= 255;
        switch (r) {
        case 0: c.bc = (c.bc & 255) | v << 8; return;
        case 1: c.bc = (c.bc & 0xff00) | v; return;
        case 2: c.de = (c.de & 255) | v << 8; return;
        case 3: c.de = (c.de & 0xff00) | v; return;
        case 4: c.hl = (c.hl & 255) | v << 8; return;
        case 5: c.hl = (c.hl & 0xff00) | v; return;
        case 6: return wr(c.hl, v);
        default: c.a = v; return;
        }
    }
    u32 &pair(u32 r) { return r == 0 ? c.bc : r == 1 ? c.de : r == 2 ? c.hl : c.sp; }
    void push(u32 v) {
        c.budget--;
        c.sp = (c.sp - 1) & 0xffff, wr(c.sp, v >> 8);
        c.sp = (c.sp - 1) & 0xffff, wr(c.sp, v);
    }
    u32 pop() {
        const u32 l = rd(c.sp);
        c.sp = (c.sp + 1) & 0xffff;
        const u32 h = rd(c.sp);
        c.sp = (c.sp + 1) & 0xffff;
        return l | h << 8;
    }
    void alu(u32 op, u32 v) {
        const u32 a = c.a;
        u32 r;
        switch (op) {
        case 0: r = a + v, c.c = r >> 8, c.h = a ^ v ^ r, c.n = 0; break;
        case 1: r = a + v + c.c, c.c = r >> 8, c.h = a ^ v ^ r, c.n = 0; break;
        case 2: case 7: r = a - v, c.c = r >> 31, c.h = a ^ v ^ r, c.n = 1; break;
        case 3: r = a - v - c.c, c.c = r >> 31, c.h = a ^ v ^ r, c.n = 1; break;
        case 4: r = a & v, c.c = 0, c.h = 16, c.n = 0; break;
        case 5: r = a ^ v, c.c = 0, c.h = 0, c.n = 0; break;
        default: r = a | v, c.c = 0, c.h = 0, c.n = 0; break;
        }
        c.z = r & 255;
        if (op != 7) c.a = r & 255;
    }
    bool cond(u32 k) { return k == 0 ? c.z != 0 : k == 1 ? c.z == 0 : k == 2 ? !c.c : c.c; }
    void prefixed() {
        const u32 op = fetch(), r = op & 7, b = op >> 3 & 7;
        u32 v = get(r);
        switch (op >> 6) {
        case 0: {
            u32 o;
            switch (b) {
            case 0: c.c = v >> 7, o = v << 1 | v >> 7; break;
            case 1: c.c = v & 1, o = v >> 1 | v << 7; break;
            case 2: o = v << 1 | c.c, c.c = v >> 7; break;
            case 3: o = v >> 1 | c.c << 7, c.c = v & 1; break;
            case 4: c.c = v >> 7, o = v << 1; break;
            case 5: c.c = v & 1, o = v >> 1 | (v & 128); break;
            case 6: c.c = 0, o = v >> 4 | v << 4; break;
            default: c.c = v & 1, o = v >> 1; break;
            }
            c.z = o & 255, c.n = 0, c.h = 0;
            return put(r, o);
        }
        case 1: c.z = v >> b & 1, c.n = 0, c.h = 16; return;
        case 2: return put(r, v & ~(1u << b));
        default: return put(r, v | 1u << b);
        }
    }
    void run() {
        const u32 op = fetch();
        if (c.halt_bug) c.pc = (c.pc - 1) & 0xffff, c.halt_bug = 0;
        if (op >= 0x40 && op < 0x80) {
            if (op == 0x76) {
                if (!c.ime && (g.s.hram[0x7f] & g.s.io[15] & 31)) c.halt_bug = 1;
                else c.halted = 1, c.leave = 1;
                return;
            }
            return put(op >> 3 & 7, get(op & 7));
        }
        if (op >= 0x80 && op < 0xc0) return alu(op >> 3 & 7, get(op & 7));
        const u32 y = op >> 3 & 7;
        u32 v, r;
        if (op < 0x40) {
            switch (op & 7) {
            case 0:
                if (op == 0) return;
                if (op == 8) {
                    v = fetch16();
                    wr(v, c.sp & 255), wr(v + 1, c.sp >> 8);
                    return;
                }
                if (op == 0x10) {  // stop: the way to the double speed
                    fetch();
                    if (g.cgb && (g.s.io[0x4d] & 1)) {
                        const u64 now = gb_now(g);
                        g.s.io[0x4d] = (g.s.io[0x4d] ^ 0x80) & 0x80;
                        gb_wr_slow(g, 0xff04, 0);
                        g.s.shift = g.s.io[0x4d] & 0x80 ? 2 : 3;
                        c.end = now, c.budget = 0;
                        c.budget -= 2050;
                        g.s.div_at = g.s.tima_at = gb_now(g);
                        gb_resched(g);
                    }
                    return;
                }
                v = fetch();
                if (op == 0x18 || cond(y & 3)) c.pc = (c.pc + (u32)(s32)(s8)v) & 0xffff, c.budget--;
                return;
            case 1:
                if (!(op & 8)) {
                    pair(op >> 4) = fetch16();
                    return;
                }
                v = pair(op >> 4), r = c.hl + v;
                c.n = 0, c.h = (c.hl ^ v ^ r) >> 8, c.c = r >> 16;
                c.hl = r & 0xffff, c.budget--;
                return;
            case 2:
                v = op < 0x10 ? c.bc : op < 0x20 ? c.de : c.hl;
                if (op & 8) c.a = rd(v);
                else wr(v, c.a);
                if (op >= 0x30) c.hl = (c.hl - 1) & 0xffff;
                else if (op >= 0x20) c.hl = (c.hl + 1) & 0xffff;
                return;
            case 3: {
                u32 &p = pair(op >> 4);
                p = (op & 8 ? p - 1 : p + 1) & 0xffff, c.budget--;
                return;
            }
            case 4: v = get(y), r = v + 1, c.n = 0, c.h = v ^ 1 ^ r, c.z = r & 255; return put(y, r);
            case 5: v = get(y), r = v - 1, c.n = 1, c.h = v ^ 1 ^ r, c.z = r & 255; return put(y, r);
            case 6: return put(y, fetch());
            default:
                switch (y) {
                case 0: c.c = c.a >> 7, c.a = (c.a << 1 | c.a >> 7) & 255, c.z = 1, c.n = c.h = 0; return;
                case 1: c.c = c.a & 1, c.a = (c.a >> 1 | c.a << 7) & 255, c.z = 1, c.n = c.h = 0; return;
                case 2: v = c.a << 1 | c.c, c.c = c.a >> 7, c.a = v & 255, c.z = 1, c.n = c.h = 0; return;
                case 3: v = c.a >> 1 | c.c << 7, c.c = c.a & 1, c.a = v, c.z = 1, c.n = c.h = 0; return;
                case 4:  // daa
                    v = c.a, r = 0;
                    if ((c.h & 16) || (!c.n && (v & 15) > 9)) r = 6;
                    if (c.c || (!c.n && v > 0x99)) r |= 0x60, c.c = 1;
                    c.a = (c.n ? v - r : v + r) & 255, c.z = c.a, c.h = 0;
                    return;
                case 5: c.a ^= 255, c.n = 1, c.h = 16; return;
                case 6: c.c = 1, c.n = c.h = 0; return;
                default: c.c ^= 1, c.n = c.h = 0; return;
                }
            }
        }
        switch (op & 7) {
        case 0:
            if (op < 0xe0) {
                c.budget--;
                if (cond(y)) c.pc = pop(), c.budget--;
                return;
            }
            if (op == 0xe0) return v = fetch(), wr(0xff00 | v, c.a);
            if (op == 0xf0) {
                v = fetch(), c.a = rd(0xff00 | v);
                return;
            }
            v = (u32)(s32)(s8)fetch(), r = c.sp + v;
            c.h = c.sp ^ v ^ r, c.c = ((c.sp & 255) + (v & 255)) >> 8, c.n = 0, c.z = 1, c.budget--;
            if (op == 0xe8) c.sp = r & 0xffff, c.budget--;
            else c.hl = r & 0xffff;
            return;
        case 1:
            if (op == 0xc9) c.pc = pop(), c.budget--;
            else if (op == 0xd9) c.pc = pop(), c.budget--, c.ime = 1, c.leave = 1;
            else if (op == 0xe9) c.pc = c.hl;
            else if (op == 0xf9) c.sp = c.hl, c.budget--;
            else if (op == 0xf1) v = pop(), c.a = v >> 8, gb_set_f(c, v);
            else v = pop(), pair((op >> 4) & 3) = v;
            return;
        case 2:
            if (op == 0xe2) return wr(0xff00 | (c.bc & 255), c.a);
            if (op == 0xf2) {
                c.a = rd(0xff00 | (c.bc & 255));
                return;
            }
            v = fetch16();
            if (op == 0xea) return wr(v, c.a);
            if (op == 0xfa) {
                c.a = rd(v);
                return;
            }
            if (cond(y)) c.pc = v, c.budget--;
            return;
        case 3:
            if (op == 0xc3) c.pc = fetch16(), c.budget--;
            else if (op == 0xcb) prefixed();
            else if (op == 0xf3) c.ime = c.ime_soon = 0;
            else if (op == 0xfb) {
                if (!c.ime) c.ime_soon = 1, c.leave = 1;
            } else c.pc = (c.pc - 1) & 0xffff;  // (not an instruction: it stays here)
            return;
        case 4:
            if (op >= 0xe0) {
                c.pc = (c.pc - 1) & 0xffff;
                return;
            }
            v = fetch16();
            if (cond(y)) push(c.pc), c.pc = v;
            return;
        case 5:
            if (op == 0xcd) {
                v = fetch16(), push(c.pc), c.pc = v;
            } else if (op & 8) {
                c.pc = (c.pc - 1) & 0xffff;
            } else {
                push(op == 0xf5 ? c.a << 8 | gb_f(c) : pair((op >> 4) & 3));
            }
            return;
        case 6: return alu(y, fetch());
        default: push(c.pc), c.pc = op & 0x38; return;
        }
    }
};
}  // namespace

void gb_step(Gb &g) { Step(g).run(); }

void gb_take_irq(Gb &g) {
    GbCpu &c = g.s.c;
    c.ime = 0;
    c.budget -= 2;
    Step s(g);
    s.push(c.pc);  // (which may write over IE: the choice is made after it)
    const u32 due = g.s.hram[0x7f] & g.s.io[15] & 31;
    if (!due) {
        c.pc = 0;
        return;
    }
    const int n = __builtin_ctz(due);
    g.s.io[15] &= (u8)~(1 << n);
    c.pc = 0x40 + 8 * n;
}

}  // namespace gbx
