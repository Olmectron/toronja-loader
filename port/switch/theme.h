// The colours of every menu: the games' list, the screen before a game, its options and the menu over it (3DS and DS). A theme is four
// colours: the background, the primary one (the cursor, the button that goes on), the secondary one (the other buttons, the row under the
// cursor) and the one of the options' values. The rest is worked out from them, and every text is moved towards black or white until it
// reads well on what is under it (4.5 to 1, as the web's guidelines ask), so that no choice of the player's leaves a menu that can't be read.
//
// sdmc:/3ds-nx/theme.txt:
//     theme = white               one of k_themes, by its key
//     background = #f4f4f6        over the theme's own: these four
//     primary = #1b6fc0
//     secondary = #dcdee4
//     values = #1b6fc0
//     view = 0                    how the list shows the games (games_menu.cpp)
//     only = 0                    which of them: 0 all, 1 the 3DS's, 2 the DS's, 3 the Game Boys'
#pragma once
#ifdef __SWITCH__
#include <switch.h>
#else
#include <cstdint>
typedef uint8_t u8;
typedef uint32_t u32;
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>

#include "../card.h"

namespace ui {
// what the menus draw with, 0xAABBGGRR. S_BG: the background. S_HI: the primary colour, to fill with; S_INK, a text on it; S_PICK, that colour as a
// text on the background. S_ROW: the secondary one, to fill with; S_ROW_TEXT, S_ROW_DIM, S_ROW_PICK, S_ROW_WARN: texts on it. S_GOOD: a fill, S_INK_GOOD on it
inline u32 S_BG, S_LINE, S_TEXT, S_DIM, S_HI, S_INK, S_PICK, S_ROW, S_ROW_TEXT, S_ROW_DIM, S_ROW_PICK, S_ROW_VALUE, S_ROW_WARN, S_VALUE, S_WARN, S_GOOD, S_INK_GOOD;
}  // namespace ui

