// The editor of the screens' layout, over the running game: the screens are moved, enlarged, turned and laid over one another where they
// are seen, with the buttons or by touch; a picture of the player's goes around them (picture.h), and they go into its holes by themselves.
// What it makes is kept for every game or for the one played (layouts_switch.h's save). The 3DS's frontend and the DS's both use it: they
// give it the buttons, lay what it draws over the picture, and show the layout it changes.
#pragma once
#include <switch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "layouts_switch.h"
#include "picture.h"
#include "ui_switch.h"

namespace layout_editor {
using layouts::Item;
using layouts::Layout;
using layouts::Rect;

struct Input {
    u64 down = 0, held = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0;  // the sticks, -1 to 1, up and right positive
    bool touch = false;
    int tx = 0, ty = 0;
    float seconds = 1 / 60.0f;  // since the last
};
enum Event { NOTHING = 0, DRAW = 1, PICTURE = 2, CLOSED = 4, NAME = 8 };  // DRAW: it looks different. PICTURE: the layout's is another. NAME: the
                                                                        // keyboard is wanted for the layout's name (named() with what was typed)

class Editor {
public:
    bool active = false;
    int at = 0;            // the layout being changed (the one to show)
    int shape[2] = {};     // the aspect ratios of before, for when it closes
    std::string note;      // what went wrong with the last thing asked, for whoever closes it

    // changes layout i of the table; one of the program's own, or a new one (fresh), is made a layout of the player's. False: there is no room
    bool open(int i, bool fresh, const std::string &game_dir) {
        std::vector<Layout> &t = layouts::table();
        const Layout from = t[(size_t)std::clamp(i, 0, layouts::count() - 1)];
        dir = game_dir, note.clear();
        added = fresh || (from.from != layouts::GAME && from.from != layouts::EVERY);
        at = i;
        if (added) {
            Layout l = from;
            l.from = layouts::EVERY, l.gone = false, l.name = free_name();
            l.items.reserve(layouts::MAX_ITEMS);
            int place = -1;
            for (int k = layouts::BUILT_IN; k < layouts::count(); k++)
                if (t[(size_t)k].gone) place = k;
            if (place < 0 && layouts::count() >= layouts::MAX_LAYOUTS) return note = "There is no room for more layouts: delete one first.", false;
            if (place < 0) t.push_back(std::move(l)), place = layouts::count() - 1;
            else put(t[(size_t)place], l);
            at = place;
        }
        before = t[(size_t)at];
        layouts::swapped() = false;
        for (int s = 0; s < 2; s++) shape[s] = layouts::shape(s).exchange(aspect::ORIGINAL);  // (each screen where it is kept)
        layouts::make_swapped();
        active = true, panel = asking = moved = false, sel = 0, row = 0, drag = 0;
        pictures = picture::list(dir);
        look();
        take();
        return true;
    }
    Layout &layout() { return layouts::table()[(size_t)at]; }
    void named(const std::string &typed) {
        std::string n;
        for (char c : ui::plain_name(typed, 200))
            if (n.size() < 24 && c >= 32 && c < 127 && c != '|' && c != '#') n += c;
        while (!n.empty() && n.back() == ' ') n.pop_back();
        while (!n.empty() && n[0] == ' ') n.erase(0, 1);
        if (n.empty()) return;
        for (int i = 0; i < layouts::count(); i++)
            if (i != at && !layouts::table()[(size_t)i].gone && layouts::table()[(size_t)i].name == n) return void(note = "Another layout has that name.");
        layout().name = n, moved = true, note.clear();
    }

