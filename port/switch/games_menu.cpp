#ifdef RECOMP_UNIVERSAL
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
#include <thread>

#include "../direct/install.h"
#include "../direct/nds.h"
#include "../direct/system_files.h"
#include "../direct/wide.h"
#include "game_module.h"
#include "home_switch.h"
#include "prepare_game.h"
#include "rt.h"
#include "ui_switch.h"
#include "usb_switch.h"

extern "C" u32 __nx_applet_exit_mode;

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
    Screen() {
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
        c.rect(0, 0, 1280, 720, S_BG);
        draw(c);
        framebufferEnd(&fb);
    }
    u64 buttons() {  // the ones just pressed; up and down again and again while held. Leaves the program if the console asks
        if (!appletMainLoop()) leave();
        padUpdate(&pad);
        pressed = padGetButtonsDown(&pad);
        constexpr u64 moves = HidNpadButton_AnyUp | HidNpadButton_AnyDown;
        const u64 held = padGetButtons(&pad) & moves, now = armTicksToNs(armGetSystemTick()) / 1000000;
        if (!held || pressed & moves) held_since = now, repeat = 400;
        else if (now - held_since > repeat) return repeat += 70, pressed | held;
        return pressed;
    }
    [[noreturn]] void leave() {
        framebufferClose(&fb);
        __nx_applet_exit_mode = 0;  // (back to the Homebrew menu)
#ifndef __SWITCH2__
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
void foot(Canvas &c, const char *help) {
    c.rect(30, 660, 1220, 1, S_LINE);
    c.text(1240 - text_w(help), 682, help, S_TEXT);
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
            foot(c, help);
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
            if (stops) foot(c, "B  Stop");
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

void draw_icon(Canvas &c, int x, int y, const Bytes &smdh) {  // 48x48: tiles of 8x8, RGB565 in Morton order
    if (smdh.size() < 0x24C0 + 48 * 48 * 2) return c.round_rect(x, y, 48, 48, 6, S_LINE);
    const u8 *p = &smdh[0x24C0];
    for (int t = 0; t < 36; t++)
        for (int k = 0; k < 64; k++, p += 2) {
            const int i = (k & 1) | (k >> 1 & 2) | (k >> 2 & 4), j = (k >> 1 & 1) | (k >> 2 & 2) | (k >> 3 & 4);
            const u32 v = p[0] | p[1] << 8, r = (v >> 11) * 255 / 31, g = (v >> 5 & 63) * 255 / 63, b = (v & 31) * 255 / 31;
            c.px[(size_t)(y + t / 6 * 8 + j) * c.stride + x + t % 6 * 8 + i] = 0xFF000000u | r | g << 8 | b << 16;
        }
}

// a DS game's, 32x32, in the same 48x48 (each pixel one and a half: the two beside it mixed)
void draw_nds_icon(Canvas &c, int x, int y, const std::vector<u32> &icon) {
    c.round_rect(x, y, 48, 48, 6, S_LINE);
    if (icon.size() != 32 * 32) return;
    for (int j = 0; j < 48; j++)
        for (int i = 0; i < 48; i++) {
            u32 sum[4] = {};
            for (int k = 0; k < 4; k++) {
                const u32 p = icon[((j * 2 + (k >> 1)) / 3) * 32 + (i * 2 + (k & 1)) / 3];
                if (p >> 24) sum[0] += p & 0xFF, sum[1] += p >> 8 & 0xFF, sum[2] += p >> 16 & 0xFF, sum[3]++;
            }
            if (sum[3] > 1) c.px[(size_t)(y + j) * c.stride + x + i] = 0xFF000000u | sum[2] / sum[3] << 16 | sum[1] / sum[3] << 8 | sum[0] / sum[3];
        }
}

#ifndef __SWITCH2__
constexpr const char *k_icon_needs = "it needs signature patches in the console's custom firmware, and reads the console's own keys from switch/prod.keys "
                                     "(Lockpick_RCM makes that file) only to encrypt the icon's files.";
#endif

// a folder's folders and games, for the player to go through
struct Listed {
    std::string name;
    bool dir;
    u64 size;
};
bool game_file(const std::string &n) {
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
        const bool known = e->d_type == DT_DIR || (e->d_type == DT_REG && !game_file(n));
        if (!known && stat((path + "/" + n).c_str(), &st)) continue;
        const bool dir = known ? e->d_type == DT_DIR : S_ISDIR(st.st_mode);
        if (dir || game_file(n)) v.push_back({n, dir, dir ? 0 : (u64)st.st_size});
    }
    closedir(d);
    std::sort(v.begin(), v.end(), [](const Listed &a, const Listed &b) { return a.dir != b.dir ? a.dir : strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    return true;
}

struct Menu {
    Screen s;
    Folders folders;
    Library lib;
    std::vector<NdsGame> nds;  // the DS's
    struct Row {               // the list: both, by name
        bool ds;
        size_t k;
    };
    std::vector<Row> rows;
    bool asked = false;  // a game asked for by its name (nx2-flow, an icon): leaving goes back there, not to the list

    std::string no_system;  // the 3DS's own files that games may need and the card lacks (system_files.h)
    std::string usb_why;  // why the USB drive that a folder of the list is on can't be read; "" when it can, or none is
    void look() {
        std::string why;
        usb_why.clear();
        // (a USB drive is only touched when the player named a folder of one)
        const auto all = folders.sources();
        if (std::any_of(all.begin(), all.end(), usb::on_drive)) usb_there(usb_why);
        wait_for(s, "Toronja Loader", "Looking for games on the card...", false,
                 [&](std::atomic<int> &p, const std::atomic<bool> &stop, std::string &) {
                     lib.scan(folders, counter(p, stop));
                     nds = scan_nds(folders, counter(p, stop));
                     if (const int n = bring_system_files(folders, lib.keys)) LOG("[menu] %d of the 3DS's own files taken from its copy on the card\n", n);
                     no_system = missing_system_files(folders);
                     return true;
                 }, why);
        rows.clear();
        for (size_t k = 0, n = 0; k < lib.games.size() || n < nds.size();) {
            const bool ds = k == lib.games.size() || (n < nds.size() && strcasecmp(nds[n].name.c_str(), lib.games[k].name.c_str()) < 0);
            rows.push_back({ds, ds ? n++ : k++});
        }
        LOG("[menu] %zu DS games\n", nds.size());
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
                    if (i == k) c.round_rect(30, y, 1220, 42, 8, S_ROW);
                    const std::string name = at.empty() ? (i ? "USB drive" : "SD card") : v[i].name + (v[i].dir ? "/" : "");
                    c.text(50, y + 13, plain_name(name, 64).c_str(), i == k ? S_HI : at.empty() || v[i].dir ? S_TEXT : S_VALUE);
                    if (const std::string z = at.empty() ? (i && usb::is_open() ? plain_name(usb::about(), 50) : "") : v[i].dir ? "" : megabytes(v[i].size); !z.empty())
                        c.text(1230 - text_w(z), y + 13, z.c_str(), S_DIM);
                }
                foot(c, at.empty() ? "B  Back     A  Open" : "B  Up     Y  Always look here     A  Open");
            });
            const u64 down = s.buttons();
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
        write_file("sdmc:/3ds-nx/3ds-nx-keys.gm9", script, sizeof script);
        ask_for(s, name, "This game can't be opened: " + problem +
            ".\n\nEncrypted files need a few files from your own 3DS, once: copy 3ds-nx/3ds-nx-keys.gm9 (it is on this card now) to gm9/scripts on the "
            "3DS's card, run it in GodMode9 (HOME, Scripts) and copy the folder it makes, 3ds-nx, to the same place on this card."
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
            list += std::string("\n- ") + (d.kind == Kind::update ? "its update" : d.kind == Kind::dlc ? "its DLC" : "the game") + ", " + megabytes(installed_size(d));
        }
        struct statvfs v = {};
        const u64 room = statvfs("sdmc:/", &v) ? ~0ull : (u64)v.f_bavail * v.f_frsize;
        if (room < need) return say(s, g.name, "Installing it needs " + megabytes(need) + " free on the card, and there is " + megabytes(room) + "."), false;
        std::string text = "A decrypted copy is made beside each file:" + list +
                           "\n\nA deletes the encrypted files once the copies are made and checked, to save room. X keeps them.";
        const char *help = "B  Back     X  Decrypt and keep     A  Decrypt and delete";
        u64 can = HidNpadButton_A | HidNpadButton_X;
#ifndef __SWITCH2__
        if (!home_menu::installed(id) && parts & P_GAME)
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
                              const std::string to = usb::on_drive(from) || from.rfind('/') == from.npos ? folders.installed(id) : from.substr(0, from.rfind('/'));
                              return direct::install(todo[k], lib.keys, g.name, to, counter(p, stop), o, w);
                          }, why)) {
                LOG("[install] %s: %s\n", todo[k].path.c_str(), why.c_str());
                if (why != "stopped") say(s, g.name, "It couldn't be installed: " + why + ".");
                return look(), false;
            }
            LOG("[install] %s -> %s%s\n", todo[k].path.c_str(), o.path.c_str(), o.checked ? "" : " (it didn't match its own hashes)");
            checked &= o.checked;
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
                           "The encrypted files stay on the card.");
        if (now && parts != P_ALL && encrypted_parts(*now)) return tidy(checked), true;
        if (!now || !make_ready(*now, t, why)) return say(s, g.name, "It was decrypted, but it couldn't be prepared: " + why + "."), false;
        tidy(checked);
