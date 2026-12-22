// The overlay and the options menu of a DS game (overlay.h): read like the 3DS games' (port/switch/frontend_switch.cpp), drawn in
// libnx's console font (16x16, a bit a pixel) into a picture of its own, laid over the screens by the presenter.
#include "overlay.h"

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
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char key[48];
        int v;
        if (sscanf(line, " %47[a-z_] = %d", key, &v) != 2) continue;
        const std::string k = key;
        if (k == "show_fps") o.show_fps = v != 0;
        else if (k == "show_res") o.show_res = v != 0;
        else if (k == "show_stats") o.show_stats = v != 0;
        else if (k == "res_handheld") o.res_handheld = std::clamp(v, 1, 6);
        else if (k == "res_docked") o.res_docked = std::clamp(v, 1, 6);
        else if (k == "detailed_log") o.detailed_log = v != 0;
        else if (k == "layout") o.layout = std::max(v, 0);
        else if (k == "geometry_core") o.geometry_core = std::clamp(v, -1, 2);
    }
    fclose(f);
    return o;
}

void save_options(const std::string &path, const Options &o) {
    FILE *f = fopen(path.c_str(), "w");
    if (!f) return;
    fprintf(f, "# a DS game's options (its menu: + and - together)\n");
    fprintf(f, "show_fps = %d\nshow_res = %d\nshow_stats = %d\n", o.show_fps, o.show_res, o.show_stats);
    fprintf(f, "res_handheld = %d\nres_docked = %d\ndetailed_log = %d\nlayout = %d\n", o.res_handheld, o.res_docked, o.detailed_log,
            o.layout);
    fprintf(f, "geometry_core = %d\n", o.geometry_core);
    fclose(f);
}

int wanted_scale(const Options &o) {
    return appletGetOperationMode() == AppletOperationMode_Console ? o.res_docked : o.res_handheld;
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
    const u64 heap = (u64)(fake_heap_end - fake_heap_start), arena = mallinfo().arena;
    if (used >= heap && arena <= heap) used = used - heap + arena;
    r.ram_used = used, r.ram_total = total;
    r.ram = total ? (int)std::min<u64>(100, used * 100 / total) : -1;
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
}

void read_slow(Readings &r) {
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
}

// ---------------------------------------------------------------- the menu
namespace {
enum Row { R_FPS, R_RES, R_STATS, R_RES_HANDHELD, R_RES_DOCKED, R_LAYOUT, R_LOG, R_QUIT, R_COUNT };
const char *const k_rows[R_COUNT] = {"Show FPS", "Show the 3D's resolution", "Show CPU, GPU and RAM", "3D resolution (handheld)",
                                     "3D resolution (docked)", "Screen layout (R3)", "Detailed log", "Close the game"};
}  // namespace

int menu_input(Menu &m, Options &o, u64 down, int layouts) {
    int ch = NONE;
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) m.sel = (m.sel + R_COUNT - 1) % R_COUNT;
    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) m.sel = (m.sel + 1) % R_COUNT;
    int step = 0;
    if (down & (HidNpadButton_Right | HidNpadButton_StickLRight | HidNpadButton_A)) step = 1;
    if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) step = -1;
    if (step) {
        switch (m.sel) {
        case R_FPS: o.show_fps = !o.show_fps; break;
        case R_RES: o.show_res = !o.show_res; break;
        case R_STATS: o.show_stats = !o.show_stats; break;
        case R_RES_HANDHELD: o.res_handheld = (o.res_handheld - 1 + step + 6) % 6 + 1, ch |= SCALE; break;
        case R_RES_DOCKED: o.res_docked = (o.res_docked - 1 + step + 6) % 6 + 1, ch |= SCALE; break;
        case R_LAYOUT: o.layout = (o.layout + step + layouts) % std::max(layouts, 1), ch |= LAYOUT; break;
        case R_LOG: o.detailed_log = !o.detailed_log, ch |= LOG; break;
        case R_QUIT:
            if (down & HidNpadButton_A) ch |= QUIT;
            break;
        }
    }
    if (down & HidNpadButton_B) m.open = false, ch |= CLOSED;
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_Down | HidNpadButton_StickLDown)) ch |= SHOWN;
    if (step) ch |= SHOWN;  // (the selection moved, or a value changed: drawn again now, not at the next second)
    return ch;
}