namespace theme {
constexpr u32 rgb(u32 hex) { return 0xff000000u | (hex >> 16 & 255) | (hex & 0xff00) | (hex & 255) << 16; }  // 0xRRGGBB
struct Base {
    const char *key, *name;
    u32 colour[4];  // background, primary, secondary, values
};
enum { BACK, PRIMARY, SECONDARY, VALUES, COLOURS };
inline constexpr const char *k_colour_keys[COLOURS] = {"background", "primary", "secondary", "values"};
inline constexpr Base k_themes[] = {
    {"white", "White", {rgb(0xf4f4f6), rgb(0x1b6fc0), rgb(0xdcdee4), rgb(0x1b6fc0)}},
    {"orange", "Grapefruit", {rgb(0xfff1e6), rgb(0xc64a10), rgb(0xffd9bd), rgb(0xa83c08)}},
    {"red", "Red", {rgb(0xfdeeee), rgb(0xc01f2e), rgb(0xf6cfd2), rgb(0xa81826)}},
    {"pink", "Pink", {rgb(0xfdeef5), rgb(0xc2256f), rgb(0xf8cfe1), rgb(0xa81c5e)}},
    {"green", "Green", {rgb(0xeef8ef), rgb(0x1c7a3a), rgb(0xcbe8d0), rgb(0x1a6b34)}},
    {"blue", "Blue", {rgb(0xeaf3fd), rgb(0x0b5fae), rgb(0xc7dff7), rgb(0x0b5fae)}},
    {"purple", "Purple", {rgb(0xf4effc), rgb(0x6a3fb8), rgb(0xdfd1f6), rgb(0x5e36a6)}},
    {"dark", "Dark", {rgb(0x2d2d2d), rgb(0x00ffc5), rgb(0x414141), rgb(0x2fd0ea)}},
    {"night", "Night blue", {rgb(0x131a2b), rgb(0x6fb4ff), rgb(0x26324c), rgb(0xffc36b)}},
};
constexpr int k_count = (int)(sizeof k_themes / sizeof *k_themes);
struct Chosen {
    int at = 0;                 // of k_themes
    u32 own[COLOURS] = {};      // the player's over it (0: the theme's)
    int view = 0;               // the games' list
    int only = 0;               // the consoles in it: 0 all, 1 3DS, 2 DS, 3 the Game Boys
#ifdef __SWITCH2__
    bool covers = false;        // the Game Boys' games' come from the net by themselves (not tried on a Switch 2 yet: only if the player says so)
#else
    bool covers = true;
#endif
    u32 colour(int i) const { return own[i] ? own[i] : k_themes[at].colour[i]; }
};
inline Chosen &chosen() {
    static Chosen c;
    return c;
}

inline float light(u32 c) {  // relative luminance
    auto f = [](u32 v) {
        const float x = (float)v / 255.0f;
        return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * f(c & 255) + 0.7152f * f(c >> 8 & 255) + 0.0722f * f(c >> 16 & 255);
}
inline float contrast(u32 a, u32 b) {
    const float x = light(a), y = light(b);
    return (std::max(x, y) + 0.05f) / (std::min(x, y) + 0.05f);
}
inline u32 mix(u32 a, u32 b, float t) {  // a, to b at t = 1
    u32 r = 0xff000000u;
    for (int s = 0; s < 24; s += 8) r |= (u32)std::lround((float)(a >> s & 255) * (1 - t) + (float)(b >> s & 255) * t) << s;
    return r;
}
inline bool dark(u32 c) { return contrast(c, rgb(0xffffff)) > contrast(c, rgb(0x000000)); }
// c, moved to black or white (the one further from what is under it) until it reads on it
inline u32 readable(u32 c, u32 under, float ratio = 4.5f) {
    const u32 to = dark(under) ? rgb(0xffffff) : rgb(0x000000);
    for (int k = 0; k <= 20; k++)
        if (const u32 m = mix(c, to, (float)k / 20.0f); contrast(m, under) >= ratio) return m;
    return to;
}
inline u32 ink(u32 under) { return dark(under) ? rgb(0xffffff) : readable(rgb(0x1a1c22), under, 7.0f); }

inline void apply() {
    using namespace ui;
    const Chosen &c = chosen();
    S_BG = c.colour(BACK), S_HI = c.colour(PRIMARY), S_ROW = c.colour(SECONDARY);
    // (the texts on the background, by the worst of it for them: paint() has it darker at the bottom, and a game is seen through a little)
    const bool night = dark(S_BG);
    const auto worst_of = [night](u32 bg) {
        u32 w = 0xff000000u;
        for (int s = 0; s < 24; s += 8) w |= (u32)std::clamp((int)(bg >> s & 255) + (night ? 10 : -22), 0, 255) << s;
        return w;
    };
    // (a background halfway between dark and light, where no letter reads well, a little to its side)
    for (int k = 0; k < 40 && contrast(rgb(night ? 0xffffff : 0x000000), worst_of(S_BG)) < 4.8f; k++) S_BG = mix(S_BG, rgb(night ? 0x000000 : 0xffffff), 0.03f);
    const u32 worst = worst_of(S_BG);
    S_TEXT = dark(S_BG) ? rgb(0xffffff) : readable(rgb(0x2b2d36), worst, 7.0f);
    S_LINE = mix(S_BG, S_TEXT, 0.22f);
    S_DIM = readable(mix(S_TEXT, S_BG, 0.36f), worst);
    if (contrast(S_HI, S_BG) < 1.6f) S_HI = readable(S_HI, S_BG, 1.6f);  // (the cursor's ring is seen)
    S_INK = ink(S_HI), S_PICK = readable(S_HI, worst);
    if (contrast(S_ROW, S_BG) < 1.15f) S_ROW = mix(S_ROW, S_TEXT, 0.12f);  // (and a button's shape)
    S_ROW_TEXT = ink(S_ROW), S_ROW_DIM = readable(mix(S_ROW_TEXT, S_ROW, 0.3f), S_ROW), S_ROW_PICK = readable(S_HI, S_ROW);
    S_VALUE = readable(c.colour(VALUES), worst), S_ROW_VALUE = readable(c.colour(VALUES), S_ROW);
    S_WARN = readable(rgb(dark(S_BG) ? 0xffe060 : 0xb05a00), worst), S_ROW_WARN = readable(rgb(dark(S_ROW) ? 0xffe060 : 0xb05a00), S_ROW);
    S_GOOD = rgb(dark(S_BG) ? 0x81d68c : 0x2f8f46), S_INK_GOOD = ink(S_GOOD);
}

inline const char *path() { return CARD "/3ds-nx/theme.txt"; }
inline void load() {
    Chosen &c = chosen();
    c = {};
    if (FILE *f = fopen(path(), "r")) {
        char line[128], k[24], v[48];
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, " %23[a-z] = %47s", k, v) != 2) continue;
            if (!strcmp(k, "view")) c.view = std::clamp(atoi(v), 0, 9);
            if (!strcmp(k, "only")) c.only = std::clamp(atoi(v), 0, 3);
            if (!strcmp(k, "covers")) c.covers = atoi(v) != 0;
            for (int i = 0; i < k_count; i++)
                if (!strcmp(k, "theme") && !strcmp(v, k_themes[i].key)) c.at = i;
            for (int i = 0; i < COLOURS; i++)
                if (!strcmp(k, k_colour_keys[i]) && v[0] == '#' && strlen(v) == 7) c.own[i] = rgb((u32)strtoul(v + 1, nullptr, 16));
        }
        fclose(f);
    }
    apply();
}
inline bool save() {
    mkdir(CARD "/3ds-nx", 0777);
    FILE *f = fopen(path(), "w");
    if (!f) return false;
    const Chosen &c = chosen();
    fprintf(f, "# the menus' colours (Settings, in the list of games): the theme, and over it the player's own colours\ntheme = %s\n", k_themes[c.at].key);
    for (int i = 0; i < COLOURS; i++)
        if (c.own[i]) fprintf(f, "%s = #%02x%02x%02x\n", k_colour_keys[i], c.own[i] & 255, c.own[i] >> 8 & 255, c.own[i] >> 16 & 255);
    fprintf(f, "# how the list shows the games: 0 list, 1 grid, 2 small icons, 3 carousel, 4 details\nview = %d\n", c.view);
    fprintf(f, "# the games of which console: 0 all, 1 3DS, 2 DS, 3 Game Boy\nonly = %d\n", c.only);
    fprintf(f, "# the covers of the Game Boys' games, from the internet by themselves: 1 yes, 0 no\ncovers = %d\n", c.covers);
    return fclose(f) == 0;
}

