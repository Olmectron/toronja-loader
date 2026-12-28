// What the two menus draw with: the options of the screen before the game (launch_switch.cpp) and the one over it (+ and -,
// frontend_switch.cpp) are one design. Everything is drawn in software into a 1280x720 picture, 0xAABBGGRR, in libnx's console font.
#pragma once
#ifdef __SWITCH__
#include <switch.h>
#else
#include "cpu.h"  // (a picture of a menu made on the PC, to look at it)
#endif

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "theme.h"

extern "C" const u8 default_font_bin[];  // libnx's console font: 16x16, a bit a pixel

namespace ui {
struct Canvas {
    u32 *px;
    u32 stride;
    int clip_top = 0, clip_bottom = 720;  // the rows drawn (the list between the app bar and the help line scrolls)
    void rect(int x, int y, int w, int h, u32 c) {
        for (int j = std::max(clip_top, y); j < std::min(clip_bottom, y + h); j++) {
            u32 *row = px + (size_t)j * stride;
            for (int i = std::max(0, x); i < std::min(1280, x + w); i++) row[i] = c;
        }
    }
    // a rectangle with rounded corners (radius r), as Material's cards and buttons
    void round_rect(int x, int y, int w, int h, int r, u32 c) {
        for (int j = 0; j < h; j++) {
            int inset = 0;
            const int dy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
            if (dy) {
                while (inset < r && (r - inset) * (r - inset) + dy * dy > r * r) inset++;
            }
            rect(x + inset, y + j, w - 2 * inset, 1, c);
        }
    }
    // the same, laid over what is there: a of 255 parts of c
    void glass(int x, int y, int w, int h, int r, u32 c, int a) {
        const u32 cr = c & 0xff, cg = c >> 8 & 0xff, cb = c >> 16 & 0xff;
        for (int j = 0; j < h; j++) {
            if (y + j < clip_top || y + j >= clip_bottom) continue;
            int inset = 0;
            const int dy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
            if (dy)
                while (inset < r && (r - inset) * (r - inset) + dy * dy > r * r) inset++;
            u32 *row = px + (size_t)(y + j) * stride;
            for (int i = std::max(0, x + inset); i < std::min(1280, x + w - inset); i++) {
                const u32 d = row[i];
                row[i] = 0xff000000u | ((d & 0xff) * (255 - a) + cr * a) / 255 | ((d >> 8 & 0xff) * (255 - a) + cg * a) / 255 << 8 |
                         ((d >> 16 & 0xff) * (255 - a) + cb * a) / 255 << 16;
            }
        }
    }
    // a line with round ends, its edge smoothed (a button's letter: the font's own, enlarged, is too coarse inside a disc)
    void stroke(float x0, float y0, float x1, float y1, float width, u32 c) {
        const float half = width / 2, dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
        const u32 cr = c & 0xff, cg = c >> 8 & 0xff, cb = c >> 16 & 0xff;
        for (int j = std::max(clip_top, (int)(std::min(y0, y1) - half - 1)); j <= std::min(clip_bottom - 1, (int)(std::max(y0, y1) + half + 1)); j++)
            for (int i = std::max(0, (int)(std::min(x0, x1) - half - 1)); i <= std::min(1279, (int)(std::max(x0, x1) + half + 1)); i++) {
                const float qx = i + 0.5f - x0, qy = j + 0.5f - y0;
                const float t = len2 > 0 ? std::clamp((qx * dx + qy * dy) / len2, 0.0f, 1.0f) : 0.0f;
                const float ex = qx - t * dx, ey = qy - t * dy;
                const float cover = std::clamp(half + 0.5f - std::sqrt(ex * ex + ey * ey), 0.0f, 1.0f);
                if (cover <= 0) continue;
                const u32 a = (u32)(cover * 255), d = px[(size_t)j * stride + i];
                px[(size_t)j * stride + i] = 0xff000000u | ((d & 0xff) * (255 - a) + cr * a) / 255 | ((d >> 8 & 0xff) * (255 - a) + cg * a) / 255 << 8 |
                                             ((d >> 16 & 0xff) * (255 - a) + cb * a) / 255 << 16;
            }
    }
    // a filled triangle, its edge smoothed (nine samples a pixel)
    void tri(float ax, float ay, float bx, float by, float cx, float cy, u32 c) {
        const u32 cr = c & 0xff, cg = c >> 8 & 0xff, cb = c >> 16 & 0xff;
        const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (area == 0) return;
        const int x0 = std::max(0, (int)std::min({ax, bx, cx})), x1 = std::min(1279, (int)std::max({ax, bx, cx}) + 1);
        const int y0 = std::max(clip_top, (int)std::min({ay, by, cy})), y1 = std::min(clip_bottom - 1, (int)std::max({ay, by, cy}) + 1);
        for (int j = y0; j <= y1; j++)
            for (int i = x0; i <= x1; i++) {
                int in = 0;
                for (int k = 0; k < 9; k++) {
                    const float qx = i + (k % 3 + 0.5f) / 3, qy = j + (k / 3 + 0.5f) / 3;
                    const float e0 = (bx - ax) * (qy - ay) - (by - ay) * (qx - ax), e1 = (cx - bx) * (qy - by) - (cy - by) * (qx - bx),
                                e2 = (ax - cx) * (qy - cy) - (ay - cy) * (qx - cx);
                    in += area > 0 ? (e0 >= 0 && e1 >= 0 && e2 >= 0) : (e0 <= 0 && e1 <= 0 && e2 <= 0);
                }
                if (!in) continue;
                const u32 a = (u32)in * 255 / 9, d = px[(size_t)j * stride + i];
                px[(size_t)j * stride + i] = 0xff000000u | ((d & 0xff) * (255 - a) + cr * a) / 255 | ((d >> 8 & 0xff) * (255 - a) + cg * a) / 255 << 8 |
                                             ((d >> 16 & 0xff) * (255 - a) + cb * a) / 255 << 16;
            }
    }
    int text(int x, int y, const char *s, u32 c, int scale = 1) {
        for (; *s; s++, x += 16 * scale) {
            const u16 *g = (const u16 *)default_font_bin + 16 * (u8)*s;
            for (int j = 0; j < 16; j++)
                for (int i = 0; i < 16; i++)
                    if (g[j] & (0x8000 >> i)) rect(x + i * scale, y + j * scale, scale, scale, c);
        }
        return x;
    }
};
inline int text_w(const std::string &s, int scale = 1) { return (int)s.size() * 16 * scale; }

// A game's name in the letters the screen's font has: an accented Latin letter as its plain one, any other sign left out. Cut with
// three dots when longer than `most` letters.
inline std::string plain_name(const std::string &s, size_t most) {
    static const char k_fold[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";  // U+00C0 to U+00FF
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            out += (char)c;
        } else if (c == 0xC3 && i + 1 < s.size()) {
            const unsigned char d = (unsigned char)s[++i];
            if (d >= 0x80 && d <= 0xBF) out += k_fold[d - 0x80];
        } else if (c >= 0xC0) {  // (some other sign: its following bytes go with it)
            while (i + 1 < s.size() && ((unsigned char)s[i + 1] & 0xC0) == 0x80) i++;
        }
    }
    if (out.size() > most && most > 3) out = out.substr(0, most - 3) + "...";
    return out;
}

