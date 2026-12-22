// A DS game on a Switch: the game's card image from sdmc:/3ds-nx/games/<name>/rom.nds, its two screens laid out in the 1280x720
// picture (the layouts of layouts.txt, turned ones too), the buttons and the touch screen, and its save beside it. + and - together:
// the options (overlay.cpp: frames a second, the loads, the 3D's resolution); held 6 seconds, the game closes.
#include <switch.h>

#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <vector>

#include <atomic>
#include "process_switch.h"
#include "../ds.h"
#include "present_dk.h"
#include "audio.h"
#include "overlay.h"

#ifndef DS_GAME_NAME
#define DS_GAME_NAME "game"
#endif

using namespace ds;
#ifdef DS_PROF
namespace ds {
extern double prof_ms[8];
extern unsigned long long prof_n[4];
}
static u64 steps0;
#endif

namespace {

struct Rect {
    int x, y, w, h;
    bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};
struct Item {
    int screen;  // 0 top, 1 bottom
    Rect r;
    int opacity = 100;
    int turn = 0;  // quarter turns clockwise
    void to_screen(int px, int py, int *sx, int *sy) const {
        const int u = px - r.x, v = py - r.y;
        int x, y;
        switch (turn & 3) {
        case 1: x = v * 256 / r.h, y = (r.w - 1 - u) * 192 / r.w; break;
        case 2: x = (r.w - 1 - u) * 256 / r.w, y = (r.h - 1 - v) * 192 / r.h; break;
        case 3: x = (r.h - 1 - v) * 256 / r.h, y = u * 192 / r.w; break;
        default: x = u * 256 / r.w, y = v * 192 / r.h;
        }
        *sx = std::clamp(x, 0, 255), *sy = std::clamp(y, 0, 191);
    }
};
struct Layout {
    std::string name;
    std::vector<Item> items;
};

// the layouts every game has: the DS's screens are both 256x192 (4:3)
std::vector<Layout> built_in() {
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

void load_layouts(std::vector<Layout> &t, const std::string &path) {
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[256];
    Layout *cur = nullptr;
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#');
        if (h) *h = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        std::string key = line, val = eq + 1;
        auto trim = [](std::string &s) {
            while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
            size_t i = 0;
            while (i < s.size() && isspace((unsigned char)s[i])) i++;
            s = s.substr(i);
        };
        trim(key), trim(val);
        if (key == "layout") {
            if (t.size() >= 24) break;
            t.push_back({val.substr(0, 24), {}});
            cur = &t.back();
        } else if (cur && (key == "top" || key == "bottom")) {
            Rect r{};
            int op = 100, deg = 0;
            if (sscanf(val.c_str(), "%d %d %d %d %d %d", &r.x, &r.y, &r.w, &r.h, &op, &deg) >= 4 && r.w >= 12 && r.h >= 12 && r.x >= 0 &&
                r.y >= 0 && r.x + r.w <= 1280 && r.y + r.h <= 720 && cur->items.size() < 8)
                cur->items.push_back({key == "bottom" ? 1 : 0, r, std::clamp(op, 10, 100), ((deg % 360 + 360) % 360 + 45) / 90 % 4});
        }
    }
    fclose(f);
    t.erase(std::remove_if(t.begin(), t.end(), [](const Layout &l) { return l.items.empty(); }), t.end());
}

// an item's picture: for each column of it an index into the screen, and for each row another; the pixel is src[col[u] + row[v]]
// (a turn of a quarter swaps which of the two the screen's x and y come from, so it is a sum either way: no division a pixel)
struct Tables {
    std::vector<u32> col, row;
};
Tables tables_for(const Item &it) {
    Tables tb;
    const Rect &r = it.r;
    tb.col.resize(r.w), tb.row.resize(r.h);
    int sx, sy, sx0, sy0;
    it.to_screen(r.x, r.y, &sx0, &sy0);
    for (int u = 0; u < r.w; u++) {
        it.to_screen(r.x + u, r.y, &sx, &sy);
        tb.col[u] = (it.turn & 1) ? (u32)(sy * 256) : (u32)sx;
    }
    for (int v = 0; v < r.h; v++) {
        it.to_screen(r.x, r.y + v, &sx, &sy);
        tb.row[v] = (it.turn & 1) ? (u32)sx : (u32)(sy * 256);
    }
    return tb;
}

void blit(const u32 *src, const Item &it, const Tables &tb, u32 *fb, u32 stride) {
    const Rect &r = it.r;
    const u32 a = (u32)it.opacity * 256 / 100, ia = 256 - a;
    const u32 *col = tb.col.data();
    for (int y = 0; y < r.h; y++) {
        u32 *dst = fb + (size_t)(r.y + y) * stride + r.x;
        const u32 *s0 = src + tb.row[y];
        if (it.opacity >= 100) {
            for (int x = 0; x < r.w; x++) dst[x] = s0[col[x]] | 0xff000000u;  // (alpha 0 marks the 3D's own pixels)
            continue;
        }
        for (int x = 0; x < r.w; x++) {
            const u32 s = s0[col[x]], d = dst[x];
            const u32 rb = (((s & 0xff00ff) * a + (d & 0xff00ff) * ia) >> 8) & 0xff00ff;
            const u32 g = (((s & 0x00ff00) * a + (d & 0x00ff00) * ia) >> 8) & 0x00ff00;
            dst[x] = rb | g | 0xff000000u;
        }
    }
}

// The picture is put together on another core, while this one runs the next frame: it scales the two screens the renderer drew
// and waits for the display. A frame done before the last is shown waits for it, which keeps the game at 60.
struct Presenter {
    Framebuffer fb;
    Thread thread;
    Semaphore ready, free_;
    u32 screens[2][2][256 * 192];  // (two pictures: the renderer draws one while the other is scaled)
    int shown = 0;
    u32 aux[2][2][256 * 192];  // how the 3D takes part in each pixel (gpu2d_render), for the GPU's mix
    u32 serial3d[2] = {0, 0};  // each picture's 3D polygons (gpu3d_snapshot), for the GPU to draw larger
    const Layout *lay = nullptr;
    std::vector<Tables> tables;
    const Layout *tables_for_lay = nullptr;
    int clears = 2;
    bool dk = false;  // the GPU puts the screens in the picture (present_dk.cpp); else the CPU scales them into fb
    volatile bool quit = false;
    dsov::Picture *volatile ov = nullptr;  // the overlay to lay over (null: none)
    volatile u32 shown_n = 0;               // (pictures shown, for the frame rate)
    u64 ns_wait = 0, ns_blit = 0;  // (for the log: waiting for a buffer of the display, and scaling)
};

// the overlay, blended into the CPU's picture (where it isn't clear)
void blend_overlay(const dsov::Picture &o, u32 *px, u32 stride) {
    for (int y = o.y0; y < o.y1; y++)
        for (int x = o.x0; x < o.x1; x++) {
            const u32 s = o.px[y * 1280 + x], a = s >> 24;
            if (!a) continue;
            u32 &d = px[y * stride + x];
            const u32 ia = 255 - a;
            const u32 rb = (((s & 0xff00ff) * a + (d & 0xff00ff) * ia) >> 8) & 0xff00ff;
            const u32 g = (((s & 0x00ff00) * a + (d & 0x00ff00) * ia) >> 8) & 0x00ff00;
            d = rb | g | 0xff000000u;
        }
}

void present_main(void *arg) {
    Presenter &p = *(Presenter *)arg;
    for (;;) {
        semaphoreWait(&p.ready);
        if (p.quit) break;
        dsov::core_tick(1);
        p.shown_n++;
        const dsov::Picture *ov = p.ov;
        const Layout &lay = *p.lay;
        if (p.dk) {
            dsdk::Quad q[8];
            int n = 0;
            for (const Item &it : lay.items)
                if (n < 8) q[n++] = {it.screen, it.r.x, it.r.y, it.r.w, it.r.h, it.turn, it.opacity};
            const u64 t0 = armGetSystemTick();
            const bool ok = dsdk::frame(p.screens[p.shown], p.aux[p.shown], q, n, gpu3d_snapshot(p.serial3d[p.shown]),
                                        ov && !ov->empty() ? ov->px : nullptr, ov ? ov->version : 0);
            p.ns_wait += armTicksToNs(armGetSystemTick() - t0);
            p.shown ^= 1;
            semaphoreSignal(&p.free_);
            if (!ok) {  // (the GPU stopped: the CPU from here on)
                dsdk::close();
                framebufferCreate(&p.fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
                framebufferMakeLinear(&p.fb);
                p.dk = false, p.tables_for_lay = nullptr;
            }
            continue;
        }
        if (p.tables_for_lay != &lay) {
            p.tables.clear();
            for (const Item &it : lay.items) p.tables.push_back(tables_for(it));
            p.tables_for_lay = &lay;
            p.clears = 2;
        }
        u32 stride;
        const u64 t0 = armGetSystemTick();
        u32 *px = (u32 *)framebufferBegin(&p.fb, &stride);
        const u64 t1 = armGetSystemTick();
        p.ns_wait += armTicksToNs(t1 - t0);
        stride /= 4;
        if (p.clears) {
            p.clears--;
            for (u32 y = 0; y < 720; y++) std::fill(px + y * stride, px + y * stride + 1280, 0xff000000u);
        }
        for (size_t i = 0; i < lay.items.size(); i++) blit(p.screens[p.shown][lay.items[i].screen], lay.items[i], p.tables[i], px, stride);
        if (ov && !ov->empty()) {
            blend_overlay(*ov, px, stride);
            p.clears = 2;  // (what it covered, cleared again once it's gone)
        }
        p.ns_blit += armTicksToNs(armGetSystemTick() - t1);
        framebufferEnd(&p.fb);
        p.shown ^= 1;
        semaphoreSignal(&p.free_);
    }
}

// The 2D picture is drawn on a third core: at the start of each vblank the frame's registers and memory are copied (gpu2d_frame)
// and handed over here, and the main core runs on. Drawn, it goes to the presenter.
struct Renderer {
    Thread thread;
    Semaphore job, job_done;
    Ds *d = nullptr;
    Presenter *pr = nullptr;
    volatile bool quit = false;
    int drawn = 0;  // (which of the presenter's two pictures is next)
    u64 ns = 0, ns_free = 0, ns_help = 0, ns_wait = 0;  // (drawing, waiting for the presenter, the 3D's bands drawn, and the game waiting for this: for the log)
};

// Engine B's lines, on core 1 while core 2 draws engine A's (with deko3d, core 1 draws no 3D: it has the time)
struct Helper2D {
    Thread thread;
    Semaphore job, done;
    const Frame2D *f = nullptr;
    u32 (*out)[256 * 192] = nullptr;
    u32 (*aux)[256 * 192] = nullptr;
    volatile bool quit = false, on = false;
    u64 ns = 0;
};
static Helper2D h2;
void helper2d_main(void *) {
    for (;;) {
        semaphoreWait(&h2.job);
        if (h2.quit) break;
        const u64 t0 = armGetSystemTick();
        gpu2d_render_engine(*h2.f, false, h2.out, h2.aux);
        h2.ns += armTicksToNs(armGetSystemTick() - t0);
        semaphoreSignal(&h2.done);
    }
}

void render_main(void *arg) {
    Renderer &r = *(Renderer *)arg;
    for (;;) {
        semaphoreWait(&r.job);
        if (r.quit) break;
        dsov::core_tick(2);
        gpu2d_capture(*r.d);  // (first: the game may want the bank it goes into)
        // The 3D picture the next frame needs, if the CPU draws it: half of it here, before the wait for the display. Once that is over
        // core 1 has long drawn it all alone, and on a Switch 1 that is most of a frame's time.
        const u64 h0 = armGetSystemTick();
        gpu3d_help();
        const u64 tw = armGetSystemTick();
        r.ns_help += armTicksToNs(tw - h0);
        semaphoreWait(&r.pr->free_);
        const u64 t0 = armGetSystemTick();
        r.ns_free += armTicksToNs(t0 - tw);
        u32 (*aux)[256 * 192] = r.pr->dk ? r.pr->aux[r.drawn] : nullptr;
        if (h2.on && r.d->cpu3d == false) {  // (the two engines at once: B on core 1)
            h2.f = r.d->f2d, h2.out = r.pr->screens[r.drawn], h2.aux = aux;
            semaphoreSignal(&h2.job);
            gpu2d_render_engine(*r.d->f2d, true, r.pr->screens[r.drawn], aux);
            semaphoreWait(&h2.done);
        } else {
            gpu2d_render(*r.d->f2d, r.pr->screens[r.drawn], aux);
        }
        r.pr->serial3d[r.drawn] = r.d->f2d->has3d ? r.d->f2d->serial3d : 0;
        r.drawn ^= 1;
        r.ns += armTicksToNs(armGetSystemTick() - t0);
        semaphoreSignal(&r.job_done);
        semaphoreSignal(&r.pr->ready);
        const u64 h1 = armGetSystemTick();
        gpu3d_help();  // (this core's time to spare, for the 3D picture the next frame needs)
        r.ns_help += armTicksToNs(armGetSystemTick() - h1);
    }
}
void render_wait(void *arg) {
    Renderer &r = *(Renderer *)arg;
    const u64 t0 = armGetSystemTick();
    semaphoreWait(&r.job_done);
    r.ns_wait += armTicksToNs(armGetSystemTick() - t0);
}
void render_ready(void *arg) { semaphoreSignal(&((Renderer *)arg)->job); }

// The 3D picture drawn by the CPU (for the 2D's layers) on core 1, while the next frame runs (Ds::job3d_start)
struct Worker3D {
    Thread thread;
    Semaphore job, done;
    void (*fn)(void *) = nullptr;
    void *arg = nullptr;
    bool quit = false;
    u64 ns = 0, ns_wait = 0;  // (for the log: drawing, and the game waiting for it)
};
void worker3d_main(void *p) {
    Worker3D &w = *(Worker3D *)p;
    for (;;) {
        semaphoreWait(&w.job);
        if (w.quit) break;
        const u64 t0 = armGetSystemTick();
        w.fn(w.arg);
        w.ns += armTicksToNs(armGetSystemTick() - t0);
        semaphoreSignal(&w.done);
    }
}
void worker3d_start(void *p, void (*fn)(void *), void *arg) {
    Worker3D &w = *(Worker3D *)p;
    w.fn = fn, w.arg = arg;
    semaphoreSignal(&w.job);
}
void worker3d_wait(void *p) {
    Worker3D &w = *(Worker3D *)p;
    const u64 t0 = armGetSystemTick();
    semaphoreWait(&w.done);
    w.ns_wait += armTicksToNs(armGetSystemTick() - t0);
}


#ifdef DS_UNIVERSAL
// The NRO with no game inside: the card image is a file of the card, named by the program that started this one ("--game <path>", or
// the path alone) or chosen from a list of the .nds files in the folders below.
const char *const k_folders[] = {"sdmc:/3ds-nx/roms", "sdmc:/roms/nds", "sdmc:/roms/ds", "sdmc:/nds", "sdmc:/roms"};

void find_roms(const std::string &folder, int depth, std::vector<std::string> &out) {
    DIR *dp = opendir(folder.c_str());
    if (!dp) return;
    while (const dirent *e = readdir(dp)) {
        if (e->d_name[0] == '.') continue;
        const std::string p = folder + "/" + e->d_name;
        if (e->d_type == DT_DIR) {
            if (depth > 0) find_roms(p, depth - 1, out);
            continue;
        }
        const size_t n = strlen(e->d_name);
        if (n > 4 && !strcasecmp(e->d_name + n - 4, ".nds") && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
    }
    closedir(dp);
}

std::string file_name(const std::string &path) {
    const size_t s = path.find_last_of("/");
    return s == std::string::npos ? path : path.substr(s + 1);
}

// a folder name from the file's: plain letters and digits, as tools/switch/build_ds.py names a port (so both use the same save)
std::string short_name(const std::string &path) {
    std::string base = file_name(path), out;
    base = base.substr(0, base.rfind('.'));
    int depth = 0;
    for (char c : base) {
        if (c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']') depth -= depth > 0;
        else if (!depth) {
            const char l = (char)tolower((unsigned char)c);
            if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) out += l;
            else if (!out.empty() && out.back() != '-') out += '-';
        }
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    if (out.size() > 32) out.resize(32);
    return out.empty() ? "game" : out;
}

// The room left on the card, in MB (-1: not known)
long free_mb() {
    struct statvfs v = {};
    return statvfs("sdmc:/", &v) ? -1 : (long)((u64)v.f_bavail * v.f_frsize >> 20);
}

#ifndef DS_LIBRARY
// the list: A starts the game, + leaves (an empty path)
std::string choose_rom(PadState &pad) {
    std::vector<std::string> roms;
    for (const char *f : k_folders) find_roms(f, 2, roms);
    std::sort(roms.begin(), roms.end(), [](const std::string &a, const std::string &b) { return strcasecmp(file_name(a).c_str(), file_name(b).c_str()) < 0; });
    consoleInit(nullptr);
    int at = 0, top = 0;
    const int rows = 34;
    const long room = free_mb();
    bool draw = true;
    std::string chosen;
    while (appletMainLoop()) {
        padUpdate(&pad);
        const u64 down = padGetButtonsDown(&pad);
        const int n = (int)roms.size();
        if (down & HidNpadButton_Plus) break;
        if (n && (down & HidNpadButton_A)) {
            chosen = roms[at];
            break;
        }
        if (n && (down & (HidNpadButton_Down | HidNpadButton_StickLDown))) at = (at + 1) % n, draw = true;
        if (n && (down & (HidNpadButton_Up | HidNpadButton_StickLUp))) at = (at + n - 1) % n, draw = true;
        if (n && (down & HidNpadButton_R)) at = std::min(n - 1, at + rows), draw = true;
        if (n && (down & HidNpadButton_L)) at = std::max(0, at - rows), draw = true;
        if (draw) {
            draw = false;
            if (at < top) top = at;
            if (at >= top + rows) top = at - rows + 1;
            printf("\x1b[2J\x1b[1;1H\n  Toronja Loader DS%*s%d/%d\n\n", 50, "", n ? at + 1 : 0, n);
            if (!n)
                printf("  No DS games were found.\n\n  Put your .nds files in the card's roms/nds folder (or 3ds-nx/roms).\n");
            for (int i = top; i < n && i < top + rows; i++) printf("  %s %.72s\n", i == at ? ">" : " ", file_name(roms[i]).c_str());
            if (room >= 0 && room < 64) printf("\x1b[41;1H  \x1b[33mThe card is full (%ld MB free): games can't save. Make some room first.\x1b[0m", room);
            printf("\x1b[43;1H  +  Leave      L R  Page      A  Start");
        }
        consoleUpdate(nullptr);
    }
    consoleExit(nullptr);
    return chosen;
}
#endif
#endif

}  // namespace

#include <unistd.h>
// a step of the start, in the card's log at once: if the console stops there, the log says where
static void started(const char *what) {
    fprintf(stderr, "[start] %s\n", what);
    fflush(stderr);
    fsync(fileno(stderr));
}

extern "C" u32 __nx_applet_exit_mode;  // (libnx's: 1, the process ends with the program)
#ifdef __SWITCH2__
#include <switch2/memory/heap.h>
static size_t heap_size() { return (size_t)heapGetFreeSize(); }  // (its malloc isn't newlib's: fake_heap_* say nothing there)
#else
extern "C" char *fake_heap_start, *fake_heap_end;
static size_t heap_size() { return (size_t)(fake_heap_end - fake_heap_start); }
#endif

#ifdef DS_LIBRARY
// Inside Toronja Loader's NRO (tools/switch/build_switch.py, ds_part), whose list has chosen the file: plays it to its end. Once in a
// process. Returns 1 when the process has had as many games as it should (process_switch.h), 0 otherwise.
extern "C" int ds_play(const char *path) {
#else
int main(int argc, char **argv) {
#endif
    appletLockExit();
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);  // (any controller plays: with one player only, the system puts a second one aside)
    PadState pad;
    padInitializeAny(&pad);
    hidInitializeTouchScreen();
    mkdir("sdmc:/3ds-nx", 0777);
    mkdir("sdmc:/3ds-nx/games", 0777);
    mkdir("sdmc:/3ds-nx/saves", 0777);
    mkdir("sdmc:/3ds-nx/saves/ds", 0777);
#ifdef DS_UNIVERSAL
#ifdef DS_LIBRARY
    const std::string rom = path;
#else
    std::string rom;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc) rom = argv[++i];
        else if (argv[i][0] != '-') rom = argv[i];
    }
    if (!rom.empty() && rom[0] == '/') rom = "sdmc:" + rom;
    if (rom.empty()) rom = choose_rom(pad);
    if (rom.empty()) {
        appletUnlockExit();
        return 0;
    }
#endif
    const std::string name = short_name(rom);
    const std::string dir = "sdmc:/3ds-nx/games/" + name;
    mkdir(dir.c_str(), 0777);
#else
    (void)argc, (void)argv;
    const std::string name = DS_GAME_NAME;
    const std::string dir = "sdmc:/3ds-nx/games/" + name;
    const std::string rom = dir + "/rom.nds";
#endif
    freopen((dir + "/log.txt").c_str(), "w", stderr);
    setvbuf(stderr, nullptr, _IOLBF, 0);