    unsigned step(const Input &in) {
        unsigned ev = NOTHING;
        const u64 k_up = HidNpadButton_Up, k_down = HidNpadButton_Down, k_left = HidNpadButton_Left, k_right = HidNpadButton_Right;
        const bool began = in.touch && !touching;
        touching = in.touch;
        u64 down = in.down;
        if (down) note.clear();
        if (asking) {
            if (began) down |= in.tx < 640 ? HidNpadButton_B : HidNpadButton_A;
            if (down & HidNpadButton_A) return close(false);
            if (down & HidNpadButton_B) asking = false, ev |= DRAW;
            return ev;
        }
        // the arrows held go on by themselves
        const u64 arrows = in.held & (k_up | k_down | k_left | k_right);
        held_s = arrows ? held_s + in.seconds : 0;
        repeat += arrows && held_s > 0.35f ? in.seconds : 0;
        const bool again = repeat > (panel ? 0.09f : 0.016f);
        if (again || !arrows) repeat = 0;
        if (again) down |= arrows;
        if (down & HidNpadButton_X) {
            panel = !panel;
            return DRAW;
        }
        if (down & HidNpadButton_Plus) return close(true);
        if (panel) {
            int step_by = down & k_left ? -1 : down & (k_right | HidNpadButton_A) ? 1 : 0;
            if (began) {
                const int px = panel_x();
                if (in.tx < px || in.tx >= px + k_pw) return panel = false, DRAW;
                const int r = (in.ty - k_py - 44) / k_rh;
                if (in.ty >= k_py + 44 && r < P_COUNT) row = r, step_by = in.tx < px + k_pw / 2 && !one_way(r) ? -1 : 1, down |= step_by > 0 ? HidNpadButton_A : k_left;
                ev |= DRAW;
            }
            if (down & k_up) row = (row + P_COUNT - 1) % P_COUNT, ev |= DRAW;
            if (down & k_down) row = (row + 1) % P_COUNT, ev |= DRAW;
            if (down & HidNpadButton_B) return panel = false, DRAW;
            if (step_by) ev |= DRAW | act(row, step_by, down & HidNpadButton_A);
            return ev;
        }
        if (down & HidNpadButton_B) {
            if (moved || added) return asking = true, DRAW;
            return close(false);
        }
        std::vector<Item> &items = layout().items;
        if (down & (HidNpadButton_L | HidNpadButton_ZL | HidNpadButton_R | HidNpadButton_ZR) && !items.empty()) {
            const int n = (int)items.size();
            sel = (sel + (down & (HidNpadButton_L | HidNpadButton_ZL) ? n - 1 : 1)) % n;
            take(), ev |= DRAW;
        }
        if (began) {
            drag = 0;
            const Rect s = items.empty() ? Rect{} : items[(size_t)sel].r;
            for (int k = 0; k < 4 && !items.empty(); k++)  // (a corner of the one chosen)
                if (std::abs(in.tx - (k & 1 ? s.x + s.w : s.x)) < 34 && std::abs(in.ty - (k & 2 ? s.y + s.h : s.y)) < 34) drag = 2, corner = k;
            if (!drag)
                for (int i = (int)items.size(); i-- > 0 && !drag;)
                    if (items[(size_t)i].r.contains(in.tx, in.ty)) drag = 1, ev |= DRAW, sel = i, take();
            if (!drag && in.ty >= 720 - k_foot) return panel = true, DRAW;
            from_x = in.tx, from_y = in.ty, start = items.empty() ? Rect{} : items[(size_t)sel].r;
        }
        if (!in.touch) drag = 0;
        if (items.empty()) return ev;
        Item &it = items[(size_t)sel];
        const Rect was = it.r;
        if (down & HidNpadButton_Y) turn(1), ev |= DRAW;
        if (drag == 1 && (std::abs(in.tx - from_x) > 3 || std::abs(in.ty - from_y) > 3 || moved_now)) {
            moved_now = true, fx = (float)(start.x + in.tx - from_x), fy = (float)(start.y + in.ty - from_y);
            place(true);
        } else if (drag == 2) {
            // the corner across from it stays
            const int ox = corner & 1 ? start.x : start.x + start.w, oy = corner & 2 ? start.y : start.y + start.h;
            const float ratio = (float)start.w / start.h, w = std::max((float)std::abs(in.tx - ox), std::abs(in.ty - oy) * ratio);
            const float most = std::min((float)(corner & 1 ? 1280 - ox : ox), (corner & 2 ? 720 - oy : oy) * ratio);
            fw = std::clamp(w, 64.0f, std::max(64.0f, most));
            const int nw = (int)std::lround(fw), nh = (int)std::lround(fw / ratio);
            it.r = {corner & 1 ? ox : ox - nw, corner & 2 ? oy : oy - nh, nw, nh};
            clamp(it.r);
            fx = (float)it.r.x, fy = (float)it.r.y;
        }
        if (!in.touch) moved_now = false;
        if (down & arrows_all()) {  // a pixel at a time
            fx = (float)it.r.x + (down & k_right ? 1 : down & k_left ? -1 : 0), fy = (float)it.r.y + (down & k_down ? 1 : down & k_up ? -1 : 0);
            place(false);
        }
        const float far = in.lx * in.lx + in.ly * in.ly;
        if (far > 0.03f) fx += in.lx * std::sqrt(far) * 700 * in.seconds, fy -= in.ly * std::sqrt(far) * 700 * in.seconds, place(true);
        else if (!drag) fx = (float)it.r.x, fy = (float)it.r.y;  // (let go: from where it was put)
        if (std::fabs(in.ry) > 0.2f) grow(fw * (1 + in.ry * std::fabs(in.ry) * 0.9f * in.seconds));
        if (it.r.x != was.x || it.r.y != was.y || it.r.w != was.w || it.r.h != was.h) moved = true, layouts::make_swapped(), ev |= DRAW;
        return ev;
    }

