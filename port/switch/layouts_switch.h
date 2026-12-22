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
//     wide = 1                    the game draws its top screen for 16:9 (a patch: tools/switch/wide.py, or a mod): every layout's
//                                 top screen, the eight's too, then has those proportions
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

namespace layouts {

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
struct Layout {
    std::string name;
    std::vector<Item> items;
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
// what the menus say in amber of a layout, or null
inline const char *warning(const Layout &l) {
    if (!wide(l)) return nullptr;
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

// the same screens in the same places
inline bool same(const Layout &a, const Layout &b) {
    auto equal = [](const Item &p, const Item &q) {
        return p.screen == q.screen && p.r.x == q.r.x && p.r.y == q.r.y && p.r.w == q.r.w && p.r.h == q.r.h && p.opacity == q.opacity && p.turn == q.turn;
    };
    return a.items.size() == b.items.size() && std::equal(a.items.begin(), a.items.end(), b.items.begin(), equal);
}

constexpr int BUILT_IN = 8;
constexpr int MAX_LAYOUTS = 24;  // the eight, twelve of the player's own, the 16:9 patch's or a mod's, Hybrid and Overlay (a bit each in the options' r3_layouts; a menu row each)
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
inline const Layout &at(int i) {
    const size_t k = (size_t)std::clamp(i, 0, count() - 1);
    return swapped() && k < swapped_table().size() ? swapped_table()[k] : table()[k];
}
inline Item swap_item(const Item &it, bool alone) {
    Item o = it;
    o.screen = !it.screen, o.wide = false;
    const bool turned = it.turn & 1;
    const Rect in = alone ? Rect{0, 0, 1280, 720} : it.r;
    int a = o.screen ? 4 : game_wide() ? 16 : 5, b = o.screen ? 3 : game_wide() ? 9 : 3;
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
    if (s.size() != t.size()) s.resize(t.size());
    for (size_t i = 0; i < t.size(); i++) {
        if (s[i].name != t[i].name) s[i].name = t[i].name;
        if (s[i].items.size() != t[i].items.size()) s[i].items = t[i].items;
        for (size_t k = 0; k < t[i].items.size(); k++) s[i].items[k] = swap_item(t[i].items[k], t[i].items.size() == 1);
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

// One layouts.txt's layouts, after those there are. Returns how many were added; a line it can't read is skipped and said in `problems`.
inline int add(const std::string &file, std::string *problems = nullptr) {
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
        } else if (!strcmp(key, "layout")) {
            if ((int)t.size() >= MAX_LAYOUTS) break;
            std::string name;
            for (const char *c = val; *c && name.size() < 24; c++) name += (*c >= 32 && *c < 127) ? *c : '?';
            while (!name.empty() && name.back() == ' ') name.pop_back();
            if (name.empty()) name = "Layout " + std::to_string(t.size() - BUILT_IN + 1);
            t.push_back({name, {}});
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
// The game's own layouts after the eight, then those a mod brings (<mod folder>/layouts.txt: a wide-screen patch needs the top screen
// at 16:9, for one). After the game's own, so those keep their places in the options.
inline int load(const std::string &game_dir, const std::string &mod_dir = {}, std::string *problems = nullptr) {
    std::vector<Layout> &t = table();
    t.resize(BUILT_IN);
    game_wide() = false;
    add(game_dir + "/layouts.txt", problems);
    const size_t own = t.size();
    if (!mod_dir.empty()) add(mod_dir + "/layouts.txt", problems);
    if (patched_wide()) {
        game_wide() = patched_wide() == 1;
        const auto has = [&](const char *name) { return std::any_of(t.begin() + BUILT_IN, t.end(), [&](const Layout &l) { return l.name == name; }); };
        if (!has("16:9 with touch screen") && (int)t.size() < MAX_LAYOUTS)
            t.push_back({"16:9 with touch screen", {{0, {0, 0, 1280, 720}, 100, 0, true}, {1, {960, 472, 288, 216}, 75, 0, false}}});
        if (!has("16:9 top only") && (int)t.size() < MAX_LAYOUTS) t.push_back({"16:9 top only", {{0, {0, 0, 1280, 720}, 100, 0, true}}});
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
    if (!has(k_hybrid) && (int)t.size() < MAX_LAYOUTS)
        t.push_back({k_hybrid, {{0, w ? Rect{0, 112, 880, 495} : Rect{0, 96, 880, 528}}, {0, w ? Rect{880, 97, 400, 225} : Rect{880, 90, 400, 240}},
                                {1, w ? Rect{880, 322, 400, 300} : Rect{880, 330, 400, 300}}}});
    overlay_at() = -1;
    if (!has(k_overlay) && (int)t.size() < MAX_LAYOUTS) {
        overlay_at() = (int)t.size();
        t.push_back({k_overlay, {{0, w ? Rect{0, 0, 1280, 720} : Rect{40, 0, 1200, 720}}, {1, overlay_rect({}), Overlay{}.opacity}}});
    }
    make_swapped();
    return added;
}

}  // namespace layouts