    started("the log is open");
    fprintf(stderr, "[card] %ld MB free\n", free_mb());
    static Ds &d = *new Ds();  // (this and the other large ones: not in the program's own memory, for the times it plays a 3DS game)
    std::string err;
#ifdef DS_JIT
    // (sdmc:/3ds-nx/ds-nojit.txt: the interpreter runs the game, to compare)
    if (FILE *f = fopen("sdmc:/3ds-nx/ds-nojit.txt", "rb")) fclose(f), jit_wanted = false;
#endif
    if (!load_rom(d, rom, &err)) {
        consoleInit(nullptr);
        printf("\n  Toronja Loader\n\n  %s\n  (the game's card image: %s)\n\n  Press + to leave.\n", err.c_str(), rom.c_str());
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            consoleUpdate(nullptr);
        }
        consoleExit(nullptr);
        appletUnlockExit();
        return 0;
    }
    // the card is read as the game asks for it, and the rest meanwhile if there is room (started as an applet there may not be)
    const size_t heap = heap_size();
    d.rom.limit(heap > (1024u << 20) ? ~(size_t)0 : heap > (300u << 20) ? heap - (220u << 20) : (size_t)(64u << 20));
    static std::atomic<bool> rom_stop{false};
    static Thread rom_thread;
    const bool rom_on = R_SUCCEEDED(threadCreate(&rom_thread, [](void *p) {
                            const u64 t0 = armGetSystemTick();
                            ((Ds *)p)->rom.load_rest(rom_stop);
                            fprintf(stderr, "[card] %zu MB in memory after %.1f s%s\n", ((Ds *)p)->rom.size() >> 20,
                                    armTicksToNs(armGetSystemTick() - t0) / 1e9, ((Ds *)p)->rom.fits() ? "" : " (not all: no room)");
                        }, &d, nullptr, 0x10000, 0x3b, 2)) && R_SUCCEEDED(threadStart(&rom_thread));
    d.save_path = "sdmc:/3ds-nx/saves/ds/" + name + ".sav";
    reset(d);
    started("the DS is ready");
    if (dsaudio::open()) d.audio_out = dsaudio::push;
    started("sound");

    std::vector<Layout> layouts = built_in();
    load_layouts(layouts, dir + "/layouts.txt");
    const std::string opt_path = dir + "/options.txt";
    dsov::Options opts = dsov::load_options(opt_path);
    int li = opts.layout % (int)layouts.size();
    auto log_options = [&](const char *why) {
        fprintf(stderr, "[options] %s: 3D resolution %dx handheld, %dx docked; show fps %d, resolution %d, loads %d; layout %s; detailed log %d\n",
                why, opts.res_handheld, opts.res_docked, opts.show_fps, opts.show_res, opts.show_stats, layouts[li].name.c_str(),
                opts.detailed_log);
    };
    log_options("at the start");

    static Presenter &pr = *new Presenter();
    pr.dk = dsdk::open(nwindowGetDefault());
    if (pr.dk) dsdk::set_scale(dsov::wanted_scale(opts));
    if (!pr.dk) {
        framebufferCreate(&pr.fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
        framebufferMakeLinear(&pr.fb);
    }
    started("graphics");
    semaphoreInit(&pr.ready, 0);
    semaphoreInit(&pr.free_, 2);
    // (core 1: the main thread is on core 0)
    threadCreate(&pr.thread, present_main, &pr, nullptr, 0x10000, 0x2c, 1);
    threadStart(&pr.thread);
    pr.lay = &layouts[li];
    static Renderer rn;
    rn.d = &d, rn.pr = &pr;
    semaphoreInit(&rn.job, 0);
    semaphoreInit(&rn.job_done, 1);
    if (R_FAILED(threadCreate(&rn.thread, render_main, &rn, nullptr, 0x10000, 0x2c, 2)))  // (core 2; else wherever there is room)
        threadCreate(&rn.thread, render_main, &rn, nullptr, 0x10000, 0x2c, -2);
    threadStart(&rn.thread);
    d.frame2d_wait = render_wait, d.frame2d_ready = render_ready, d.frame2d_user = &rn;
    semaphoreInit(&h2.job, 0);
    semaphoreInit(&h2.done, 0);
    if (R_SUCCEEDED(threadCreate(&h2.thread, helper2d_main, nullptr, nullptr, 0x10000, 0x2c, 1)) && R_SUCCEEDED(threadStart(&h2.thread)))
        h2.on = true;
    static Worker3D w3;
    semaphoreInit(&w3.job, 0);
    semaphoreInit(&w3.done, 0);
    if (R_SUCCEEDED(threadCreate(&w3.thread, worker3d_main, &w3, nullptr, 0x10000, 0x2c, 1)) && R_SUCCEEDED(threadStart(&w3.thread)))
        d.job3d_start = worker3d_start, d.job3d_wait = worker3d_wait, d.job3d_user = &w3;
    else
        fprintf(stderr, "[3d] its thread couldn't start: the 3D is drawn on the game's core\n");
    // the 3D's geometry (matrices, vertices, lighting) on another core if options.txt asks (geometry_core): the game's core only
    // queues it. Above the 2D and the presenter on whichever core: the game waits for the queue whenever it reads the engine's state,
    // so a geometry thread that had to wait for the 2D's turn held the game up as long (8-9 ms a frame on core 1, measured)
    static Thread geo_thread;
    static bool geo_on = false;
    static int geo_core = opts.geometry_core;
    if (geo_core >= 0) {
        gpu3d_geometry_thread(
            [](void (*run)(void *), void *arg, void *) {
                if (R_SUCCEEDED(threadCreate(&geo_thread, run, arg, nullptr, 0x10000, 0x2b, geo_core)) && R_SUCCEEDED(threadStart(&geo_thread)))
                    geo_on = true;
                else
                    fprintf(stderr, "[3d] the geometry's thread couldn't start\n");
            },
            nullptr);
        if (!geo_on) gpu3d_geometry_stop();  // (on the game's core, then)
    }
    if (geo_on) fprintf(stderr, "[3d] the geometry on its own thread (core %d)\n", geo_core);
    else fprintf(stderr, "[3d] the geometry on the game's core\n");
    u64 last_save = armGetSystemTick();
    u64 fps_t0 = armGetSystemTick(), emu_ns = 0;
    int fps_n = 0;
    // the overlay: two pictures, one drawn while the presenter may be copying the other
    static dsov::Picture *const ovs = new dsov::Picture[2]();
    int ov_back = 0;
    dsov::Menu menu;
    dsov::Readings rd;
    u64 sec_t0 = armGetSystemTick();
    u32 sec_shown0 = 0, sec_swaps0 = 0, secs = 0;
    bool redraw = true;
    u64 combo_t0 = 0;        // + and - held together since (0: not)
    bool combo_used = false;  // (the menu opened or closed by this press already)
    int closing_in = 0;
    int plus_n = 0, minus_n = 0, plus_tap = 0, minus_tap = 0;  // (a lone + or -: the game gets it a few frames late)
    bool quit = false;
    u64 log_t0 = armGetSystemTick();
    int log_frames = 0;

#ifdef DS_RECOMP
    recomp_init(d);  // (the game's ARM9 as C, built with the game)
#endif
    process_games::start();
    started("running");
    while (appletMainLoop()) {
        d.cpu3d = !pr.dk;  // (deko3d draws the 3D: none on the CPU; the CPU's again if the GPU stopped)
        padUpdate(&pad);
        dsov::core_tick(0);
        u64 held = padGetButtons(&pad);
        const u64 down = padGetButtonsDown(&pad);
        // + and - together: the menu, or held, the end
        const bool both = (held & HidNpadButton_Plus) && (held & HidNpadButton_Minus);
        if (both) {
            if (!combo_t0) combo_t0 = armGetSystemTick(), combo_used = false;
            if (!combo_used) {
                combo_used = true;
                menu.open = !menu.open;
                if (!menu.open) dsov::save_options(opt_path, opts), log_options("menu closed");
                redraw = true;
            }
            const u64 held_ms = armTicksToNs(armGetSystemTick() - combo_t0) / 1000000;
            const int left = held_ms >= 1500 ? (int)((6000 - std::min<u64>(held_ms, 6000)) / 1000) + 1 : 0;
            if (left != closing_in) closing_in = left, redraw = true;
            if (held_ms >= 6000) quit = true;
        } else if (combo_t0) {
            combo_t0 = 0;
            if (closing_in) closing_in = 0, redraw = true;
            plus_n = minus_n = 99;  // (what's left held of the two isn't the game's)
        }
        if (quit) break;
        if (menu.open && !both) {
            const int ch = dsov::menu_input(menu, opts, down, (int)layouts.size());
            if (ch) redraw = true;
            if (ch & dsov::QUIT) break;
            if (ch & dsov::SCALE) dsdk::set_scale(dsov::wanted_scale(opts));
            if (ch & dsov::LAYOUT) li = opts.layout % (int)layouts.size(), pr.lay = &layouts[li];
            if (ch & dsov::CLOSED) dsov::save_options(opt_path, opts), log_options("menu closed");
        }
        if (down & HidNpadButton_StickR) {
            li = (li + 1) % (int)layouts.size(), pr.lay = &layouts[li], opts.layout = li;
            dsov::save_options(opt_path, opts);
            redraw = true;
        }
        if (down & HidNpadButton_StickL) {  // the last frame's 2D registers, line by line, into the game's folder (to look into a picture's fault)
            static int dumps;
            char p[512];
            snprintf(p, sizeof p, "%s/lines-%d.txt", dir.c_str(), dumps++);
            if (FILE *t = fopen(p, "w")) {
                for (int y = 0; y < 192; y++)
                    for (int e = 0; e < 2; e++) {
                        fprintf(t, "%3d %c", y, e ? 'B' : 'A');
                        for (int i = 0; i < 0x70; i++) fprintf(t, "%s%02x", i % 4 ? "" : " ", d.f2d->io[y][e][i]);
                        fputc('\n', t);
                    }
                fclose(t);
                fprintf(stderr, "[lines] the 2D registers of a frame in %s\n", p);
            }
        }
        const Layout &lay = layouts[li];
        // a lone + or -: the game's once it has been held a few frames (or, let go sooner, for a few frames after), so that pressing
        // both to open the menu doesn't press START or SELECT
        auto lone = [&](u64 bit, int &n, int &tap) {
            if (held & bit) {
                if (n < 50) n++;
                if (n < 4 || n == 99) held &= ~bit;
            } else {
                if (n > 0 && n < 4) tap = 4;
                n = 0;
                if (tap > 0) tap--, held |= bit;
            }
        };
        if (!both) lone(HidNpadButton_Plus, plus_n, plus_tap), lone(HidNpadButton_Minus, minus_n, minus_tap);
        if (both || menu.open) held = 0;  // (the menu's buttons aren't the game's)

        // buttons: active low, as KEYINPUT has them
        u16 keys = 0x3ff;
        u8 ext = 0x7f;
        auto key = [&](u64 sw, int bit) {
            if (held & sw) keys &= (u16)~(1u << bit);
        };
        key(HidNpadButton_A, 0), key(HidNpadButton_B, 1), key(HidNpadButton_Minus, 2), key(HidNpadButton_Plus, 3);
        key(HidNpadButton_Right | HidNpadButton_StickLRight, 4), key(HidNpadButton_Left | HidNpadButton_StickLLeft, 5);
        key(HidNpadButton_Up | HidNpadButton_StickLUp, 6), key(HidNpadButton_Down | HidNpadButton_StickLDown, 7);
        key(HidNpadButton_R | HidNpadButton_ZR, 8), key(HidNpadButton_L | HidNpadButton_ZL, 9);
        if (held & HidNpadButton_X) ext &= ~1;
        if (held & HidNpadButton_Y) ext &= ~2;
        d.keyinput = keys;
        d.extkeyin = ext;
        // the touch screen, where a bottom screen is drawn (the last drawn on top)
        d.touching = false;
        HidTouchScreenState ts{};
        if (!menu.open && hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
            const int px = (int)ts.touches[0].x, py = (int)ts.touches[0].y;
            for (size_t i = lay.items.size(); i-- > 0;) {
                const Item &it = lay.items[i];
                if (it.screen != 1 || !it.r.contains(px, py)) continue;
                int sx, sy;
                it.to_screen(px, py, &sx, &sy);
                d.touching = true, d.touch_x = (u16)sx, d.touch_y = (u16)sy;
                break;
            }
        }

        const u64 e0 = armGetSystemTick();
#ifdef DS_RECOMP
        recomp_frame(d);
#else
        run_frame(d);
#endif
        emu_ns += armTicksToNs(armGetSystemTick() - e0);
        // once a second: the readings, and the overlay drawn again if it shows any
        const bool shows = opts.show_fps || opts.show_res || opts.show_stats;
        if (armTicksToNs(armGetSystemTick() - sec_t0) >= 1000000000ull) {
            const double s_ = armTicksToNs(armGetSystemTick() - sec_t0) / 1e9;
            const u32 shown = pr.shown_n, swaps = d.swaps3d;
            rd.fps = (u32)((shown - sec_shown0) / s_ + 0.5), rd.game_fps = (u32)((swaps - sec_swaps0) / s_ + 0.5);
            sec_shown0 = shown, sec_swaps0 = swaps, sec_t0 = armGetSystemTick();
            dsov::read(rd, opts.show_stats || secs % 10 == 0);
            if (secs % 10 == 0) {
                dsov::read_slow(rd);
                fprintf(stderr, "[watch] %us: CPU %u MHz, GPU %u MHz, memory %u MHz; SoC %d C, board %d C; battery %u%%; %s\n", secs,
                        rd.mhz[0], rd.mhz[1], rd.mhz[2], (int)rd.soc_c, (int)rd.board_c, rd.battery,
                        appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
            }
            secs++;
            if (pr.dk && dsov::wanted_scale(opts) != (int)dsdk::scale()) dsdk::set_scale(dsov::wanted_scale(opts));  // (docked, or not)
            if (shows) redraw = true;
        }
        if (redraw) {
            redraw = false;
            dsov::Picture &pic = ovs[ov_back];
            dsov::draw(pic, opts, rd, menu, pr.dk ? (int)dsdk::scale() : 0, layouts[li].name.c_str(), closing_in);
            pr.ov = &pic;
            ov_back ^= 1;
        }
        // the log: every 5 seconds (every second, detailed)
        if (++log_frames >= (opts.detailed_log ? 60 : 300)) {
            const double wall = armTicksToNs(armGetSystemTick() - log_t0) / 1e9;
            const dsdk::Stats st = dsdk::take_stats();
#ifdef DS_JIT
            jit_stats(d);
#endif
            fprintf(stderr, "[stats] %.1f fps shown, the game's 3D %u/s; cores %d%% %d%% %d%%, GPU %d%%; presenter %.2f ms a frame on the CPU, GPU %.2f ms a frame; "
                            "3D %ux, %.0f polygons a frame; RAM %llu/%llu MB\n",
                    st.frames / wall, rd.game_fps, rd.cpu[0], rd.cpu[1], rd.cpu[2], rd.gpu, st.frames ? st.cpu_ns / 1e6 / st.frames : 0.0,
                    st.gpu_frames ? st.gpu_ns / 1e6 / st.gpu_frames : 0.0, pr.dk ? dsdk::scale() : 1, st.frames ? (double)st.polys / st.frames : 0.0,
                    (unsigned long long)(rd.ram_used >> 20), (unsigned long long)(rd.ram_total >> 20));
            log_t0 = armGetSystemTick(), log_frames = 0;
        }
        if (++fps_n == (opts.detailed_log ? 60 : 300)) {  // (the log: frames a second, and how long the DS itself takes of each)
            const u64 ns = armTicksToNs(armGetSystemTick() - fps_t0);
            fprintf(stderr, "%.1f fps, the DS %.2f ms a frame, its 2D %.2f ms on another core; sound ran out %u times\n", fps_n * 1e9 / ns,
                    emu_ns / 1e6 / fps_n, rn.ns / 1e6 / fps_n, (unsigned)dsaudio::take_underruns());
            rn.ns = 0;
            fprintf(stderr, "  the 3D drawn on core 1 in %.2f ms, and on the 2D's core %.2f ms; the game waited %.2f ms for it, %.2f ms for its geometry and %.2f ms for the 2D; the bottom engine's 2D on core 1 %.2f ms\n",
                    w3.ns / 1e6 / fps_n, rn.ns_help / 1e6 / fps_n, w3.ns_wait / 1e6 / fps_n, gpu3d_geometry_waited_ns() / 1e6 / fps_n, rn.ns_wait / 1e6 / fps_n, h2.ns / 1e6 / fps_n);
            h2.ns = 0;
            w3.ns = w3.ns_wait = rn.ns_help = rn.ns_wait = 0;
#ifdef DS_PROF
            fprintf(stderr, "  the 2D waits %.2f ms for the presenter; it scales %.2f ms, waits %.2f ms for the display\n",
                    rn.ns_free / 1e6 / fps_n, pr.ns_blit / 1e6 / fps_n, pr.ns_wait / 1e6 / fps_n);
            rn.ns_free = pr.ns_blit = pr.ns_wait = 0;
            fprintf(stderr, "  geometry %.2f ms a frame (in the ARM9's time)\n", prof_ms[7] / fps_n);
            fprintf(stderr, "  ARM9 %.2f, ARM7 %.2f, 2D %.2f, 3D %.2f, sound %.2f ms; DMA to the 3D %.2f ms (%.0f runs, %.0f words), other DMA %.2f ms (%.0f runs, %.0f units) a frame; ARM9 %llu steps\n",
                    prof_ms[0] / fps_n, prof_ms[1] / fps_n, prof_ms[2] / fps_n, prof_ms[3] / fps_n, prof_ms[4] / fps_n, prof_ms[5] / fps_n,
                    (double)prof_n[0] / fps_n, (double)prof_n[1] / fps_n, prof_ms[6] / fps_n, (double)prof_n[2] / fps_n, (double)prof_n[3] / fps_n,
                    (unsigned long long)((d.c9.steps - steps0) / fps_n));
            for (unsigned long long &n : prof_n) n = 0;
            for (double &m : prof_ms) m = 0;
            steps0 = d.c9.steps;
#endif
            fps_t0 = armGetSystemTick(), emu_ns = 0, fps_n = 0;
        }

        if (d.save_dirty && armTicksToNs(armGetSystemTick() - last_save) > 2000000000ull) {
            save_flush(d);
            last_save = armGetSystemTick();
        }
    }
    save_flush(d);
    semaphoreWait(&rn.job_done);
    rn.quit = true;
    semaphoreSignal(&rn.job);
    threadWaitForExit(&rn.thread);
    threadClose(&rn.thread);
#ifdef DS_RECOMP
    recomp_quit();
#endif
    if (h2.on) {
        h2.quit = true;
        semaphoreSignal(&h2.job);
        threadWaitForExit(&h2.thread);
        threadClose(&h2.thread);
    }
    d.audio_out = nullptr;
    dsaudio::close();
    if (geo_on) {
        gpu3d_geometry_stop();
        threadWaitForExit(&geo_thread);
        threadClose(&geo_thread);
    }
    if (d.job3d_start) {
        gpu3d_line(d, 0);  // (the picture being drawn, finished)
        w3.quit = true;
        semaphoreSignal(&w3.job);
        threadWaitForExit(&w3.thread);
        threadClose(&w3.thread);
    }
    semaphoreWait(&pr.free_);
    pr.quit = true;
    semaphoreSignal(&pr.ready);
    threadWaitForExit(&pr.thread);
    threadClose(&pr.thread);
    if (pr.dk) dsdk::close();
    else framebufferClose(&pr.fb);
    if (rom_on) {
        rom_stop = true;
        threadWaitForExit(&rom_thread);
        threadClose(&rom_thread);
    }
#ifdef DS_JIT
    jit_quit(d);
#endif
    d.rom.close();
    process_games::say("closed");
#ifdef DS_LIBRARY
    appletUnlockExit();
    return process_games::full();
#endif
    if (process_games::full()) {
        fprintf(stderr, "%d games in this process: ended at HOME, as the next could end in an error\n", process_games::opened());
        __nx_applet_exit_mode = 1;
        envSetNextLoad("", "");
    }
    appletUnlockExit();
    return 0;
}
