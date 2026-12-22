// The two 2D engines, a line at a time: four backgrounds (text, affine, extended: 16-bit maps or bitmaps), the sprites, windows,
// blending and the master brightness. Engine A can take the 3D picture as its BG0 and show VRAM directly.
#include "ds.h"

#include <algorithm>

namespace ds {

namespace {

struct Engine {
    const Frame2D *d;
    bool a;
    const u8 *io;
    const u16 *bgpal, *objpal;
    const u8 *oam;
    u32 dispcnt;
    const u32 *bgmap;
    int bgpieces;
    const u32 *objmap;
    int objpieces;
    u16 rd16(u32 o) const {
        u16 v;
        memcpy(&v, io + o, 2);
        return v;
    }
    u32 rd32(u32 o) const {
        u32 v;
        memcpy(&v, io + o, 4);
        return v;
    }
    // (the pieces are 16 KB and a power of two of them: a mask, not a division, for each pixel)
    const u8 *bgp(u32 off) const {
        const u32 m = bgmap[(off >> 14) & (bgpieces - 1)];
        return m == ~0u ? nullptr : d->vram + m + (off & 0x3fff);
    }
    const u8 *objp(u32 off) const {
        const u32 m = objmap[(off >> 14) & (objpieces - 1)];
        return m == ~0u ? nullptr : d->vram + m + (off & 0x3fff);
    }
    u8 bg8(u32 off) const {
        const u8 *p = bgp(off);
        return p ? *p : 0;
    }
    u16 bg16(u32 off) const {
        const u8 *p = bgp(off & ~1u);
        if (!p) return 0;
        u16 v;
        memcpy(&v, p, 2);
        return v;
    }
    u8 obj8(u32 off) const {
        const u8 *p = objp(off);
        return p ? *p : 0;
    }
    u16 obj16(u32 off) const {
        const u8 *p = objp(off & ~1u);
        if (!p) return 0;
        u16 v;
        memcpy(&v, p, 2);
        return v;
    }
};

// a layer's pixel: 0 transparent, else 0x8000 | BGR555 (sprites: more flags above)
enum { OPAQUE = 0x8000 };
// sprite pixel flags
enum { OBJ_SEMI = 1u << 16, OBJ_BITMAP = 1u << 17 };

static u16 ext_pal(Engine &e, int slot, int pal, int idx) {
    const Frame2D &d = *e.d;
    const u32 *map = e.a ? d.map_bgext_a : d.map_bgext_b;
    const u32 m = map[slot & 3];
    if (m == ~0u) return 0;
    u16 v;
    memcpy(&v, d.vram + m + (pal * 256 + idx) * 2, 2);
    return v;
}

static void text_bg(Engine &e, int n, int line, u32 *out) {
    const u16 cnt = e.rd16(0x08 + n * 2);
    const int hofs = e.rd16(0x10 + n * 4) & 0x1ff, vofs = e.rd16(0x12 + n * 4) & 0x1ff;
    const int size = cnt >> 14;
    const int w = (size & 1) ? 512 : 256, h = (size & 2) ? 512 : 256;
    const bool c256 = cnt & 0x80;
    const u32 char_base = ((cnt >> 2) & 15) * 0x4000 + (e.a ? ((e.dispcnt >> 24) & 7) * 0x10000 : 0);
    const u32 scr_base = ((cnt >> 8) & 31) * 0x800 + (e.a ? ((e.dispcnt >> 27) & 7) * 0x10000 : 0);
    const bool extpal = (e.dispcnt >> 30) & 1;
    const int slot = (n < 2 && (cnt & 0x2000)) ? n + 2 : n;
    const int y = (line + vofs) & (h - 1);
    const int ty = y >> 3, fy = y & 7;
    // a tile at a time: its map entry, its row of pixels and its palette found once for up to 8 pixels
    int sx = hofs & (w - 1);
    for (int x = 0; x < 256;) {
        const int tx = sx >> 3;
        u32 blk = 0;
        if (tx >= 32) blk += 1;
        if (ty >= 32) blk += (w == 512) ? 2 : 1;
        const u16 te = e.bg16(scr_base + blk * 0x800 + ((ty & 31) * 32 + (tx & 31)) * 2);
        const int py = (te & 0x800) ? 7 - fy : fy;
        const bool hflip = te & 0x400;
        const u32 tile = te & 0x3ff;
        int px = sx & 7;
        const int n_here = std::min(8 - px, 256 - x);
        if (c256) {
            const u8 *row = e.bgp(char_base + tile * 64 + py * 8);
            const u16 *pal = e.bgpal;
            u16 extrow[256];
            if (extpal) {
                const u32 *map = e.a ? e.d->map_bgext_a : e.d->map_bgext_b;
                const u32 m = map[slot & 3];
                pal = m == ~0u ? nullptr : (const u16 *)(e.d->vram + m + (te >> 12) * 512);
                if (!pal) {
                    for (int i = 0; i < 256; i++) extrow[i] = 0;
                    pal = extrow;
                }
            }
            for (int i = 0; i < n_here; i++, px++) {
                const u8 idx = row ? row[hflip ? 7 - px : px] : 0;
                out[x + i] = idx ? (OPAQUE | (pal[idx] & 0x7fff)) : 0;
            }
        } else {
            const u8 *row = e.bgp(char_base + tile * 32 + py * 4);
            u32 bits = 0;
            if (row) memcpy(&bits, row, 4);
            if (!bits) {  // (nothing on this row of the tile: many)
                for (int i = 0; i < n_here; i++) out[x + i] = 0;
                x += n_here, sx = (sx + n_here) & (w - 1);
                continue;
            }
            const u16 *pal = e.bgpal + (te >> 12) * 16;
            for (int i = 0; i < n_here; i++, px++) {
                const int q = hflip ? 7 - px : px;
                const u8 b = row ? row[q >> 1] : 0;
                const u8 idx = (q & 1) ? b >> 4 : b & 15;
                out[x + i] = idx ? (OPAQUE | (pal[idx] & 0x7fff)) : 0;
            }
        }
        x += n_here;
        sx = (sx + n_here) & (w - 1);
    }
}

struct Affine {
    s32 x[2], y[2];  // the internal reference points of BG2 and BG3, advanced each line
};
static thread_local Affine aff[2];  // (a captured picture is drawn on the game's core while another draws the last frame)

static void affine_bg(Engine &e, int n, int line, u32 *out, int kind) {
    // kind: 0 affine (8-bit map), 1 extended 16-bit map, 2 256-colour bitmap, 3 direct-colour bitmap, 4 large bitmap
    const u16 cnt = e.rd16(0x08 + n * 2);
    const u32 base = 0x20 + (n - 2) * 0x10;
    const s32 pa = (s16)e.rd16(base), pc = (s16)e.rd16(base + 4);
    Affine &af = aff[e.a ? 0 : 1];
    s32 cx = af.x[n - 2], cy = af.y[n - 2];
    const int size = cnt >> 14;
    int w, h;
    if (kind <= 1) w = h = 128 << size;
    else if (kind == 4) w = (size & 1) ? 512 : 1024, h = (size & 1) ? 1024 : 512;
    else {
        static const int bw[4] = {128, 256, 512, 512}, bh[4] = {128, 256, 256, 512};
        w = bw[size], h = bh[size];
    }
    const bool wrap = cnt & 0x2000;
    const u32 char_base = ((cnt >> 2) & 15) * 0x4000 + (e.a ? ((e.dispcnt >> 24) & 7) * 0x10000 : 0);
    const u32 scr_base = ((cnt >> 8) & 31) * 0x800 + (e.a ? ((e.dispcnt >> 27) & 7) * 0x10000 : 0);
    const u32 bmp_base = ((cnt >> 8) & 31) * 0x4000;
    const bool extpal = (e.dispcnt >> 30) & 1;
    if (kind == 3 && pa == 256 && pc == 0 && !wrap) {  // a picture shown at its own size (a captured one, mostly): its row, straight
        const int sy = cy >> 8, x0 = cx >> 8;
        for (int x = 0; x < 256; x++) out[x] = 0;
        if (sy < 0 || sy >= h) return;
        for (int x = std::max(0, -x0); x < 256 && x0 + x < w;) {
            const u32 off = bmp_base + (u32)(sy * w + x0 + x) * 2;
            const int n_here = std::min({256 - x, w - x0 - x, (int)(0x4000 - (off & 0x3fff)) / 2});
            if (const u8 *p = e.bgp(off))
                for (int i = 0; i < n_here; i++) {
                    u16 v;
                    memcpy(&v, p + i * 2, 2);
                    out[x + i] = (v & 0x8000) ? v : 0;
                }
            x += n_here;
        }
        return;
    }
    for (int x = 0; x < 256; x++, cx += pa, cy += pc) {
        int sx = cx >> 8, sy = cy >> 8;
        if (wrap) sx &= w - 1, sy &= h - 1;
        else if (sx < 0 || sy < 0 || sx >= w || sy >= h) { out[x] = 0; continue; }
        u16 col;
        switch (kind) {
        case 0: {
            const u8 tile = e.bg8(scr_base + (sy >> 3) * (w >> 3) + (sx >> 3));
            const u8 idx = e.bg8(char_base + tile * 64 + (sy & 7) * 8 + (sx & 7));
            if (!idx) { out[x] = 0; continue; }
            col = e.bgpal[idx];
            break;
        }
        case 1: {
            const u16 te = e.bg16(scr_base + ((sy >> 3) * (w >> 3) + (sx >> 3)) * 2);
            int px = sx & 7, py = sy & 7;
            if (te & 0x400) px = 7 - px;
            if (te & 0x800) py = 7 - py;
            const u8 idx = e.bg8(char_base + (te & 0x3ff) * 64 + py * 8 + px);
            if (!idx) { out[x] = 0; continue; }
            col = extpal ? ext_pal(e, n, te >> 12, idx) : e.bgpal[idx];
            break;
        }
        case 2:
        case 4: {
            const u8 idx = e.bg8((kind == 4 ? 0 : bmp_base) + sy * w + sx);
            if (!idx) { out[x] = 0; continue; }
            col = e.bgpal[idx];
            break;
        }
        default: {
            col = e.bg16(bmp_base + (sy * w + sx) * 2);
            if (!(col & 0x8000)) { out[x] = 0; continue; }
            break;
        }
        }
        out[x] = OPAQUE | (col & 0x7fff);
    }
    (void)line;
}

// sprites of a line: colour with flags, priority, and the OBJ window
static void sprites(Engine &e, int line, u32 *col, u8 *prio, u8 *win) {
    for (int x = 0; x < 256; x++) col[x] = 0, prio[x] = 4, win[x] = 0;
    if (!(e.dispcnt & 0x1000)) return;
    const bool map1d = e.dispcnt & 0x10;
    const u32 bnd = 32u << ((e.dispcnt >> 20) & 3);
    const bool extpal = (e.dispcnt >> 31) & 1;
    for (int i = 127; i >= 0; i--) {  // (drawn so the lowest number ends on top among equal priorities: see below)
        (void)i;
    }
    for (int i = 0; i < 128; i++) {
        const u8 *o = e.oam + i * 8;
        const u16 a0 = o[0] | o[1] << 8, a1 = o[2] | o[3] << 8, a2 = o[4] | o[5] << 8;
        const bool rs = a0 & 0x100;
        if (!rs && (a0 & 0x200)) continue;  // hidden
        const int mode = (a0 >> 10) & 3;
        static const int SW[4][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}, {0, 0, 0, 0}};
        static const int SH[4][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}, {0, 0, 0, 0}};
        const int shape = a0 >> 14, sz = a1 >> 14;
        const int w = SW[shape][sz], h = SH[shape][sz];
        if (!w) continue;
        const bool dbl = rs && (a0 & 0x200);
        const int bw = dbl ? w * 2 : w, bh = dbl ? h * 2 : h;
        int y = a0 & 0xff;
        if (y + bh > 256) y -= 256;
        if (line < y || line >= y + bh) continue;
        int x0 = a1 & 0x1ff;
        if (x0 >= 256) x0 -= 512;
        const int pr = (a2 >> 10) & 3;
        const bool c256 = a0 & 0x2000;
        const u32 tile = a2 & 0x3ff;
        s32 pa = 256, pb = 0, pc = 0, pd = 256;
        if (rs) {
            const int g = (a1 >> 9) & 31;
            const u8 *p = e.oam + g * 32;
            pa = (s16)(p[6] | p[7] << 8), pb = (s16)(p[14] | p[15] << 8), pc = (s16)(p[22] | p[23] << 8), pd = (s16)(p[30] | p[31] << 8);
        }
        const int iy = line - y;
        for (int bx = 0; bx < bw; bx++) {
            const int sx = x0 + bx;
            if (sx < 0 || sx >= 256) continue;
            int tx, ty;
            if (rs) {
                const int cx = bx - bw / 2, cy = iy - bh / 2;
                tx = ((pa * cx + pb * cy) >> 8) + w / 2;
                ty = ((pc * cx + pd * cy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else {
                tx = (a1 & 0x1000) ? w - 1 - bx : bx;
                ty = (a1 & 0x2000) ? h - 1 - iy : iy;
            }
            u32 c = 0;
            if (mode == 3) {  // a bitmap sprite
                u32 addr;
                if (e.dispcnt & 0x40) addr = tile * (128u << ((e.dispcnt >> 22) & 1)) + (ty * w + tx) * 2;
                else {
                    const u32 wmask = (e.dispcnt & 0x20) ? 0x1f : 0x0f;
                    addr = ((tile & wmask) * 0x10 + (tile & ~wmask) * 0x80) + (ty * ((e.dispcnt & 0x20) ? 256 : 128) + tx) * 2;
                }
                const u16 v = e.obj16(addr);
                if (!(v & 0x8000)) continue;
                c = OPAQUE | (v & 0x7fff) | OBJ_BITMAP | (u32)((a2 >> 12) & 15) << 24;
            } else {
                u32 addr;
                const int tile_x = tx >> 3, tile_y = ty >> 3;
                if (c256) {
                    if (map1d) addr = tile * bnd + (tile_y * (w >> 3) + tile_x) * 64;
                    else addr = (tile & ~1u) * 32 + tile_y * 1024 + tile_x * 64;
                    const u8 idx = e.obj8(addr + (ty & 7) * 8 + (tx & 7));
                    if (!idx) continue;
                    u16 v;
                    if (extpal) {
                        const u32 m = e.a ? e.d->map_objext_a : e.d->map_objext_b;
                        v = 0;
                        if (m != ~0u) memcpy(&v, e.d->vram + m + ((a2 >> 12) * 256 + idx) * 2, 2);
                    } else {
                        v = e.objpal[idx];
                    }
                    c = OPAQUE | (v & 0x7fff);
                } else {
                    if (map1d) addr = tile * bnd + (tile_y * (w >> 3) + tile_x) * 32;
                    else addr = tile * 32 + tile_y * 1024 + tile_x * 32;
                    const u8 b = e.obj8(addr + (ty & 7) * 4 + ((tx & 7) >> 1));
                    const u8 idx = (tx & 1) ? b >> 4 : b & 15;
                    if (!idx) continue;
                    c = OPAQUE | (e.objpal[(a2 >> 12) * 16 + idx] & 0x7fff);
                }
                if (mode == 1) c |= OBJ_SEMI;
            }
            if (mode == 2) {
                win[sx] = 1;
                continue;
            }
            if (pr < prio[sx] || !col[sx]) {
                if (col[sx] && pr >= prio[sx]) continue;
                col[sx] = c;
                prio[sx] = (u8)pr;
            }
        }
    }
}

// Where the 3D picture takes part in a pixel, a GPU that draws the 3D larger mixes the pixel again with its own 3D colour X. The
// pixel's alpha says how (else 0xff), with what the other plane (aux) holds:
//   mode 0: X (the 3D's own colour); aux: what's under it
//   mode 1: X * k/16 + aux (blends, brightening and darkening, the 3D on top or second)
//   mode 2: the 3D blends by its own alpha a over aux: X * ea/16 + aux * (16 - ea)/16, ea = (a + 1) / 2
// aux's alpha: the line's master brightness (mode << 5 | factor), applied after. Where the larger 3D has nothing, the pixel's own
// colour stands: with the CPU's 3D, that picture's result; with the GPU's only (Frame2D::gpu3d), the result without any 3D there.
static inline u32 mix_code(int mode, int k) { return (u32)(k << 2 | mode) << 24; }
static inline u32 scale8(u32 c, int k) {
    return ((((c >> 16) & 255) * k) >> 4) << 16 | ((((c >> 8) & 255) * k) >> 4) << 8 | ((c & 255) * k) >> 4;
}
static inline u32 rgb(u16 c) {
    const u32 r = (c & 31), g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xff000000u | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
}

static inline u16 blend(u16 a, u16 b, int ea, int eb) {
    int r = ((a & 31) * ea + (b & 31) * eb) >> 4, g = (((a >> 5) & 31) * ea + ((b >> 5) & 31) * eb) >> 4,
        bl = (((a >> 10) & 31) * ea + ((b >> 10) & 31) * eb) >> 4;
    r = std::min(r, 31), g = std::min(g, 31), bl = std::min(bl, 31);
    return (u16)(r | g << 5 | bl << 10);
}
static inline u16 brighten(u16 a, int ey) {
    int r = a & 31, g = (a >> 5) & 31, b = (a >> 10) & 31;
    r += ((31 - r) * ey) >> 4, g += ((31 - g) * ey) >> 4, b += ((31 - b) * ey) >> 4;
    return (u16)(r | g << 5 | b << 10);
}
static inline u16 darken(u16 a, int ey) {
    int r = a & 31, g = (a >> 5) & 31, b = (a >> 10) & 31;
    r -= (r * ey) >> 4, g -= (g * ey) >> 4, b -= (b * ey) >> 4;
    return (u16)(r | g << 5 | b << 10);
}

// ---------------------------------------------------------------- a line's layers put together
// Four pixels at a time (the compiler's own vectors: NEON on the console, SSE on a PC)
typedef u32 u4 __attribute__((vector_size(16)));
typedef s32 i4 __attribute__((vector_size(16)));
static inline u4 at4(const u32 *p) {
    u4 v;
    memcpy(&v, p, 16);
    return v;
}
static inline void put4(u32 *p, u4 v) { memcpy(p, &v, 16); }
static inline u4 pick(u4 m, u4 a, u4 b) { return (a & m) | (b & ~m); }  // (m: all ones or none, each)
static inline u4 is(i4 m) { return (u4)m; }
static inline bool some(u4 m) {
    u64 q[2];
    memcpy(q, &m, 16);
    return (q[0] | q[1]) != 0;
}
static inline u4 least31(u4 v) { return pick(is(v > 31u), v * 0 + 31u, v); }
static inline u4 rgb4(u4 c) {
    const u4 r = c & 31u, g = (c >> 5) & 31u, b = (c >> 10) & 31u;
    return (b << 3 | b >> 2) << 16 | (g << 3 | g >> 2) << 8 | (r << 3 | r >> 2);
}
static inline u4 scale4(u4 c, u4 k) {
    return ((((c >> 16) & 255u) * k) >> 4) << 16 | ((((c >> 8) & 255u) * k) >> 4) << 8 | ((c & 255u) * k) >> 4;
}

struct Layers {
    const int *order;  // front to back: a background, or -1 - p for the sprites of priority p
    int n;
    const u32 (*bg)[256];
    const u32 *objc;
    const u8 *objp;
    const u32 *vis;
    const u32 *bg3d;   // the 3D picture as BG0 (null: none)
    int x0, x1;        // (a GPU's: where it may be)
    bool gpu;          // (its pixels aren't known: there, opaque)
};
struct Mixing {
    u16 bldcnt;
    int eva, evb, evy, effect;
    u32 backdrop;
    bool semi;  // see-through sprites on the line
};

// A line's colours (BGR888) from the top two layers of each pixel. code and aux (or null): how the 3D takes part (mix_code); true if it
// does anywhere. with3d false: as if there were no 3D.
static bool compose(const Layers &L, const Mixing &m, bool with3d, u32 *out, u32 *code, u32 *aux) {
    alignas(16) static thread_local u32 tc[256], t3[256], tl[256], sc[256], s3[256], sl[256], cur[256];
    with3d = with3d && L.bg3d;
    const bool two = m.semi || m.effect == 1 || with3d;  // (else what is under the top layer makes no difference)
    const u32 back = m.backdrop | OPAQUE;
    for (int x = 0; x < 256; x++) tc[x] = back, tl[x] = 5;
    for (int x = 0; x < 256; x++) t3[x] = 0;
    if (two) {
        for (int x = 0; x < 256; x++) sc[x] = back, sl[x] = 5;
        for (int x = 0; x < 256; x++) s3[x] = 0;
    }
    // each layer over those behind it: what was on top goes under
    auto over = [&](const u32 *c, const u32 *c3, u32 l) {
        const u4 bit = u4{} + (1u << l), ll = u4{} + l;
        for (int x = 0; x < 256; x += 4) {
            const u4 v = at4(c + x), on = is(v != 0u) & is((at4(L.vis + x) & bit) != 0u);
            const u4 c0 = at4(tc + x), l0 = at4(tl + x);
            if (two) {
                put4(sc + x, pick(on, c0, at4(sc + x))), put4(sl + x, pick(on, l0, at4(sl + x)));
                if (with3d) {
                    const u4 a3 = at4(t3 + x);
                    put4(s3 + x, pick(on, a3, at4(s3 + x)));
                    put4(t3 + x, pick(on, c3 ? at4(c3 + x) : u4{}, a3));
                }
            }
            put4(tc + x, pick(on, v, c0)), put4(tl + x, pick(on, ll, l0));
        }
    };
    for (int k = L.n - 1; k >= 0; k--) {
        const int n = L.order[k];
        if (n < 0) {
            const int p = -1 - n;
            u32 any = 0;
            for (int x = 0; x < 256; x++) cur[x] = L.objp[x] == p ? L.objc[x] : 0, any |= cur[x];
            if (any) over(cur, nullptr, 4);
        } else if (n == 0 && L.bg3d) {
            if (!with3d) continue;
            alignas(16) static thread_local u32 own[256];
            if (L.gpu)
                for (int x = 0; x < 256; x++) {
                    const bool in = x >= L.x0 && x <= L.x1;
                    cur[x] = in ? OPAQUE : 0, own[x] = in ? 0x1f000000u : 0;
                }
            else
                for (int x = 0; x < 256; x += 4) {
                    const u4 c = at4(L.bg3d + x), on = is((c >> 24) != 0u);
                    put4(cur + x, on & ((u32)OPAQUE | ((c >> 3) & 31u) | ((c >> 11) & 31u) << 5 | ((c >> 19) & 31u) << 10));
                    put4(own + x, c);
                }
            over(cur, own, 0);
        } else {
            over(L.bg[n], nullptr, (u32)n);
        }
    }
    const u4 one = u4{} + 1u, cnt = u4{} + (u32)m.bldcnt;
    const u4 eva = u4{} + (u32)m.eva, evb = u4{} + (u32)m.evb, evy = u4{} + (u32)m.evy;
    u4 any_code = {};
    for (int x = 0; x < 256; x += 4) {
        const u4 top = at4(tc + x), l = at4(tl + x), own = at4(t3 + x);
        const u4 first = m.effect ? is((at4(L.vis + x) & 0x20u) != 0u) & is(((cnt >> l) & one) != 0u) : u4{};
        if (!two) {
            u4 r = top & 31u, g = (top >> 5) & 31u, b = (top >> 10) & 31u;
            if (some(first)) {
                const u4 k = evy & first;
                if (m.effect == 2) r += ((31u - r) * k) >> 4, g += ((31u - g) * k) >> 4, b += ((31u - b) * k) >> 4;
                else r -= (r * k) >> 4, g -= (g * k) >> 4, b -= (b * k) >> 4;
            }
            put4(out + x, (b << 3 | b >> 2) << 16 | (g << 3 | g >> 2) << 8 | (r << 3 | r >> 2));
            if (code) put4(code + x, u4{} + 0xff000000u);
            continue;
        }
        const u4 sec = at4(sc + x), under3 = with3d ? at4(s3 + x) : u4{};
        const u4 second = is(((cnt >> (at4(sl + x) + 8u)) & one) != 0u);
        const u4 is3 = is(own != 0u);
        // what is done to the pixel: a see-through sprite, the 3D by its own alpha, or BLDCNT's effect
        const u4 sprite = is(l == 4u) & is((top & (u32)(OBJ_SEMI | OBJ_BITMAP)) != 0u) & second;
        const u4 alpha3 = is3 & second & ~sprite;
        const u4 eff = first & ~sprite & ~alpha3;
        const u4 bitmap = is((top & (u32)OBJ_BITMAP) != 0u), own_a = ((top >> 24) & 15u) + 1u, a3 = ((own >> 24) + 1u) >> 1;
        u4 mixed = sprite | alpha3;
        u4 ea = pick(sprite, pick(bitmap, own_a, eva), a3), eb = pick(sprite, pick(bitmap, 16u - own_a, evb), 16u - a3);
        u4 lit = {};
        if (m.effect == 1) {
            const u4 b = eff & second;
            ea = pick(b, eva, ea), eb = pick(b, evb, eb), mixed |= b;
        } else {
            lit = eff;
        }
        u4 r = top & 31u, g = (top >> 5) & 31u, b = (top >> 10) & 31u;
        if (some(mixed)) {
            const u4 r2 = sec & 31u, g2 = (sec >> 5) & 31u, b2 = (sec >> 10) & 31u;
            r = pick(mixed, least31((r * ea + r2 * eb) >> 4), r), g = pick(mixed, least31((g * ea + g2 * eb) >> 4), g),
            b = pick(mixed, least31((b * ea + b2 * eb) >> 4), b);
        }
        if (some(lit)) {
            const u4 k = evy & lit;
            if (m.effect == 2) r += ((31u - r) * k) >> 4, g += ((31u - g) * k) >> 4, b += ((31u - b) * k) >> 4;
            else r -= (r * k) >> 4, g -= (g * k) >> 4, b -= (b * k) >> 4;
        }
        put4(out + x, (b << 3 | b >> 2) << 16 | (g << 3 | g >> 2) << 8 | (r << 3 | r >> 2));
        if (!code) continue;
        // how the 3D takes part, for a GPU's larger 3D (mix_code)
        const u4 none = u4{} + 0xff000000u, is_under = is(under3 != 0u);
        u4 c = none, ax = {};
        if (some(is3 | is_under)) {
            const u4 sec8 = rgb4(sec), top8 = rgb4(top);
            auto mode1 = [&](u4 k) { return (k << 2 | 1u) << 24; };
            c = pick(is3, u4{} + mix_code(0, 0), c), ax = pick(is3, sec8, ax);
            const u4 s = sprite & is_under;
            c = pick(s, mode1(eb), c), ax = pick(s, scale4(top8, ea), ax);
            c = pick(alpha3, u4{} + mix_code(2, 0), c), ax = pick(alpha3, sec8, ax);
            if (m.effect == 1) {
                const u4 e3 = eff & second & is3, eu = eff & second & ~is3 & is_under;
                c = pick(e3, mode1(eva), c), ax = pick(e3, scale4(sec8, evb), ax);
                c = pick(eu, mode1(evb), c), ax = pick(eu, scale4(top8, eva), ax);
            } else if (m.effect) {
                const u4 e3 = eff & is3;
                c = pick(e3, mode1(16u - evy), c), ax = pick(e3, m.effect == 2 ? scale4(u4{} + 0xffffffu, evy) : u4{}, ax);
            }
        }
        const u4 has = is(c != none);
        any_code |= has;
        put4(code + x, c), put4(aux + x, pick(has, ax, at4(aux + x)));
    }
    return some(any_code);
}

// (cap: engine A's own picture, whatever the display shows, before the master brightness: what a capture takes)
static void render_engine(const Frame2D &d, bool a, int line, u32 *dst, u32 *aux, bool cap = false) {
    static thread_local u32 aux_none[256];
    if (!aux) aux = aux_none;
    Engine e;
    e.d = &d;
    e.a = a;
    e.io = d.io[line][a ? 0 : 1];
    e.bgpal = (const u16 *)(d.palette + (a ? 0 : 0x400));
    e.objpal = (const u16 *)(d.palette + (a ? 0x200 : 0x600));
    e.oam = d.oam + (a ? 0 : 0x400);
    e.dispcnt = e.rd32(0);
    e.bgmap = a ? d.map_bga : d.map_bgb;
    e.bgpieces = a ? 32 : 8;
    e.objmap = a ? d.map_obja : d.map_objb;
    e.objpieces = a ? 16 : 8;
    Affine &af = aff[a ? 0 : 1];
    if (line == 0) {
        for (int n = 0; n < 2; n++) {
            const u32 base = 0x28 + n * 0x10;
            af.x[n] = (s32)(e.rd32(base) << 4) >> 4;
            af.y[n] = (s32)(e.rd32(base + 4) << 4) >> 4;
        }
    }
    const bool engine_on = a ? (d.powcnt[line] & 2) : (d.powcnt[line] & 0x200);
    const int dmode = cap ? 1 : (e.dispcnt >> 16) & 3;
    if (!engine_on || dmode == 0 || (e.dispcnt & 0x80)) {
        for (int x = 0; x < 256; x++) dst[x] = engine_on && dmode == 0 ? 0xffffffff : (e.dispcnt & 0x80) ? 0xffffffff : 0xff000000;
        if (!engine_on) for (int x = 0; x < 256; x++) dst[x] = 0xff000000;
        goto advance;
    }
    if (a && dmode == 3) {  // from main memory
        for (int x = 0; x < 256; x++) dst[x] = d.main_shown ? rgb(d.main_line[line][x]) : 0xff000000;
        goto bright;
    }
    if (a && dmode == 2) {  // VRAM display: a bank as a bitmap
        const int bank = (e.dispcnt >> 18) & 3;
        for (int x = 0; x < 256; x++) {
            const u32 off = bank * 0x20000 + (line * 256 + x) * 2, m = d.map_lcdc[(off >> 14) % 41];
            const u8 *p = m == ~0u ? nullptr : d.vram + m + (off & 0x3fff);
            u16 v = 0;
            if (p) memcpy(&v, p, 2);
            dst[x] = rgb(v);
        }
        goto bright;
    }
    {
        alignas(16) static thread_local u32 bg[4][256];  // (each thread its own: the two engines may be drawn at once)
        alignas(16) static thread_local u32 objc[256];
        static thread_local u8 objp[256], objw[256];
        const int mode = e.dispcnt & 7;
        bool show[4];
        const u32 *bg0_3d = nullptr;
        static const u32 maybe3d[256] = {};  // (the GPU's 3D: where it is, the 2D doesn't know)
        const bool g3 = a && (e.dispcnt & 8) && d.has3d && d.gpu3d;
        // with the GPU's 3D: where on this line it may be (elsewhere, none)
        const int sx0 = g3 ? d.span3d[line][0] : 0, sx1 = g3 ? d.span3d[line][1] : 255;
        for (int n = 0; n < 4; n++) show[n] = (e.dispcnt >> (8 + n)) & 1;
        if (show[0]) {
            if (a && (e.dispcnt & 8) && d.has3d) bg0_3d = g3 ? maybe3d : d.fb3d + line * 256;
            if (g3 && sx0 > sx1) show[0] = false, bg0_3d = nullptr;  // (the GPU's 3D: nothing on this line)
            if (!bg0_3d && !(a && (e.dispcnt & 8))) text_bg(e, 0, line, bg[0]);
            else if (!bg0_3d) show[0] = false;
        }
        if (show[1]) text_bg(e, 1, line, bg[1]);
        for (int n = 2; n < 4; n++) {
            if (!show[n]) continue;
            int kind = -1;  // -1 text
            const u16 cnt = e.rd16(0x08 + n * 2);
            const int ext = !(cnt & 0x80) ? 1 : (cnt & 4) ? 3 : 2;
            switch (mode) {
            case 0: kind = -1; break;
            case 1: kind = n == 3 ? 0 : -1; break;
            case 2: kind = 0; break;
            case 3: kind = n == 3 ? ext : -1; break;
            case 4: kind = n == 3 ? ext : 0; break;
            case 5: kind = ext; break;
            case 6: kind = n == 2 ? 4 : -2; break;
            default: kind = -2; break;
            }
            if (kind == -2) show[n] = false;
            else if (kind == -1) text_bg(e, n, line, bg[n]);
            else affine_bg(e, n, line, bg[n], kind);
        }
        sprites(e, line, objc, objp, objw);
        // windows
        const u32 w0h = e.rd16(0x40), w1h = e.rd16(0x42), w0v = e.rd16(0x44), w1v = e.rd16(0x46);
        const u16 winin = e.rd16(0x48), winout = e.rd16(0x4a);
        const bool win0 = e.dispcnt & 0x2000, win1 = e.dispcnt & 0x4000, winobj = e.dispcnt & 0x8000;
        const bool any_win = win0 || win1 || winobj;
        auto in_range = [](int v, int lo, int hi) { return lo <= hi ? (v >= lo && v < hi) : (v >= lo || v < hi); };
        const bool in0y = win0 && in_range(line, w0v >> 8, w0v & 0xff), in1y = win1 && in_range(line, w1v >> 8, w1v & 0xff);
        const u16 bldcnt = e.rd16(0x50), bldalpha = e.rd16(0x52);
        const int eva = std::min(bldalpha & 31, 16), evb = std::min((bldalpha >> 8) & 31, 16), evy = std::min(e.rd16(0x54) & 31, 16);
        const int effect = (bldcnt >> 6) & 3;
        const u16 backdrop = e.bgpal[0] & 0x7fff;
        // the order layers are looked at: at each priority the sprites first, then the backgrounds by number (-1 - p: sprites of p)
        int order[8], n_order = 0;
        for (int p = 0; p < 4; p++) {
            order[n_order++] = -1 - p;
            for (int n = 0; n < 4; n++)
                if (show[n] && (e.rd16(0x08 + n * 2) & 3) == p) order[n_order++] = n;
        }
        // which layers each pixel lets through (the windows; the first one to hold it decides)
        alignas(16) static thread_local u32 vis[256];
        for (int x = 0; x < 256; x++) vis[x] = any_win ? winout & 0x3f : 0x3f;
        if (any_win) {
            if (winobj)
                for (int x = 0; x < 256; x++)
                    if (objw[x]) vis[x] = (winout >> 8) & 0x3f;
            auto window = [&](u32 h, u32 m) {
                const int lo = h >> 8, hi = h & 0xff;
                if (lo <= hi) for (int x = lo; x < hi; x++) vis[x] = m;
                else {
                    for (int x = 0; x < hi; x++) vis[x] = m;
                    for (int x = lo; x < 256; x++) vis[x] = m;
                }
            };
            if (in1y) window(w1h, (winin >> 8) & 0x3f);
            if (in0y) window(w0h, winin & 0x3f);
        }
        const bool told = !cap && !d.native3d;  // (how the 3D takes part in each pixel is wanted)
        alignas(16) static thread_local u32 out[2][256], code[256];
        u32 semi = 0;  // (see-through sprites on this line)
        for (int x = 0; x < 256; x++) semi |= objc[x];
        const Mixing mx = {bldcnt, eva, evb, evy, effect, backdrop, (semi & (OBJ_SEMI | OBJ_BITMAP)) != 0};
        const Layers ly = {order, n_order, bg, objc, objp, vis, bg0_3d, g3 ? sx0 : 0, g3 ? sx1 : 255, g3};
        const bool coded = compose(ly, mx, true, out[0], told && bg0_3d ? code : nullptr, aux);
        if (!told || !bg0_3d) {
            for (int x = 0; x < 256; x++) dst[x] = out[0][x] | 0xff000000u;
        } else if (!g3 || !coded) {
            for (int x = 0; x < 256; x++) dst[x] = out[0][x] | code[x];
        } else {  // (the GPU's 3D among the top two: the colour without it, from the two under or beside it)
            compose(ly, mx, false, out[1], nullptr, nullptr);
            for (int x = 0; x < 256; x++) dst[x] = (code[x] != 0xff000000u ? out[1][x] : out[0][x]) | code[x];
        }
    }
bright:
    if (d.native3d)
        for (int x = 0; x < 256; x++) dst[x] |= 0xff000000u;
    if (!cap) {
    const u16 mb = e.rd16(0x6c);
    const int f = std::min(mb & 31, 16), m = mb >> 14;
    const bool lit = f && (m == 1 || m == 2);
    const u32 lit_code = lit ? (u32)(m << 5 | f) << 24 : 0;  // (for the GPU's mix, in aux's alpha)
    for (int x = 0; x < 256; x++) {
        const u32 c = dst[x];
        if ((c >> 24) != 0xff) aux[x] = (aux[x] & 0xffffff) | lit_code;
        if (!lit) continue;
        int r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255;
        if (m == 1) r += ((255 - r) * f) >> 4, g += ((255 - g) * f) >> 4, b += ((255 - b) * f) >> 4;
        else r -= (r * f) >> 4, g -= (g * f) >> 4, b -= (b * f) >> 4;
        dst[x] = (c & 0xff000000u) | b << 16 | g << 8 | r;
    }
}
advance:
    for (int n = 0; n < 2; n++) {
        const u32 base = 0x20 + n * 0x10;
        af.x[n] += (s16)e.rd16(base + 2);
        af.y[n] += (s16)e.rd16(base + 6);
    }
}

}  // namespace

void gpu2d_line(Ds &d, int line) {
    memcpy(d.line_io[line][0], d.io9, 0x70);
    memcpy(d.line_io[line][1], d.io9 + 0x1000, 0x70);
    d.line_pow[line] = d.powcnt1;
}

void gpu2d_main_line(Ds &d, int line, const u16 *px) {
    memcpy(d.main_line[line], px, 512);
    d.main_shown = true;
}

// DISPCAPCNT: this frame's picture (engine A's, or the 3D alone) into a bank of VRAM, mixed with another or with main memory's, or
// either by itself. Games show it on the other screen, or the next frame.
static void capture(Ds &d, const Frame2D &f, u32 cnt, const u32 *fb3d) {
    const int bank = (cnt >> 16) & 3, size = (cnt >> 20) & 3, src = (cnt >> 29) & 3;
    static const int W[4] = {128, 256, 256, 256}, H[4] = {128, 64, 128, 192};
    const int w = W[size], h = H[size];
    const u32 dst_off = ((cnt >> 18) & 3) * 0x8000;
    const int eva = std::min<int>(cnt & 31, 16), evb = std::min<int>((cnt >> 8) & 31, 16);
    const bool use_a = src != 1, use_b = src != 0, only3d = cnt & 0x01000000, from_main = cnt & 0x02000000;
    u8 *const to = d.vram + bank * 0x20000;
    for (int y = 0; y < h; y++) {
        u16 pa[256], pb[256];
        if (use_a) {
            u32 line[256];
            const u32 *p = line;
            if (only3d) {
                p = fb3d ? fb3d + y * 256 : nullptr;
                for (int x = 0; x < w; x++) {
                    const u32 c = p ? p[x] : 0;
                    pa[x] = (u16)(((c >> 3) & 31) | ((c >> 11) & 31) << 5 | ((c >> 19) & 31) << 10 | ((c >> 24) ? 0x8000 : 0));
                }
            } else {
                render_engine(f, true, y, line, nullptr, true);
                for (int x = 0; x < w; x++) pa[x] = (u16)(((p[x] >> 3) & 31) | ((p[x] >> 11) & 31) << 5 | ((p[x] >> 19) & 31) << 10 | 0x8000);
            }
        }
        if (use_b) {
            u32 dispcnt;
            memcpy(&dispcnt, f.io[y][0], 4);
            const u32 b = (dispcnt >> 18) & 3, off = ((dispcnt >> 16) & 3) == 2 ? 0 : ((cnt >> 26) & 3) * 0x8000;
            for (int x = 0; x < w; x++) {
                if (from_main) {
                    pb[x] = f.main_shown ? f.main_line[y][x] : 0;
                    continue;
                }
                const u32 o = b * 0x20000 + ((off + (u32)(y * w + x) * 2) & 0x1ffff), m = f.map_lcdc[(o >> 14) % 41];
                pb[x] = 0;
                if (m != ~0u) memcpy(&pb[x], f.vram + m + (o & 0x3fff), 2);
            }
        }
        for (int x = 0; x < w; x++) {
            u16 v;
            if (src == 0) v = pa[x];
            else if (src == 1) v = pb[x];
            else {
                const int ea = (pa[x] & 0x8000) ? eva : 0, eb = (pb[x] & 0x8000) ? evb : 0;
                const int r = std::min(31, ((pa[x] & 31) * ea + (pb[x] & 31) * eb) >> 4);
                const int g = std::min(31, (((pa[x] >> 5) & 31) * ea + ((pb[x] >> 5) & 31) * eb) >> 4);
                const int bl = std::min(31, (((pa[x] >> 10) & 31) * ea + ((pb[x] >> 10) & 31) * eb) >> 4);
                v = (u16)(r | g << 5 | bl << 10 | (ea || eb ? 0x8000 : 0));
            }
            memcpy(to + ((dst_off + (u32)(y * w + x) * 2) & 0x1ffff), &v, 2);
        }
    }
}

void gpu2d_frame(Ds &d) {
    if (d.frame2d_wait) d.frame2d_wait(d.frame2d_user);
    vram_wait(d);
    Frame2D &f = *d.f2d;
    memcpy(f.io, d.line_io, sizeof f.io);
    memcpy(f.powcnt, d.line_pow, sizeof f.powcnt);
    memcpy(f.palette, d.palette, sizeof f.palette);
    memcpy(f.oam, d.oam, sizeof f.oam);
    memcpy(f.vram, d.vram, sizeof f.vram);
    memcpy(f.map_lcdc, d.map_lcdc, sizeof f.map_lcdc);
    memcpy(f.map_bga, d.map_bga, sizeof f.map_bga);
    memcpy(f.map_bgb, d.map_bgb, sizeof f.map_bgb);
    memcpy(f.map_obja, d.map_obja, sizeof f.map_obja);
    memcpy(f.map_objb, d.map_objb, sizeof f.map_objb);
    memcpy(f.map_bgext_a, d.map_bgext_a, sizeof f.map_bgext_a);
    memcpy(f.map_bgext_b, d.map_bgext_b, sizeof f.map_bgext_b);
    f.map_objext_a = d.map_objext_a, f.map_objext_b = d.map_objext_b;
    const u32 *l3 = gpu3d_line(d, 0);
    f.has3d = l3 != nullptr;
    f.main_shown = d.main_shown;
    if (d.main_shown) memcpy(f.main_line, d.main_line, sizeof f.main_line), d.main_shown = false;
    u32 cap, dispcnt;
    memcpy(&cap, &d.line_io[0][0][0x64], 4);
    memcpy(&dispcnt, &d.line_io[0][0][0], 4);
    const bool take = cap >> 31, take_a = ((cap >> 29) & 3) != 1;
    if (take && take_a && l3 && ((cap & 0x01000000) || (dispcnt & 0x108) == 0x108)) d.capturing = 4;
    else if (d.capturing) d.capturing--;
    f.native3d = d.capturing > 0;
    f.gpu3d = !d.cpu3d && !f.native3d;
    if (f.native3d) l3 = gpu3d_pixels(d);
    if (l3 && !f.gpu3d) memcpy(f.fb3d, l3, sizeof f.fb3d);
    if (l3 && f.gpu3d) gpu3d_see_through(f.see3d, f.span3d);
    f.serial3d = l3 && !f.native3d ? gpu3d_serial() : 0;
    f.cap = 0;
    if (take) {
        d.io9[0x67] &= 0x7f;  // (done)
        const int bank = (cap >> 16) & 3;
        if ((d.vramcnt[bank] & 0x87) == 0x80) {  // (only into a bank the processor sees as LCDC's)
            f.cap = cap, f.cap_3d = l3 && f.native3d;
            // With a thread to draw the frame, that one makes the capture too: it takes as long as a whole engine's picture (games that
            // show their 3D through captures make one every frame), which the game's core hasn't got
            if (d.frame2d_ready) vram_lend(d, bank);
            else gpu2d_capture(d);
        }
    }
    if (d.frame2d_ready) d.frame2d_ready(d.frame2d_user);
    else gpu2d_render(f, d.fb);
}

void gpu2d_capture(Ds &d) {
    Frame2D &f = *d.f2d;
    if (!f.cap) return;
    capture(d, f, f.cap, f.cap_3d ? f.fb3d : nullptr);
    f.cap = 0;
    __atomic_store_n(&d.cap_done, 1, __ATOMIC_RELEASE);
}

void gpu2d_render_engine(const Frame2D &f, bool a, u32 (*out)[256 * 192], u32 (*aux)[256 * 192]) {
    for (int line = 0; line < 192; line++) {
        // POWCNT1 bit 15: engine A on the top screen
        const bool a_top = f.powcnt[line] & 0x8000;
        const int s = a == a_top ? 0 : 1;
        render_engine(f, a, line, out[s] + line * 256, aux ? aux[s] + line * 256 : nullptr);
    }
}

void gpu2d_render(const Frame2D &f, u32 (*out)[256 * 192], u32 (*aux)[256 * 192]) {
    gpu2d_render_engine(f, true, out, aux);
    gpu2d_render_engine(f, false, out, aux);
}

}  // namespace ds