// s in lines of at most `width` pixels, broken at spaces (a word longer than a line is cut)
inline std::vector<std::string> wrap(const char *s, int width) {
    const size_t most = std::max(1, width / 16);
    std::vector<std::string> lines;
    std::string line, word;
    auto put = [&](std::string w) {
        while (w.size() > most) lines.push_back(w.substr(0, most)), w.erase(0, most);
        if (line.empty()) line = w;
        else if (line.size() + 1 + w.size() <= most) line += " " + w;
        else lines.push_back(line), line = w;
    };
    for (const char *p = s;; p++) {
        if (*p && *p != ' ') { word += *p; continue; }
        if (!word.empty()) put(word), word.clear();
        if (!*p) break;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

// the cursor's frame around a box: a ring in the highlight colour, the background's (bg) inside it
inline void ring(Canvas &c, int x, int y, int w, int h, u32 bg) {
    c.round_rect(x - 5, y - 5, w + 10, h + 10, 10, S_HI);
    c.round_rect(x - 2, y - 2, w + 4, h + 4, 7, bg);
}

// ---------------------------------------------------------------- a screen of options
// Laid out as a console's settings are: the sections down the left with a button or two under them, the chosen section's rows on the
// right, a few lines about the chosen row under those, and what the buttons do along the bottom. What is in it is the caller's.
struct Row {
    std::string label, value;
    u32 colour = S_VALUE;
    bool dim = false;       // it does nothing now
    unsigned slots = 0;     // the save slots' row: the ones with a save, a bit each
    int slot = 0;           // and the one chosen (1 to 9; 0: an ordinary row)
    u32 swatch = 0;         // a colour shown before the value
};
struct Line {
    std::string text;
    u32 colour = S_DIM;
};
struct Screen {
    std::string title, corner;            // the corner's, where a long title leaves room
    Line status;                          // a line under the title
    std::vector<std::string> sections;
    int marked = -1;                      // a section with something to say: a ! beside it
    std::vector<std::string> buttons;     // under the sections: the cursor's places after the last of them
    int section = 0, item = 0;            // section: from sections.size() up, a button
    bool in_rows = false;                 // the rows have the cursor (else the sections)
    std::vector<Row> rows;
    std::vector<Line> about;              // each wrapped to the width there is
    std::string help;
    u32 bg = S_BG;
    bool painted = false;                 // the background is there already (theme::paint)
};
constexpr int k_side_x = 48, k_side_w = 330, k_top = 124, k_px = 450, k_pw = 774, k_end = 648, k_button_h = 64;
struct Places {  // where the parts of a screen are
    int buttons_y, side_pitch, side_h, pitch, row_h, shown, first;
    int button_y(int i) const { return buttons_y + i * (k_button_h + 12); }
};
inline Places places_of(const Screen &s) {
    Places p;
    const int b = (int)s.buttons.size(), n = (int)s.sections.size(), rows = (int)s.rows.size();
    p.buttons_y = k_end - b * k_button_h - std::max(0, b - 1) * 12;
    p.side_pitch = std::min(68, (p.buttons_y - 8 - k_top) / std::max(1, n));
    p.side_h = p.side_pitch - 12;
    // a long list is closer together, and goes up and down with the cursor: the lines about a row keep their place under it
    p.pitch = rows > 5 ? 56 : 68, p.row_h = p.pitch - 12;
    p.shown = std::min(rows, rows > 5 ? 6 : 5);
    p.first = s.in_rows ? std::clamp(s.item - p.shown / 2, 0, rows - p.shown) : 0;
    return p;
}
struct Hit {
    enum Kind { NONE, BACK, SECTION, BUTTON, ROW } kind = NONE;
    int index = 0;
    int step = 0;  // on a row's value: the half touched, -1 or 1
};
inline Hit hit(const Screen &s, int x, int y) {
    const Places p = places_of(s);
    if (y >= 672 && x >= 0 && x < 260) return {Hit::BACK, 0, 0};
    if (x >= k_side_x && x < k_side_x + k_side_w) {
        for (int i = 0; i < (int)s.buttons.size(); i++)
            if (y >= p.button_y(i) && y < p.button_y(i) + k_button_h) return {Hit::BUTTON, i, 0};
        for (int i = 0; i < (int)s.sections.size(); i++)
            if (y >= k_top + i * p.side_pitch - 6 && y < k_top + i * p.side_pitch + p.side_h + 6) return {Hit::SECTION, i, 0};
    } else if (x >= k_px && x < k_px + k_pw) {
        for (int k = 0; k < p.shown; k++) {
            if (y < k_top + k * p.pitch - 6 || y >= k_top + k * p.pitch + p.row_h + 6) continue;
            const int i = p.first + k, vw = text_w(s.rows[(size_t)i].value), vx = k_px + k_pw - 20 - vw;
            return {Hit::ROW, i, x < vx - 24 ? 0 : x < vx + vw / 2 ? -1 : 1};
        }
    }
    return {};
}
inline std::string cut(const std::string &s, int most) {
    return (int)s.size() <= most ? s : most > 1 ? s.substr(0, (size_t)most - 1) + "~" : "";
}
inline void draw(Canvas &c, const Screen &s) {
    const Places p = places_of(s);
    if (!s.painted) c.rect(0, 0, 1280, 720, s.bg);
    const std::string title = cut(s.title, 35);
    const int title_y = s.status.text.empty() ? 30 : 22;
    c.text(72, title_y, title.c_str(), S_TEXT, 2);
    if (72 + text_w(title, 2) + 24 < 1280 - 72 - text_w(s.corner)) c.text(1280 - 72 - text_w(s.corner), title_y + 8, s.corner.c_str(), S_DIM);
    if (!s.status.text.empty()) c.text(72, 64, cut(s.status.text, 71).c_str(), s.status.colour);
    c.rect(40, 88, 1200, 1, S_LINE);
    // the sections, and the buttons under them
    const int n = (int)s.sections.size();
    for (int i = 0; i < n; i++) {
        const int y = k_top + i * p.side_pitch;
        const bool here = i == s.section;
        if (here && !s.in_rows) ring(c, k_side_x, y, k_side_w, p.side_h, s.bg);
        if (here) c.rect(k_side_x + 10, y + 12, 4, p.side_h - 24, S_HI);
        c.text(k_side_x + 28, y + (p.side_h - 16) / 2, s.sections[(size_t)i].c_str(), here ? S_PICK : S_TEXT);
        if (i == s.marked) c.text(k_side_x + k_side_w - 32, y + (p.side_h - 16) / 2, "!", S_WARN);
    }
    for (int i = 0; i < (int)s.buttons.size(); i++) {
        const int y = p.button_y(i);
        const bool here = s.section == n + i;
        const std::string &t = s.buttons[(size_t)i];
        c.round_rect(k_side_x, y, k_side_w, k_button_h, k_button_h / 2, here ? S_HI : S_ROW);
        c.text(k_side_x + (k_side_w - text_w(t)) / 2, y + 24, t.c_str(), here ? S_INK : S_ROW_TEXT);
    }
    c.rect(410, 108, 1, k_end - 108, S_LINE);
    // the chosen section's rows
    const int rows = (int)s.rows.size();
    for (int k = 0; k < p.shown; k++) {
        const Row &r = s.rows[(size_t)(p.first + k)];
        const int y = k_top + k * p.pitch, ty = y + (p.row_h - 16) / 2;
        c.rect(k_px, y + p.row_h + 6, k_pw, 1, S_LINE);
        if (s.in_rows && p.first + k == s.item) ring(c, k_px, y, k_pw, p.row_h, s.bg);
        const int most = (k_pw - 40) / 16, v_most = std::min((int)r.value.size(), most - 8);
        const std::string v = cut(r.value, v_most), label = cut(r.label, most - (v.empty() ? 0 : (int)v.size() + 1));
        c.text(k_px + 20, ty, label.c_str(), r.dim ? S_DIM : S_TEXT);
        if (r.slot)  // the nine slots, a box each: filled where there is a save, ringed where this one is
            for (int i = 1; i <= 9; i++) {
                const int bx = k_px + 200 + (i - 1) * 36, by = y + (p.row_h - 28) / 2;
                const bool used = r.slots >> i & 1;
                if (i == r.slot) c.round_rect(bx - 3, by - 3, 34, 34, 8, S_HI);
                c.round_rect(bx, by, 28, 28, 6, used ? S_GOOD : S_ROW);
                const char d[2] = {(char)('0' + i), 0};
                c.text(bx + 6, by + 6, d, used ? S_INK_GOOD : S_ROW_DIM);
            }
        c.text(k_px + k_pw - 20 - text_w(v), ty, v.c_str(), r.dim ? S_DIM : r.colour);
        if (r.swatch) c.round_rect(k_px + k_pw - 20 - text_w(v) - 56, ty - 6, 40, 28, 6, S_DIM), c.round_rect(k_px + k_pw - 20 - text_w(v) - 54, ty - 4, 36, 24, 5, r.swatch);
    }
    if (rows > p.shown && p.shown > 0) {  // where in the list this is
        const int h = p.shown * p.pitch - 12, bar = std::max(24, h * p.shown / rows);
        c.rect(k_px + k_pw + 14, k_top, 4, h, S_ROW);
        c.rect(k_px + k_pw + 14, k_top + (h - bar) * p.first / (rows - p.shown), 4, bar, S_DIM);
    }
    int ly = k_top + p.shown * p.pitch + (p.shown ? 20 : 12);
    for (const Line &l : s.about)
        for (const std::string &t : wrap(l.text.c_str(), k_pw - 40)) {
            if (ly + 16 > k_end + 8) break;
            c.text(k_px + 20, ly, t.c_str(), l.colour);
            ly += 24;
        }
    c.rect(40, 672, 1200, 1, S_LINE);
    c.tri(52, 696, 68, 686, 68, 706, S_TEXT);  // (Back: a touch here does it)
    c.text(80, 720 - 32, "Back", S_TEXT);
    c.text(1280 - 72 - text_w(s.help), 720 - 32, s.help.c_str(), S_TEXT);
}
}  // namespace ui
