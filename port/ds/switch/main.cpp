// A DS game on a Switch: the game's card image from sdmc:/3ds-nx/games/<name>/rom.nds, its two screens laid out in the 1280x720
// picture (the layouts of layouts.txt, turned ones too), the buttons and the touch screen, and its save beside it. + and - together:
// the options (overlay.cpp: frames a second, the loads, the 3D's resolution); held 6 seconds, the game closes. Two players at the console
// have a DS each (second.h), with its own controller, screens and save.
#include <switch.h>

#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <strings.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <new>
#include <vector>

#include <atomic>
#include "process_switch.h"
#include "../ds.h"
#include "../second.h"
#include "present_dk.h"
#include "audio.h"
#include "overlay.h"
#include "pads.h"
#include "quads.h"
#include "../../filters/filters.h"
#include "../../switch/layout_editor.h"
#include "../../switch/share_switch.h"
#include "../../card.h"
#include "../../readable.h"
#include "../../../third_party/3dsrecomp/runtime/localplay.h"
#ifdef TORONJA_DESKTOP
#include "platform.h"
#endif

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

using layouts::Item;
using layouts::Layout;
using layouts::Rect;

// How much more of each screen a layout has room for (Options::aspect), those that ask for it: to both sides of a place alike, up to the picture's edges and the
// screens it left free, in the DS's own pixels. A screen shown twice has the least of the two. One laid over another isn't in its way.
void room_for_more(const Layout &l, const bool more[2], ds::Around out[2]) {
    int most[2][2] = {{ds::k_around_x, ds::k_around_y}, {ds::k_around_x, ds::k_around_y}};
    bool there[2] = {};
    auto overlap = [](const Rect &p, const Rect &q) { return p.x < q.x + q.w && q.x < p.x + p.w && p.y < q.y + q.h && q.y < p.y + p.h; };
    for (size_t i = 0; i < l.items.size(); i++) {
        const Item &it = l.items[i];
        const Rect &r = it.r;
        if (!more[it.screen]) continue;
        int x = std::min(r.x, 1280 - r.x - r.w), y = std::min(r.y, 720 - r.y - r.h);
        if (it.opacity < 100 || !l.picture.empty()) x = y = 0;  // (one that shows another through, or with a picture around it: as it was placed)
        for (int pass = 0; pass < 2; pass++)  // (to the sides first, then up and down with what that left)
            for (size_t k = 0; k < l.items.size(); k++) {
                const Rect &q = l.items[k].r;
                if (k == i || overlap(r, q)) continue;
                const Rect wide = {r.x - x, r.y, r.w + 2 * x, r.h}, all = {r.x - x, r.y - y, r.w + 2 * x, r.h + 2 * y};
                if (!pass && overlap(wide, q)) x = std::max(0, std::min(x, q.x >= r.x + r.w ? q.x - r.x - r.w : r.x - q.x - q.w));
                if (pass && overlap(all, q)) y = std::max(0, std::min(y, q.y >= r.y + r.h ? q.y - r.y - r.h : r.y - q.y - q.h));
            }
        const bool turned = it.turn & 1;
        // (up to the picture's edge, a pixel cut by it rather than a black line)
        const bool to_edge_x = x && (x == r.x || x == 1280 - r.x - r.w), to_edge_y = y && (y == r.y || y == 720 - r.y - r.h);
        const int ux = to_edge_x ? r.w - 1 : 0, uy = to_edge_y ? r.h - 1 : 0;
        const int px = std::min(ds::k_around_x, turned ? (y * 256 + uy) / r.h : (x * 256 + ux) / r.w);
        const int py = std::min(ds::k_around_y, turned ? (x * 192 + ux) / r.w : (y * 192 + uy) / r.h);
        there[it.screen] = true;
        most[it.screen][0] = std::min(most[it.screen][0], px), most[it.screen][1] = std::min(most[it.screen][1], py);
    }
    for (int s = 0; s < 2; s++) out[s].x = there[s] ? most[s][0] : 0, out[s].y = there[s] ? most[s][1] : 0;
}