#ifndef __SWITCH2__
        if (const Game *const ready = lib.find(hex16(id)); ready && how & HidNpadButton_Y) put_at_home(*ready);
#endif
        return true;
    }

    // ready to play. An update or DLC that is on and encrypted, with the game itself readable: decrypted here, or left out, as the player says.
    // False with no reason: the player went back
    bool ready_or_ask(const u64 id, Title &t, std::string &why) {
        for (;;) {
            const Game *g = lib.find(hex16(id));
            if (!g) return why = "the game isn't on the card", false;
            if (make_ready(*g, t, why)) return true;
            Choice c;
            c.load(folders, id);
            const int enc = encrypted_parts(*g), in_the_way = (c.update ? enc & P_UPDATE : 0) | (c.dlc ? enc & P_DLC : 0);
            if (enc & P_GAME || !in_the_way) return false;
            const std::string name = g->name, what = in_the_way == (P_UPDATE | P_DLC) ? "update and its DLC are" : in_the_way & P_UPDATE ? "update is" : "DLC is";
            const u64 how = ask_for(s, name, "The game itself can be played, but its " + what + " encrypted.\n\nA makes a decrypted copy on the card (it needs the "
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
                    if (k == at) c.round_rect(30, y, 1220, 42, 8, S_ROW);
                    c.text(50, y + 13, plain_name(list[k], 74).c_str(), k == at ? S_HI : S_TEXT);
                }
                foot(c, "B  Back     A  Choose");
            });
            const u64 down = s.buttons();
            if (down & HidNpadButton_B) return -1;
            if (down & HidNpadButton_A) return at;
            if (down & HidNpadButton_AnyDown) at = std::min(at + 1, n - 1);
            if (down & HidNpadButton_AnyUp) at = std::max(at - 1, 0);
        }
    }

