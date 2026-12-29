// The screen layouts: where the 3DS's two screens go in the console's 1280x720 picture. The eight every game has, then the game's
// own, made in the PC tool's Layouts section and sent with the game as <game folder>/layouts.txt:
//
//     layout = My layout          a new layout starts; its name (ASCII, 24 characters at most)
//     top = 0 120 800 480         a top screen: x y width height, in 1280x720 pixels
//     bottom = 800 180 480 360    a bottom screen; either may be there more than once, or not at all
//     top = 0 0 400 240 60        a fifth number: the screen's opacity in per cent (10 to 100; 100 without it). The screens are
//                                 drawn in the order they are written, so one less than opaque shows those before it through
//     top = 0 0 432 720 100 90    a sixth: the screen turned clockwise, 0, 90, 180 or 270 degrees (for the console held upright: the
//                                 width and height are then of the turned picture, 240 by 400 in its proportions)
//     top = 0 0 1280 720 100 0 wide    the word after them: a top screen at 16:9, for a game whose camera is (below); in any other
//                                 game it keeps its own 5:3 inside that rectangle
//     picture = frame.png         a picture of the player's own around the screens (sdmc:/3ds-nx/layouts/pictures, or <game folder>/pictures):
//     picture = frame.png front   and over them, so that the screens are seen through its holes
//     wide = 1                    the game draws its top screen for 16:9 (a patch: tools/switch/wide.py, or a mod): every layout's
//                                 top screen, the eight's too, then has those proportions
//
// Every game has the player's own too, sdmc:/3ds-nx/layouts/3ds.txt (a DS game, ds.txt), in the same form. Both files are written by the
// editor in the game's menu (layout_editor.h). A DS game uses all this with its own two screens, both 256x192 (ds()).
//
// A screen drawn more than once costs one more textured rectangle each: nothing that shows in the frame rate.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>

#include "../card.h"
#include "aspect.h"

