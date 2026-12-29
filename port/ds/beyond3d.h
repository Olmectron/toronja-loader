// beyond2d.h's memory for the games that draw their flat places with the 3D engine: every layer of the scenery a grid of textured squares, all
// alike in size and depth, with no perspective. As a grid's squares go by they are kept by their place in that layer's own world, and those past
// the screen's edges are added to the picture's polygons, for the GPU to draw with the rest (gpu3d.cpp's snapshot). The same guess:
//   - how far a layer has moved is what makes the most of its squares the ones that were there; where none does, another place begins, and the
//     ones before are known again when they come back;
//   - what wasn't seen yet is black, or dim where only the layers behind the nearest one are known;
//   - a square whose texture is another by now isn't drawn; one whose picture changes as it's seen goes on changing.
#pragma once
#include "ds.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace ds::beyond3d {

constexpr int k_side = 16;      // a chunk's squares, each way
constexpr int k_chunks = 220;   // of them at most (about 3 MB)
constexpr int k_few = 24;       // squares alike that make a layer

struct Tile {
    u32 id = 0;                 // its texture's place and turn; 0: nothing there
    u32 what = 0;               // some of its texels, as they were
    u32 stamp = 0;              // the picture it was last in
    u8 seen = 0, loose = 0;     // loose: its picture changes
    u32 tex = 0, pltt = 0;
    float st[6];                // s and t at its top left corner, and how they go across and down
};
struct Chunk { Tile t[k_side * k_side]; };
struct Map {
    std::unordered_map<u32, std::unique_ptr<Chunk>> chunks;
    int known = 0;
    bool moved = false;         // the game went over it: a place, not something that stands on the screen (a frame, a picture made of squares)
    float x0 = 0, y0 = 0;       // where it began
};
// a square of this picture
struct Square {
    int poly;
    float x, y;
    Tile t;
};
struct Layer {
    int depth = 0, group = 0, size = 0;  // whose it is: its place in depth, its polygons' number, its squares' size
    std::vector<std::unique_ptr<Map>> maps;  // the first is where the game is now
    float x = 0, y = 0;                  // of the map, at the screen's top left corner
    u32 last = 0, began = 0;             // pictures
    std::vector<Square> now;
    float off_x = 0, off_y = 0;          // the grid's place on the screen
    float look[5];                       // its squares' z, w and colour
    u32 attr = 0;
};

static inline u32 mix32(u64 h) { return h *= 0x9e3779b97f4a7c15ull, (u32)(h >> 32) ^ (u32)h; }
static inline float around_0(float d, float size) { return d - size * std::floor(d / size + 0.5f); }  // (the nearest to 0 of those a size apart)

struct Beyond {
    std::vector<std::unique_ptr<Layer>> layers;
    u32 frames = 0;
    int chunks = 0;
    bool active = false;  // the last picture had such a layer
    bool more = false;    // and something of it is known past the screen's edges, or will be
    struct Sample { u32 id = 0, what = 0; u64 textures = 0; };
    std::vector<Sample> samples = std::vector<Sample>(1024);

    void forget() { layers.clear(), chunks = 0, active = more = false; }

    static u32 key(int cx, int cy) { return (u32)(cx & 0xffff) << 16 | (cy & 0xffff); }
    static Tile *find(const Map &m, int x, int y) {
        const auto it = m.chunks.find(key(x >> 4, y >> 4));
        return it == m.chunks.end() ? nullptr : &it->second->t[(y & 15) * k_side + (x & 15)];
    }
    Tile &at(Map &m, int x, int y) {
        std::unique_ptr<Chunk> &c = m.chunks[key(x >> 4, y >> 4)];
        if (!c) c = std::make_unique<Chunk>(), chunks++;
        return c->t[(y & 15) * k_side + (x & 15)];
    }

    u32 sample(const Frame3D &f, const Tile &t, int size) {
        Sample &s = samples[t.id >> 22];
        if (s.id == t.id && s.textures == f.textures) return s.what;
        u64 h = 0x1234567;
        for (int i = 0; i < 24; i++) {
            const float x = ((i * 7) % 24 + 0.5f) * (float)size / 24, y = (i + 0.5f) * (float)size / 24;
            const float sx = t.st[0] + x * t.st[2] + y * t.st[4], ty = t.st[1] + x * t.st[3] + y * t.st[5];
            const u32 c = gpu3d_texel(f, t.tex, t.pltt, (int)std::floor(sx), (int)std::floor(ty));
            h = (h ^ c) * 0x9e3779b97f4a7c15ull, h ^= h >> 29;
        }
        s.id = t.id, s.textures = f.textures;
        return s.what = (u32)h | 1;
    }

