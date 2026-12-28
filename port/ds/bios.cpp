// The BIOS: none of Nintendo's code. The exception vectors are a few instructions of our own (an interrupt saves the registers and
// calls the game's handler, as the BIOS does), and the BIOS's calls (SWI) are done here in C.
#include "dsi.h"

#include <math.h>

#include <algorithm>

namespace ds {

static void put32(u8 *p, u32 off, u32 v) { memcpy(p + off, &v, 4); }

void bios_init(Ds &d) {
    memset(d.bios9, 0, 0x8000);
    memset(d.bios7, 0, 0x4000);
    // vectors: reset, undefined, swi, prefetch abort, data abort, (reserved), irq, fiq. All but irq: a loop where they land.
    for (int v = 0; v < 8; v++) {
        put32(d.bios9, v * 4, 0xeafffffe);
        put32(d.bios7, v * 4, 0xeafffffe);
    }
    // irq (0x18): to 0x20
    put32(d.bios9, 0x18, 0xea000000);
    put32(d.bios7, 0x18, 0xea000000);
    // ARM9: the handler's address is the last word of the DTCM
    static const u32 irq9[] = {
        0xe92d500f,  // stmfd sp!, {r0-r3, r12, lr}
        0xee190f11,  // mrc p15, 0, r0, c9, c1, 0     (the DTCM's base)
        0xe1a00620,  // mov r0, r0, lsr #12
        0xe1a00600,  // mov r0, r0, lsl #12
        0xe2800901,  // add r0, r0, #0x4000
        0xe28fe000,  // add lr, pc, #0                (to the ldmfd)
        0xe510f004,  // ldr pc, [r0, #-4]
        0xe8bd500f,  // ldmfd sp!, {r0-r3, r12, lr}
        0xe25ef004,  // subs pc, lr, #4
    };
    // ARM7: at 0x0380FFFC (read as 0x03FFFFFC)
    static const u32 irq7[] = {
        0xe92d500f,  // stmfd sp!, {r0-r3, r12, lr}
        0xe3a00301,  // mov r0, #0x04000000
        0xe28fe000,  // add lr, pc, #0
        0xe510f004,  // ldr pc, [r0, #-4]
        0xe8bd500f,  // ldmfd sp!, {r0-r3, r12, lr}
        0xe25ef004,  // subs pc, lr, #4
    };
    for (u32 i = 0; i < sizeof irq9 / 4; i++) put32(d.bios9, 0x20 + i * 4, irq9[i]);
    for (u32 i = 0; i < sizeof irq7 / 4; i++) put32(d.bios7, 0x20 + i * 4, irq7[i]);
}

static u32 check_addr(Cpu &c) { return c.arm9 ? c.dtcm_base + 0x3ff8 : 0x0380fff8; }

static u16 crc16(Cpu &c, u16 crc, u32 a, u32 len) {
    for (u32 i = 0; i < len; i++) {
        crc ^= rd8(c, a + i);
        for (int j = 0; j < 8; j++) {
            const bool carry = crc & 1;
            crc >>= 1;
            if (carry) crc ^= 0xa001;
        }
    }
    return crc;
}

// The sum as this program made it until 2026-12-19, wrong. A game that signs its save with it (one of the ten tried) finds the save of
// those days damaged and erases it. So a block that is in the save, with its old sum there and not its right one, gets the old sum; what
// the game writes from then on has the right one. (Only a game's first sums are looked for: it checks its save before it plays.)
static u16 crc16_for_save(Cpu &c, u16 start, u32 a, u32 len) {
    const u16 right = crc16(c, start, a, len);
    const std::vector<u8> &save = c.ds->save;
    if (!c.ds->save_sums || len < 16 || save.size() < 16) return right;
    c.ds->save_sums--;
    static const u16 val[] = {0xc0c1, 0xc181, 0xc301, 0xc601, 0xcc01, 0xd801, 0xf001, 0xa001};
    u16 old = start;
    for (u32 i = 0; i < len; i++) {
        old ^= rd8(c, a + i);
        for (int j = 0; j < 8; j++) {
            const bool carry = old & 1;
            old >>= 1;
            if (carry) old ^= (u16)(val[j] << (7 - j));
        }
    }
    u8 tail[16];
    for (u32 i = 0; i < 16; i++) tail[i] = rd8(c, a + len - 16 + i);
    if (old == right || std::search(save.begin(), save.end(), tail, tail + 16) == save.end()) return right;
    bool has_old = false;
    for (size_t i = 0; i + 1 < save.size(); i += 2) {
        const u16 v = (u16)(save[i] | save[i + 1] << 8);
        if (v == right) return right;
        has_old |= v == old;
    }
    static int told;
    if (has_old && told++ < 4) log("[save] a checksum of an older version of this program taken as good\n");
    return has_old ? old : right;
}

// LZ77 (type 1), into memory a byte (wram) or a halfword (vram) at a time
static void lz77(Cpu &c, u32 src, u32 dst, bool vram) {
    const u32 head = rd32(c, src);
    src += 4;
    u32 left = head >> 8;
    u32 out = dst;
    u16 pending = 0;
    bool half = false;
    auto put = [&](u8 b) {
        if (!vram) {
            wr8(c, out++, b);
            return;
        }
        if (!half) pending = b, half = true;
        else {
            wr16(c, out, (u16)(pending | b << 8));
            out += 2;
            half = false;
        }
    };
    auto get_out = [&](u32 back) -> u8 {
        const u32 pos = out + (half ? 1 : 0) - back;
        if (vram && half && pos == out) return (u8)pending;
        return rd8(c, pos);
    };
    while (left) {
        u8 flags = rd8(c, src++);
        for (int i = 0; i < 8 && left; i++, flags <<= 1) {
            if (flags & 0x80) {
                const u8 b1 = rd8(c, src++), b2 = rd8(c, src++);
                u32 len = (b1 >> 4) + 3;
                const u32 back = (((b1 & 15) << 8) | b2) + 1;
                while (len-- && left) {
                    put(get_out(back));
                    left--;
                }
            } else {
                put(rd8(c, src++));
                left--;
            }
        }
    }
}

static void rl(Cpu &c, u32 src, u32 dst, bool vram) {
    const u32 head = rd32(c, src);
    src += 4;
    u32 left = head >> 8, out = dst;
    u16 pending = 0;
    bool half = false;
    auto put = [&](u8 b) {
        if (!vram) {
            wr8(c, out++, b);
            return;
        }
        if (!half) pending = b, half = true;
        else wr16(c, out, (u16)(pending | b << 8)), out += 2, half = false;
    };
    while (left) {
        const u8 f = rd8(c, src++);
        if (f & 0x80) {
            u32 n = (f & 0x7f) + 3;
            const u8 b = rd8(c, src++);
            while (n-- && left) put(b), left--;
        } else {
            u32 n = (f & 0x7f) + 1;
            while (n-- && left) put(rd8(c, src++)), left--;
        }
    }
}

static void huff(Cpu &c, u32 src, u32 dst) {
    const u32 head = rd32(c, src);
    const u32 bits = head & 15;
    u32 left = head >> 8;
    const u32 tree = src + 4;
    const u32 tree_size = (rd8(c, tree) + 1) * 2;
    u32 data = tree + tree_size;
    u32 node = tree + 1, out_word = 0, out_bits = 0;
    while (left) {
        u32 w = rd32(c, data);
        data += 4;
        for (int i = 0; i < 32 && left; i++, w <<= 1) {
            const u8 n = rd8(c, node);
            const bool right = w >> 31;
            const u32 next = (node & ~1u) + (n & 0x3f) * 2 + 2 + right;
            const bool leaf = right ? (n & 0x40) : (n & 0x80);
            if (leaf) {
                out_word |= (u32)rd8(c, next) << out_bits;
                out_bits += bits;
                node = tree + 1;
                if (out_bits == 32) {
                    wr32(c, dst, out_word);
                    dst += 4;
                    out_word = out_bits = 0;
                    left = left >= 4 ? left - 4 : 0;
                }
            } else {
                node = next;
            }
        }
    }
}

static void bitunpack(Cpu &c, u32 src, u32 dst, u32 info) {
    const u16 len = rd16(c, info);
    const u8 sw = rd8(c, info + 2), dw = rd8(c, info + 3);
    const u32 offs = rd32(c, info + 4);
    const bool zero_too = offs >> 31;
    const u32 add = offs & 0x7fffffff;
    u32 out = 0, ob = 0;
    for (u32 i = 0; i < len; i++) {
        const u8 b = rd8(c, src + i);
        for (u32 k = 0; k < 8; k += sw) {
            u32 v = (b >> k) & ((1u << sw) - 1);
            if (v || zero_too) v += add;
            out |= v << ob;
            ob += dw;
            if (ob >= 32) {
                wr32(c, dst, out);
                dst += 4;
                out = ob = 0;
            }
        }
    }
}

// The ARM7's sound tables, from what they are rather than copied: a quarter sine, the pitch ratios of 768 steps an octave, and
// the volume of each 0.1 dB from -72.3 dB to 0 for a channel's 0-127 (with its divider taking over below -6, -12 and -24 dB:
// the sound driver picks 1, 2, 4 or 16 by the same steps)
static u32 sine_table(u32 i) { return (u32)(s32)lround(sin((i & 63) * 3.14159265358979323846 / 128.0) * 32768.0); }
static u32 pitch_table(u32 i) { return (u32)lround((pow(2.0, (i % 768) / 768.0) - 1.0) * 65536.0) & 0xffff; }
static u32 volume_table(u32 i) {
    if (i > 723) i = 723;
    const int db = (int)i - 723;  // (tenths of a decibel)
    const double boost = db < -240 ? 16.0 : db < -120 ? 4.0 : db < -60 ? 2.0 : 1.0;
    return (u32)std::clamp((int)lround(127.0 * boost * pow(10.0, db / 200.0)), 0, 127);
}

bool bios_swi(Cpu &c, u32 n) {
    u32 *r = c.r;
    switch (n) {
    case 0x03: {  // WaitByLoop
        const s64 loops = (s32)r[0];
        if (loops > 0) c.budget -= loops * 4;
        r[0] = 0;
        return true;
    }
    case 0x04:
    case 0x05: {  // IntrWait, VBlankIntrWait
        if (n == 5) r[0] = 1, r[1] = 1;
        const u32 ca = check_addr(c);
        const bool more = c.ds->dsi && !c.arm9;  // (a DSi's ARM7: the new interrupts too, in r2)
        constexpr u32 ca2 = 0x0380ffc0;
        if (n == 5 && more) r[2] = 0;
        if (!c.intrwait) {
            c.intrwait = true;
            c.ime = 1;
            if (r[0]) wr32(c, ca, rd32(c, ca) & ~r[1]);
            if (r[0] && more) wr32(c, ca2, rd32(c, ca2) & ~r[2]);
        }
        const u32 chk = rd32(c, ca), chk2 = more ? rd32(c, ca2) : 0;
        if ((chk & r[1]) || (chk2 & r[2])) {
            wr32(c, ca, chk & ~r[1]);
            if (more) wr32(c, ca2, chk2 & ~r[2]);
            c.intrwait = false;
            return true;
        }
        c.halted = true;
        return false;
    }
    case 0x06: c.halted = true; return true;  // Halt
    case 0x07: c.halted = true; return true;  // Sleep (ARM7): as a halt
    case 0x08: return true;                   // SoundBias
    case 0x09: {  // Div
        const s32 a = (s32)r[0], b = (s32)r[1];
        if (b == 0) {
            r[0] = a < 0 ? (u32)-1 : 1, r[1] = (u32)a, r[3] = 1;
            return true;
        }
        if (a == INT32_MIN && b == -1) {
            r[0] = (u32)INT32_MIN, r[1] = 0, r[3] = (u32)INT32_MIN;
            return true;
        }
        const s32 q = a / b;
        r[1] = (u32)(a % b);
        r[0] = (u32)q;
        r[3] = (u32)(q < 0 ? -q : q);
        return true;
    }
    case 0x0b: {  // CpuSet
        u32 s = r[0], t = r[1];
        const u32 ctl = r[2], cnt = ctl & 0x1fffff;
        const bool fill = (ctl >> 24) & 1, word = (ctl >> 26) & 1;
        if (word) {
            s &= ~3u, t &= ~3u;
            const u32 v = rd32(c, s);
            for (u32 i = 0; i < cnt; i++) wr32(c, t + i * 4, fill ? v : rd32(c, s + i * 4));
        } else {
            s &= ~1u, t &= ~1u;
            const u16 v = rd16(c, s);
            for (u32 i = 0; i < cnt; i++) wr16(c, t + i * 2, fill ? v : rd16(c, s + i * 2));
        }
        c.budget -= cnt;
        return true;
    }
    case 0x0c: {  // CpuFastSet
        const u32 s = r[0] & ~3u, t = r[1] & ~3u, ctl = r[2];
        const u32 cnt = ((ctl & 0x1fffff) + 7) & ~7u;
        const bool fill = (ctl >> 24) & 1;
        const u32 v = rd32(c, s);
        for (u32 i = 0; i < cnt; i++) wr32(c, t + i * 4, fill ? v : rd32(c, s + i * 4));
        c.budget -= cnt / 2;
        return true;
    }
    case 0x0d: {  // Sqrt
        u32 v = r[0], res = 0, bit = 1u << 30;
        while (bit > v) bit >>= 2;
        while (bit) {
            if (v >= res + bit) v -= res + bit, res = (res >> 1) + bit;
            else res >>= 1;
            bit >>= 2;
        }
        r[0] = res;
        return true;
    }
    case 0x0e: r[0] = crc16_for_save(c, (u16)r[0], r[1], r[2]); return true;  // GetCRC16
    case 0x0f: r[0] = 0; return true;                                // IsDebugger
    case 0x10: bitunpack(c, r[0], r[1], r[2]); return true;
    case 0x11: lz77(c, r[0], r[1], false); return true;
    case 0x12: lz77(c, r[0], r[1], true); return true;
    case 0x13: huff(c, r[0], r[1]); return true;
    case 0x14: rl(c, r[0], r[1], false); return true;
    case 0x15: rl(c, r[0], r[1], true); return true;
    case 0x16:
    case 0x17:
    case 0x18: {  // Diff8bitUnFilterWram / Vram, Diff16bitUnFilter
        const u32 head = rd32(c, r[0]);
        u32 s = r[0] + 4, t = r[1];
        const u32 len = head >> 8;
        if (n == 0x18) {
            u16 acc = 0;
            for (u32 i = 0; i < len; i += 2) acc += rd16(c, s + i), wr16(c, t + i, acc);
        } else {
            u8 acc = 0;
            for (u32 i = 0; i < len; i++) acc += rd8(c, s + i), wr8(c, t + i, acc);
        }
        return true;
    }
    case 0x1a: r[0] = sine_table(r[0]); return true;    // GetSineTable
    case 0x1b:  // GetPitchTable (a DSi's looks in the wrong table, and games ask for a place 0x46a before it)
        r[0] = pitch_table(c.ds->dsi && r[0] > 767 ? r[0] + 0x46a : r[0]);
        return true;
    case 0x1c: r[0] = volume_table(r[0]); return true;  // GetVolumeTable
    case 0x1f:  // CustomHalt (ARM7)
        c.halted = true;
        return true;
    }
    if (c.ds->dsi && dsi_swi(c, n)) return true;
    static int told;
    if (told++ < 20) log("[bios] ARM%d: SWI %02x not done (pc %08x)\n", c.arm9 ? 9 : 7, n, c.last_pc);
    return true;
}

}  // namespace ds