namespace layouts {

// the screens are a DS's (set before anything else here is used)
inline bool &ds() {
    static bool d = false;
    return d;
}
inline int across(int screen) { return ds() ? 256 : screen ? 320 : 400; }  // a screen's size in its own pixels
inline int down(int) { return ds() ? 192 : 240; }

struct Rect {
    int x, y, w, h;
    bool contains(int px, int py) const { return w > 0 && px >= x && py >= y && px < x + w && py < y + h; }
};
struct Item {
    int screen;  // 0 top, 1 bottom
    Rect r;
    int opacity = 100;  // per cent
    int turn = 0;       // quarter turns clockwise
    bool wide = false;  // asked for at 16:9
    // a point of the window in r to the screen's own pixel (sw x sh: 400 or 320 by 240)
    void to_screen(int px, int py, int sw, int sh, int *sx, int *sy) const {
        const int u = px - r.x, v = py - r.y;  // (0..w, 0..h)
        int x, y;
        switch (turn & 3) {
        case 1: x = v * sw / r.h, y = (r.w - 1 - u) * sh / r.w; break;  // the screen's top along the window's right
        case 2: x = (r.w - 1 - u) * sw / r.w, y = (r.h - 1 - v) * sh / r.h; break;
        case 3: x = (r.h - 1 - v) * sw / r.h, y = u * sh / r.w; break;  // its top along the left
        default: x = u * sw / r.w, y = v * sh / r.h;
        }
        *sx = std::clamp(x, 0, sw - 1), *sy = std::clamp(y, 0, sh - 1);
    }
    // the other way: the screen's pixel to the window's
    void to_window(int sx, int sy, int sw, int sh, int *px, int *py) const {
        int u, v;
        switch (turn & 3) {
        case 1: v = sx * r.h / sw, u = r.w - 1 - sy * r.w / sh; break;
        case 2: u = r.w - 1 - sx * r.w / sw, v = r.h - 1 - sy * r.h / sh; break;
        case 3: v = r.h - 1 - sx * r.h / sw, u = sy * r.w / sh; break;
        default: u = sx * r.w / sw, v = sy * r.h / sh;
        }
        *px = r.x + u, *py = r.y + v;
    }
};
enum From { BUILT, GAME, OTHER, EVERY };  // whose a layout is: the program's; the game's (its layouts.txt); a mod's or a patch's; every game's
struct Layout {
    std::string name;
    std::vector<Item> items;
    From from = BUILT;
    std::string picture;  // around the screens: a file's name, "" none
    bool front = false;   // it goes over them
    float room = 1;       // how much wider than 4:3 a 3DS's bottom screens are here (change_shape)
    bool gone = false;    // deleted while the game runs: it keeps its place (other threads read the table) and isn't shown or saved
    // the bottom screen a point is on, for the touch screen (the one drawn last is on top); null: none
    const Item *bottom_at(int px, int py) const {
        for (size_t i = items.size(); i-- > 0;)
            if (items[i].screen == 1 && items[i].r.contains(px, py)) return &items[i];
        return nullptr;
    }
    // the largest bottom screen, where the stick's pointer is drawn; null: the layout has none
    const Item *bottom() const {
        const Item *best = nullptr;
        for (const Item &it : items)
            if (it.screen == 1 && (!best || it.r.w * it.r.h > best->r.w * best->r.h)) best = &it;
        return best;
    }
};

// A top screen drawn at 16:9 (a layout of a wide-screen patch, or the player's own): wider than its 5:3 by more than a rounding
inline bool wide(const Layout &l) {
    if (ds()) return false;
    for (const Item &it : l.items)
        if (it.screen == 0 && ((it.turn & 1) ? it.r.h * 100 > it.r.w * 172 : it.r.w * 100 > it.r.h * 172)) return true;
    return false;
}
// the game draws its top screen for 16:9 ("wide = 1")
inline bool &game_wide() {
    static bool w = false;
    return w;
}
// The game has a 16:9 patch from the NRO with no game inside (port/direct/wide.cpp), with no layouts.txt. 1: in its code for good, as
// "wide = 1" with the two layouts the build tool writes for one (tools/switch/layouts.py's WIDE). 2: turned on only while a layout
// with a 16:9 top screen is the chosen one (wide_now): the two layouts are added and every other one stays as it is, its picture too
inline int &patched_wide() {
    static int w = 0;
    return w;
}
// The menus' "Aspect ratio" of each screen (aspect.h), over every layout: at() gives them with the screens so. A 3DS's top screen goes from 5:3
// to 16:9 (WIDER: the vertex programs show more at the sides, pica.h's widen_of); its bottom one, and a DS's two when STRETCHED, as wide as the
// room beside them lets them be
inline std::atomic<int> &shape(int screen) {
    static std::atomic<int> s[2] = {{aspect::ORIGINAL}, {aspect::ORIGINAL}};
    return s[screen & 1];
}
// The picture that a 3DS's bottom screen shows now was drawn with more at its sides (gl_backend.cpp's gl_bottom_wider, for WIDER): a flat one wasn't,
// and is seen in its own shape
inline std::atomic<bool> &bottom_wider() {
    static std::atomic<bool> w{false};
    return w;
}
inline bool reshaped(int screen) {
    if (ds()) return shape(screen) == aspect::STRETCHED;
    if (screen) return shape(1) == aspect::STRETCHED || (shape(1) == aspect::WIDER && bottom_wider());
    return shape(0) != aspect::ORIGINAL && !game_wide();
}
// what the menus say in amber of a layout, or null
inline const char *warning(const Layout &l) {
    if (!wide(l) || (reshaped(0) && patched_wide() != 2)) return nullptr;  // (the row that made it so has said it)
    return game_wide() || patched_wide() == 2 ? "16:9: this game's picture is wider than it was made for. It can show graphical glitches, mostly at the sides."
                       : "16:9: this game isn't patched for it, so the picture is only stretched.";
}

// A top screen at the proportions a:b (across its own picture) in place of the ones it has: as high as it was and wider or narrower
// about its middle if that fits in the picture and covers no screen it left free; else as wide as it was, and lower or higher
inline void reshape(Layout &l, size_t n, int a, int b) {
    const Rect o = l.items[n].r;
    const bool turned = l.items[n].turn & 1;
    auto overlap = [](const Rect &p, const Rect &q) { return p.x < q.x + q.w && q.x < p.x + p.w && p.y < q.y + q.h && q.y < p.y + p.h; };
    auto fits = [&](const Rect &r) {
        if (r.x < 0 || r.y < 0 || r.x + r.w > 1280 || r.y + r.h > 720) return false;
        for (size_t i = 0; i < l.items.size(); i++)
            if (i != n && overlap(r, l.items[i].r) && !overlap(o, l.items[i].r)) return false;
        return true;
    };
    Rect tall = o, broad = o;  // (its own height kept; its own width kept)
    if (turned) tall.h = (o.w * a + b / 2) / b, tall.y = o.y + (o.h - tall.h) / 2, broad.w = (o.h * b + a / 2) / a, broad.x = o.x + (o.w - broad.w) / 2;
    else tall.w = (o.h * a + b / 2) / b, tall.x = o.x + (o.w - tall.w) / 2, broad.h = (o.w * b + a / 2) / a, broad.y = o.y + (o.h - broad.h) / 2;
    l.items[n].r = fits(tall) ? tall : fits(broad) ? broad : o;
}
// the layouts as this game needs them, once they are all read
inline void suit(std::vector<Layout> &t) {
    if (ds()) return;
    for (Layout &l : t)
        for (size_t i = 0; i < l.items.size(); i++) {
            Item &it = l.items[i];
            if (it.screen != 0) continue;
            const int across = it.turn & 1 ? it.r.h : it.r.w, down = it.turn & 1 ? it.r.w : it.r.h;
            const bool own = across * 100 > down * 163 && across * 100 < down * 170;  // (5:3, as near as whole numbers leave it)
            if (game_wide() && own) reshape(l, i, 16, 9);
            else if (!game_wide() && it.wide && patched_wide() != 2) reshape(l, i, 5, 3);  // (2: the patch is on in just these)
        }
}

// a screen at its own proportions (as near as whole numbers leave it)
inline bool in_shape(const Item &it) {
    const int a = it.turn & 1 ? it.r.h : it.r.w, b = it.turn & 1 ? it.r.w : it.r.h;
    return ds() || it.screen ? a * 100 > b * 130 && a * 100 < b * 137 : a * 100 > b * 163 && a * 100 < b * 170;
}
// A 4:3 screen wider, up to 16:9: as much as there is room for at its sides, both alike, without covering a screen it left free. both: so is the
// other one. One laid over another has all of it, as far from the picture's edge as it was. Gives how many times wider it can be; now: and makes it so
// (most: at most this)
inline float widen(Layout &l, size_t n, bool both, bool now = true, float most = 16.0f / 12) {
    const Rect o = l.items[n].r;
    const auto over = [](const Rect &p, const Rect &q) { return p.x < q.x + q.w && q.x < p.x + p.w && p.y < q.y + q.h && q.y < p.y + p.h; };
    bool laid = !(l.items[n].turn & 1);
    if (laid) {
        laid = false;
        for (size_t i = 0; i < n; i++) laid = laid || over(o, l.items[i].r);
    }
    if (laid) {
        const int w = std::min({(int)(o.w * most), o.h * 16 / 9, 1280 - 2 * std::max(0, std::min(o.x, 1280 - o.x - o.w))});
        if (w <= o.w) return 1;
        const int left = std::max(0, o.x), right = std::max(0, 1280 - o.x - o.w), edge = std::min(left, right);
        if (now) l.items[n].r.w = w, l.items[n].r.x = std::clamp(o.x - (w - o.w) / 2, edge, 1280 - edge - w);
        return (float)w / o.w;
    }
    const bool turned = l.items[n].turn & 1;
    int more = turned ? std::min({(o.w * 16 / 9 - o.h) / 2, o.y, 720 - o.y - o.h}) : std::min({(o.h * 16 / 9 - o.w) / 2, o.x, 1280 - o.x - o.w});
    for (size_t i = 0; i < l.items.size(); i++) {
        const Rect &q = l.items[i].r;
        const bool apart_x = q.x >= o.x + o.w || o.x >= q.x + q.w, apart_y = q.y >= o.y + o.h || o.y >= q.y + q.h;
        if (i == n || (!apart_x && !apart_y)) continue;
        // (half of what is between them when the other one is widened too)
        const int share = both || l.items[i].screen == l.items[n].screen ? 2 : 1;
        if (turned ? !apart_x : !apart_y) more = std::min(more, (turned ? std::max(q.y - o.y - o.h, o.y - q.y - q.h) : std::max(q.x - o.x - o.w, o.x - q.x - q.w)) / share);
    }
    const int was = turned ? o.h : o.w;
    more = std::min(more, (int)((most - 1) * was / 2 + 0.01f));
    if (more <= 0) return 1;
    if (now) {
        if (turned) l.items[n].r.y -= more, l.items[n].r.h += 2 * more;
        else l.items[n].r.x -= more, l.items[n].r.w += 2 * more;
    }
    return 1 + 2.0f * more / was;
}
// which: the screens to change, 1 the top, 2 the bottom, 3 both
inline void change_shape(Layout &l, int which) {
    l.room = 1;
    if (!l.picture.empty()) return;  // (the player's picture has a place made for each screen)
    std::vector<bool> own;
    for (const Item &it : l.items) own.push_back(in_shape(it) && (which >> it.screen & 1));
    for (size_t i = 0; i < l.items.size(); i++) {
        if (!own[i]) continue;
        if (ds()) widen(l, i, which == 3);
        else if (!l.items[i].screen) reshape(l, i, 16, 9);
    }
    if (ds() || !(which & 2)) return;
    // (a 3DS's bottom screen, shown twice or more: as much wider in each place, what is drawn is one picture)
    float room = 2;
    for (size_t i = 0; i < l.items.size(); i++)
        if (l.items[i].screen) room = std::min(room, own[i] ? widen(l, i, false, false) : 1);
    if (room <= 1.01f || room >= 2) return;
    l.room = 2;
    for (size_t i = 0; i < l.items.size(); i++)
        if (l.items[i].screen) l.room = std::min(l.room, widen(l, i, false, true, room));
}

// the same screens in the same places
inline bool same(const Layout &a, const Layout &b) {
    auto equal = [](const Item &p, const Item &q) {
        return p.screen == q.screen && p.r.x == q.r.x && p.r.y == q.r.y && p.r.w == q.r.w && p.r.h == q.r.h && p.opacity == q.opacity && p.turn == q.turn;
    };
    return a.items.size() == b.items.size() && std::equal(a.items.begin(), a.items.end(), b.items.begin(), equal);
}

constexpr int BUILT_IN = 8;
constexpr int MAX_LAYOUTS = 32;  // the eight, twenty of the player's own, the 16:9 patch's or a mod's, Hybrid and Overlay (a bit each in the options' r3_layouts; a menu row each)
constexpr int MAX_ITEMS = 8;

// 1280x720: the top screen is 400x240, the bottom 320x240
inline std::vector<Layout> &table() {
    static std::vector<Layout> t = {
        {"Side by side", {{0, {0, 120, 800, 480}}, {1, {800, 180, 480, 360}}}},
        {"Large top", {{0, {0, 72, 960, 576}}, {1, {960, 240, 320, 240}}}},
        {"Large bottom", {{0, {0, 0, 320, 192}}, {1, {320, 0, 960, 720}}}},
        {"Top only", {{0, {40, 0, 1200, 720}}}},
        {"Bottom only", {{1, {160, 0, 960, 720}}}},
        // (the top above the bottom, as on the 3DS, both at 1.5 times: built in rather than each player's own layouts.txt)
        {"Stacked", {{0, {340, 0, 600, 360}}, {1, {400, 360, 480, 360}}}},
        // (the console held upright, like a book: both screens turned a quarter, the top one on the side that is up)
        {"Upright (right up)", {{0, {694, 0, 432, 720}, 100, 1}, {1, {154, 0, 540, 720}, 100, 1}}},
        {"Upright (left up)", {{0, {154, 0, 432, 720}, 100, 3}, {1, {586, 0, 540, 720}, 100, 3}}},
    };
    return t;
}
// a DS's eight in the same places' stead (load): both screens are 4:3
inline std::vector<Layout> ds_built_in() {
    return {
        {"Side by side", {{0, {0, 120, 640, 480}}, {1, {640, 120, 640, 480}}}},
        {"Large top", {{0, {0, 0, 960, 720}}, {1, {960, 480, 320, 240}}}},
        {"Large bottom", {{1, {0, 0, 960, 720}}, {0, {960, 0, 320, 240}}}},
        {"Stacked", {{0, {400, 0, 480, 360}}, {1, {400, 360, 480, 360}}}},
        {"Top only", {{0, {160, 0, 960, 720}}}},
        {"Bottom only", {{1, {160, 0, 960, 720}}}},
        {"Book", {{0, {100, 0, 540, 720}, 100, 3}, {1, {640, 0, 540, 720}, 100, 3}}},  // (games played with the DS on its side)
        {"Book, the other way", {{0, {640, 0, 540, 720}, 100, 1}, {1, {100, 0, 540, 720}, 100, 1}}},
    };
}
inline int count() { return (int)table().size(); }
// The two screens changed over (a button combination, or a stick's click): every layout has a second form with each screen in the
// other's place, as large as it fits there in its own proportions. at() gives the form that is on.
inline std::atomic<bool> &swapped() {
    static std::atomic<bool> s{false};
    return s;
}
inline std::vector<Layout> &swapped_table() {
    static std::vector<Layout> t;
    return t;
}
inline std::vector<Layout> &shaped_table(bool swapped, int which) {  // both forms again, with other shapes (change_shape's which)
    static std::vector<Layout> t[2][3];
    return t[swapped][which - 1];
}
inline const Layout &at(int i) {
    const size_t k = (size_t)std::clamp(i, 0, count() - 1);
    const bool other = swapped() && k < swapped_table().size();
    if (const int which = (int)reshaped(0) | (int)reshaped(1) << 1; which && k < shaped_table(other, which).size()) return shaped_table(other, which)[k];
    return other ? swapped_table()[k] : table()[k];
}
// how much wider a 3DS's bottom screen could be shown than its 4:3 in this layout, for WIDER (1: not at all)
inline float bottom_room(int i) {
    const size_t k = (size_t)std::clamp(i, 0, count() - 1);
    const std::vector<Layout> &t = shaped_table(swapped() && k < swapped_table().size(), (int)reshaped(0) | 2);
    return !ds() && k < t.size() ? t[k].room : 1;
}
// A point of the window over a 3DS's bottom screen: its own pixel. False: none of its (where more is seen at the sides there is nothing to touch)
inline bool to_bottom(const Layout &l, int px, int py, int *sx, int *sy) {
    const Item *b = l.bottom_at(px, py);
    if (!b) return false;
    b->to_screen(px, py, 320 * 8, 240, sx, sy);
    const float x = shape(1) == aspect::WIDER ? 160 + (*sx / 8.0f - 160) * l.room : *sx / 8.0f;
    if (x < 0 || x >= 320) return false;
    return *sx = (int)x, true;
}
inline void from_bottom(const Layout &l, const Item &b, int sx, int sy, int *px, int *py) {
    b.to_window(shape(1) == aspect::WIDER ? 160 + (int)((sx - 160) / l.room) : sx, sy, 320, 240, px, py);
}
inline Item swap_item(const Item &it, bool alone) {
    Item o = it;
    o.screen = !it.screen, o.wide = false;
    const bool turned = it.turn & 1;
    const Rect in = alone ? Rect{0, 0, 1280, 720} : it.r;
    int a = o.screen || ds() ? 4 : game_wide() ? 16 : 5, b = o.screen || ds() ? 3 : game_wide() ? 9 : 3;
    if (turned) std::swap(a, b);
    o.r.w = std::min(in.w, in.h * a / b), o.r.h = std::min(in.h, in.w * b / a);
    o.r.x = in.x + (in.w - o.r.w) / 2, o.r.y = in.y + (in.h - o.r.h) / 2;
    return o;
}
// The second forms, once every layout is read (load) or one changes (set_overlay). In place where it can be: the threads that draw
// and take the touch read them meanwhile.
inline void make_swapped() {
    std::vector<Layout> &s = swapped_table();
    const std::vector<Layout> &t = table();
    s.reserve(MAX_LAYOUTS);
    if (s.size() != t.size()) s.resize(t.size());
    for (size_t i = 0; i < t.size(); i++) {
        if (s[i].name != t[i].name) s[i].name = t[i].name;
        s[i].picture = t[i].picture, s[i].front = t[i].front, s[i].from = t[i].from;
        if (s[i].items.size() != t[i].items.size()) s[i].items = t[i].items;
        for (size_t k = 0; k < t[i].items.size(); k++) s[i].items[k] = swap_item(t[i].items[k], t[i].items.size() == 1);
    }
    for (int form = 2; form < 8; form++) {
        const int other = form & 1, which = form >> 1;
        const std::vector<Layout> &from = other ? s : t;
        std::vector<Layout> &to = shaped_table(other, which);
        to.reserve(MAX_LAYOUTS);
        if (to.size() != from.size()) to.resize(from.size());
        for (size_t i = 0; i < from.size(); i++) {
            Layout l = from[i];
            change_shape(l, which);
            Layout &o = to[i];
            if (o.name != l.name) o.name = l.name;
            o.picture = l.picture, o.front = l.front, o.from = l.from, o.gone = l.gone, o.room = l.room;
            if (o.items.size() != l.items.size()) o.items = l.items;
            else std::copy(l.items.begin(), l.items.end(), o.items.begin());
        }
    }
}
// Overlay, one of the two every game gets after its own: the top screen as large as it goes and the bottom one over a corner of it.
// The size is the small screen's width in per cent of the picture's; the corners: 0 bottom right, 1 bottom left, 2 top left, 3 top right
inline constexpr const char *k_overlay = "Overlay", *k_hybrid = "Hybrid";
inline int &overlay_at() {  // its place in the table, -1 not there
    static int i = -1;
    return i;
}
struct Overlay {
    int size = 28, opacity = 80, corner = 0;
};
inline Rect overlay_rect(const Overlay &o) {
    const int w = 1280 * std::clamp(o.size, 15, 50) / 100, h = w * 3 / 4;
    const bool left = o.corner == 1 || o.corner == 2, up = o.corner >= 2;
    return {left ? 12 : 1280 - 12 - w, up ? 12 : 720 - 12 - h, w, h};
}
inline void set_overlay(const Overlay &o) {
    if (overlay_at() < 0) return;
    Item &it = table()[(size_t)overlay_at()].items[1];
    it.r = overlay_rect(o), it.opacity = std::clamp(o.opacity, 10, 100);
    make_swapped();
}
inline unsigned all_bits() { return count() >= 32 ? ~0u : (1u << count()) - 1; }

// The layouts a game leaves out, by name: they aren't in the menu's choice, nor in the right stick's turn. As the options' bits (r3_layouts:
// those it has) and as a line of its file, so that layouts made or taken away for every game move nobody's choices
inline std::string left_out(unsigned bits) {
    std::string s;
    for (int i = 0; i < count() && i < 32; i++)
        if (!(bits >> i & 1) && !table()[(size_t)i].gone) s += (s.empty() ? "" : "|") + table()[(size_t)i].name;
    return s;
}
inline int named(const std::string &name, int guess = -1) {  // its place (guess: the one to take if it has that name), or -1
    if (guess >= 0 && guess < count() && table()[(size_t)guess].name == name) return guess;
    for (int i = 0; i < count(); i++)
        if (table()[(size_t)i].name == name && !table()[(size_t)i].gone) return i;
    return -1;
}
inline unsigned bits_without(const std::string &names) {
    unsigned bits = all_bits();
    for (size_t at = 0; at < names.size();) {
        const size_t e = std::min(names.find('|', at), names.size());
        if (const int i = named(names.substr(at, e - at)); i >= 0 && i < 32) bits &= ~(1u << i);
        at = e + 1;
    }
    return bits ? bits : all_bits();
}
inline int step_shown(int from, int step, unsigned bits) {  // the next one the game has (from, if there is no other)
    const int n = count();
    for (int k = 1; k <= n; k++) {
        const int i = ((from + step * k) % n + n) % n;
        if (!table()[(size_t)i].gone && (i >= 32 || bits >> i & 1)) return i;
    }
    return from;
}

// One layouts.txt's layouts, after those there are. Returns how many were added; a line it can't read is skipped and said in `problems`.
inline int add(const std::string &file, std::string *problems = nullptr, From from = OTHER) {
    std::vector<Layout> &t = table();
    const size_t first = t.size();
    FILE *f = fopen(file.c_str(), "r");
    if (!f) return 0;
    char line[256];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        char key[16] = "", val[128] = "";
        if (sscanf(p, " %15[a-z] = %127[^\r\n]", key, val) != 2) continue;
        if (!strcmp(key, "wide")) {
            game_wide() = atoi(val) != 0;
        } else if (!strcmp(key, "picture") && t.size() > first) {
            std::string v = val;
            while (!v.empty() && (unsigned char)v.back() <= ' ') v.pop_back();
            const bool front = v.size() > 6 && !v.compare(v.size() - 6, 6, " front");
            if (front) v.resize(v.size() - 6);
            while (!v.empty() && v.back() == ' ') v.pop_back();
            if (v.find('/') == v.npos && v.find('\\') == v.npos && v.find("..") == v.npos) t.back().picture = v, t.back().front = front;
        } else if (!strcmp(key, "layout")) {
            if ((int)t.size() >= MAX_LAYOUTS) break;
            std::string name;
            for (const char *c = val; *c && name.size() < 24; c++) name += *c >= 32 && *c < 127 && *c != '|' ? *c : '?';
            while (!name.empty() && name.back() == ' ') name.pop_back();
            if (name.empty()) name = "Layout " + std::to_string(t.size() - BUILT_IN + 1);
            t.push_back({name, {}, from});
            t.back().items.reserve(MAX_ITEMS);  // (the editor adds to them while others read them)
            n++;
        } else if ((!strcmp(key, "top") || !strcmp(key, "bottom")) && t.size() > first) {
            Rect r{};
            Layout &l = t.back();
            int opacity = 100, degrees = 0;
            if (sscanf(val, "%d %d %d %d %d %d", &r.x, &r.y, &r.w, &r.h, &opacity, &degrees) >= 4 && r.w >= 12 && r.h >= 12 && r.x >= 0 &&
                r.y >= 0 && r.x + r.w <= 1280 && r.y + r.h <= 720 && (int)l.items.size() < MAX_ITEMS)
                l.items.push_back({key[0] == 'b' ? 1 : 0, r, std::clamp(opacity, 10, 100), ((degrees % 360 + 360) % 360 + 45) / 90 % 4,
                                   key[0] == 't' && strstr(val, "wide")});
            else if (problems)
                *problems += "\"" + l.name + "\": a screen outside the picture or too many, left out; ";
        }
    }
    fclose(f);
    // a layout with no screen at all would be a black picture with no way to see the menu's effect: dropped
    for (size_t i = t.size(); i-- > first;)
        if (t[i].items.empty()) {
            if (problems) *problems += "\"" + t[i].name + "\": no screens, left out; ";
            t.erase(t.begin() + (long)i);
            n--;
        }
    return n;
}
inline constexpr const char *k_folder = CARD "/3ds-nx/layouts";  // the player's own for every game, and their pictures
inline std::string every_file() { return std::string(k_folder) + (ds() ? "/ds.txt" : "/3ds.txt"); }
// The layouts of one of the player's two files, written again: the game's (its folder's layouts.txt), or every game's
inline bool save(From from, const std::string &game_dir) {
    if (from != GAME && from != EVERY) return false;
    if (from == EVERY) mkdir(CARD "/3ds-nx", 0777), mkdir(k_folder, 0777);
    const std::string file = from == GAME ? game_dir + "/layouts.txt" : every_file();
    bool wide_line = false;  // (a mod's or the build tool's word about the game stays)
    if (FILE *f = fopen(file.c_str(), "r")) {
        char line[256];
        int v = 0;
        while (fgets(line, sizeof line, f)) wide_line |= sscanf(line, " wide = %d", &v) == 1 && v;
        fclose(f);
    }
    std::string s = "# screen layouts in a picture of 1280x720: x y width height, opacity in per cent, degrees clockwise\n";
    if (wide_line) s += "wide = 1\n";
    for (const Layout &l : table()) {
        if (l.from != from || l.items.empty() || l.gone) continue;
        s += "\nlayout = " + l.name + "\n";
        if (!l.picture.empty()) s += "picture = " + l.picture + (l.front ? " front\n" : "\n");
        for (const Item &it : l.items) {
            char b[96];
            const int w = it.turn & 1 ? it.r.h : it.r.w, h = it.turn & 1 ? it.r.w : it.r.h;
            snprintf(b, sizeof b, "%s = %d %d %d %d %d %d%s\n", it.screen ? "bottom" : "top", it.r.x, it.r.y, it.r.w, it.r.h, it.opacity, it.turn * 90,
                     !ds() && !it.screen && w * 100 > h * 172 ? " wide" : "");
            s += b;
        }
    }
    const std::string part = file + ".new";
    FILE *f = fopen(part.c_str(), "w");
    if (!f) return false;
    const bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    if (fclose(f) || !ok) return ::remove(part.c_str()), false;
    ::remove(file.c_str());
    return !rename(part.c_str(), file.c_str());
}