    // a flat rectangle with a texture: its corner, its size and how its texture goes on it
    static bool rectangle(const Poly3D &p, Square &q, float *w, float *h) {
        if (!p.flat || p.nv != 4 || !((p.tex >> 26) & 7) || !((p.attr >> 16) & 31)) return false;
        float x0 = p.v[0][0], x1 = x0, y0 = p.v[0][1], y1 = y0;
        for (int i = 1; i < 4; i++) x0 = std::min(x0, p.v[i][0]), x1 = std::max(x1, p.v[i][0]), y0 = std::min(y0, p.v[i][1]), y1 = std::max(y1, p.v[i][1]);
        *w = x1 - x0, *h = y1 - y0;
        if (*w < 0.5f || *h < 0.5f || *w > 64.1f || *h > 64.1f) return false;
        const float *c[4] = {};  // top left, top right, bottom left, bottom right
        for (int i = 0; i < 4; i++) {
            const bool r = p.v[i][0] > x1 - 0.05f, b = p.v[i][1] > y1 - 0.05f;
            if ((!r && p.v[i][0] > x0 + 0.05f) || (!b && p.v[i][1] > y0 + 0.05f)) return false;
            c[b * 2 + r] = p.v[i];
        }
        if (!c[0] || !c[1] || !c[2] || !c[3] || std::fabs(c[0][2] - c[3][2]) > 1e-4f) return false;
        q.x = x0, q.y = y0;
        q.t.tex = p.tex, q.t.pltt = p.pltt;
        q.t.st[0] = c[0][7], q.t.st[1] = c[0][8];
        q.t.st[2] = (c[1][7] - c[0][7]) / *w, q.t.st[3] = (c[1][8] - c[0][8]) / *w;
        q.t.st[4] = (c[2][7] - c[0][7]) / *h, q.t.st[5] = (c[2][8] - c[0][8]) / *h;
        return true;
    }

    struct Score { int same = 0, other = 0; };
    static Score score(const Layer &l, const Map &m, float x, float y, size_t step) {
        Score s;
        for (size_t i = 0; i < l.now.size(); i += step) {
            const Square &q = l.now[i];
            const Tile *t = find(m, (int)std::lround((x + q.x) / (float)l.size), (int)std::lround((y + q.y) / (float)l.size));
            if (t && t->seen) (t->id == q.t.id ? s.same : s.other)++;
        }
        return s;
    }

    // is what is seen a part of that map, and where?
    static bool match(const Layer &l, const Map &m, float *to_x, float *to_y) {
        std::unordered_map<u32, int> count;
        for (const Square &q : l.now) count[q.t.id]++;
        const Square *pick[5];  // (a few of the squares there are least of)
        int n = 0;
        for (int most = 1; most <= 3 && n < 5; most++)
            for (size_t i = 0; i < l.now.size() && n < 5; i += 1 + l.now.size() / 97)
                if (count[l.now[i].t.id] == most) pick[n++] = &l.now[i];
        std::unordered_map<u64, int> votes;
        u64 best = 0;
        int best_n = 0;
        const auto cell = [&](float a, float off) { return (int)std::lround((a - off) / (float)l.size); };
        for (const auto &[k, c] : m.chunks) {
            const int cx = (s16)(k >> 16) * k_side, cy = (s16)(k & 0xffff) * k_side;
            for (int i = 0; i < k_side * k_side && n; i++) {
                const u32 id = c->t[i].id;
                if (!id) continue;
                for (int p = 0; p < n; p++) {
                    if (pick[p]->t.id != id) continue;
                    const u64 v = (u64)(u32)(cx + (i & 15) - cell(pick[p]->x, l.off_x)) << 32 | (u32)(cy + (i >> 4) - cell(pick[p]->y, l.off_y));
                    if (const int now = ++votes[v]; now > best_n) best_n = now, best = v;
                }
            }
        }
        if (!best_n) return false;
        const float x = (float)((int)(u32)(best >> 32) * l.size) - l.off_x, y = (float)((int)(u32)best * l.size) - l.off_y;
        const Score s = score(l, m, x, y, 1);
        if ((s.same + s.other) * 3 < (int)l.now.size() || s.same * 100 < (s.same + s.other) * 82) return false;
        *to_x = x, *to_y = y;
        return true;
    }

