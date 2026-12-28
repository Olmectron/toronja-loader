// How the list of games (games_menu.cpp) shows them: five views of the same list. Each draws what it shows and says where the games are, for the
// touch screen, and how the cursor moves in it.
#pragma once
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "ui_switch.h"

namespace games_list {
using namespace ui;
enum View { LIST, GRID, SMALL, CAROUSEL, DETAILS, VIEWS };
inline constexpr const char *k_views[VIEWS] = {"List", "Grid", "Small icons", "Carousel", "Details"};
inline constexpr const char *k_views_about[VIEWS] = {"A line for each game, with what it has.", "Large icons, fifteen at a time.", "As the 3DS's own menu: many small icons, and the chosen one's name above.",
                                                     "One game in the middle, the others at its sides.", "The names on the left, and all about the chosen game on the right."};

struct Entry {
    std::string name, note;  // the note: its parts, or what keeps it from being played
    bool pixels = false, warn = false;  // pixels: the icon was drawn one by one, and they stay sharp when it is made larger
    std::vector<u32> icon;  // side x side, 0xAABBGGRR, 0 clear; empty: none
    int side = 0;
    std::vector<std::pair<std::string, std::string>> facts;  // for the details
};
struct Zone {
    int x, y, w, h;
    u64 button;  // what a touch there presses; 0: it is game or row k
    int k;
};

class List {
public:
    std::vector<Entry> all;  // everything there is
    std::vector<int> shown;  // what of it is in the list now, in order
    void renew() { scaled.clear(), pos = -1; }
    void jump() { pos = -1; }  // (other games are shown: the carousel doesn't roll to the cursor)
    void picture(size_t k, std::vector<u32> icon, int side, bool pixels) {  // another for the one at `all`[k]
        if (k >= all.size()) return;
        all[k].icon = std::move(icon), all[k].side = side, all[k].pixels = pixels;
        scaled.erase(scaled.lower_bound({(int)k, 0}), scaled.lower_bound({(int)k + 1, 0}));
    }

    // how far a page goes, for L and R
    static int page(int view, int rows) { return view == GRID ? 15 : view == SMALL ? 36 : view == CAROUSEL ? 5 : view == DETAILS ? 12 : rows; }
    // the cursor moved: dx, dy as pressed (not held) or held. Round again from an end only when pressed
    static int move(int view, int at, int n, int dx, int dy, bool pressed) {
        if (!n) return 0;
        const int across = view == GRID ? 5 : view == SMALL ? 9 : 1;
        int to = at + (view == CAROUSEL ? dx + dy : across > 1 ? dx + dy * across : dy);
        if (dy && across > 1) {  // (up and down keep the column; from the last full row down to the last game)
            if (to >= n) to = at / across < (n - 1) / across ? n - 1 : pressed ? at % across : at;
            if (to < 0) to = pressed ? std::min(n - 1, (n - 1) / across * across + at % across) : at;
            return to;
        }
        if (to < 0) return pressed ? n - 1 : 0;
        if (to >= n) return pressed ? 0 : n - 1;
        return to;
    }

    // rows: how many the list view has room for; bottom: where the views end
    void draw(Canvas &c, int view, int at, int rows, int bottom, std::vector<Zone> &zones) {
        const int n = (int)shown.size();
        if (!n) return;
        switch (view) {
        case GRID: return grid(c, at, bottom, zones);
        case SMALL: return small(c, at, bottom, zones);
        case CAROUSEL: return carousel(c, at, bottom, zones);
        case DETAILS: return details(c, at, bottom, zones);
        }
        const int top = std::clamp(at - rows / 2, 0, std::max(n - rows, 0));
        for (int k = top; k < n && k < top + rows; k++) {
            const Entry &e = of(k);
            const int y = 96 + 69 * (k - top);
            const bool here = k == at;
            if (here) chosen(c, 30, y, 1204, 66);
            icon(c, k, 48, 46, y + 9);
            c.text(114, y + (e.note.empty() ? 25 : 14), plain_name(e.name, 66).c_str(), name_colour(e, here));
            c.text(114, y + 38, plain_name(e.note, 68).c_str(), e.warn ? (here ? S_ROW_WARN : S_WARN) : here ? S_ROW_DIM : S_DIM);
            zones.push_back({30, y, 1204, 66, 0, k});
        }
        bar(c, 1242, 96, rows * 69 - 3, top, rows, n);
    }

