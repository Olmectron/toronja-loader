// The Advance's picture, a line at a time, as the line ends: the backgrounds, the sprites, the windows and the blending.
#include "gba.h"
#include "wide.h"

#include <math.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

#include <algorithm>

namespace gbx {

namespace {
constexpr u16 k_clear = 0x8000;
constexpr int k_w = 240;

struct Line {
    u16 bg[4][k_w];        // colours; k_clear: nothing there
    u16 obj[k_w];
    u8 obj_prio[k_w];      // 4: none
    u8 obj_mix[k_w];       // a see-through sprite
    u8 obj_win[k_w];
    u8 mask[k_w];          // what the windows let through: bits 0-3 backgrounds, 4 sprites, 5 effects
    u32 prios;             // the priorities its sprites have (a bit each)
    bool mixes;            // any of them see-through
    u16 pal[2][256];       // the backgrounds' colours as they go in the line, the clear ones too: of 16 palettes, of one
};

// eight pixels at a time (the compiler's own vectors: NEON on the console)
typedef u16 v8 __attribute__((vector_size(16)));
typedef u8 b8 __attribute__((vector_size(8)));
inline v8 all(u32 v) { return v8{} + (u16)v; }
inline v8 at8(const u16 *p) {
    v8 v;
    return memcpy(&v, p, 16), v;
}
inline v8 wide8(const u8 *p) {
    b8 v;
    return memcpy(&v, p, 8), __builtin_convertvector(v, v8);
}
inline v8 pick(v8 m, v8 a, v8 b) { return (a & m) | (b & ~m); }

// a tile's row of 16-colour pixels, their colours
inline void row16(const u16 *p, u32 t, u16 *px) {
#ifdef __aarch64__
    const uint8x8_t b = vcreate_u8(t), n = vshl_n_u8(vzip1_u8(vand_u8(b, vdup_n_u8(15)), vshr_n_u8(b, 4)), 1);
    vst1q_u8((u8 *)px, vqtbl2q_u8(vld1q_u8_x2((const u8 *)p), vcombine_u8(vzip1_u8(n, vorr_u8(n, vdup_n_u8(1))), vzip2_u8(n, vorr_u8(n, vdup_n_u8(1))))));
#else
    for (int i = 0; i < 8; i++, t >>= 4) px[i] = p[t & 15];
#endif
}

inline u16 reg(const Gba &g, u32 r) { return ld<u16>(g.s.io + r); }

void text(const Gba &g, int n, u32 y, u16 *out, const u16 pals[2][256]) {
    const u16 cnt = reg(g, 8 + 2 * n);
    const u32 hofs = reg(g, 0x10 + 4 * n) & 511, vofs = reg(g, 0x12 + 4 * n) & 511;
    const u32 size = cnt >> 14, chars = (cnt >> 2 & 3) * 0x4000;
    u32 map = (cnt >> 8 & 31) * 0x800;
    if (cnt & 0x40) y -= y % ((g.s.io[0x4c] >> 4) + 1);
    const u32 v = (y + vofs) & (size & 2 ? 511 : 255);
    if (v >= 256) map += size == 3 ? 0x1000 : 0x800;
    const u16 *row = (const u16 *)(g.s.vram + map + (v >> 3 & 31) * 64);
    const bool deep = cnt & 0x80;
    for (int x = -(int)(hofs & 7); x < k_w; x += 8) {
        const u32 h = (u32)(x + (int)hofs) & (size & 1 ? 511 : 255);
        const u16 e = map + (h >= 256 ? 0x800 : 0) < 0x10000 ? row[(h >> 3 & 31) + (h >= 256 ? 0x400 : 0)] : 0;
        const u32 ty = e & 0x800 ? 7 - (v & 7) : v & 7;
        u16 px[8];
        if (deep) {
            const u32 at = chars + (e & 1023) * 64 + ty * 8;
            u64 t = at < 0x10000 ? ld<u64>(g.s.vram + at) : 0;
            if (!t) continue;
            if (e & 0x400) t = __builtin_bswap64(t);
            for (int i = 0; i < 8; i++, t >>= 8) px[i] = pals[1][t & 255];
        } else {
            const u32 at = chars + (e & 1023) * 32 + ty * 4;
            u32 t = at < 0x10000 ? ld<u32>(g.s.vram + at) : 0;
            if (!t) continue;
            const u16 *p = pals[0] + (e >> 12) * 16;
            if (e & 0x400) {
                t = __builtin_bswap32(t);
                t = (t >> 4 & 0x0f0f0f0f) | (t & 0x0f0f0f0f) << 4;
            }
            if (x >= 0 && x <= k_w - 8) {
                row16(p, t, out + x);
                continue;
            }
            row16(p, t, px);
        }
        if (x >= 0 && x <= k_w - 8) memcpy(out + x, px, 16);
        else
            for (int i = 0; i < 8; i++)
                if (x + i >= 0 && x + i < k_w) out[x + i] = px[i];
    }
}

// a background turned and scaled: tiles (modes 1 and 2) or a bitmap (3 to 5)
void affine(const Gba &g, int n, u32 y, u32 mode, u16 *out) {
    const u16 cnt = reg(g, 8 + 2 * n);
    const u32 p = 0x20 + 16 * (n - 2);
    const s32 pa = (s16)reg(g, p), pc = (s16)reg(g, p + 4);
    s32 fx = g.s.aff_x[n - 2], fy = g.s.aff_y[n - 2];
    if (cnt & 0x40) {
        const s32 up = (s32)(y % ((g.s.io[0x4c] >> 4) + 1u));
        fx -= up * (s16)reg(g, p + 2), fy -= up * (s16)reg(g, p + 6);
    }
    const u16 *pal = (const u16 *)g.s.pal;
    const u8 *vram = g.s.vram;
    if (mode < 3) {
        const u32 size = 128u << (cnt >> 14), chars = (cnt >> 2 & 3) * 0x4000, map = (cnt >> 8 & 31) * 0x800;
        const bool wrap = cnt & 0x2000;
        for (int x = 0; x < k_w; x++, fx += pa, fy += pc) {
            u32 u = (u32)(fx >> 8), v = (u32)(fy >> 8);
            if (wrap) u &= size - 1, v &= size - 1;
            else if (u >= size || v >= size) continue;
            const u32 m = map + (v >> 3) * (size >> 3) + (u >> 3);
            const u32 t = chars + (m < 0x10000 ? vram[m] : 0) * 64 + (v & 7) * 8 + (u & 7);
            const u8 c = t < 0x10000 ? vram[t] : 0;
            if (c) out[x] = pal[c] & 0x7fff;
        }
        return;
    }
    const u32 w = mode == 5 ? 160 : 240, h = mode == 5 ? 128 : 160;
    const u8 *base = vram + (mode != 3 && (reg(g, 0) & 0x10) ? 0xa000 : 0);
    for (int x = 0; x < k_w; x++, fx += pa, fy += pc) {
        const u32 u = (u32)(fx >> 8), v = (u32)(fy >> 8);
        if (u >= w || v >= h) continue;
        if (mode == 4) {
            const u8 c = base[v * 240 + u];
            if (c) out[x] = pal[c] & 0x7fff;
        } else {
            out[x] = ld<u16>(base + (v * w + u) * 2) & 0x7fff;
        }
    }
}

void mosaic(u16 *line, u32 size) {
    if (size < 2) return;
    for (u32 x = 0; x < (u32)k_w; x++) line[x] = line[x - x % size];
}

const u8 k_obj_w[4][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}, {8, 8, 8, 8}};
const u8 k_obj_h[4][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}, {8, 8, 8, 8}};

