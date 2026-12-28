// The Game Boy's picture. A line is drawn as far as the moment something about it changes, so changes in its middle show where they should.
#include "gb.h"
#include "wide.h"

#include <algorithm>

namespace gbx {

namespace {
void sprite_line(Gb &g) {
    GbState &s = g.s;
    auto &o = g.sprites;
    memset(o.colour, 0, sizeof o.colour);
    const u8 lcdc = s.io[0x40];
    const int tall = lcdc & 4 ? 16 : 8;
    u8 order[10];
    memcpy(order, s.spr, sizeof order);
    if (!g.cgb)  // the leftmost in front, on the first console
        std::stable_sort(order, order + s.n_spr, [&](u8 a, u8 b) { return s.oam[a * 4 + 1] < s.oam[b * 4 + 1]; });
    for (u32 k = 0; k < s.n_spr; k++) {
        const u8 *e = s.oam + order[k] * 4;
        int row = (int)s.line + 16 - e[0];
        if (e[3] & 0x40) row = tall - 1 - row;
        const u32 tile = tall == 16 ? (e[2] & 0xfe) + (row >> 3) : e[2];
        const u8 *t = s.vram[g.cgb && (e[3] & 8) ? 1 : 0] + tile * 16 + (row & 7) * 2;
        for (int i = 0; i < 8; i++) {
            const int x = e[1] - 8 + i;
            if (x < 0 || x >= 160 || o.colour[x]) continue;
            const int b = e[3] & 0x20 ? i : 7 - i;
            const u8 c = (u8)((t[0] >> b & 1) | (t[1] >> b & 1) << 1);
            if (!c) continue;
            o.colour[x] = c, o.pal[x] = g.cgb ? e[3] & 7 : e[3] >> 4 & 1, o.behind[x] = e[3] >> 7;
        }
    }
}
}  // namespace

u32 gb_find_sprites(Gb &g) {
    GbState &s = g.s;
    const u8 lcdc = s.io[0x40];
    const int tall = lcdc & 4 ? 16 : 8;
    s.n_spr = 0;
    for (int i = 0; i < 40 && s.n_spr < 10; i++) {
        const int row = (int)s.line + 16 - s.oam[i * 4];
        if (row >= 0 && row < tall) s.spr[s.n_spr++] = (u8)i;
    }
    if (s.io[0x4a] == s.line) s.wy_hit = true;
    s.drawn = 0;
    u32 len = 172 + (s.io[0x43] & 7);
    if ((lcdc & 0x20) && s.wy_hit && s.io[0x4b] < 167) len += 6;
    if (lcdc & 2)
        for (u32 k = 0; k < s.n_spr; k++) {  // (each waits for the background's fetch, then takes six)
            const u32 x = s.oam[s.spr[k] * 4 + 1];
            if (x < 168) len += 6 + (5 - std::min<u32>(5, (x + s.io[0x43]) & 7));
        }
    if (!g.skip_picture) sprite_line(g);
    return std::min(len, 289u);
}

void gb_draw_to(Gb &g, int to) {
    GbState &s = g.s;
    to = std::min(to, 160);
    int x = s.drawn;
    if (to <= x) return;
    s.drawn = to;
    if (g.skip_picture || s.line >= 144) return;
    if (g.wide && to == 160) g.wide->line(g, s.line);
    const u8 lcdc = s.io[0x40], scx = s.io[0x43];
    const int wx = s.io[0x4b] - 7;
    const bool win = (lcdc & 0x20) && s.wy_hit && wx < 160 && (g.cgb || (lcdc & 1));
    u32 *out = g.pic[g.drawing][s.line];
    const auto &o = g.sprites;
    const bool objs = lcdc & 2, bg_on = g.cgb || (lcdc & 1);
    u8 lo = 0, hi = 0, attr = 0;
    int have = -1;  // the tile's column held
    for (; x < to; x++) {
        const bool in = win && x >= wx;
        const u32 px = in ? (u32)(x - wx) : (x + scx) & 255u;
        const u32 py = in ? s.win_line : (s.line + s.io[0x42]) & 255u;
        const int tag = (int)(px >> 3) | (in ? 256 : 0);
        if (tag != have) {
            have = tag;
            const u32 map = 0x1800 + (lcdc & (in ? 0x40 : 8) ? 0x400 : 0) + (py >> 3 & 31) * 32 + (px >> 3 & 31);
            const u8 t = s.vram[0][map];
            attr = g.cgb ? s.vram[1][map] : 0;
            const u32 row = attr & 0x40 ? 7 - (py & 7) : py & 7;
            const u32 at = (lcdc & 0x10 ? t * 16 : 0x1000 + (s8)t * 16) + row * 2;
            const u8 *v = s.vram[attr >> 3 & 1];
            lo = v[at], hi = v[at + 1];
        }
        const u32 b = attr & 0x20 ? px & 7 : 7 - (px & 7);
        u32 c = bg_on ? (lo >> b & 1) | (hi >> b & 1) << 1 : 0;
        u32 rgb;
        const u8 oc = objs ? o.colour[x] : 0;
        const bool sprite = oc && (!c || (g.cgb && !(lcdc & 1)) || !(o.behind[x] || (attr & 0x80)));
        if (g.cgb) rgb = g.colours[ld<u16>(sprite ? s.obj_pal + o.pal[x] * 8 + oc * 2 : s.bg_pal + (attr & 7) * 8 + c * 2) & 0x7fff];
        else if (sprite) rgb = g.shades[4 + 4 * o.pal[x] + (s.io[0x48 + o.pal[x]] >> (oc * 2) & 3)];
        else rgb = g.shades[bg_on ? s.io[0x47] >> (c * 2) & 3 : 0];
        out[x] = rgb;
    }
}

}  // namespace gbx