    // a row under the cursor, in any list of the menus
    static void chosen(Canvas &c, int x, int y, int w, int h) {
        c.round_rect(x, y, w, h, 10, S_ROW);
        c.rect(x + 6, y + 10, 4, h - 20, S_HI);
    }
    static void bar(Canvas &c, int x, int y, int h, int top, int rows, int n) {
        if (n <= rows) return;
        const int b = std::max(24, h * rows / n);
        c.round_rect(x, y, 6, h, 3, S_ROW), c.round_rect(x, y + (h - b) * top / (n - rows), 6, b, 3, S_DIM);
    }

private:
    const Entry &of(int k) const { return all[(size_t)shown[(size_t)k]]; }
    std::map<std::pair<int, int>, std::vector<u32>> scaled;  // (its place in `all`, size)
    float pos = -1;                                          // the carousel's place, on its way to the cursor

    static u32 name_colour(const Entry &e, bool here) { return e.warn ? (here ? S_ROW_WARN : S_WARN) : here ? S_ROW_TEXT : S_TEXT; }
    static u32 over(u32 d, u32 s) {
        const u32 a = s >> 24;
        if (a == 255) return s;
        u32 r = 0xff000000u;
        for (int k = 0; k < 24; k += 8) r |= ((d >> k & 255) * (255 - a) + (s >> k & 255) * a) / 255 << k;
        return r;
    }
    // game k's icon at that size, its corners round; one without, its first letter. fade: 0 to 255, how much of it there is
    void icon(Canvas &c, int k, int size, int x, int y, int fade = 255) {
        const Entry &e = of(k);
        const int id = shown[(size_t)k];
        auto it = scaled.find({id, size});
        if (it == scaled.end()) {
            if (scaled.size() > 400) scaled.clear();
            it = scaled.emplace(std::make_pair(id, size), std::vector<u32>((size_t)size * size)).first;
            std::vector<u32> &to = it->second;
            const float up = (float)size / (float)std::max(1, e.side), r = (float)size / 8;
            for (int j = 0; j < size; j++)
                for (int i = 0; i < size; i++) {
                    // (the corners)
                    const float cx = std::max({r - (float)i - 0.5f, (float)i + 0.5f - ((float)size - r), 0.0f}), cy = std::max({r - (float)j - 0.5f, (float)j + 0.5f - ((float)size - r), 0.0f});
                    const float in = std::clamp(r + 0.5f - std::sqrt(cx * cx + cy * cy), 0.0f, 1.0f);
                    u32 &p = to[(size_t)j * size + i];
                    if (e.icon.empty()) {
                        p = (S_LINE & 0xffffff) | (u32)(in * 255) << 24;
                        continue;
                    }
                    if (up < 0.75f) {  // (much smaller: the mean of what is under it)
                        const int x0 = (int)((float)i / up), x1 = std::clamp((int)((float)(i + 1) / up), x0 + 1, e.side), y0 = (int)((float)j / up), y1 = std::clamp((int)((float)(j + 1) / up), y0 + 1, e.side);
                        u32 sum[4] = {};
                        for (int y = y0; y < y1; y++)
                            for (int x = x0; x < x1; x++) {
                                const u32 s = e.icon[(size_t)y * e.side + x], a = s >> 24;
                                sum[3] += a;
                                for (int b = 0; b < 3; b++) sum[b] += (s >> 8 * b & 255) * a;
                            }
                        if (sum[3]) p = (u32)((float)sum[3] / (float)((x1 - x0) * (y1 - y0)) * in) << 24 | sum[0] / sum[3] | sum[1] / sum[3] << 8 | sum[2] / sum[3] << 16;
                        continue;
                    }
                    float u = ((float)i + 0.5f) / up - 0.5f, v = ((float)j + 0.5f) / up - 0.5f;
                    const float fu = std::floor(u), fv = std::floor(v);
                    float tu = u - fu, tv = v - fv;
                    if (e.pixels && up > 1) tu = std::clamp((tu - 0.5f) * up + 0.5f, 0.0f, 1.0f), tv = std::clamp((tv - 0.5f) * up + 0.5f, 0.0f, 1.0f);
                    float sum[4] = {};
                    for (int q = 0; q < 4; q++) {
                        const int px = std::clamp((int)fu + (q & 1), 0, e.side - 1), py = std::clamp((int)fv + (q >> 1), 0, e.side - 1);
                        const u32 s = e.icon[(size_t)py * e.side + px];
                        const float w = (q & 1 ? tu : 1 - tu) * (q >> 1 ? tv : 1 - tv) * (float)(s >> 24) / 255;
                        sum[3] += w;
                        for (int b = 0; b < 3; b++) sum[b] += w * (float)(s >> 8 * b & 255);
                    }
                    if (sum[3] > 0.002f) {
                        p = (u32)std::lround(sum[3] * in * 255) << 24;
                        for (int b = 0; b < 3; b++) p |= (u32)std::clamp(std::lround(sum[b] / sum[3]), 0l, 255l) << 8 * b;
                    }
                }
        }
        const std::vector<u32> &from = it->second;
        for (int j = std::max(0, -y); j < size && y + j < 720; j++) {
            u32 *row = c.px + (size_t)(y + j) * c.stride;
            for (int i = std::max(0, -x); i < size && x + i < 1280; i++) {
                u32 s = from[(size_t)j * size + i];
                if (fade < 255) s = (s & 0xffffff) | (s >> 24) * (u32)fade / 255 << 24;
                if (s >> 24) row[x + i] = over(row[x + i], s);
            }
        }
        if (e.icon.empty()) {
            const std::string l = plain_name(e.name, 40).substr(0, 1);
            const int z = std::max(1, size / 32);
            c.text(x + size / 2 - 8 * z, y + size / 2 - 8 * z, l.c_str(), theme::readable(S_TEXT, S_LINE), z);
        }
    }