bool sprites(const Gba &g, u32 y, Line &l) {
    const u16 dispcnt = reg(g, 0);
    const bool flat = dispcnt & 0x40, bitmap = (dispcnt & 7) >= 3;
    const u16 *pal = (const u16 *)(g.s.pal + 0x200);
    const u8 *tiles = g.s.vram + 0x10000;
    int time = dispcnt & 0x20 ? 954 : 1210;  // (what a line leaves the sprites)
    bool window = false;
    l.prios = 0, l.mixes = false;
    const u32 mh = (g.s.io[0x4d] & 15) + 1u, mv = (g.s.io[0x4d] >> 4) + 1u;
    for (int i = 0; i < 128 && time > 0; i++) {
        const u16 *o = (const u16 *)(g.s.oam + i * 8);
        const u16 a0 = o[0], a1 = o[1], a2 = o[2];
        const bool turn = a0 & 0x100;
        if (!turn && (a0 & 0x200)) continue;
        const u32 shape = a0 >> 14, size = a1 >> 14, kind = a0 >> 10 & 3;
        if (shape == 3 || kind == 3) continue;
        const int w = k_obj_w[shape][size], h = k_obj_h[shape][size];
        const int bw = turn && (a0 & 0x200) ? w * 2 : w, bh = turn && (a0 & 0x200) ? h * 2 : h;
        int top = a0 & 255;
        if (top + bh > 256) top -= 256;
        int dy = (int)y - top;
        if (dy < 0 || dy >= bh) continue;
        const int left = (s32)((u32)a1 << 23) >> 23;
        time -= turn ? 10 + 2 * bw : bw;
        if (left >= k_w || left + bw <= 0) continue;
        const bool deep = a0 & 0x2000, mos = a0 & 0x1000;
        if (mos) dy = std::max(0, (int)(y - y % mv) - top);
        const u32 tile = a2 & 1023, prio = a2 >> 10 & 3;
        if (bitmap && tile < 512) continue;
        const u32 pitch = flat ? (u32)w * (deep ? 8 : 4) : 1024;  // bytes in a row of tiles
        const u16 *p = pal + (deep ? 0 : (a2 >> 12) * 16);
        s32 fx = 0, fy = 0, pa = 256, pc = 0;
        if (turn) {
            const u16 *m = (const u16 *)(g.s.oam + (a1 >> 9 & 31) * 32);
            pa = (s16)m[3], pc = (s16)m[11];
            const s32 pb = (s16)m[7], pd = (s16)m[15];
            fx = (w << 7) - (bw >> 1) * pa + (dy - (bh >> 1)) * pb;
            fy = (h << 7) - (bw >> 1) * pc + (dy - (bh >> 1)) * pd;
        } else {
            fy = (a1 & 0x2000 ? h - 1 - dy : dy) << 8;
            if (a1 & 0x1000) fx = (w - 1) << 8, pa = -256;
        }
        int x0 = 0, x1 = bw;
        if (left < 0) x0 = -left;
        if (left + bw > k_w) x1 = k_w - left;
        if (kind != 2) l.prios |= 1u << prio, l.mixes = l.mixes || kind == 1;
        if (!turn && !mos) {  // (most of them: a tile's row at a time, the empty ones left out)
            const u32 v = (u32)fy >> 8;
            const bool back = a1 & 0x1000;
            const u32 row = tile * 32 + (v >> 3) * pitch + (v & 7) * (deep ? 8 : 4);
            for (int c = x0 >> 3; c * 8 < x1; c++) {
                const u32 at = (row + (u32)(back ? (w >> 3) - 1 - c : c) * (deep ? 64 : 32)) & 0x7fff;
                u64 t;
                if (deep) t = ld<u64>(tiles + at);
                else {  // (a pixel to a byte)
                    t = ld<u32>(tiles + at);
                    t = (t | t << 16) & 0x0000ffff0000ffffull, t = (t | t << 8) & 0x00ff00ff00ff00ffull, t = (t | t << 4) & 0x0f0f0f0f0f0f0f0full;
                }
                if (!t) continue;
                if (back) t = __builtin_bswap64(t);
                for (int x = c * 8; t; x++, t >>= 8) {
                    const u32 q = t & 255;
                    if (!q || x < x0 || x >= x1) continue;
                    const int sx = left + x;
                    if (kind == 2) l.obj_win[sx] = 1, window = true;
                    else if (prio < l.obj_prio[sx]) l.obj[sx] = p[q] & 0x7fff, l.obj_prio[sx] = (u8)prio, l.obj_mix[sx] = kind == 1;
                }
            }
            continue;
        }
        for (int x = x0; x < x1; x++) {
            const int sx = left + x;
            int k = x;
            if (mos) k = std::max(0, sx - (int)((u32)sx % mh) - left);
            const u32 u = (u32)((fx + k * pa) >> 8), v = (u32)((fy + k * pc) >> 8);
            if (u >= (u32)w || v >= (u32)h) continue;
            u32 at = tile * 32 + (v >> 3) * pitch;
            u8 c;
            if (deep) {
                at = (at + (u >> 3) * 64 + (v & 7) * 8 + (u & 7)) & 0x7fff;
                c = tiles[at];
            } else {
                at = (at + (u >> 3) * 32 + (v & 7) * 4 + (u >> 1 & 3)) & 0x7fff;
                c = tiles[at] >> (u & 1 ? 4 : 0) & 15;
            }
            if (!c) continue;
            if (kind == 2) {
                l.obj_win[sx] = 1, window = true;
            } else if (prio < l.obj_prio[sx]) {
                l.obj[sx] = p[c] & 0x7fff, l.obj_prio[sx] = (u8)prio, l.obj_mix[sx] = kind == 1;
            }
        }
    }
    return window;
}

