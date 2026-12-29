// What a flat game showed before, around its screens (an option: Frame2D::remember). A DS keeps in memory little more of a background than
// its screen shows, and the game puts each piece there as its camera comes near. So the pieces of every background made of tiles are kept
// as they go by, by their place in that background's own world (its scroll added up), and gpu2d.cpp takes from here what is past the
// screen's edges. Toronja's games for the Advance do the same (port/gba/wide.h there); it is a guess and can't be more:
//   - what wasn't seen yet is black, or dim where only what is behind it is known; what was is as it was then, in today's colours; tiles whose
//     pictures change go on changing;
//   - a background that moves and never gets new pieces repeats; the one behind all others goes on behind them;
//   - after a cut or a door another map begins, and the ones before are known again when they come back;
//   - of the sprites, those that the edge cuts are seen whole (gpu2d.cpp's sprites).
// One of these for each engine, each used by whatever thread draws that engine.
#pragma once
#include "ds.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace ds::beyond2d {

constexpr int k_side = 16;       // a chunk's tiles, each way
constexpr int k_chunks = 480;    // of them for an engine at most (about 9 MB)
constexpr int k_w = 256, k_h = 192;

struct Tile {
    u32 look = 0;  // of its pixels and its map entry; 0: not known
    u16 entry = 0, gen = 0;
    u8 px[64];     // its colours' numbers, turned as the entry says; 0: see-through
};
struct Chunk { Tile t[k_side * k_side]; };
struct Map {
    std::unordered_map<u32, std::unique_ptr<Chunk>> chunks;
    bool streamed = false;                           // (it gets new pieces as it moves)
    int min_x = 0, max_x = 0, min_y = 0, max_y = 0;  // where the camera has been
    u32 used = 0;
    int known = 0;
};
struct Undo {
    int x, y;
    Tile was;
    u32 frame;
};
// a background as this frame has it
struct Bg {
    bool on = false, deep = false;   // (deep: 256 colours)
    int row = 0;                     // a background of those that can be turned, and isn't: its map's bytes for a tile (1 or 2); 0: a text one
    int prio = 0, mw = 32, mh = 32;  // its map, in tiles
    int sx = 0, sy = 0;              // the scroll most of its lines have
    u32 chars = 0, screen = 0;
    bool good[k_h];                  // the lines that have it
    u16 h[k_h], v[k_h];              // each line's
};
struct Layer {
    std::vector<std::unique_ptr<Map>> maps;  // the first is where the game is now
    std::vector<Undo> undo;
    std::vector<u16> screen;
    std::vector<u32> last = std::vector<u32>(1024);
    u16 gen[1024] = {};
    bool moving[1024] = {};                  // a tile whose picture changes
    int x = 0, y = 0, sx = 0, sy = 0;        // the camera in the map; the scroll it was from
    int past_x = 0, past_y = 0;              // tiles the map is ahead of the console's, whose game scrolls by a tile or two and then writes it
    bool rewrites = false;                   // all again, moved
    bool has = false;
    u32 began = 0, moved_at = 0;
    float drift = 0;
    void restart() { maps.clear(), undo.clear(), has = rewrites = false, past_x = past_y = 0, drift = 0; }
};

static inline u32 mix32(u64 h) { return h *= 0x9e3779b97f4a7c15ull, (u32)(h >> 32) ^ (u32)h; }
static inline int down8(int a) { return a >> 3; }

// E: gpu2d.cpp's Engine (bg16 and bgp: the memory its backgrounds are in)
struct Beyond {
    Layer layers[4];
    Bg bg[4];
    u32 frames = 0;
    int chunks = 0;
    int behind = -1;         // the background behind all others
    bool back_seen = false;  // the colour behind everything is seen in the game's own picture