    void draw(ui::Canvas &c) {
        using namespace ui;
        const Layout &l = layout();
        for (size_t i = 0; i < l.items.size(); i++)
            if ((int)i != sel) frame(c, l.items[i].r, 2, 0xb0ffffffu);
        if (sel < (int)l.items.size()) {
            const Item &it = l.items[(size_t)sel];
            const u32 hi = 0xffffb040u;  // (a light blue: over a game, whatever the theme)
            frame(c, it.r, 6, 0xc0000000u), frame(c, it.r, 4, hi);
            for (int k = 0; k < 4; k++) c.round_rect((k & 1 ? it.r.x + it.r.w : it.r.x) - 11, (k & 2 ? it.r.y + it.r.h : it.r.y) - 11, 22, 22, 11, hi);
            char b[64];
            snprintf(b, sizeof b, "%s %dx%d", it.screen ? "Bottom" : "Top", it.r.w, it.r.h);
            const int w = text_w(b) + 24, x = std::clamp(it.r.x + (it.r.w - w) / 2, 0, 1280 - w), y = std::clamp(it.r.y < 30 ? 44 : it.r.y + 14, 0, 680);
            c.round_rect(x, y, w, 30, 8, 0xd0101418u);
            c.text(x + 12, y + 7, b, 0xffffffffu);
        }
        const std::string title = "Layout: " + l.name + (moved || added ? " *" : "");
        if (!note.empty() || !panel) {
            const std::string &t = note.empty() ? title : note;
            const int w = text_w(t) + 28;
            c.round_rect((1280 - w) / 2, 6, w, 30, 8, 0xd0101418u);
            c.text((1280 - w) / 2 + 14, 13, t.c_str(), note.empty() ? 0xffffffffu : 0xff60e0ffu);
        }
        if (!panel) {
            c.rect(0, 720 - k_foot, 1280, k_foot, 0xd0101418u);
            const char *const t = k_desktop ? "Mouse, arrows Move   A corner, I K Size   Page Up, Page Down Next   Y Turn"
                                               : "Left stick, arrows Move   Right stick Size   L R Next   Y Turn";
            const char *const u = "X Options   + Save   B Leave";
            c.text(24, 720 - k_foot + 8, t, 0xffffffffu), c.text(24, 720 - k_foot + 32, u, 0xffffffffu);
        } else {
            const int x = panel_x();
            c.round_rect(x, k_py, k_pw, 44 + P_COUNT * k_rh + 10, 14, (S_BG & 0xffffff) | 0xf4000000u);
            c.text(x + 18, k_py + 14, cut(title, 28).c_str(), S_PICK);
            for (int r = 0; r < P_COUNT; r++) {
                const int y = k_py + 44 + r * k_rh;
                if (r == row) c.round_rect(x + 8, y, k_pw - 16, k_rh - 2, 7, S_ROW), c.rect(x + 8, y + 5, 4, k_rh - 12, S_HI);
                const std::string v = value(r), n = cut(label(r), 28 - (v.empty() ? 0 : (int)v.size() + 1));
                c.text(x + 20, y + (k_rh - 18) / 2, n.c_str(), r == row ? S_ROW_TEXT : S_TEXT);
                c.text(x + k_pw - 20 - text_w(v), y + (k_rh - 18) / 2, v.c_str(), r == row ? S_ROW_VALUE : S_VALUE);
            }
        }
        if (asking) {
            c.round_rect(290, 300, 700, 120, 16, S_BG);
            const char *const q = "Leave without saving it?";
            c.text((1280 - text_w(q)) / 2, 326, q, S_TEXT);
            c.text(330, 376, "B  Go on", S_TEXT), c.text(990 - 40 - text_w("A  Leave"), 376, "A  Leave", S_PICK);
        }
    }

private:
    enum { P_SCREEN, P_SIZE, P_OPACITY, P_TURN, P_FRONT, P_CENTRE, P_ADD_TOP, P_ADD_BOTTOM, P_TAKE, P_PICTURE, P_OVER, P_HOLES, P_FOR, P_NAME, P_SAVE, P_LEAVE, P_DELETE, P_COUNT };
    static constexpr int k_pw = 488, k_py = 42, k_rh = 33, k_foot = 56;
    std::string dir;
    Layout before;
    bool added = false, moved = false, panel = false, asking = false, touching = false, moved_now = false;
    int sel = 0, row = 0;
    int drag = 0, corner = 0, from_x = 0, from_y = 0;  // 1: the screen moved, 2: a corner of it
    Rect start{};
    float fx = 0, fy = 0, fw = 0;  // where the one chosen would be with nothing to stop at, and its width
    float held_s = 0, repeat = 0;
    std::vector<std::string> pictures;
    std::vector<picture::Hole> holes;
    std::string trouble;