inline v8 least31(v8 v) {
    const v8 over = v > 31;
    return (over & 31) | (v & ~over);
}
inline v8 blend(v8 a, v8 b, u32 ea, u32 eb) {
    const v8 r = least31(((a & 31) * (u16)ea + (b & 31) * (u16)eb) >> 4);
    const v8 gr = least31(((a >> 5 & 31) * (u16)ea + (b >> 5 & 31) * (u16)eb) >> 4);
    const v8 bl = least31(((a >> 10 & 31) * (u16)ea + (b >> 10 & 31) * (u16)eb) >> 4);
    return r | gr << 5 | bl << 10;
}
inline v8 darker(v8 a, u32 e) {
    const v8 r = a & 31, gr = a >> 5 & 31, b = a >> 10 & 31;
    return (r - (r * (u16)e >> 4)) | (gr - (gr * (u16)e >> 4)) << 5 | (b - (b * (u16)e >> 4)) << 10;
}

// The line's colours, its layers laid from the one furthest back to the first. With effects, the one under the first is kept too.
struct Layers {
    int order[4], prio[4], n;  // the backgrounds, from the front
    bool objs, windows;
    u16 back, bld;
    u32 effect, eva, evb, evy;
};
template <bool EFFECTS> void compose(const Line &l, const Layers &s, u16 *to) {
    for (int x = 0; x < k_w; x += 8) {
        const v8 mask = s.windows ? wide8(l.mask + x) : all(63);
        v8 c1 = all(s.back), c2 = c1, l1 = all(32), l2 = l1;
        auto lay = [&](v8 there, v8 c, u32 layer) {
            if constexpr (EFFECTS) c2 = pick(there, c1, c2), l2 = pick(there, l1, l2), l1 = pick(there, all(layer), l1);
            c1 = pick(there, c, c1);
        };
        const v8 op = s.objs ? wide8(l.obj_prio + x) | (v8)((mask & 16) == 0) : all(4), oc = at8(l.obj + x);
        int p = 3;
        const auto sprites_to = [&](int least) {
            for (; p >= least; p--)
                if (s.objs && (l.prios >> p & 1)) lay((v8)(op == (u16)p), oc, 16);
        };
        for (int k = s.n - 1; k >= 0; k--) {
            sprites_to(s.prio[k] + 1);
            const v8 c = at8(l.bg[s.order[k]] + x);
            v8 there = (v8)(c != k_clear);
            if (s.windows) there &= (v8)((mask & (u16)(1u << s.order[k])) != 0);
            lay(there, c, 1u << s.order[k]);
        }
        sprites_to(0);
        if constexpr (EFFECTS) {
            const v8 under = (v8)((l2 & (u16)(s.bld >> 8)) != 0);
            v8 mix = under & (v8)(l1 == 16);
            mix = l.mixes && s.objs ? mix & (v8)(wide8(l.obj_mix + x) != 0) : all(0);
            const v8 fx = s.effect ? (v8)((mask & 32) != 0) & (v8)((l1 & s.bld) != 0) & ~mix : all(0);
            const v8 was = c1;
            c1 = pick(s.effect == 1 ? mix | (fx & under) : mix, blend(was, c2, s.eva, s.evb), was);
            if (s.effect == 2) c1 = pick(fx, blend(was, all(0x7fff), 16 - s.evy, s.evy), c1);
            else if (s.effect == 3) c1 = pick(fx, darker(was, s.evy), c1);
        }
        memcpy(to + x, &c1, 16);
    }
}
}  // namespace