    // The layers of this picture: false if it has none
    bool layers_of(const Frame3D &f, const Around &ar) {
        for (auto &l : layers) l->now.clear();
        struct Group { int depth, group, n[4]; };  // (how many squares of 8, 16, 32 and 64)
        static thread_local std::vector<Group> groups;
        static thread_local std::vector<std::pair<Square, u16>> all;
        static thread_local std::vector<std::pair<float, float>> sizes;
        groups.clear(), all.clear(), sizes.clear();
        for (int i = 0; i < f.npolys; i++) {
            Square q;
            float w, h;
            if (!rectangle(f.polys[i], q, &w, &h)) continue;
            q.poly = i;
            const int depth = (int)std::lround(f.polys[i].v[0][2] * 20000), group = f.polys[i].attr >> 24 & 63;
            size_t g = 0;
            while (g < groups.size() && (groups[g].depth != depth || groups[g].group != group)) g++;
            if (g == groups.size()) {
                if (g == 40) continue;
                groups.push_back({depth, group, {}});
            }
            for (int k = 0; k < 4; k++) groups[g].n[k] += std::fabs(w - (float)(8 << k)) < 0.1f && std::fabs(h - (float)(8 << k)) < 0.1f;
            all.push_back({q, (u16)g}), sizes.push_back({w, h});
        }
        bool any = false;
        for (size_t g = 0; g < groups.size(); g++) {
            const Group &gr = groups[g];
            const int k = (int)(std::max_element(gr.n, gr.n + 4) - gr.n), size = 8 << k;
            if (gr.n[k] < k_few || gr.n[k] * size * size < 256 * 192 / 10) continue;
            const float sz = (float)size;
            // the grid: where most of them are, a size apart
            float ox = 0, oy = 0;
            bool grid = false;
            int tries = 0;
            for (size_t i = 0; i < all.size() && !grid && tries < 4; i++) {
                if (all[i].second != g || std::fabs(sizes[i].first - sz) > 0.1f || std::fabs(sizes[i].second - sz) > 0.1f) continue;
                tries++;
                ox = all[i].first.x - sz * std::floor(all[i].first.x / sz), oy = all[i].first.y - sz * std::floor(all[i].first.y / sz);
                int on = 0;
                for (size_t j = 0; j < all.size(); j++)
                    on += all[j].second == g && std::fabs(around_0(all[j].first.x - ox, sz)) < 0.3f && std::fabs(around_0(all[j].first.y - oy, sz)) < 0.3f;
                grid = on * 10 >= gr.n[k] * 8;
            }
            if (!grid) continue;
            Layer *l = nullptr;
            for (auto &p : layers)
                if (p->depth == gr.depth && p->group == gr.group && p->size == size) l = p.get();
            if (!l) {
                if (layers.size() >= 8) {  // (the one longest unseen goes)
                    const auto old = std::min_element(layers.begin(), layers.end(), [](const auto &a, const auto &b) { return a->last < b->last; });
                    for (const auto &m : (*old)->maps) chunks -= (int)m->chunks.size();
                    layers.erase(old);
                }
                layers.push_back(std::make_unique<Layer>());
                l = layers.back().get();
                l->depth = gr.depth, l->group = gr.group, l->size = size;
            }
            l->off_x = ox, l->off_y = oy;
            bool first = true;
            for (size_t i = 0; i < all.size(); i++) {
                if (all[i].second != g) continue;
                Square q = all[i].first;
                const auto [w, h] = sizes[i];
                // (one cut by an edge, whole: its corner is the grid's)
                float dx = 0, dy = 0;
                if (w < sz - 0.1f) dx = q.x < 0.5f ? sz - w : 0;
                if (h < sz - 0.1f) dy = q.y < 0.5f ? sz - h : 0;
                q.x -= dx, q.y -= dy;
                if (w > sz + 0.1f || h > sz + 0.1f || std::fabs(around_0(q.x - ox, sz)) > 0.3f || std::fabs(around_0(q.y - oy, sz)) > 0.3f) continue;
                q.t.st[0] -= dx * q.t.st[2] + dy * q.t.st[4], q.t.st[1] -= dx * q.t.st[3] + dy * q.t.st[5];
                u64 id = (u64)q.t.tex * 0x9e3779b97f4a7c15ull ^ q.t.pltt;
                for (int c = 0; c < 6; c++) id = (id ^ (u32)(int)std::lround(q.t.st[c] * 16)) * 0xff51afd7ed558ccdull, id ^= id >> 31;
                q.t.id = mix32(id) | 1;
                const Poly3D &p = f.polys[q.poly];
                if (first) l->attr = p.attr, l->look[0] = p.v[0][2], l->look[1] = p.v[0][3], memcpy(l->look + 2, p.v[0] + 4, 12), first = false;
                l->now.push_back(q);
            }
            any = true;
        }
        (void)ar;
        return any;
    }