    static u64 arrows_all() { return HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left | HidNpadButton_Right; }
    static bool one_way(int r) { return r == P_FRONT || r == P_CENTRE || r == P_ADD_TOP || r == P_ADD_BOTTOM || r == P_TAKE || r == P_HOLES || r >= P_NAME; }
    // in place: other threads may be reading it
    static void put(Layout &to, const Layout &l) {
        to.items.reserve(layouts::MAX_ITEMS);
        to.items.resize(l.items.size());
        for (size_t i = 0; i < l.items.size(); i++) to.items[i] = l.items[i];
        to.picture = l.picture, to.front = l.front, to.name = l.name, to.from = l.from, to.gone = l.gone;
    }
    static std::string free_name() {
        for (int n = 1;; n++) {
            const std::string s = "My layout " + std::to_string(n);
            if (layouts::named(s) < 0) return s;
        }
    }
    static void frame(ui::Canvas &c, const Rect &r, int w, u32 colour) {
        c.rect(r.x, r.y, r.w, w, colour), c.rect(r.x, r.y + r.h - w, r.w, w, colour);
        c.rect(r.x, r.y + w, w, r.h - 2 * w, colour), c.rect(r.x + r.w - w, r.y + w, w, r.h - 2 * w, colour);
    }
    int panel_x() {  // on the side the chosen screen isn't
        const std::vector<Item> &i = layout().items;
        return sel < (int)i.size() && i[(size_t)sel].r.x + i[(size_t)sel].r.w / 2 > 640 ? 16 : 1280 - 16 - k_pw;
    }
    void take() {
        const std::vector<Item> &i = layout().items;
        sel = std::clamp(sel, 0, std::max(0, (int)i.size() - 1));
        if (!i.empty()) fx = (float)i[(size_t)sel].r.x, fy = (float)i[(size_t)sel].r.y, fw = (float)i[(size_t)sel].r.w;
    }
    static void clamp(Rect &r) { r.x = std::clamp(r.x, 0, std::max(0, 1280 - r.w)), r.y = std::clamp(r.y, 0, std::max(0, 720 - r.h)); }
    // the chosen screen to fx, fy. stops: at the picture's edges and middle and the other screens' edges, from near
    void place(bool stops) {
        std::vector<Item> &items = layout().items;
        Rect &r = items[(size_t)sel].r;
        fx = std::clamp(fx, 0.0f, (float)(1280 - r.w)), fy = std::clamp(fy, 0.0f, (float)(720 - r.h));
        int x = (int)std::lround(fx), y = (int)std::lround(fy);
        if (stops) {
            int best_x = 9, best_y = 9, to_x = x, to_y = y;
            auto near = [](int a, int b, int at_, int &best, int &to) {
                if (std::abs(a - b) < best) best = std::abs(a - b), to = at_ + b - a;
            };
            auto edges = [&](int x0, int x1, int y0, int y1) {
                near(x, x0, x, best_x, to_x), near(x, x1, x, best_x, to_x), near(x + r.w, x0, x, best_x, to_x), near(x + r.w, x1, x, best_x, to_x);
                near(y, y0, y, best_y, to_y), near(y, y1, y, best_y, to_y), near(y + r.h, y0, y, best_y, to_y), near(y + r.h, y1, y, best_y, to_y);
                near(x + r.w / 2, (x0 + x1) / 2, x, best_x, to_x), near(y + r.h / 2, (y0 + y1) / 2, y, best_y, to_y);
            };
            edges(0, 1280, 0, 720);
            for (size_t i = 0; i < items.size(); i++)
                if ((int)i != sel) edges(items[i].r.x, items[i].r.x + items[i].r.w, items[i].r.y, items[i].r.y + items[i].r.h);
            x = to_x, y = to_y;
        }
        r.x = x, r.y = y;
        clamp(r);
    }
    // the chosen screen that wide, about its middle
    void grow(float w) {
        Rect &r = layout().items[(size_t)sel].r;
        const Item &it = layout().items[(size_t)sel];
        float ratio = (float)r.w / r.h;
        {  // (its own proportions, kept from the rounding of many small steps)
            const float a = (float)layouts::across(it.screen) / layouts::down(it.screen), own = it.turn & 1 ? 1 / a : a, wide = it.turn & 1 ? 9 / 16.0f : 16 / 9.0f;
            if (std::fabs(ratio / own - 1) < 0.03f) ratio = own;
            else if (std::fabs(ratio / wide - 1) < 0.03f) ratio = wide;
        }
        fw = std::clamp(w, 64.0f, std::min(1280.0f, 720 * ratio));
        const int nw = (int)std::lround(fw), nh = std::min(720, (int)std::lround(fw / ratio));
        r = {r.x + (r.w - nw) / 2, r.y + (r.h - nh) / 2, nw, nh};
        clamp(r);
        fx = (float)r.x, fy = (float)r.y;
    }
    void turn(int by) {
        Item &it = layout().items[(size_t)sel];
        const int cx = it.r.x + it.r.w / 2, cy = it.r.y + it.r.h / 2;
        it.turn = (it.turn + by + 4) & 3;
        int w = it.r.h, h = it.r.w;
        if (h > 720) w = w * 720 / h, h = 720;
        it.r = {cx - w / 2, cy - h / 2, w, h};
        clamp(it.r);
        moved = true, take(), layouts::make_swapped();
    }
    void look() {  // the layout's picture: its holes, or what is wrong with it
        holes.clear(), trouble.clear();
        const std::string &name = layout().picture;
        if (name.empty()) return;
        const picture::Picture p = picture::load(name, dir);
        trouble = p.why;
        holes = picture::holes(p);
    }
    unsigned close(bool keep) {
        Layout &l = layout();
        note.clear();
        if (keep) {
            if (l.items.empty()) return note = "A layout needs a screen: add one.", panel = true, DRAW;
            bool ok = layouts::save(l.from, dir);
            if (!added && before.from != l.from) ok = layouts::save(before.from, dir) && ok;  // (it was in the other file)
            if (!ok) return note = "It couldn't be written to " THE_CARD ".", DRAW;
            note = "Saved: " + l.name;
        } else if (added) {
            l.gone = true;
        } else {
            put(l, before);
        }
        layouts::make_swapped();
        layouts::shape(0) = shape[0], layouts::shape(1) = shape[1], active = false;
        return CLOSED | PICTURE | DRAW;
    }
    std::string label(int r) const {
        switch (r) {
        case P_SCREEN: return "Screen";
        case P_SIZE: return "Size";
        case P_OPACITY: return "Opacity";
        case P_TURN: return "Turned";
        case P_FRONT: return "Bring it to the front";
        case P_CENTRE: return "Put it in the middle";
        case P_ADD_TOP: return "Add a top screen";
        case P_ADD_BOTTOM: return "Add a bottom screen";
        case P_TAKE: return "Take this screen away";
        case P_PICTURE: return "Picture";
        case P_OVER: return "The picture goes";
        case P_HOLES: return "Screens into its holes";
        case P_FOR: return "For";
        case P_NAME: return "Name";
        case P_SAVE: return "Save";
        case P_LEAVE: return "Leave without saving";
        case P_DELETE: return "Delete this layout";
        }
        return "";
    }
    std::string value(int r) {
        const Layout &l = layout();
        const Item *it = sel < (int)l.items.size() ? &l.items[(size_t)sel] : nullptr;
        switch (r) {
        case P_SCREEN: return !it ? "None" : std::string(it->screen ? "Bottom" : "Top") + " (" + std::to_string(sel + 1) + "/" + std::to_string(l.items.size()) + ")";
        case P_SIZE: return it ? std::to_string(it->r.w) + "x" + std::to_string(it->r.h) : "";
        case P_OPACITY: return it ? std::to_string(it->opacity) + "%" : "";
        case P_TURN: return it ? std::to_string(it->turn * 90) + " deg" : "";
        case P_PICTURE: return l.picture.empty() ? (pictures.empty() ? "None yet" : "None") : ui::cut(ui::plain_name(l.picture, 40), 18);
        case P_OVER: return l.picture.empty() ? "" : l.front ? "In front" : "Behind";
        case P_HOLES: return l.picture.empty() ? "" : std::to_string(holes.size());
        case P_FOR: return l.from == layouts::GAME ? "This game" : "Every game";
        case P_NAME: return ui::cut(l.name, 21);
        }
        return "";
    }
    unsigned act(int r, int by, bool pressed) {
        Layout &l = layout();
        const int n = (int)l.items.size();
        const bool any = n > 0;
        unsigned ev = NOTHING;
        note.clear();
        if (r != P_DELETE) sure = false;
        switch (r) {
        case P_SCREEN:
            if (any) sel = (sel + by + n) % n, take();
            return ev;
        case P_SIZE: if (any) grow(fw + (float)by * 8); break;
        case P_OPACITY: if (any) l.items[(size_t)sel].opacity = std::clamp(l.items[(size_t)sel].opacity + by * 5, 10, 100); break;
        case P_TURN: if (any) turn(by); break;
        case P_FRONT:
            if (!pressed || !any) return ev;
            for (; sel < n - 1; sel++) std::swap(l.items[(size_t)sel], l.items[(size_t)sel + 1]);
            break;
        case P_CENTRE:
            if (!pressed || !any) return ev;
            fx = (float)(1280 - l.items[(size_t)sel].r.w) / 2, fy = (float)(720 - l.items[(size_t)sel].r.h) / 2, place(false);
            break;
        case P_ADD_TOP:
        case P_ADD_BOTTOM: {
            if (!pressed) return ev;
            if (n >= layouts::MAX_ITEMS) return note = "Eight screens are the most there can be.", ev;
            const int s = r == P_ADD_BOTTOM;
            const int w = !s && layouts::game_wide() ? 480 : layouts::across(s) * 6 / 5, h = !s && layouts::game_wide() ? 270 : layouts::down(s) * 6 / 5;
            l.items.push_back({s, {(1280 - w) / 2, (720 - h) / 2, w, h}});
            sel = n, take(), panel = false;
            break;
        }
        case P_TAKE:
            if (!pressed || !any) return ev;
            if (n == 1) return note = "A layout needs one screen at least.", ev;
            for (int i = sel; i < n - 1; i++) l.items[(size_t)i] = l.items[(size_t)i + 1];
            l.items.pop_back(), take();
            break;
        case P_PICTURE: {
            pictures = picture::list(dir);
            if (pictures.empty() && l.picture.empty())
                return note = k_desktop ? "Put pictures in 3ds-nx/layouts/pictures, beside this program." : "Put pictures in the card's 3ds-nx/layouts/pictures.", mkdir(layouts::k_folder, 0777),
                       mkdir(picture::folder().c_str(), 0777), ev;
            const int m = (int)pictures.size() + 1;
            int i = 0;
            for (int k = 0; k < m - 1; k++)
                if (pictures[(size_t)k] == l.picture) i = k + 1;
            i = (i + by + m) % m;
            l.picture = i ? pictures[(size_t)i - 1] : "";
            look();
            l.front = false;
            if (!trouble.empty()) note = l.picture + ": " + trouble;
            else if (!holes.empty() && picture::fit(l, holes)) sel = 0, take(), note = "The screens went into the picture's holes. They can still be moved.";
            ev |= PICTURE;
            break;
        }
        case P_OVER:
            if (l.picture.empty()) return ev;
            l.front = !l.front, ev |= PICTURE;
            break;
        case P_HOLES:
            if (!pressed || l.picture.empty()) return ev;
            if (!picture::fit(l, holes)) return note = "No holes were found in it: put the screens where you want them.", ev;
            sel = 0, take(), ev |= PICTURE;
            break;
        case P_FOR: l.from = l.from == layouts::GAME ? layouts::EVERY : layouts::GAME; break;
        case P_NAME: return pressed ? ev | NAME : ev;
        case P_SAVE: return pressed ? close(true) : ev;
        case P_LEAVE: return pressed ? close(false) : ev;
        case P_DELETE:
            if (!pressed) return ev;
            if (!sure) return sure = true, note = "A again deletes it for good.", ev;
            sure = false;
            if (!added) {
                l.gone = true;
                if (!layouts::save(before.from, dir)) return l.gone = false, note = "It couldn't be written to " THE_CARD ".", ev;
            }
            l.gone = true, layouts::make_swapped(), layouts::shape(0) = shape[0], layouts::shape(1) = shape[1], active = false, note = "Deleted: " + before.name;
            return CLOSED | PICTURE | DRAW;
        }
        moved = true, layouts::make_swapped();
        return ev;
    }
    bool sure = false;
};
}  // namespace layout_editor