// The game's own layouts after the eight, then those a mod brings (<mod folder>/layouts.txt: a wide-screen patch needs the top screen
// at 16:9, for one). After the game's own, so those keep their places in the options.
inline int load(const std::string &game_dir, const std::string &mod_dir = {}, std::string *problems = nullptr) {
    std::vector<Layout> &t = table();
    t.reserve(MAX_LAYOUTS);
    if (ds()) t = ds_built_in(), t.reserve(MAX_LAYOUTS);
    t.resize(BUILT_IN);
    game_wide() = false;
    add(game_dir + "/layouts.txt", problems, GAME);
    const size_t own = t.size();
    if (!mod_dir.empty()) add(mod_dir + "/layouts.txt", problems);
    if (patched_wide()) {
        game_wide() = patched_wide() == 1;
        const auto has = [&](const char *name) { return std::any_of(t.begin() + BUILT_IN, t.end(), [&](const Layout &l) { return l.name == name; }); };
        if (!has("16:9 with touch screen") && (int)t.size() < MAX_LAYOUTS)
            t.push_back({"16:9 with touch screen", {{0, {0, 0, 1280, 720}, 100, 0, true}, {1, {960, 472, 288, 216}, 75, 0, false}}, OTHER});
        if (!has("16:9 top only") && (int)t.size() < MAX_LAYOUTS) t.push_back({"16:9 top only", {{0, {0, 0, 1280, 720}, 100, 0, true}}, OTHER});
    }
    // (a mod's that the game has already, by name: a 16:9 patch built in and the same one still on the card)
    for (size_t i = t.size(); i-- > own;)
        for (size_t j = BUILT_IN; j < own; j++)
            if (t[j].name == t[i].name) {
                t.erase(t.begin() + (long)i);
                break;
            }
    suit(t);
    // (in a 16:9 game "Top only" is the picture its "16:9 top only" is: one entry, under the name that says it)
    for (size_t i = t.size(); i-- > BUILT_IN;)
        for (size_t j = 0; game_wide() && j < BUILT_IN; j++)
            if (same(t[i], t[j])) {
                t[j].name = t[i].name;
                t.erase(t.begin() + (long)i);
                break;
            }
    const int added = (int)t.size() - BUILT_IN;
    // Hybrid and Overlay, after the rest: a game's options keep the layout as its place in the table, and the places taken stay so
    const auto has = [&](const char *name) { return std::any_of(t.begin(), t.end(), [&](const Layout &l) { return l.name == name; }); };
    const bool w = game_wide();
    overlay_at() = -1;
    if (ds()) {  // (these two, with one of the screens over a corner of the other: with more of the game shown there is room for it)
        t.push_back({"Top, bottom in a corner", {{0, {160, 0, 960, 720}}, {1, {1000, 516, 256, 192}}}});
        t.push_back({"Bottom, top in a corner", {{1, {160, 0, 960, 720}}, {0, {1000, 12, 256, 192}}}});
        add(every_file(), problems, EVERY);
        make_swapped();
        return added;
    }
    if (!has(k_hybrid) && (int)t.size() < MAX_LAYOUTS)
        t.push_back({k_hybrid, {{0, w ? Rect{0, 112, 880, 495} : Rect{0, 96, 880, 528}}, {0, w ? Rect{880, 97, 400, 225} : Rect{880, 90, 400, 240}},
                                {1, w ? Rect{880, 322, 400, 300} : Rect{880, 330, 400, 300}}}});
    if (!has(k_overlay) && (int)t.size() < MAX_LAYOUTS) {
        overlay_at() = (int)t.size();
        t.push_back({k_overlay, {{0, w ? Rect{0, 0, 1280, 720} : Rect{40, 0, 1200, 720}}, {1, overlay_rect({}), Overlay{}.opacity}}});
    }
    const size_t all = t.size();
    add(every_file(), problems, EVERY);
    if (t.size() > all) {
        std::vector<Layout> own(t.begin() + (long)all, t.end());
        suit(own);
        std::move(own.begin(), own.end(), t.begin() + (long)all);
        // (one that came with the game's build and is every game's now: once is enough)
        for (size_t i = BUILT_IN; i < all; i++)
            for (size_t j = all; j < t.size() && t[i].from == GAME; j++) t[i].gone |= t[i].name == t[j].name && t[i].picture == t[j].picture && same(t[i], t[j]);
        for (size_t i = all; i < t.size(); i++) t[i].items.reserve(MAX_ITEMS);
    }
    make_swapped();
    return added;
}

}  // namespace layouts