    // a name in lines of `most` letters, two at the most
    static std::vector<std::string> two(const std::string &name, int most) {
        std::vector<std::string> l = wrap(plain_name(name, 200).c_str(), most * 16);
        if (l.size() > 2) l.resize(2), l[1] = plain_name(l[1] + "....", (size_t)most);
        return l;
    }

    void grid(Canvas &c, int at, int bottom, std::vector<Zone> &zones) {
        constexpr int k_across = 5, k_w = 240;
        const int k_h = std::min(184, (bottom - 94) / 3), k_icon = k_h - 72;
        const int n = (int)shown.size(), lines = (n + k_across - 1) / k_across, top = std::clamp(at / k_across - 1, 0, std::max(lines - 3, 0));
        for (int k = top * k_across; k < n && k < (top + 3) * k_across; k++) {
            const Entry &e = of(k);
            const int x = 34 + k % k_across * k_w, y = 94 + (k / k_across - top) * k_h;
            const bool here = k == at;
            if (here) c.round_rect(x + 2, y, k_w - 8, k_h - 6, 16, S_HI), c.round_rect(x + 6, y + 4, k_w - 16, k_h - 14, 13, S_ROW);
            icon(c, k, k_icon, x + (k_w - 4 - k_icon) / 2, y + 12);
            const auto l = two(e.name, 13);
            for (size_t i = 0; i < l.size(); i++) c.text(x + 2 + (k_w - 8 - text_w(l[i])) / 2, y + k_h - 52 + 20 * (int)i, l[i].c_str(), name_colour(e, here));
            zones.push_back({x, y, k_w, k_h, 0, k});
        }
        bar(c, 1246, 98, 3 * k_h - 14, top, 3, lines);
    }