void ppu_affine_write(Gba &g, u32 r) {
    const int i = r >> 4 & 1;
    const u32 at = r & ~3u;
    const s32 v = (s32)(ld<u32>(g.s.io + at) << 4) >> 4;
    (r & 4 ? g.s.aff_y : g.s.aff_x)[i] = v;
}

void ppu_line(Gba &g, u32 y) {
    const u16 dispcnt = reg(g, 0);
    const u32 mode = dispcnt & 7;
    auto next = [&] {
        for (int i = 0; i < 2; i++) g.s.aff_x[i] += (s16)reg(g, 0x22 + 16 * i), g.s.aff_y[i] += (s16)reg(g, 0x26 + 16 * i);
    };
    if (g.skip_picture) return next();
    struct Told {  // (as the line is over)
        Gba &g;
        u32 y;
        const u8 *mask = nullptr;
        ~Told() {
            if (g.wide) g.wide->line(g, y, mask);
        }
    } told{g, y};
    u32 *out = g.pic[g.drawing][y];
    if (dispcnt & 0x80) {
        for (int x = 0; x < k_w; x++) out[x] = g.colours[0x7fff];
        return next();
    }
    static thread_local Line l;
    static const u8 k_has[8] = {15, 7, 12, 4, 4, 4, 0, 0};  // the backgrounds each mode has
    const u32 on = dispcnt >> 8 & k_has[mode];
    const u32 mh = (g.s.io[0x4c] & 15) + 1u;
    Layers s;
    int n = 0;
    if (mode < 2) {
        const u16 *pal = (const u16 *)g.s.pal;
        for (int i = 0; i < 256; i++) l.pal[0][i] = l.pal[1][i] = pal[i] & 0x7fff;
        for (int i = 0; i < 256; i += 16) l.pal[0][i] = k_clear;
        l.pal[1][0] = k_clear;
    }
    for (int b = 0; b < 4; b++) {
        if (!(on >> b & 1)) continue;
        std::fill_n(l.bg[b], k_w, k_clear);
        const u16 cnt = reg(g, 8 + 2 * b);
        if (mode == 0 || (mode == 1 && b < 2)) text(g, b, y, l.bg[b], l.pal);
        else affine(g, b, y, mode, l.bg[b]);
        if (cnt & 0x40) mosaic(l.bg[b], mh);
        int k = n++;
        while (k && s.prio[k - 1] > (cnt & 3)) s.order[k] = s.order[k - 1], s.prio[k] = s.prio[k - 1], k--;
        s.order[k] = b, s.prio[k] = cnt & 3;
    }
    s.n = n;
    const bool objs = dispcnt & 0x1000;
    bool obj_window = false;
    if (objs) {
        memset(l.obj_prio, 4, sizeof l.obj_prio);
        memset(l.obj_mix, 0, sizeof l.obj_mix);
        if (dispcnt & 0x8000) memset(l.obj_win, 0, sizeof l.obj_win);
        obj_window = sprites(g, y, l) && (dispcnt & 0x8000);
    }
    const bool windows = dispcnt & 0xe000;
    if (windows) {
        told.mask = l.mask;
        memset(l.mask, g.s.io[0x4a] & 63, sizeof l.mask);
        if (obj_window)
            for (int x = 0; x < k_w; x++)
                if (l.obj_win[x]) l.mask[x] = g.s.io[0x4b] & 63;
        for (int w = 1; w >= 0; w--) {
            if (!(dispcnt >> (13 + w) & 1)) continue;
            const u32 y1 = g.s.io[0x45 + 2 * w], y2 = g.s.io[0x44 + 2 * w];
            if (!(y1 <= y2 ? y >= y1 && y < y2 : y >= y1 || y < y2)) continue;
            const u32 x1 = std::min<u32>(k_w, g.s.io[0x41 + 2 * w]), x2 = std::min<u32>(k_w, g.s.io[0x40 + 2 * w]);
            const u8 m = g.s.io[0x48 + w] & 63;
            if (x1 <= x2) memset(l.mask + x1, m, x2 - x1);
            else memset(l.mask, m, x2), memset(l.mask + x1, m, k_w - x1);
        }
    }
    s.objs = objs, s.windows = windows;
    s.bld = reg(g, 0x50), s.effect = s.bld >> 6 & 3;
    s.eva = std::min<u32>(16, g.s.io[0x52] & 31), s.evb = std::min<u32>(16, g.s.io[0x53] & 31), s.evy = std::min<u32>(16, g.s.io[0x54] & 31);
    s.back = ld<u16>(g.s.pal) & 0x7fff;
    alignas(16) u16 line[k_w];
    if (s.effect || (objs && l.mixes)) compose<true>(l, s, line);
    else compose<false>(l, s, line);
    if (g.plain) {
        for (int x = 0; x < k_w; x += 8) {
            const v8 c = at8(line + x), r = c & 31, gr = c >> 5 & 31, b = c >> 10 & 31;
            const v8 low = (r << 3 | r >> 2) | (gr << 3 | gr >> 2) << 8, high = (b << 3 | b >> 2) | 0xff00;
            const v8 q[2] = {__builtin_shufflevector(low, high, 0, 8, 1, 9, 2, 10, 3, 11), __builtin_shufflevector(low, high, 4, 12, 5, 13, 6, 14, 7, 15)};
            memcpy(out + x, q, 32);
        }
    } else {
        for (int x = 0; x < k_w; x++) out[x] = g.colours[line[x]];
    }
    next();
}

void ppu_colours(Gba &g, int how) {
    g.plain = how != 1;
    for (u32 c = 0; c < 32768; c++) {
        u32 r = c & 31, gr = c >> 5 & 31, b = c >> 10 & 31;
        if (how == 1) {
            // the first Advance's screen: darker, its primaries less pure
            const double lr = pow(r / 31.0, 1.6), lg = pow(gr / 31.0, 1.6), lb = pow(b / 31.0, 1.6);
            auto out = [](double v) { return (u32)lround(255 * pow(std::clamp(v, 0.0, 1.0), 1 / 1.6)); };
            r = out(0.84 * lr + 0.16 * lg), gr = out(0.09 * lr + 0.74 * lg + 0.17 * lb), b = out(0.11 * lr + 0.17 * lg + 0.72 * lb);
        } else {
            r = r << 3 | r >> 2, gr = gr << 3 | gr >> 2, b = b << 3 | b >> 2;
        }
        g.colours[c] = r | gr << 8 | b << 16 | 0xff000000u;
    }
}

}  // namespace gbx
