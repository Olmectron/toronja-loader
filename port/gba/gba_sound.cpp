// The Advance's sound: the Game Boy's four channels (psg.cpp) and two of samples, fed by DMA as timers ask.
#include "gba.h"

namespace gbx {

// A level of 1 here is a quarter of a step of the console's 10 bit output, which clips as it does there.
static u32 psg_reg(u32 a) {  // 0x60 to 0x9f: which of the Game Boy's (0xff: none)
    static const u8 map[0x30] = {0,    0xff, 1,    2,    3,    4,    0xff, 0xff, 6,    7,    0xff, 0xff, 8,    9,    0xff, 0xff,
                                 0xa,  0xff, 0xb,  0xc,  0xd,  0xe,  0xff, 0xff, 0x10, 0x11, 0xff, 0xff, 0x12, 0x13, 0xff, 0xff,
                                 0x14, 0x15, 0xff, 0xff, 0x16, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    return a >= 0x90 ? a - 0x90 + 0x20 : map[a - 0x60];
}

static void sample_out(Gba &g, int f, u64 at) {
    GbaState &s = g.s;
    const u16 h = ld<u16>(s.io + 0x82);
    const s32 v = s.fifo_level[f] * (h >> (2 + f) & 1 ? 16 : 8);
    for (int side = 0; side < 2; side++) {
        const bool here = (s.io[0x84] & 0x80) && (h >> ((side ? 8 : 9) + 4 * f) & 1);
        const s32 o = here ? v : 0;
        if (o != s.fifo_out[f][side]) g.blip.add(side, at, o - s.fifo_out[f][side]), s.fifo_out[f][side] = o;
    }
}

void sound_reset(Gba &g) {
    const u64 now = gba_now(g);
    g.s.psg.reset(true, true, 2, now);
    g.s.psg.power = false;
    g.blip.reset(16777216.0, now);
}

static void psg_scale(Gba &g) {
    static const s32 k[4] = {1, 2, 4, 4};
    g.s.psg.scale = k[g.s.io[0x82] & 3];
    g.s.psg.mix(g.blip);
}

static void byte_write(Gba &g, u32 a, u8 v) {
    const u32 r = a < 0xa0 ? psg_reg(a) : 0xff;
    if (r == 0xff) return;
    if (r == 0x16) g.s.io[0x84] = (g.s.io[0x84] & 0x7f) | (v & 0x80);
    g.s.psg.write(r, v, g.blip);
}

void sound_write(Gba &g, u32 a, u16 v) {
    GbaState &s = g.s;
    const u64 now = gba_now(g);
    s.psg.run(now, g.blip);
    const bool one = a & 0x10000;
    a &= 0xffff;
    if (a >= 0xa0) {  // the samples
        if (one) return;
        const int f = a >> 2 & 1;
        if (s.fifo_n[f] > 30) return;
        for (int i = 0; i < 2; i++) s.fifo[f][(s.fifo_head[f] + s.fifo_n[f]++) & 31] = (s8)(v >> (8 * i));
        return;
    }
    if ((a & ~1u) == 0x82) {
        u16 h = v;
        if (one) h = a & 1 ? s.io[0x82] | v << 8 : (s.io[0x83] << 8 & 0x7700) | v;
        for (int f = 0; f < 2; f++)
            if (h >> (11 + 4 * f) & 1) s.fifo_n[f] = s.fifo_head[f] = 0;
        st<u16>(s.io + 0x82, h & 0x770f);
        psg_scale(g);
        for (int f = 0; f < 2; f++) sample_out(g, f, now);
        return gba_resched(g);
    }
    if ((a & ~1u) == 0x88) {
        if (one) s.io[a] = (u8)v;
        else st<u16>(s.io + 0x88, v & 0xc3fe);
        return;
    }
    if (one) byte_write(g, a, (u8)v);
    else byte_write(g, a, (u8)v), byte_write(g, a + 1, (u8)(v >> 8));
    if ((a & ~1u) == 0x84) {
        for (int f = 0; f < 2; f++) sample_out(g, f, now);
        gba_resched(g);
    }
}

u16 sound_read(Gba &g, u32 a) {
    GbaState &s = g.s;
    s.psg.run(gba_now(g), g.blip);
    if (a == 0x82) return ld<u16>(s.io + 0x82);
    if (a == 0x88) return ld<u16>(s.io + 0x88);
    if (a >= 0xa0) return 0;
    const u32 lo = psg_reg(a), hi = psg_reg(a + 1);
    return (u16)((lo == 0xff ? 0 : s.psg.read(lo)) | (hi == 0xff ? 0 : s.psg.read(hi)) << 8);
}

void sound_fifo_push(Gba &g, int f, u32 w) {
    GbaState &s = g.s;
    if (s.fifo_n[f] > 28) return;
    for (int i = 0; i < 4; i++) s.fifo[f][(s.fifo_head[f] + s.fifo_n[f]++) & 31] = (s8)(w >> (8 * i));
}

void sound_timer(Gba &g, int timer, u64 at) {
    GbaState &s = g.s;
    if (!(s.io[0x84] & 0x80)) return;
    const u16 h = ld<u16>(s.io + 0x82);
    for (int f = 0; f < 2; f++) {
        if (!(h >> (8 + 4 * f) & 3) || (h >> (10 + 4 * f) & 1) != timer) continue;
        if (s.fifo_n[f]) {
            s.fifo_level[f] = s.fifo[f][s.fifo_head[f]];
            s.fifo_head[f] = (s.fifo_head[f] + 1) & 31, s.fifo_n[f]--;
            sample_out(g, f, at);
        }
        if (s.fifo_n[f] <= 16) gba_dma_fifo(g, f);
    }
}

int gba_audio(Gba &g, s16 *out, int most) {
    const u64 now = gba_now(g);
    g.s.psg.run(now, g.blip);
    return g.blip.read(now, out, most, 14);
}

}  // namespace gbx