    void small(Canvas &c, int at, int bottom, std::vector<Zone> &zones) {
        constexpr int k_across = 9, k_w = 130;
        const int k_h = std::clamp((bottom - 216) / 4, 84, 106);  // (less where a line of words is under them)
        const int n = (int)shown.size(), lines = (n + k_across - 1) / k_across, top = std::clamp(at / k_across - 1, 0, std::max(lines - 4, 0));
        // the chosen one's name in a balloon over its icon
        const int ax = 50 + at % k_across * k_w + k_w / 2, ay = 216 + (at / k_across - top) * k_h;
        const Entry &e = of(at);
        c.round_rect(50, 98, 1172, 92, 18, S_ROW);
        const std::string name = plain_name(e.name, 35);
        c.text(640 - text_w(name, 2) / 2, e.note.empty() ? 128 : 114, name.c_str(), name_colour(e, true), 2);
        const std::string note = plain_name(e.note, 70);
        c.text(640 - text_w(note) / 2, 158, note.c_str(), e.warn ? S_ROW_WARN : S_ROW_DIM);
        if (ay < 230) c.tri((float)ax - 14, 190, (float)ax + 14, 190, (float)ax, 206, S_ROW);
        for (int k = top * k_across; k < n && k < (top + 4) * k_across; k++) {
            const int x = 50 + k % k_across * k_w, y = 216 + (k / k_across - top) * k_h;
            const bool here = k == at;
            const int plate = here ? k_h - 6 : k_h - 14, i = here ? std::min(80, k_h - 24) : 64;
            const int px = x + (k_w - plate) / 2, py = y + (k_h - plate) / 2 - 2;
            if (here) c.round_rect(px - 4, py - 4, plate + 8, plate + 8, 20, S_HI);
            c.round_rect(px, py, plate, plate, 16, here ? S_BG : S_ROW);
            icon(c, k, i, x + (k_w - i) / 2, y + (k_h - i) / 2 - 2);
            if (of(k).warn) c.round_rect(px + plate - 20, py + 6, 14, 14, 7, S_WARN);
            zones.push_back({x, y, k_w, k_h, 0, k});
        }
        bar(c, 1246, 216, 4 * k_h - 8, top, 4, lines);
    }

    void carousel(Canvas &c, int at, int bottom, std::vector<Zone> &zones) {
        const int n = (int)shown.size();
        if (pos < 0 || std::fabs(pos - (float)at) > 6) pos = (float)at;
        pos += ((float)at - pos) * 0.28f;
        if (std::fabs(pos - (float)at) < 0.01f) pos = (float)at;
        struct Place { int k, size, x; };
        std::vector<Place> v;
        for (int k = std::max(0, (int)pos - 5); k < n && k <= (int)pos + 6; k++) {
            const float d = (float)k - pos, a = std::fabs(d);
            const float size = a < 1 ? 264 - 112 * a : std::max(60.0f, 152 - 28 * (a - 1));
            const float x = 640 + (d < 0 ? -1 : 1) * (a < 1 ? 250 * a : 250 + 158 * (a - 1));
            v.push_back({k, (int)std::lround(size / 4) * 4, (int)std::lround(x)});
        }
        std::sort(v.begin(), v.end(), [](const Place &a, const Place &b) { return a.size < b.size; });  // (the largest over the others)
        for (const Place &p : v) {
            const int y = 292 - p.size / 2;
            if (p.x + p.size / 2 < 0 || p.x - p.size / 2 > 1280) continue;
            if (p.k == at) c.round_rect(p.x - p.size / 2 - 12, y - 12, p.size + 24, p.size + 24, p.size / 8 + 12, S_HI), c.round_rect(p.x - p.size / 2 - 7, y - 7, p.size + 14, p.size + 14, p.size / 8 + 7, S_BG);
            icon(c, p.k, p.size, p.x - p.size / 2, y, p.k == at ? 255 : std::clamp(280 - 40 * std::abs(p.k - at), 90, 255));
            zones.push_back({p.x - p.size / 2, y, p.size, p.size, 0, p.k});
        }
        std::reverse(zones.end() - (long)std::min(zones.size(), v.size()), zones.end());  // (and the first to be touched)
        const Entry &e = of(at);
        const auto l = two(e.name, 37);
        int y = 470;
        for (const std::string &t : l) c.text(640 - text_w(t, 2) / 2, y, t.c_str(), e.warn ? S_WARN : S_TEXT, 2), y += 42;
        const std::string note = plain_name(e.note, 72);
        c.text(640 - text_w(note) / 2, y + 6, note.c_str(), e.warn ? S_WARN : S_DIM);
        // where in the list this is
        const int w = 400, b = std::max(16, w / n);
        if (n > 1) c.round_rect(640 - w / 2, bottom - 20, w, 6, 3, S_ROW), c.round_rect(640 - w / 2 + (int)((float)(w - b) * pos / (float)(n - 1)), bottom - 20, b, 6, 3, S_HI);
    }

