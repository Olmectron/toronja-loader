// Sound: the ARM7's sixteen channels (PCM8, PCM16, IMA-ADPCM; square waves on 8 to 13, noise on 14 and 15), mixed in stereo at the
// hardware's own rate (the system clock / 1024: 32728 Hz) as the machine's time goes by, and handed to the frontend (Ds::audio_out);
// the two capture units, and the output taken from the mixer or from channels 1 and 3.
#include "ds.h"

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>

namespace ds {
namespace {

struct Channel {
    bool on = false;
    s32 pos = 0;      // the sample being played
    u32 timer = 0;    // ticks (the system clock / 2) toward the next sample
    s32 cur = 0;      // its value
    s32 adpcm = 0, index = 0, loop_adpcm = 0, loop_index = 0;
    u16 lfsr = 0x7fff;
};

Channel ch[16];
u32 cycles_left = 0;
s16 pending[2 * 512];
int npending = 0;

const s16 k_steps[89] = {7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
                         31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
                         130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
                         544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
                         2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
                         9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
const s8 k_index[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

u32 reg32(Ds &d, u32 o) {
    u32 v;
    memcpy(&v, d.io7 + o, 4);
    return v;
}
u16 reg16(Ds &d, u32 o) {
    u16 v;
    memcpy(&v, d.io7 + o, 2);
    return v;
}

int format(Ds &d, int n) { return (reg32(d, 0x400 + n * 16) >> 29) & 3; }

void decode_adpcm(Ds &d, int n) {
    Channel &c = ch[n];
    const u32 src = reg32(d, 0x404 + n * 16) & 0x7fffffc;
    const u8 b = rd8(d.c7, src + 4 + (u32)c.pos / 2);
    const int nib = (c.pos & 1) ? b >> 4 : b & 15;
    const int step = k_steps[c.index];
    int diff = step >> 3;
    if (nib & 1) diff += step >> 2;
    if (nib & 2) diff += step >> 1;
    if (nib & 4) diff += step;
    c.adpcm = std::clamp(nib & 8 ? c.adpcm - diff : c.adpcm + diff, -0x7fff, 0x7fff);
    c.index = std::clamp(c.index + k_index[nib & 7], 0, 88);
    c.cur = c.adpcm;
}

// the sample at the channel's position (ADPCM: decoded one after the other)
void fetch(Ds &d, int n) {
    Channel &c = ch[n];
    const u32 src = reg32(d, 0x404 + n * 16) & 0x7fffffc;
    switch (format(d, n)) {
    case 0: c.cur = (s8)rd8(d.c7, src + (u32)c.pos) << 8; break;
    case 1: c.cur = (s16)rd16(d.c7, src + (u32)c.pos * 2); break;
    case 2: {
        const s32 loop = std::max(0, ((s32)reg16(d, 0x40a + n * 16) - 1) * 8);
        if (c.pos == loop) c.loop_adpcm = c.adpcm, c.loop_index = c.index;
        decode_adpcm(d, n);
        break;
    }
    default:
        if (n >= 14) {
            const bool carry = c.lfsr & 1;
            c.lfsr >>= 1;
            if (carry) c.lfsr ^= 0x6000;
            c.cur = carry ? -0x7fff : 0x7fff;
        } else if (n >= 8) {
            const int duty = (reg32(d, 0x400 + n * 16) >> 24) & 7;
            c.cur = duty != 7 && (7 - (c.pos & 7)) <= duty ? 0x7fff : -0x7fff;
        } else {
            c.cur = 0;
        }
    }
}

void stop(Ds &d, int n) {
    ch[n].on = false;
    d.io7[0x403 + n * 16] &= 0x7f;  // (its start bit reads 0: the sound's over)
}

void start(Ds &d, int n) {
    Channel &c = ch[n];
    c = Channel{};
    c.on = true;
    if (format(d, n) == 2) {
        const u32 head = rd32(d.c7, reg32(d, 0x404 + n * 16) & 0x7fffffc);
        c.adpcm = (s16)head;
        c.index = std::min<int>((head >> 16) & 0x7f, 88);
    }
    fetch(d, n);
}

void next(Ds &d, int n) {
    Channel &c = ch[n];
    c.pos++;
    const int fmt = format(d, n);
    if (fmt != 3) {
        const u32 cnt = reg32(d, 0x400 + n * 16);
        const s32 pnt = reg16(d, 0x40a + n * 16), len = (s32)(reg32(d, 0x40c + n * 16) & 0x3fffff);
        const s32 per_word = fmt == 0 ? 4 : fmt == 1 ? 2 : 8;
        const s32 head = fmt == 2 ? 1 : 0;  // (ADPCM's first word: its starting sample and index)
        const s32 end = (pnt + len - head) * per_word, loop = std::max(0, (pnt - head) * per_word);
        if (c.pos >= end) {
            const int repeat = (cnt >> 27) & 3;
            if (repeat == 1) {
                c.pos = loop;
                if (fmt == 2) c.adpcm = c.loop_adpcm, c.index = c.loop_index;
            } else if (repeat & 2) {
                stop(d, n);
                return;
            }
        }
    }
    fetch(d, n);
}

// a channel's output for this sample, panned (its timer moved on first)
void channel_out(Ds &d, int n, s32 &l, s32 &r) {
    l = r = 0;
    Channel &c = ch[n];
    if (!c.on) return;
    const u32 cnt = reg32(d, 0x400 + n * 16);
    const u32 period = 0x10000u - reg16(d, 0x408 + n * 16);
    c.timer += 512;
    while (c.on && c.timer >= period) {
        c.timer -= period;
        next(d, n);
    }
    if (!c.on) return;
    static const int fmt_mask = getenv("DS_SPU_FORMATS") ? atoi(getenv("DS_SPU_FORMATS")) : 15;  // (to hear one kind alone)
    if (!(fmt_mask >> format(d, n) & 1)) return;
    static const int k_shift[4] = {0, 1, 2, 4};
    const s32 v = ((c.cur * (s32)(cnt & 127)) >> 7) >> k_shift[(cnt >> 8) & 3];
    const s32 pan = (cnt >> 16) & 127;
    l = (v * (128 - pan)) >> 7;
    r = (v * pan) >> 7;
}

// The two capture units: 0 records the left mixer (or channel 0) into memory, 1 the right (or channel 2), at the pace of channel 1's
// and channel 3's timers; those channels usually play the recording back, as the output (a game's way to add effects).
struct Capture {
    bool on = false;
    u32 pos = 0;    // bytes written
    u32 timer = 0;  // ticks toward the next sample
};
Capture cap[2];

void capture(Ds &d, int k, s32 value) {
    Capture &c = cap[k];
    if (!c.on) return;
    const u8 cnt = d.io7[0x508 + k];
    const u32 period = 0x10000u - reg16(d, 0x408 + (k ? 3 : 1) * 16);
    c.timer += 512;
    while (c.on && c.timer >= period) {
        c.timer -= period;
        const u32 dad = reg32(d, 0x510 + k * 8) & 0x7fffffc, len = std::max<u32>(reg16(d, 0x514 + k * 8), 1) * 4;
        const s32 v = std::clamp(value, -32768, 32767);
        const u32 a = dad + c.pos;
        u8 *p = d.c7.pt[a >> 12];
        if (cnt & 8) {  // PCM8
            if (p) p[a & 0xfff] = (u8)(v >> 8);
            c.pos += 1;
        } else {
            const s16 s = (s16)v;
            if (p) memcpy(p + (a & 0xffe), &s, 2);
            c.pos += 2;
        }
        if (c.pos >= len) {
            c.pos = 0;
            if (cnt & 4) c.on = false, d.io7[0x508 + k] &= 0x7f;  // (one-shot: done)
        }
    }
}

void sample(Ds &d) {
    const u16 master = reg16(d, 0x500);
    s32 out_l[16], out_r[16];
    s32 l = 0, r = 0;
    // the mixer: every channel but 1 and 3 when they're kept out of it (their sound is the captures'), those after the captures
    for (int n = 0; n < 16; n++) {
        if (n == 1 || n == 3) continue;
        channel_out(d, n, out_l[n], out_r[n]);
        l += out_l[n], r += out_r[n];
    }
    for (int k = 0; k < 2; k++) {
        const u8 cnt = d.io7[0x508 + k];
        s32 v = k ? r : l;
        if (cnt & 2) v = k ? out_l[2] + out_r[2] : out_l[0] + out_r[0];  // (the channel, not the mixer)
        capture(d, k, v);
    }
    for (int n : {1, 3}) {
        channel_out(d, n, out_l[n], out_r[n]);
        if (!(master & (n == 1 ? 0x1000 : 0x2000))) l += out_l[n], r += out_r[n];
    }
    // the output: the mixer, or channel 1 and/or 3
    auto pick = [&](int sel, s32 mixed, const s32 *o) {
        switch (sel) {
        case 1: return o[1];
        case 2: return o[3];
        case 3: return o[1] + o[3];
        default: return mixed;
        }
    };
    l = pick((master >> 8) & 3, l, out_l);
    r = pick((master >> 10) & 3, r, out_r);
    if (!(master & 0x8000)) l = r = 0;
    const s32 mv = master & 127;
    pending[npending * 2] = (s16)std::clamp((l * mv) >> 7, -32768, 32767);
    pending[npending * 2 + 1] = (s16)std::clamp((r * mv) >> 7, -32768, 32767);
    if (++npending == 512) {
        if (d.audio_out) d.audio_out(pending, npending);
        npending = 0;
    }
}

}  // namespace

void spu_reset() {
    for (Channel &c : ch) c = {};
    cycles_left = 0, npending = 0;
}

void spu_write(Ds &d, u32 a, u32 v, int) {
    const u32 o = a & 0xffe;
    if (o == 0x508) {  // the captures' controls (bit 7: start)
        for (int k = 0; k < 2; k++) {
            const bool go = (v >> (8 * k)) & 0x80;
            if (go && !cap[k].on) {
                cap[k] = Capture{}, cap[k].on = true;
                // (a sample ahead: the channel that plays it back, started with it, reads each sample right after it's written)
                cap[k].pos = ((v >> (8 * k)) & 8) ? 1 : 2;
            }
            else if (!go) cap[k].on = false;
        }
    }
    if (o >= 0x400 && o < 0x500 && (o & 0xf) == 2) {
        const int n = (o >> 4) & 15;
        if ((v & 0x8000) && !ch[n].on) {
            static int logged = 0;
            static const bool log = getenv("DS_SPU_LOG") != nullptr;
            if (log && logged++ < 80)
                fprintf(stderr, "[spu] ch %2d start: cnt %08x sad %08x tmr %04x pnt %04x len %06x\n", n, reg32(d, 0x400 + n * 16),
                        reg32(d, 0x404 + n * 16), reg16(d, 0x408 + n * 16), reg16(d, 0x40a + n * 16), reg32(d, 0x40c + n * 16));
            start(d, n);
        }
        else if (!(v & 0x8000)) ch[n].on = false;
    }
}

void spu_run(Ds &d, u32 cycles) {
    cycles_left += cycles;
    while (cycles_left >= 1024) {
        cycles_left -= 1024;
        sample(d);
    }
}

void spu_flush(Ds &d) {
    if (npending && d.audio_out) d.audio_out(pending, npending);
    npending = 0;
}

}  // namespace ds