    // where each layer is now, in the map it is a part of
    void place() {
        size_t all = 0, lost = 0;
        static thread_local std::vector<u8> cut;
        cut.assign(layers.size(), 0);
        for (size_t i = 0; i < layers.size(); i++) {
            Layer &l = *layers[i];
            if (l.now.size() < k_few) continue;
            all += l.now.size();
            const float sz = (float)l.size;
            if (l.maps.empty()) {
                cut[i] = 1, lost += l.now.size();
                continue;
            }
            const Map &m = *l.maps[0];
            const float x = l.x - around_0(l.x + l.off_x, sz), y = l.y - around_0(l.y + l.off_y, sz);
            float bx = x, by = y;
            Score s = score(l, m, x, y, 1);
            if (s.same * 100 < (s.same + s.other) * 85 || s.same < 6) {  // (it moved more than half a square, or it's another place)
                const size_t step = 1 + l.now.size() / 40;
                int best = 0;
                for (int r = 0; r <= 3; r++)
                    for (int j = -r; j <= r; j++)
                        for (int k = -r; k <= r; k++) {
                            if (std::max(std::abs(j), std::abs(k)) != r) continue;
                            const Score t = score(l, m, x + (float)k * sz, y + (float)j * sz, step);
                            if (t.same - t.other > best) best = t.same - t.other, bx = x + (float)k * sz, by = y + (float)j * sz;
                        }
                s = score(l, m, bx, by, 1);
            }
            if (s.same < 6 || s.same * 100 < (s.same + s.other) * 60) cut[i] = 1, lost += l.now.size();
            else l.x = bx, l.y = by;
        }
        const bool elsewhere = lost * 2 > all;  // (most of what is seen is new: all of it is another place, a layer that looks the same too)
        for (size_t i = 0; i < layers.size(); i++) {
            Layer &l = *layers[i];
            if (l.now.size() < k_few) continue;
            const bool again = !cut[i] && !elsewhere && l.maps.size() > 1 && frames - l.began < 120 && (frames - l.began) % 20 == 10;
            if (!cut[i] && !elsewhere && !again) continue;
            float x = 0, y = 0;
            size_t found = l.maps.size();
            const bool soon = !again && l.maps.size() && frames - l.began < 8;  // (at each picture another: nothing to look for)
            for (size_t k = again ? 1 : 0; k < l.maps.size() && found == l.maps.size() && !soon; k++)
                if (match(l, *l.maps[k], &x, &y)) found = k;
            if (found < l.maps.size()) {
                if (found && again) chunks -= (int)l.maps[0]->chunks.size(), l.maps.erase(l.maps.begin()), found--;  // (the one just begun is that one)
                std::rotate(l.maps.begin(), l.maps.begin() + (long)found, l.maps.begin() + (long)found + 1);
                l.x = x, l.y = y;
            } else if (!again) {
                if (soon) chunks -= (int)l.maps[0]->chunks.size(), l.maps.erase(l.maps.begin());
                l.maps.insert(l.maps.begin(), std::make_unique<Map>());
                l.began = frames, l.x = l.maps[0]->x0 = -l.off_x, l.y = l.maps[0]->y0 = -l.off_y;
                if (l.maps.size() > 16) chunks -= (int)l.maps.back()->chunks.size(), l.maps.pop_back();
            }
        }
    }

    // What this picture shows is kept, and what is known past the screen's edges is added to it. grid: which polygons are a layer's
    void learn(Frame3D &f, const Around &ar, std::vector<u8> &grid) {
        frames++;
        more = false;
        grid.assign((size_t)f.npolys, 0);
        active = layers_of(f, ar);
        if (!active) return;
        place();
        const Layer *near = nullptr;
        for (auto &p : layers) {
            Layer &l = *p;
            if (l.now.size() < k_few) continue;
            l.last = frames;
            Map &m = *l.maps[0];
            const float sz = (float)l.size;
            m.moved |= std::fabs(l.x - m.x0) > sz * 0.75f || std::fabs(l.y - m.y0) > sz * 0.75f;
            more |= m.moved;
            for (const Square &q : l.now) {
                grid[(size_t)q.poly] = 1;
                Tile &t = at(m, (int)std::lround((l.x + q.x) / sz), (int)std::lround((l.y + q.y) / sz));
                const u32 what = sample(f, q.t, l.size);
                if (t.id != q.t.id) {
                    m.known += !t.seen;
                    t = q.t, t.seen = 1, t.what = what;
                } else if (t.what != what) {
                    t.loose = 1, t.what = what;
                }
                t.stamp = frames;
                more |= q.x + sz < 0.3f || q.x > 255.7f || q.y + sz < 0.3f || q.y > 191.7f;  // (the game goes past them itself)
            }
            // (nothing where there was something, or never was)
            const int x0 = (int)std::ceil((l.x - 0.3f) / sz), x1 = (int)std::floor((l.x + 256.3f) / sz);
            const int y0 = (int)std::ceil((l.y - 0.3f) / sz), y1 = (int)std::floor((l.y + 192.3f) / sz);
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                    if (Tile &t = at(m, x, y); t.stamp != frames) t = Tile(), t.seen = 1, t.stamp = frames;
            if (l.now.size() * (size_t)(l.size * l.size) >= 256 * 192 / 5 && m.moved && (!near || l.depth < near->depth)) near = &l;
        }
        for (const auto &p : layers)
            if (p->now.size() >= k_few) beside(f, *p, ar, p.get() == near);
        trim();
    }