    void details(Canvas &c, int at, int bottom, std::vector<Zone> &zones) {
        constexpr int k_h = 42;
        const int k_rows = (bottom - 98) / k_h;
        const int n = (int)shown.size(), top = std::clamp(at - k_rows / 2, 0, std::max(n - k_rows, 0));
        for (int k = top; k < n && k < top + k_rows; k++) {
            const int y = 98 + k_h * (k - top);
            if (k == at) chosen(c, 30, y, 548, k_h - 2);
            c.text(52, y + 12, plain_name(of(k).name, 32).c_str(), name_colour(of(k), k == at));
            zones.push_back({30, y, 560, k_h, 0, k});
        }
        bar(c, 586, 98, k_rows * k_h - 4, top, k_rows, n);
        c.rect(606, 98, 1, bottom - 98, S_LINE);
        const Entry &e = of(at);
        c.round_rect(636, 106, 204, 204, 24, S_ROW);
        icon(c, at, 176, 650, 120);
        int y = 112;
        for (const std::string &t : wrap(plain_name(e.name, 200).c_str(), 380)) {
            if (y > 270) break;
            c.text(864, y, t.c_str(), S_TEXT), y += 24;
        }
        y = 336;
        for (const auto &[k, v] : e.facts) {
            if (y + 20 > bottom) break;
            const std::string said = plain_name(v, 160);
            if (said.find_first_not_of(' ') == said.npos) continue;  // (a maker in letters the font lacks)
            c.text(636, y, k.c_str(), S_DIM);
            for (const std::string &t : wrap(said.c_str(), 1240 - 820)) {
                if (y + 20 > bottom) break;
                c.text(820, y, t.c_str(), S_VALUE), y += 24;
            }
            y += 10;
        }
        if (e.warn && !e.note.empty())
            for (const std::string &t : wrap(plain_name(e.note, 160).c_str(), 600)) {
                if (y + 20 > bottom) break;
                c.text(636, y, t.c_str(), S_WARN), y += 24;
            }
    }
};

// pictures for what isn't a game, 16 x 16 and as large as the views want
inline std::vector<u32> drawn(const char *const (&rows)[16], std::initializer_list<std::pair<char, u32>> colours) {
    std::vector<u32> v(16 * 16, 0);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
            for (const auto &[c, to] : colours)
                if (rows[y][x] == c) v[(size_t)y * 16 + x] = to;
    return v;
}
inline std::vector<u32> folder_icon() {
    static const char *const k_rows[16] = {"................", "................", ".dddddd.........", ".dlllld.........", ".dllllddddddddd.", ".dlllllllllllld.",
                                           ".dddddddddddddd.", ".dmmmmmmmmmmmmd.", ".dmmmmmmmmmmmmd.", ".dmmmmmmmmmmmmd.", ".dmmmmmmmmmmmmd.", ".dmmmmmmmmmmmmd.",
                                           ".dmmmmmmmmmmmmd.", ".dddddddddddddd.", "................", "................"};
    return drawn(k_rows, {{'d', theme::rgb(0xa8700f)}, {'l', theme::rgb(0xf7d488)}, {'m', theme::rgb(0xf0b53c)}});
}
inline std::vector<u32> cable_icon() {  // an Advance, and its cable
    static const char *const k_rows[16] = {"......kkkk......", ".......kk.......", ".......kk.......", "..bbbbbbbbbbbb..", ".bbbbbbbbbbbbbb.", "bbbddddddddddbbb",
                                           "bwbdggggggggdbrb", "wwwdggggggggdrbb", "bwbdggggggggdbbb", "bbbdggggggggdbbb", "bbbddddddddddbbb", "bbbbbbbbbbbbbbbb",
                                           ".bbbbbbbbbbbbbb.", "..bbbbbbbbbbbb..", "................", "................"};
    return drawn(k_rows, {{'b', theme::rgb(0x5a4fb0)}, {'d', theme::rgb(0x23204a)}, {'g', theme::rgb(0x9fd6b8)}, {'w', theme::rgb(0xe6e6f0)}, {'r', theme::rgb(0xe05a78)}, {'k', theme::rgb(0x6f6f7a)}});
}
}  // namespace games_list