#ifndef __SWITCH2__
    void put_at_home(const Game g) {
        std::string why;
        if (wait_for(s, g.name, "Installing it in the HOME menu...", false,
                     [&](std::atomic<int> &, const std::atomic<bool> &, std::string &w) { return home_menu::install(g, w); }, why))
            say(s, g.name, "Done: its icon is in the HOME menu.");
        else say(s, g.name, "Its icon couldn't be installed in the HOME menu: " + why + ".");
    }
    void to_home(const Game &g, bool &there) {
        std::string why;
        if (there) {
            if (!ask(s, g.name, "Take its icon out of the HOME menu? The game, its saves and its settings stay on the card.", "B  Back     A  Take it out", true)) return;
            if (!home_menu::remove(g.id, why)) say(s, g.name, "It couldn't be taken out: " + why + ".");
        } else {
            if (!ask(s, g.name, "An icon of this game is made here and installed in the HOME menu. It starts this same Toronja Loader with the game, so neither can be "
                                "moved or deleted.\n\nI" + std::string(k_icon_needs + 1), "B  Back     A  Install", true))
                return;
            if (Title t; !make_ready(g, t, why)) return say(s, g.name, "It can't be played: " + why + ".");
            put_at_home(g);
        }
        there = home_menu::installed(g.id);
    }
