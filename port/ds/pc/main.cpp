#include <chrono>
// The PC runner: a DS game headless, its screens written to pictures at chosen frames, for working on the runtime
#include "../ds.h"
#include "../core.h"
#include "../second.h"
#include "../wifi_here.h"
#include "sampler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#include <condition_variable>
#include <mutex>

using namespace ds;

#ifdef DS_NET  // (with port/desktop/localplay_win.cpp: several of these on one PC play together; DS_MAC=n, a different one for each)
#include <stdarg.h>
namespace localplay { void set_mode(int mode); }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
#endif

// DS_HASH=file: 8 bytes for each frame's two screens, to compare two builds picture by picture
struct two {  // (two screens' pictures, as gpu2d_render takes them)
    u32 *p[2];
    two(u32 (*s)[256 * 192]) : p{s[0], s[1]} {}
};
static FILE *hashes;
static void hash_frame(const Ds &d) {
    if (!hashes) return;
    u64 h = 0xcbf29ce484222325ull;
    static const bool codes = getenv("DS_HASH2") != nullptr;  // (how the 3D takes part in each pixel, for a GPU to mix: too)
    if (codes) {
        static u32 scr[2][256 * 192], aux[2][256 * 192];
        u32 *const o[2] = {scr[0], scr[1]}, *const x[2] = {aux[0], aux[1]};
        gpu2d_render(*d.f2d, o, x);
        for (int s = 0; s < 2; s++)
            for (int i = 0; i < 256 * 192; i++) {
                h = (h ^ scr[s][i]) * 0x100000001b3ull;
                if ((scr[s][i] >> 24) != 0xff) h = (h ^ aux[s][i]) * 0x100000001b3ull;
            }
    }
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < 256 * 192; i++) h = (h ^ (d.fb[s][i] & 0xffffff)) * 0x100000001b3ull;
    fwrite(&h, 8, 1, hashes);
}

// DS_THREADS=1: the 2D and the 3D on threads of their own, handed over as the console's program does (switch/main.cpp)
struct Sem {
    std::mutex m;
    std::condition_variable cv;
    int n;
    explicit Sem(int n) : n(n) {}
    void give() { std::lock_guard<std::mutex> l(m); n++, cv.notify_one(); }
    void take() { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return n > 0; }); n--; }
};
static Sem job2d(0), done2d(1), job3d(0), done3d(0);
static void (*fn3d)(void *);
static void *arg3d;
static bool ending;
static void start_threads(Ds &d, std::vector<std::thread> &ts) {
    d.frame2d_wait = [](void *) { done2d.take(); };
    d.frame2d_ready = [](void *) { job2d.give(); };
    d.job3d_start = [](void *, void (*fn)(void *), void *arg) { fn3d = fn, arg3d = arg, job3d.give(); };
    d.job3d_wait = [](void *) { done3d.take(); };
    ts.emplace_back([&d] {
        for (;;) {
            job2d.take();
            if (ending) return;
            gpu2d_capture(d);
            gpu3d_help();
            gpu2d_render(*d.f2d, two(d.fb).p);
            hash_frame(d);
            done2d.give();
            gpu3d_help();
        }
    });
    ts.emplace_back([] {
        for (;;) {
            job3d.take();
            if (ending) return;
            fn3d(arg3d);
            done3d.give();
        }
    });
}

