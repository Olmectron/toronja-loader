// More of the game than its screen shows (wide.h)
#include "wide.h"
#include "gb.h"
#include "gba.h"

#include <algorithm>

namespace gbx {

struct Wide::Source {
    struct Bg {
        bool on = false;
        int prio = 0, mw = 32, mh = 32, sx = 0, sy = 0, bit = 0;
        bool good[160];  // the lines that were as most of them
    } bg[4];
    int n = 0;
    u32 pal[256] = {}, back = 0xff000000u;
    u32 bld = 0, eva = 0, evb = 0, evy = 0;
    virtual ~Source() = default;
    virtual u16 entry(int n, int mx, int my) const = 0;
    virtual u32 raw(int n, u16 e) const = 0;                    // a sum of the tile's own bytes
    virtual void pixels(int n, u16 e, u8 *px) const = 0;
    virtual u32 number(u16 e) const = 0;                        // under 1024
};

namespace {
u32 mix32(u64 h) { return h *= 0x9e3779b97f4a7c15ull, (u32)(h >> 32) ^ (u32)h; }

struct GbaSource final : Wide::Source {
    const Gba &g;
    u32 map[4], chars[4];
    bool deep[4];
    explicit GbaSource(const Gba &gg) : g(gg) {}
    u16 entry(int n, int mx, int my) const override {
        u32 at = map[n] + (u32)(my & 31) * 64 + (u32)(mx & 31) * 2;
        if (mx >= 32) at += 0x800;
        if (my >= 32) at += bg[n].mw == 64 ? 0x1000 : 0x800;
        return at < 0x10000 ? ld<u16>(g.s.vram + at) : 0;
    }
    u32 raw(int n, u16 e) const override {
        const u32 at = chars[n] + (e & 1023) * (deep[n] ? 64 : 32);
        if (at + (deep[n] ? 64 : 32) > 0x10000) return 1;
        u64 h = 0;
        for (int i = 0; i < (deep[n] ? 8 : 4); i++) h = (h ^ ld<u64>(g.s.vram + at + i * 8)) * 0x9e3779b97f4a7c15ull, h ^= h >> 29;
        return (u32)h;
    }
    void pixels(int n, u16 e, u8 *px) const override {
        const u32 at = chars[n] + (e & 1023) * (deep[n] ? 64 : 32), fx = e & 0x400 ? 7 : 0, fy = e & 0x800 ? 7 : 0;
        if (at + (deep[n] ? 64 : 32) > 0x10000) return (void)memset(px, 0, 64);
        const u8 *t = g.s.vram + at, bank = (u8)(e >> 12 << 4);
        for (u32 i = 0; i < 64; i++) {
            const u32 x = (i & 7) ^ fx, y = (i >> 3) ^ fy;
            const u8 c = deep[n] ? t[y * 8 + x] : t[y * 4 + (x >> 1)] >> (x & 1 ? 4 : 0) & 15;
            px[i] = deep[n] ? c : c ? c | bank : 0;
        }
    }
    u32 number(u16 e) const override { return e & 1023; }
};

struct GbSource final : Wide::Source {
    const Gb &g;
    u32 map = 0x1800;
    bool low = false;
    explicit GbSource(const Gb &gg) : g(gg) {}
    u16 entry(int, int mx, int my) const override {
        const u32 at = map + (u32)my * 32 + (u32)mx;
        return g.s.vram[0][at] | (g.cgb ? g.s.vram[1][at] : 0) << 8;
    }
    const u8 *tile(u16 e) const { return g.s.vram[e >> 11 & 1] + (low ? (e & 255) * 16 : 0x1000 + (s8)e * 16); }
    u32 raw(int, u16 e) const override { return mix32(ld<u64>(tile(e)) ^ mix32(ld<u64>(tile(e) + 8) + 1)); }
    void pixels(int, u16 e, u8 *px) const override {
        const u8 *t = tile(e);
        for (u32 i = 0; i < 64; i++) {
            const u32 y = (i >> 3) ^ (e & 0x4000 ? 7 : 0), b = (i & 7) ^ (e & 0x2000 ? 0 : 7);
            px[i] = (u8)(1 + (e >> 8 & 7) * 4 + ((t[y * 2] >> b & 1) | (t[y * 2 + 1] >> b & 1) << 1));
        }
    }
    u32 number(u16 e) const override { return (e & 255) | (e >> 11 & 1) << 8; }
};
}  // namespace

Wide::Wide(int iw, int ih, int ww, int hh) : w(std::max(iw, ww)), h(std::max(ih, hh)), in_w(iw), in_h(ih) {
    ox = (w - in_w) / 2 & ~1, oy = (h - in_h) / 2 & ~1;
    out.assign((size_t)w * h, 0xff000000u), objs.resize((size_t)h);
    memset(lines, 0, sizeof lines), memset(mt, 63, sizeof mt), memset(mb, 63, sizeof mb);
}
Wide::~Wide() = default;
void Wide::forget() {
    for (Layer &l : layers) l = Layer();
    chunks = 0;
}

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }
const Wide::Tile *Wide::find(const Sheet &s, int x, int y) {
    const auto it = s.chunks.find(key(x >> 4, y >> 4));
    if (it == s.chunks.end()) return nullptr;
    const Tile &t = it->second->t[(y & 15) * k_side + (x & 15)];
    return t.look ? &t : nullptr;
}
Wide::Tile &Wide::at(Sheet &s, int x, int y) {
    std::unique_ptr<Chunk> &c = s.chunks[key(x >> 4, y >> 4)];
    if (!c) c = std::make_unique<Chunk>(), chunks++;
    return c->t[(y & 15) * k_side + (x & 15)];
}
// the places left longest ago go when there are too many
void Wide::trim() {
    while (chunks > 480) {
        Layer *from = nullptr;
        size_t which = 0;
        u32 oldest = ~0u;
        for (Layer &l : layers)
            for (size_t i = 1; i < l.sheets.size(); i++)
                if (l.sheets[i]->used < oldest) oldest = l.sheets[i]->used, from = &l, which = i;
        if (!from) {  // (one place, enormous: it begins again)
            for (Layer &l : layers) l = Layer();
            chunks = 0;
            return;
        }
        chunks -= (int)from->sheets[which]->chunks.size();
        from->sheets.erase(from->sheets.begin() + (long)which);
    }
}

