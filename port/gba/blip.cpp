#include "blip.h"

#include <math.h>

#include <algorithm>

namespace gbx {

namespace {
struct Kernel {
    s16 k[Blip::k_phases][Blip::k_taps];
    Kernel() {
        const double pi = 3.14159265358979323846, cut = 0.90;
        for (int p = 0; p < Blip::k_phases; p++) {
            double v[Blip::k_taps], sum = 0;
            for (int i = 0; i < Blip::k_taps; i++) {
                const double x = i - (Blip::k_taps / 2 - 1) - (p + 0.5) / Blip::k_phases;
                const double w = (x / (Blip::k_taps / 2) + 1) / 2;  // 0 to 1 over the window
                const double win = w <= 0 || w >= 1 ? 0 : 0.42 - 0.5 * cos(2 * pi * w) + 0.08 * cos(4 * pi * w);
                v[i] = (x == 0 ? cut : sin(pi * cut * x) / (pi * x)) * win;
                sum += v[i];
            }
            int total = 0;
            for (int i = 0; i < Blip::k_taps; i++) total += k[p][i] = (s16)lround(v[i] / sum * 32768.0 * 0.999);
            k[p][Blip::k_taps / 2 - 1] += (s16)(32736 - total);  // (each step whole: the level must come back to where it was)
        }
    }
};
const Kernel the_kernel;
}  // namespace

const s16 (*Blip::kernel())[k_taps] { return the_kernel.k; }

int Blip::read(u64 now, s16 *out, int most, int gain) {
    if (quiet) return base = now, 0;
    const u64 end = frac + (now - base) * step;
    int n = (int)(end >> 32);
    if (n > k_size) n = k_size;
    for (int s = 0; s < 2; s++) {
        s32 a = acc[s];
        s64 h = hp[s];
        for (int i = 0; i < n; i++) {
            a += buf[s][i];
            const s64 x = ((s64)a << 8) - h;
            h += x >> 10;
            if (i < most) out[i * 2 + s] = (s16)std::clamp<s64>((x * gain) >> 23, -32768, 32767);
        }
        acc[s] = a, hp[s] = h;
        memmove(buf[s], buf[s] + n, sizeof(s32) * (k_size + k_taps - n));
        memset(buf[s] + k_size + k_taps - n, 0, sizeof(s32) * n);
    }
    frac = end - ((u64)n << 32);
    base = now;
    return std::min(n, most);
}

}  // namespace gbx