// DS_SEATS=2: two DSs with the same game in this program, as a console has them for two players (core.h, wifi_here.h; built with the runtime
// twice, DS_SECOND). The second one's keys are those with "2:" before them, its pictures are s<frame>.ppm and its save save.p2.bin.
// DS_SECOND_AT=600,900,1200: made at the first of these frames, put away at the next, and so on
struct Second {
    Ds *d = nullptr;
    std::thread thread;
    Sem job{0}, done{0};
    double ms[2] = {}, both = 0;  // (each one's time, with what it waits for the other; and the picture's)
    int frames = 0;
};
static Second two_ds;
static double ms_since(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
static void run_seat(int seat, Ds &d) {
    const auto t0 = std::chrono::steady_clock::now();
    seat_frame(seat, d);
    two_ds.ms[seat] += ms_since(t0);
}
static void second_starts(Ds &d) {
    Second &s = two_ds;
    const auto t0 = std::chrono::steady_clock::now();
    s.d = second_open(d, d.save_path.substr(0, d.save_path.rfind('.')) + ".p2.bin");
    if (!s.d) return;
    fprintf(stderr, "[two] the second DS made in %.1f ms\n", ms_since(t0));
    s.thread = std::thread([] {
        for (;;) {
            two_ds.job.take();
            if (!two_ds.d) return;
            run_seat(1, *two_ds.d);
            two_ds.done.give();
        }
    });
}
static void second_ends() {
    Second &s = two_ds;
    Ds *const d = s.d;
    s.d = nullptr, s.job.give(), s.thread.join();
    second_close(d);
    s.frames = 0, s.both = s.ms[0] = s.ms[1] = 0;
}
static void run_both(Ds &d) {
    const auto t0 = std::chrono::steady_clock::now();
    seats_begin();
    two_ds.job.give();
    run_seat(0, d);
    two_ds.done.take();
    two_ds.both += ms_since(t0);
    if (++two_ds.frames < 300) return;
    fprintf(stderr, "[two] frame %u: %.2f ms a picture (%.2f and %.2f); %s / %s\n", d.frame, two_ds.both / 300, two_ds.ms[0] / 300, two_ds.ms[1] / 300,
            wifi_says(d).c_str(), core(1).wifi_says(*two_ds.d).c_str());
    wifi_log(d), core(1).wifi_log(*two_ds.d);
    two_ds.frames = 0, two_ds.both = two_ds.ms[0] = two_ds.ms[1] = 0;
}

namespace ds { extern u64 sp_hist[0x10000]; }
#ifdef DS_PROF
#include <map>
#include <vector>
#include <algorithm>
namespace ds {
extern double prof_ms[8];
extern u64 io_calls[2];
#ifdef DS_HIST
extern std::map<u32, u64> pc_hist[2];
#endif
}
#endif

static void write_ppm(const char *path, const u32 *top, const u32 *bottom) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n256 384\n255\n");
    for (int s = 0; s < 2; s++) {
        const u32 *p = s ? bottom : top;
        for (int i = 0; i < 256 * 192; i++) {
            const u8 rgb[3] = {(u8)p[i], (u8)(p[i] >> 8), (u8)(p[i] >> 16)};
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

#ifdef _WIN32
#include <windows.h>
// a crash: its code and where, before the process goes (the runner's only report of one)
static LONG WINAPI on_crash(EXCEPTION_POINTERS *e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == 0xC0000005 || code == 0xC00000FD || code == 0xC000001D || code == 0xC0000094 || code == 0xC0000409) {
        fprintf(stderr, "[crash] %08lx at %p (rsp %p)\n", code, e->ExceptionRecord->ExceptionAddress, (void *)e->ContextRecord->Rsp);
        fflush(stderr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static Ds first;
int main(int argc, char **argv) {
#ifdef _WIN32
    AddVectoredExceptionHandler(1, on_crash);
#endif
#ifdef DS_SAMPLE
    sampler::start();
#endif
    if (argc < 2) {
        fprintf(stderr, "dsrun <game.nds> [frames] [shot every n frames] [outdir]\n");
        return 1;
    }
    Ds &d = first;
    std::string err;
    if (const char *k = getenv("DS_KEYS")) keys_folder = k;
    if (!load_rom(d, argv[1], &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    const int frames = argc > 2 ? atoi(argv[2]) : 120;
    const int every = argc > 3 ? atoi(argv[3]) : 30;
    const std::string out = argc > 4 ? argv[4] : ".";
    d.save_path = out + "/save.bin";
    if (const char *l = getenv("DS_LOG")) d.log_level = atoi(l);
#ifdef DS_NET
    localplay::set_mode(2);
    if (const char *m = getenv("DS_MAC")) d.mac[5] = (u8)atoi(m), d.nick[0] = (u16)('A' + atoi(m) % 26), d.nick[1] = 0;
#endif
    if (const char *l = getenv("DS_LOG")) d.log_level = atoi(l);
    reset(d);
    if (getenv("DS_SEATS") && atoi(getenv("DS_SEATS")) == 2) second_starts(d);
    // DS_WAV=file: the sound, as a WAV (stereo, 16 bits, 32728 Hz)
    static FILE *wav = nullptr;
    static u32 wav_bytes = 0;
    if (const char *w = getenv("DS_WAV")) {
        if ((wav = fopen(w, "wb"))) {
            static const u8 blank[44] = {};
            fwrite(blank, 1, 44, wav);
            d.audio_out = [](const s16 *lr, int n) { wav_bytes += (u32)fwrite(lr, 4, (size_t)n, wav) * 4; };
        }
    }
    // the geometry on a thread of its own (DS_NOGEO=1: on this one)
    static std::thread geo_thread;
    if (!getenv("DS_NOGEO"))
        gpu3d_geometry_thread([](void (*run)(void *), void *arg, void *) { geo_thread = std::thread(run, arg); }, nullptr);
#ifdef DS_RECOMP
    recomp_init(d);
#endif
    // keys: "frame:key:frames" (A B SELECT START RIGHT LEFT UP DOWN R L X Y, or T<x>,<y> to touch)
    struct Press { int at, len, bit; int tx, ty; int seat; };
    std::vector<Press> presses;
    static const char *names[] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};
    for (int i = 5; i < argc; i++) {
        int at = 0, len = 0;
        char key[32] = {};
        const int seat = !strncmp(argv[i], "2:", 2) && strchr(argv[i] + 2, ':') != strrchr(argv[i], ':');
        if (sscanf(argv[i] + 2 * seat, "%d:%31[^:]:%d", &at, key, &len) != 3) continue;
        Press p{at, len, -1, 0, 0, seat};
        if (key[0] == 'T') {
            sscanf(key + 1, "%d,%d", &p.tx, &p.ty);
            p.bit = 100;
        }
        for (int k = 0; k < 12; k++)
            if (!strcmp(key, names[k])) p.bit = k;
        if (p.bit >= 0) presses.push_back(p);
    }
    // DS_TRACE=dir: the ARM9's memory once the game is up (frame 120) and every address it called, for tools/ds/recomp.py
    const char *trace_dir = getenv("DS_TRACE");
    static std::vector<u32> calls, calls7;
    if (trace_dir) d.c9.trace_calls = &calls, d.c7.trace_calls = &calls7;
    if (const char *h = getenv("DS_HASH")) hashes = fopen(h, "wb");
    static std::vector<std::thread> workers;
    const bool threaded = getenv("DS_THREADS") != nullptr;
    if (threaded) start_threads(d, workers);
    // DS_SHOTS=1: only the frames that are written are drawn (what a game captures is always taken): twice as fast, to go through many games
    static bool wanted = true;
    const bool shots = !threaded && every && getenv("DS_SHOTS");
    if (shots) {
        d.frame2d_wait = [](void *) {};
        d.frame2d_ready = [](void *) {
            gpu2d_capture(d);
            if (wanted) gpu2d_render(*d.f2d, two(d.fb).p);
        };
    }
    const bool gpu_way = getenv("DS_GPU3D") != nullptr;  // as on the console: the 3D left to a GPU (not drawn here: its pixels are clear)
    for (int f = 1; f <= frames; f++) {
        d.cpu3d = !gpu_way;
        wanted = !shots || (f + 1) % every < 2;
        if (calls7.size() > 500000) {
            std::sort(calls7.begin(), calls7.end());
            calls7.erase(std::unique(calls7.begin(), calls7.end()), calls7.end());
        }
        if (calls.size() > 500000) {  // (each call's address once)
            std::sort(calls.begin(), calls.end());
            calls.erase(std::unique(calls.begin(), calls.end()), calls.end());
        }
        if (trace_dir && f == 121) {
            const std::string dir = trace_dir;
            if (FILE *o = fopen((dir + "/main.bin").c_str(), "wb")) fwrite(d.main_ram, 1, 0x400000, o), fclose(o);
            if (FILE *o = fopen((dir + "/itcm.bin").c_str(), "wb")) fwrite(d.itcm, 1, 0x8000, o), fclose(o);
            if (FILE *o = fopen((dir + "/dtcm.bin").c_str(), "wb")) fwrite(d.dtcm, 1, 0x4000, o), fclose(o);
            if (FILE *o = fopen((dir + "/wram7.bin").c_str(), "wb")) fwrite(d.wram7, 1, 0x10000, o), fclose(o);
            if (FILE *o = fopen((dir + "/swram.bin").c_str(), "wb")) fwrite(d.swram, 1, 0x8000, o), fclose(o);
        }
        if (static const char *at = getenv("DS_SECOND_AT"); at && *at && (u32)f == strtoul(at, nullptr, 10)) {
            two_ds.d ? second_ends() : second_starts(d);
            at = strchr(at, ',') ? strchr(at, ',') + 1 : nullptr;
        }
        for (int seat = 0; seat < (two_ds.d ? 2 : 1); seat++) {
            Ds &d = seat ? *two_ds.d : ::first;
            u16 keys = 0x3ff;
            u8 ext = 0x7f;
            d.touching = false;
            for (const Press &p : presses) {
                if (p.seat != seat || f < p.at || f >= p.at + p.len) continue;
                if (p.bit == 100) d.touching = true, d.touch_x = (u16)p.tx, d.touch_y = (u16)p.ty;
                else if (p.bit < 10) keys &= (u16)~(1u << p.bit);
                else ext &= (u8)~(1u << (p.bit - 10));
            }
            d.keyinput = keys;
            d.extkeyin = ext;
            d.cpu3d = !gpu_way;
        }
#ifdef DS_RECOMP
        recomp_frame(d);
#else
        if (two_ds.d) run_both(d);
        else run_frame(d);
#endif
        if (!threaded) hash_frame(d);
        // DS_F2D=every,folder: each of those frames as the 2D takes it (Frame2D), in a file, for port/ds/pc/bench2d.cpp
        if (static const char *const fd = getenv("DS_F2D"); fd && strchr(fd, ',') && f % std::max(1, atoi(fd)) == 0) {
            char name[512];
            snprintf(name, sizeof name, "%s/%05d.f2d", strchr(fd, ',') + 1, f);
            if (FILE *o = fopen(name, "wb")) {
                const bool deep = d.f2d->deep3d;
                if (const Frame3D *g = d.f2d->has3d ? gpu3d_snapshot(d.f2d->serial3d) : nullptr) d.f2d->deep3d = g->deep;
                fwrite(d.f2d, sizeof *d.f2d, 1, o), fclose(o);
                d.f2d->deep3d = deep;
            }
        }
        // DS_BESIDE=every,folder,x,y: both screens with what is past their edges (Frame2D::around, remembered), in pictures w<frame>.ppm
        if (static const char *const bs = getenv("DS_BESIDE"); bs) {
            static int each, ax, ay;
            static char dir[400];
            static const bool read = sscanf(bs, "%d,%399[^,],%d,%d", &each, dir, &ax, &ay) == 4;
            static u32 o[2][k_most_px], x[2][k_most_px];
            u32 *const op[2] = {o[0], o[1]}, *const xp[2] = {x[0], x[1]};
            Frame2D &g = *d.f2d;
            if (read) {
                for (int s = 0; s < 2; s++) g.around[s] = {ax, ay}, g.remember[s] = true;
                gpu2d_render(g, op, xp);
                const int w = g.around[0].w(), h = g.around[0].h();
                char name[512];
                snprintf(name, sizeof name, "%s/w%05d.ppm", dir, f);
                if (FILE *out = f % each ? nullptr : fopen(name, "wb")) {
                    fprintf(out, "P6 %d %d 255%c", w, h * 2, 10);
                    for (int i = 0; i < w * h * 2; i++) {
                        const u32 c = o[i / (w * h)][i % (w * h)];
                        const u8 rgb[3] = {(u8)c, (u8)(c >> 8), (u8)(c >> 16)};
                        fwrite(rgb, 3, 1, out);
                    }
                    fclose(out);
                }
                for (int s = 0; s < 2; s++) g.around[s] = {}, g.remember[s] = false;
            }
        }
        // DS_TMORE=from,to,x,y,kind (1 remembered, 2 a scene): the 2D's time for those frames as they are and with more of the game past the top screen's edges
        // (Frame2D::around), and a sum of those pictures, to compare two builds. With DS_TWO=1 they are drawn by two threads
        if (static const char *const tm = getenv("DS_TMORE"); tm) {
            static int from, to, ax, ay, rem;
            static bool read = sscanf(tm, "%d,%d,%d,%d,%d", &from, &to, &ax, &ay, &rem) == 5;
            static u32 o[2][k_most_px], x[2][k_most_px];
            static double ms[2];
            static u64 h = 0xcbf29ce484222325ull;
            u32 *const op[2] = {o[0], o[1]}, *const xp[2] = {x[0], x[1]};
            if (read && f <= to) {  // (from the start: what is remembered is)
                Frame2D &g = *d.f2d;
                for (int k = 0; k < 2; k++) {
                    g.around[0] = k ? Around{ax, ay} : Around{}, g.around[1] = {}, g.remember[0] = g.remember[1] = k && rem == 1;
                    if (rem == 2 && g.has3d) g.gpu3d = true, g.deep3d = k, gpu3d_see_through(g.see3d, g.span3d);  // (as with a GPU that draws the 3D, and a scene)
                    const auto t0 = std::chrono::steady_clock::now();
                    if (getenv("DS_TWO")) {
                        static Share2D all;
                        all.begin(g, op, xp);
                        std::thread other([] { all.work(false); });
                        all.work(true), other.join(), all.end();
                    } else gpu2d_render(g, op, xp);
                    if (f > from) ms[k] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / (to - from);
                }
                for (int i = 0; i < g.around[0].w() * g.around[0].h(); i++) h = (h ^ o[0][i]) * 0x100000001b3ull;
                g.around[0] = {}, g.remember[0] = g.remember[1] = g.deep3d = false;
                if (rem == 2) g.gpu3d = false;
                if (f == to) fprintf(stderr, "[tmore] 2D %.2f ms a frame, with more %.2f ms; sum %016llx\n", ms[0], ms[1], (unsigned long long)h);
            }
        }
#ifdef DS_NET
        {  // (no faster than a DS: the others are paced by their own clocks)
            static auto t0 = std::chrono::steady_clock::now();
            static auto shown = t0;
            static const int fast = getenv("DS_FAST") ? atoi(getenv("DS_FAST")) : 0;  // (that many frames as fast as they go)
            if (f == fast) t0 = std::chrono::steady_clock::now() - std::chrono::microseconds((u64)f * 16715);
            static const bool free = getenv("DS_FREE");  // (and all of them, to see how many there could be)
            if (f > fast && !free) std::this_thread::sleep_until(t0 + std::chrono::microseconds((u64)f * 16715));
            if (f % 300 == 0) {
                const auto t = std::chrono::steady_clock::now();
                fprintf(stderr, "[net] frame %d: %.1f fps; %s\n", f, 300 / std::chrono::duration<double>(t - shown).count(), wifi_says(d).c_str());
                shown = t;
                wifi_log(d);
            }
        }
#endif
#ifdef DS_PROF
        if (getenv("DS_PROFLOG") && f % 60 == 0) {  // each second's times, and whether the game is capturing its 3D
            static double was[8];
            static u64 s9, s7;
            fprintf(stderr, "[prof60] %d: ARM9 %.2f ARM7 %.2f 2D %.2f 3D %.2f sound %.2f geometry %.2f ms; steps %llu %llu; captures %d; %d polygons\n", f,
                    (prof_ms[0] - was[0]) / 60, (prof_ms[1] - was[1]) / 60, (prof_ms[2] - was[2]) / 60, (prof_ms[3] - was[3]) / 60,
                    (prof_ms[4] - was[4]) / 60, (prof_ms[7] - was[7]) / 60, (unsigned long long)(d.c9.steps - s9) / 60,
                    (unsigned long long)(d.c7.steps - s7) / 60, d.capturing, gpu3d_serial() && gpu3d_snapshot(gpu3d_serial()) ? gpu3d_snapshot(gpu3d_serial())->npolys : 0);
            memcpy(was, prof_ms, sizeof was), s9 = d.c9.steps, s7 = d.c7.steps;
        }
#endif
        if (const char *cl = getenv("DS_CAPLOG")) {  // DS_CAPLOG=from,to: each frame's display modes, capture and banks
            int from = 0, to = 0;
            sscanf(cl, "%d,%d", &from, &to);
            if (f >= from && f < to) {
                u32 a0, b0, cap;
                memcpy(&a0, d.line_io[96][0], 4), memcpy(&b0, d.line_io[96][1], 4), memcpy(&cap, d.line_io[0][0] + 0x64, 4);
                fprintf(stderr, "[cap] %d: A %08x B %08x cap %08x pow %04x banks", f, a0, b0, cap, d.line_pow[96]);
                for (int i = 0; i < 9; i++) fprintf(stderr, " %02x", d.vramcnt[i]);
                fprintf(stderr, " swaps %u BG", d.swaps3d);
                for (int i = 0; i < 4; i++) fprintf(stderr, " %04x", d.line_io[96][0][8 + 2 * i] | d.line_io[96][0][9 + 2 * i] << 8);
                fprintf(stderr, " /");
                for (int i = 0; i < 4; i++) fprintf(stderr, " %04x", d.line_io[96][1][8 + 2 * i] | d.line_io[96][1][9 + 2 * i] << 8);
                fprintf(stderr, " bld %04x\n", d.line_io[96][0][0x50] | d.line_io[96][0][0x51] << 8);
            }
        }
        if (getenv("DS_SWAPLOG") && f % 60 == 59) {  // (the game's own 3D frames, each second of the DS's)
            static u32 last;
            fprintf(stderr, "[swaps] frame %d: %u 3D pictures in the last 60\n", f, d.swaps3d - last);
            last = d.swaps3d;
        }
        if (every && f % every == 0) {
            char p[512];
            snprintf(p, sizeof p, "%s/f%04d.ppm", out.c_str(), f);
            write_ppm(p, d.fb[0], d.fb[1]);
            if (two_ds.d) {
                snprintf(p, sizeof p, "%s/s%04d.ppm", out.c_str(), f);
                write_ppm(p, two_ds.d->fb[0], two_ds.d->fb[1]);
            }
            if (getenv("DS_LINEIO")) {  // each line's BG scroll and control (engine A), to see per-line effects
                snprintf(p, sizeof p, "%s/f%04d_lines.txt", out.c_str(), f);
                if (FILE *t = fopen(p, "w")) {
                    for (int y = 0; y < 192; y++) {
                        const u8 *r = d.f2d->io[y][0];
                        fprintf(t, "%3d disp %08x", y, r[0] | r[1] << 8 | r[2] << 16 | (u32)r[3] << 24);
                        for (int b = 0; b < 4; b++)
                            fprintf(t, " bg%d %04x h%03x v%03x", b, r[8 + 2 * b] | r[9 + 2 * b] << 8, (r[0x10 + 4 * b] | r[0x11 + 4 * b] << 8) & 0x1ff,
                                    (r[0x12 + 4 * b] | r[0x13 + 4 * b] << 8) & 0x1ff);
                        fprintf(t, "\n");
                    }
                    fclose(t);
                }
            }
            if (getenv("DS_MIXCHECK") && d.f2d->has3d) {
                // the GPU's mix (screen_fsh.glsl) done here with the picture's own 3D for X: it should give the 2D's own result
                static u32 scr[2][256 * 192], aux[2][256 * 192];
                gpu2d_render(*d.f2d, two(scr).p, two(aux).p);
                int coded = 0, off = 0, worst = 0;
                for (int s = 0; s < 2; s++)
                    for (int i = 0; i < 256 * 192; i++) {
                        const u32 c = scr[s][i];
                        if ((c >> 24) == 0xff) continue;
                        coded++;
                        const bool top = (d.f2d->powcnt[i / 256] & 0x8000) ? s == 0 : s == 1;  // (engine A's screen: the 3D's)
                        if (!top) continue;
                        const u32 x3 = d.f2d->fb3d[i], ax = aux[s][i];
                        const int code = (int)(c >> 24), mode = code & 3, k = code >> 2;
                        float res[3];
                        for (int ch = 0; ch < 3; ch++) {
                            const float X = ((x3 >> (8 * ch)) & 255) / 255.f, A = ((ax >> (8 * ch)) & 255) / 255.f;
                            float v;
                            if (mode == 0) v = X;
                            else if (mode == 1) v = std::min(X * k / 16.f + A, 1.f);
                            else {
                                const float ea = (float)((((x3 >> 24) & 31) + 1) >> 1) / 16.f;
                                v = std::min(X * ea + A * (1 - ea), 1.f);
                            }
                            const int mb = (int)(ax >> 24), mf = mb & 31, mm = mb >> 5;
                            if (mm == 1) v += (1 - v) * mf / 16.f;
                            if (mm == 2) v -= v * mf / 16.f;
                            res[ch] = v;
                        }
                        int dmax = 0;
                        for (int ch = 0; ch < 3; ch++) dmax = std::max(dmax, abs((int)(res[ch] * 255 + 0.5f) - (int)((c >> (8 * ch)) & 255)));
                        if (dmax > 12) off++;
                        worst = std::max(worst, dmax);
                    }
                fprintf(stderr, "[mix] %s: %d pixels mixed again, %d off by more than 12 (worst %d)\n", p, coded, off, worst);
            }
            if (getenv("DS_T2D") && d.f2d->has3d) {
                // the 2D's time, the CPU's 3D way and the GPU's (each 20 times)
                static u32 o[2][256 * 192], ax[2][256 * 192];
                static Frame2D g;
                g = *d.f2d;
                double ms[2];
                for (int k = 0; k < 2; k++) {
                    g.gpu3d = k == 1;
                    if (k) gpu3d_see_through(g.see3d, g.span3d);
                    const auto t0 = std::chrono::steady_clock::now();
                    for (int r = 0; r < 20; r++) gpu2d_render(g, two(o).p, two(ax).p);
                    ms[k] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 20;
                }
                int see = 0;
                for (int i = 0; i < 192; i++) see += g.see3d[i];
                fprintf(stderr, "[t2d] %s: the 2D %.2f ms the CPU's way, %.2f ms the GPU's; %d lines see-through; BLDCNT %04x\n", p, ms[0], ms[1], see,
                        (unsigned)(d.f2d->io[96][0][0x50] | d.f2d->io[96][0][0x51] << 8));
            }
            if (getenv("DS_MIXCHECK2") && d.f2d->has3d) {
                // the 2D told the GPU's way (Frame2D::gpu3d: the colour without the 3D, and how it is with it), mixed here as
                // screen_fsh.glsl does with this picture's own 3D for the GPU's: it should give the 2D's own result with the 3D
                static u32 ref[2][256 * 192], scr[2][256 * 192], aux[2][256 * 192];
                static Frame2D g;
                gpu2d_render(*d.f2d, two(ref).p, nullptr);
                g = *d.f2d;
                g.gpu3d = true;
                gpu3d_see_through(g.see3d, g.span3d);
                int missed = 0;  // (see-through 3D pixels on a line not marked)
                for (int i = 0; i < 256 * 192; i++) {
                    const u32 al = g.fb3d[i] >> 24;
                    if (al > 0 && al < 31 && !g.see3d[i / 256]) missed++;
                    if (al > 0 && ((i & 255) < g.span3d[i / 256][0] || (i & 255) > g.span3d[i / 256][1])) missed++, fprintf(stderr, "[mix2] 3D at %d,%d (alpha %u, colour %06x) outside %d-%d\n", i & 255, i / 256, al, g.fb3d[i] & 0xffffff, g.span3d[i / 256][0], g.span3d[i / 256][1]);
                }
                if (missed) fprintf(stderr, "[mix2] %d see-through 3D pixels on lines not marked\n", missed);
                gpu2d_render(g, two(scr).p, two(aux).p);
                int off = 0, worst = 0, coded = 0;
                for (int sc = 0; sc < 2; sc++)
                    for (int i = 0; i < 256 * 192; i++) {
                        const u32 c = scr[sc][i];
                        const bool top = (g.powcnt[i / 256] & 0x8000) ? sc == 0 : sc == 1;
                        float res[3];
                        for (int ch = 0; ch < 3; ch++) res[ch] = ((c >> (8 * ch)) & 255) / 255.f;
                        const u32 x3 = g.fb3d[i];
                        if ((c >> 24) != 0xff && top && (x3 >> 24)) {
                            coded++;
                            const u32 ax = aux[sc][i];
                            const int code = (int)(c >> 24), mode = code & 3, k = code >> 2;
                            for (int ch = 0; ch < 3; ch++) {
                                const float X = ((x3 >> (8 * ch)) & 255) / 255.f, A = ((ax >> (8 * ch)) & 255) / 255.f;
                                float v;
                                if (mode == 0) v = X;
                                else if (mode == 1) v = std::min(X * k / 16.f + A, 1.f);
                                else {
                                    const float ea = (float)((((x3 >> 24) & 31) + 1) >> 1) / 16.f;
                                    v = std::min(X * ea + A * (1 - ea), 1.f);
                                }
                                const int mb = (int)(ax >> 24), mf = mb & 31, mm = mb >> 5;
                                if (mm == 1) v += (1 - v) * mf / 16.f;
                                if (mm == 2) v -= v * mf / 16.f;
                                res[ch] = v;
                            }
                        }
                        const u32 r = ref[sc][i];
                        int dmax = 0;
                        for (int ch = 0; ch < 3; ch++) dmax = std::max(dmax, abs((int)(res[ch] * 255 + 0.5f) - (int)((r >> (8 * ch)) & 255)));
                        if (dmax > 12) off++;
                        worst = std::max(worst, dmax);
                    }
                fprintf(stderr, "[mix2] %s: %d pixels with the 3D, %d off by more than 12 (worst %d)\n", p, coded, off, worst);
            }
            if (getenv("DS_MARKS")) {  // (the pixels the 2D marked as the 3D's own, for a GPU's larger 3D)
                int n[2] = {0, 0};
                for (int s = 0; s < 2; s++)
                    for (int i = 0; i < 256 * 192; i++) n[s] += (d.fb[s][i] >> 24) != 0xff;
                const u32 *l3 = gpu3d_line(d, 0);
                int drawn = 0;
                for (int i = 0; l3 && i < 256 * 192; i++) drawn += (l3[i] >> 24) != 0;
                const Frame3D *f3 = gpu3d_snapshot(gpu3d_serial());
                u32 dispcnt_a, dispcapcnt;
                memcpy(&dispcnt_a, d.io9, 4), memcpy(&dispcapcnt, d.io9 + 0x64, 4);
                fprintf(stderr, "[marks] %s: top %d, bottom %d; 3D: %d pixels drawn, %d polygons; DISPCNT %08x, DISPCAPCNT %08x, POWCNT1 %04x\n",
                        p, n[0], n[1], drawn, f3 ? f3->npolys : -1, dispcnt_a, dispcapcnt, d.powcnt1);
            }
            fprintf(stderr, "[pc] frame %d: ARM9 pc %08x (%llu steps), ARM7 pc %08x (%llu steps)\n", f, d.c9.r[15],
                    (unsigned long long)d.c9.steps, d.c7.r[15], (unsigned long long)d.c7.steps);
        }
    }
    if (threaded) {
        done2d.take();
        gpu3d_line(d, 0);  // (the 3D picture being drawn, finished)
        ending = true;
        job2d.give(), job3d.give();
        for (std::thread &w : workers) w.join();
    }
    if (hashes) fclose(hashes);
    if (two_ds.d) second_ends();
    wifi_quit();
    save_flush(d);
    if (trace_dir) {
        for (int i = 0; i < 0x10000; i++)
            if (ds::sp_hist[i] > 1000) fprintf(stderr, "sp %04x000: %llu\n", i, (unsigned long long)ds::sp_hist[i]);
        std::sort(calls.begin(), calls.end());
        calls.erase(std::unique(calls.begin(), calls.end()), calls.end());
        if (FILE *o = fopen((std::string(trace_dir) + "/calls.txt").c_str(), "w")) {
            for (u32 a : calls) fprintf(o, "%x\n", a);
            fclose(o);
        }
        std::sort(calls7.begin(), calls7.end());
        calls7.erase(std::unique(calls7.begin(), calls7.end()), calls7.end());
        if (FILE *o = fopen((std::string(trace_dir) + "/calls7.txt").c_str(), "w")) {  // (the ARM7's, for its recompiler)
            for (u32 a : calls7) fprintf(o, "%x\n", a);
            fclose(o);
        }
        const Rom &r = d.rom;
        auto w32 = [&](u32 o) { return (u32)(r[o] | r[o + 1] << 8 | r[o + 2] << 16 | (u32)r[o + 3] << 24); };
        if (FILE *o = fopen((std::string(trace_dir) + "/info.json").c_str(), "w")) {
            fprintf(o, "{\"arm9_entry\": %u, \"arm9_addr\": %u, \"arm9_size\": %u, \"dtcm_base\": %u}\n", w32(0x24), w32(0x28), w32(0x2c),
                    d.c9.dtcm_base);
            fclose(o);
        }
    }
#ifdef DS_SAMPLE
    sampler::report("samples.txt");
#endif
    if (getenv("DS_STATE")) {  // the two processors as they are now, and their memory in files (to see what a game waits for)
        for (Cpu *c : {&d.c9, &d.c7}) {
            fprintf(stderr, "[state] ARM%d cpsr %08x ime %u ie %08x if %08x halted %d;", c->arm9 ? 9 : 7, c->cpsr, c->ime, c->ie, c->iflags, c->halted);
            for (int i = 0; i < 16; i++) fprintf(stderr, " r%d=%08x", i, c->r[i]);
            fprintf(stderr, "%c", 10);
            if (FILE *o = fopen(c->arm9 ? "view9.bin" : "view7.bin", "wb")) {  // 0x01ff8000-0x02400000, 0x027c0000-0x02800000, 0x03000000-0x03810000
                for (u32 a = 0x01ff8000; a < 0x03810000; a += 0x1000) {
                    static const u8 none[0x1000] = {};
                    const u8 *page = c->pt[a >> 12] ? c->pt[a >> 12] : c->ptx[a >> 12];
                    fwrite(page ? page : none, 1, 0x1000, o);
                }
                fclose(o);
            }
        }
        fprintf(stderr, "[state] dispstat %04x %04x, ipcsync %04x %04x, fifocnt %04x %04x, queued 9to7 %d 7to9 %d, romctrl %08x left %u, auxspi %04x, exmem %04x, save %d%c",
                d.dispstat[0], d.dispstat[1], d.ipcsync9, d.ipcsync7, d.fifocnt9, d.fifocnt7, d.f9to7.n, d.f7to9.n, d.romctrl, d.rom_left,
                d.auxspicnt, d.exmemcnt, d.save_kind, 10);
        for (int i = 0; i < 4; i++)
            fprintf(stderr, "[state] DMA9 %d: %08x %08x %08x active %d; DMA7: %08x %08x %08x active %d%c", i, d.dma9[i].src, d.dma9[i].dst, d.dma9[i].cnt,
                    d.dma9[i].active, d.dma7[i].src, d.dma7[i].dst, d.dma7[i].cnt, d.dma7[i].active, 10);
    }
    if (const char *dd = getenv("DS_DUMP")) {  // words of the ARM9's view: DS_DUMP=address
        const u32 a = (u32)strtoul(dd, nullptr, 16);
        for (u32 i = 0; i < 16; i++) fprintf(stderr, "%08x: %08x\n", a + i * 4, rd32(d.c9, a + i * 4));
    }
#ifdef DS_PROF
    fprintf(stderr, "[prof] ms a frame: ARM9 %.2f, ARM7 %.2f, 2D %.2f, 3D %.2f; steps a frame ARM9 %llu ARM7 %llu\n", prof_ms[0] / frames,
            prof_ms[1] / frames, prof_ms[2] / frames, prof_ms[3] / frames, (unsigned long long)(d.c9.steps / frames),
            (unsigned long long)(d.c7.steps / frames));
    fprintf(stderr, "[prof] ms a frame: sound %.2f, DMA %.2f%c", prof_ms[4] / frames, (prof_ms[5] + prof_ms[6]) / frames, 10);
    fprintf(stderr, "[prof] ms a frame: geometry %.2f (in the ARM9's)%c", prof_ms[7] / frames, 10);
    fprintf(stderr, "[prof] I/O a frame: %llu reads, %llu writes\n", (unsigned long long)(io_calls[0] / frames), (unsigned long long)(io_calls[1] / frames));
#ifdef DS_HIST
    for (int k = 0; k < 2; k++) {
        std::vector<std::pair<u64, u32>> v;
        for (auto &kv : pc_hist[k]) v.push_back({kv.second, kv.first});
        std::sort(v.rbegin(), v.rend());
        for (size_t i = 0; i < v.size() && i < 25; i++) fprintf(stderr, "ARM%d %08x %llu\n", k ? 7 : 9, v[i].second, (unsigned long long)(v[i].first / frames));
    }
#endif
#endif
    if (wav) {
        spu_flush(d);
        const u32 rate = 32728;
        const u32 h[11] = {0x46464952u, 36 + wav_bytes, 0x45564157u, 0x20746d66u, 16, 1u | 2u << 16, rate, rate * 4, 4u | 16u << 16,
                           0x61746164u, wav_bytes};
        fseek(wav, 0, SEEK_SET);
        fwrite(h, 4, 11, wav);
        fclose(wav);
        fprintf(stderr, "[wav] %u samples\n", wav_bytes / 4);
    }
#ifdef DS_JIT
    jit_stats(d);
#endif
    gpu3d_geometry_stop();
    if (geo_thread.joinable()) geo_thread.join();
    return 0;
}
