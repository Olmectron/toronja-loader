// Game Boy, Game Boy Color and Game Boy Advance games in Toronja Loader: its list (port/switch/games_menu.cpp) gives a file to gba_play,
// which plays it to its end, its code translated to the console's before it starts. + and - together: the options.
#include <switch.h>

#include <algorithm>
#include <utility>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>

#include "../../ds/switch/process_switch.h"
#include "../cable.h"
#include "../rec.h"
#include "app.h"
#include "audio.h"
#include "filters.h"

using namespace app;

void gbx::log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    va_end(a);
}

PadState app::pad;
u32 *app::over;
u32 app::over_version = 1;
double app::seconds() { return armTicksToNs(armGetSystemTick()) / 1e9; }
bool app::Touch::tapped() {
    HidTouchScreenState t{};
    if (hidGetTouchScreenStates(&t, 1) && t.count > 0) {
        const int nx = (int)t.touches[0].x, ny = (int)t.touches[0].y;
        if (!down) x = nx, y = ny, down = still = true;
        else if (abs(nx - x) > 24 || abs(ny - y) > 24) still = false;
        return false;
    }
    down = false;
    return std::exchange(still, false);
}

namespace {
// ---------------------------------------------------------------- the options: of all the games
struct Field {
    const char *name;
    int Options::*at;
    int most;
};
const Field k_fields[] = {{"screen_size", &Options::size, gbxdk::k_sizes - 1}, {"layout", &Options::layout, gbxdk::k_layouts - 1}, {"aspect", &Options::aspect, aspect::k_gb - 1},
                          {"colours", &Options::colours, 1}, {"shades", &Options::shades, k_shades - 1}, {"before", &Options::before, 2}, {"grid", &Options::grid, 2},
                          {"fast", &Options::fast, 3}, {"fps", &Options::fps, 1}, {"stats", &Options::stats, 1}, {"slot", &Options::slot, 9}, {"resume", &Options::resume, 1}, {"cable", &Options::cable, 1},
                          {"single_joycon", &Options::single, 1}};
std::string options_path() { return std::string(k_base) + "/gba/options.txt"; }
std::string keys_path() { return std::string(k_base) + "/gba/keys.txt"; }
Options load_options() {
    Options o;
    o.keys = combos_load(keys_path());
    if (FILE *f = fopen(options_path().c_str(), "r")) {
        char line[300], key[32];
        int v, n;
        while (fgets(line, sizeof line, f)) {
            n = 0;
            if (sscanf(line, " %31[a-z_] = %n", key, &n) != 1 || !n) continue;
            std::string value = line + n;
            while (!value.empty() && (u8)value.back() <= ' ') value.pop_back();
            if (!strcmp(key, "filter_file")) o.filter = value;
            if (!strcmp(key, "picture_gba")) o.picture[1] = value;
            if (!strcmp(key, "picture_gb")) o.picture[0] = value;
            if (sscanf(value.c_str(), "%d", &v) != 1) continue;
            for (const Field &x : k_fields)
                if (!strcmp(key, x.name)) o.*x.at = std::clamp(v, 0, x.most);
        }
        fclose(f);
    }
    o.slot = std::max(o.slot, 1);
    o.filter_at = filters::named(o.filter);
    return o;
}
}  // namespace
void app::save_options(const Options &o) {
    if (FILE *f = fopen(options_path().c_str(), "w")) {
        for (const Field &x : k_fields) fprintf(f, "%s = %d\n", x.name, o.*x.at);
        fprintf(f, "filter_file = %s\npicture_gba = %s\npicture_gb = %s\n", o.filter.c_str(), o.picture[1].c_str(), o.picture[0].c_str());
        fclose(f);
    }
    if (!combos_save(keys_path(), o.keys)) log("[options] the buttons couldn't be written\n");
}
static bool present_over() { return gbxdk::frame({}, nullptr, 0, over, over_version); }
void app::message(const std::string &title, const std::string &text, bool wait) {
    ui::Canvas c{over, 1280};
    theme::paint(over, 1280);
    c.text((1280 - ui::text_w(title)) / 2, 310, title.c_str(), ui::S_TEXT);
    int y = 350;
    for (const std::string &l : ui::wrap(text.c_str(), 1000)) c.text((1280 - ui::text_w(l)) / 2, y, l.c_str(), ui::S_DIM), y += 26;
    if (wait) c.rect(40, 672, 1200, 1, ui::S_LINE), c.text(1280 - 72 - ui::text_w("A Go on"), 688, "A Go on", ui::S_TEXT);
    over_version++;
    if (!wait) return (void)(present_over() && present_over());
    Touch touch;
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (touch.tapped() || padGetButtonsDown(&pad) & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)) return;
        if (!present_over()) return;
    }
}

// Before anything of the 3DS's runtime starts, once in a process (tools/switch/build_switch.py, gba_part). path: a game's file, or
// k_no_cartridge. 1: the process has had as many games as it should (process_switch.h)
extern "C" int gba_play(const char *path) {
    appletLockExit();
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    HidNpadJoyHoldType held = HidNpadJoyHoldType_Vertical;
    hidGetNpadJoyHoldType(&held);
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Vertical);  // (a single Joy-Con is turned here: play.cpp, single)
    padInitializeAny(&pad);
    hidInitializeTouchScreen();
    mkdir(k_base, 0777), mkdir((std::string(k_base) + "/gba").c_str(), 0777);
    freopen((std::string(k_base) + "/gba/log.txt").c_str(), "w", stderr);
    setvbuf(stderr, nullptr, _IOLBF, 0);
    process_games::start();
    theme::load();
    over = (u32 *)calloc(1280 * 720, 4);
    filters::open(std::string(k_base) + "/filters");
    Options o = load_options();
    if (over && gbxdk::open(nwindowGetDefault())) {
        gbxaudio::open();
        play(path, o);
        gbxaudio::close();
        gbxdk::close();
    }
    free(over), over = nullptr;
    cable_threads(1);
    code_quit();
    sockets_end();
    hidSetNpadJoyHoldType(held);
    process_games::say("closed");
    appletUnlockExit();
    return process_games::full();
}