    static u32 key(int cx, int cy) { return (u32)(cx & 0xffff) << 16 | (cy & 0xffff); }
    static const Tile *find(const Map &m, int x, int y) {
        const auto it = m.chunks.find(key(x >> 4, y >> 4));
        if (it == m.chunks.end()) return nullptr;
        const Tile &t = it->second->t[(y & 15) * k_side + (x & 15)];
        return t.look ? &t : nullptr;
    }
    Tile &at(Map &m, int x, int y) {
        std::unique_ptr<Chunk> &c = m.chunks[key(x >> 4, y >> 4)];
        if (!c) c = std::make_unique<Chunk>(), chunks++;
        return c->t[(y & 15) * k_side + (x & 15)];
    }
    void forget() {
        for (Layer &l : layers) l = Layer();
        chunks = 0;
    }

    template <class E> static u16 entry(const E &e, const Bg &b, int mx, int my) {
        if (b.row) {
            const u32 at = b.screen + (u32)(my * b.mw + mx) * b.row;
            return b.row == 2 ? e.bg16(at) : e.bg8(at);
        }
        u32 blk = mx >= 32 ? 1 : 0;
        if (my >= 32) blk += b.mw == 64 ? 2 : 1;
        return e.bg16(b.screen + blk * 0x800 + (u32)((my & 31) * 32 + (mx & 31)) * 2);
    }
    template <class E> static u32 raw(const E &e, const Bg &b, u16 te) {
        const int size = b.deep ? 64 : 32;
        const u8 *p = e.bgp(b.chars + (te & 1023) * size);
        if (!p) return 1;
        u64 h = 0, v;
        for (int i = 0; i < size; i += 8) memcpy(&v, p + i, 8), h = (h ^ v) * 0x9e3779b97f4a7c15ull, h ^= h >> 29;
        return (u32)h;
    }
    template <class E> static void pixels(const E &e, const Bg &b, u16 te, u8 *px) {
        const u8 *p = e.bgp(b.chars + (te & 1023) * (b.deep ? 64 : 32));
        if (!p) return (void)memset(px, 0, 64);
        const int fx = te & 0x400 ? 7 : 0, fy = te & 0x800 ? 7 : 0;
        for (int i = 0; i < 64; i++) {
            const int x = (i & 7) ^ fx, y = (i >> 3) ^ fy;
            px[i] = b.deep ? p[y * 8 + x] : p[y * 4 + (x >> 1)] >> (x & 1 ? 4 : 0) & 15;
        }
    }

    // is what is seen a part of that map, and where?
    static bool match(const Map &m, const std::vector<Tile> &seen, const std::vector<s16> &px, const std::vector<s16> &py, int *dx, int *dy) {
        std::unordered_map<u32, int> count;
        for (const Tile &t : seen) count[t.look]++;
        size_t pick[5];  // (a few of the tiles there are least of)
        int n = 0;
        for (int most = 1; most <= 3 && n < 5; most++)
            for (size_t i = 0; i < seen.size() && n < 5; i += 1 + seen.size() / 97)
                if (count[seen[i].look] == most) pick[n++] = i;
        std::unordered_map<u64, int> votes;
        u64 best = 0;
        int best_n = 0;
        for (const auto &[k, c] : m.chunks) {
            const int cx = (s16)(k >> 16) * k_side, cy = (s16)(k & 0xffff) * k_side;
            for (int i = 0; i < k_side * k_side; i++) {
                const u32 look = c->t[i].look;
                if (!look) continue;
                for (int p = 0; p < n; p++) {
                    if (seen[pick[p]].look != look) continue;
                    const u64 v = (u64)(u32)(cx + (i & 15) - px[pick[p]]) << 32 | (u32)(cy + (i >> 4) - py[pick[p]]);
                    const int now = ++votes[v];
                    if (now > best_n) best_n = now, best = v;
                }
            }
        }
        if (!best_n) return false;
        const int x = (int)(u32)(best >> 32), y = (int)(u32)best;
        int known = 0, same = 0;
        for (size_t i = 0; i < seen.size(); i++)
            if (const Tile *t = find(m, x + px[i], y + py[i])) known++, same += t->look == seen[i].look;
        if (known * 3 < (int)seen.size() || same * 100 < known * 82) return false;
        *dx = x, *dy = y;
        return true;
    }

