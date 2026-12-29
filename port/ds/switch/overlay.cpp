// The overlay and the options menu of a DS game (overlay.h): read like the 3DS games' (port/switch/frontend_switch.cpp), drawn in
// libnx's console font (16x16, a bit a pixel) into a picture of its own, laid over the screens by the presenter.
#include "overlay.h"
#include "../../filters/filters.h"
#include "../../switch/heap_given.h"
#include "../../switch/layout_editor.h"
#include "../../switch/output_size.h"
#include "../../switch/ui_switch.h"

#include <algorithm>
#include <atomic>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" const u8 default_font_bin[];
extern "C" char *fake_heap_start, *fake_heap_end;

namespace dsov {

// ---------------------------------------------------------------- the options
Options load_options(const std::string &path) {
    Options o;
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return o;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char key[48];
        int v, at = 0;
        // (a text's, whole)
        if (sscanf(line, " %47[a-z_] = %n", key, &at) == 1 && at) {
            std::string t = line + at;
            while (!t.empty() && (u8)t.back() <= ' ') t.pop_back();
            if (!strcmp(key, "filter") && !t.empty()) o.filter = t;
            else if (!strcmp(key, "layout_name")) o.layout_name = t;
            else if (!strcmp(key, "layouts_left_out")) o.left_out = t, o.by_name = true;
        }
        if (sscanf(line, " %47[a-z_] = %d", key, &v) != 2) continue;
        const std::string k = key;
        if (k == "show_fps") o.show_fps = v != 0;
        else if (k == "show_res") o.show_res = v != 0;
        else if (k == "show_stats") o.show_stats = v != 0;
        else if (k == "res_handheld") o.res_handheld = std::clamp(v, 1, 6);
        else if (k == "res_docked") o.res_docked = std::clamp(v, 1, 6);
        else if (k == "output") o.output = output::known(v) ? v : 0;
        else if (k == "detailed_log") o.detailed_log = v != 0;
        // (one for both screens until 0.4.5: "aspect_bottom" is written after it)
        else if (k == "aspect" || k == "more") o.aspect[0] = o.aspect[1] = std::clamp(v, 0, aspect::k_ds - 1);
        else if (k == "aspect_bottom") o.aspect[1] = std::clamp(v, 0, aspect::k_ds - 1);
        else if (k == "layout") o.layout = std::max(v, 0);
        else if (k == "r3_layouts") o.r3_layouts = (unsigned)v ? (unsigned)v : ~0u;
        else if (k == "language") o.language = std::clamp(v, -1, 5);
        else if (k == "local_play") o.local_play = std::clamp(v, 0, 2);
        else if (k == "pointer") o.pointer = v != 0;
        else if (k == "pointer_speed") o.pointer_speed = std::clamp(v, 0, 2);
        else if (k == "two_layout") o.two_layout = std::clamp(v, 0, k_two - 1);
        else if (k == "two_res_handheld") o.two_res_handheld = std::clamp(v, 1, 6);
        else if (k == "two_res_docked") o.two_res_docked = std::clamp(v, 1, 6);
        else if (k == "two_pointer") o.pointer2 = v != 0;
        else if (k == "geometry_core") o.geometry_core = std::clamp(v, -1, 2);
    }
    fclose(f);
    if (k_desktop && o.local_play == 1) o.local_play = 2;  // (a PC has no local wireless of that kind)
    return o;
}

int language(const Options &o) {
    if (o.language >= 0) return o.language;
    u64 code;
    SetLanguage l;
    if (R_FAILED(setInitialize())) return 1;
    const bool ok = R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &l));
    setExit();
    if (!ok) return 1;
    switch (l) {
    case SetLanguage_JA: return 0;
    case SetLanguage_FR: case SetLanguage_FRCA: return 2;
    case SetLanguage_DE: return 3;
    case SetLanguage_IT: return 4;
    case SetLanguage_ES: case SetLanguage_ES419: return 5;
    default: return 1;
    }
}

void save_options(const std::string &path, const Options &o) {
    FILE *f = fopen(path.c_str(), "w");
    if (!f) return;
    fprintf(f, "# a DS game's options (its menu: + and - together)\n");
    fprintf(f, "show_fps = %d\nshow_res = %d\nshow_stats = %d\n", o.show_fps, o.show_res, o.show_stats);
    fprintf(f, "res_handheld = %d\nres_docked = %d\ndetailed_log = %d\nlayout = %d\n", o.res_handheld, o.res_docked, o.detailed_log,
            o.layout);
    fprintf(f, "r3_layouts = %d\nlanguage = %d\nlocal_play = %d\npointer = %d\npointer_speed = %d\n", (int)o.r3_layouts, o.language, o.local_play, o.pointer,
            o.pointer_speed);
    fprintf(f, "aspect = %d\naspect_bottom = %d\nfilter = %s\nlayout_name = %s\n", o.aspect[0], o.aspect[1], o.filter.c_str(), o.layout_name.c_str());
    fprintf(f, "# the layouts this game doesn't use, by name\nlayouts_left_out = %s\n", o.left_out.c_str());
    fprintf(f, "# with two players at this console\ntwo_layout = %d\ntwo_res_handheld = %d\ntwo_res_docked = %d\ntwo_pointer = %d\n", o.two_layout, o.two_res_handheld,
            o.two_res_docked, o.pointer2);
    fprintf(f, "output = %d\ngeometry_core = %d\n", o.output, o.geometry_core);
    fclose(f);
}