    void beside(Frame3D &f, const Layer &l, const Around &ar, bool near) {
        const Map &m = *l.maps[0];
        const float sz = (float)l.size, ax = (float)ar.x, ay = (float)ar.y;
        const int x0 = (int)std::floor((l.x - ax) / sz), x1 = (int)std::ceil((l.x + 256 + ax) / sz);
        const int y0 = (int)std::floor((l.y - ay) / sz), y1 = (int)std::ceil((l.y + 192 + ay) / sz);
        const auto add = [&](float x, float y, float w, float h, const Tile *t) {
            if (f.npolys >= k_polys) return;
            Poly3D &o = f.polys[f.npolys++];
            o.nv = 4, o.flat = true;
            if (t) {
                const int fmt = t->tex >> 26 & 7, alpha = l.attr >> 16 & 31;
                o.attr = l.attr, o.tex = t->tex, o.pltt = t->pltt, o.translucent = alpha < 31 || fmt == 1 || fmt == 6;
            } else {  // (dim, as gpu2d.cpp's; black with no blending)
                o.attr = (f.disp3d & 8 ? 17u : 31u) << 16 | 0x3f0000c0u, o.tex = o.pltt = 0, o.translucent = f.disp3d & 8;
            }
            for (int i = 0; i < 4; i++) {
                float *const v = o.v[i];
                const float px = i == 1 || i == 2 ? w : 0, py = i >= 2 ? h : 0;
                v[0] = x + px, v[1] = y + py, v[2] = t ? l.look[0] : -0.999f, v[3] = l.look[1];
                v[4] = v[5] = v[6] = v[7] = v[8] = 0;
                if (t) memcpy(v + 4, l.look + 2, 12), v[7] = t->st[0] + px * t->st[2] + py * t->st[4], v[8] = t->st[1] + px * t->st[3] + py * t->st[5];
            }
        };
        for (int y = y0; y < y1; y++) {
            const float py = (float)y * sz - l.y;
            float from = 0, to = 0;  // (a run of what wasn't seen)
            const auto dim = [&] {
                if (to <= from) return;
                const float top = std::max(py, -ay), end = std::min(py + sz, 192 + ay);
                const bool beside_it = end > 0 && top < 192;  // (the screen isn't covered)
                if (!beside_it) add(from, top, to - from, end - top, nullptr);
                else {
                    if (from < 0) add(from, top, std::min(to, 0.f) - from, end - top, nullptr);
                    if (to > 256) add(std::max(from, 256.f), top, to - std::max(from, 256.f), end - top, nullptr);
                }
                from = to = 0;
            };
            for (int x = x0; x < x1; x++) {
                const float px = (float)x * sz - l.x;
                const Tile *t = find(m, x, y);
                if (!t || !t->seen) {
                    if (to <= from) from = std::max(px, -ax);
                    to = std::min(px + sz, 256 + ax);
                    continue;
                }
                if (near) dim();
                from = to = 0;
                const bool out = px + sz < 0.3f || px > 255.7f || py + sz < 0.3f || py > 191.7f;
                if (!out || !t->id || t->stamp == frames) continue;
                if (t->loose || sample(f, *t, l.size) == t->what) add(px, py, sz, sz, t);
            }
            if (near) dim();
        }
    }

    // too many: the places left first go; one enormous place begins again
    void trim() {
        while (chunks > k_chunks) {
            Layer *most = nullptr;
            for (auto &l : layers)
                if (l->maps.size() > 1 && (!most || l->maps.size() > most->maps.size())) most = l.get();
            if (!most) return forget();
            chunks -= (int)most->maps.back()->chunks.size();
            most->maps.pop_back();
        }
    }
};

}  // namespace ds::beyond3d
