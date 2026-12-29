// The two 2D engines, a line at a time: four backgrounds (text, affine, extended: 16-bit maps or bitmaps), the sprites, windows,
// blending and the master brightness. Engine A can take the 3D picture as its BG0 and show VRAM directly.
#include "beyond2d.h"
#include "ds.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <optional>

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

// ---------------------------------------------------------------- what a flat game showed before, past its screens' edges (beyond2d.h)
beyond2d::Beyond &memory_of(bool a) {
    static beyond2d::Beyond of[2];
    return of[a ? 0 : 1];
}

// (x0 to x1: the screen's 256 pixels, or some of those past its sides, where its map goes on or begins again)
static void text_bg(Engine &e, int n, int line, u32 *out, int x0 = 0, int x1 = 256) {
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
    int sx = (hofs + x0) & (w - 1);
    for (int x = x0; x < x1;) {
        const int tx = sx >> 3;
        u32 blk = 0;
        if (tx >= 32) blk += 1;
        if (ty >= 32) blk += (w == 512) ? 2 : 1;
        const u16 te = e.bg16(scr_base + blk * 0x800 + ((ty & 31) * 32 + (tx & 31)) * 2);
        const int py = (te & 0x800) ? 7 - fy : fy;
        const bool hflip = te & 0x400;
        const u32 tile = te & 0x3ff;
        int px = sx & 7;
        const int n_here = std::min(8 - px, x1 - x);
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

// sprites of a line: colour with flags, priority, and the OBJ window. more: the pixels wanted past each side too, and lines that aren't the
// screen's: there, what is left of the sprites its edges cut (a game puts away beyond them those it doesn't want seen)
// on: the sprites with something on this line, a bit each (Share2D). True if there is any (col, prio: read where col isn't 0)
static bool sprites(Engine &e, int line, u32 *col, u32 *prio, u8 *win, int more, bool past, const u64 on[2]) {
    memset(col - more, 0, (256 + 2 * more) * 4), memset(win - more, 0, 256 + 2 * more);
    if (!(e.dispcnt & 0x1000) || !(on[0] | on[1])) return false;
    const bool map1d = e.dispcnt & 0x10;
    const u32 bnd = 32u << ((e.dispcnt >> 20) & 3);
    const bool extpal = (e.dispcnt >> 31) & 1;
    u64 left[2] = {on[0], on[1]};
    while (left[0] | left[1]) {  // (by number: of equal priorities the lowest stays on top)
        const int half = left[0] ? 0 : 1, i = half * 64 + __builtin_ctzll(left[half]);
        left[half] &= left[half] - 1;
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
        if (past && (x0 + bw <= 0 || y >= 192 || y + bh <= 0)) continue;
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
            if (sx < -more || sx >= 256 + more) continue;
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
            if (!col[sx] || (u32)pr < prio[sx]) col[sx] = c, prio[sx] = (u32)pr;
        }
    }
    return true;
}
// the sprites of each line, from the first past the top edge to the last past the bottom one, a bit each
static void sprite_lines(const u8 *oam, u64 (*on)[2]) {
    memset(on, 0, (192 + 2 * k_around_y) * sizeof *on);
    for (int i = 0; i < 128; i++) {
        const u16 a0 = oam[i * 8] | oam[i * 8 + 1] << 8, a1 = oam[i * 8 + 2] | oam[i * 8 + 3] << 8;
        const bool rs = a0 & 0x100;
        if (!rs && (a0 & 0x200)) continue;
        static const u8 k_tall[4][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}, {0, 0, 0, 0}};
        const int h = k_tall[a0 >> 14][a1 >> 14] << (rs && (a0 & 0x200) ? 1 : 0);
        int y = a0 & 0xff;
        if (y + h > 256) y -= 256;
        for (int l = std::max(y, -k_around_y); l < std::min(y + h, 192 + k_around_y); l++) on[l + k_around_y][i >> 6] |= 1ull << (i & 63);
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

constexpr int k_wide = 256 + 2 * k_around_x;  // a line's pixels at most (a multiple of 4, as what is past each side)
struct Layer {
    const u32 *c;    // its pixels
    const u32 *own;  // the 3D's: each pixel's colour and alpha (0: none there)
    int prio;        // the sprites': those of this priority (-1: another layer)
    u32 id;          // as BLDCNT and the windows count them: 0 to 3 the backgrounds, 4 the sprites (5 the colour behind everything)
};
struct Layers {
    int n_px;            // the line's pixels: 256, or with those past its sides
    int n;
    const Layer *layer;  // front to back
    const u32 *objp;     // the sprites' priorities
    const u32 *vis;      // the layers each pixel lets through (null: every one, as without windows)
    bool gpu;            // the 3D's colours aren't known: a GPU draws it
};
struct Mixing {
    u16 bldcnt;
    int eva, evb, evy, effect;
    u32 backdrop;
    bool semi;  // see-through sprites on the line
};

// A line's colours (BGR888) from the top two layers of each pixel. code and aux (or null): how the 3D takes part (mix_code); true if it does
// anywhere. With a GPU's 3D, the pixels it takes part in get the colour they'd have without it, from the layers under or beside it: the third
// is looked for too then (Three). Two: false where what is under the top layer makes no difference.
template <bool Two, bool Three, bool Win> static bool compose_as(const Layers &L, const Mixing &m, u32 *out, u32 *code, u32 *aux) {
    const u4 back = u4{} + (m.backdrop | OPAQUE), five = u4{} + 5u;
    const u4 one = u4{} + 1u, cnt = u4{} + (u32)m.bldcnt;
    const u4 eva = u4{} + (u32)m.eva, evb = u4{} + (u32)m.evb, evy = u4{} + (u32)m.evy;
    const u4 none = u4{} + 0xff000000u;
    u4 any_code = {};
    struct Seen {  // of four pixels: the first layers' colours, whose they are, and the 3D's own colour where one is the 3D
        u4 t, tl, t3, s, sl, s3, u, ul, vis;
    } was = {};
    u4 was_out = {}, was_code = {}, was_aux = {}, was_has = {};
    bool kept = false;
    for (int x = 0; x < L.n_px; x += 4) {
        Seen q = {};
        q.vis = Win ? at4(L.vis + x) : u4{} + 0x3fu;
        u4 ht = {}, hs = {}, hu = {};  // (which of them are found)
        for (int k = 0; k < L.n; k++) {
            const Layer &y = L.layer[k];
            u4 v = at4(y.c + x), own = {};
            if (y.prio >= 0) v &= is(at4(L.objp + x) == (u32)y.prio);
            else if (y.own) own = at4(y.own + x);
            u4 on = is(v != 0u);
            if (Win) on &= is((q.vis & (1u << y.id)) != 0u);
            const u4 id = u4{} + y.id, nt = on & ~ht;
            if (Two) {
                const u4 ns = on & ht & ~hs;
                if (Three) {
                    const u4 nu = on & hs & ~hu;
                    q.u |= v & nu, q.ul |= id & nu, hu |= nu;
                }
                q.s |= v & ns, q.sl |= id & ns, q.s3 |= own & ns, hs |= ns;
            }
            q.t |= v & nt, q.tl |= id & nt, q.t3 |= own & nt, ht |= on;
            if (!some(~(Three ? hu : Two ? hs : ht))) break;
        }
        q.t |= back & ~ht, q.tl |= five & ~ht;
        if (Two) q.s |= back & ~hs, q.sl |= five & ~hs;
        if (Three) q.u |= back & ~hu, q.ul |= five & ~hu;
        if (Three) {  // (a scene over one colour: the same four pixels again and again)
            const bool same = kept && !some((q.t ^ was.t) | (q.tl ^ was.tl) | (q.t3 ^ was.t3) | (q.s ^ was.s) | (q.sl ^ was.sl) | (q.s3 ^ was.s3) |
                                            (q.u ^ was.u) | (q.ul ^ was.ul) | (q.vis ^ was.vis));
            if (same) {
                put4(out + x, was_out), put4(code + x, was_code);
                put4(aux + x, pick(was_has, was_aux, at4(aux + x)));
                continue;
            }
        }
        const u4 effects = Win ? is((q.vis & 0x20u) != 0u) : ~u4{};
        // the colour of a layer over another: with a see-through sprite, the 3D by its own alpha, or BLDCNT's effect
        u4 sprite, alpha3, eff, second, ea, eb;
        auto mix = [&](u4 top, u4 l, u4 own, u4 sec, u4 sl) {
            const u4 first = m.effect ? effects & is(((cnt >> l) & one) != 0u) : u4{};
            u4 r = top & 31u, g = (top >> 5) & 31u, b = (top >> 10) & 31u, lit = first;
            if (Two) {
                second = is(((cnt >> (sl + 8u)) & one) != 0u);
                sprite = is(l == 4u) & is((top & (u32)(OBJ_SEMI | OBJ_BITMAP)) != 0u) & second;
                alpha3 = is(own != 0u) & second & ~sprite;
                eff = first & ~sprite & ~alpha3;
                const u4 bitmap = is((top & (u32)OBJ_BITMAP) != 0u), own_a = ((top >> 24) & 15u) + 1u, a3 = ((own >> 24) + 1u) >> 1;
                u4 mixed = sprite | alpha3;
                ea = pick(sprite, pick(bitmap, own_a, eva), a3), eb = pick(sprite, pick(bitmap, 16u - own_a, evb), 16u - a3);
                lit = eff;
                if (m.effect == 1) {
                    const u4 both = eff & second;
                    ea = pick(both, eva, ea), eb = pick(both, evb, eb), mixed |= both, lit = u4{};
                }
                if (some(mixed)) {
                    const u4 r2 = sec & 31u, g2 = (sec >> 5) & 31u, b2 = (sec >> 10) & 31u;
                    r = pick(mixed, least31((r * ea + r2 * eb) >> 4), r), g = pick(mixed, least31((g * ea + g2 * eb) >> 4), g),
                    b = pick(mixed, least31((b * ea + b2 * eb) >> 4), b);
                }
            }
            if (m.effect >= 2 && some(lit)) {
                const u4 k = evy & lit;
                if (m.effect == 2) r += ((31u - r) * k) >> 4, g += ((31u - g) * k) >> 4, b += ((31u - b) * k) >> 4;
                else r -= (r * k) >> 4, g -= (g * k) >> 4, b -= (b * k) >> 4;
            }
            return (b << 3 | b >> 2) << 16 | (g << 3 | g >> 2) << 8 | (r << 3 | r >> 2);
        };
        u4 col = mix(q.t, q.tl, q.t3, q.s, q.sl);
        if (!code) {
            put4(out + x, col);
            continue;
        }
        // how the 3D takes part, for a GPU's larger 3D (mix_code)
        u4 c = none, ax = {}, has = {};
        const u4 is3 = is(q.t3 != 0u), is_under = is(q.s3 != 0u);
        if (Two && some(is3 | is_under)) {
            const u4 sec8 = rgb4(q.s), top8 = rgb4(q.t);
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
            has = is(c != none);
            any_code |= has;
            if (Three && some(has)) {
                const u4 gone = is3 | is_under;
                col = pick(has, mix(pick(is3, q.s, q.t), pick(is3, q.sl, q.tl), u4{}, pick(gone, q.u, q.s), pick(gone, q.ul, q.sl)), col);
            }
        }
        put4(out + x, col), put4(code + x, c), put4(aux + x, pick(has, ax, at4(aux + x)));
        if (Three) was = q, was_out = col, was_code = c, was_aux = ax, was_has = has, kept = true;
    }
    return some(any_code);
}
static bool compose(const Layers &L, const Mixing &m, u32 *out, u32 *code, u32 *aux) {
    bool with3d = false;
    for (int k = 0; k < L.n; k++) with3d |= L.layer[k].own != nullptr;
    const bool two = m.semi || m.effect == 1 || with3d;
    const auto as = with3d && L.gpu && code ? (L.vis ? compose_as<true, true, true> : compose_as<true, true, false>)
                    : two                   ? (L.vis ? compose_as<true, false, true> : compose_as<true, false, false>)
                                            : (L.vis ? compose_as<false, false, true> : compose_as<false, false, false>);
    return as(L, m, out, code, aux);
}

// The scenery behind a scene in perspective, past the sides of the screen (a line of out, whose first pixel is the screen's): its map goes
// on there, or a picture of the screen's size is seen as in a mirror. Else nothing.
static void past_sides(Engine &e, int n, int line, u32 *out, int more, bool text, bool scenery) {
    if (!scenery) {
        for (int x = 0; x < more; x++) out[-1 - x] = 0, out[256 + x] = 0;
    } else if (text) {
        text_bg(e, n, line, out, -more, 0);
        text_bg(e, n, line, out, 256, 256 + more);
    } else {
        for (int x = 0; x < more; x++) out[-1 - x] = out[x], out[256 + x] = out[255 - x];
    }
}

// (cap: engine A's own picture, whatever the display shows, before the master brightness: what a capture takes)
// at: the line, and with more of the game asked for (Frame2D::around) those above the first (less than 0) and under the last
// the reference points of BG2 and BG3 before a line: the registers' at the first one, and each line's step added
static void affine_at(const Frame2D &d, bool a, int line) {
    Affine &af = aff[a ? 0 : 1];
    for (int n = 0; n < 2; n++) {
        s32 at[2];
        memcpy(at, d.io[0][a ? 0 : 1] + 0x28 + n * 0x10, 8);
        af.x[n] = (s32)((u32)at[0] << 4) >> 4, af.y[n] = (s32)((u32)at[1] << 4) >> 4;
        for (int l = 0; l < line; l++) {
            s16 step[4];
            memcpy(step, d.io[l][a ? 0 : 1] + 0x20 + n * 0x10, 8);
            af.x[n] += step[1], af.y[n] += step[3];
        }
    }
}

// the screen an engine is on (0 the top one)
static int shown_on(const Frame2D &f, bool a) { return a == ((f.powcnt[96] & 0x8000) != 0) ? 0 : 1; }

// on: the sprites of this line (sprite_lines)
static void render_engine(const Frame2D &d, bool a, int at, u32 *dst, u32 *aux, const u64 on[2], bool cap = false, Around ar = {}) {
    static thread_local u32 aux_none[k_wide];
    if (!aux) aux = aux_none;
    const int line = std::clamp(at, 0, 191), W = ar.w();
    const bool own = at == line;  // (the screen's)
    const bool past = ar.x || ar.y;
    const int more = ar.x ? k_around_x : 0;  // (worked with: a multiple of 4)
    const bool remembers = past && d.remember[shown_on(d, a)] && !cap;
    beyond2d::Beyond *const mem = remembers ? &memory_of(a) : nullptr;
    for (int x = 0; ar.x && x < ar.x; x++) dst[x] = dst[W - 1 - x] = 0xff000000u;
    if (!own)
        for (int x = 0; x < W; x++) dst[x] = 0xff000000u;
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
    if (at <= 0) affine_at(d, a, 0);
    const bool engine_on = a ? (d.powcnt[line] & 2) : (d.powcnt[line] & 0x200);
    const int dmode = cap ? 1 : (e.dispcnt >> 16) & 3;
    if (!own && (!engine_on || dmode != 1 || (e.dispcnt & 0x80))) return;
    dst += ar.x;  // (up to where the layers are put together: the screen's own part)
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
        alignas(16) static thread_local u32 bg[4][k_wide];  // (each thread its own: the two engines may be drawn at once)
        alignas(16) static thread_local u32 objc[k_wide];
        alignas(16) static thread_local u32 objp[k_wide];
        static thread_local u8 objw[k_wide];
        const int N = 256 + 2 * more;
        const int mode = e.dispcnt & 7;
        bool show[4];
        const u32 *bg0_3d = nullptr;
        static const u32 maybe3d[k_wide] = {};  // (the GPU's 3D: where it is, the 2D doesn't know)
        alignas(16) static thread_local u32 mid3d[k_wide];
        const bool g3 = a && (e.dispcnt & 8) && d.has3d && d.gpu3d;
        // with the GPU's 3D: where on this line it may be (elsewhere, none)
        const bool deep = g3 && past && d.deep3d;
        const bool wide3d = deep || (g3 && past && d.beside3d);  // (the GPU's picture goes on past the screen's edges)
        const int sx0 = !g3 ? 0 : own ? d.span3d[line][0] : wide3d ? 0 : 255, sx1 = !g3 ? 255 : own ? d.span3d[line][1] : wide3d ? 255 : 0;
        for (int n = 0; n < 4; n++) show[n] = (e.dispcnt >> (8 + n)) & 1;
        if (show[0]) {
            if (a && (e.dispcnt & 8) && d.has3d) bg0_3d = g3 ? maybe3d : d.fb3d + line * 256;
            if (g3 && sx0 > sx1 && !wide3d) show[0] = false, bg0_3d = nullptr;  // (the GPU's 3D: nothing on this line)
            if (bg0_3d && !g3 && past) {  // (the CPU's: the screen's part alone)
                if (own) memset(mid3d, 0, sizeof mid3d), memcpy(mid3d + more, bg0_3d, 1024), bg0_3d = mid3d;
                else bg0_3d = nullptr;
            }
            if (!bg0_3d && !(a && (e.dispcnt & 8)) && (own || (remembers && !deep))) text_bg(e, 0, line, bg[0] + more);
            else if (!bg0_3d) show[0] = false;
        }
        const int behind = deep && show[0] && bg0_3d ? e.rd16(0x08) & 3 : 4;  // (the backgrounds from this priority on are behind the scene)
        const bool flat = mem && !deep;
        // Neither a scene nor remembered: past the screen there are only the sprites that its edge cuts
        const bool cut_only = past && !deep && !flat;
        const bool any_sprite = sprites(e, at, objc + more, objp + more, objw + more, more, past, on);
        bool cut = false;
        if (cut_only) {
            u32 there = 0;
            for (int x = 0; x < more; x++) there |= objc[x] | objc[more + 256 + x];
            if (!own)
                for (int x = 0; x < 256; x++) there |= objc[more + x];
            cut = there != 0;
            if (!own && !cut) return;  // (black)
        }
        const bool sides_too = more && !(cut_only && !cut);  // (else the screen's part alone, as without all this)
        static thread_local u8 known_px[k_wide], known_one[k_wide];
        if (flat) memset(known_px, 0, sizeof known_px);
        // what the game showed there before: a background's, past the screen's edges
        auto before = [&](int n) {
            const beyond2d::Bg &b = mem->bg[n];
            const u32 *const map = a ? d.map_bgext_a : d.map_bgext_b;
            const bool last = n == mem->behind;  // (the one behind the others goes on behind them, where one of them is known)
            const int slot = n < 2 && (e.rd16(0x08 + n * 2) & 0x2000) ? n + 2 : n;
            const u32 m = map[slot];
            const bool ext = b.deep && (e.dispcnt >> 30 & 1);
            auto colour = [&](u16 te, u8 idx) -> u32 {
                u16 v = 0;
                if (b.row == 1) v = e.bgpal[idx];
                else if (!ext) v = e.bgpal[b.deep ? idx : (te >> 12) * 16 + idx];
                else if (m != ~0u) memcpy(&v, d.vram + m + ((te >> 12) * 256 + idx) * 2, 2);
                return OPAQUE | (v & 0x7fff);
            };
            memset(known_one, 0, sizeof known_one);
            const int parts[2][2] = {{-more, own ? 0 : 256 + more}, {own ? 256 : 0, own ? 256 + more : 0}};
            for (const auto &p : parts) mem->line(e, n, at, p[0], p[1], bg[n] + more, known_one + more, last, colour);
            for (int x = 0; x < N; x++) {
                if ((known_one[x] & 3) == 2 && !(known_px[x] & 1)) bg[n][x] = 0;
                known_px[x] |= known_one[x] & 5;
            }
        };
        auto nothing = [&](int n) {  // (of this background: not in what is past the screen on a line that isn't the screen's)
            if (own || flat || (n && (e.rd16(0x08 + n * 2) & 3) >= behind)) return false;
            return !(show[n] = false);
        };
        auto sides = [&](int n, bool text) {
            if (!past) return;
            if (flat && text) return;  // (all of them, the one behind last: below)
            const bool scenery = n && (e.rd16(0x08 + n * 2) & 3) >= behind;
            past_sides(e, n, line, bg[n] + more, more, text, scenery);
            if (!own && !scenery) memset(bg[n], 0, sizeof bg[n]);
        };
        if (show[0] && !bg0_3d) sides(0, true);
        if (show[1] && !nothing(1)) text_bg(e, 1, line, bg[1] + more), sides(1, true);
        for (int n = 2; n < 4; n++) {
            if (!show[n] || nothing(n)) continue;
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
            else if (kind == -1) text_bg(e, n, line, bg[n] + more), sides(n, true);
            else affine_bg(e, n, line, bg[n] + more, kind), sides(n, flat && mem->bg[n].on);
        }
        if (flat) {
            for (int n = 0; n < 4; n++)
                if (show[n] && mem->bg[n].on && !(n == 0 && bg0_3d) && n != mem->behind) before(n);
                else if (show[n] && !mem->bg[n].on && !(n == 0 && bg0_3d)) past_sides(e, n, line, bg[n] + more, more, false, false);
            if (mem->behind >= 0 && show[mem->behind] && !(mem->behind == 0 && bg0_3d)) before(mem->behind);
            if (!own)
                for (int n = 0; n < 4; n++)
                    if (show[n] && !mem->bg[n].on) memset(bg[n], 0, sizeof bg[n]);
        }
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
        // (the 3D by its own array; a layer with nothing on this line is left out)
        const int in = sides_too || !own ? 0 : more, lead = more - in;  // (what is left out of the line at its left)
        const bool alone = !past || (own && !lead);
        const int n_px = alone ? 256 : N;
        const auto empty = [&](const u32 *c) {
            u4 any = {};
            for (int x = 0; x < n_px; x += 4) any |= at4(c + x);
            return !some(any);
        };
        alignas(16) static thread_local u32 c3[k_wide], own3[k_wide];
        if (show[0] && bg0_3d) {
            if (g3) {  // (a GPU's: where it may be, opaque)
                const auto fill = [&](int from, int to, bool is3) {
                    for (int x = std::max(from, 0); x < std::min(to, n_px); x++) c3[x] = is3 ? OPAQUE : 0, own3[x] = is3 ? 0x1f000000u : 0;
                };
                fill(0, lead, wide3d), fill(lead, lead + 256, false), fill(lead + sx0, lead + sx1 + 1, true), fill(lead + 256, n_px, wide3d);
            } else {
                for (int x = 0; x < n_px; x += 4) {
                    const u4 c = at4(bg0_3d + in + x);
                    put4(own3 + x, c);
                    put4(c3 + x, is((c >> 24) != 0u) & ((u32)OPAQUE | ((c >> 3) & 31u) | ((c >> 11) & 31u) << 5 | ((c >> 19) & 31u) << 10));
                }
            }
        }
        Layer layer[8];
        int n_layers = 0;
        for (u32 p = 0; p < 4; p++) {
            if (any_sprite) layer[n_layers++] = {objc + in, nullptr, (int)p, 4};
            for (int n = 0; n < 4; n++) {
                if (!show[n] || (e.rd16(0x08 + n * 2) & 3) != p) continue;
                if (n == 0 && bg0_3d) layer[n_layers++] = {c3, own3, -1, 0};
                else if (!empty(bg[n] + in)) layer[n_layers++] = {bg[n] + in, nullptr, -1, (u32)n};
            }
        }
        // which layers each pixel lets through (the windows; the first one to hold it decides)
        alignas(16) static thread_local u32 vis_px[k_wide];
        u32 *const vis = vis_px + more;
        if (any_win) {
            for (int x = -more; x < 256 + more; x++) vis[x] = winout & 0x3f;
            if (winobj)
                for (int x = 0; x < 256; x++)
                    if (objw[more + x]) vis[x] = (winout >> 8) & 0x3f;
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
            for (int x = 0; x < more; x++) vis[-1 - x] = vis[0], vis[256 + x] = vis[255];
        }
        const bool told = !cap && !d.native3d;  // (how the 3D takes part in each pixel is wanted)
        alignas(16) static thread_local u32 out[k_wide], code[k_wide], mix[k_wide];
        u4 semi = {};  // (see-through sprites on this line)
        for (int x = 0; x < N && any_sprite; x += 4) semi |= at4(objc + x);
        const Mixing mx = {bldcnt, eva, evb, evy, effect, backdrop, some(semi & (u32)(OBJ_SEMI | OBJ_BITMAP))};
        const Layers ly = {n_px, n_layers, layer, objp + in, any_win ? vis_px + in : nullptr, g3};
        const bool two = told && show[0] && bg0_3d;
        compose(ly, mx, out, two ? code : nullptr, alone ? aux + ar.x : mix);
        if (alone) {
            for (int x = 0; x < 256; x += 4) put4(dst + x, at4(out + x) | (two ? at4(code + x) : u4{} + 0xff000000u));
        } else {  // the screen's part and what is asked for past it: black where there's nothing but the colour behind everything
            u32 *const to = dst - ar.x, *const ax = aux;
            const int side = more - ar.x;
            if (own) {  // (the screen's: as without all this)
                for (int x = more; x < more + 256; x += 4) put4(to + x - side, at4(out + x) | (two ? at4(code + x) : u4{} + 0xff000000u));
                memcpy(ax + ar.x, mix + more, 256 * 4);
            } else if (deep) {  // (a scene is everywhere)
                for (int x = more; x < more + 256; x += 4) put4(to + x - side, at4(out + x) | (two ? at4(code + x) : u4{} + 0xff000000u));
                memcpy(ax + ar.x, mix + more, 256 * 4);
            }
            for (int x = 0; x < W; x++) {
                if ((own || deep) && x == ar.x) x += 256;
                if (x >= W) break;
                const int i = side + x;
                const u32 c = two ? code[i] : 0xff000000u;
                bool any = deep || objc[i] || (flat && mem->back_seen && (known_px[i] & 1));
                for (int n = 0; n < 4 && !any; n++) any = show[n] && !(n == 0 && bg0_3d) && bg[n][i];
                to[x] = any ? out[i] | c : c & 0xff000000u;
                if (flat && (known_px[i] & 4) && c == 0xff000000u && !objc[i]) to[x] = 0xff000000u | scale8(to[x], 7);  // (dim: not seen yet)
                ax[x] = mix[i];
            }
        }
    }
bright:
    dst -= ar.x;
    if (d.native3d)
        for (int x = 0; x < W; x++) dst[x] |= 0xff000000u;
    if (!cap) {
    const u16 mb = e.rd16(0x6c);
    const int f = std::min(mb & 31, 16), m = mb >> 14;
    const bool lit = f && (m == 1 || m == 2);
    const u32 lit_code = lit ? (u32)(m << 5 | f) << 24 : 0;  // (for the GPU's mix, in aux's alpha)
    for (int x = 0; x < W; x++) {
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
    for (int n = 0; n < 2 && own; n++) {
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

void gpu2d_sent(Ds &d, u32 to, u32 n) {
    Sent2D &s = *d.sent;
    if (d.vcount >= 192) return;
    const bool pal = to >> 24 == 5;
    while (n) {
        const u32 k = std::min(n, 0x400 - (to & 0x3ff));
        const u8 *from = pal ? d.palette + (to & 0x7ff) : d.c9.pt[to >> 12];
        if (from && !pal) from += to & 0xfff;
        if (from) {
            if (s.count >= (int)std::size(s.one) || s.used + k > sizeof s.data) return;  // (more than any picture needs)
            const u32 part = (to >> 21) & 7;  // (A's backgrounds, B's, A's sprites, B's; from 4 on, a bank that A shows as it is)
            s.one[s.count++] = {(u8)d.vcount, (u8)(pal ? (to >> 10) & 1 : part < 4 ? part & 1 : 0), pal, (u32)(from - (pal ? d.palette : d.vram)), k, s.used};
            memcpy(s.data + s.used, from, k);
            s.used += k;
        }
        to += k, n -= k;
    }
}

namespace {
// An engine's memory at each line of a frame, for games that send it while the picture is shown (Sent2D): as it was before the first
// line, then each piece again at its line. The two engines' memories are apart: each may be at a line of its own.
class Sending {
public:
    Sending(const Frame2D &frame, bool a) : f(const_cast<Frame2D &>(frame)), engine(a ? 0 : 1) {
        for (int k = f.sent.count - 1; k >= 0; k--) turn(k);
    }
    ~Sending() { upto(1000); }
    void upto(int line) {  // what was sent before that line
        for (; next < f.sent.count && f.sent.one[next].line < line; next++) turn(next);
    }
    static bool any(const Frame2D &f, bool a) {
        for (int k = 0; k < f.sent.count; k++)
            if (f.sent.one[k].engine == (a ? 0 : 1)) return true;
        return false;
    }

private:
    void turn(int k) {  // what is there, and what was before
        const Sent2D::One &o = f.sent.one[k];
        if (o.engine != engine) return;
        u8 *const p = (o.palette ? f.palette : f.vram) + o.at;
        std::swap_ranges(p, p + o.n, f.sent.data + o.data);
    }
    Frame2D &f;
    const int engine;
    int next = 0;
};
}  // namespace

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
    static thread_local u64 on[192 + 2 * k_around_y][2];
    if (use_a && !only3d) sprite_lines(f.oam, on);
    std::optional<Sending> sending;
    if (use_a && !only3d && Sending::any(f, true)) sending.emplace(f, true);
    for (int y = 0; y < h; y++) {
        if (sending) sending->upto(y);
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
                render_engine(f, true, y, line, nullptr, on[y + k_around_y], true);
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
    // (a bank no processor can write in, the 3D's textures or what isn't in use, stays as it was copied)
    static const u32 k_at[10] = {0, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xa0000, 0xa4000};
    for (int b = 0; b < 9; b++) {
        if (!(d.banks_open >> b & 1) && f.vram_stamp[b] == d.bank_stamp[b]) continue;
        memcpy(f.vram + k_at[b], d.vram + k_at[b], k_at[b + 1] - k_at[b]);
        f.vram_stamp[b] = d.bank_stamp[b];
    }
    memcpy(f.map_lcdc, d.map_lcdc, sizeof f.map_lcdc);
    memcpy(f.map_bga, d.map_bga, sizeof f.map_bga);
    memcpy(f.map_bgb, d.map_bgb, sizeof f.map_bgb);
    memcpy(f.map_obja, d.map_obja, sizeof f.map_obja);
    memcpy(f.map_objb, d.map_objb, sizeof f.map_objb);
    memcpy(f.map_bgext_a, d.map_bgext_a, sizeof f.map_bgext_a);
    memcpy(f.map_bgext_b, d.map_bgext_b, sizeof f.map_bgext_b);
    f.map_objext_a = d.map_objext_a, f.map_objext_b = d.map_objext_b;
    f.sent.count = d.sent->count, f.sent.used = d.sent->used;
    if (f.sent.count) memcpy(f.sent.one, d.sent->one, f.sent.count * sizeof f.sent.one[0]), memcpy(f.sent.data, d.sent->data, f.sent.used);
    d.sent->count = 0, d.sent->used = 0;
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
    f.around[0] = d.around[0], f.around[1] = d.around[1];
    f.remember[0] = d.remember[0], f.remember[1] = d.remember[1];
    f.deep3d = l3 && f.gpu3d && gpu3d_deep();
    f.beside3d = l3 && f.gpu3d && gpu3d_beside();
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
    else {
        u32 *const out[2] = {d.fb[0], d.fb[1]};
        gpu2d_render(f, out);
    }
}

void gpu2d_capture(Ds &d) {
    Frame2D &f = *d.f2d;
    if (!f.cap) return;
    capture(d, f, f.cap, f.cap_3d ? f.fb3d : nullptr);
    f.cap = 0;
    __atomic_store_n(&d.cap_done, 1, __ATOMIC_RELEASE);
}

// The backgrounds of an engine for this frame, and what they show kept (beyond2d.h), before its lines are drawn
static void remember(const Frame2D &f, bool a) {
    beyond2d::Beyond &mem = memory_of(a);
    mem.frames++;
    Engine e;
    e.d = &f, e.a = a;
    e.bgmap = a ? f.map_bga : f.map_bgb, e.bgpieces = a ? 32 : 8;
    e.io = f.io[96][a ? 0 : 1];
    e.dispcnt = e.rd32(0);
    const int mode = e.dispcnt & 7;
    const bool shown = (e.dispcnt >> 16 & 3) == 1 && !(e.dispcnt & 0x80) && (f.powcnt[96] & (a ? 2 : 0x200)) && !(a && f.deep3d);
    mem.behind = -1;
    for (int n = 0; n < 4; n++) {
        beyond2d::Bg &b = mem.bg[n];
        b.row = 0;
        // (those that can be turned: maps of tiles only, 16 bits each or 8)
        const u16 c96 = e.rd16(0x08 + n * 2);
        if (n == 2 ? mode == 2 || mode == 4 || mode == 5 : n == 3 && mode >= 1 && mode <= 5)
            b.row = n == 2 ? (mode == 5 ? 2 : 1) : mode <= 2 ? 1 : 2;
        if (b.row == 2 && (c96 & 0x80)) b.row = 0;  // (a bitmap)
        const bool text = n < 2 ? !(n == 0 && a && (e.dispcnt & 8)) : n == 2 ? mode == 0 || mode == 1 || mode == 3 : mode == 0;
        b.on = shown && (text || b.row) && mode < 6 && (e.dispcnt >> (8 + n) & 1);
        if (!b.on) continue;
        auto io16 = [&](int y, u32 o) {
            u16 v;
            memcpy(&v, f.io[y][a ? 0 : 1] + o, 2);
            return v;
        };
        if (b.row) {
            const u32 at = 0x20 + (n - 2) * 0x10;
            const int side = 16 << (c96 >> 14), px = side * 8;
            s32 rx, ry;
            memcpy(&rx, f.io[0][a ? 0 : 1] + at + 8, 4), memcpy(&ry, f.io[0][a ? 0 : 1] + at + 12, 4);
            const int x = (s32)((u32)rx << 4) >> 12, y = (s32)((u32)ry << 4) >> 12;
            for (int k = 0; k < 192; k += 8)
                if (io16(k, at) != 256 || io16(k, at + 2) || io16(k, at + 4) || io16(k, at + 6) != 256) b.on = false;  // (turned, or of another size)
            if (!(c96 & 0x2000) && (x < 0 || y < 0 || x + 256 > px || y + 192 > px)) b.on = false;  // (more than its map is seen)
            if (!b.on) continue;
            b.prio = c96 & 3, b.mw = b.mh = side, b.deep = true, b.sx = x & (px - 1), b.sy = y & (px - 1);
            b.chars = ((c96 >> 2) & 15) * 0x4000 + (a ? ((e.dispcnt >> 24) & 7) * 0x10000 : 0);
            b.screen = ((c96 >> 8) & 31) * 0x800 + (a ? ((e.dispcnt >> 27) & 7) * 0x10000 : 0);
            for (int k = 0; k < 192; k++) b.h[k] = (u16)b.sx, b.v[k] = (u16)b.sy, b.good[k] = io16(k, 1) >> n & 1;
            if (mem.behind < 0 || b.prio >= mem.bg[mem.behind].prio) mem.behind = n;
            mem.learn(e, n);
            continue;
        }
        u16 cnt[192];
        for (int y = 0; y < 192; y++) cnt[y] = io16(y, 0x08 + n * 2), b.h[y] = io16(y, 0x10 + n * 4) & 511, b.v[y] = io16(y, 0x12 + n * 4) & 511;
        int best = 0, best_n = 0;  // the scroll most of its lines have
        for (int y = 0; y < 192 && best_n <= 24; y += 4) {
            int same = 0;
            for (int k = 0; k < 192; k += 4) same += b.h[k] == b.h[y] && b.v[k] == b.v[y] && cnt[k] == cnt[y];
            if (same > best_n) best_n = same, best = y;
        }
        const u16 c = cnt[best];
        for (int y = 0; y < 192; y++) b.good[y] = b.h[y] == b.h[best] && b.v[y] == b.v[best] && cnt[y] == c && (io16(y, 1) >> n & 1);
        b.prio = c & 3, b.mw = c & 0x4000 ? 64 : 32, b.mh = c & 0x8000 ? 64 : 32, b.deep = c & 0x80;
        b.sx = b.h[best] & (b.mw * 8 - 1), b.sy = b.v[best] & (b.mh * 8 - 1);
        b.chars = ((c >> 2) & 15) * 0x4000 + (a ? ((e.dispcnt >> 24) & 7) * 0x10000 : 0);
        b.screen = ((c >> 8) & 31) * 0x800 + (a ? ((e.dispcnt >> 27) & 7) * 0x10000 : 0);
        if (mem.behind < 0 || b.prio >= mem.bg[mem.behind].prio) mem.behind = n;
        mem.learn(e, n);
    }
    mem.trim();
}

// The lines of a frame, by pieces: whoever has time takes the next one, of its own engine first
constexpr int k_piece = 16, k_first = -k_around_y, k_last = 192 + k_around_y;
static bool keeps(const Frame2D &f, bool a) {
    const int s = shown_on(f, a);
    return f.remember[s] && (f.around[s].x || f.around[s].y);
}

void Share2D::begin(const Frame2D &frame, u32 *const o[2], u32 *const x[2]) {
    f = &frame, has_aux = x != nullptr;
    for (int s = 0; s < 2; s++) out[s] = o[s], aux[s] = x ? x[s] : nullptr;
    for (int e = 0; e < 2; e++) sprite_lines(frame.oam + e * 0x400, on[e]);
    for (int e = 0; e < 2; e++) next[e] = k_first, ready[e] = keeps(frame, e == 0) ? 0 : 2, sends[e] = Sending::any(frame, e == 0);
}

void Share2D::work(bool a_first) {
    for (;;) {
        bool any = false;
        for (int k = 0; k < 2 && !any; k++) {
            const int e = a_first ? k : 1 - k;
            const bool a = e == 0;
            int was = 0;
            if (ready[e].compare_exchange_strong(was, 1)) remember(*f, a), ready[e] = 2;  // (its memory first: beyond2d.h)
            else if (was == 1) continue;  // (another is at it, and goes on with its lines)
            const int piece = sends[e] ? k_last - k_first : k_piece;  // (whole, when its memory is another at each line)
            const int from = next[e].fetch_add(piece);
            if (from >= k_last) continue;
            any = true;
            bool in_step = false;
            std::optional<Sending> sending;
            if (sends[e]) sending.emplace(*f, a);
            for (int line = from; line < from + piece; line++) {
                if (sending) sending->upto(std::min(line, 192));
                // POWCNT1 bit 15: engine A on the top screen
                const bool a_top = f->powcnt[std::clamp(line, 0, 191)] & 0x8000;
                const int s = a == a_top ? 0 : 1;
                const Around &ar = f->around[s];
                if (line < -ar.y || line >= 192 + ar.y) {
                    in_step = false;
                    continue;
                }
                if (!in_step) affine_at(*f, a, std::clamp(line, 0, 192)), in_step = true;
                const int at = (line + ar.y) * ar.w();
                render_engine(*f, a, line, out[s] + at, has_aux ? aux[s] + at : nullptr, on[e][line + k_around_y], false, ar);
            }
        }
        if (!any) return;
    }
}

void Share2D::end() {
    for (const bool a : {true, false}) {
        if (!keeps(*f, a)) continue;
        // is the colour behind everything seen? (Many games never let it be, and it is any)
        const int s = shown_on(*f, a);
        const Around &ar = f->around[s];
        const u32 back = rgb(*(const u16 *)(f->palette + (a ? 0 : 0x400)) & 0x7fff) & 0xffffff;
        int seen = 0;
        for (int y = 0; y < 192; y += 4)
            for (int x = y & 7; x < 256; x += 8) seen += (out[s][(y + ar.y) * ar.w() + ar.x + x] & 0xffffff) == back;
        memory_of(a).back_seen = seen > 48 * 32 / 50;
    }
}

void gpu2d_render(const Frame2D &f, u32 *const out[2], u32 *const aux[2]) {
    Share2D all;
    all.begin(f, out, aux);
    all.work(true);
    all.end();
}

}  // namespace ds