int wanted_scale(const Options &o, int seats) {
    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    if (seats > 1) return docked ? o.two_res_docked : o.two_res_handheld;
    return docked ? o.res_docked : o.res_handheld;
}

// ---------------------------------------------------------------- the readings
namespace {
struct CoreSample {
    std::atomic<u64> tick{0}, idle{0};
};
CoreSample latest[3];
u64 prev_tick[3], prev_idle[3];
}  // namespace

void core_tick(int core) {
    if (core < 0 || core > 2) return;
    u64 idle = 0;
    if (R_FAILED(svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, (u64)-1))) return;
    latest[core].idle = idle;
    latest[core].tick = armGetSystemTick();
}

void read(Readings &r, bool with_clocks) {
    for (int c = 0; c < 3; c++) {
        const u64 t = latest[c].tick, i = latest[c].idle;
        if (prev_tick[c] && t > prev_tick[c] && i >= prev_idle[c]) {
            const u64 dt = t - prev_tick[c], di = i - prev_idle[c];
            r.cpu[c] = di >= dt ? 0 : (int)((dt - di) * 100 / dt);
        } else {
            r.cpu[c] = -1;
        }
        prev_tick[c] = t, prev_idle[c] = i;
    }
    // (The system's count of what the program uses has the whole heap in it, taken at the start: so that count less the heap,
    // plus the part of the heap malloc has handed out.)
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const u64 heap = (u64)(fake_heap_end - fake_heap_start), arena = heap_given(fake_heap_start);
    if (used >= heap && arena <= heap) used = used - heap + arena;
    r.ram_used = used, r.ram_total = total;
    r.ram = total ? (int)std::min<u64>(100, used * 100 / total) : -1;
#ifndef TORONJA_DESKTOP  // (a PC's loads and clocks are for its own programs to tell)
    // the GPU's load, as the system's monitor reads it (tenths of a percent)
    static int state;  // 0 not tried, 1 open, 2 refused
    static u32 fd;
    if (!state) state = R_SUCCEEDED(nvInitialize()) && R_SUCCEEDED(nvOpen(&fd, "/dev/nvhost-ctrl-gpu")) ? 1 : 2;
    u32 load = 0;
    r.gpu = state == 1 && R_SUCCEEDED(nvIoctl(fd, 0x80044715, &load)) ? (int)std::min<u32>(100, load / 10) : -1;
    if (with_clocks) {  // (read, never set: the clocks are the system's, or sys-clk's)
        static int cs;
        static ClkrstSession sess[3];
        static bool ok[3];
        if (!cs) {
            cs = 1;
            static const PcvModuleId mods[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
            if (R_SUCCEEDED(clkrstInitialize()))
                for (int i = 0; i < 3; i++) ok[i] = R_SUCCEEDED(clkrstOpenSession(&sess[i], mods[i], 3));
        }
        for (int i = 0; i < 3; i++) {
            u32 hz = 0;
            if (ok[i]) clkrstGetClockRate(&sess[i], &hz);
            r.mhz[i] = hz / 1000000;
        }
    }
#endif
}

void read_slow(Readings &r) {
#ifndef TORONJA_DESKTOP
    static int st;  // 0 not tried, 1 sessions, 2 the old calls, 3 none
    static TsSession soc, board;
    if (!st) {
        st = 3;
        if (R_SUCCEEDED(tsInitialize())) {
            if (hosversionAtLeast(10, 0, 0) && R_SUCCEEDED(tsOpenSession(&soc, TsDeviceCode_LocationExternal)) &&
                R_SUCCEEDED(tsOpenSession(&board, TsDeviceCode_LocationInternal)))
                st = 1;
            else if (!hosversionAtLeast(14, 0, 0))
                st = 2;
        }
    }
    if (st == 1) {
        float a = 0, b = 0;
        tsSessionGetTemperature(&soc, &a), tsSessionGetTemperature(&board, &b);
        r.soc_c = (s32)a, r.board_c = (s32)b;
    } else if (st == 2) {
        tsGetTemperature(TsLocation_External, &r.soc_c), tsGetTemperature(TsLocation_Internal, &r.board_c);
    }
    static int ps;
    if (!ps) ps = R_SUCCEEDED(psmInitialize()) ? 1 : 2;
    if (ps == 1) psmGetBatteryChargePercentage(&r.battery);
#endif
}

// ---------------------------------------------------------------- the menu
namespace {
enum Section { S_GENERAL, S_GRAPHICS, S_SCREENS, S_CONTROLS, S_MULTIPLAYER, S_ADVANCED, S_COUNT, B_RESUME = S_COUNT, B_CLOSE, B_END };
const char *const k_sections[S_COUNT] = {"General", "Graphics", "Screens", "Controls", "Multiplayer", "Advanced options"};
enum Item { I_FPS, I_RES, I_STATS, I_LANGUAGE, I_RESTORE, I_RES_HANDHELD, I_RES_DOCKED, I_OUTPUT, I_ASPECT, I_ASPECT_BOTTOM, I_FILTER, I_LAYOUT, I_EDIT, I_NEW, I_POINTER, I_POINTER2, I_POINTER_SPEED, I_LID, I_SHARE, I_LOCAL_PLAY, I_HERE, I_PADS, I_LOG, I_LINES, I_R3_BASE = 100 };
constexpr int k_scales = 6;

std::vector<int> items_of(int section, const World &w) {
    std::vector<int> v;
    const bool two = w.seats > 1;
    switch (section) {
    case S_GENERAL: return {I_FPS, I_RES, I_STATS, I_LANGUAGE, I_RESTORE};
    case S_GRAPHICS:  // (a PC has one display, and its window's size)
        if (two) return k_desktop ? std::vector<int>{I_RES_DOCKED, I_FILTER} : std::vector<int>{I_RES_HANDHELD, I_RES_DOCKED, I_OUTPUT, I_FILTER};
        if (k_desktop) return {I_RES_DOCKED, I_ASPECT, I_ASPECT_BOTTOM, I_FILTER};
        return {I_RES_HANDHELD, I_RES_DOCKED, I_OUTPUT, I_ASPECT, I_ASPECT_BOTTOM, I_FILTER};
    case S_SCREENS:
        if (two) return {I_LAYOUT};
        v = {I_LAYOUT, I_EDIT, I_NEW};
        for (int i = 0; i < layouts::count() && i < 32; i++)
            if (!layouts::table()[(size_t)i].gone) v.push_back(I_R3_BASE + i);
        return v;
    case S_CONTROLS:
        if (two) return {I_POINTER, I_POINTER2, I_POINTER_SPEED, I_LID};
        return {I_POINTER, I_POINTER_SPEED, I_LID};
    case S_MULTIPLAYER:  // (a PC doesn't share its screens yet)
        if (k_desktop) return {I_LOCAL_PLAY, I_HERE};
        if (two) return {I_SHARE, I_LOCAL_PLAY, I_HERE, I_PADS};
        return {I_SHARE, I_LOCAL_PLAY, I_HERE};
    case S_ADVANCED: return {I_LOG, I_LINES};
    }
    return v;
}
// (what a 3DS game's menu has too goes by the same name there, port/switch/frontend_switch.cpp's menu_label, and in port/gba/switch/play.cpp)
std::string label_of(int it, const World &w) {
    if (it >= I_R3_BASE) return "Show: " + layouts::at(it - I_R3_BASE).name;
    switch (it) {
    case I_FPS: return "Show FPS";
    case I_RES: return "Show resolution";
    case I_STATS: return k_desktop ? "Show RAM" : "Show clocks and load";
    case I_LANGUAGE: return "Game language";
    case I_RESTORE: return "Restore default options";
    case I_RES_HANDHELD: return "Resolution (handheld)";
    case I_RES_DOCKED: return k_desktop ? "Resolution" : "Resolution (docked)";
    case I_OUTPUT: return "Picture to the TV";
    case I_FILTER: return "Picture filter";
    case I_ASPECT: return aspect::k_row_top;
    case I_ASPECT_BOTTOM: return aspect::k_row_bottom;
    case I_LAYOUT: return "Screen layout";
    case I_EDIT: return "Edit this layout";
    case I_NEW: return "Make a new layout";
    case I_POINTER: return w.seats > 1 ? "Player 1's pointer" : "Pointer to touch with";
    case I_POINTER2: return "Player 2's pointer";
    case I_POINTER_SPEED: return "Pointer speed";
    case I_LID: return "The DS's lid";
    case I_SHARE: return "Share screens";
    case I_LOCAL_PLAY: return "Local play";
    case I_HERE: return k_desktop ? "Players at this PC" : "Players at this console";
    case I_PADS: return "Their controllers";
    case I_LOG: return "Log";
    case I_LINES: return "Log one frame (bug report)";
    }
    return "";
}
std::string value_of(int it, const Menu &m, const Options &o, const World &w) {
    auto on = [](bool b) { return std::string(b ? "On" : "Off"); };
    auto res = [](int n) { return std::to_string(n) + "x (" + std::to_string(256 * n) + "x" + std::to_string(192 * n) + ")"; };
    if (it >= I_R3_BASE) return on(o.r3_layouts >> (it - I_R3_BASE) & 1);
    static const char *const k_languages[] = {"Japanese", "English", "French", "German", "Italian", "Spanish"};
    static const char *const k_local[] = {"Off", "Local wireless (LDN)", "Local network"};
    static const char *const k_share[] = {"Off", "Wi-Fi network", "Local wireless"}, *const k_state[] = {"", " (waiting)", " (connected)", " (couldn't start)"};
    switch (it) {
    case I_FPS: return on(o.show_fps);
    case I_RES: return on(o.show_res);
    case I_STATS: return on(o.show_stats);
    case I_LANGUAGE: {
        static const int theirs = language(Options{});
        const int told = o.language < 0 ? theirs : o.language;
        return (o.language < 0 ? std::string(k_desktop ? "This PC's (" : "The console's (") + k_languages[told] + ")" : k_languages[told]) +
               (told == w.language_started ? "" : " (next start)");
    }
    case I_RESTORE: return m.restore_asked ? "press A again" : "press A";
    case I_RES_HANDHELD: return res(w.seats > 1 ? o.two_res_handheld : o.res_handheld);
    case I_RES_DOCKED: return res(w.seats > 1 ? o.two_res_docked : o.res_docked);
    case I_OUTPUT: return output::name(o.output);
    case I_FILTER: return filters::list()[(size_t)filters::named(o.filter)].name;
    case I_ASPECT: case I_ASPECT_BOTTOM: return aspect::k_ds_names[o.aspect[it == I_ASPECT_BOTTOM]];
    case I_LAYOUT: return w.seats > 1 ? k_two_layouts[o.two_layout] : layouts::at(o.layout).name;
    case I_POINTER: return on(o.pointer);
    case I_POINTER2: return on(o.pointer2);
    case I_HERE: return std::to_string(w.seats);
    case I_PADS: return "press A";
    case I_POINTER_SPEED: return o.pointer_speed == 2 ? "Very fast" : o.pointer_speed ? "Fast" : "Normal";
    case I_LID: return w.lid ? "Closed" : "Open";
    case I_SHARE: return k_share[w.share] + std::string(w.share ? k_state[w.share_state & 3] : "");
    case I_LOCAL_PLAY: return k_local[o.local_play] + std::string(o.local_play == w.local_started ? "" : " (next start)");
    case I_LOG: return o.detailed_log ? "Detailed (bug report)" : "Normal";
    case I_LINES: return "press A";
    }
    return "";
}
// (with two players, what is different then)
std::string about_two(int it) {
    switch (it) {
    case I_RES_HANDHELD: case I_RES_DOCKED: return "How many times the DS's 256x192 both games' 3D is drawn at. It is another number than with one player, as there is twice as much to draw.";
    case I_LAYOUT: return "Where the two players' screens go, player 1's on the left or above. " NEXT_LAYOUT_KEY " goes to the next one.";
    case I_POINTER: case I_POINTER2:
        return "The right stick of that player moves a pointer over their own bottom screen, and ZR touches where it points. Their left stick's click turns it on and off too.";
    case I_SHARE: return "Shows player 1's game on another console that runs Toronja Link.";
    case I_LOCAL_PLAY: return "Not while there are two players here: they meet each other, and no other console.";
    }
    return "";
}
std::string about_of(int it, const Options &o, const World &w) {
    if (w.seats > 1)
        if (const std::string t = about_two(it); !t.empty()) return t;
    if (it >= I_R3_BASE) return "Off: this game leaves that layout out, here and when " NEXT_LAYOUT_KEY " goes to the next one. The other games keep it.";
    switch (it) {
    case I_FPS: return "The frame rate, in a corner while the game plays.";
    case I_RES: return "The resolution the 3D is drawn at, under the frame rate.";
    case I_STATS: return k_desktop ? "How much memory is in use, under the frame rate." : "The CPU's, the GPU's and the memory's clocks, and how busy each is, under the frame rate.";
    case I_LANGUAGE: return "The language the game is told the DS is set to, from its next start. A DS has six: with a console in another one, English.";
    case I_RESTORE: return "Puts every option of this game back as it was. Its save is not touched.";
    case I_RES_HANDHELD: return "How many times the DS's 256x192 the 3D is drawn at with the console in your hands. The 2D stays the DS's own.";
    case I_RES_DOCKED:
        return k_desktop ? "How many times the DS's 256x192 the 3D is drawn at. The 2D stays the DS's own."
                         : "How many times the DS's 256x192 the 3D is drawn at with the console in its dock. The 2D stays the DS's own.";
    case I_OUTPUT: return "The lines of the picture sent to the television. Automatic: as many as it has.";
    case I_LAYOUT: return "Where the DS's two screens go on this one, and " NEXT_LAYOUT_KEY " goes to the next one. The rows below say which this game has.";
    case I_FILTER: return filters::about(filters::named(o.filter));
    case I_ASPECT: case I_ASPECT_BOTTOM: return aspect::about_ds(o.aspect[it == I_ASPECT_BOTTOM], it == I_ASPECT_BOTTOM);
    case I_EDIT: return "The screens are moved, enlarged and turned over the running game, with a picture of your own around them if you like. One of the program's own is copied first.";
    case I_NEW: return "A layout of your own, beginning as this one. It is kept for every game, or only for this one.";
    case I_POINTER:
        return "The right stick moves a pointer over the bottom screen, and ZR touches where it points: for playing " + std::string(k_desktop ? "without the mouse" : "without this console's own touch screen") + ". The left stick's click turns it on and off too.";
    case I_POINTER_SPEED: return "How far the stick takes the pointer. The fast ones are for games that ask for quick strokes over the screen: ZR is let go with the pointer still moving.";
    case I_LID: return "For a game that asks for the DS to be closed, or that saves when it is. Most sleep meanwhile: open it again to go on.";
    case I_SHARE: return "Shows the game on another console that runs Toronja Link, which can play on it too.";
    case I_LOCAL_PLAY:
        return k_desktop ? "The DS's wireless play with others on the same network that run Toronja Loader too, each with the game. From the game's next start."
                         : "The DS's wireless play with other consoles, which must have the same chosen here. Local wireless: from console to console, "
                           "both with this program opened over the same game. Local network: consoles on the same Wi-Fi or cable. From the game's next start.";
    case I_HERE:
        return k_desktop ? "2: the same game twice, side by side, each with its own screens and save. Player 1 has the keyboard and player 2 a controller (with two controllers, one each). They "
                           "meet in the game's own wireless play. The sound is player 1's."
                         : "2: the same game twice on this console, each player with a controller, two screens and a save of their own. They meet in the game's own wireless play. The sound is player 1's.";
    case I_PADS: return "Which controller each player has.";
    case I_LOG: return "How much goes to the game's log. Detailed is for a bug report.";
    case I_LINES: return "Writes the 2D registers of the next frame, line by line, to a file in the game's folder. For a bug report.";
    }
    return "";
}

ui::Screen screen_of(const Menu &m, const Options &o, const World &w, u32 fps) {
    ui::Screen s;
    s.title = ui::plain_name(w.game, 35);
    s.corner = std::to_string(fps) + " FPS   Toronja Loader";
    for (const char *n : k_sections) s.sections.push_back(n);
    s.buttons = {"Back to the game", m.close_asked ? "A again: close" : "Close the game"};
    s.section = m.section, s.item = m.sel, s.in_rows = m.rows;
    s.bg = (ui::S_BG & 0xffffff) | 0xf4000000u;  // (the game shows through, a little)
    s.help = !m.rows ? "A  OK      B  Back to the game" : "Left/Right  Change      B  Back";
    if (m.section >= S_COUNT) {
        s.about.push_back({m.section == B_CLOSE ? "Closes the game. What you haven't saved in the game is lost."
                                                : k_desktop ? "Escape does the same." : "+ and - together, or B, do the same."});
        return s;
    }
    const std::vector<int> items = items_of(m.section, w);
    for (int it : items) {
        ui::Row r;
        r.label = label_of(it, w), r.value = value_of(it, m, o, w);
        s.rows.push_back(r);
    }
    const int at = items[(size_t)(m.rows ? std::clamp(m.sel, 0, (int)items.size() - 1) : 0)];
    s.about.push_back({about_of(at, o, w)});
    if (at == I_FILTER && w.filter_refused) s.about.push_back({"This one couldn't be compiled: the game's log.txt says why.", ui::S_WARN});
    else if (const int f = at == I_FILTER ? filters::named(o.filter) : 0; f > 0) {
        if (const std::string t = filters::warning(f, filters::FOR_DS); !t.empty()) s.about.push_back({t, ui::S_WARN});
        bool near_limit;
        if (const std::string t = filters::measured(w.ms_filter, w.ms_all, near_limit); !t.empty()) s.about.push_back({t, near_limit ? ui::S_WARN : ui::S_TEXT});
    }
    if ((at == I_LOCAL_PLAY || (at == I_HERE && w.seats > 1)) && !w.link.empty()) s.about.push_back({w.link, ui::S_TEXT});
    return s;
}
}  // namespace

void menu_opened(Menu &m) {
    m = {};
    m.open = true;
}

int menu_input(Menu &m, Options &o, World &w, u64 down, int tx, int ty) {
    int ch = NONE;
    const u64 k_up = HidNpadButton_Up | HidNpadButton_StickLUp, k_down = HidNpadButton_Down | HidNpadButton_StickLDown,
              k_left = HidNpadButton_Left | HidNpadButton_StickLLeft, k_right = HidNpadButton_Right | HidNpadButton_StickLRight;
    if (tx >= 0) {
        const ui::Hit h = ui::hit(screen_of(m, o, w, 0), tx, ty);
        if (h.kind != ui::Hit::NONE) ch |= SHOWN;
        if (h.kind != ui::Hit::NONE && !(h.kind == ui::Hit::ROW && m.rows && m.sel == h.index)) m.restore_asked = false;
        switch (h.kind) {
        case ui::Hit::BACK: down |= HidNpadButton_B; break;
        case ui::Hit::SECTION: m.section = h.index, m.rows = false, m.sel = 0, m.close_asked = false; break;
        case ui::Hit::BUTTON:
            if (m.section != B_RESUME + h.index) m.close_asked = false;
            m.section = B_RESUME + h.index, m.rows = false, down |= HidNpadButton_A;
            break;
        case ui::Hit::ROW:
            m.close_asked = false;
            if (m.rows && m.sel == h.index) down |= h.step < 0 ? HidNpadButton_Left : HidNpadButton_A;
            else if (h.step) down |= h.step < 0 ? HidNpadButton_Left : HidNpadButton_Right;
            m.rows = true, m.sel = h.index;
            break;
        default: break;
        }
    }
    if (down & (k_up | k_down | k_left | k_right | HidNpadButton_A | HidNpadButton_B)) ch |= SHOWN;  // (drawn again now, not at the next second)
    const std::vector<int> items = items_of(m.section, w);
    const int n = (int)items.size();
    bool close = false;
    int step = 0;
    if (!m.rows) {
        if (down & (k_up | k_down)) {
            m.section = (m.section + (down & k_up ? B_END - 1 : 1)) % B_END;
            m.sel = 0, m.close_asked = m.restore_asked = false;
        } else if (down & HidNpadButton_B) {
            close = true;
        } else if (m.section == B_RESUME) {
            close = down & HidNpadButton_A;
        } else if (m.section == B_CLOSE) {
            if (down & HidNpadButton_A) {
                if (m.close_asked) ch |= QUIT;
                m.close_asked = true;
            }
        } else if (down & (HidNpadButton_A | k_right)) {
            m.rows = true, m.sel = 0;
        }
    } else {
        m.sel = std::clamp(m.sel, 0, n - 1);
        if (down & (k_up | k_down)) m.sel = (m.sel + (down & k_up ? n - 1 : 1)) % n, m.restore_asked = false;
        else if (down & HidNpadButton_B) m.rows = false, m.restore_asked = false;
        else step = down & k_left ? -1 : (down & (k_right | HidNpadButton_A)) ? 1 : 0;
    }
    if (step) {
        const int it = items[(size_t)m.sel], layouts = layouts::count();
        switch (it) {
        case I_FPS: o.show_fps = !o.show_fps; break;
        case I_RES: o.show_res = !o.show_res; break;
        case I_STATS: o.show_stats = !o.show_stats; break;
        case I_LANGUAGE: o.language = (o.language + 1 + step + 7) % 7 - 1; break;
        case I_RESTORE:
            if (down & HidNpadButton_A) {
                if (m.restore_asked) {
                    const int core = o.geometry_core;
                    o = Options{}, o.geometry_core = core;  // (that one isn't in the menu)
                    ch |= SCALE | LAYOUT | LOG | OUTPUT | FILTER;
                }
                m.restore_asked = !m.restore_asked;
            }
            break;
        case I_RES_HANDHELD:
        case I_RES_DOCKED: {
            int &r = it == I_RES_DOCKED ? (w.seats > 1 ? o.two_res_docked : o.res_docked) : w.seats > 1 ? o.two_res_handheld : o.res_handheld;
            r = (r - 1 + step + k_scales) % k_scales + 1, ch |= SCALE;
            break;
        }
        case I_OUTPUT: o.output = output::step(o.output, step), ch |= OUTPUT; break;
        case I_FILTER: o.filter = filters::list()[(size_t)filters::next(filters::named(o.filter), step)].file, ch |= FILTER; break;
        case I_ASPECT:
        case I_ASPECT_BOTTOM: {
            int &a = o.aspect[it == I_ASPECT_BOTTOM];
            a = (a + aspect::k_ds + step) % aspect::k_ds, ch |= LAYOUT;
            break;
        }
        case I_LAYOUT:
            if (w.seats > 1) o.two_layout = (o.two_layout + k_two + step) % k_two;
            else o.layout = layouts::step_shown(o.layout, step, o.r3_layouts);
            ch |= LAYOUT;
            break;
        case I_EDIT: if (down & HidNpadButton_A) ch |= EDIT; break;
        case I_NEW: if (down & HidNpadButton_A) ch |= NEW; break;
        case I_POINTER: o.pointer = !o.pointer; break;
        case I_POINTER2: o.pointer2 = !o.pointer2; break;
        case I_HERE:
            if ((w.seats == 1 && step > 0) || (w.seats > 1 && (step < 0 || down & HidNpadButton_A))) ch |= SEATS;
            break;
        case I_PADS: if (down & HidNpadButton_A) ch |= PADS; break;
        case I_POINTER_SPEED: o.pointer_speed = (o.pointer_speed + 3 + step) % 3; break;
        case I_LID: w.lid = !w.lid; break;
        case I_SHARE: w.share = (w.share + 3 + step) % 3, ch |= SHARE; break;
        case I_LOCAL_PLAY: o.local_play = k_desktop ? (o.local_play ? 0 : 2) : (o.local_play + step + 3) % 3; break;
        case I_LOG: o.detailed_log = !o.detailed_log, ch |= LOG; break;
        case I_LINES:
            if (down & HidNpadButton_A) ch |= LINES, close = true;
            break;
        default:
            if (it >= I_R3_BASE) {
                const unsigned bit = 1u << (it - I_R3_BASE), all = layouts >= 32 ? ~0u : (1u << layouts) - 1;
                if ((o.r3_layouts & ~bit) & all) o.r3_layouts ^= bit;  // (one at least stays on)
            }
        }
    }
    if (close) m.open = false, ch |= CLOSED;
    return ch;
}

// ---------------------------------------------------------------- the picture
namespace {
constexpr u32 TEXT = 0xffe8e8e8u, WARN = 0xff60ffffu;

void rect(Picture &p, int x, int y, int w, int h, u32 c) {
    for (int j = std::max(0, y); j < std::min(720, y + h); j++)
        for (int i = std::max(0, x); i < std::min(1280, x + w); i++) p.px[j * 1280 + i] = c;
    p.x0 = std::min(p.x0, std::max(0, x)), p.y0 = std::min(p.y0, std::max(0, y));
    p.x1 = std::max(p.x1, std::min(1280, x + w)), p.y1 = std::max(p.y1, std::min(720, y + h));
}
void text(Picture &p, int x, int y, const char *s, u32 c) {
    const int n = (int)strlen(s);
    p.x0 = std::min(p.x0, std::max(0, x)), p.y0 = std::min(p.y0, std::max(0, y));
    p.x1 = std::max(p.x1, std::min(1280, x + 16 * n)), p.y1 = std::max(p.y1, std::min(720, y + 16));
    for (; *s; s++, x += 16) {
        const u16 *g = (const u16 *)default_font_bin + 16 * (u8)*s;
        for (int j = 0; j < 16; j++)
            for (int i = 0; i < 16; i++)
                if (g[j] & (0x8000 >> i) && x + i >= 0 && x + i < 1280 && y + j >= 0 && y + j < 720) p.px[(y + j) * 1280 + x + i] = c;
    }
}

// "Press + and - together for the menu" along the bottom at the start, over a shade that fades upwards (as over a 3DS game)
void hint(Picture &p, int off) {
    constexpr int k_high = 132, k_r = 13;
    const int top = 720 - k_high + off;
    for (int y = std::max(top, 0); y < 720; y++) {
        const int a = std::min(200, (y - top) * (y - top) * 200 / (k_high * k_high) + (y - top) * 60 / k_high);
        for (int x = 0; x < 1280; x++) p.px[y * 1280 + x] = (u32)a << 24;
    }
    p.x0 = 0, p.x1 = 1280, p.y0 = std::min(p.y0, top), p.y1 = 720;
    static const char *const k_part[3] = {k_desktop ? "Press Escape, or" : "Press", "and", k_desktop ? "together, for the menu" : "together for the menu"};
    const int w = ((int)strlen(k_part[0]) + (int)strlen(k_part[1]) + (int)strlen(k_part[2])) * 16 + 4 * 14 + 2 * 27, y = 720 - 44 + off;
    constexpr u32 k_text = 0xd8f0f0f0u, k_disc = 0xe0f0f0f0u, k_sign = 0xff202020u;
    int x = (1280 - w) / 2;
    auto word = [&](const char *t) { text(p, x, y, t, k_text), x += (int)strlen(t) * 16 + 14; };
    auto button = [&](bool plus) {  // a button's sign: a light disc with a dark + or - in it
        for (int j = -k_r; j <= k_r; j++)
            for (int i = -k_r; i <= k_r; i++) {
                const int px = x + k_r + i, py = y + 8 + j;
                if (i * i + j * j > k_r * k_r + k_r || py >= 720) continue;
                p.px[py * 1280 + px] = (abs(j) <= 1 && abs(i) <= 7) || (plus && abs(i) <= 1 && abs(j) <= 7) ? k_sign : k_disc;
            }
        x += 27 + 14;
    };
    word(k_part[0]), button(true), word(k_part[1]), button(false), word(k_part[2]);
}
}  // namespace

void draw(Picture &p, const Options &o, const Readings &r, const Menu &m, const World &w, int scale, const Notes &n, layout_editor::Editor *editor) {
    for (int j = p.y0; j < p.y1; j++) memset(&p.px[j * 1280 + p.x0], 0, (p.x1 - p.x0) * 4);
    p.x0 = 1280, p.y0 = 720, p.x1 = 0, p.y1 = 0;
    static u32 versions = 0;  // (one count for every picture: they take turns, and the GPU copies one whose number it hasn't seen)
    p.version = ++versions;
    int y = 8;
    auto line = [&](const char *t, u32 c) {
        rect(p, 8, y, (int)strlen(t) * 16 + 16, 22, 0x90000000u);
        text(p, 16, y + 3, t, c);
        y += 22;
    };
    char b[64];
    if (o.show_fps && !m.open) {  // (the menu has the frame rate in its corner)
        if (r.game_fps && r.game_fps + 2 < r.fps) snprintf(b, sizeof b, "%u FPS (game %u)", r.fps, r.game_fps);
        else snprintf(b, sizeof b, "%u FPS", r.fps);
        rect(p, 8, y, (int)strlen(b) * 16 + 16, 24, 0xa0000000u);
        text(p, 16, y + 4, b, r.fps >= 58 ? 0xff60ff60u : r.fps >= 45 ? WARN : 0xff6060ffu);
        y += 26;
    }
    if (o.show_res && !m.open) {
        if (scale) snprintf(b, sizeof b, "3D %dx %dx%d", scale, 256 * scale, 192 * scale);
        else snprintf(b, sizeof b, "3D 1x 256x192 (CPU)");
        line(b, TEXT);
    }
    if (o.show_stats && !m.open) {
        for (int c = 0; c < 3; c++) {
            if (r.cpu[c] < 0) continue;
            // (with the GPU's 3D, core 1 draws the bottom screen's 2D in place of the CPU's 3D)
            static const char *const k_what[3] = {"game", "3D, sound", "2D"}, *const k_two_what[3] = {"player 1", "player 2, sound", "2D"};
            const char *what = w.seats > 1 ? k_two_what[c] : c == 1 && scale ? "2D, sound" : c == 2 && scale ? "2D" : k_what[c];
            if (c == 0 && r.mhz[0]) snprintf(b, sizeof b, "CPU %4u MHz", r.mhz[0]), line(b, TEXT);
            snprintf(b, sizeof b, " core %d %3d%% (%s)", c, r.cpu[c], what);
            line(b, r.cpu[c] >= 90 ? WARN : TEXT);
        }
        if (r.mhz[1] && r.gpu >= 0) snprintf(b, sizeof b, "GPU %4u MHz %3d%%", r.mhz[1], r.gpu);
        else if (r.gpu >= 0) snprintf(b, sizeof b, "GPU %3d%%", r.gpu);
        else b[0] = 0;
        if (*b) line(b, r.gpu >= 90 ? WARN : TEXT);
        if (r.ram >= 0) {
            snprintf(b, sizeof b, "RAM %llu/%llu MB", (unsigned long long)(r.ram_used >> 20), (unsigned long long)(r.ram_total >> 20));
            if (r.mhz[2]) snprintf(b + strlen(b), sizeof b - strlen(b), " %u MHz", r.mhz[2]);
            line(b, r.ram >= 90 ? WARN : TEXT);
        }
    }
    if (w.lid && !m.open) {
        static const char *const k_lid[2] = {"The DS's lid is closed", "To open it: + and - together, Controls"};
        rect(p, 640 - 320, 8, 640, 58, 0xd0000000u);
        for (int i = 0; i < 2; i++) text(p, 640 - (int)strlen(k_lid[i]) * 8, 17 + i * 24, k_lid[i], TEXT);
    }
    if (n.toast) {  // the layout the right stick changed to, or that local play begins
        const std::string t = ui::plain_name(n.toast, 60);
        const int tw = (int)t.size() * 16 + 32;
        rect(p, 1280 - 16 - tw, 12, tw, 40, 0xc0000000u);
        text(p, 1280 - tw, 24, t.c_str(), 0xffffffffu);
    }
    if (n.hint >= 0) hint(p, n.hint);
    for (const Notes::Pointer &at : n.pointer) {  // the pointers: a ring with a dot in it, filled while it touches
        if (at.x < 0) continue;
        ui::Canvas c{p.px, 1280};
        rect(p, at.x - 12, at.y - 12, 24, 24, 0);
        c.round_rect(at.x - 12, at.y - 12, 24, 24, 12, 0xe0202020u);
        c.round_rect(at.x - 10, at.y - 10, 20, 20, 10, at.touching ? 0xff40c8ffu : &at == n.pointer ? 0xf0ffffffu : 0xf0ffd070u);  // (the second's is blue)
        if (!at.touching) c.round_rect(at.x - 6, at.y - 6, 12, 12, 6, 0x60202020u), c.rect(at.x - 1, at.y - 1, 2, 2, 0xffffffffu);
    }
    if (editor) {
        ui::Canvas c{p.px, 1280};
        editor->draw(c);
        p.x0 = p.y0 = 0, p.x1 = 1280, p.y1 = 720;
    }
    if (m.open) {
        ui::Canvas c{p.px, 1280};
        ui::draw(c, screen_of(m, o, w, r.fps));
        p.x0 = p.y0 = 0, p.x1 = 1280, p.y1 = 720;
    }
    if (n.closing_in > 0) {  // + and - held: the count, over everything
        snprintf(b, sizeof b, "Closing the game in %d s (keep holding + and -)", n.closing_in);
        const int bw = (int)strlen(b) * 16 + 40, x = (1280 - bw) / 2;
        rect(p, x, 720 - 120, bw, 44, 0xf0102080u);
        text(p, x + 20, 720 - 106, b, 0xffffffffu);
    }
}

}  // namespace dsov
