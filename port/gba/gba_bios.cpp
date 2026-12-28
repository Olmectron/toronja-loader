// The BIOS: none of Nintendo's code. An interrupt's entry is six instructions of our own; the calls games make (SWI) are done here in C,
// each at about what it costs there.
#include "gba_exact.h"
#include "cable.h"

#include <math.h>

#include <algorithm>

namespace gbx {

constexpr u32 k_wait = 0x1f0;

void bios_init(Gba &g) {
    memset(g.bios, 0, sizeof g.bios);
    for (u32 v = 0; v < 8; v++) st<u32>(g.bios + v * 4, 0xeafffffe);  // (where nothing should land: it stays there)
    st<u32>(g.bios, 0xef000000);         // reset: swi 0
    static const u32 irq[] = {
        0xe92d500f,  // 18: stmfd sp!, {r0-r3, r12, lr}
        0xe3a00301,  // 1c: mov r0, #0x04000000
        0xe28fe000,  // 20: add lr, pc, #0
        0xe510f004,  // 24: ldr pc, [r0, #-4]          (the game's handler)
        0xe8bd500f,  // 28: ldmfd sp!, {r0-r3, r12, lr}
        0xe25ef004,  // 2c: subs pc, lr, #4
    };
    memcpy(g.bios + 0x18, irq, sizeof irq);
    st<u32>(g.bios + k_wait, 0xef7f0000);  // swi 0x7f: the rest of a long function's time (bios_swi)
    g.s.bios_latch = 0xe129f000;
}

namespace {
// an access of the BIOS's: each alone, not after the last (the exact way asks)
template <bool X> void alone(Gba &g) {
    if constexpr (X) g.x.data_seq = false;
}
template <bool X> u32 get8(Gba &g, u32 a) { return alone<X>(g), rd8<X>(g, a); }
template <bool X> u32 get16(Gba &g, u32 a) { return alone<X>(g), rd16<X>(g, a); }
template <bool X> u32 get32(Gba &g, u32 a) { return alone<X>(g), rd32<X>(g, a); }
template <bool X> void put8(Gba &g, u32 a, u32 v) { alone<X>(g), wr8<X>(g, a, v); }
template <bool X> void put16(Gba &g, u32 a, u32 v) { alone<X>(g), wr16<X>(g, a, v); }
template <bool X> void put32(Gba &g, u32 a, u32 v) { alone<X>(g), wr32<X>(g, a, v); }

template <bool X> struct Out {  // bytes to memory; video memory takes them two at a time
    Gba &g;
    u32 at;
    bool wide;
    u32 held = 0;
    void put(u8 b) {
        if (!wide) put8<X>(g, at, b);
        else if (at & 1) put16<X>(g, at - 1, held | b << 8);
        else held = b;
        at++;
    }
    u8 back(u32 n) {
        const u32 a = at - n;
        if (wide && (at & 1) && a == at - 1) return (u8)held;
        return (u8)get8<X>(g, a);
    }
};

template <bool X> void lz77(Gba &g, u32 src, u32 dst, bool vram) {
    u32 left = get32<X>(g, src) >> 8;
    src += 4;
    Out<X> o{g, dst, vram};
    while (left) {
        u32 flags = get8<X>(g, src++);
        for (int i = 0; i < 8 && left; i++, flags <<= 1) {
            if (flags & 0x80) {
                const u32 a = get8<X>(g, src++), b = get8<X>(g, src++);
                const u32 back = ((a & 15) << 8 | b) + 1;
                for (u32 n = (a >> 4) + 3; n && left; n--, left--) o.put(o.back(back));
                g.s.c.budget -= 20;
            } else {
                o.put((u8)get8<X>(g, src++));
                left--;
            }
            g.s.c.budget -= 10;
        }
    }
}
template <bool X> void runs(Gba &g, u32 src, u32 dst, bool vram) {
    u32 left = get32<X>(g, src) >> 8;
    src += 4;
    Out<X> o{g, dst, vram};
    while (left) {
        const u32 f = get8<X>(g, src++);
        if (f & 0x80) {
            const u8 b = (u8)get8<X>(g, src++);
            for (u32 n = (f & 127) + 3; n && left; n--, left--) o.put(b);
        } else {
            for (u32 n = f + 1; n && left; n--, left--) o.put((u8)get8<X>(g, src++));
        }
        g.s.c.budget -= 20;
    }
}
template <bool X> void huffman(Gba &g, u32 src, u32 dst) {
    const u32 head = get32<X>(g, src), bits = head & 15;
    if (bits != 4 && bits != 8 && bits != 2 && bits != 1) return;
    s32 left = (s32)(head >> 8);
    const u32 root = src + 5;
    u32 data = src + 4 + (get8<X>(g, src + 4) + 1) * 2, node = root, word = 0, n = 0;
    while (left > 0) {
        u32 w = get32<X>(g, data);
        data += 4;
        for (int i = 0; i < 32 && left > 0; i++, w <<= 1) {
            const u32 e = get8<X>(g, node), right = w >> 31;
            node = (node & ~1u) + (e & 63) * 2 + 2 + right;
            g.s.c.budget -= 8;
            if (!(e >> (right ? 6 : 7) & 1)) continue;
            word |= get8<X>(g, node) << n;
            node = root;
            if ((n += bits) < 32) continue;
            put32<X>(g, dst, word);
            dst += 4, left -= 4, word = n = 0;
        }
    }
}
template <bool X> void unpack(Gba &g, u32 src, u32 dst, u32 info) {
    const u32 len = get16<X>(g, info), from = get8<X>(g, info + 2), to = get8<X>(g, info + 3), add = get32<X>(g, info + 4);
    if (!from || from > 8 || !to || to > 32) return;
    u32 out = 0, n = 0;
    for (u32 i = 0; i < len; i++) {
        const u32 b = get8<X>(g, src + i);
        for (u32 k = 0; k < 8; k += from) {
            u32 v = b >> k & ((1u << from) - 1);
            if (v || add >> 31) v += add & 0x7fffffff;
            out |= v << n;
            g.s.c.budget -= 6;
            if ((n += to) < 32) continue;
            put32<X>(g, dst, out);
            dst += 4, out = n = 0;
        }
    }
}
template <bool X> void differences(Gba &g, u32 src, u32 dst, bool wide, bool vram) {
    const u32 len = get32<X>(g, src) >> 8;
    src += 4;
    if (wide) {
        u32 v = 0;
        for (u32 i = 0; i < len; i += 2) v += get16<X>(g, src + i), put16<X>(g, dst + i, v & 0xffff), g.s.c.budget -= 6;
        return;
    }
    Out<X> o{g, dst, vram};
    u32 v = 0;
    for (u32 i = 0; i < len; i++) v += get8<X>(g, src + i), o.put((u8)v), g.s.c.budget -= 6;
}

s32 sine(u32 a) { return (s32)lround(sin((a >> 8 & 255) * 3.14159265358979323846 / 128) * 16384); }  // (14 bits of fraction)

// the angle of a tangent (14 bits of fraction), by the polynomial the console's documents give
u32 arctan(s32 i, u32 *r1, u32 *r3) {
    const s32 a = -((i * i) >> 14);
    static const s32 k[] = {0x390, 0x91c, 0xfb6, 0x16aa, 0x2081, 0x3651, 0xa2f9};
    s32 b = ((0xa9 * a) >> 14) + k[0];
    for (int n = 1; n < 7; n++) b = ((b * a) >> 14) + k[n];
    if (r1) *r1 = (u32)a;
    if (r3) *r3 = (u32)b;
    return (u32)((i * b) >> 16);
}
u32 arctan2(s32 x, s32 y) {
    if (!y) return x < 0 ? 0x8000 : 0;
    if (!x) return y < 0 ? 0xc000 : 0x4000;
    auto tan_of = [](s32 a, s32 b) { return (s32)(((s64)a << 14) / b); };
    const s32 ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (y >= 0) {
        if (x >= 0 && ax >= ay) return arctan(tan_of(y, x), nullptr, nullptr);
        if (x < 0 && ax >= ay) return arctan(tan_of(y, x), nullptr, nullptr) + 0x8000;
        return 0x4000 - arctan(tan_of(x, y), nullptr, nullptr);
    }
    if (x <= 0 && ax > ay) return arctan(tan_of(y, x), nullptr, nullptr) + 0x8000;
    if (x > 0 && ax >= ay) return (arctan(tan_of(y, x), nullptr, nullptr) + 0x10000) & 0xffff;
    return 0xc000 - arctan(tan_of(x, y), nullptr, nullptr);
}

// (a bit of the result at a time)
s32 div_cycles(u32 a, u32 b) {
    if (a >> 31) a = -a;
    if (b >> 31) b = -b;
    return 11 + 13 * std::max(1, __builtin_clz(b | 1) - __builtin_clz(a | 1));
}
void divide(ArmCpu &c, s32 a, s32 b) {
    if (!b) {
        c.r[0] = a < 0 ? ~0u : 1, c.r[1] = (u32)a, c.r[3] = 1;
        return;
    }
    const s64 q = (s64)a / b;
    c.r[0] = (u32)q, c.r[1] = (u32)((s64)a % b), c.r[3] = (u32)(q < 0 ? -q : q);
}

template <bool X> void clear_ram(Gba &g, u32 f) {
    GbaState &s = g.s;
    if (f & 1) memset(s.ewram, 0, sizeof s.ewram);
    if (f & 2) memset(s.iwram, 0, sizeof s.iwram - 0x200);
    if (f & 3) rec_gba_forget(g);
    if (f & 4) memset(s.pal, 0, sizeof s.pal);
    if (f & 8) memset(s.vram, 0, sizeof s.vram);
    if (f & 16) memset(s.oam, 0, sizeof s.oam);
    if (f & 64)
        for (u32 a = 0x04000060; a < 0x040000a8; a += 2) put16<X>(g, a, a == 0x04000082 ? 0x880e : a == 0x04000088 ? 0x200 : 0);
    if (f & 128) {
        for (u32 a = 0x04000000; a < 0x04000060; a += 2) put16<X>(g, a, a == 0x04000000 ? 0x80 : a == 0x04000020 || a == 0x04000026 || a == 0x04000030 || a == 0x04000036 ? 0x100 : 0);
        for (u32 a = 0x040000b0; a < 0x04000110; a += 2) put16<X>(g, a, 0);
        put16<X>(g, 0x04000200, 0), put16<X>(g, 0x04000202, 0xffff), put16<X>(g, 0x04000208, 0);
    }
}
}  // namespace

template <bool X> static bool bios_do(Gba &g, u32 n) {
    ArmCpu &c = g.s.c;
    u32 *r = c.r;
    if constexpr (X) {  // (reckoned from what a handler must do: save six registers, read the call's number beside the instruction, and back)
        c.budget -= 47, get8<X>(g, r[15] - 2);
        g.x.flush = true;
    } else {
        c.budget -= 40;  // (in and out)
    }
    g.s.bios_latch = 0xe3a02004;
    // (the copies and the unpacking refuse to read the BIOS itself, or an address that is nothing's)
    if (((n >= 0x10 && n <= 0x18) || n == 0x0b || n == 0x0c) && !(r[0] & 0x0e000000)) return true;
    switch (n) {
    case 0x26:  // HardReset: as turned on again. (A GameCube's program does it when nobody asks for it any more, to be sent again)
        clear_ram<X>(g, 0xff);
        memset(g.s.iwram, 0, sizeof g.s.iwram), memset(g.s.io + 0x120, 0, 0x40);
        g.s.serial_at = 0, g.s.iflag = 0, c.intrwait = 0;
        [[fallthrough]];
    case 0x00: {  // SoftReset
        const u8 to_ram = g.s.iwram[0x7ffa];
        memset(g.s.iwram + 0x7e00, 0, 0x200);
        rec_gba_forget(g);
        arm_set_mode(c, M_SYS);
        c.cpsr = M_SYS;
        for (int i = 0; i < 15; i++) r[i] = 0;
        r[13] = 0x03007f00;
        c.bank13[2] = 0x03007fa0, c.bank13[3] = 0x03007fe0;
        c.bank14[2] = c.bank14[3] = c.bankspsr[2] = c.bankspsr[3] = 0;
        r[15] = to_ram ? 0x02000000 : 0x08000000;
        g.s.bios_waits = 0;
        if (n == 0x26) {
            st<u16>(g.s.io + 0x134, 0x8000), g.s.io[0x300] = 1;
            log("[bios] the machine starts again\n");
            const s64 left = c.budget;
            if (g.rom_size == 1024) gba_wait_for_program(g);  // (no cartridge)
            c.budget = left, c.leave = 1;
        }
        return true;
    }
    case 0x01: clear_ram<X>(g, r[0]); return true;  // RegisterRamReset
    case 0x02:                                   // Halt, Stop
    case 0x03: c.halted = 1, c.leave = 1; return true;
    case 0x04:
    case 0x05: {  // IntrWait, VBlankIntrWait
        if (n == 5) r[0] = 1, r[1] = 1;
        u8 *flags = g.s.iwram + 0x7ff8;  // (the game's handler puts there what came)
        u16 f = ld<u16>(flags);
        if (!c.intrwait) {
            c.intrwait = 1;
            g.s.ime = 1, c.leave = 1;
            if (r[0]) st<u16>(flags, f &= (u16)~r[1]);
        }
        if (f & r[1]) {
            st<u16>(flags, (u16)(f & ~r[1]));
            c.intrwait = 0;
            return true;
        }
        c.halted = 1, c.leave = 1;
        return false;
    }
    case 0x06: c.budget -= X ? div_cycles(r[0], r[1]) : 60, divide(c, (s32)r[0], (s32)r[1]); return true;
    case 0x07: c.budget -= X ? div_cycles(r[1], r[0]) + 3 : 63, divide(c, (s32)r[1], (s32)r[0]); return true;
    case 0x08: {  // Sqrt
        u32 v = r[0], res = 0, bit = 1u << 30;
        while (bit > v) bit >>= 2;
        for (; bit; bit >>= 2) {
            if (v >= res + bit) v -= res + bit, res = (res >> 1) + bit;
            else res >>= 1;
        }
        r[0] = res, c.budget -= 100;
        return true;
    }
    case 0x09: r[0] = (u32)(s32)(s16)arctan((s16)r[0], &r[1], &r[3]), c.budget -= 40; return true;
    case 0x0a: r[0] = arctan2((s16)r[0], (s16)r[1]) & 0xffff, r[3] = 0x170, c.budget -= 100; return true;
    case 0x0b: {  // CpuSet
        const u32 count = r[2] & 0x1fffff, size = r[2] >> 26 & 1 ? 4 : 2;
        u32 s = r[0] & ~(size - 1), d = r[1] & ~(size - 1);
        const bool fill = r[2] >> 24 & 1;
        if (s < 0x02000000) return true;  // (not out of the BIOS)
        u32 v = size == 4 ? get32<X>(g, s) : get16<X>(g, s);
        for (u32 i = 0; i < count; i++, d += size) {
            if (!fill && i) v = size == 4 ? get32<X>(g, s + i * 4) : get16<X>(g, s + i * 2);
            if (size == 4) put32<X>(g, d, v);
            else put16<X>(g, d, v);
            c.budget -= !X ? (fill ? 4 : 7) : size == 4 ? (fill ? 5 : 7) : (fill ? 6 : 8);
        }
        return true;
    }
    case 0x0c: {  // CpuFastSet
        const u32 count = ((r[2] & 0x1fffff) + 7) & ~7u;
        u32 s = r[0] & ~3u, d = r[1] & ~3u;
        const bool fill = r[2] >> 24 & 1;
        if (s < 0x02000000) return true;
        u32 v = get32<X>(g, s);
        for (u32 i = 0; i < count; i++) {
            if (!(i & 7)) alone<X>(g);  // (eight words at a time)
            if (!fill && i) v = rd32<X>(g, s + i * 4);
            wr32<X>(g, d + i * 4, v);
        }
        c.budget -= X ? count / 8 * 7 : count;
        return true;
    }
    case 0x0d: r[0] = 0xbaae187f, r[1] = 1, r[3] = 0x4000; return true;  // GetBiosChecksum
    case 0x0e:                                                          // BgAffineSet
        for (u32 i = 0; i < r[2]; i++) {
            const u32 s = r[0] + i * 20, d = r[1] + i * 16;
            const s32 cx = (s32)get32<X>(g, s), cy = (s32)get32<X>(g, s + 4);
            const s32 dx = (s16)get16<X>(g, s + 8), dy = (s16)get16<X>(g, s + 10);
            const s32 sx = (s16)get16<X>(g, s + 12), sy = (s16)get16<X>(g, s + 14);
            const u32 a = get16<X>(g, s + 16);
            const s32 co = sine(a + 0x4000), si = sine(a);
            const s32 pa = sx * co >> 14, pb = -(sx * si >> 14), pc = sy * si >> 14, pd = sy * co >> 14;
            put16<X>(g, d, pa & 0xffff), put16<X>(g, d + 2, pb & 0xffff), put16<X>(g, d + 4, pc & 0xffff), put16<X>(g, d + 6, pd & 0xffff);
            put32<X>(g, d + 8, (u32)(cx - pa * dx - pb * dy)), put32<X>(g, d + 12, (u32)(cy - pc * dx - pd * dy));
            c.budget -= 60;
        }
        return true;
    case 0x0f:  // ObjAffineSet
        for (u32 i = 0; i < r[2]; i++) {
            const u32 s = r[0] + i * 8, d = r[1] + i * 4 * r[3];
            const s32 sx = (s16)get16<X>(g, s), sy = (s16)get16<X>(g, s + 2);
            const u32 a = get16<X>(g, s + 4);
            const s32 co = sine(a + 0x4000), si = sine(a);
            put16<X>(g, d, (sx * co >> 14) & 0xffff), put16<X>(g, d + r[3], -(sx * si >> 14) & 0xffff);
            put16<X>(g, d + r[3] * 2, (sy * si >> 14) & 0xffff), put16<X>(g, d + r[3] * 3, (sy * co >> 14) & 0xffff);
            c.budget -= 40;
        }
        return true;
    case 0x10: unpack<X>(g, r[0], r[1], r[2]); return true;
    case 0x11: lz77<X>(g, r[0], r[1], false); return true;
    case 0x12: lz77<X>(g, r[0], r[1], true); return true;
    case 0x13: huffman<X>(g, r[0], r[1]); return true;
    case 0x14: runs<X>(g, r[0], r[1], false); return true;
    case 0x15: runs<X>(g, r[0], r[1], true); return true;
    case 0x16: differences<X>(g, r[0], r[1], false, false); return true;
    case 0x17: differences<X>(g, r[0], r[1], false, true); return true;
    case 0x18: differences<X>(g, r[0], r[1], true, false); return true;
    case 0x19: st<u16>(g.s.io + 0x88, (u16)((ld<u16>(g.s.io + 0x88) & 0xfc00) | (r[0] ? 0x200 : 0))); return true;  // SoundBias
    case 0x1f: {  // MidiKey2Freq
        const u32 f = get32<X>(g, r[0] + 4);
        r[0] = (u32)(f / pow(2.0, (180.0 - (r[1] & 255) - (r[2] & 255) / 256.0) / 12.0));
        return true;
    }
    case 0x25: r[0] = multi_boot(g, r[0], r[1]); return true;
    }
    static int told;
    if (told++ < 20) log("[bios] call %02x not done (from %08x)\n", n, r[15]);
    return true;
}

// What a function does it does at once, but its time may be long (unpacking: some frames), and interrupts come within it, as on the console:
// the processor waits at an address of the BIOS's, from where they are taken and come back to
template <bool X> bool bios_swi(Gba &g, u32 n) {
    ArmCpu &c = g.s.c;
    if (X) return bios_do<X>(g, n);  // (there the time goes by with each access)
    if (n == 0x7f && c.r[15] == k_wait + 4 && g.s.bios_waits) {
        auto &w = g.s.bios_wait[g.s.bios_waits - 1];
        // (this instruction's own time is part of it: however many times it's done, as many as the machine is stopped within, all takes the same)
        const s64 own = g.cost[0][0][arm_cost_class(0xef7f0000)], left = w.left - own, some = std::min(left, std::max<s64>(c.budget, 0));
        c.budget -= some, w.left = (u32)std::max<s64>(left - some, 0);
        if (w.left) return c.leave = 1, false;
        g.s.bios_waits--;
        c.r[15] = w.ret & ~1u;
        if (w.ret & 1) c.cpsr |= 0x20;
        return true;
    }
    const s64 was = c.budget;
    if (!bios_do<X>(g, n)) return false;
    const s64 cost = was - c.budget;
    if (cost < 600 || !n || n == 0x26) return true;
    if (g.s.bios_waits == 4) memmove(&g.s.bios_wait[0], &g.s.bios_wait[1], sizeof g.s.bios_wait[0] * 3), g.s.bios_waits--;  // (one never gone back to)
    g.s.bios_wait[g.s.bios_waits++] = {c.r[15] | (c.cpsr >> 5 & 1), (u32)(cost - 40)};
    c.budget = was - 40;
    c.cpsr &= ~0x20u, c.r[15] = k_wait, c.leave = 1;
    return true;
}

template bool bios_swi<false>(Gba &g, u32 n);
template bool bios_swi<true>(Gba &g, u32 n);

}  // namespace gbx