// is what is seen a part of that map? Where?
bool Wide::match(const Sheet &s, const std::vector<Tile> &seen, const std::vector<s16> &px, const std::vector<s16> &py, int *dx, int *dy) const {
    std::unordered_map<u32, int> count;
    for (const Tile &t : seen) count[t.look]++;
    size_t pick[5];
    int n = 0;
    for (int most = 1; most <= 3 && n < 5; most++)
        for (size_t i = 0; i < seen.size() && n < 5; i += 1 + seen.size() / 97)
            if (count[seen[i].look] == most) pick[n++] = i;
    std::unordered_map<u64, int> votes;
    u64 best = 0;
    int best_n = 0;
    for (const auto &[k, c] : s.chunks) {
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
        if (const Tile *t = find(s, x + px[i], y + py[i])) known++, same += t->look == seen[i].look;
    if (known * 3 < (int)seen.size() || same * 100 < known * 82) return false;
    *dx = x, *dy = y;
    return true;
}

void Wide::learn(Layer &l, Source &s, int n) {
    const Source::Bg &b = s.bg[n];
    const int mw = b.mw * 8, mh = b.mh * 8;
    auto wrapped = [](int d, int size) { return ((d + size / 2) & (size - 1)) - size / 2; };
    int dx = 0, dy = 0;
    if (l.has) dx = wrapped(b.sx - l.sx, mw), dy = wrapped(b.sy - l.sy, mh);
    else l.x = b.sx, l.y = b.sy;
    l.sx = b.sx, l.sy = b.sy;
    if (dx || dy) l.moved_at = frames;
    const int x = l.x + dx, y = l.y + dy, tx = floor_div(x, 8), ty = floor_div(y, 8);
    // what is seen now
    static thread_local std::vector<Tile> seen;
    static thread_local std::vector<s16> px, py;
    seen.clear(), px.clear(), py.clear();
    u32 first = 0;
    int others = 0;
    for (int j = 0; j <= in_h / 8; j++) {
        const int top = (ty + j) * 8 - y;
        bool good = true;
        for (int k = std::max(0, top); k < std::min(in_h, top + 8); k++) good &= b.good[k];
        if (!good || top >= in_h) continue;
        for (int i = 0; i <= in_w / 8; i++) {
            if ((tx + i) * 8 - x >= in_w) continue;
            Tile t;
            t.entry = s.entry(n, (tx + i) & (b.mw - 1), (ty + j) & (b.mh - 1));
            const u32 raw = s.raw(n, t.entry), num = s.number(t.entry);
            if (l.last_look[num] != raw) {  // it changed: animated where it was, or another in its place?
                const Tile *was = l.sheets.empty() ? nullptr : find(*l.sheets[0], tx + i, ty + j);
                if (was && was->entry == t.entry && l.last_look[num]) l.moving[num] = true;
                else l.gen[num]++, l.moving[num] = false;
                l.last_look[num] = raw;
            }
            t.gen = l.gen[num];
            t.look = mix32((u64)raw << 16 ^ (t.entry & ~1023u & 0xffff)) | 1;
            if (l.moving[num]) t.look = (mix32(t.entry) & ~1u) | 1;  // (whichever of its pictures)
            if (seen.empty()) first = t.look;
            others += t.look != first;
            seen.push_back(t), px.push_back((s16)i), py.push_back((s16)j);
        }
    }
    if (others < 6) return;  // (nothing on it: it goes on when there is something)
    const int all = (int)seen.size();
    if (l.sheets.empty()) l.sheets.push_back(std::make_unique<Sheet>()), l.began = frames;
    Sheet *cur = l.sheets[0].get();
    int other = 0;
    for (size_t i = 0; i < seen.size(); i++)
        if (const Tile *t = find(*cur, tx + px[i], ty + py[i])) other += t->look != seen[i].look && !(t->entry == seen[i].entry && t->gen == seen[i].gen);
    l.drift = l.drift * 0.93f + other;
    const bool jump = l.has && (std::abs(dx) > 40 || std::abs(dy) > 40);
    const bool change = cur->known && (other * 100 > all * 40 || l.drift > all * 0.6f || (jump && other * 100 > all * 12));
    const bool look_again = !change && l.sheets.size() > 1 && frames - l.began < 120 && (frames - l.began) % 20 == 10;
    l.x = x, l.y = y, l.has = true;
    int nx = tx, ny = ty;
    if (change || look_again) {
        int fx, fy;
        size_t found = l.sheets.size();
        for (size_t i = change ? 0 : 1; i < l.sheets.size() && found == l.sheets.size(); i++)
            if (match(*l.sheets[i], seen, px, py, &fx, &fy) && ((fx - tx) & (b.mw - 1)) == 0 && ((fy - ty) & (b.mh - 1)) == 0) found = i;
        if (change)
            for (size_t i = l.undo.size(); i--;)
                if (frames - l.undo[i].frame < 45) at(*cur, l.undo[i].x, l.undo[i].y) = l.undo[i].was;  // (what of the new one went into the old one)
        if (found < l.sheets.size()) {
            if (found) {
                if (!change) chunks -= (int)cur->chunks.size(), l.sheets.erase(l.sheets.begin()), found--;  // (the one just begun is that one)
                std::rotate(l.sheets.begin(), l.sheets.begin() + (long)found, l.sheets.begin() + (long)found + 1);
            }
            nx = fx, ny = fy, l.x += (fx - tx) * 8, l.y += (fy - ty) * 8;
        } else if (change) {
            l.sheets.insert(l.sheets.begin(), std::make_unique<Sheet>());
            l.began = frames;
            if (l.sheets.size() > 24) chunks -= (int)l.sheets.back()->chunks.size(), l.sheets.pop_back();
        }
        if (change || found < l.sheets.size()) l.drift = 0, l.undo.clear();
        cur = l.sheets[0].get();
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
        s.pixels(n, t.entry, t.px);
    }
    if (l.undo.size() > 3000 || (!l.undo.empty() && frames - l.undo.front().frame > 200)) {
        l.undo.erase(std::remove_if(l.undo.begin(), l.undo.end(), [&](const Undo &u) { return frames - u.frame > 45; }), l.undo.end());
        if (l.undo.size() > 6000) l.undo.clear();
    }
    // does it get new pieces as it moves?
    const size_t size = (size_t)b.mw * b.mh;
    if (l.map.size() != size) l.map.assign(size, 0);
    int fresh = 0;
    for (int j = 0; j < b.mh; j++)
        for (int i = 0; i < b.mw; i++) {
            const u16 e = s.entry(n, i, j);
            u16 &was = l.map[(size_t)(j * b.mw + i)];
            fresh += was != e, was = e;
        }
    if (fresh >= 12 && frames - l.moved_at < 10 && frames - l.began > 2) cur->streamed = true;
}

void Wide::draw(Source &s, const u32 *pic) {
    constexpr u8 k_none = 6, k_back = 5, k_obj = 4;
    int order[4], n = 0;  // from the back
    for (int i = s.n; i--;) {
        if (!s.bg[i].on || layers[i].sheets.empty()) continue;
        int k = n++;
        while (k && s.bg[order[k - 1]].prio < s.bg[i].prio) order[k] = order[k - 1], k--;
        order[k] = i;
    }
    static thread_local std::vector<u32> c1, c2;
    static thread_local std::vector<u8> l1, l2, mask;
    c1.resize((size_t)w), c2.resize((size_t)w), l1.resize((size_t)w), l2.resize((size_t)w), mask.assign((size_t)w, 63);
    const u32 effect = s.bld >> 6 & 3;
    int seen_back = 0;  // (many games never let the colour behind everything be seen, and it is any)
    for (int i = 0; i < in_w * in_h; i += 7) seen_back += pic[i] == s.back;
    const u32 back = seen_back * 7 > in_w * in_h / 50 ? s.back : 0xff000000u;
    for (int y = 0; y < h; y++) {
        const int gy = y - oy;
        const bool beside = gy >= 0 && gy < in_h;
        u32 *const o = &out[(size_t)y * w];
        const int parts[2][2] = {{0, beside ? ox : w}, {beside ? ox + in_w : w, w}};
        std::fill(c1.begin(), c1.end(), 0xff000000u), std::fill(l1.begin(), l1.end(), k_none);
        if (windows)
            for (int x = 0; x < w; x++) {
                const int gx = std::clamp(x - ox, 0, in_w - 1);
                mask[(size_t)x] = beside ? (x < ox ? lines[gy].ml : lines[gy].mr) : gy < 0 ? mt[gx] : mb[gx];
            }
        auto put = [&](int x, u32 c, u8 l) { c2[(size_t)x] = c1[(size_t)x], l2[(size_t)x] = l1[(size_t)x], c1[(size_t)x] = c, l1[(size_t)x] = l; };
        for (int k = 0, prio = 3; prio >= 0; prio--) {
            for (; k < n && s.bg[order[k]].prio == prio; k++) {
                const int b = order[k];
                Layer &l = layers[b];
                const Sheet &sh = *l.sheets[0];
                const Source::Bg &bg = s.bg[b];
                const int wy = l.y + gy, ty = wy >> 3;
                const bool rx = !sh.streamed && sh.max_x - sh.min_x >= 32, ry = !sh.streamed && sh.max_y - sh.min_y >= 32;
                for (const auto &p : parts) {
                    for (int x = p[0]; x < p[1];) {
                        const int wx = l.x + x - ox, tx = wx >> 3, in = wx & 7, run = std::min(8 - in, p[1] - x);
                        const Tile *t = find(sh, tx, ty);
                        const u8 *px = nullptr;
                        u8 live[64];
                        if (t) {
                            px = t->px;
                            const u32 num = s.number(t->entry);
                            if (l.moving[num] && l.gen[num] == t->gen) s.pixels(b, t->entry, live), px = live;
                        } else if ((beside || ry) && (rx || (x >= ox && x < ox + in_w)) && (rx || ry)) {
                            s.pixels(b, s.entry(b, tx & (bg.mw - 1), ty & (bg.mh - 1)), live), px = live;
                        }
                        if (!px) {
                            x += run;
                            continue;
                        }
                        px += (wy & 7) * 8 + in;
                        for (int i = 0; i < run; i++, x++) {
                            if (l1[(size_t)x] == k_none) c1[(size_t)x] = back, l1[(size_t)x] = k_back;
                            if (px[i] && (mask[(size_t)x] >> b & 1)) put(x, s.pal[px[i]], (u8)b);
                        }
                    }
                }
            }
            for (const ObjPx &q : objs[(size_t)y])
                if (q.prio == prio && (mask[(size_t)q.x] & 16) && l1[(size_t)q.x] != k_none) put(q.x, q.c, (u8)(k_obj | (q.mix ? 8 : 0)));
        }
        auto blend = [](u32 a, u32 b, u32 ea, u32 eb) {
            u32 c = 0xff000000u;
            for (int i = 0; i < 24; i += 8) c |= std::min(255u, ((a >> i & 255) * ea + (b >> i & 255) * eb) >> 4) << i;
            return c;
        };
        for (const auto &p : parts)
            for (int x = p[0]; x < p[1]; x++) {
                u32 c = c1[(size_t)x];
                const u32 a = l1[(size_t)x] & 7u, b = l2[(size_t)x] & 7u;
                if (a != k_none) {
                    if ((l1[(size_t)x] & 8) && (s.bld >> (8 + b) & 1)) c = blend(c, c2[(size_t)x], s.eva, s.evb);
                    else if (effect && (mask[(size_t)x] & 32) && (s.bld >> a & 1)) {
                        if (effect == 1) {
                            if (a != k_back && (s.bld >> (8 + b) & 1)) c = blend(c, c2[(size_t)x], s.eva, s.evb);
                        } else {
                            c = effect == 2 ? blend(c, 0xffffff, 16 - s.evy, s.evy) : blend(c, 0, 16 - s.evy, 0);
                        }
                    }
                }
                o[x] = c;
            }
        if (beside) memcpy(o + ox, pic + gy * in_w, (size_t)in_w * 4);
    }
}

// ---------------------------------------------------------------- the Advance
void Wide::line(const Gba &g, u32 y, const u8 *mask) {
    Line &l = lines[y];
    const u8 *io = g.s.io;
    l.ctl = ld<u16>(io);
    for (int i = 0; i < 4; i++) l.cnt[i] = ld<u16>(io + 8 + 2 * i), l.hofs[i] = ld<u16>(io + 0x10 + 4 * i) & 511, l.vofs[i] = ld<u16>(io + 0x12 + 4 * i) & 511;
    l.ml = mask ? mask[0] : 63, l.mr = mask ? mask[239] : 63;
    if (!y) windows = false;
    windows |= mask != nullptr;
    if (y == 0 || y == 159) mask ? (void)memcpy(y ? mb : mt, mask, 240) : (void)memset(y ? mb : mt, 63, 240);
}
void Wide::frame(const Gba &g, const u32 *pic) {
    frames++;
    static const u8 k_text[8] = {15, 3, 0, 0, 0, 0, 0, 0};
    GbaSource s(g);
    s.n = 4;
    const Line &mid = lines[80];
    for (int i = 0; i < 4; i++) {
        Source::Bg &b = s.bg[i];
        b.on = !(mid.ctl & 0x80) && (mid.ctl >> 8 & k_text[mid.ctl & 7] & 15) >> i & 1;
        if (!b.on) continue;
        // the scroll most of its lines have
        int best = 0, best_n = 0;
        for (int y = 0; y < 160; y += 4) {
            int same = 0;
            for (int k = 0; k < 160; k += 4) same += lines[k].hofs[i] == lines[y].hofs[i] && lines[k].vofs[i] == lines[y].vofs[i] && lines[k].cnt[i] == lines[y].cnt[i];
            if (same > best_n) best_n = same, best = y;
            if (same > 20) break;
        }
        const Line &m = lines[best];
        for (int y = 0; y < 160; y++) b.good[y] = lines[y].hofs[i] == m.hofs[i] && lines[y].vofs[i] == m.vofs[i] && lines[y].cnt[i] == m.cnt[i] && (lines[y].ctl >> (8 + i) & 1);
        const u32 size = m.cnt[i] >> 14;
        b.prio = m.cnt[i] & 3, b.mw = size & 1 ? 64 : 32, b.mh = size & 2 ? 64 : 32;
        b.sx = m.hofs[i] & (b.mw * 8 - 1), b.sy = m.vofs[i] & (b.mh * 8 - 1);
        s.map[i] = (m.cnt[i] >> 8 & 31) * 0x800u, s.chars[i] = (m.cnt[i] >> 2 & 3) * 0x4000u, s.deep[i] = m.cnt[i] & 0x80;
    }
    for (int i = 0; i < 256; i++) s.pal[i] = g.colours[ld<u16>(g.s.pal + i * 2) & 0x7fff];
    s.back = s.pal[0];
    s.bld = ld<u16>(g.s.io + 0x50), s.eva = std::min(16, g.s.io[0x52] & 31), s.evb = std::min(16, g.s.io[0x53] & 31), s.evy = std::min(16, g.s.io[0x54] & 31);
    for (int i = 0; i < 4; i++)
        if (s.bg[i].on) learn(layers[i], s, i);
    trim();
    // the sprites at the edge
    static const u8 k_w[4][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}, {8, 8, 8, 8}}, k_h[4][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}, {8, 8, 8, 8}};
    for (auto &r : objs) r.clear();
    for (int i = 128; i-- && (mid.ctl & 0x1000);) {
        const u16 *o = (const u16 *)(g.s.oam + i * 8);
        const u16 a0 = o[0], a1 = o[1], a2 = o[2];
        const bool turn = a0 & 0x100, twice = turn && (a0 & 0x200), deep = a0 & 0x2000;
        const u32 shape = a0 >> 14, size = a1 >> 14, kind = a0 >> 10 & 3;
        if ((!turn && (a0 & 0x200)) || shape == 3 || kind >= 2) continue;
        const int sw = k_w[shape][size], sh = k_h[shape][size], bw = twice ? sw * 2 : sw, bh = twice ? sh * 2 : sh;
        int top = a0 & 255;
        if (top + bh > 256) top -= 256;
        const int left = (s32)((u32)a1 << 23) >> 23;
        if (left >= in_w || left + bw <= 0 || top >= in_h || top + bh <= 0) continue;          // (hidden)
        if (left >= 0 && left + bw <= in_w && top >= 0 && top + bh <= in_h) continue;          // (all of it is seen)
        const u32 tile = a2 & 1023, pitch = mid.ctl & 0x40 ? (u32)sw * (deep ? 8 : 4) : 1024;
        const u16 *pal = (const u16 *)(g.s.pal + 0x200) + (deep ? 0 : (a2 >> 12) * 16);
        const u16 *m = (const u16 *)(g.s.oam + (a1 >> 9 & 31) * 32);
        const s32 pa = turn ? (s16)m[3] : a1 & 0x1000 ? -256 : 256, pb = turn ? (s16)m[7] : 0, pc = turn ? (s16)m[11] : 0, pd = turn ? (s16)m[15] : a1 & 0x2000 ? -256 : 256;
        for (int y = 0; y < bh; y++) {
            const int gy = top + y, py = gy + oy;
            if (py < 0 || py >= h) continue;
            for (int x = 0; x < bw; x++) {
                const int gx = left + x, px = gx + ox;
                if (px < 0 || px >= w || (gy >= 0 && gy < in_h && gx >= 0 && gx < in_w)) continue;
                const s32 rx = x * 2 + 1 - bw, ry = y * 2 + 1 - bh;  // (halves, from the middle)
                const u32 u = (u32)((sw * 256 + rx * pa + ry * pb) >> 9), v = (u32)((sh * 256 + rx * pc + ry * pd) >> 9);
                if (u >= (u32)sw || v >= (u32)sh) continue;
                const u32 at = tile * 32 + (v >> 3) * pitch;
                const u8 c = deep ? g.s.vram[0x10000 + ((at + (u >> 3) * 64 + (v & 7) * 8 + (u & 7)) & 0x7fff)]
                                  : g.s.vram[0x10000 + ((at + (u >> 3) * 32 + (v & 7) * 4 + (u >> 1 & 3)) & 0x7fff)] >> (u & 1 ? 4 : 0) & 15;
                if (c) objs[(size_t)py].push_back({(s16)px, (u8)(a2 >> 10 & 3), (u8)(kind == 1), g.colours[pal[c] & 0x7fff]});
            }
        }
    }
    draw(s, pic);
}