    template <class E> void learn(const E &e, int n) {
        Layer &l = layers[n];
        const Bg &b = bg[n];
        auto wrapped = [](int d, int size) { return ((d + size / 2) & (size - 1)) - size / 2; };
        int dx = 0, dy = 0;
        if (l.has) dx = wrapped(b.sx - l.sx, b.mw * 8), dy = wrapped(b.sy - l.sy, b.mh * 8);
        else l.x = b.sx, l.y = b.sy, l.past_x = l.past_y = 0;
        l.sx = b.sx, l.sy = b.sy;
        if (dx || dy) l.moved_at = frames;
        int x = l.x + dx, y = l.y + dy, tx = down8(x), ty = down8(y);
        static thread_local std::vector<Tile> seen;
        static thread_local std::vector<s16> px, py;
        seen.clear(), px.clear(), py.clear();
        u32 first = 0;
        int others = 0;
        // (the columns wholly on the screen, then those an edge cuts: what a game writes over a column that is going out, for the one coming in
        // on the other side, isn't what was there)
        for (int j = 0, cut = 0; cut < 2; ++j > k_h / 8 ? j = 0, cut++ : 0) {
            const int top = (ty + j) * 8 - y;
            if (top >= k_h) continue;
            bool good = true;
            for (int k = std::max(0, top); k < std::min(k_h, top + 8); k++) good &= b.good[k];
            if (!good) continue;
            for (int i = 0; i <= k_w / 8; i++) {
                const int left = (tx + i) * 8 - x;
                if (left >= k_w || (left < 0 || left > k_w - 8) != cut) continue;
                Tile t;
                t.entry = entry(e, b, (tx + i - l.past_x) & (b.mw - 1), (ty + j - l.past_y) & (b.mh - 1));
                const u32 num = t.entry & 1023, sum = raw(e, b, t.entry);
                if (cut && !l.moving[num] && !l.maps.empty())
                    if (const Tile *was = find(*l.maps[0], tx + i, ty + j); was && was->look && (was->entry != t.entry || l.last[num] != sum)) {
                        if (l.last[num] != sum) l.gen[num]++, l.last[num] = sum;
                        continue;
                    }
                if (l.last[num] != sum) {  // its picture changed: it moves where it was, or it is another in its place
                    const Tile *was = l.maps.empty() ? nullptr : find(*l.maps[0], tx + i, ty + j);
                    if (was && was->entry == t.entry && l.last[num]) l.moving[num] = true;
                    else l.gen[num]++, l.moving[num] = false;
                    l.last[num] = sum;
                }
                t.gen = l.gen[num];
                t.look = mix32((u64)sum << 16 ^ (t.entry & 0xfc00)) | 1;
                if (l.moving[num]) t.look = mix32(t.entry) | 1;  // (whichever of its pictures)
                if (seen.empty()) first = t.look;
                others += t.look != first;
                seen.push_back(t), px.push_back((s16)i), py.push_back((s16)j);
            }
        }
        if (others < 6) return;  // (nothing on it)
        const int all = (int)seen.size();
        if (l.maps.empty()) l.maps.push_back(std::make_unique<Map>()), l.began = frames;
        Map *cur = l.maps[0].get();
        const auto not_there = [&](int kx, int ky, size_t step) {
            int n = 0;
            for (size_t i = 0; i < seen.size(); i += step)
                if (const Tile *t = find(*cur, tx + kx + px[i], ty + ky + py[i])) n += t->look != seen[i].look && !(t->entry == seen[i].entry && t->gen == seen[i].gen);
            return n;
        };
        int other = not_there(0, 0, 1);
        if (other >= 2 && l.has && (std::abs(dx) >= 5 || std::abs(dy) >= 5)) {  // (or is it the map that moved, and the scroll that went back?)
            int best = other, bx = 0, by = 0;
            for (int ky = -4; ky <= 4; ky++)
                for (int kx = -4; kx <= 4; kx++) {
                    if ((!kx && !ky) || (kx && std::abs(dx + kx * 8) > std::min(12, std::abs(dx))) || (ky && std::abs(dy + ky * 8) > std::min(12, std::abs(dy)))) continue;
                    if (not_there(kx, ky, 5) * 5 > best + 10) continue;
                    if (const int n = not_there(kx, ky, 1); n < best) best = n, bx = kx, by = ky;
                }
            if (best * 4 <= other) x += bx * 8, y += by * 8, tx += bx, ty += by, l.past_x += bx, l.past_y += by, l.rewrites = true, other = best;
        }
        l.drift = l.drift * 0.93f + other;
        const bool jump = l.has && (std::abs(dx) > 40 || std::abs(dy) > 40);
        const bool change = cur->known && (other * 100 > all * 40 || l.drift > all * 0.6f || (jump && other * 100 > all * 12));
        const bool look_again = !change && l.maps.size() > 1 && frames - l.began < 120 && (frames - l.began) % 20 == 10;
        l.x = x, l.y = y, l.has = true;
        int nx = tx, ny = ty;
        if (change || look_again) {
            int fx = 0, fy = 0;
            size_t found = l.maps.size();
            for (size_t i = change ? 0 : 1; i < l.maps.size() && found == l.maps.size(); i++)
                if (match(*l.maps[i], seen, px, py, &fx, &fy) && (l.rewrites || (!((fx - tx) & (b.mw - 1)) && !((fy - ty) & (b.mh - 1))))) found = i;
            if (change)  // (what of the new place went into the old one's map)
                for (size_t i = l.undo.size(); i--;)
                    if (frames - l.undo[i].frame < 45) at(*cur, l.undo[i].x, l.undo[i].y) = l.undo[i].was;
            if (found < l.maps.size()) {
                if (found) {
                    if (!change) chunks -= (int)cur->chunks.size(), l.maps.erase(l.maps.begin()), found--;  // (the one just begun is that one)
                    std::rotate(l.maps.begin(), l.maps.begin() + (long)found, l.maps.begin() + (long)found + 1);
                }
                nx = fx, ny = fy, l.x += (fx - tx) * 8, l.y += (fy - ty) * 8, l.past_x += fx - tx, l.past_y += fy - ty;
                l.drift = 0, l.undo.clear();
            } else if (change) {
                l.maps.insert(l.maps.begin(), std::make_unique<Map>());
                l.began = frames;
                if (l.maps.size() > 24) chunks -= (int)l.maps.back()->chunks.size(), l.maps.pop_back();
                l.drift = 0, l.undo.clear();
            }
            cur = l.maps[0].get();
        }
        cur->used = frames;
        if (!cur->known) cur->min_x = cur->max_x = l.x, cur->min_y = cur->max_y = l.y;
        cur->min_x = std::min(cur->min_x, l.x), cur->max_x = std::max(cur->max_x, l.x);
        cur->min_y = std::min(cur->min_y, l.y), cur->max_y = std::max(cur->max_y, l.y);
        for (size_t i = 0; i < seen.size(); i++) {
            Tile &t = at(*cur, nx + px[i], ny + py[i]);
            if (t.look == seen[i].look && t.entry == seen[i].entry && t.gen == seen[i].gen) continue;
            if (t.look && t.look != seen[i].look) l.undo.push_back({nx + px[i], ny + py[i], t, frames});
            if (!t.look) cur->known++;
            t = seen[i];
            pixels(e, b, t.entry, t.px);
        }
        if (l.undo.size() > 3000 || (!l.undo.empty() && frames - l.undo.front().frame > 200)) {
            l.undo.erase(std::remove_if(l.undo.begin(), l.undo.end(), [&](const Undo &u) { return frames - u.frame > 45; }), l.undo.end());
            if (l.undo.size() > 6000) l.undo.clear();
        }
        // does it get new pieces as it moves?
        const size_t size = (size_t)b.mw * b.mh;
        if (l.screen.size() != size) l.screen.assign(size, 0);
        int fresh = 0;
        for (int j = 0; j < b.mh; j++)
            for (int i = 0; i < b.mw; i++) {
                const u16 te = entry(e, b, i, j);
                u16 &was = l.screen[(size_t)(j * b.mw + i)];
                fresh += was != te, was = te;
            }
        if (fresh >= 12 && frames - l.moved_at < 10 && frames - l.began > 2) cur->streamed = true;
    }

