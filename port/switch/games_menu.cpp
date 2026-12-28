#ifdef RECOMP_UNIVERSAL
#ifdef TORONJA_DESKTOP
#include "../desktop/platform.h"
#endif
#include "games_menu.h"

#include <switch.h>

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "../direct/cover.h"
#include "../direct/ds_table.h"
#include "../direct/install.h"
#include "../direct/gb.h"
#include "../direct/nds.h"
#include "../direct/system_files.h"
#include "../direct/wide.h"
#include "../gba/opening.h"
#include "fetch_switch.h"
#include "game_module.h"
#include "games_list.h"
#include "home_switch.h"
#include "list_covers.h"
#include "list_folders.h"
#include "picture.h"
#include "prepare_game.h"
#include "rt.h"
#include "ui_switch.h"
#include "usb_switch.h"

extern "C" u32 __nx_applet_exit_mode;

// Icons in the HOME menu: a Switch's (with TORONJA_HOME_TEST their screens are in a PC's program too, to be looked at)
#if defined(TORONJA_HOME_TEST) || (!defined(__SWITCH2__) && !defined(TORONJA_DESKTOP))
#define HOME_ICONS
#endif
// The pictures of the Game Boys' games: where there are any of these games
#if defined(TORONJA_HOME_TEST) || !defined(TORONJA_DESKTOP)
#define GB_PICTURES
#endif