#endif

    // what it plays with. True: to start it
    bool options(u64 id) {
        enum What { PLAY, UPDATE, DLC, MOD, INSTALL, SPARE, HOME, WIDE };  // (INSTALL: the parts in the row's "mod")
        struct Row {
            What what;
            std::string text, value;
            size_t mod = 0;
            bool lit = true;
        };
        std::vector<Mod> mods = list_mods(folders.mods(id), id);
#ifndef __SWITCH2__
        bool at_home = home_menu::installed(id);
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
            if (enc & (enc - 1)) rows.push_back({INSTALL, "Decrypt everything that is encrypted (a copy on the card)", "", (size_t)enc});
            if (enc & P_GAME) rows.push_back({INSTALL, enc == P_GAME ? "Decrypt the game (a copy on the card)" : "Decrypt only the game", "encrypted", P_GAME});
            if (enc & P_UPDATE) rows.push_back({INSTALL, enc == P_UPDATE ? "Decrypt its update (a copy on the card)" : "Decrypt only its update", "encrypted", P_UPDATE});
            if (enc & P_DLC) rows.push_back({INSTALL, enc == P_DLC ? "Decrypt its DLC (a copy on the card)" : "Decrypt only its DLC", "encrypted", P_DLC});
            if (!g->updates.empty())
                rows.push_back({UPDATE, "Update " + version_name(g->updates[0].version) + (enc & P_UPDATE ? " (encrypted)" : ""), chosen.update ? "On" : "Off"});
            if (!g->dlc.empty()) rows.push_back({DLC, std::string("DLC") + (enc & P_DLC ? " (encrypted)" : ""), chosen.dlc ? "On" : "Off"});
            if (wide_known(id)) rows.push_back({WIDE, "16:9 for the top screen (a patch: it can show glitches at the sides)", chosen.wide ? "On" : "Off"});
            for (size_t k = 0; k < mods.size(); k++) {
                const bool on = std::find(chosen.mods.begin(), chosen.mods.end(), mods[k].name) != chosen.mods.end();
                rows.push_back({MOD, "Mod: " + mods[k].name + " (" + mods[k].kinds() + ")", on ? "On" : "Off", k, mods[k].problem.empty()});
            }
            if (!g->spare.empty()) rows.push_back({SPARE, "Delete its encrypted files", ""});
#ifndef __SWITCH2__
            if (!g->encrypted()) rows.push_back({HOME, at_home ? "Take it out of the HOME menu" : "Install it in the HOME menu", ""});
#endif
            at = std::clamp(at, 0, (int)rows.size() - 1);
            constexpr int k_rows = 11;
            const int top = std::clamp(at - k_rows / 2, 0, std::max((int)rows.size() - k_rows, 0));
            s.show([&](Canvas &c) {
                head(c, g->name, hex16(id));
                for (int k = top; k < (int)rows.size() && k < top + k_rows; k++) {
                    const int y = 100 + 44 * (k - top);
                    if (k == at) c.round_rect(30, y, 1220, 42, 8, S_ROW);
                    c.text(50, y + 13, plain_name(rows[k].text, 66).c_str(), !rows[k].lit ? S_DIM : k == at ? S_HI : S_TEXT);
                    c.text(1230 - text_w(rows[k].value), y + 13, rows[k].value.c_str(), S_VALUE);
                }
                if (mods.empty()) c.text(40, 620, plain_name("Mods: " + folders.mods(id).substr(5) + "/<name>/ or <name>.zip", 74).c_str(), S_DIM);
                foot(c, "B  Back     A  Choose");
            });
            const u64 down = s.buttons();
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
#ifndef __SWITCH2__
            if (r.what == HOME) to_home(*g, at_home);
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

    // until a game is ready to start: a 3DS's in t, or a DS's file returned
    std::string choose(Title &t) {
        look();
        struct statvfs v = {};
        const u64 room = statvfs("sdmc:/", &v) ? ~0ull : (u64)v.f_bavail * v.f_frsize;
        if (room < 64u << 20)
            say(s, "The card is full", "There is " + megabytes(room) + " free on the card. Games can't save or keep their files like this, and may stop or run badly.\n\nMake some room on it first.");
        int at = 0;
        std::string last;  // (a title id, or a DS game's file)
        if (FILE *f = fopen("sdmc:/3ds-nx/last.txt", "r")) {
            char b[512] = {};
            if (fgets(b, sizeof b, f)) last = b;
            while (!last.empty() && (u8)last.back() < ' ') last.pop_back();
            fclose(f);
        }
        for (size_t k = 0; k < rows.size(); k++)
            if (last == (rows[k].ds ? nds[rows[k].k].path : hex16(lib.games[rows[k].k].id))) at = (int)k;
        for (;;) {
            const int n = (int)rows.size();
            at = std::clamp(at, 0, std::max(n - 1, 0));
            const int k_rows = usb_why.empty() && no_system.empty() ? 8 : 7;
            const int top = std::clamp(at - k_rows / 2, 0, std::max(n - k_rows, 0));
            s.show([&](Canvas &c) {
                head(c, "Toronja Loader", n ? std::to_string(at + 1) + "/" + std::to_string(n) : "");
                if (!n) {
                    int y = 120;
                    for (const std::string &l : wrapped("No games were found.\n\nPut them in the card's 3ds-nx/roms folder (or roms/3ds and roms/nds): .3ds, .cci, .cxi or .cia files, "
                                                        "and .nds for the DS's. Updates and DLC go there too, as .cia.\n\nWith  -  you can go through the card's folders and a USB drive's to find them.", 74))
                        c.text(40, y, l.c_str(), S_TEXT), y += 28;
                }
                if (!usb_why.empty()) c.text(40, 636, plain_name("USB drive: " + usb_why, 74).c_str(), S_WARN);
                else if (!no_system.empty()) c.text(40, 636, plain_name("No " + no_system + " of your 3DS on the card: games get an open stand-in", 74).c_str(), S_DIM);
                for (int k = top; k < n && k < top + k_rows; k++) {
                    const int y = 96 + 69 * (k - top);
                    if (k == at) c.round_rect(30, y, 1220, 66, 10, S_ROW);
                    if (rows[k].ds) {
                        const NdsGame &g = nds[rows[k].k];
                        draw_nds_icon(c, 42, y + 9, g.icon);
                        c.text(110, y + 14, plain_name(g.name, 66).c_str(), k == at ? S_HI : S_TEXT);
                        c.text(110, y + 38, plain_name("DS" + (g.maker.empty() ? "" : "  " + g.maker), 66).c_str(), S_DIM);
                        continue;
                    }
                    const Game &g = lib.games[rows[k].k];
                    draw_icon(c, 42, y + 9, g.icon);
                    const bool good = g.problem.empty(), locked = !good || g.encrypted();  // (yellow: not to be played as it is)
                    const std::string parts = good ? parts_of(g) : "encrypted, and the files to open it are missing: A says which";
                    c.text(110, y + (parts.empty() ? 25 : 14), plain_name(g.name, 66).c_str(), locked ? S_WARN : k == at ? S_HI : S_TEXT);
                    c.text(110, y + 38, parts.c_str(), locked ? S_WARN : S_DIM);
                }
                foot(c, n ? "+  Leave     -  Folders     Y  Look again     X  Options     A  Start" : "+  Leave     -  Folders     Y  Look again");
            });
            const u64 down = s.buttons();
            if (down & HidNpadButton_Plus) s.leave();
            if (down & HidNpadButton_Y) look();
            if (down & HidNpadButton_AnyDown) at = at + 1 < n ? at + 1 : s.pressed & HidNpadButton_AnyDown ? 0 : at;  // (round again only when pressed)
            if (down & HidNpadButton_AnyUp) at = at > 0 ? at - 1 : s.pressed & HidNpadButton_AnyUp ? n - 1 : 0;
            if (down & (HidNpadButton_L | HidNpadButton_ZL)) at -= k_rows;
            if (down & (HidNpadButton_R | HidNpadButton_ZR)) at += k_rows;
            u64 id = 0;
            const auto start_nds = [](const std::string &path) {
                const std::string line = path + "\n";
                write_file("sdmc:/3ds-nx/last.txt", line.data(), line.size());
                return path;
            };
            if (down & HidNpadButton_Minus) {
                const std::string file = browse();
                if (file.empty()) {
                    look();
                    continue;
                }
                folders.add_source(file.substr(0, file.rfind('/')));
                if (is_nds(file)) return start_nds(file);
                look();
                const Game *const there = lib.find(file);
                if (!there) {
                    const auto bad = std::find_if(lib.bad.begin(), lib.bad.end(), [&](const auto &b) { return !strcasecmp(b.first.c_str(), file.c_str()); });
                    say(s, file.substr(file.rfind('/') + 1), bad != lib.bad.end() ? "It can't be used: " + bad->second + "." :
                        "This is a game's update or its DLC: it is used with the game when the game is in the list, which looks in this folder too now.");
                    continue;
                }
                for (size_t k = 0; k < rows.size(); k++)
                    if (!rows[k].ds && rows[k].k == (size_t)(there - lib.games.data())) at = (int)k;
                id = there->id;
            } else {
                if (down & HidNpadButton_Y || !n || !(down & (HidNpadButton_A | HidNpadButton_X))) continue;
                at = std::clamp(at, 0, n - 1);
                if (rows[at].ds) {
                    const NdsGame &g = nds[rows[at].k];
                    if (!(down & HidNpadButton_X)) return start_nds(g.path);
                    say(s, g.name, g.path.substr(g.path.find('/')) + "\n\nA DS game has nothing to choose before it starts. Its options (the screens' layout, the 3D's "
                                   "resolution, what is shown) are in the menu inside the game: press + and - together.\n\nIts save is 3ds-nx/saves/ds/<the "
                                   "file's name>.sav, as a flash card's.");
                    continue;
                }
                id = lib.games[rows[at].k].id;
            }
            const Game &here = lib.games[rows[at].k];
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
                write_file("sdmc:/3ds-nx/last.txt", line.data(), line.size());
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
    Menu m;
    return m.choose(t);
}
bool usb_ready(std::string &why) {
    Menu m;
    return m.usb_there(why);
}

bool open(const std::string &what, const Asked &asked, Title &t, std::string &why) {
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
    if (!g) return why = "the game isn't on the card, or its file can't be read", false;
    const u64 found = g->id;
    if (!g->problem.empty()) m.no_keys(g->name, g->problem), m.s.leave();
    if (asked.options ? !m.options(found) : g->encrypted() && !m.install_all(found)) m.s.leave();
    if (!m.lib.find(hex16(found))) return why = "the game isn't on the card", false;
    if (m.ready_or_ask(found, t, why)) return true;
    if (why.empty()) m.s.leave();  // (the player went back)
    return false;
}

}  // namespace games_menu
#endif