    // too many: the places left longest ago go; one enormous place begins again
    void trim() {
        while (chunks > k_chunks) {
            Layer *from = nullptr;
            size_t which = 0;
            u32 oldest = ~0u;
            for (Layer &l : layers)
                for (size_t i = 1; i < l.maps.size(); i++)
                    if (l.maps[i]->used < oldest) oldest = l.maps[i]->used, from = &l, which = i;
            if (!from) return forget();
            chunks -= (int)from->maps[which]->chunks.size();
            from->maps.erase(from->maps.begin() + (long)which);
        }
    }

    // One background past the screen's edges on a line (y: the screen's, or above or under it), x0 to x1 of it into out (out[0]: the
    // screen's first pixel): its pixels, colour(entry, number) of each. known: 1 where its map is known, see-through or not, and 2 where it
    // isn't and the console's own map was taken, begun again (repeat: asked for); 4: this one gets new pieces and hasn't had that one
    template <class E, class C> void line(const E &e, int n, int y, int x0, int x1, u32 *out, u8 *known, bool repeat, C &&colour) const {
        const Bg &b = bg[n];
        const Layer &l = layers[n];
        for (int x = x0; x < x1; x++) out[x] = 0;
        if (!b.on || l.maps.empty()) return;
        const Map &m = *l.maps[0];
        const int in = std::clamp(y, 0, k_h - 1);
        // (a line a little beside the others, as water: so there too. One far from them is of another part of the picture, whose own map goes
        // on if it repeats)
        int hx = (((int)b.h[in] - b.sx + 256) & 511) - 256, hy = (((int)b.v[in] - b.sy + 256) & 511) - 256;
        const bool apart = !b.good[in] && (std::abs(hx) > 16 || std::abs(hy) > 16);
        const int wy = l.y + hy + y, ty = down8(wy);
        const bool goes_x = !m.streamed && m.max_x - m.min_x >= 32, goes_y = !m.streamed && m.max_y - m.min_y >= 32;
        const bool in_y = y >= 0 && y < k_h;
        const Chunk *chunk = nullptr;
        int chunk_x = 1 << 30;  // (the last one looked for)
        for (int x = x0; x < x1;) {
            const int wx = l.x + hx + x, tx = down8(wx), at_px = wx & 7, run = std::min(8 - at_px, x1 - x);
            const bool in_x = x >= 0 && x < k_w;
            if (!apart && chunk_x != tx >> 4) {
                chunk_x = tx >> 4;
                const auto it = m.chunks.find(key(chunk_x, ty >> 4));
                chunk = it == m.chunks.end() ? nullptr : it->second.get();
            }
            const Tile *t = apart || !chunk ? nullptr : &chunk->t[(ty & 15) * k_side + (tx & 15)];
            if (t && !t->look) t = nullptr;
            u8 how = 1;
            const u8 *px = nullptr;
            u8 now[64];
            u16 te = 0;
            if (t) {
                px = t->px, te = t->entry;
                const u32 num = te & 1023;
                if (l.moving[num] && l.gen[num] == t->gen) pixels(e, b, te, now), px = now;
            } else if (const bool goes = (in_y || goes_y) && (in_x || goes_x) && (goes_x || goes_y); goes || repeat) {
                how = goes ? 1 : 2;
                te = entry(e, b, (tx - l.past_x) & (b.mw - 1), (ty - l.past_y) & (b.mh - 1));
                pixels(e, b, te, now), px = now;
            }
            if (!t && m.streamed && !apart)
                for (int i = 0; i < run; i++) known[x + i] = 4;
            if (px) {
                px += (wy & 7) * 8 + at_px;
                for (int i = 0; i < run; i++) known[x + i] |= how, out[x + i] = px[i] ? colour(te, px[i]) : 0;
            }
            x += run;
        }
    }
};

}  // namespace ds::beyond2d