// a colour as hue (0 to 359), strength and brightness (0 to 100), for the menu that changes it
struct Hsv { int h, s, v; };
inline Hsv to_hsv(u32 c) {
    const float r = (c & 255) / 255.0f, g = (c >> 8 & 255) / 255.0f, b = (c >> 16 & 255) / 255.0f;
    const float hi = std::max({r, g, b}), d = hi - std::min({r, g, b});
    float h = d == 0 ? 0 : hi == r ? std::fmod((g - b) / d + 6, 6.0f) : hi == g ? (b - r) / d + 2 : (r - g) / d + 4;
    return {(int)std::lround(h * 60) % 360, (int)std::lround(hi > 0 ? d / hi * 100 : 0), (int)std::lround(hi * 100)};
}
inline u32 from_hsv(const Hsv &c) {
    const float h = (float)c.h / 60.0f, s = (float)c.s / 100.0f, v = (float)c.v / 100.0f;
    u32 out = 0xff000000u;
    for (int k = 0; k < 3; k++) {
        const float n = std::fmod((float)(5 - 2 * k) + h, 6.0f);
        const float x = v - v * s * std::clamp(std::min(n, 4 - n), 0.0f, 1.0f);
        out |= (u32)std::lround(x * 255) << 8 * k;
    }
    return out;
}

// The background of a whole screen: lighter at the top, in large squares a shade apart, as a 3DS's menu has it. px: 1280x720
inline void paint(u32 *px, u32 stride) {
    static u32 rows_for, *kept;
    const u32 bg = ui::S_BG;
    if (!kept) kept = (u32 *)malloc(1280 * 720 * 4), rows_for = 0;
    if (kept && rows_for != bg) {
        rows_for = bg;
        const float way = dark(bg) ? 1.0f : -1.0f;
        for (int y = 0; y < 720; y++)
            for (int x = 0; x < 1280; x++) {
                float v = 5.0f - (float)y * 17.0f / 720.0f - (((x + 2000 - y / 2) / 64 + y / 64) & 1 ? 4.0f : 0.0f);
                const int d = std::abs(x - 640) / 40;
                v = (v - (float)(d * d) / 40.0f) * (way > 0 ? 0.6f : 1.0f);
                u32 p = 0xff000000u;
                for (int s = 0; s < 24; s += 8) p |= (u32)std::clamp((int)(bg >> s & 255) + (int)std::lround(v), 0, 255) << s;
                kept[y * 1280 + x] = p;
            }
    }
    for (int y = 0; y < 720; y++)
        if (kept) memcpy(px + (size_t)y * stride, kept + (size_t)y * 1280, 1280 * 4);
        else std::fill(px + (size_t)y * stride, px + (size_t)y * stride + 1280, bg);
}
}  // namespace theme