// With two players: each one's top and bottom screen (0 and 1 player 1's, 2 and 3 player 2's), named in overlay.h
const Layout &two_layout(int i) {
    static const Layout l[dsov::k_two] = {
        {dsov::k_two_layouts[0], {{0, {80, 0, 480, 360}}, {1, {80, 360, 480, 360}}, {2, {720, 0, 480, 360}}, {3, {720, 360, 480, 360}}}},
        {dsov::k_two_layouts[1], {{0, {160, 0, 480, 360}}, {1, {640, 0, 480, 360}}, {2, {160, 360, 480, 360}}, {3, {640, 360, 480, 360}}}},
        {dsov::k_two_layouts[2], {{0, {0, 0, 640, 480}}, {1, {160, 480, 320, 240}}, {2, {640, 0, 640, 480}}, {3, {800, 480, 320, 240}}}},
        {dsov::k_two_layouts[3], {{0, {160, 0, 320, 240}}, {1, {0, 240, 640, 480}}, {2, {800, 0, 320, 240}}, {3, {640, 240, 640, 480}}}},
    };
    return l[std::clamp(i, 0, dsov::k_two - 1)];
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
    it.to_screen(r.x, r.y, 256, 192, &sx0, &sy0);
    for (int u = 0; u < r.w; u++) {
        it.to_screen(r.x + u, r.y, 256, 192, &sx, &sy);
        tb.col[u] = (it.turn & 1) ? (u32)(sy * 256) : (u32)sx;
    }
    for (int v = 0; v < r.h; v++) {
        it.to_screen(r.x, r.y + v, 256, 192, &sx, &sy);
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

// what a DS's screens are drawn into: two pictures, the renderer draws one while the other is shown
struct Pictures {
    u32 screens[2][2][k_most_px];
    Around around[2][2];        // (how much past the DS's own each has)
    u32 aux[2][2][k_most_px];   // how the 3D takes part in each pixel (gpu2d_render), for the GPU's mix
    u32 serial3d[2] = {0, 0};   // each picture's 3D polygons (gpu3d_snapshot), for the GPU to draw larger
};

// The picture is put together on another core, while this one runs the next frame: it scales the two screens the renderer drew
// and waits for the display. A frame done before the last is shown waits for it, which keeps the game at 60.
struct Presenter {
    Framebuffer fb;
    Thread thread;
    Semaphore ready[k_seats], free_[k_seats];  // (each DS's: pictures drawn, and shown)
    Pictures *of[k_seats] = {};
    bool two = false;  // (changed only while nothing is drawn or shown)
    int shown = 0;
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

// the screens for another console, put together here when the GPU doesn't (present_dk.h's capture): its rows from the bottom up
void share_by_cpu(const Presenter &p, int screen) {
    static std::vector<u32> out;
    const dsdk::Shared to = dsdk::shared_places(screen);
    out.assign((size_t)to.w * to.h, 0xff000000u);
    for (int s = 0; s < 2; s++) {
        if (!to.has[s]) continue;
        const Around &ar = p.of[0]->around[p.shown][s];
        const u32 *px = p.of[0]->screens[p.shown][s] + ar.y * ar.w() + ar.x;
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 320; x++) out[(size_t)(to.h - 1 - to.y[s] - y) * to.w + to.x[s] + x] = px[y * 4 / 5 * ar.w() + x * 4 / 5];
    }
    share::submit_frame((const uint8_t *)out.data(), to.w, to.h, screen);
}

void present_main(void *arg) {
    Presenter &p = *(Presenter *)arg;
    for (;;) {
        semaphoreWait(&p.ready[0]);
        if (p.quit) break;
        const int seats = p.two ? 2 : 1;
        if (p.two) semaphoreWait(&p.ready[1]);
        else dsov::core_tick(1);  // (with two it is on another: the second DS's thread tells of this one)
        p.shown_n++;
        const dsov::Picture *ov = p.ov;
        const Layout &lay = *p.lay;
        int shared = -1;  // (another console is due a picture: which screens)
        if (share::wants_frame(&shared)) p.dk ? dsdk::capture(shared) : share_by_cpu(p, shared);
        if (p.dk) {
            dsdk::Quad q[8];
            int n = 0;
            for (const Item &it : lay.items)
                if (n < 8) {  // (a place as large as the part of its screen drawn, the DS's own part where the layout has it)
                    const Around &ar = p.of[it.screen >> 1]->around[p.shown][it.screen & 1];
                    const float x = (float)(it.turn & 1 ? ar.y * it.r.w : ar.x * it.r.w) / (it.turn & 1 ? 192 : 256);
                    const float y = (float)(it.turn & 1 ? ar.x * it.r.h : ar.y * it.r.h) / (it.turn & 1 ? 256 : 192);
                    q[n++] = {it.screen, it.r.x - x, it.r.y - y, it.r.w + 2 * x, it.r.h + 2 * y, it.turn, it.opacity};
                }
            dsdk::Screens scr[k_seats] = {};
            for (int k = 0; k < seats; k++) {
                const Pictures &of = *p.of[k];
                for (int s = 0; s < 2; s++) scr[k].px[s] = of.screens[p.shown][s], scr[k].aux[s] = of.aux[p.shown][s], scr[k].around[s] = of.around[p.shown][s];
                scr[k].f3d = core(k).snapshot(of.serial3d[p.shown]);
            }
            if (const picture::Picture *b = picture::shown(); b && b->name == lay.picture) scr[0].picture = b->px.data(), scr[0].picture_version = b->serial, scr[0].picture_front = lay.front;
            const u64 t0 = armGetSystemTick();
            const bool ok = dsdk::frame(scr, seats, q, n, ov && !ov->empty() ? ov->px : nullptr, ov ? ov->version : 0);
            p.ns_wait += armTicksToNs(armGetSystemTick() - t0);
            p.shown ^= 1;
            for (int k = 0; k < seats; k++) semaphoreSignal(&p.free_[k]);
            const u32 *cap;
            int cw, ch, cs;
            if (!ok) share::submit_frame(nullptr, 0, 0, 0);  // (what was asked of the GPU won't come)
            else if (dsdk::captured(&cap, &cw, &ch, &cs)) share::submit_frame((const uint8_t *)cap, cw, ch, cs);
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
        for (size_t i = 0; i < lay.items.size(); i++) blit(p.of[lay.items[i].screen >> 1]->screens[p.shown][lay.items[i].screen & 1], lay.items[i], p.tables[i], px, stride);
        if (ov && !ov->empty()) {
            blend_overlay(*ov, px, stride);
            p.clears = 2;  // (what it covered, cleared again once it's gone)
        }
        p.ns_blit += armTicksToNs(armGetSystemTick() - t1);
        framebufferEnd(&p.fb);
        p.shown ^= 1;
        for (int k = 0; k < seats; k++) semaphoreSignal(&p.free_[k]);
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
    int seat = 0;   // whose DS
    int drawn = 0;  // (which of its two pictures is next)
    u64 ns = 0, ns_free = 0, ns_help = 0, ns_wait = 0;  // (drawing, waiting for the presenter, the 3D's bands drawn, and the game waiting for this: for the log)
    // With two DSs, whoever has run its DS's frame helps with the lines (help_lines), as there is no core with nothing else to do
    Share2D lines;
    std::atomic<bool> open{false};
    std::atomic<int> helping{0};
};
void help_lines(Renderer *const *of, int n) {
    for (int i = 0; i < n; i++) {
        Renderer &r = *of[i];
        r.helping++;
        if (r.open) core(r.seat).lines_work(r.lines, false);
        r.helping--;
    }
}

// Core 1 draws the 2D's lines with core 2 (with deko3d it draws no 3D: it has the time): engine B's first, then what is left of A's
struct Helper2D {
    Thread thread;
    Semaphore job, done;
    Share2D lines;
    volatile bool quit = false, on = false;
    u64 ns = 0;
};
static Helper2D h2;
void helper2d_main(void *) {
    for (;;) {
        semaphoreWait(&h2.job);
        if (h2.quit) break;
        const u64 t0 = armGetSystemTick();
        h2.lines.work(false);
        h2.ns += armTicksToNs(armGetSystemTick() - t0);
        semaphoreSignal(&h2.done);
    }
}

void render_main(void *arg) {
    Renderer &r = *(Renderer *)arg;
    const Core &its = core(r.seat);
    Pictures &to = *r.pr->of[r.seat];
    Semaphore &freed = r.pr->free_[r.seat];
    for (;;) {
        semaphoreWait(&r.job);
        if (r.quit) break;
        if (!r.seat) dsov::core_tick(2);
        its.capture(*r.d);  // (first: the game may want the bank it goes into)
        // The 3D picture the next frame needs, if the CPU draws it: half of it here, before the wait for the display. Once that is over
        // core 1 has long drawn it all alone, and on a Switch 1 that is most of a frame's time.
        const u64 h0 = armGetSystemTick();
        its.help3d();
        const u64 tw = armGetSystemTick();
        r.ns_help += armTicksToNs(tw - h0);
        semaphoreWait(&freed);
        const u64 t0 = armGetSystemTick();
        r.ns_free += armTicksToNs(t0 - tw);
        u32 *const out[2] = {to.screens[r.drawn][0], to.screens[r.drawn][1]}, *const mix[2] = {to.aux[r.drawn][0], to.aux[r.drawn][1]};
        u32 *const *const aux = r.pr->dk ? mix : nullptr;
        for (int s = 0; s < 2; s++) to.around[r.drawn][s] = r.d->f2d->around[s];
        if (r.pr->two) {
            its.lines_begin(r.lines, *r.d->f2d, out, aux);
            r.open = true;
            its.lines_work(r.lines, true);
            r.open = false;
            while (r.helping) svcSleepThread(0);  // (a line still being drawn: a short wait)
            its.lines_end(r.lines);
        } else if (h2.on && r.d->cpu3d == false) {
            h2.lines.begin(*r.d->f2d, out, aux);
            semaphoreSignal(&h2.job);
            h2.lines.work(true);
            semaphoreWait(&h2.done);
            h2.lines.end();
        } else {
            its.render(*r.d->f2d, out, aux);
        }
        to.serial3d[r.drawn] = r.d->f2d->has3d ? r.d->f2d->serial3d : 0;
        r.drawn ^= 1;
        r.ns += armTicksToNs(armGetSystemTick() - t0);
        semaphoreSignal(&r.job_done);
        semaphoreSignal(&r.pr->ready[r.seat]);
        const u64 h1 = armGetSystemTick();
        its.help3d();  // (this core's time to spare, for the 3D picture the next frame needs)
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

// The second player's DS, beside the first's: its thread runs a frame of it while the main one runs the first's, and both wait for the other
// at the end. On a console: the two DSs on cores 0 and 1, and on core 2 what draws and shows the screens of both.
struct Second {
    Ds *d = nullptr;  // (null: one player)
    Thread thread;
    Semaphore job, done;
    bool quit = false;
    Renderer *draws[k_seats] = {};
    u64 ns = 0;  // (its frames, for the log)
};
void second_main(void *p) {
    Second &s = *(Second *)p;
    for (;;) {
        semaphoreWait(&s.job);
        if (s.quit) break;
        dsov::core_tick(1);
        const u64 t0 = armGetSystemTick();
        seat_frame(1, *s.d);
        s.ns += armTicksToNs(armGetSystemTick() - t0);
        help_lines(s.draws, k_seats);
        semaphoreSignal(&s.done);
    }
}
bool starts(Thread &t, void (*fn)(void *), void *arg, size_t stack, int prio, int core) {
    if (R_FAILED(threadCreate(&t, fn, arg, nullptr, stack, prio, core))) return false;
    if (R_SUCCEEDED(threadStart(&t))) return true;
    threadClose(&t);
    return false;
}

// what a player has pressed, and their pointer
struct Hand {
    u64 held = 0, down = 0, before = 0;
    HidAnalogStickState ls{}, rs{};
    int plus_n = 0, minus_n = 0, plus_tap = 0, minus_tap = 0;  // (a lone + or -: the game gets it a few frames late)
    float x = 640, y = 360;  // the pointer, in the 1280x720 picture
    void is(u64 now) { down = now & ~before, held = before = now; }
};

#ifdef DS_UNIVERSAL
// The NRO with no game inside: the card image is a file of the card, named by the program that started this one ("--game <path>", or
// the path alone) or chosen from a list of the .nds files in the folders below.
const char *const k_folders[] = {CARD "/3ds-nx/roms", CARD "/roms/nds", CARD "/roms/ds", CARD "/nds", CARD "/roms"};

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
    return statvfs(CARD "/", &v) ? -1 : (long)((u64)v.f_bavail * v.f_frsize >> 20);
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

// The game's own name, from its banner in the language it plays in (the last line there is whose it is); else its file's
static std::string game_title(const Ds &d, const std::string &file) {
    const Rom &r = d.rom;
    const u32 at = r[0x68] | r[0x69] << 8 | r[0x6a] << 16 | (u32)r[0x6b] << 24;
    if (!at || (size_t)at + 0x840 > r.size()) return file;
    const u32 text = at + 0x240 + (u32)(d.language >= 0 && d.language < 6 ? d.language : 1) * 0x100;
    std::string line, name;
    for (u32 i = 0; i < 0x100; i += 2) {
        const u32 c = r[text + i] | r[text + i + 1] << 8;
        if (!c) break;
        if (c == '\n') {
            name += (name.empty() ? "" : " ") + line, line.clear();
        } else if (c < 0x80) {
            line += (char)c;
        } else if (c < 0x800) {
            line += (char)(0xc0 | c >> 6), line += (char)(0x80 | (c & 63));
        } else {
            line += (char)(0xe0 | c >> 12), line += (char)(0x80 | (c >> 6 & 63)), line += (char)(0x80 | (c & 63));
        }
    }
    if (name.empty()) name = line;
    return readable(name) ? name : file;
}

namespace localplay {
void set_mode(int mode);  // (localplay_switch.cpp's, or the PC's)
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
    mkdir(CARD "/3ds-nx", 0777);
    mkdir(CARD "/3ds-nx/games", 0777);
    mkdir(CARD "/3ds-nx/saves", 0777);
    mkdir(CARD "/3ds-nx/saves/ds", 0777);
#ifdef DS_UNIVERSAL
#ifdef DS_LIBRARY
    const std::string rom = path;
#else
    std::string rom;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc) rom = argv[++i];
        else if (argv[i][0] != '-') rom = argv[i];
    }
    if (!rom.empty() && rom[0] == '/') rom = CARD + rom;
    if (rom.empty()) rom = choose_rom(pad);
    if (rom.empty()) {
        appletUnlockExit();
        return 0;
    }
#endif
    const std::string name = short_name(rom);
    const std::string dir = CARD "/3ds-nx/games/" + name;
    mkdir(dir.c_str(), 0777);
#else
    (void)argc, (void)argv;
    const std::string name = DS_GAME_NAME;
    const std::string dir = CARD "/3ds-nx/games/" + name;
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
    if (FILE *f = fopen(CARD "/3ds-nx/ds-nojit.txt", "rb")) fclose(f), jit_wanted = false;
#endif
    keys_folder = CARD "/3ds-nx/keys";
    if (!load_rom(d, rom, &err)) {
#ifdef TORONJA_DESKTOP
        desktop::message(err + "\n\n" + rom);
        return 0;
#endif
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
    const size_t heap = k_desktop ? ~(size_t)0 : heap_size();
    d.rom.limit(heap > (1024u << 20) ? ~(size_t)0 : heap > (300u << 20) ? heap - (220u << 20) : (size_t)(64u << 20));
    static std::atomic<bool> rom_stop{false};
    static Thread rom_thread;
    const bool rom_on = R_SUCCEEDED(threadCreate(&rom_thread, [](void *p) {
                            const u64 t0 = armGetSystemTick();
                            ((Ds *)p)->rom.load_rest(rom_stop);
                            fprintf(stderr, "[card] %zu MB in memory after %.1f s%s\n", ((Ds *)p)->rom.size() >> 20,
                                    armTicksToNs(armGetSystemTick() - t0) / 1e9, ((Ds *)p)->rom.fits() ? "" : " (not all: no room)");
                        }, &d, nullptr, 0x10000, 0x3b, 2)) && R_SUCCEEDED(threadStart(&rom_thread));
    d.save_path = CARD "/3ds-nx/saves/ds/" + name + ".sav";
    const std::string opt_path = dir + "/options.txt";
    dsov::Options opts = dsov::load_options(opt_path);
    d.language = dsov::language(opts);
    // (what this DS is to the others: with local play off, the same one as always)
    localplay::set_mode(opts.local_play);
    if (opts.local_play) {
        u64 seed;
        u16 nick[10];
        u8 mac[6];
        localplay::identity(&seed, nick, mac);
        if (seed)
            for (int i = 3; i < 6; i++) d.mac[i] = mac[i];
        if (nick[0]) memcpy(d.nick, nick, sizeof d.nick);
    }
    reset(d);
    d.log_level = opts.detailed_log ? 2 : 1;
    started("the DS is ready");
    if (dsaudio::open()) d.audio_out = dsaudio::push;
    started("sound");

    theme::load();
    filters::open(CARD "/3ds-nx/filters");
    layouts::ds() = true;
    layouts::load(dir);
    if (!opts.layout_name.empty())
        if (const int i = layouts::named(opts.layout_name, opts.layout); i >= 0) opts.layout = i;
    if (opts.by_name) opts.r3_layouts = layouts::bits_without(opts.left_out);
    int li = std::clamp(opts.layout, 0, layouts::count() - 1);
    if (layouts::at(li).items.empty()) li = 0;
    opts.layout = li;
    Presenter *pres = nullptr;
    auto use_aspect = [&] {
        for (int s = 0; s < 2; s++) layouts::shape(s) = opts.aspect[s] == aspect::DS_STRETCHED ? aspect::STRETCHED : aspect::ORIGINAL;
    };
    use_aspect();
    static Second &second = *new Second();
    Hand hand[k_seats];
    const auto seats = [&] { return second.d ? 2 : 1; };
    const auto layout = [&]() -> const Layout & { return second.d ? two_layout(opts.two_layout) : layouts::at(li); };
    auto show_layout = [&] {
        const Layout &l = layout();
        ds::Around ar[2];
        bool more[2];
        for (int s = 0; s < 2; s++) more[s] = !second.d && (opts.aspect[s] == aspect::DS_WIDER_3D || opts.aspect[s] == aspect::DS_WIDER);
        if (more[0] || more[1]) room_for_more(l, more, ar);  // (two players: no room for more of the screens in half a picture)
        for (int s = 0; s < 2; s++) d.around[s] = pres && pres->dk ? ar[s] : ds::Around{};
        for (int s = 0; s < 2; s++) d.remember[s] = opts.aspect[s] == aspect::DS_WIDER && !second.d;
        if (second.d)  // (each pointer in the middle of its player's bottom screen)
            for (const Item &it : l.items)
                if (it.screen & 1) hand[it.screen >> 1].x = it.r.x + it.r.w / 2.0f, hand[it.screen >> 1].y = it.r.y + it.r.h / 2.0f;
        if (!pres) return;
        pres->lay = &l;
        picture::show(l.picture, dir);
    };
    auto save_opts = [&] {
        opts.layout_name = layouts::at(li).name, opts.left_out = layouts::left_out(opts.r3_layouts), opts.by_name = true;
        dsov::save_options(opt_path, opts);
    };
    auto log_options = [&](const char *why) {
        fprintf(stderr, "[options] %s: 3D resolution %dx handheld, %dx docked; show fps %d, resolution %d, loads %d; layout %s; detailed log %d; language %d; local play %d\n",
                why, opts.res_handheld, opts.res_docked, opts.show_fps, opts.show_res, opts.show_stats, layouts::at(li).name.c_str(),
                opts.detailed_log, d.language, opts.local_play);
    };
    log_options("at the start");

    static Presenter &pr = *new Presenter();
    pr.of[0] = new Pictures();
    pr.dk = dsdk::open(nwindowGetDefault(), opts.output);
    if (pr.dk) dsdk::set_scale(dsov::wanted_scale(opts)), dsdk::set_filter(filters::named(opts.filter));
    if (!pr.dk) {
        framebufferCreate(&pr.fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
        framebufferMakeLinear(&pr.fb);
    }
    started("graphics");
    semaphoreInit(&pr.ready[0], 0);
    semaphoreInit(&pr.free_[0], 2);
    // (core 1: the main thread is on core 0)
    pres = &pr;
    show_layout();
    threadCreate(&pr.thread, present_main, &pr, nullptr, 0x10000, 0x2c, 1);
    threadStart(&pr.thread);
    static Renderer &rn = *new Renderer(), &rn2 = *new Renderer();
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
    u64 last_save = armGetSystemTick(), last_save2 = last_save;
    u64 fps_t0 = armGetSystemTick(), emu_ns = 0;
    int fps_n = 0;
    // the overlay: two pictures, one drawn while the presenter may be copying the other
    static dsov::Picture *const ovs = new dsov::Picture[2]();
    int ov_back = 0;
    dsov::Menu menu;
    dsov::World world;
    world.game = game_title(d, file_name(rom).substr(0, file_name(rom).rfind('.')));
    static layout_editor::Editor &editor = *new layout_editor::Editor();
    u64 edit_t = 0;
    std::string note;  // (the toast's words, when they aren't a layout's name)
    world.local_started = opts.local_play, world.language_started = d.language;
    dsov::Notes notes;
    constexpr u32 k_hint_frames = 450, k_hint_slide = 18;  // (how to open the menu: the game's first 7.5 s, then it slides away)
    u32 frames_run = 0, hint_end = k_hint_frames, toast_until = 0;
    int plays = 0;  // (localplay::began, as far as the player has been told)
    dspads::Controllers pads;  // (with two players; with one, pad)
    bool touch_was = false;
    dsov::Readings rd;
    u64 sec_t0 = armGetSystemTick();
    std::string filter_seen;  // the option, a second ago
    u32 sec_shown0 = 0, sec_swaps0 = 0, secs = 0;
    bool redraw = true;
    u64 combo_t0 = 0;        // + and - held together since (0: not)
    bool combo_used = false;  // (the menu opened or closed by this press already)
    bool quit = false;
    u64 log_t0 = armGetSystemTick();
    int log_frames = 0;

    // Nothing being drawn or shown, from here until go_on(): what they work with can change
    const auto quiet = [&] {
        Renderer *const r[k_seats] = {&rn, &rn2};
        for (int k = 0; k < seats(); k++) semaphoreWait(&r[k]->job_done), semaphoreWait(&pr.free_[k]), semaphoreWait(&pr.free_[k]);
    };
    const auto go_on = [&] {
        Renderer *const r[k_seats] = {&rn, &rn2};
        for (int k = 0; k < seats(); k++) semaphoreSignal(&pr.free_[k]), semaphoreSignal(&pr.free_[k]), semaphoreSignal(&r[k]->job_done);
    };
    const auto present_on = [&](int core, int prio) {
#ifndef TORONJA_DESKTOP  // (there the system places it)
        svcSetThreadCoreMask(pr.thread.handle, core, 1u << core), svcSetThreadPriority(pr.thread.handle, prio);
#endif
    };
    // another DS beside this one, whose game goes on; false: it can't be
    const auto second_on = [&] {
        quiet();
        const u64 t0 = armGetSystemTick();
        Ds *const e = second_open(d, d.save_path.substr(0, d.save_path.rfind('.')) + ".p2.sav");
        if (e) pr.of[1] = new (std::nothrow) Pictures();
        bool ok = pr.of[1];
        if (ok) {
            semaphoreInit(&pr.ready[1], 0), semaphoreInit(&pr.free_[1], 2);
            rn2.d = e, rn2.pr = &pr, rn2.seat = 1, rn2.drawn = rn.drawn, rn2.quit = false;
            semaphoreInit(&rn2.job, 0), semaphoreInit(&rn2.job_done, 1);
            semaphoreInit(&second.job, 0), semaphoreInit(&second.done, 0);
            second.quit = false, second.draws[0] = &rn, second.draws[1] = &rn2;
            e->frame2d_wait = render_wait, e->frame2d_ready = render_ready, e->frame2d_user = &rn2;
            ok = starts(rn2.thread, render_main, &rn2, 0x10000, 0x2c, 2);
            if (ok && !starts(second.thread, second_main, &second, 0x100000, 0x2c, 1)) {
                rn2.quit = true, semaphoreSignal(&rn2.job);
                threadWaitForExit(&rn2.thread), threadClose(&rn2.thread);
                ok = false;
            }
        }
        if (!ok) {
            fprintf(stderr, "[ds] a second DS couldn't be made\n");
            if (e) second_close(e);
            delete pr.of[1], pr.of[1] = nullptr;
            go_on();
            return false;
        }
        // (its two pictures are free, and nothing of it is being drawn: as quiet() leaves the first's)
        semaphoreWait(&rn2.job_done), semaphoreWait(&pr.free_[1]), semaphoreWait(&pr.free_[1]);
        second.d = e, pr.two = true;
        present_on(2, 0x2b);  // (above the 2D there, and off the second DS's core)
        pads.update();
        for (int k = 0; k < k_seats; k++) hand[k] = {}, hand[k].before = pads.of(k).held;
        show_layout();
        go_on();
        fprintf(stderr, "[ds] two players: the second DS made in %llu ms, %d controllers\n", (unsigned long long)(armTicksToNs(armGetSystemTick() - t0) / 1000000), pads.connected());
        return true;
    };
    const auto second_off = [&] {
        if (!second.d) return;
        quiet();
        second.quit = true, semaphoreSignal(&second.job);
        threadWaitForExit(&second.thread), threadClose(&second.thread);
        rn2.quit = true, semaphoreSignal(&rn2.job);
        threadWaitForExit(&rn2.thread), threadClose(&rn2.thread);
        second_close(second.d);
        second.d = nullptr, pr.two = false;
        delete pr.of[1], pr.of[1] = nullptr;
        present_on(1, 0x2c);
        show_layout();
        go_on();
    };
    const auto scale_wanted = [&] { return dsov::wanted_scale(opts, seats()); };

#ifdef DS_RECOMP
    recomp_init(d);  // (the game's ARM9 as C, built with the game)
#endif
    if (!k_desktop) process_games::start();
    started("running");
#ifdef TORONJA_DESKTOP
    desktop::title(world.game);
    desktop::stay_awake(true);
#endif
    while (appletMainLoop()) {
#ifdef TORONJA_DESKTOP
        desktop::playing(!menu.open && !editor.active);  // (whose the keys are: the game's, or the menu's)
#endif
        d.cpu3d = !pr.dk;  // (deko3d draws the 3D: none on the CPU; the CPU's again if the GPU stopped)
        dsov::core_tick(0);
        bool two = second.d;  // (the menu, below, may change it)
        if (two) {
            second.d->cpu3d = d.cpu3d;
            pads.update();
            for (int k = 0; k < k_seats; k++) {
                const dspads::Given g = pads.of(k);
                hand[k].is(g.held), hand[k].ls = g.left, hand[k].rs = g.right;
            }
        } else {
            padUpdate(&pad);
            hand[0].held = padGetButtons(&pad), hand[0].down = padGetButtonsDown(&pad);
            hand[0].ls = padGetStickPos(&pad, 0), hand[0].rs = padGetStickPos(&pad, 1);
        }
        HidAnalogStickState &ls = hand[0].ls, &rs = hand[0].rs;
        // + and - together, of one player: the menu, or held, the end (this console's own: another's comes as a menu request)
        bool both = false;
        for (int k = 0; k < seats(); k++) both |= (hand[k].held & HidNpadButton_Plus) && (hand[k].held & HidNpadButton_Minus) && !editor.active;
        // The pad of another console that shows this game's screens (Share screens), with this one's, as in a 3DS game (frontend_switch.cpp):
        // its buttons as if pressed here, its sticks where this one's are at rest
        share::Pad remote{};
        const bool has_remote = share::remote_pad(remote);
        {
            static const u64 k_bits[16] = {HidNpadButton_A, HidNpadButton_B, HidNpadButton_X, HidNpadButton_Y, HidNpadButton_Up, HidNpadButton_Down,
                                           HidNpadButton_Left, HidNpadButton_Right, HidNpadButton_L, HidNpadButton_R, HidNpadButton_Plus,
                                           HidNpadButton_Minus, HidNpadButton_ZL, HidNpadButton_ZR, HidNpadButton_StickL, HidNpadButton_StickR};
            static u64 before;
            u64 now = 0;
            if (has_remote) {
                for (int i = 0; i < 16; i++)
                    if (remote.buttons >> i & 1) now |= k_bits[i];
                constexpr int k_far = 0x4000;  // (the left stick as the D-pad, as the system has a pad's own)
                now |= (remote.lx > k_far ? (u64)HidNpadButton_StickLRight : 0) | (remote.lx < -k_far ? (u64)HidNpadButton_StickLLeft : 0) |
                       (remote.ly > k_far ? (u64)HidNpadButton_StickLUp : 0) | (remote.ly < -k_far ? (u64)HidNpadButton_StickLDown : 0);
                if (abs(ls.x) < 4000 && abs(ls.y) < 4000) ls.x = remote.lx, ls.y = remote.ly;
                if (abs(rs.x) < 4000 && abs(rs.y) < 4000) rs.x = remote.rx, rs.y = remote.ry;
            }
            hand[0].held |= now, hand[0].down |= now & ~before, before = now;
            if (const int l = share::take_layout_request(); l >= 0 && !editor.active && !two) {  // (one screen alone here, or the layout chosen again)
                int to = l ? -1 : opts.layout;
                for (int i = 0; l && to < 0 && i < layouts::count(); i++)
                    if (const Layout &one = layouts::at(i); !one.gone && one.items.size() == 1 && one.items[0].screen == l - 1) to = i;
                if (to >= 0 && to != li) li = to, show_layout();
            }
            if (const int f = share::take_fps_request(); f >= 0) opts.show_fps = f != 0, redraw = true;
            const std::vector<Item> &items = layout().items;
            share::set_status(rd.fps, opts.show_fps, items.size() != 1 ? 0 : items[0].screen + 1);
            if (const int st = share::state(); st != world.share_state) world.share_state = st, redraw = true;
            if (share::take_menu_request() && !editor.active && !both) {
                if (menu.open) menu.open = false, save_opts(), log_options("menu closed");
                else dsov::menu_opened(menu), hint_end = std::min(hint_end, frames_run);
                redraw = true;
            }
        }
        // (the menu is anyone's)
        const u64 held = hand[0].held | (two ? hand[1].held : 0), down = hand[0].down | (two ? hand[1].down : 0);
        if (both) {
            if (!combo_t0) combo_t0 = armGetSystemTick(), combo_used = false;
            if (!combo_used) {
                combo_used = true;
                if (menu.open) menu.open = false, save_opts(), log_options("menu closed");
                else dsov::menu_opened(menu), hint_end = std::min(hint_end, frames_run);
                redraw = true;
            }
            const u64 held_ms = armTicksToNs(armGetSystemTick() - combo_t0) / 1000000;
            const int left = held_ms >= 1500 ? (int)((6000 - std::min<u64>(held_ms, 6000)) / 1000) + 1 : 0;
            if (left != notes.closing_in) notes.closing_in = left, redraw = true;
            if (held_ms >= 6000) quit = true;
        } else if (combo_t0) {
            combo_t0 = 0;
            if (notes.closing_in) notes.closing_in = 0, redraw = true;
            for (Hand &h : hand) h.plus_n = h.minus_n = 99;  // (what's left held of the two isn't the game's)
        }
        if (quit || d.closed) break;
        HidTouchScreenState ts{};
        const bool touch = hidGetTouchScreenStates(&ts, 1) && ts.count > 0, touch_began = touch && !touch_was;
        touch_was = touch;
        bool ask_lines = false;
        if (editor.active) {
            layout_editor::Input in;
            in.down = down, in.held = held;
            in.lx = ls.x / 32767.0f, in.ly = ls.y / 32767.0f, in.rx = rs.x / 32767.0f, in.ry = rs.y / 32767.0f;
            in.touch = touch, in.tx = touch ? (int)ts.touches[0].x : 0, in.ty = touch ? (int)ts.touches[0].y : 0;
            const u64 now = armGetSystemTick();
            in.seconds = std::min(0.05f, (float)(armTicksToNs(now - edit_t) / 1000) / 1e6f), edit_t = now;
            unsigned ev = editor.step(in);
            if (ev & layout_editor::NAME) {
                SwkbdConfig kbd;
                char typed[64] = {};
                if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
                    swkbdConfigMakePresetDefault(&kbd);
                    swkbdConfigSetInitialText(&kbd, editor.layout().name.c_str());
                    swkbdConfigSetGuideText(&kbd, "The layout's name");
                    swkbdConfigSetStringLenMax(&kbd, 24);
                    if (R_SUCCEEDED(swkbdShow(&kbd, typed, sizeof typed))) editor.named(typed);
                    swkbdClose(&kbd);
                }
                edit_t = armGetSystemTick();
            }
            if (ev & layout_editor::CLOSED) {
                if (editor.layout().gone) li = editor.at == li ? 0 : li;
                opts.r3_layouts |= editor.at < 32 && !editor.layout().gone ? 1u << editor.at : 0u;
                opts.layout = li, save_opts(), menu.open = true;
                note = editor.note, notes.toast = note.empty() ? nullptr : note.c_str(), toast_until = frames_run + 150;
            }
            if (ev) redraw = true, show_layout();
        } else if (menu.open && !both) {
            world.link = two ? "Player 1's: " + wifi_says(d) + " Player 2's: " + core(1).wifi_says(*second.d) : opts.local_play ? wifi_says(d) : "";
            world.seats = seats();
            const bool lid = world.lid;
            const int ch = dsov::menu_input(menu, opts, world, down, touch_began ? (int)ts.touches[0].x : -1, touch_began ? (int)ts.touches[0].y : -1);
            if (lid && !world.lid) raise_irq(d.c7, 22), two ? raise_irq(second.d->c7, 22) : (void)0;  // (opened: what wakes a DS)
            ask_lines = ch & dsov::LINES;
            if (ch) redraw = true;
            if (ch & dsov::QUIT) break;
            if (ch & dsov::SCALE) dsdk::set_scale(scale_wanted());
            if (ch & dsov::OUTPUT) dsdk::set_output(opts.output);
            if (ch & dsov::LOG) d.log_level = opts.detailed_log ? 2 : 1, two ? second.d->log_level = d.log_level : 0;
            if (ch & dsov::LAYOUT) opts.layout = std::clamp(opts.layout, 0, layouts::count() - 1), li = opts.layout, use_aspect(), show_layout();
            if (ch & dsov::FILTER) dsdk::set_filter(filters::named(opts.filter));
            if (ch & dsov::SHARE) {  // (its threads on the cores this one isn't on)
                share::use_cores(1u << 1 | 1u << 2);
                if (world.share) share::start(world.share);
                else share::stop();
                world.share_state = share::state();
            }
            if (ch & (dsov::EDIT | dsov::NEW)) {
                if (editor.open(li, ch & dsov::NEW, dir)) li = opts.layout = editor.at, menu.open = false, edit_t = armGetSystemTick(), show_layout();
                else note = editor.note, notes.toast = note.c_str(), toast_until = frames_run + 240;
            }
            if (ch & dsov::SEATS) {
                if (two) second_off(), note = "One player again";
                else if (!second_on()) note = "There isn't enough memory for two";
                else note = pads.connected() < 2 ? "Player 2 needs a controller" : "2 players here";
                notes.toast = note.c_str(), toast_until = frames_run + (second.d && pads.connected() < 2 ? 360 : 180);
                two = second.d;  // (from this very frame: each DS's picture goes with the other's)
                world.seats = seats();
                dsdk::set_scale(scale_wanted());
                sec_t0 = armGetSystemTick(), sec_shown0 = pr.shown_n, sec_swaps0 = d.swaps3d;
            }
#ifndef TORONJA_DESKTOP
            if (ch & dsov::PADS) dspads::ask();
#endif
            if (ch & dsov::CLOSED) save_opts(), log_options("menu closed");
        }
        else if (down & HidNpadButton_StickR) {  // the next layout, of those chosen for it
            if (two) opts.two_layout = (opts.two_layout + 1) % dsov::k_two;
            else opts.layout = li = layouts::step_shown(li, 1, opts.r3_layouts);
            show_layout();
            save_opts();
            note = layout().name, notes.toast = note.c_str(), toast_until = frames_run + 150;
            redraw = true;
        } else if (down & HidNpadButton_StickL) {
            if (hand[0].down & HidNpadButton_StickL) opts.pointer = !opts.pointer;
            if (two && hand[1].down & HidNpadButton_StickL) opts.pointer2 = !opts.pointer2;
            save_opts();
        }
        if (ask_lines) {  // the last frame's 2D registers, line by line, into the game's folder (to look into a picture's fault)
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
        const Layout &lay = layout();
        // a lone + or -: the game's once it has been held a few frames (or, let go sooner, for a few frames after), so that pressing
        // both to open the menu doesn't press START or SELECT
        auto lone = [&](u64 &held, u64 bit, int &n, int &tap) {
            if (held & bit) {
                if (n < 50) n++;
                if (n < 4 || n == 99) held &= ~bit;
            } else {
                if (n > 0 && n < 4) tap = 4;
                n = 0;
                if (tap > 0) tap--, held |= bit;
            }
        };
        const bool playing = !both && !menu.open && !editor.active;  // (the menu's buttons aren't the game's)
        for (int k = 0; k < seats(); k++) {
            Hand &h = hand[k];
            Ds &its = k ? *second.d : d;
            const bool pointer = k ? opts.pointer2 : opts.pointer;
            if (!both) lone(h.held, HidNpadButton_Plus, h.plus_n, h.plus_tap), lone(h.held, HidNpadButton_Minus, h.minus_n, h.minus_tap);
            const bool zr = h.held & HidNpadButton_ZR;
            u64 held = playing ? h.held : 0;
            if (pointer) held &= ~(u64)HidNpadButton_ZR;  // (it touches)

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
            its.keyinput = keys;
            its.extkeyin = (u16)(ext | (world.lid ? 0x80 : 0));
            // the touch screen, where this DS's bottom screen is drawn (the last drawn on top)
            const int bottom_screen = k * 2 + 1;
            its.touching = false;
            const auto touch_at = [&](int px, int py) {
                for (size_t i = lay.items.size(); i-- > 0;) {
                    const Item &it = lay.items[i];
                    if (it.screen != bottom_screen || !it.r.contains(px, py)) continue;
                    int sx, sy;
                    it.to_screen(px, py, 256, 192, &sx, &sy);
                    its.touching = true, its.touch_x = (u16)sx, its.touch_y = (u16)sy;
                    break;
                }
            };
            if (!menu.open && !editor.active && touch && !two) touch_at((int)ts.touches[0].x, (int)ts.touches[0].y);
            else if (!menu.open && !editor.active && touch)  // (whoever's it lands on)
                for (int i = 0; i < ts.count && !its.touching; i++) touch_at((int)ts.touches[i].x, (int)ts.touches[i].y);
            if (!k && !touch && !menu.open && !editor.active && has_remote && remote.touching)  // (the other console's, in 320x240)
                d.touching = true, d.touch_x = (u16)std::min(remote.tx * 256 / 320, 255), d.touch_y = (u16)std::min(remote.ty * 192 / 240, 191);
            // the pointer: moved by the right stick over the bottom screen, touching while ZR is held
            dsov::Notes::Pointer at;
            if (pointer && !menu.open && !editor.active) {
                const Item *bottom = nullptr;
                for (const Item &it : lay.items)
                    if (it.screen == bottom_screen) bottom = &it;
                if (bottom) {
                    const float x = h.rs.x / 32767.0f, y = h.rs.y / 32767.0f, far = x * x + y * y;
                    const float step = far * bottom->r.w / 64 * (float)(1 << opts.pointer_speed);
                    if (far > 0.02f) h.x += x * step, h.y -= y * step;
                    const Rect &b = bottom->r;
                    h.x = std::clamp(h.x, (float)b.x, (float)(b.x + b.w - 1)), h.y = std::clamp(h.y, (float)b.y, (float)(b.y + b.h - 1));
                    at = {(int)h.x, (int)h.y, zr && !both};
                    if (at.touching) touch_at(at.x, at.y);
                }
            }
            if (at != notes.pointer[k]) notes.pointer[k] = at, redraw = true;
        }
        if (!two && notes.pointer[1].x >= 0) notes.pointer[1] = {}, redraw = true;
        // the two notes: how to open the menu, sliding out, and the layout's name
        const int hint = frames_run < hint_end ? 0 : frames_run < hint_end + k_hint_slide ? (int)((frames_run - hint_end) * (frames_run - hint_end) * 132 / (k_hint_slide * k_hint_slide)) : -1;
        if (hint != notes.hint) notes.hint = hint, redraw = true;
        // the game's wireless began: by which way, for six seconds (two consoles that go different ways never find each other)
        if (const int n = localplay::began(); n != plays) plays = n, note = localplay::began_words(), notes.toast = note.c_str(), toast_until = frames_run + 360, redraw = true;
        if (notes.toast && frames_run >= toast_until) notes.toast = nullptr, redraw = true;
        frames_run++;

        const u64 e0 = armGetSystemTick();
        if (two) {
            seats_begin();
            semaphoreSignal(&second.job);
            seat_frame(0, d);
        } else {
#ifdef DS_RECOMP
            recomp_frame(d);
#else
            run_frame(d);
#endif
        }
        emu_ns += armTicksToNs(armGetSystemTick() - e0);
        if (two) help_lines(second.draws, k_seats), semaphoreWait(&second.done);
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
            if (pr.dk && scale_wanted() != (int)dsdk::scale()) dsdk::set_scale(scale_wanted());  // (docked, or not)
            if (shows || menu.open) redraw = true;
            // (what the filter takes: of a whole second with the same one)
            const bool known = dsdk::measured(world.ms_filter, world.ms_all) && filter_seen == opts.filter;
            if (!known) world.ms_filter = world.ms_all = 0;
            filter_seen = opts.filter;
            if (world.filter_refused != dsdk::filter_refused()) world.filter_refused = !world.filter_refused, redraw = true;
        }
        if (redraw) {
            redraw = false;
            dsov::Picture &pic = ovs[ov_back];
            dsov::draw(pic, opts, rd, menu, world, pr.dk ? (int)dsdk::scale() : 0, notes, editor.active ? &editor : nullptr);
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
            fprintf(stderr, "[stats] %.1f fps shown, the game's 3D %u/s; cores %d%% %d%% %d%%, GPU %d%%; presenter %.2f ms a frame on the CPU, GPU %.2f ms a frame (%.2f to the end of the 3D, %.2f the screens put together); "
                            "3D %ux, %.0f polygons a frame; RAM %llu/%llu MB\n",
                    st.frames / wall, rd.game_fps, rd.cpu[0], rd.cpu[1], rd.cpu[2], rd.gpu, st.frames ? st.cpu_ns / 1e6 / st.frames : 0.0,
                    st.gpu_frames ? st.gpu_ns / 1e6 / st.gpu_frames : 0.0, st.gpu_frames ? st.gpu_3d / 1e6 / st.gpu_frames : 0.0,
                    st.gpu_frames ? st.gpu_whole / 1e6 / st.gpu_frames : 0.0, pr.dk ? dsdk::scale() : 1, st.frames ? (double)st.polys / st.frames : 0.0,
                    (unsigned long long)(rd.ram_used >> 20), (unsigned long long)(rd.ram_total >> 20));
            wifi_log(d);
            if (two) core(1).jit_stats(*second.d), core(1).wifi_log(*second.d);
            log_t0 = armGetSystemTick(), log_frames = 0;
        }
        if (++fps_n == (opts.detailed_log ? 60 : 300)) {  // (the log: frames a second, and how long the DS itself takes of each)
            const u64 ns = armTicksToNs(armGetSystemTick() - fps_t0);
            fprintf(stderr, "%.1f fps, the DS %.2f ms a frame, its 2D %.2f ms on another core; sound ran out %u times\n", fps_n * 1e9 / ns,
                    emu_ns / 1e6 / fps_n, rn.ns / 1e6 / fps_n, (unsigned)dsaudio::take_underruns());
            rn.ns = 0;
            if (two) fprintf(stderr, "  the second DS %.2f ms a frame, its 2D %.2f ms; it waited %.2f ms for it\n", second.ns / 1e6 / fps_n, rn2.ns / 1e6 / fps_n, rn2.ns_wait / 1e6 / fps_n);
            second.ns = rn2.ns = rn2.ns_wait = 0;
            fprintf(stderr, "  the 3D drawn on core 1 in %.2f ms, and on the 2D's core %.2f ms; the game waited %.2f ms for it, %.2f ms for its geometry and %.2f ms for the 2D; core 1's part of the 2D %.2f ms\n",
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
        if (two && second.d->save_dirty && armTicksToNs(armGetSystemTick() - last_save2) > 2000000000ull) core(1).save_flush(*second.d), last_save2 = armGetSystemTick();
    }
    share::stop();
    second_off();
    save_flush(d);
    wifi_quit();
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
    semaphoreWait(&pr.free_[0]);
    pr.quit = true;
    semaphoreSignal(&pr.ready[0]);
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
    if (!k_desktop) process_games::say("closed");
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