// ---------------------------------------------------------------- the picture
namespace {
constexpr u32 PANEL = 0xd8201810u, TEXT = 0xffe8e8e8u, DIM = 0xff909090u, HI = 0xff40c8ffu, WARN = 0xff60ffffu;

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
}  // namespace

void draw(Picture &p, const Options &o, const Readings &r, const Menu &m, int scale, const char *layout_name, int closing_in) {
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
    if (o.show_fps) {
        if (r.game_fps && r.game_fps + 2 < r.fps) snprintf(b, sizeof b, "%u FPS (game %u)", r.fps, r.game_fps);
        else snprintf(b, sizeof b, "%u FPS", r.fps);
        rect(p, 8, y, (int)strlen(b) * 16 + 16, 24, 0xa0000000u);
        text(p, 16, y + 4, b, r.fps >= 58 ? 0xff60ff60u : r.fps >= 45 ? WARN : 0xff6060ffu);
        y += 26;
    }
    if (o.show_res) {
        if (scale) snprintf(b, sizeof b, "3D %dx %dx%d", scale, 256 * scale, 192 * scale);
        else snprintf(b, sizeof b, "3D 1x 256x192 (CPU)");
        line(b, TEXT);
    }
    if (o.show_stats) {
        for (int c = 0; c < 3; c++) {
            if (r.cpu[c] < 0) continue;
            // (with the GPU's 3D, core 1 draws the bottom screen's 2D in place of the CPU's 3D)
            static const char *const k_what[3] = {"game", "3D, sound", "2D"};
            const char *what = c == 1 && scale ? "2D bottom, sound" : c == 2 && scale ? "2D top" : k_what[c];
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
    if (closing_in > 0) {
        snprintf(b, sizeof b, "Closing the game in %d s (let go to stay)", closing_in);
        const int w = (int)strlen(b) * 16 + 32;
        rect(p, (1280 - w) / 2, 330, w, 40, PANEL);
        text(p, (1280 - w) / 2 + 16, 342, b, WARN);
    }
    if (!m.open) return;
    const int w = 880, h = 64 + R_COUNT * 34 + 56, x = (1280 - w) / 2, y0 = (720 - h) / 2;
    rect(p, x, y0, w, h, PANEL);
    text(p, x + 24, y0 + 20, "Options", HI);
    for (int i = 0; i < R_COUNT; i++) {
        const int ry = y0 + 64 + i * 34;
        if (i == m.sel) rect(p, x + 12, ry - 6, w - 24, 30, 0xe0603020u);
        text(p, x + 32, ry, k_rows[i], i == m.sel ? 0xffffffffu : TEXT);
        char v[48] = "";
        switch (i) {
        case R_FPS: strcpy(v, o.show_fps ? "On" : "Off"); break;
        case R_RES: strcpy(v, o.show_res ? "On" : "Off"); break;
        case R_STATS: strcpy(v, o.show_stats ? "On" : "Off"); break;
        case R_RES_HANDHELD: snprintf(v, sizeof v, "%dx %dx%d", o.res_handheld, 256 * o.res_handheld, 192 * o.res_handheld); break;
        case R_RES_DOCKED: snprintf(v, sizeof v, "%dx %dx%d", o.res_docked, 256 * o.res_docked, 192 * o.res_docked); break;
        case R_LAYOUT: snprintf(v, sizeof v, "%.20s", layout_name ? layout_name : ""); break;
        case R_LOG: strcpy(v, o.detailed_log ? "On" : "Off"); break;
        case R_QUIT: strcpy(v, "A"); break;
        }
        text(p, x + w - 32 - 16 * (int)strlen(v), ry, v, i == m.sel ? HI : DIM);
    }
    text(p, x + 24, y0 + h - 36, "Up/Down choose, Left/Right change, B close", DIM);
}

}  // namespace dsov
