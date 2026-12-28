// Sound as steps: a channel says when its level changes and by how much, and each step is put in the output with its high frequencies
// left out (a windowed sinc, integrated on reading), so a square wave has no false tones at the console's 48 kHz.
#pragma once
#include "common.h"

namespace gbx {

struct Blip {
    static constexpr int k_taps = 16, k_phases = 64, k_size = 8192;
    static constexpr int k_rate = 48000;
    s32 buf[2][k_size + k_taps];
    s32 acc[2];     // the level read so far, 15 bits of fraction
    s64 hp[2];      // the slow average taken away (the console's output capacitor)
    u64 frac;       // the time of buf[0], in samples: 32 bits of fraction
    u64 step;       // samples a cycle, the same
    u64 base;       // the cycle `frac` was reckoned from
    bool quiet = false;  // nobody will hear it: nothing is made (the channels go on as they would)

    void reset(double clock, u64 now) {
        memset(buf, 0, sizeof buf), memset(acc, 0, sizeof acc), memset(hp, 0, sizeof hp), frac = 0;
        step = (u64)(k_rate / clock * 4294967296.0 + 0.5);
        base = now;
    }
    static const s16 (*kernel())[k_taps];
    void add(int side, u64 t, s32 delta) {
        if (quiet) return;
        if (t < base) t = base;
        const u64 at = frac + (t - base) * step;
        u32 i = (u32)(at >> 32);
        if (i >= (u32)k_size) i = k_size - 1;  // (nobody reads: no harm done)
        const s16 *k = kernel()[(u32)at >> 26];
        s32 *b = buf[side] + i;
        for (int n = 0; n < k_taps; n++) b[n] += k[n] * delta;
    }
    int ready(u64 now) const { return (int)((frac + (now - base) * step) >> 32); }
    // the samples up to `now`, stereo; returns how many
    int read(u64 now, s16 *out, int most, int gain);
};

}  // namespace gbx