// ---------------------------------------------------------------- the Game Boy
void Wide::line(const Gb &g, u32 y) {
    Line &l = lines[y];
    const u8 *io = g.s.io;
    l.ctl = io[0x40], l.hofs[0] = io[0x43], l.vofs[0] = io[0x42];
    const bool win = (io[0x40] & 0x20) && g.s.wy_hit && io[0x4b] < 167 && (g.cgb || (io[0x40] & 1));
    l.cnt[0] = (u16)((io[0x40] & 0x18) | win);  // (what the window covers isn't seen)
}
void Wide::frame(const Gb &g, const u32 *pic) {
    frames++, windows = false;
    GbSource s(g);
    s.n = 1;
    Source::Bg &b = s.bg[0];
    int best = -1, best_n = 0;
    for (int y = 0; y < 144; y += 3) {
        if ((lines[y].cnt[0] & 1) || (!g.cgb && !(lines[y].ctl & 1))) continue;
        int same = 0;
        for (int k = 0; k < 144; k += 3) same += lines[k].hofs[0] == lines[y].hofs[0] && lines[k].vofs[0] == lines[y].vofs[0] && lines[k].cnt[0] == lines[y].cnt[0];
        if (same > best_n) best_n = same, best = y;
        if (same > 25) break;
    }
    const bool on = g.s.io[0x40] & 0x80;
    b.on = on && best >= 0;
    if (b.on) {
        const Line &m = lines[best];
        for (int y = 0; y < 144; y++) b.good[y] = lines[y].hofs[0] == m.hofs[0] && lines[y].vofs[0] == m.vofs[0] && lines[y].cnt[0] == m.cnt[0];
        b.sx = m.hofs[0], b.sy = m.vofs[0];
        s.map = m.ctl & 8 ? 0x1c00 : 0x1800, s.low = m.ctl & 0x10;
    }
    for (u32 i = 0; i < 32; i++) {
        if (g.cgb) s.pal[i + 1] = g.colours[ld<u16>(g.s.bg_pal + i * 2) & 0x7fff];
        else s.pal[i + 1] = g.shades[g.s.io[0x47] >> ((i & 3) * 2) & 3];
    }
    if (b.on) learn(layers[0], s, 0);
    trim();
    for (auto &r : objs) r.clear();
    const u8 lcdc = lines[72].ctl;
    const int tall = lcdc & 4 ? 16 : 8;
    for (int i = 40; i-- && (lcdc & 2);) {
        const u8 *e = g.s.oam + i * 4;
        const int top = e[0] - 16, left = e[1] - 8;
        if (left >= in_w || left + 8 <= 0 || top >= in_h || top + tall <= 0 || (e[3] & 0x80)) continue;
        if (left >= 0 && left + 8 <= in_w && top >= 0 && top + tall <= in_h) continue;
        for (int y = 0; y < tall; y++) {
            const int gy = top + y, py = gy + oy, row = e[3] & 0x40 ? tall - 1 - y : y;
            if (py < 0 || py >= h) continue;
            const u8 *t = g.s.vram[g.cgb && (e[3] & 8) ? 1 : 0] + (tall == 16 ? (e[2] & 0xfe) + (row >> 3) : e[2]) * 16 + (row & 7) * 2;
            for (int x = 0; x < 8; x++) {
                const int gx = left + x, px = gx + ox, bit = e[3] & 0x20 ? x : 7 - x;
                if (px < 0 || px >= w || (gy >= 0 && gy < in_h && gx >= 0 && gx < in_w)) continue;
                const u32 c = (t[0] >> bit & 1) | (t[1] >> bit & 1) << 1, pal = g.cgb ? e[3] & 7 : e[3] >> 4 & 1;
                if (c) objs[(size_t)py].push_back({(s16)px, 0, 0, g.cgb ? g.colours[ld<u16>(g.s.obj_pal + pal * 8 + c * 2) & 0x7fff] : g.shades[4 + 4 * pal + (g.s.io[0x48 + pal] >> (c * 2) & 3)]});
            }
        }
    }
    draw(s, pic);
}

}  // namespace gbx