namespace games_menu {
namespace {

using namespace direct;
using namespace ui;
using Title = direct::Title;

struct Screen {
    Framebuffer fb;
    PadState pad;
    u64 pressed = 0;  // the last buttons() without the repeated ones
    u64 repeat = 0, held_since = 0;
    std::vector<games_list::Zone> zones;  // what can be touched of the picture shown
    int tapped = -1;                      // buttons(): the row or the game touched (-1: none)
    int tap_x = -1, tap_y = -1;           // where, if it was on neither
    bool on_glass = false, moved = false;
    int from_x = 0, from_y = 0;
    std::function<void()> before_leaving;  // what is under way besides, to be ended first
    Screen() {
        hidInitializeTouchScreen();
        framebufferCreate(&fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
        framebufferMakeLinear(&fb);
        padInitializeAny(&pad);
        padUpdate(&pad);
    }
    ~Screen() { framebufferClose(&fb); }
    template <class Draw> void show(Draw draw) {
        u32 stride;
        u32 *px = (u32 *)framebufferBegin(&fb, &stride);
        Canvas c{px, stride / 4};
        theme::paint(px, stride / 4);
        zones.clear();
        draw(c);
        framebufferEnd(&fb);
    }
    u64 buttons() {  // the ones just pressed; up and down again and again while held. Leaves the program if the console asks
        if (!appletMainLoop()) leave();
        padUpdate(&pad);
        pressed = padGetButtonsDown(&pad);
        pressed |= touch();
        constexpr u64 moves = HidNpadButton_AnyUp | HidNpadButton_AnyDown | HidNpadButton_AnyLeft | HidNpadButton_AnyRight;
        const u64 held = padGetButtons(&pad) & moves, now = armTicksToNs(armGetSystemTick()) / 1000000;
        if (!held || pressed & moves) held_since = now, repeat = 400;
        else if (now - held_since > repeat) return repeat += 70, pressed | held;
        return pressed;
    }
    // The touch screen: a tap is what is there (a row: tapped; a button of the line at the bottom), a finger that moves goes through the list
    u64 touch() {
        tapped = tap_x = tap_y = -1;
        HidTouchScreenState t{};
        const bool now = hidGetTouchScreenStates(&t, 1) && t.count > 0;
        u64 out = 0;
        if (now) {
            const int x = (int)t.touches[0].x, y = (int)t.touches[0].y;
            if (!on_glass) from_x = x, from_y = y, moved = false;
            if (std::abs(y - from_y) > 44) out = y < from_y ? HidNpadButton_Down : HidNpadButton_Up, moved = true;
            else if (std::abs(x - from_x) > 70) out = x < from_x ? HidNpadButton_Right : HidNpadButton_Left, moved = true;
            if (out) from_x = x, from_y = y;
        } else if (on_glass && !moved) {
            tap_x = from_x, tap_y = from_y;
            for (const games_list::Zone &z : zones)
                if (from_x >= z.x && from_x < z.x + z.w && from_y >= z.y && from_y < z.y + z.h) {
                    if (z.button) out = z.button;
                    else tapped = z.k;
                    break;
                }
        }
        on_glass = now;
        return out;
    }
    // a touch on a row of a list: the cursor goes there; on the one that has it, as A
    void tap(int &at, u64 &down) {
        if (tapped < 0) return;
        if (tapped == at) down |= HidNpadButton_A;
        at = tapped;
    }
    // what the buttons do, along the bottom, each to be touched too: "B  Back     A  Choose"
    void foot(Canvas &c, const std::string &help) {
        c.rect(30, 660, 1220, 1, S_LINE);
        std::vector<std::pair<std::string, std::string>> v;
        for (size_t p = 0; p < help.size();) {
            const size_t e = std::min(help.find("     ", p), help.size()), k = std::min(help.find("  ", p), e);
            v.push_back({help.substr(p, k - p), k < e ? help.substr(k + 2, e - k - 2) : ""});
            p = std::min(help.find_first_not_of(' ', e), help.size());
        }
        int x = 1240;
        for (size_t i = v.size(); i-- > 0;) {
            const auto &[key, what] = v[i];
            const int w = text_w(key) + 10 + text_w(what);
            x -= w;
            c.text(x, 682, key.c_str(), S_PICK), c.text(x + text_w(key) + 10, 682, what.c_str(), S_TEXT);
            static const struct { const char *key; u64 b; } k_keys[] = {{"A", HidNpadButton_A}, {"B", HidNpadButton_B}, {"X", HidNpadButton_X}, {"Y", HidNpadButton_Y},
                {"+", HidNpadButton_Plus}, {"-", HidNpadButton_Minus}, {"R3", HidNpadButton_StickR}, {"V", HidNpadButton_StickR}, {"L3", HidNpadButton_StickL}, {"S", HidNpadButton_StickL}, {"Any button", HidNpadButton_A}};
            for (const auto &k : k_keys)
                if (key == k.key) zones.insert(zones.begin(), {x - 12, 660, w + 24, 60, k.b, 0});
            x -= 30;
        }
    }
    [[noreturn]] void leave() {
        if (before_leaving) before_leaving();
        framebufferClose(&fb);
        __nx_applet_exit_mode = 0;  // (back to the Homebrew menu)
#ifdef HOME_ICONS
        if (home_menu::from_icon()) __nx_applet_exit_mode = 1;  // (back to HOME)
#endif
        exit(0);
    }
};

void head(Canvas &c, const std::string &title, const std::string &right = "") {
    c.text(40, 28, plain_name(title, 37 - (right.size() + 1) / 2).c_str(), S_TEXT, 2);
    if (!right.empty()) c.text(1240 - text_w(right), 38, right.c_str(), S_DIM);
    c.rect(30, 84, 1220, 1, S_LINE);
}

std::vector<std::string> wrapped(const std::string &s, size_t most) {
    std::vector<std::string> v{""};
    for (size_t at = 0; at < s.size();) {
        const size_t e = std::min(s.find_first_of(" \n", at), s.size());
        const std::string w = plain_name(s.substr(at, e - at), most);
        if (!v.back().empty() && v.back().size() + 1 + w.size() > most) v.push_back("");
        v.back() += (v.back().empty() ? "" : " ") + w;
        if (e < s.size() && s[e] == '\n') v.push_back("");
        at = e + 1;
    }
    return v;
}

// the one of `buttons` pressed, or 0 for B. colour: the first line's
u64 ask_for(Screen &s, const std::string &title, const std::string &text, const char *help, u64 buttons, u32 colour = S_TEXT) {
    const auto lines = wrapped(text, 74);
    for (;;) {
        s.show([&](Canvas &c) {
            head(c, title);
            for (size_t k = 0; k < lines.size() && k < 18; k++) c.text(40, 116 + 28 * (int)k, lines[k].c_str(), k ? S_TEXT : colour);
            s.foot(c, help);
        });
        const u64 down = s.buttons();
        if (down & buttons) return down & buttons;
        if (down & HidNpadButton_B) return 0;
    }
}
bool ask(Screen &s, const std::string &title, const std::string &text, const char *help, bool choice) {
    return ask_for(s, title, text, help, HidNpadButton_A) || !choice;
}
void say(Screen &s, const std::string &title, const std::string &text) { ask(s, title, text, "A  Back", false); }

std::string megabytes(u64 n) {
    char b[32];
    if (n >= 1000000000) snprintf(b, sizeof b, "%.1f GB", n / 1e9);
    else snprintf(b, sizeof b, "%.0f MB", std::max(n / 1e6, 1.0));
    return b;
}

// Something long on a thread of its own, with its progress here. stops: whether B stops it
using Work = std::function<bool(std::atomic<int> &per_cent, const std::atomic<bool> &stop, std::string &why)>;
bool wait_for(Screen &s, const std::string &title, const std::string &what, bool stops, const Work &work, std::string &why) {
    std::atomic<int> per_cent{0};
    std::atomic<bool> stop{false}, done{false};
    bool ok = false, leave = false;
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    appletSetMediaPlaybackState(true);  // (the console doesn't go to sleep meanwhile)
    std::thread t([&] {
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 1u << 1);
        try {
            ok = work(per_cent, stop, why);
        } catch (const std::exception &x) {  // (no memory)
            why = x.what();
        }
        done = true;
    });
    const u64 began = armGetSystemTick();
    while (!done) {
        if (!leave && !appletMainLoop()) leave = stop = true;
        padUpdate(&s.pad);
        if (stops && padGetButtonsDown(&s.pad) & HidNpadButton_B) stop = true;
        const int p = per_cent;
        const double spent = armTicksToNs(armGetSystemTick() - began) / 1e9;
        s.show([&](Canvas &c) {
            head(c, title);
            const auto lines = wrapped(what, 74);
            for (size_t k = 0; k < lines.size() && k < 8; k++) c.text(40, 200 + 28 * (int)k, lines[k].c_str(), S_TEXT);
            c.round_rect(40, 450, 1200, 20, 10, S_ROW);
            if (p > 0) c.round_rect(40, 450, std::max(20, 1200 * p / 100), 20, 10, S_HI);
            char b[64];
            if (stop) snprintf(b, sizeof b, "Stopping...");
            else if (p >= 3 && spent > 4) snprintf(b, sizeof b, "%d %%   about %d s left", p, (int)(spent * (100 - p) / p) + 1);
            else snprintf(b, sizeof b, "%d %%", p);
            c.text(40, 490, b, S_DIM);
            if (stops) s.foot(c, "B  Stop");
        });
    }
    t.join();
    appletSetMediaPlaybackState(false);
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    if (leave) s.leave();
    padUpdate(&s.pad);
    return ok;
}
// a file's progress as a percentage, which B stops
Progress counter(std::atomic<int> &per_cent, const std::atomic<bool> &stop) {
    return [&](u64 done, u64 total) { return per_cent = total ? (int)(done * 100 / total) : 0, !stop; };
}

std::string version_name(u16 v) {  // (six bits, six bits, four)
    char b[24];
    snprintf(b, sizeof b, "%u.%u.%u", v >> 10, v >> 4 & 63, v & 15);
    return b;
}

#ifdef GB_PICTURES
constexpr const char *k_icons = CARD "/3ds-nx/icons";  // the player's own pictures for the HOME menu
#endif
#ifdef HOME_ICONS
constexpr const char *k_icon_needs = "it needs signature patches in the console's custom firmware, and reads the console's own keys from switch/prod.keys "
                                     "(Lockpick_RCM makes that file) only to encrypt the icon's files.";
#endif

// a folder's folders and games, for the player to go through
struct Listed {
    std::string name;
    bool dir;
    u64 size;
};
#ifdef TORONJA_HOME_TEST
constexpr bool k_gb = true;
#else
constexpr bool k_gb = !k_desktop;  // the Game Boys' games: port/gba is only in the console's program
#endif
bool game_file(const std::string &path) {
    if (k_gb && is_gb(path)) return true;
    const std::string n = path.substr(path.rfind('/') + 1);
    for (const char *e : {".3ds", ".cci", ".cia", ".cxi", ".nds"})
        if (n.size() > 4 && !strcasecmp(n.c_str() + n.size() - 4, e)) return true;
    return false;
}
bool list_folder(const std::string &path, std::vector<Listed> &v) {
    v.clear();
    DIR *const d = opendir((path + "/").c_str());
    if (!d) return false;
    while (const dirent *e = readdir(d)) {
        const std::string n = e->d_name;
        if (n[0] == '.') continue;  // (hidden ones too)
        struct stat st = {};
        const bool known = e->d_type == DT_DIR || (e->d_type == DT_REG && !game_file(path + "/" + n));
        if (!known && stat((path + "/" + n).c_str(), &st)) continue;
        const bool dir = known ? e->d_type == DT_DIR : S_ISDIR(st.st_mode);
        if (dir || game_file(path + "/" + n)) v.push_back({n, dir, dir ? 0 : (u64)st.st_size});
    }
    closedir(d);
    std::sort(v.begin(), v.end(), [](const Listed &a, const Listed &b) { return a.dir != b.dir ? a.dir : strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    return true;
}

constexpr const char *k_view_key = k_desktop ? "V" : "R3", *k_search_key = k_desktop ? "S" : "L3";
std::vector<u32> smdh_icon(const Bytes &smdh) {  // 48x48: tiles of 8x8, RGB565 in Morton order
    if (smdh.size() < 0x24C0 + 48 * 48 * 2) return {};
    std::vector<u32> out(48 * 48);
    const u8 *p = &smdh[0x24C0];
    for (int t = 0; t < 36; t++)
        for (int k = 0; k < 64; k++, p += 2) {
            const int i = (k & 1) | (k >> 1 & 2) | (k >> 2 & 4), j = (k >> 1 & 1) | (k >> 2 & 2) | (k >> 3 & 4);
            const u32 v = p[0] | p[1] << 8, r = (v >> 11) * 255 / 31, g = (v >> 5 & 63) * 255 / 63, b = (v & 31) * 255 / 31;
            out[(size_t)(t / 6 * 8 + j) * 48 + t % 6 * 8 + i] = 0xFF000000u | r | g << 8 | b << 16;
        }
    return out;
}

struct Menu {
    Menu() { mine.load(); }
    Screen s;
    games_list::List list;  // the rows as they are shown
    void foot(Canvas &c, const std::string &help) { s.foot(c, help); }
    // what the views show of each game, then of each of the player's folders, then of an Advance with no cartridge
    void show() {
        list.all.clear();
        for (const Row &r : every) {
            games_list::Entry e;
            const auto file = [](const std::string &p) { return p.substr(p.find('/') == p.npos ? 0 : p.find('/')); };
            if (r.console == GB) {
                static const char *const k_mark[] = {"GB", "GBC", "GBA"}, *const k_console[] = {"Game Boy", "Game Boy Color", "Game Boy Advance"};
                const GbGame &g = gbs[r.k];
                e.name = g.name, e.pixels = true, e.note = std::string(k_mark[g.console]) + (g.version.empty() ? "" : "  " + g.version), e.icon = g.icon, e.side = g.side;
                e.facts = {{"Console", k_console[g.console]}};
                if (!g.version.empty()) e.facts.push_back({"Version", g.version});
                e.facts.push_back({"Size", g.size < 1000000 ? std::to_string(g.size >> 10) + " KB" : megabytes(g.size)});
                e.facts.push_back({"Save", g.saved ? "Yes" : "None yet"});
                if (g.states) e.facts.push_back({"States", std::to_string(g.states)});
                e.facts.push_back({"File", file(g.path)});
            } else if (r.console == DS) {
                const NdsGame &g = nds[r.k];
                e.name = g.name, e.pixels = true, e.note = "DS" + (g.maker.empty() ? "" : "  " + g.maker), e.icon = g.icon, e.side = 32;
                e.facts = {{"Console", "Nintendo DS"}};
                if (!g.maker.empty()) e.facts.push_back({"Maker", g.maker});
                struct stat st = {};
                if (!usb::on_drive(g.path) && !stat(g.path.c_str(), &st)) e.facts.push_back({"Size", megabytes((u64)st.st_size)});
                e.facts.push_back({"File", file(g.path)});
            } else {
                const Game &g = lib.games[r.k];
                const bool good = g.problem.empty();
                e.name = g.name, e.warn = !good || g.encrypted(), e.icon = smdh_icon(g.icon), e.side = 48;  // (that colour: not to be played as it is)
                if (!g.picture.empty()) e.icon = g.picture, e.side = 32, e.pixels = true;
                e.note = good ? parts_of(g) : "encrypted, and the files to open it are missing: A says which";
                e.facts = {{"Console", g.inside() == Inside::gba ? "Game Boy Advance, from the 3DS's shop" : g.inside() == Inside::dsi ? "Nintendo DSi, from its shop" : "Nintendo 3DS"}};
                if (!g.base.empty()) e.facts.push_back({"Size", megabytes(g.base[0].size)});
                if (!g.updates.empty()) e.facts.push_back({"Update", version_name(g.updates[0].version)});
                if (!g.dlc.empty()) e.facts.push_back({"DLC", "Yes"});
                if (g.to_install()) e.facts.push_back({"Encrypted", "Yes"});
                e.facts.push_back({"Title id", hex16(g.id)});
                if (!g.base.empty()) e.facts.push_back({"File", file(g.base[0].path)});
            }
            if (e.icon.size() != (size_t)e.side * e.side) e.icon.clear();
            list.all.push_back(std::move(e));
        }
        for (const games_list::Folder &f : mine.all) {
            games_list::Entry e;
            e.name = f.name, e.pixels = true, e.icon = games_list::folder_icon(), e.side = 16;
            list.all.push_back(std::move(e));
        }
        list.all.push_back({"Game Boy Advance with no cartridge", "GBA  Another console sends it a game by the link cable", true, false, games_list::cable_icon(), 16,
                            {{"Console", "Game Boy Advance"}, {"For", "What asks for one with nothing in it: another Game Boy's game for several players with one cartridge, or a GameCube's"}}});
        list.renew();
#ifdef GB_PICTURES
        std::vector<list_covers::Game> with;
        cover_row.clear(), cover_of.assign(list.all.size(), -1);
        for (size_t k = 0; k < every.size(); k++)
            if (every[k].console == GB) {
                cover_of[k] = (int)with.size(), cover_row.push_back(k);
                with.push_back({gbs[every[k].k].path, (CoverOf::Console)gbs[every[k].k].console});
            }
        covers.games(std::move(with));
#endif
        fill();
    }
    // The rows there are now: what the filter, the search and the folder that is open leave. The player's folders are always the first, except
    // the ones a filter leaves with nothing
    void fill() {
        const int only = theme::chosen().only;
        const auto fits = [&](const Row &r) { return !only || only == 1 + (int)r.console; };
        const auto add = [&](const Row &r, size_t at) { rows.push_back(r), list.shown.push_back((int)at); };
        rows.clear(), list.shown.clear(), fills++;
        if (!inside.empty() && mine.find(inside) < 0) inside.clear();
        std::vector<int> where(every.size(), -1);  // each game's folder
        for (size_t f = 0; f < mine.all.size(); f++) {
            games_list::Entry &e = list.all[every.size() + f];
            int n = 0;
            e.facts.clear();
            for (size_t k = 0; k < every.size(); k++) {
                const std::vector<std::string> &in = mine.all[f].games;
                if (std::find(in.begin(), in.end(), key_of(every[k])) == in.end()) continue;
                where[k] = (int)f;
                if (!fits(every[k])) continue;
                if (++n <= 12) e.facts.push_back({n == 1 ? "In it" : "", name_of(every[k])});
            }
            e.note = n ? std::string("Folder  ") + std::to_string(n) + (n == 1 ? " game" : " games") : "Folder  Empty";
            if (sought.empty() && inside.empty() && (n || !only)) add({FOLDER, f}, every.size() + f);
        }
        // (among all of them, only for who has any of the Game Boys')
        if (k_gb && sought.empty() && inside.empty() && (only == 3 || (!only && !gbs.empty()))) add({NO_GAME, 0}, list.all.size() - 1);
        const int open = inside.empty() ? -1 : mine.find(inside);
        for (size_t k = 0; k < every.size(); k++)
            if (fits(every[k]) && (sought.empty() ? where[k] == open : has_words(name_of(every[k]), sought))) add(every[k], k);
        list.jump();
    }
    // every word of `words` is in the name, whatever its capitals and accents
    static bool has_words(const std::string &name, const std::string &words) {
        const auto plain = [](const std::string &s) {
            std::string p = plain_name(s, 400);
            for (char &c : p) c = (char)tolower((unsigned char)c);
            return p;
        };
        const std::string in = plain(name), all = plain(words);
        for (size_t p = 0; p < all.size();) {
            const size_t e = std::min(all.find(' ', p), all.size());
            if (e > p && in.find(all.substr(p, e - p)) == in.npos) return false;
            p = e + 1;
        }
        return true;
    }
    int place(const std::string &key) const {  // a game's row now, or its folder's; -1: neither is there
        for (size_t k = 0; k < rows.size(); k++)
            if (key_of(rows[k]) == key) return (int)k;
        const std::string in = mine.of(key);
        for (size_t k = 0; k < rows.size() && !in.empty(); k++)
            if (rows[k].console == FOLDER && mine.all[rows[k].k].name == in) return (int)k;
        return -1;
    }
#ifdef GB_PICTURES
    list_covers::Covers covers;     // the Game Boys' games' pictures, while the list is on the screen
    std::vector<size_t> cover_row;  // the places of its games in `every`
    std::vector<int> cover_of;      // the game there of each one of list.all, or -1
    // the cursor's place, and what has come since the last time
    void show_covers(int at) {
        covers.begin(theme::chosen().covers);
        // (the nearest one of theirs, in a list with others' between)
        int game = -1;
        for (int d = 0; d < (int)rows.size() && game < 0; d++)
            for (const int k : {at + d, at - d})
                if (game < 0 && k >= 0 && k < (int)rows.size()) game = cover_of[(size_t)list.shown[(size_t)k]];
        covers.around(game);
        Shot p;
        for (int k = 0, n = 0; n < 4 && covers.next(k, p); n++) {
            const size_t row = cover_row[(size_t)k];
            const GbGame &g = gbs[every[row].k];
            if (p.px.empty()) list.picture(row, g.icon, g.side, true);
            else list.picture(row, std::move(p.px), p.w, p.pixels);
        }
    }
#endif

    // The menu's own settings: how the list looks, the colours of every menu. 1: look for the games again; 2: go through the folders;
    // 3: a new folder
    int settings() {
        using namespace theme;
        static const char *const k_part[COLOURS] = {"Background", "Buttons and cursor", "Other buttons", "Values"}, *const k_of[3] = {"hue", "strength", "brightness"};
        static const char *const k_part_about[COLOURS] = {"What is behind everything.", "The button that goes on, and the frame of what is chosen.", "The buttons that aren't chosen, and the row under the cursor.",
                                                          "What each option is set to."};
        ui::Screen m;
        m.title = "Settings", m.corner = "Toronja Loader";
        m.sections = {"Games list", "Theme", "Own colours"};
        m.buttons = {"Back"};
        for (Hsv hsv{};;) {
            Chosen &c = chosen();
            m.rows.clear(), m.about.clear(), m.bg = S_BG, m.painted = true;
            const int at = m.in_rows ? m.item : 0;
            if (m.section == 0) {
                m.rows = {{"View", games_list::k_views[c.view]}, {"Look for games again", ""}, {"Go through the files", ""}, {"Make a folder", ""}};
                if (k_gb) m.rows.push_back({"Covers from the internet", c.covers ? "On" : "Off"});
                m.about.push_back({at == 4 ? "The Game Boys' games have no icon in their files: their box's picture is looked for by itself while the list is shown, if there is a connection, and stays "
                                             "on the card. X on a game, in the list, changes its picture. Off: no cover is looked for, nor when an icon is chosen." : at == 3 ? "One of yours, for the list: it is always among the first. X on a game, in the list, puts it in one. Nothing moves on "
                                         THE_CARD "." :
                                   at == 0 ? std::string(games_list::k_views_about[c.view]) + (k_desktop ? " V, in the list, changes it too." : " In the list, pressing the right stick changes it too.")
                                   : at == 1 ? "After copying more of them, or taking some away." : "To choose where the games are, or a game's file."});
            } else if (m.section == 1) {
                for (int i = 0; i < k_count; i++) {
                    ui::Row r;
                    r.label = k_themes[i].name, r.value = i == c.at ? "On" : "", r.swatch = k_themes[i].colour[PRIMARY];
                    m.rows.push_back(r);
                }
                m.about.push_back({"The colours of the list, of the screen before a game and of the menu over it."});
            } else if (m.section == 2) {
                for (int i = 0; i < COLOURS; i++)
                    for (int k = 0; k < 3; k++) {
                        const Hsv h = i == at / 3 && m.in_rows ? hsv : to_hsv(c.colour(i));
                        ui::Row r;
                        r.label = std::string(k_part[i]) + ": " + k_of[k];
                        r.value = std::to_string(k == 0 ? h.h : k == 1 ? h.s : h.v) + (k ? "%" : " deg"), r.swatch = c.colour(i);
                        m.rows.push_back(r);
                    }
                m.rows.push_back({"Back to the theme's own", ""});
                m.about.push_back({at < 12 ? std::string(k_part_about[at / 3]) + " Letters that wouldn't be read on it are made lighter or darker by themselves." : "Takes all of these colours away: the theme's are used."});
            } else {
                m.about.push_back({"To the list of games."});
            }
            m.item = std::clamp(m.item, 0, std::max(0, (int)m.rows.size() - 1));
            m.help = m.in_rows ? (m.section == 2 ? "Left/Right  Change      B  Back" : "A  Choose      B  Back") : "A  OK      B  Back";
            s.show([&](Canvas &cv) { ui::draw(cv, m); });
            u64 down = s.buttons();
            if (down & HidNpadButton_Plus) s.leave();
            const int n = (int)m.rows.size(), places = (int)(m.sections.size() + m.buttons.size()), was = m.item;
            int step = 0;
            if (s.tap_x >= 0) {
                const ui::Hit h = ui::hit(m, s.tap_x, s.tap_y);
                if (h.kind == ui::Hit::BACK) down |= HidNpadButton_B;
                if (h.kind == ui::Hit::BUTTON) return save(), 0;
                if (h.kind == ui::Hit::SECTION) m.section = h.index, m.in_rows = false, m.item = 0;
                if (h.kind == ui::Hit::ROW) {
                    const bool same = m.in_rows && m.item == h.index;
                    m.in_rows = true, m.item = h.index;
                    if (h.step) step = h.step;
                    else if (same || m.section == 1) down |= HidNpadButton_A;
                }
            }
            if (!m.in_rows) {
                if (down & HidNpadButton_B) return save(), 0;
                if (down & (HidNpadButton_AnyUp | HidNpadButton_AnyDown)) m.section = (m.section + (down & HidNpadButton_AnyUp ? places - 1 : 1)) % places, m.item = 0;
                else if (down & (HidNpadButton_A | HidNpadButton_AnyRight)) {
                    if (m.section >= (int)m.sections.size()) return save(), 0;
                    m.in_rows = true, m.item = m.section == 1 ? c.at : 0;
                    if (m.section == 2) hsv = to_hsv(c.colour(0));
                }
                continue;
            }
            if (down & HidNpadButton_B) {
                m.in_rows = false, save();
                continue;
            }
            if (down & (HidNpadButton_AnyUp | HidNpadButton_AnyDown)) m.item = (m.item + (down & HidNpadButton_AnyUp ? n - 1 : 1)) % n;
            else if (!step) step = down & HidNpadButton_AnyLeft ? -1 : down & HidNpadButton_AnyRight ? 1 : 0;
            if (m.section == 2 && m.item != was && m.item < 12 && (m.item / 3 != was / 3 || was >= 12)) hsv = to_hsv(c.colour(m.item / 3));
            const bool a = down & HidNpadButton_A;
            if (m.section == 0) {
                if (m.item == 0 && (step || a)) c.view = (c.view + games_list::VIEWS + (step ? step : 1)) % games_list::VIEWS;
                if (m.item == 4 && (step || a)) c.covers = !c.covers;
                if (m.item && m.item < 4 && a) return save(), m.item;
            } else if (m.section == 1) {
                if (a) c.at = m.item, std::fill(c.own, c.own + COLOURS, 0), apply(), list.renew();
            } else if (m.item == 12) {
                if (a) std::fill(c.own, c.own + COLOURS, 0), apply(), list.renew();
            } else if (step || a) {
                const int by = step ? step : 1;
                if (m.item % 3 == 0) hsv.h = (hsv.h + by * 5 + 360) % 360;
                else (m.item % 3 == 1 ? hsv.s : hsv.v) = std::clamp((m.item % 3 == 1 ? hsv.s : hsv.v) + by * 2, 0, 100);
                c.own[m.item / 3] = from_hsv(hsv), apply(), list.renew();
            }
        }
    }
    Folders folders;
    Library lib;
    std::vector<NdsGame> nds;  // the DS's
    std::vector<GbGame> gbs;   // the Game Boys'
    enum Console { CTR, DS, GB, FOLDER, NO_GAME };  // (the last two: a folder of the player's, an Advance with no cartridge)
    struct Row {
        Console console;
        size_t k;
    };
    const std::string &name_of(const Row &r) const { return r.console == GB ? gbs[r.k].name : r.console == DS ? nds[r.k].name : lib.games[r.k].name; }
    // its file, what the list gives back of a DS's or a Game Boy's game; "" for a 3DS's
    std::string file_of(const Row &r) const { return r.console == GB ? gbs[r.k].path : r.console == DS ? nds[r.k].path : ""; }
    // what a game is known by, in last.txt and in the player's folders: a title id or a file
    std::string key_of(const Row &r) const { return r.console == CTR ? hex16(lib.games[r.k].id) : r.console == FOLDER ? "[" + mine.all[r.k].name : r.console == NO_GAME ? k_no_cartridge : file_of(r); }
    std::vector<Row> every;  // all the games, by name
    std::vector<Row> rows;   // the list as it is now (fill)
    unsigned fills = 0;      // (another one each time)
    games_list::Folders mine;    // the player's folders
    std::string inside, sought;  // the one that is open, and what is searched for; "" none
    bool asked = false;  // a game asked for by its name (nx2-flow, an icon): leaving goes back there, not to the list

    std::string no_system;  // the 3DS's own files that games may need and the card lacks (system_files.h)
    std::string usb_why;  // why the USB drive that a folder of the list is on can't be read; "" when it can, or none is
    void look() {
        std::string why;
        usb_why.clear();
        // (a USB drive is only touched when the player named a folder of one)
        const auto all = folders.sources();
        if (std::any_of(all.begin(), all.end(), usb::on_drive)) usb_there(usb_why);
        wait_for(s, "Toronja Loader", "Looking for games on " THE_CARD "...", false,
                 [&](std::atomic<int> &p, const std::atomic<bool> &stop, std::string &) {
                     lib.scan(folders, counter(p, stop));
                     nds = scan_nds(folders, counter(p, stop));
                     if (k_gb) gbs = scan_gb(folders, counter(p, stop));
                     if (const int n = bring_system_files(folders, lib.keys)) LOG("[menu] %d of the 3DS's own files taken from its copy on the card\n", n);
                     no_system = missing_system_files(folders);
                     return true;
                 }, why);
        every.clear();
        for (size_t k = 0; k < lib.games.size(); k++) every.push_back({CTR, k});
        for (size_t k = 0; k < nds.size(); k++) every.push_back({DS, k});
        for (size_t k = 0; k < gbs.size(); k++) every.push_back({GB, k});
        std::stable_sort(every.begin(), every.end(), [&](const Row &a, const Row &b) { return strcasecmp(name_of(a).c_str(), name_of(b).c_str()) < 0; });
        show();
        LOG("[menu] %zu DS games, %zu of the Game Boys\n", nds.size(), gbs.size());
        LOG("[menu] %zu games, %zu updates or DLC without theirs, %zu files left out; keys missing: %s; %zu seeds; AES and SHA-256 %s\n", lib.games.size(),
            lib.alone.size(), lib.bad.size(), lib.keys.missing().empty() ? "none" : lib.keys.missing().c_str(), lib.keys.seeds.size(),
            crypto_works() ? "right" : "WRONG");
        for (const auto &[path, bad] : lib.bad) LOG("[menu] %s: %s\n", path.c_str(), bad.c_str());
    }

    bool usb_there(std::string &why) {
        if (usb::is_open() && !usb::changed()) return true;
        usb::close();
        return wait_for(s, "Toronja Loader", "Reading the USB drive...", false,
                        [&](std::atomic<int> &, const std::atomic<bool> &, std::string &w) { return usb::open(w); }, why);
    }

    // The card's folders, and a USB drive's. The game file chosen, or "": its folder is one the list looks in from now on
    std::string browse() {
        std::string at;  // "" where the card and the drive are chosen
        std::vector<Listed> v;
        std::vector<int> places;  // (where the cursor was in each folder above)
        int k = 0;
        const auto enter = [&](const std::string &to) {
            std::vector<Listed> now;
            if (!list_folder(to, now)) return say(s, "Folders", to.substr(to.find(':') + 1) + " can't be read."), false;
            return at = to, v.swap(now), true;
        };
        for (;;) {
            const int n = at.empty() ? 2 : (int)v.size();
            k = std::clamp(k, 0, std::max(n - 1, 0));
            constexpr int k_rows = 11;
            const int top = std::clamp(k - k_rows / 2, 0, std::max(n - k_rows, 0));
            s.show([&](Canvas &c) {
                const std::string where = at.empty() ? "Folders" : (usb::on_drive(at) ? "USB:" : "SD:") + (at.find('/') == at.npos ? "/" : at.substr(at.find('/')));
                head(c, where.size() > 34 ? "..." + where.substr(where.size() - 31) : where, n && !at.empty() ? std::to_string(k + 1) + "/" + std::to_string(n) : "");
                if (!n) c.text(50, 113, "No folders or games here.", S_DIM);
                for (int i = top; i < n && i < top + k_rows; i++) {
                    const int y = 100 + 44 * (i - top);
                    if (i == k) games_list::List::chosen(c, 30, y, 1220, 42);
                    s.zones.push_back({30, y, 1220, 44, 0, i});
                    const std::string name = at.empty() ? (i ? "USB drive" : "SD card") : v[i].name + (v[i].dir ? "/" : "");
                    c.text(50, y + 13, plain_name(name, 64).c_str(), i == k ? S_ROW_TEXT : at.empty() || v[i].dir ? S_TEXT : S_VALUE);
                    if (const std::string z = at.empty() ? (i && usb::is_open() ? plain_name(usb::about(), 50) : "") : v[i].dir ? "" : megabytes(v[i].size); !z.empty())
                        c.text(1230 - text_w(z), y + 13, z.c_str(), i == k ? S_ROW_DIM : S_DIM);
                }
                foot(c, at.empty() ? "B  Back     A  Open" : "B  Up     Y  Always look here     A  Open");
            });
            u64 down = s.buttons();
            s.tap(k, down);
            if (down & HidNpadButton_Plus) s.leave();
            if (down & HidNpadButton_AnyDown) k = k + 1 < n ? k + 1 : s.pressed & HidNpadButton_AnyDown ? 0 : k;
            if (down & HidNpadButton_AnyUp) k = k > 0 ? k - 1 : s.pressed & HidNpadButton_AnyUp ? n - 1 : 0;
            if (down & (HidNpadButton_L | HidNpadButton_ZL)) k -= k_rows;
            if (down & (HidNpadButton_R | HidNpadButton_ZR)) k += k_rows;
            if (down & HidNpadButton_B) {
                if (at.empty()) return "";
                const size_t cut = at.rfind('/');
                if (cut == at.npos) at.clear();
                else if (!enter(at.substr(0, cut))) at.clear();
                k = places.empty() ? 0 : places.back();
                if (!places.empty()) places.pop_back();
            } else if (down & HidNpadButton_Y && !at.empty()) {
                if (at.find('/') == at.npos) {
                    say(s, "Folders", "Choose a folder: looking through everything each time would take too long.");
                    continue;
                }
                folders.add_source(at);
                say(s, "Folders", at.substr(at.find('/')) + " is one of the folders where games are looked for now, and the folders in it "
                                  "(three levels).\n\nThey are in 3ds-nx/folders.txt, where one can be taken out.");
            } else if (down & HidNpadButton_A && k < n) {
                if (at.empty()) {
                    std::string why;
                    if (k && !usb_there(why)) {
                        say(s, "USB drive", "The USB drive can't be read: " + why + ".\n\nFAT32 and exFAT drives can be read. Nothing is ever written to one.");
                        continue;
                    }
                    if (enter(k ? usb::k_root : folders.card)) places.push_back(k), k = 0;
                } else if (v[k].dir) {
                    if (enter(at + "/" + v[k].name)) places.push_back(k), k = 0;
                } else {
                    return at + "/" + v[k].name;
                }
            }
        }
    }

    // its files and its code, whatever is missing of them
    bool make_ready(const Game &g, Title &t, std::string &why) {
        Choice c;
        c.load(folders, g.id);
        if (!wait_for(s, g.name, "Getting the game ready...", false,
                      [&](std::atomic<int> &, const std::atomic<bool> &, std::string &w) { return direct::prepare(g, c, folders, lib.keys, t, w); }, why))
            return false;
        std::string old;
        if (game_module::usable(t.dir, old)) return true;
        LOG("[prepare] %s\n", old.c_str());
        return wait_for(s, g.name, "Preparing the game's code. It is done once, and again when its update or a mod that changes its code is turned on or off.",
                        false, [&](std::atomic<int> &p, const std::atomic<bool> &, std::string &w) { return prepare_game::run(t, p, w); }, why);
    }

    static std::string parts_of(const Game &g) {
        if (g.inside() != Inside::ctr) return std::string(g.inside() == Inside::gba ? "a Game Boy Advance" : "a DSi") + " game: A takes it out of its file";
        std::string t;
        const auto add = [&](const std::string &x) { t += (t.empty() ? "" : ", ") + x; };
        if (!g.updates.empty()) add("update " + version_name(g.updates[0].version));
        if (!g.dlc.empty()) add("DLC");
        if (g.encrypted()) add("encrypted: A decrypts it");
        else if (g.to_install()) add("encrypted parts: A, or X to choose");
        return t;
    }

    void no_keys(const std::string &name, const std::string &problem) {
        static const char script[] = {
#embed "../../tools/direct/3ds-nx-keys.gm9"
        };
        write_file(CARD "/3ds-nx/3ds-nx-keys.gm9", script, sizeof script);
        ask_for(s, name, "This game can't be opened: " + problem +
            ".\n\nEncrypted files need a few files from your own 3DS, once: copy 3ds-nx/3ds-nx-keys.gm9 (it is " + (k_desktop ? "beside this program" : "on this card") + " now) to gm9/scripts on the "
            "3DS's card, run it in GodMode9 (HOME, Scripts) and copy the folder it makes, 3ds-nx, " + (k_desktop ? "beside this program too, over the one there is." : "to the same place on this card.") +
            "\n\nA game with a seed also needs that: in the seeddb.bin the script copies, or alone as keys/<title id>.dat.",
                asked ? "Any button  Back" : "A  Back", asked ? ~0ull : HidNpadButton_A, S_WARN);
    }

    // which of a game's parts are encrypted: P_GAME, P_UPDATE, P_DLC together
    enum { P_GAME = 1, P_UPDATE = 2, P_DLC = 4, P_ALL = 7 };
    static int encrypted_parts(const Game &g) {
        int parts = g.encrypted() && !g.base.empty() ? P_GAME : 0;
        if (!g.updates.empty() && g.updates[0].encrypted) parts |= P_UPDATE;
        for (const Dump &d : g.dlc)
            if (d.encrypted) parts |= P_DLC;
        return parts;
    }

    // the encrypted parts of the game (all, or the ones asked for) decrypted to the card. False: nothing to go on with (said already)
    bool install_all(const u64 id, const int parts = P_ALL) {
        const Game g = *lib.find(hex16(id));  // (a copy: the list is read again)
        std::vector<Dump> todo;
        if (parts & P_GAME && g.encrypted() && !g.base.empty()) todo.push_back(g.base[0]);
        if (parts & P_UPDATE && !g.updates.empty() && g.updates[0].encrypted) todo.push_back(g.updates[0]);
        for (const Dump &d : g.dlc)
            if (parts & P_DLC && d.encrypted) todo.push_back(d);
        if (todo.empty()) return true;
        u64 need = 300u << 20;  // (its code file, and room for the rest of the card's life)
        std::string list;
        for (const Dump &d : todo) {
            if (d.needs_keys) {
                Dump again;
                std::string why;
                again.open(d.path, &lib.keys, why);
                return no_keys(g.name, why), false;
            }
            need += installed_size(d);
            if (d.inside == Inside::ctr) list += std::string("\n- ") + (d.kind == Kind::update ? "its update" : d.kind == Kind::dlc ? "its DLC" : "the game") + ", " + megabytes(installed_size(d));
        }
        struct statvfs v = {};
        const u64 room = statvfs(CARD "/", &v) ? ~0ull : (u64)v.f_bavail * v.f_frsize;
        if (room < need) return say(s, g.name, "Installing it needs " + megabytes(need) + " free on " THE_CARD ", and there is " + megabytes(room) + "."), false;
        std::string text = "A decrypted copy is made beside each file:" + list +
                           "\n\nA deletes the encrypted files once the copies are made and checked, to save room. X keeps them.";
        const char *help = "B  Back     X  Decrypt and keep     A  Decrypt and delete";
        u64 can = HidNpadButton_A | HidNpadButton_X;
        const Inside inside = todo[0].inside;
        const std::string whose = inside == Inside::gba ? "Game Boy Advance" : "DS";
        if (inside != Inside::ctr)
            text = "This is a " + whose + (inside == Inside::dsi ? "i" : "") + " game, in a file of the 3DS's shop. It is taken out of it, decrypted, to a file of its own beside this one (" +
                   megabytes(installed_size(todo[0])) + ")" + (inside == Inside::gba && !k_gb ? std::string(". This program plays those on the Switch, not on a PC yet") : ", and is with the " + whose + " games in the list from then on") + ".\n\nA deletes this file once that is made and checked, to save room. X keeps it.";
        if (inside == Inside::dsi && ds_card_table(folders.card + "/3ds-nx/keys").empty())
            text += "\n\nTo start it, one more file from your own 3DS is needed: boot11.bin (or itcm.mem), from GodMode9's drive M, in the folder 3ds-nx/keys.";
#ifdef HOME_ICONS
        if (inside == Inside::ctr && !home_menu::installed(home_id(id)) && parts & P_GAME)
            help = "B  Back    Y  And an icon in HOME    X  Decrypt and keep    A  Decrypt and delete", can |= HidNpadButton_Y,
            text += "\n\nY does as A and also puts the game's icon in the HOME menu: " + std::string(k_icon_needs);
#endif
        const u64 how = ask_for(s, g.name, text, help, can);
        if (!how) return false;
        const bool keep = how & HidNpadButton_X && !(how & (HidNpadButton_A | HidNpadButton_Y));
        // the encrypted files, deleted when their copies are whole and match
        const auto tidy = [&](bool good) {
            if (keep || !good) return;
            for (const Dump &d : todo)
                if (remove(d.path.c_str())) say(s, g.name, d.path + " can't be deleted.");
                else LOG("[install] deleted %s\n", d.path.c_str());
            look();
        };
        bool checked = true;
        for (size_t k = 0; k < todo.size(); k++) {
            Installed o;
            std::string why;
            const std::string file = todo[k].path.substr(todo[k].path.rfind('/') + 1);
            if (!wait_for(s, g.name, "Installing " + std::to_string(k + 1) + " of " + std::to_string(todo.size()) + ": " + file, true,
                          [&](std::atomic<int> &p, const std::atomic<bool> &stop, std::string &w) {
                              // (beside the original, which is a folder games are looked for in; a USB drive's go to the card)
                              const std::string &from = todo[k].path;
                              const std::string away = inside == Inside::ctr ? folders.installed(id) : folders.card + "/3ds-nx/roms";
                              const std::string to = usb::on_drive(from) || from.rfind('/') == from.npos ? away : from.substr(0, from.rfind('/'));
                              return direct::install(todo[k], lib.keys, g.name, to, counter(p, stop), o, w);
                          }, why)) {
                LOG("[install] %s: %s\n", todo[k].path.c_str(), why.c_str());
                if (why != "stopped") say(s, g.name, "It couldn't be installed: " + why + ".");
                return look(), false;
            }
            LOG("[install] %s -> %s%s\n", todo[k].path.c_str(), o.path.c_str(), o.checked ? "" : " (it didn't match its own hashes)");
            checked &= o.checked;
        }
        if (inside != Inside::ctr) {
            tidy(checked);
            look();
            say(s, g.name, (inside == Inside::gba && !k_gb ? "It is in a file of its own now, a .gba: this program plays those on the Switch, not on a PC yet."
                                                           : "It is with the " + whose + " games in the list now.") + (checked ? "" : " It didn't match its own list of hashes, though: it may be damaged. Its file stays on " THE_CARD "."));
            return false;  // (nothing to start under this name)
        }
        Choice c;
        c.load(folders, id);
        c.save(folders, id);  // (so that everything is looked at again)
        look();
        const Game *now = lib.find(hex16(id));
        Title t;
        std::string why;
        // (only some parts asked for: the game itself may still be encrypted, or a part that is still on)
        if (!checked)
            say(s, g.name, "It is decrypted, but a file didn't match its own list of hashes: it may be damaged, or another program changed it. "
                           "The encrypted files stay on " THE_CARD ".");
        if (now && parts != P_ALL && encrypted_parts(*now)) return tidy(checked), true;
        if (!now || !make_ready(*now, t, why)) return say(s, g.name, "It was decrypted, but it couldn't be prepared: " + why + "."), false;
        tidy(checked);
#ifdef HOME_ICONS
        if (const Game *const ready = lib.find(hex16(id)); ready && how & HidNpadButton_Y) put_at_home(*ready);
#endif
        return true;
    }

    // ready to play. An update or DLC that is on and encrypted, with the game itself readable: decrypted here, or left out, as the player says.
    // False with no reason: the player went back
    bool ready_or_ask(const u64 id, Title &t, std::string &why) {
        for (;;) {
            const Game *g = lib.find(hex16(id));
            if (!g) return why = "the game isn't on " THE_CARD, false;
            if (make_ready(*g, t, why)) return true;
            Choice c;
            c.load(folders, id);
            const int enc = encrypted_parts(*g), in_the_way = (c.update ? enc & P_UPDATE : 0) | (c.dlc ? enc & P_DLC : 0);
            if (enc & P_GAME || !in_the_way) return false;
            const std::string name = g->name, what = in_the_way == (P_UPDATE | P_DLC) ? "update and its DLC are" : in_the_way & P_UPDATE ? "update is" : "DLC is";
            const u64 how = ask_for(s, name, "The game itself can be played, but its " + what + " encrypted.\n\nA makes a decrypted copy on " THE_CARD " (it needs the "
                                    "files from your own 3DS in the keys folder).\n\nX plays without " + (in_the_way == (P_UPDATE | P_DLC) ? "them: they are" : "it: it is") +
                                    " turned off in the game's options (X on the game), where it can be turned on again.",
                                    "B  Back     X  Play without     A  Decrypt", HidNpadButton_A | HidNpadButton_X);
            why.clear();
            if (how & HidNpadButton_A) {
                if (!install_all(id, in_the_way)) return false;
            } else if (how & HidNpadButton_X) {
                if (in_the_way & P_UPDATE) c.update = false;
                if (in_the_way & P_DLC) c.dlc = false;
                c.save(folders, id);
                LOG("[menu] %s: played without its encrypted parts (%d)\n", name.c_str(), in_the_way);
            } else return false;
        }
    }

    void remove_spare(u64 id) {
        const Game *g = lib.find(hex16(id));
        if (!g || g->spare.empty()) return;
        u64 size = 0;
        std::string list;
        for (const Dump &d : g->spare) size += d.size, list += "\n- " + d.path.substr(d.path.find('/'));
        if (!ask(s, g->name, "The game is installed and ready: its encrypted files aren't needed any more. Delete them? (" + megabytes(size) + ")" + list,
                 "B  Keep them     A  Delete them", true))
            return;
        for (const Dump &d : g->spare)
            if (remove(d.path.c_str())) say(s, g->name, d.path + " can't be deleted.");
            else LOG("[install] deleted %s\n", d.path.c_str());
        look();
    }

    // one of several: its place in the list, or -1
    int pick(const std::string &title, const std::string &text, const std::vector<std::string> &list) {
        for (int at = 0;;) {
            constexpr int k_rows = 10;
            const int n = (int)list.size(), top = std::clamp(at - k_rows / 2, 0, std::max(n - k_rows, 0));
            s.show([&](Canvas &c) {
                head(c, title);
                c.text(40, 104, plain_name(text, 74).c_str(), S_DIM);
                for (int k = top; k < n && k < top + k_rows; k++) {
                    const int y = 144 + 44 * (k - top);
                    if (k == at) games_list::List::chosen(c, 30, y, 1220, 42);
                    s.zones.push_back({30, y, 1220, 44, 0, k});
                    c.text(50, y + 13, plain_name(list[k], 74).c_str(), k == at ? S_ROW_TEXT : S_TEXT);
                }
                foot(c, "B  Back     A  Choose");
            });
            u64 down = s.buttons();
            s.tap(at, down);
            if (down & HidNpadButton_B) return -1;
            if (down & HidNpadButton_A) return at;
            if (down & HidNpadButton_AnyDown) at = std::min(at + 1, n - 1);
            if (down & HidNpadButton_AnyUp) at = std::max(at - 1, 0);
        }
    }

#ifdef GB_PICTURES
    // A game on its way to the HOME menu, or whose picture in the list is to be another: what its icon is, and the pictures it can have. The
    // first one is the one proposed
    struct ToHome {
        home_menu::Shortcut cut;
        CoverOf of;                      // what its covers are looked for by
        std::vector<Shot> shots;         // in the order they are shown (Shot::place)
        std::vector<std::string> files;  // the player's others, in 3ds-nx/icons
        std::string begins;              // a Game Boy's, whose file has no icon: the file, to see how it begins
    };
    static ToHome home_of(const Game &g) {
        ToHome h{{home_id(g.id), g.name, home_menu::author(g.icon), hex16(g.id)}, {CoverOf::N3DS, g.product.size() > 6 ? g.product.substr(6, 4) : ""}, {}, {}, {}};
        if (std::vector<u32> px = smdh_icon(g.icon); !px.empty()) h.shots.push_back({"The game's own icon", 48, 48, std::move(px)});
        return own_pictures(h, g.base.empty() ? "" : g.base[0].path), h;
    }
    static ToHome home_of(const NdsGame &g) {
        ToHome h{{home_file_id(g.path), g.name, g.by.empty() ? "Nintendo DS" : g.by, g.path}, {CoverOf::DS, g.code}, {}, {}, {}};
        if (!g.icon.empty()) h.shots.push_back({"The game's own icon", 32, 32, g.icon});
        return own_pictures(h, g.path), h;
    }
    ToHome home_of(const GbGame &g) const {
        static const char *const k_console[] = {"Game Boy", "Game Boy Color", "Game Boy Advance"};
        const size_t digits = g.name.find_first_not_of("0123456789");  // ("11. " before a name: its place in somebody's collection)
        const std::string name = digits && digits != g.name.npos && !g.name.compare(digits, 2, ". ") ? g.name.substr(digits + 2) : g.name;
        ToHome h{{home_file_id(g.path), name, std::string(k_console[g.console]) + (g.version.empty() ? "" : "  " + g.version), g.path},
                 {(CoverOf::Console)g.console, "", 0, stem(g.path)}, pictures_of(folders, g), {}, g.path};
        for (Shot &shot : h.shots) shot.place = Shot::SEEN;
        if (const std::string file = list_covers::file(g.path); !file.empty()) {
            Shot s{"Its picture in the list", 0, 0, {}, false, Shot::COVER};
            std::string why;
            if (picture::read(file, s.w, s.h, s.px, why)) s.pixels = s.w <= 256 && s.h <= 256, h.shots.insert(h.shots.begin(), std::move(s));
        }
        h.shots.push_back(name_card(name, k_console[g.console]));
        return own_pictures(h, g.path), h;
    }
    static std::string stem(const std::string &p) {
        const std::string n = p.substr(p.rfind('/') + 1);
        return n.substr(0, n.rfind('.'));
    }
    // the player's pictures in 3ds-nx/icons: one named as the game or as its file goes before the game's own, the others after
    static void own_pictures(ToHome &h, const std::string &file) {
        if (DIR *const d = opendir(k_icons)) {
            while (const dirent *e = readdir(d))
                if (picture::is_picture(e->d_name)) h.files.push_back(e->d_name);
            closedir(d);
        }
        std::sort(h.files.begin(), h.files.end(), [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
        for (size_t k = h.files.size(); k-- > 0;) {
            const std::string is = stem(h.files[k]);
            if (strcasecmp(is.c_str(), stem(file).c_str()) && strcasecmp(is.c_str(), file_name(h.cut.name).c_str())) continue;
            Shot shot = own_picture(h.files[k]);
            shot.place = Shot::CHOSEN;
            if (!shot.px.empty()) h.shots.insert(h.shots.begin(), std::move(shot)), h.files.erase(h.files.begin() + (long)k), h.begins.clear();
        }
    }
    static Shot own_picture(const std::string &name) {
        Shot s{"3ds-nx/icons/" + name, 0, 0, {}, false, Shot::OWN};
        std::string why;
        if (!picture::read(std::string(k_icons) + "/" + name, s.w, s.h, s.px, why)) return s.what += ": " + why, s.px.clear(), s;
        return s.w > 512 || s.h > 512 ? small_of(s, 512, 512) : s;
    }
    // the game's name, for one with no other picture
    static Shot name_card(const std::string &name, const std::string &console) {
        constexpr int N = k_icon_side;
        std::vector<u32> px((size_t)1280 * 720);
        Canvas c{px.data(), 1280};
        c.rect(0, 0, N, N, S_ROW), c.rect(0, 0, N, 52, S_HI);
        c.text((N - text_w(console)) / 2, 18, console.c_str(), S_INK);
        // (in large letters if they fit: seven across, four lines)
        std::vector<std::string> lines = wrapped(plain_name(name, 90), 7);
        int large = 2;
        if (lines.size() > 4 || std::any_of(lines.begin(), lines.end(), [](const std::string &l) { return l.size() > 3 && !l.compare(l.size() - 3, 3, "..."); }))
            lines = wrapped(plain_name(name, 90), 15), large = 1;
        const int step = 22 * large;
        for (size_t k = 0; k < lines.size(); k++)
            c.text((N - large * text_w(lines[k])) / 2, 156 - step * (int)lines.size() / 2 + step * (int)k, lines[k].c_str(), S_ROW_TEXT, large);
        Shot s{"Its name", N, N, std::vector<u32>((size_t)N * N), true, Shot::NAME};
        for (int y = 0; y < N; y++) std::copy_n(&px[(size_t)y * 1280], N, &s.px[(size_t)y * N]);
        return s;
    }

    // What is looked for while the player already has something to choose from: the covers, if the console is on the net; how a Game Boy's
    // game begins; the player's own pictures
    struct Finder {
        std::mutex m;
        std::vector<Shot> found;                       // not in the list yet
        std::atomic<bool> stop{false}, known{false};   // known: which game it is
        std::atomic<bool> covers{false}, begins{false};  // under way
        std::atomic<int> per_cent{0};
        CoverOf of;
        std::vector<std::thread> threads;

        Finder(const ToHome &h, bool online) : of(h.of) {
            known = h.begins.empty();
            if (!h.files.empty()) begin(1, [this, files = h.files] {
                for (const std::string &f : files)
                    if (!stop) add(own_picture(f));
            });
            if (!h.begins.empty()) {
                begins = true;
                begin(2, [this, path = h.begins] {
                    const GbaOpening o{this, [](void *t, const unsigned *px, int w, int h) { ((Finder *)t)->add({"How the game begins", w, h, {px, px + w * h}, true, Shot::BEGINNING}); },
                                       [](void *t, int per_cent) { return ((Finder *)t)->per_cent = per_cent, !((Finder *)t)->stop; },
                                       [](void *t, const char *code, unsigned crc) { ((Finder *)t)->of.code = code, ((Finder *)t)->of.crc = crc, ((Finder *)t)->known = true; }};
                    gba_opening(path.c_str(), &o);
                    known = true, begins = false;
                });
            }
            if (online) {
                covers = true;
                begin(1, [this] {
                    while (!known && !stop) svcSleepThread(10000000);
                    std::string why;
                    fetch::Https net([this] { return !stop; });
                    const int n = find_covers(of, [&](const std::string &host, const std::string &path, std::string &body, std::string &w) { return net.get(host, path, body, w); },
                                              [this] { return !stop; }, [this](Cover &&c) {
                                                  Shot s{c.what, 0, 0, {}, false, Shot::COVER};
                                                  if (c.what.find("title screen") != c.what.npos) s.pixels = true, s.place = Shot::TITLE;
                                                  if (picture::decode(c.file, s.w, s.h, s.px)) add(std::move(s));
                                              }, why);
                    LOG("[home] %d covers %s\n", n, why.c_str());
                    covers = false;
                });
            }
        }
        void begin(int core, std::function<void()> work) {
            threads.emplace_back([this, core, work = std::move(work)] {
                svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
                try {
                    work();
                } catch (const std::exception &x) {  // (no memory)
                    LOG("[home] %s\n", x.what());
                    known = true;
                }
            });
        }
        void add(Shot &&s) {
            const std::lock_guard l(m);
            found.push_back(std::move(s));
        }
        void end() {
            stop = true;
            for (std::thread &t : threads) t.join();
            threads.clear();
        }
        ~Finder() { end(); }
    };

    static void picture_at(Canvas &c, const Shot &p, int x, int y) {
        for (int j = 0; j < p.h; j++)
            for (int i = 0; i < p.w; i++) {
                const u32 q = p.px[(size_t)j * p.w + i], a = q >> 24;
                u32 &d = c.px[(size_t)(y + j) * c.stride + x + i];
                if (a == 255) d = q;
                else if (a) d = 0xff000000u | ((d & 0xff) * (255 - a) + (q & 0xff) * a) / 255 | ((d >> 8 & 0xff) * (255 - a) + (q >> 8 & 0xff) * a) / 255 << 8 |
                                ((d >> 16 & 0xff) * (255 - a) + (q >> 16 & 0xff) * a) / 255 << 16;
            }
    }
    // Every picture there is of it, the ones being looked for joining as they come. at: the one under the cursor. False: B, or + (leave)
    bool choose_picture(ToHome &h, Finder &f, const char *what_for, int &at, bool &leave) {
        constexpr int k_across = 5, k_down = 3, W = 232, H = 166, GAP = 12, k_x = 36, k_y = 100;
        std::vector<Shot> small;
        int top = 0;
        bool touched = at > 0;
        for (;;) {
            {
                std::vector<Shot> more;
                if (const std::lock_guard l(f.m); true) more.swap(f.found);
                for (Shot &shot : more) {
                    // (the one in the list, which came from there: now it is known what it is)
                    const auto same = std::find_if(h.shots.begin(), h.shots.end(), [&](const Shot &o) { return o.w == shot.w && o.h == shot.h && o.px == shot.px; });
                    if (same != h.shots.end()) {
                        if (same->place == Shot::COVER) same->what = shot.what + ", the one in the list";
                        continue;
                    }
                    size_t k = 0;
                    while (k < h.shots.size() && h.shots[k].place <= shot.place) k++;
                    h.shots.insert(h.shots.begin() + (long)k, std::move(shot));
                    if (k < small.size()) small.insert(small.begin() + (long)k, Shot());
                    if (touched && (int)k <= at) at++;  // (the cursor stays with its picture)
                }
            }
            const int n = (int)h.shots.size();
            small.resize((size_t)n);
            top = std::clamp(top, at / k_across - k_down + 1, at / k_across);
            const int first = top * k_across, end = std::min(n, first + k_across * k_down);
            for (int k = first; k < end; k++)
                if (small[(size_t)k].what.empty()) small[(size_t)k] = small_of(h.shots[(size_t)k], W - 12, H - 12), small[(size_t)k].what = "made";
            s.show([&](Canvas &c) {
                head(c, h.cut.name, what_for);
                for (int k = first; k < end; k++) {
                    const int x = k_x + (k - first) % k_across * (W + GAP), y = k_y + (k - first) / k_across * (H + GAP);
                    if (k == at) ring(c, x, y, W, H, S_ROW);
                    c.round_rect(x, y, W, H, 7, S_ROW);
                    const Shot &p = small[(size_t)k];
                    if (p.px.empty()) c.text(x + W / 2 - 8, y + H / 2 - 8, "?", S_ROW_WARN);
                    else picture_at(c, p, x + (W - p.w) / 2, y + (H - p.h) / 2);
                    s.zones.push_back({x, y, W, H, 0, k});
                }
                games_list::List::bar(c, 1262, k_y, k_down * (H + GAP) - GAP, first, k_across * k_down, (n + k_across - 1) / k_across * k_across);
                std::string going;
                if (f.covers) going = "Looking for its covers...";
                if (f.begins) going = (f.covers ? "Looking for its covers and its title screen " : "Looking for its title screen ") + std::to_string((int)f.per_cent) + " %";
                const Shot &shot = h.shots[(size_t)at];
                c.text(40, 636, plain_name(shot.what, going.empty() ? 74 : 72 - (int)going.size()).c_str(), shot.px.empty() ? S_WARN : S_TEXT);
                if (!going.empty()) c.text(1240 - text_w(going), 636, going.c_str(), S_DIM);
                foot(c, "B  Back     A  Choose");
            });
            u64 down = s.buttons();
            s.tap(at, down);
            if (down || s.tapped >= 0) touched = true;
            if (down & (HidNpadButton_B | HidNpadButton_Plus)) return leave = down & HidNpadButton_Plus, false;
            if (down & HidNpadButton_AnyRight) at = std::min(at + 1, n - 1);
            if (down & HidNpadButton_AnyLeft) at = std::max(at - 1, 0);
            if (down & HidNpadButton_AnyDown) at = at / k_across < (n - 1) / k_across ? std::min(at + k_across, n - 1) : at;
            if (down & HidNpadButton_AnyUp) at = at >= k_across ? at - k_across : at;
            if (down & HidNpadButton_A && !h.shots[(size_t)at].px.empty()) return true;
        }
    }
    // the pictures to choose from, the net's and the game's own joining as they come. use: what is done with the one chosen; false: to choose again
    void with_pictures(ToHome &h, const char *what_for, const std::function<bool(const Shot &)> &use) {
        appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
        bool leave = false;
        {
            int at = 0;
            Finder f(h, theme::chosen().covers && fetch::online());
            s.before_leaving = [&] { f.end(); };
            const bool choice = h.shots.size() > 1 || !f.threads.empty();  // (one alone, and nothing else to come: that one)
            do {
                if (choice && !choose_picture(h, f, what_for, at, leave)) break;
            } while (!use(h.shots[(size_t)at]) && choice);
            s.before_leaving = {};
        }
        appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
        if (leave) s.leave();
    }
    void change_picture(const GbGame &g) {
        ToHome h = home_of(g);
        with_pictures(h, "Its picture in the list", [&](const Shot &shot) {
            const bool good = list_covers::keep(g.path, shot.w > 640 || shot.h > 640 ? small_of(shot, 640, 640) : shot);
            if (!good) say(s, g.name, "The picture can't be written to " THE_CARD ".");
            return good;
        });
        show();  // (all of them are read again)
    }
#endif
    // words from the console's own keyboard. False: B, and `text` is as it was
    bool typed(const char *what, std::string &text, u32 most, bool may_be_empty = false) {
        SwkbdConfig kbd;
        char out[0x200] = {};
        Result r = swkbdCreate(&kbd, 0);
        if (R_SUCCEEDED(r)) {
            swkbdConfigMakePresetDefault(&kbd);
            swkbdConfigSetReturnButtonFlag(&kbd, 0);
            swkbdConfigSetHeaderText(&kbd, what);
            swkbdConfigSetInitialText(&kbd, text.c_str());
            swkbdConfigSetStringLenMin(&kbd, may_be_empty ? 0 : 1), swkbdConfigSetStringLenMax(&kbd, most);
            r = swkbdShow(&kbd, out, sizeof out);
            swkbdClose(&kbd);
        }
        LOG("[menu] the keyboard: %x\n", r);
        padUpdate(&s.pad);
        std::string to = out;
        for (char &c : to)
            if ((unsigned char)c < ' ') c = ' ';
        to.erase(0, std::min(to.find_first_not_of(' '), to.size()));
        while (!to.empty() && to.back() == ' ') to.pop_back();
        if (R_FAILED(r) || (to.empty() && !may_be_empty)) return false;
        return text = to, true;
    }
    // a new folder of the player's, its name in `name`. False: none was made
    bool new_folder(std::string &name) {
        if (!typed("The folder's name", name, 40) || (name = games_list::Folders::clean(name)).empty()) return false;
        mine.make(name);
        return keep_folders();
    }
    bool keep_folders() {
        const bool good = mine.save();
        if (!good) say(s, "Folders", "They can't be written to " THE_CARD ".");
        show();
        return good;
    }
    void choose_folder(const std::string &game, const std::string &name) {
        const std::string in = mine.of(game);
        std::vector<std::string> v = {in.empty() ? "In none (as it is now)" : "In none: in the list itself", "A new folder"};
        for (const games_list::Folder &f : mine.all) v.push_back(f.name + (f.name == in ? " (it is in this one)" : ""));
        const int k = pick(name, "Which of your folders goes it in?", v);
        std::string to = k > 1 ? mine.all[(size_t)k - 2].name : "";
        if (k < 0 || (k == 1 && !new_folder(to))) return;
        mine.put(game, to), keep_folders();
    }
    void folder_options(size_t f) {
        const std::string was = mine.all[f].name;
        const int k = pick(was, "Its games stay on " THE_CARD " whatever is done here.", {"Open it", "Change its name", "Take the folder away: its games go back to the list"});
        if (k == 0) inside = was, fill();
        if (k == 1) {
            std::string name = was;
            if (!typed("The folder's name", name, 40) || (name = games_list::Folders::clean(name)).empty() || name == was) return;
            if (const int other = mine.find(name); other >= 0 && other != (int)f) return say(s, was, "There is one with that name already.");
            mine.call((int)f, name), keep_folders();
        }
        if (k == 2) mine.drop((int)f), keep_folders();
    }
#ifdef HOME_ICONS
    void change_name(std::string &name) { typed("Its name in the HOME menu", name, 100); }
    // How it will be there: its picture whole or filling the icon, and its name. Empty: B
    std::vector<u32> confirm_icon(ToHome &h, const Shot &shot) {
        const auto lines = wrapped("The icon starts this same Toronja Loader with the game: neither can be moved or deleted. I" + std::string(k_icon_needs + 1) +
                                   "\n\nYour own pictures can be chosen too: PNG, JPEG or BMP files in 3ds-nx/icons.", 74);
        const bool square = shot.icon() || std::max(shot.w, shot.h) * 100 <= std::min(shot.w, shot.h) * 103;
        bool fill = false;
        std::vector<u32> icon = icon_of(shot, fill);
        for (;;) {
            s.show([&](Canvas &c) {
                head(c, "Install it in the HOME menu?");
                constexpr int N = k_icon_side, x = 48, y = 116;
                c.rect(x - 2, y - 2, N + 4, N + 4, S_LINE);
                for (int j = 0; j < N; j++) std::copy_n(&icon[(size_t)j * N], N, &c.px[(size_t)(y + j) * c.stride + x]);
                std::vector<std::string> name = wrapped(plain_name(h.cut.name, 100), 28);
                if (name.size() > 4) name.resize(4);
                int down = y + 10;
                for (const std::string &l : name) c.text(340, down, l.c_str(), S_TEXT, 2), down += 42;
                c.text(340, down + 8, plain_name(h.cut.author, 56).c_str(), S_DIM);
                c.text(340, y + N - 18, plain_name(shot.what, 56).c_str(), S_DIM);
                for (size_t k = 0; k < lines.size() && k < 9; k++) c.text(40, 410 + 26 * (int)k, lines[k].c_str(), S_DIM);
                foot(c, std::string("B  Back     X  Change the name") + (square ? "" : fill ? "     Y  All of the picture" : "     Y  Fill the icon") + "     A  Install");
            });
            const u64 down = s.buttons();
            if (down & HidNpadButton_B) return {};
            if (down & HidNpadButton_X) change_name(h.cut.name);
            else if (down & HidNpadButton_Y && !square) fill = !fill, icon = icon_of(shot, fill);
            else if (down & HidNpadButton_A) return icon;
        }
    }
    void put_at_home(const home_menu::Shortcut &cut, const std::vector<u32> &icon) {
        std::string why;
        if (wait_for(s, cut.name, "Installing it in the HOME menu...", false,
                     [&](std::atomic<int> &, const std::atomic<bool> &, std::string &w) { return home_menu::install(cut, icon, w); }, why))
            say(s, cut.name, "Done: its icon is in the HOME menu.");
        else say(s, cut.name, "Its icon couldn't be installed in the HOME menu: " + why + ".");
    }
    void put_at_home(const Game &g) {  // with the picture there is, not asked about
        const ToHome h = home_of(g);
        put_at_home(h.cut, icon_of(h.shots.empty() ? name_card(g.name, "Nintendo 3DS") : h.shots[0], false));
    }
    // ready: what is to be done before it is installed; false (said already) if it can't be
    void to_home(ToHome h, bool &there, const std::function<bool()> &ready = {}) {
        std::string why;
        if (there) {
            if (!ask(s, h.cut.name, "Take its icon out of the HOME menu? The game, its saves and its settings stay on " THE_CARD ".", "B  Back     A  Take it out", true)) return;
            if (!home_menu::remove(h.cut.id, why)) say(s, h.cut.name, "It couldn't be taken out: " + why + ".");
        } else {
            std::vector<u32> icon;
            if (h.shots.empty()) h.shots.push_back(name_card(h.cut.name, h.of.console == CoverOf::DS ? "Nintendo DS" : "Nintendo 3DS"));
            with_pictures(h, "Its icon in the HOME menu", [&](const Shot &shot) { return icon = confirm_icon(h, shot), !icon.empty(); });
            if (icon.empty() || (ready && !ready())) return;
            put_at_home(h.cut, icon);
        }
        there = home_menu::installed(h.cut.id);
    }
#endif
    // a DS's or a Game Boy's game (gb): there is nothing to choose of how it plays before it starts. home: what goes to HOME. True: to start it
    template <class Home>
    bool file_options(const std::string &name, const std::string &about, const std::string &file, [[maybe_unused]] const Home &home, [[maybe_unused]] const GbGame *gb = nullptr) {
        enum { START, HOME, PICTURE, IN };
        const auto lines = wrapped(about, 74);
#ifdef HOME_ICONS
        const u64 id = home_file_id(home().cut.game);
        bool at_home = home_menu::installed(id);
#endif
        for (int at = 0;;) {
            std::vector<std::pair<int, const char *>> rows = {{START, "Start the game"}};
#ifdef HOME_ICONS
            rows.push_back({HOME, at_home ? "Take it out of the HOME menu" : "Install it in the HOME menu"});
#endif
#ifdef GB_PICTURES
            if (gb) rows.push_back({PICTURE, "Change its picture in the list"});
#endif
            rows.push_back({IN, "Put it in a folder of the list"});
            const int n = (int)rows.size();
            s.show([&](Canvas &c) {
                head(c, name);
                for (int k = 0; k < n; k++) {
                    const int y = 100 + 44 * k;
                    if (k == at) games_list::List::chosen(c, 30, y, 1220, 42);
                    s.zones.push_back({30, y, 1220, 44, 0, k});
                    c.text(50, y + 13, rows[(size_t)k].second, k == at ? S_ROW_TEXT : S_TEXT);
                }
                for (size_t k = 0; k < lines.size() && k < 14; k++) c.text(40, 132 + 44 * n + 28 * (int)k, lines[k].c_str(), S_DIM);
                foot(c, "B  Back     A  Choose");
            });
            u64 down = s.buttons();
            s.tap(at, down);
            if (down & HidNpadButton_B) return false;
            if (down & HidNpadButton_Plus) s.leave();
            if (down & HidNpadButton_AnyDown) at = (at + 1) % n;
            if (down & HidNpadButton_AnyUp) at = (at + n - 1) % n;
            if (!(down & HidNpadButton_A)) continue;
            if (rows[(size_t)at].first == START) return true;
            if (rows[(size_t)at].first == IN) return choose_folder(file, name), false;  // (to the list, where it is seen)
#ifdef GB_PICTURES
            if (rows[(size_t)at].first == PICTURE) return change_picture(*gb), false;
#endif
#ifdef HOME_ICONS
            to_home(home(), at_home);
#endif
        }
    }

    // what it plays with. True: to start it
    bool options(u64 id) {
        enum What { PLAY, UPDATE, DLC, MOD, INSTALL, SPARE, HOME, WIDE, IN };  // (INSTALL: the parts in the row's "mod")
        struct Row {
            What what;
            std::string text, value;
            size_t mod = 0;
            bool lit = true;
        };
        std::vector<Mod> mods = list_mods(folders.mods(id), id);
#ifdef HOME_ICONS
        bool at_home = home_menu::installed(home_id(id));
#endif
        for (int at = 0;;) {
            const Game *g = lib.find(hex16(id));
            if (!g) return false;
            Choice chosen;
            chosen.load(folders, id);
            std::vector<Row> rows;
            if (!g->encrypted()) rows.push_back({PLAY, "Start the game", ""});
            // what is encrypted, part by part: each can be decrypted alone, or all at once
            const int enc = encrypted_parts(*g);
            if (enc & (enc - 1)) rows.push_back({INSTALL, "Decrypt everything that is encrypted (a copy on " THE_CARD ")", "", (size_t)enc});
            if (enc & P_GAME) rows.push_back({INSTALL, enc == P_GAME ? "Decrypt the game (a copy on " THE_CARD ")" : "Decrypt only the game", "encrypted", P_GAME});
            if (enc & P_UPDATE) rows.push_back({INSTALL, enc == P_UPDATE ? "Decrypt its update (a copy on " THE_CARD ")" : "Decrypt only its update", "encrypted", P_UPDATE});
            if (enc & P_DLC) rows.push_back({INSTALL, enc == P_DLC ? "Decrypt its DLC (a copy on " THE_CARD ")" : "Decrypt only its DLC", "encrypted", P_DLC});
            if (!g->updates.empty())
                rows.push_back({UPDATE, "Update " + version_name(g->updates[0].version) + (enc & P_UPDATE ? " (encrypted)" : ""), chosen.update ? "On" : "Off"});
            if (!g->dlc.empty()) rows.push_back({DLC, std::string("DLC") + (enc & P_DLC ? " (encrypted)" : ""), chosen.dlc ? "On" : "Off"});
            if (wide_known(id)) rows.push_back({WIDE, "16:9 for the top screen (a patch: it can show glitches at the sides)", chosen.wide ? "On" : "Off"});
            for (size_t k = 0; k < mods.size(); k++) {
                const bool on = std::find(chosen.mods.begin(), chosen.mods.end(), mods[k].name) != chosen.mods.end();
                rows.push_back({MOD, "Mod: " + mods[k].name + " (" + mods[k].kinds() + ")", on ? "On" : "Off", k, mods[k].problem.empty()});
            }
            const std::string in = mine.of(hex16(id));
            rows.push_back({IN, "Its folder in the list", in.empty() ? "None" : plain_name(in, 24)});
            if (!g->spare.empty()) rows.push_back({SPARE, "Delete its encrypted files", ""});
#ifdef HOME_ICONS
            if (!g->encrypted()) rows.push_back({HOME, at_home ? "Take it out of the HOME menu" : "Install it in the HOME menu", ""});
#endif
            at = std::clamp(at, 0, (int)rows.size() - 1);
            constexpr int k_rows = 11;
            const int top = std::clamp(at - k_rows / 2, 0, std::max((int)rows.size() - k_rows, 0));
            s.show([&](Canvas &c) {
                head(c, g->name, hex16(id));
                for (int k = top; k < (int)rows.size() && k < top + k_rows; k++) {
                    const int y = 100 + 44 * (k - top);
                    const bool here = k == at;
                    if (here) games_list::List::chosen(c, 30, y, 1220, 42);
                    s.zones.push_back({30, y, 1220, 44, 0, k});
                    c.text(50, y + 13, plain_name(rows[k].text, 66).c_str(), !rows[k].lit ? (here ? S_ROW_DIM : S_DIM) : here ? S_ROW_TEXT : S_TEXT);
                    c.text(1230 - text_w(rows[k].value), y + 13, rows[k].value.c_str(), here ? S_ROW_VALUE : S_VALUE);
                }
                if (mods.empty()) c.text(40, 620, plain_name("Mods: " + folders.mods(id).substr(5) + "/<name>/ or <name>.zip", 74).c_str(), S_DIM);
                foot(c, "B  Back     A  Choose");
            });
            u64 down = s.buttons();
            s.tap(at, down);
            if (down & HidNpadButton_B) return false;
            if (down & HidNpadButton_Plus) s.leave();
            if (down & HidNpadButton_AnyDown) at++;
            if (down & HidNpadButton_AnyUp) at--;
            if (!(down & HidNpadButton_A)) continue;
            const Row r = rows[std::clamp(at, 0, (int)rows.size() - 1)];
            const std::string name = g->name;
            if (r.what == PLAY) return true;
            if (r.what == INSTALL) install_all(id, (int)r.mod);
            if (r.what == SPARE) remove_spare(id);
            if (r.what == IN) choose_folder(hex16(id), name);
#ifdef HOME_ICONS
            if (r.what == HOME)
                to_home(home_of(*g), at_home, [&] {
                    std::string why;
                    Title t;
                    return make_ready(*g, t, why) || (say(s, name, "It can't be played: " + why + "."), false);
                });
#endif
            if (r.what == UPDATE) chosen.update = !chosen.update, chosen.save(folders, id);
            if (r.what == DLC) chosen.dlc = !chosen.dlc, chosen.save(folders, id);
            if (r.what == WIDE) chosen.wide = !chosen.wide, chosen.save(folders, id);
            if (r.what != MOD) continue;
            Mod &m = mods[r.mod];
            std::string why;
            if (m.zip) {
                if (!wait_for(s, name, "Unpacking " + m.name + "...", true,
                              [&](std::atomic<int> &p, const std::atomic<bool> &stop, std::string &w) { return unpack(m, counter(p, stop), w); }, why)) {
                    if (why != "stopped") say(s, name, m.name + " couldn't be unpacked: " + why + ".");
                    continue;
                }
                look_at(m, id);
            }
            if (!m.problem.empty()) {
                say(s, name, m.name + " can't be used: " + m.problem + ".");
                continue;
            }
            const auto it = std::find(chosen.mods.begin(), chosen.mods.end(), m.name);
            if (it == chosen.mods.end() && m.to_choose()) {
                const int v = pick(name, "This mod has several versions. Which one?", m.variants);
                if (v < 0) continue;
                chosen.variants[m.name] = m.variants[v];
            }
            if (it != chosen.mods.end()) chosen.mods.erase(it);
            else chosen.mods.push_back(m.name);
            chosen.save(folders, id);
        }
    }

    // The list's top: what is being looked at (all, a folder, a search), and the consoles, the one chosen filled in
    struct Tab { int x, w; };
    static constexpr int k_tabs = k_gb ? 4 : 3, k_tab_y = 26, k_tab_h = 40;
    static constexpr const char *k_tab_name[4] = {"All", "3DS", "DS", "Game Boy"};
    static Tab tab(int i) {
        int x = 560;
        for (int k = 0; k < i; k++) x += text_w(k_tab_name[k]) + 40;
        return {x, text_w(k_tab_name[i]) + 34};
    }
    void top(Canvas &c, int at) {
        std::string small = k_desktop ? "Experimental version" : "", name = "Toronja Loader";
        if (!sought.empty()) small = "Search, in all your folders", name = "\"" + sought + "\"";
        else if (!inside.empty()) small = "Folder", name = inside;
        const bool large = plain_name(name, 99).size() <= 14;
        if (!small.empty()) c.text(40, 6, small.c_str(), S_PICK);
        c.text(40, large ? 32 : 42, plain_name(name, large ? 14 : 28).c_str(), S_TEXT, large ? 2 : 1);
        const Tab last = tab(k_tabs - 1);
        c.text(tab(0).x - 44, k_tab_y + 12, k_desktop ? " 1" : "ZL", S_PICK), c.text(last.x + last.w + 12, k_tab_y + 12, k_desktop ? "2" : "ZR", S_PICK);
        for (int i = 0; i < k_tabs; i++) {
            const Tab b = tab(i);
            const bool here = i == theme::chosen().only;
            c.round_rect(b.x, k_tab_y, b.w, k_tab_h, 12, here ? S_HI : S_ROW);
            c.text(b.x + 17, k_tab_y + 12, k_tab_name[i], here ? S_INK : S_ROW_TEXT);
        }
        const std::string where = rows.empty() ? "" : std::to_string(at + 1) + "/" + std::to_string(rows.size());
        c.text(1240 - text_w(where), 38, where.c_str(), S_DIM);
        c.rect(30, 84, 1220, 1, S_LINE);
    }

    // until a game is ready to start: a 3DS's in t, or another console's file returned
    std::string choose(Title &t) {
        if (theme::chosen().only >= k_tabs) theme::chosen().only = 0;
        look();
        struct statvfs v = {};
        const u64 room = statvfs(CARD "/", &v) ? ~0ull : (u64)v.f_bavail * v.f_frsize;
        if (room < 64u << 20)
            say(s, k_desktop ? "The disk is full" : "The card is full", "There is " + megabytes(room) + " free on " THE_CARD ". Games can't save or keep their files like this, and may stop or run badly.\n\nMake some room on it first.");
        int at = 0;
        std::string last;  // (a title id, or another console's file)
        if (FILE *f = fopen(CARD "/3ds-nx/last.txt", "r")) {
            char b[512] = {};
            if (fgets(b, sizeof b, f)) last = b;
            while (!last.empty() && (u8)last.back() < ' ') last.pop_back();
            fclose(f);
        }
        std::string held = last;  // what the cursor is on: it stays there whatever changes in the list
        for (unsigned seen = fills - 1;;) {
            if (seen != fills) {
                seen = fills;
                if (const int p = place(held); p >= 0) at = p;
            }
            const int n = (int)rows.size();
            at = std::clamp(at, 0, std::max(n - 1, 0));
            held = n ? key_of(rows[(size_t)at]) : held;
            const Console what = n ? rows[(size_t)at].console : CTR;
            const int k_rows = usb_why.empty() && no_system.empty() ? 8 : 7;
            int &view = theme::chosen().view;
            view = std::clamp(view, 0, games_list::VIEWS - 1);
            s.show([&](Canvas &c) {
                top(c, at);
                if (!n && !every.empty()) {
                    const int only = theme::chosen().only;
                    const std::string of = only ? std::string(k_tab_name[only]) + " games" : "games";
                    c.text(40, 120, plain_name(!sought.empty() ? "No " + of + " with \"" + sought + "\" in their name." : !inside.empty() ? "No " + of + " in this folder." : "There are no " + of + ".", 74).c_str(), S_TEXT);
                    int y = 156;
                    if (sought.empty() && !inside.empty()) c.text(40, y, "X  on a game, in the list, puts it in a folder.", S_DIM), y += 28;
                    if (only) c.text(40, y, k_desktop ? "1 and 2  change the console." : "ZL and ZR  change the console.", S_DIM), y += 28;
                    if (!sought.empty() || !inside.empty()) c.text(40, y, "B  goes back to the list.", S_DIM);
                } else if (!n) {
                    int y = 120;
                    for (const std::string &l : wrapped(k_desktop ? "No games were found.\n\nPress  -  and choose the folder where yours are: .3ds, .cci, .cxi or .cia files, and .nds for the DS's. Updates and DLC go there too, as "
                                                                    ".cia.\n\nThe folder 3ds-nx/roms, beside this program, is looked in too." :
                                                        "No games were found.\n\nPut them in the card's 3ds-nx/roms folder: .3ds, .cci, .cxi or .cia files, .nds for the DS's, and .gba, "
                                                        ".gbc and .gb. (Or in roms/3ds, roms/nds, roms/gba, roms/gbc and roms/gb.) Updates and DLC go there too, as .cia.\n\nWith  -  you can go through the card's folders and a USB drive's to find them.", 74))
                        c.text(40, y, l.c_str(), S_TEXT), y += 28;
                }
                if (!usb_why.empty()) c.text(40, 636, plain_name("USB drive: " + usb_why, 74).c_str(), S_WARN);
                else if (!no_system.empty()) c.text(40, 636, plain_name("No " + no_system + " of your 3DS" + (k_desktop ? "" : " on the card") + ": games get an open stand-in", 74).c_str(), S_DIM);
                list.draw(c, view, at, k_rows, usb_why.empty() && no_system.empty() ? 648 : 626, s.zones);
                foot(c, (inside.empty() && sought.empty() ? "" : "B  Back     ") + std::string("+  Leave     -  Files     ") + k_search_key + "  Search     " + (n ? std::string(k_view_key) + "  View     " : "") +
                            "Y  Settings" + (!n ? "" : what == NO_GAME ? "     A  Start" : what == FOLDER ? "     X  Options     A  Open" : "     X  Options     A  Start"));
            });
#ifdef GB_PICTURES
            show_covers(at);
            s.before_leaving = [this] { covers.end(); };
#endif
            u64 down = s.buttons();
#ifdef GB_PICTURES
            // (whatever comes after the list has the card and the net for itself)
            if (down & (HidNpadButton_Plus | HidNpadButton_Minus | HidNpadButton_Y | HidNpadButton_X | HidNpadButton_A | HidNpadButton_StickL) || s.tapped == at) covers.end();
            s.before_leaving = {};
#endif
            if (down & HidNpadButton_Plus) s.leave();
            // which console's
            int &only = theme::chosen().only;
            const int only_was = only;
            if (down & (HidNpadButton_ZL | HidNpadButton_ZR)) only = (only + (down & HidNpadButton_ZR ? 1 : k_tabs - 1)) % k_tabs;
            for (int i = 0; i < k_tabs && s.tap_x >= 0; i++)
                if (const Tab b = tab(i); s.tap_x >= b.x && s.tap_x < b.x + b.w && s.tap_y < 84) only = i;
            if (only != only_was) {
                theme::save(), at = 0, fill();
                continue;
            }
            if (down & HidNpadButton_StickL) {
                if (typed("Search: part of the name", sought, 40, true)) at = 0, held.clear(), fill();
                continue;
            }
            if (down & HidNpadButton_B && !(sought.empty() && inside.empty())) {  // (out of the search, then out of the folder)
                if (sought.empty()) held = "[" + inside, inside.clear();
                sought.clear(), fill();
                continue;
            }
            if (down & HidNpadButton_StickR) view = (view + 1) % games_list::VIEWS, theme::save();
            s.tap(at, down);
            const int dx = (down & HidNpadButton_AnyRight ? 1 : 0) - (down & HidNpadButton_AnyLeft ? 1 : 0), dy = (down & HidNpadButton_AnyDown ? 1 : 0) - (down & HidNpadButton_AnyUp ? 1 : 0);
            if (dx || dy) at = games_list::List::move(view, at, n, dx, dy, s.pressed & (HidNpadButton_AnyUp | HidNpadButton_AnyDown | HidNpadButton_AnyLeft | HidNpadButton_AnyRight));
            if (down & HidNpadButton_L) at -= games_list::List::page(view, k_rows);
            if (down & HidNpadButton_R) at += games_list::List::page(view, k_rows);
            if (down & HidNpadButton_Y) {
                const int asked_for = settings();
                if (asked_for == 1) look();
                if (std::string name; asked_for == 3 && new_folder(name)) held = "[" + name, fill();
                if (asked_for != 2) continue;
                down = HidNpadButton_Minus;  // (its folders)
            }
            u64 id = 0;
            const auto start_file = [](const std::string &path) {
                const std::string line = path + "\n";
                write_file(CARD "/3ds-nx/last.txt", line.data(), line.size());
                return path;
            };
#ifdef TORONJA_DESKTOP
            if (down & HidNpadButton_Minus) {
                if (std::string d; desktop::ask_folder(d)) folders.add_source(d), look();
                continue;
            }
#endif
            if (down & HidNpadButton_Minus) {
                const std::string file = browse();
                if (file.empty()) {
                    look();
                    continue;
                }
                folders.add_source(file.substr(0, file.rfind('/')));
                if (is_nds(file) || (k_gb && is_gb(file))) return start_file(file);
                look();
                const Game *const there = lib.find(file);
                if (!there) {
                    const auto bad = std::find_if(lib.bad.begin(), lib.bad.end(), [&](const auto &b) { return !strcasecmp(b.first.c_str(), file.c_str()); });
                    say(s, file.substr(file.rfind('/') + 1), bad != lib.bad.end() ? "It can't be used: " + bad->second + "." :
                        "This is a game's update or its DLC: it is used with the game when the game is in the list, which looks in this folder too now.");
                    continue;
                }
                id = there->id, held = hex16(id);
            } else {
                if (!n || !(down & (HidNpadButton_A | HidNpadButton_X))) continue;
                at = std::clamp(at, 0, n - 1), held = key_of(rows[at]);
                if (rows[at].console == NO_GAME) {
                    if (down & HidNpadButton_A) return k_no_cartridge;
                    continue;
                }
                if (rows[at].console == FOLDER) {
                    if (down & HidNpadButton_X) folder_options(rows[at].k);
                    else inside = mine.all[rows[at].k].name, fill();
                    if (!inside.empty()) held.clear(), at = 0;
                    continue;
                }
                if (rows[at].console != CTR && !(down & HidNpadButton_X)) return start_file(file_of(rows[at]));
                if (rows[at].console == GB) {
                    const GbGame &g = gbs[rows[at].k];
                    const std::string about = g.path.substr(g.path.find('/')) + "\n\nA Game Boy's game has nothing to choose before it starts. Its options (the picture's size and filter, "
                                   "saved states, the buttons, the link cable) are in the menu inside the game: press + and - together.\n\nIts save is in 3ds-nx/saves/" +
                                       (g.console == GbGame::GBA ? "gba" : "gb") + ", a .sav file as other programs have it.";
                    const std::string file = g.path;  // (the list may be read again)
                    if (file_options(g.name, about, file, [&] {
#ifdef GB_PICTURES
                            return home_of(g);
#endif
                        }, &g)) return start_file(file);
                    continue;
                }
                if (rows[at].console == DS) {
                    const NdsGame &g = nds[rows[at].k];
                    const std::string about = (k_desktop ? g.path : g.path.substr(g.path.find('/'))) + "\n\nA DS game has nothing to choose before it starts. Its options (the screens' layout, the 3D's "
                                   "resolution, what is shown) are in the menu inside the game: press " + (k_desktop ? "Escape" : "+ and - together") + ".\n\nIts save is 3ds-nx/saves/ds/<the "
                                   "file's name>.sav, as a flash card's.";
                    const std::string file = g.path;
                    if (file_options(g.name, about, file, [&] {
#ifdef GB_PICTURES
                            return home_of(g);
#endif
                        })) return start_file(file);
                    continue;
                }
                id = lib.games[rows[at].k].id;
            }
            const Game *const chosen = lib.find(hex16(id));
            if (!chosen) continue;
            const Game &here = *chosen;
            if (!here.problem.empty()) {
                no_keys(here.name, here.problem);
                continue;
            }
            if (!(down & HidNpadButton_X) && here.encrypted() && !install_all(id)) continue;
            if (down & HidNpadButton_X && !options(id)) continue;
            const Game *g = lib.find(hex16(id));
            if (!g) continue;
            const std::string name = g->name;
            std::string why;
            if (ready_or_ask(id, t, why)) {
                const std::string line = hex16(id) + "\n";
                write_file(CARD "/3ds-nx/last.txt", line.data(), line.size());
                return "";
            }
            if (why.empty()) continue;
            LOG("[menu] %s: %s\n", name.c_str(), why.c_str());
            say(s, name, "It can't be played: " + why + ".");
        }
    }
};

}  // namespace

std::string choose(Title &t) {
    theme::load();
    Menu m;
    return m.choose(t);
}
bool usb_ready(std::string &why) {
    theme::load();
    Menu m;
    return m.usb_there(why);
}

bool open(const std::string &what, const Asked &asked, Title &t, std::string &why) {
    theme::load();
    const Folders f;
    if (usb::on_drive(what)) {
        Menu m;
        if (!m.usb_there(why)) return why = "the USB drive can't be read: " + why, false;
    }
    u64 id = what.size() == 16 && what.find_first_not_of("0123456789abcdefABCDEF") == what.npos ? strtoull(what.c_str(), nullptr, 16) : 0;
    if (!id) {
        // a file: the title id in it. Its folder stays among the ones looked in, for its update and for the next time
        Keys keys;
        keys.load(f.keys());
        Dump d;
        std::string bad;
        d.open(what, &keys, bad);
        if (d.kind == Kind::game) id = d.title_id;
        f.add_source(what.substr(0, what.rfind('/')));
    }
    bool same = !asked.options;
    if (id && (asked.update >= 0 || asked.dlc >= 0 || asked.wide >= 0)) {
        Choice c;
        c.load(f, id);
        const bool update = asked.update < 0 ? c.update : asked.update, dlc = asked.dlc < 0 ? c.dlc : asked.dlc;
        const bool wide = asked.wide < 0 ? c.wide : asked.wide;
        if (update != c.update || dlc != c.dlc || wide != c.wide) c.update = update, c.dlc = dlc, c.wide = wide, c.save(f, id), same = false;
    }
    // (nothing changed since the last time: no look at the card's games)
    std::string old;
    if (id && same && f.same_files(id) && direct::ready(id, f, t) && game_module::usable(t.dir, old)) return true;
    Menu m;
    m.asked = true;
    m.look();
    const Game *g = m.lib.find(id ? hex16(id) : what);
    if (!g) return why = "the game isn't on " THE_CARD ", or its file can't be read", false;
    const u64 found = g->id;
    if (!g->problem.empty()) m.no_keys(g->name, g->problem), m.s.leave();
    if (asked.options ? !m.options(found) : g->encrypted() && !m.install_all(found)) m.s.leave();
    if (!m.lib.find(hex16(found))) return why = "the game isn't on " THE_CARD, false;
    if (m.ready_or_ask(found, t, why)) return true;
    if (why.empty()) m.s.leave();  // (the player went back)
    return false;
}

}  // namespace games_menu
#endif
